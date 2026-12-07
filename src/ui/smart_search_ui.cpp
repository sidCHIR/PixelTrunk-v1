#include "ui/smart_search_ui.hpp"
#include "ui/dialogs.hpp"

#include "core/thumbnail_pipeline.hpp"
#include "platform/windows_platform.hpp"
#include "ui/floating_browser.hpp"

#include <QApplication>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QImageReader>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMimeData>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPointer>
#include <QProgressBar>
#include "ui/prompt_dialogs.hpp"
#include <QPushButton>
#include <QThread>
#include <QThreadPool>
#include <QVBoxLayout>

#include <filesystem>
#include <thread>

namespace iao::ui {

// ================================================================================================ controller
SmartSearchController::SmartSearchController(std::wstring data_dir, QObject* parent) : QObject(parent), data_dir_(std::move(data_dir)) {
    poll_.setInterval(700);
    connect(&poll_, &QTimer::timeout, this, [this]() {
        emit stateChanged();
        if (!indexer_ || !indexer_->progress().running) poll_.stop();
    });
    if (modelInstalled()) openEncoderAsync();
}

SmartSearchController::~SmartSearchController() {
    if (indexer_) indexer_->stop();
    if (store_) store_->save();
}

bool SmartSearchController::modelInstalled() const { return clipModelInstalled(data_dir_); }
bool SmartSearchController::ready() const { return encoder_ != nullptr; }

void SmartSearchController::openEncoderAsync() {
    if (loading_ || encoder_) return;
    loading_ = true;
    load_error_.clear();
    emit stateChanged();
    QPointer<SmartSearchController> self(this);
    const ClipModelFiles files = clipModelFiles(data_dir_);
    std::thread([self, files]() {
        std::string err;
        const unsigned hc = std::max(2u, std::thread::hardware_concurrency());
        std::shared_ptr<ClipEncoder> enc(ClipEncoder::open(files, static_cast<int>(std::min(4u, hc - 1)), &err));
        QMetaObject::invokeMethod(qApp, [self, enc, err]() {
            if (!self) return;
            self->loading_ = false;
            self->encoder_ = enc;
            if (!enc) self->load_error_ = QString::fromStdString(err);
            self->restartIndexing();
            emit self->stateChanged();
        }, Qt::QueuedConnection);
    }).detach();
}

void SmartSearchController::setProject(const std::string& pid, std::vector<SmartIndexer::Item> items) {
    if (pid != project_id_) {
        if (indexer_) indexer_->stop();
        if (store_) store_->save();
        project_id_ = pid;
        const QString file = QDir(QString::fromStdWString(data_dir_)).filePath(QStringLiteral("smart_index/%1.ptemb").arg(QString::fromStdString(pid)));
        store_ = pid.empty() ? nullptr : std::make_shared<EmbeddingStore>(QDir::toNativeSeparators(file).toStdWString());
    }
    items_ = std::move(items);
    restartIndexing();
}

void SmartSearchController::restartIndexing() {
    if (!encoder_ || !store_) return;
    std::vector<std::wstring> keep;
    for (const auto& it : items_) keep.push_back(it.path_cf);
    store_->prune(keep);
    if (indexer_) indexer_->stop();
    indexer_ = std::make_unique<SmartIndexer>(encoder_, store_);
    indexer_->setPaused(paused_);
    indexer_->start(items_);
    if (indexer_->progress().running) poll_.start();
    emit stateChanged();
}

SmartIndexer::Progress SmartSearchController::progress() const { return indexer_ ? indexer_->progress() : SmartIndexer::Progress{}; }

void SmartSearchController::setPaused(bool p) {
    paused_ = p;
    if (indexer_) indexer_->setPaused(p);
    emit stateChanged();
}
bool SmartSearchController::paused() const { return paused_; }

QString SmartSearchController::statusText() const {
    if (!modelInstalled()) return QStringLiteral("Smart search needs its model once (about 150 MB). After that it works offline.");
    if (loading_) return QStringLiteral("Loading the model…");
    if (!encoder_) return QStringLiteral("The model couldn't be loaded: %1").arg(load_error_);
    const auto p = progress();
    const std::size_t indexed = store_ ? store_->count() : 0;
    if (p.running)
        return QStringLiteral("%1 indexing · %2 of %3 new or changed files%4")
            .arg(paused_ ? QStringLiteral("Paused") : QStringLiteral("Looking at your assets"))
            .arg(p.done)
            .arg(p.total)
            .arg(p.failed ? QStringLiteral(" · %1 couldn't be read").arg(p.failed) : QString());
    return QStringLiteral("Ready · %1 assets indexed on this PC").arg(indexed);
}

SmartSearchController::Results SmartSearchController::searchText(const QString& text, std::string* err) {
    if (!encoder_ || !store_) return {};
    const auto v = encoder_->encodeText(text, err);
    return v.empty() ? Results{} : keepRelevant(store_->rank(v, 400), 0.06f, 12, 200);
}

SmartSearchController::Results SmartSearchController::searchImage(const QImage& image, std::string* err) {
    if (!encoder_ || !store_) return {};
    const auto v = encoder_->encodeImage(image, err);
    return v.empty() ? Results{} : keepRelevant(store_->rank(v, 400), 0.12f, 12, 200);
}

SmartSearchController::Results SmartSearchController::searchSimilar(const std::wstring& path_cf, std::string* err) {
    if (!encoder_ || !store_) return {};
    const auto v = store_->vectorOf(path_cf);
    if (!v) {
        if (err) *err = "That asset isn't indexed yet.";
        return {};
    }
    auto r = keepRelevant(store_->rank(*v, 401), 0.12f, 12, 201);
    std::erase_if(r, [&](const auto& e) { return platform::caseFold(e.first) == path_cf; });
    return r;
}

RelevanceReport SmartSearchController::benchmark(const std::unordered_map<std::wstring, std::vector<std::string>>& tags) {
    if (!encoder_ || !store_) return {};
    return measureRelevance(*encoder_, *store_, tags);
}

void SmartSearchController::downloadModel(QWidget* parent) {
    const auto downloads = clipDownloads(data_dir_);
    auto* nam = new QNetworkAccessManager(this);
    auto* dlg = new TaskProgressDialog(QStringLiteral("Smart search"), QStringLiteral("search"), QStringLiteral("Downloading the smart search model"),
                                       activeTokens(), parent);
    dlg->setStep(QStringLiteral("A one-time download; searching stays fully offline afterwards"));
    dlg->setBusy(QStringLiteral("Connecting…"));
    dlg->show();
    qint64 total = 0;
    for (const auto& d : downloads) total += d.approx_bytes;
    auto index = std::make_shared<std::size_t>(0);
    auto done_before = std::make_shared<qint64>(0);
    auto next = std::make_shared<std::function<void()>>();
    QPointer<SmartSearchController> self(this);
    *next = [self, nam, dlg, downloads, index, done_before, total, next]() {
        if (!self) return;
        if (*index >= downloads.size()) {
            dlg->deleteLater();
            nam->deleteLater();
            self->openEncoderAsync();
            return;
        }
        const ClipDownload d = downloads[*index];
        const QString target = QString::fromStdWString(d.target);
        QDir().mkpath(QFileInfo(target).absolutePath());
        auto* file = new QFile(target + QStringLiteral(".part"), dlg);
        if (!file->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            NoticeDialog::showNotice(dlg->parentWidget(), QStringLiteral("Smart search"), QStringLiteral("Can't write %1.").arg(file->fileName()), activeTokens());
            dlg->deleteLater();
            return;
        }
        QNetworkRequest req{QUrl(d.url)};
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        req.setHeader(QNetworkRequest::UserAgentHeader, QByteArray("PixelTrunk"));
        QNetworkReply* reply = nam->get(req);
        QObject::connect(dlg, &TaskProgressDialog::canceled, reply, &QNetworkReply::abort);
        QObject::connect(reply, &QNetworkReply::readyRead, dlg, [reply, file]() { file->write(reply->readAll()); });
        QObject::connect(reply, &QNetworkReply::downloadProgress, dlg, [dlg, done_before, total](qint64 got, qint64) {
            const qint64 all = *done_before + got;
            dlg->setBytes(static_cast<std::uint64_t>(std::min(all, total - 1)), static_cast<std::uint64_t>(std::max<qint64>(1, total)));
        });
        QObject::connect(reply, &QNetworkReply::finished, dlg, [self, reply, file, target, dlg, index, done_before, next]() {
            file->write(reply->readAll());
            file->close();
            const bool ok = reply->error() == QNetworkReply::NoError && file->size() > 1'000'000;
            *done_before += file->size();
            const QString why = reply->errorString();
            reply->deleteLater();
            if (!ok) {
                QFile::remove(file->fileName());
                if (!dlg->wasCanceled())
                    NoticeDialog::showNotice(dlg->parentWidget(), QStringLiteral("Smart search"),
                                         QStringLiteral("The download didn't finish: %1\n\nYou can also put the two .onnx files in a folder and use "
                                                        "“Use Model Files…”.").arg(why), activeTokens());
                dlg->deleteLater();
                return;
            }
            QFile::remove(target);
            QFile::rename(file->fileName(), target);
            ++*index;
            (*next)();
        });
    };
    (*next)();
}

void SmartSearchController::installFromFolder(QWidget* parent) {
    const QString dir = QFileDialog::getExistingDirectory(parent, QStringLiteral("Folder with vision_model_quantized.onnx and text_model_quantized.onnx"));
    if (dir.isEmpty()) return;
    const auto files = clipModelFiles(data_dir_);
    QDir().mkpath(QFileInfo(QString::fromStdWString(files.vision)).absolutePath());
    bool ok = true;
    for (const auto& [name, target] : {std::pair{QStringLiteral("vision_model_quantized.onnx"), files.vision},
                                       std::pair{QStringLiteral("text_model_quantized.onnx"), files.text}}) {
        QString src = QDir(dir).filePath(name);
        if (!QFileInfo::exists(src)) src = QDir(dir).filePath(QString(name).remove(QStringLiteral("_quantized")));
        QFile::remove(QString::fromStdWString(target));
        ok = ok && QFile::copy(src, QString::fromStdWString(target));
    }
    if (!ok) {
        NoticeDialog::showNotice(parent, QStringLiteral("Smart search"), QStringLiteral("That folder doesn't have both model files."), activeTokens());
        return;
    }
    encoder_.reset();
    openEncoderAsync();
}

// ================================================================================================ dialog
SmartSearchDialog::SmartSearchDialog(SmartSearchController* ctl, const ThemeTokens&, QWidget* parent) : QDialog(parent), ctl_(ctl) {
    setWindowTitle(QStringLiteral("Smart Search"));
    resize(820, 620);
    setAcceptDrops(true);
    auto* root = new QVBoxLayout(this);
    auto* row = new QHBoxLayout();
    query_ = new QLineEdit(this);
    query_->setPlaceholderText(QStringLiteral("Describe it: “blue potion bottle with a cork”, “stone wall tile”, “skeleton with a bow”…"));
    query_->setClearButtonEnabled(true);
    query_->setAccessibleName(QStringLiteral("Describe what you're looking for"));
    auto* go = new QPushButton(QStringLiteral("Search"), this);
    go->setProperty("variant", QStringLiteral("primary"));
    auto* by_image = new QPushButton(QStringLiteral("By Image…"), this);
    by_image->setToolTip(QStringLiteral("Find assets that look like a picture (or drop an image file on this window)"));
    row->addWidget(query_, 1);
    row->addWidget(go);
    row->addWidget(by_image);
    root->addLayout(row);
    auto* srow = new QHBoxLayout();
    status_ = new QLabel(this);
    status_->setProperty("role", QStringLiteral("secondary"));
    status_->setWordWrap(true);
    bar_ = new QProgressBar(this);
    bar_->setFixedWidth(120);
    bar_->setTextVisible(false);
    download_ = new QPushButton(QStringLiteral("Download Model"), this);
    download_->setProperty("variant", QStringLiteral("primary"));
    from_folder_ = new QPushButton(QStringLiteral("Use Model Files…"), this);
    pause_ = new QPushButton(this);
    auto* bench = new QPushButton(QStringLiteral("Check Relevance…"), this);
    bench->setToolTip(QStringLiteral("Measures how well smart search finds your own tagged assets (needs a few tags with 3+ assets)"));
    srow->addWidget(status_, 1);
    srow->addWidget(bar_);
    srow->addWidget(pause_);
    srow->addWidget(download_);
    srow->addWidget(from_folder_);
    srow->addWidget(bench);
    root->addLayout(srow);
    results_ = new FileDragList(this);
    results_->setViewMode(QListView::IconMode);
    results_->setIconSize(QSize(96, 96));
    results_->setGridSize(QSize(132, 140));
    results_->setResizeMode(QListView::Adjust);
    results_->setMovement(QListView::Static);
    results_->setWordWrap(true);
    results_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    results_->setDragEnabled(true);
    results_->setAccessibleName(QStringLiteral("Results"));
    root->addWidget(results_, 1);
    summary_ = new QLabel(this);
    summary_->setProperty("role", QStringLiteral("muted"));
    root->addWidget(summary_);

    auto runText = [this]() {
        if (query_->text().trimmed().isEmpty()) return;
        std::string err;
        showResults(ctl_->searchText(query_->text(), &err), QStringLiteral("“%1”").arg(query_->text().trimmed()), err);
    };
    connect(go, &QPushButton::clicked, this, runText);
    connect(query_, &QLineEdit::returnPressed, this, runText);
    connect(by_image, &QPushButton::clicked, this, [this]() {
        const QString f = QFileDialog::getOpenFileName(this, QStringLiteral("Reference image"), QString(),
                                                       QStringLiteral("Images (*.png *.jpg *.jpeg *.webp *.bmp *.gif *.tga *.psd *.qoi)"));
        if (!f.isEmpty()) searchByImageFile(f);
    });
    connect(download_, &QPushButton::clicked, this, [this]() { ctl_->downloadModel(this); });
    connect(from_folder_, &QPushButton::clicked, this, [this]() { ctl_->installFromFolder(this); });
    connect(pause_, &QPushButton::clicked, this, [this]() { ctl_->setPaused(!ctl_->paused()); });
    connect(bench, &QPushButton::clicked, this, &SmartSearchDialog::benchmarkRequested);
    connect(results_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* it) {
        emit revealRequested(it->data(Qt::UserRole).toString().toStdWString());
    });
    connect(ctl_, &SmartSearchController::stateChanged, this, &SmartSearchDialog::refreshStatus);
    refreshStatus();
}

void SmartSearchDialog::refreshStatus() {
    status_->setText(ctl_->statusText());
    const bool installed = ctl_->modelInstalled();
    download_->setVisible(!installed);
    from_folder_->setVisible(!installed);
    const auto p = ctl_->progress();
    bar_->setVisible(p.running);
    pause_->setVisible(p.running);
    pause_->setText(ctl_->paused() ? QStringLiteral("Resume") : QStringLiteral("Pause"));
    bar_->setRange(0, static_cast<int>(std::max<std::size_t>(1, p.total)));
    bar_->setValue(static_cast<int>(p.done));
    query_->setEnabled(ctl_->ready());
}

void SmartSearchDialog::searchByImageFile(const QString& file) {
    QImageReader r(file);
    r.setAutoTransform(true);
    const QImage img = r.read();
    if (img.isNull()) {
        summary_->setText(QStringLiteral("That file isn't an image PixelTrunk can read."));
        return;
    }
    std::string err;
    showResults(ctl_->searchImage(img, &err), QStringLiteral("looks like %1").arg(QFileInfo(file).fileName()), err);
}

void SmartSearchDialog::searchLike(const std::wstring& path_cf, const QString& label) {
    std::string err;
    showResults(ctl_->searchSimilar(path_cf, &err), QStringLiteral("looks like %1").arg(label), err);
}

void SmartSearchDialog::dragEnterEvent(QDragEnterEvent* e) {
    if (e->mimeData()->hasUrls()) e->acceptProposedAction();
}

void SmartSearchDialog::dropEvent(QDropEvent* e) {
    const auto urls = e->mimeData()->urls();
    if (!urls.isEmpty() && urls.front().isLocalFile()) searchByImageFile(urls.front().toLocalFile());
}

void SmartSearchDialog::showResults(const SmartSearchController::Results& results, const QString& what, const std::string& err) {
    results_->clear();
    const int gen = ++generation_;
    if (!err.empty()) {
        summary_->setText(QString::fromStdString(err));
        return;
    }
    if (!ctl_->ready()) {
        summary_->setText(ctl_->statusText());
        return;
    }
    summary_->setText(results.empty() ? QStringLiteral("Nothing indexed matches %1 yet.").arg(what)
                                      : QStringLiteral("%1 result(s) for %2, best first. Double-click to show it in the library; drag into an engine "
                                                       "or a folder.").arg(results.size()).arg(what));
    QPointer<SmartSearchDialog> self(this);
    const float best = results.empty() ? 1.0f : results.front().second;
    for (const auto& [real_path, score] : results) {
        const QString path = QString::fromStdWString(real_path);
        static const QIcon placeholder = []() {
            QPixmap pm(96, 96);
            pm.fill(Qt::transparent);
            return QIcon(pm);
        }();
        auto* it = new QListWidgetItem(placeholder, QFileInfo(path).fileName(), results_);
        it->setData(Qt::UserRole, path);
        it->setToolTip(QStringLiteral("%1\nmatch %2%").arg(QDir::toNativeSeparators(path)).arg(static_cast<int>(100.0f * score / std::max(0.01f, best))));
        QThreadPool::globalInstance()->start([self, path, gen]() {
            ThumbnailRequest req;
            req.path = path.toStdWString();
            req.bucket_px = 96;
            if (auto id = platform::queryFileIdentity(req.path)) {
                req.identity = *id;
                req.size_bytes = id->size_bytes;
            }
            const auto item = ThumbnailPipeline::decodeThumbnailSafe(req);
            const QImage img = item.decode_failed ? QImage() : item.image;
            QMetaObject::invokeMethod(qApp, [self, path, img, gen]() {
                if (!self || gen != self->generation_ || img.isNull()) return;
                const QImage shown = img.width() < 48 ? img.scaled(img.size() * std::max(1, 72 / std::max(1, img.width())), Qt::KeepAspectRatio,
                                                                   Qt::FastTransformation)
                                                      : img;
                for (int i = 0; i < self->results_->count(); ++i)
                    if (self->results_->item(i)->data(Qt::UserRole).toString() == path) self->results_->item(i)->setIcon(QIcon(QPixmap::fromImage(shown)));
            }, Qt::QueuedConnection);
        });
    }
}

}  // namespace iao::ui
