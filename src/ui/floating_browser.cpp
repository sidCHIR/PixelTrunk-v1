#include "ui/floating_browser.hpp"
#include "core/search_query.hpp"
#include "core/thumbnail_pipeline.hpp"
#include "platform/windows_platform.hpp"

#include <QApplication>
#include <QClipboard>
#include <QScrollBar>
#include <QComboBox>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QThreadPool>
#include <QUrl>
#include <QVBoxLayout>

namespace iao::ui {

FileDragList::FileDragList(QWidget* parent) : QListWidget(parent) {
    setViewMode(QListView::IconMode);
    setIconSize(QSize(72, 72));
    setGridSize(QSize(92, 104));
    setResizeMode(QListView::Adjust);
    setMovement(QListView::Static);
    setSelectionMode(QAbstractItemView::ExtendedSelection);
    setDragEnabled(true);
    setDragDropMode(QAbstractItemView::DragOnly);
    setUniformItemSizes(true);
    setWordWrap(true);
    setAccessibleName(QStringLiteral("Assets; drag them into your engine or editor"));
}

QMimeData* FileDragList::mimeData(const QList<QListWidgetItem*>& items) const {
    auto* md = new QMimeData;
    QList<QUrl> urls;
    for (auto* it : items) urls << QUrl::fromLocalFile(it->data(Qt::UserRole).toString());
    md->setUrls(urls);
    return md;
}

FloatingBrowser::FloatingBrowser(QWidget* parent) : QWidget(parent, Qt::Tool | Qt::WindowStaysOnTopHint | Qt::FramelessWindowHint) {
    setObjectName(QStringLiteral("FloatingBrowser"));
    setWindowTitle(QStringLiteral("PixelTrunk mini browser"));
    resize(360, 560);
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 10);
    root->setSpacing(6);
    auto* bar = new QHBoxLayout();
    auto* title = new QLabel(QStringLiteral("PixelTrunk  ·  drag assets into your engine"), this);
    title->setProperty("role", QStringLiteral("muted"));
    auto* close = new QPushButton(QStringLiteral("✕"), this);
    close->setFixedSize(26, 26);
    close->setAccessibleName(QStringLiteral("Hide mini browser (Esc)"));
    connect(close, &QPushButton::clicked, this, &QWidget::hide);
    bar->addWidget(title, 1);
    bar->addWidget(close);
    root->addLayout(bar);
    auto* row = new QHBoxLayout();
    search_ = new QLineEdit(this);
    search_->setPlaceholderText(QStringLiteral("Search… (is:3d  #enemy  w<=32)"));
    search_->setClearButtonEnabled(true);
    search_->setAccessibleName(QStringLiteral("Search assets"));
    type_ = new QComboBox(this);
    type_->addItems({QStringLiteral("All"), QStringLiteral("Images"), QStringLiteral("3D"), QStringLiteral("Audio"), QStringLiteral("Fonts"), QStringLiteral("★")});
    type_->setAccessibleName(QStringLiteral("Type"));
    row->addWidget(search_, 1);
    row->addWidget(type_);
    root->addLayout(row);
    list_ = new FileDragList(this);
    root->addWidget(list_, 1);
    send_ = new QPushButton(this);
    send_->setProperty("variant", QStringLiteral("primary"));
    send_->setVisible(false);
    root->addWidget(send_);
    status_ = new QLabel(this);
    status_->setProperty("role", QStringLiteral("muted"));
    root->addWidget(status_);
    debounce_.setSingleShot(true);
    debounce_.setInterval(120);
    connect(&debounce_, &QTimer::timeout, this, &FloatingBrowser::refill);
    connect(search_, &QLineEdit::textChanged, this, [this]() { debounce_.start(); });
    connect(type_, &QComboBox::currentIndexChanged, this, [this]() { refill(); });
    connect(send_, &QPushButton::clicked, this, [this]() {
        const auto p = selectedPaths();
        if (!p.empty()) emit sendToEngineRequested(p);
    });
    list_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(list_, &QListWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        const auto paths = selectedPaths();
        if (paths.empty()) return;
        QMenu m(this);
        if (send_->isVisible()) m.addAction(send_->text(), this, [this, paths]() { emit sendToEngineRequested(paths); });
        m.addAction(QStringLiteral("Show in PixelTrunk"), this, [this, paths]() { emit revealInLibraryRequested(paths.front()); });
        m.addAction(QStringLiteral("Copy path"), this, [paths]() { QApplication::clipboard()->setText(QString::fromStdWString(paths.front())); });
        m.exec(list_->mapToGlobal(pos));
    });
    connect(list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* it) {
        emit revealInLibraryRequested(it->data(Qt::UserRole).toString().toStdWString());
    });
    connect(list_->verticalScrollBar(), &QScrollBar::valueChanged, this, [this]() { requestThumbs(); });
}

void FloatingBrowser::setTokens(const ThemeTokens& t) {
    setStyleSheet(QStringLiteral("QWidget#FloatingBrowser { background: %1; border: 1px solid %2; border-radius: 12px; }").arg(t.bg_panel, t.border));
}

void FloatingBrowser::setEngineLabel(const QString& label) {
    send_->setVisible(!label.isEmpty());
    send_->setText(QStringLiteral("Send to %1").arg(label));
}

void FloatingBrowser::setSnapshot(std::shared_ptr<const IndexSnapshot> snap) {
    snap_ = std::move(snap);
    if (isVisible()) refill();
}

void FloatingBrowser::toggle() {
    if (isVisible() && isActiveWindow()) {
        hide();
        return;
    }
    if (!isVisible()) {
        if (QScreen* s = QApplication::screenAt(QCursor::pos())) {
            const QRect g = s->availableGeometry();
            move(g.right() - width() - 24, g.top() + 80);  // docked to the right edge of the screen in use
        }
        refill();
    }
    show();
    raise();
    activateWindow();
    search_->setFocus();
    search_->selectAll();
}

std::vector<std::wstring> FloatingBrowser::selectedPaths() const {
    std::vector<std::wstring> out;
    for (auto* it : list_->selectedItems()) out.push_back(it->data(Qt::UserRole).toString().toStdWString());
    return out;
}

void FloatingBrowser::refill() {
    list_->clear();
    ++*generation_;
    if (!snap_) return;
    const auto q = SearchQuery::parse(search_->text().toStdString());
    const int type = type_->currentIndex();
    int shown = 0, matched = 0;
    for (const auto& a : snap_->assets) {
        const ImageFormat f = a.fmt.load();
        if (type == 1 && isNonImageFormat(f)) continue;
        if (type == 2 && !isModelFormat(f)) continue;
        if (type == 3 && !isAudioFormat(f)) continue;
        if (type == 4 && !isFontFormat(f)) continue;
        if (type == 5 && !a.favorite) continue;
        if (!q.matches(a)) continue;
        ++matched;
        if (shown >= 400) continue;
        auto* it = new QListWidgetItem(QString::fromStdWString(a.name), list_);
        const QString path = QString::fromStdWString(a.path);
        it->setData(Qt::UserRole, path);
        it->setToolTip(path);
        if (auto ic = icons_.find(path); ic != icons_.end()) it->setIcon(ic.value());
        ++shown;
    }
    status_->setText(matched > shown ? QStringLiteral("%1 of %2 shown — refine the search").arg(shown).arg(matched)
                                     : QStringLiteral("%1 asset(s)").arg(matched));
    requestThumbs();
}

void FloatingBrowser::requestThumbs() {
    const int gen = *generation_;
    QPointer<FloatingBrowser> self(this);
    int queued = 0;
    for (int i = 0; i < list_->count() && queued < 60; ++i) {
        QListWidgetItem* it = list_->item(i);
        if (!it->icon().isNull()) continue;
        const QRect r = list_->visualItemRect(it);
        if (!r.intersects(list_->viewport()->rect().adjusted(0, -200, 0, 400))) continue;
        const QString path = it->data(Qt::UserRole).toString();
        if (icons_.contains(path)) {
            it->setIcon(icons_.value(path));
            continue;
        }
        icons_.insert(path, QIcon());  // pending
        ++queued;
        auto genptr = generation_;
        QThreadPool::globalInstance()->start([self, path, gen, genptr]() {
            ThumbnailRequest req;
            req.path = path.toStdWString();
            req.bucket_px = 96;
            if (auto id = platform::queryFileIdentity(req.path)) {
                req.identity = *id;
                req.size_bytes = id->size_bytes;
            }
            const auto item = ThumbnailPipeline::decodeThumbnailSafe(req);
            const QImage img = item.decode_failed ? QImage() : item.image;
            QMetaObject::invokeMethod(qApp, [self, path, img, gen, genptr]() {
                if (!self) return;
                QPixmap pm = QPixmap::fromImage(img.width() < 48 && !img.isNull() ? img.scaled(img.size() * std::max(1, 72 / std::max(1, img.width())), Qt::KeepAspectRatio, Qt::FastTransformation) : img);
                const QIcon icon(pm);
                self->icons_.insert(path, icon);
                if (*genptr != gen) return;
                for (int i = 0; i < self->list_->count(); ++i)
                    if (self->list_->item(i)->data(Qt::UserRole).toString() == path) self->list_->item(i)->setIcon(icon);
            }, Qt::QueuedConnection);
        });
    }
}

void FloatingBrowser::keyPressEvent(QKeyEvent* e) {
    if (e->key() == Qt::Key_Escape) {
        hide();
        return;
    }
    QWidget::keyPressEvent(e);
}

void FloatingBrowser::mousePressEvent(QMouseEvent* e) { drag_offset_ = e->globalPosition().toPoint() - frameGeometry().topLeft(); }

void FloatingBrowser::mouseMoveEvent(QMouseEvent* e) {
    if (e->buttons() & Qt::LeftButton) move(e->globalPosition().toPoint() - drag_offset_);
}

}  // namespace iao::ui
