#include "ui/floating_browser.hpp"
#include "core/search_query.hpp"
#include "core/thumbnail_pipeline.hpp"
#include "platform/windows_platform.hpp"

#include <QApplication>
#include <QGuiApplication>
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
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QPainter>
#include <QWindow>
#include <QToolButton>
#include "ui/icons.hpp"
#include "ui/dialog_chrome.hpp"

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

namespace {
constexpr int kHasThumbRole = Qt::UserRole + 1;  // the item shows its real thumbnail (not the placeholder)
}

QIcon FileDragList::placeholderIcon() {
    // Items get their real thumbnail later; a full-size placeholder keeps the (uniform) cell size right from the start.
    static const QIcon icon = []() {
        QPixmap pm(96, 96);
        pm.fill(Qt::transparent);
        return QIcon(pm);
    }();
    return icon;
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
    setAttribute(Qt::WA_TranslucentBackground);  // rounded card + shadow are painted in paintEvent
    resize(380, 600);
    auto* root = new QVBoxLayout(this);
    const int sh = DialogChrome::kShadow;
    root->setContentsMargins(sh + 12, sh + 6, sh + 12, sh + 12);
    root->setSpacing(8);
    auto* bar = new QHBoxLayout();
    bar->setSpacing(8);
    logo_ = new QLabel(this);
    auto* title = new QLabel(QStringLiteral("Mini browser"), this);
    title->setObjectName(QStringLiteral("ChromeTitle"));
    auto* hint = new QLabel(QStringLiteral("drag into your engine"), this);
    hint->setProperty("role", QStringLiteral("muted"));
    close_ = new QToolButton(this);
    close_->setObjectName(QStringLiteral("ChromeClose"));
    close_->setFixedSize(32, 32);
    close_->setIconSize(QSize(16, 16));
    close_->setCursor(Qt::PointingHandCursor);
    close_->setToolTip(QStringLiteral("Hide (Esc)"));
    close_->setAccessibleName(QStringLiteral("Hide mini browser"));
    connect(close_, &QToolButton::clicked, this, &QWidget::hide);
    bar->addWidget(logo_);
    bar->addWidget(title);
    bar->addWidget(hint, 1);
    bar->addWidget(close_);
    root->addLayout(bar);
    root->addSpacing(4);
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
    tokens_ = t;
    have_tokens_ = true;
    setStyleSheet(QString());
    logo_->setPixmap(renderIconPixmap(QStringLiteral("logo"), 18, t.accent));
    close_->setIcon(renderIcon(QStringLiteral("close"), 16, t.text_secondary));
    update();
}

void FloatingBrowser::paintEvent(QPaintEvent*) {
    if (have_tokens_) DialogChrome::paintCard(this, tokens_, DialogChrome::kShadow, DialogChrome::kRadius, 50);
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
    // Visible and focused: the hotkey hides it. Visible but behind other windows: the hotkey brings it forward.
    // Wayland (and headless sessions) don't let an app take focus by itself, so focus can't tell those apart there:
    // a visible window simply hides, otherwise the hotkey could never close it.
    const QString qpa = QGuiApplication::platformName();
    const bool focus_reliable = !qpa.startsWith(QLatin1String("wayland")) && qpa != QLatin1String("offscreen") && qpa != QLatin1String("minimal");
    if (isVisible() && (isActiveWindow() || !focus_reliable)) {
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

// Thumbnails are requested for the tiles on screen, which only have a place once the window is shown and laid
// out: refill() can run while hidden (toggle fills the list before show()), so ask again when it appears or resizes.
void FloatingBrowser::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    QTimer::singleShot(0, this, [this]() { requestThumbs(); });
}

void FloatingBrowser::resizeEvent(QResizeEvent* e) {
    QWidget::resizeEvent(e);
    if (isVisible()) QTimer::singleShot(0, this, [this]() { requestThumbs(); });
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
        auto* it = new QListWidgetItem(FileDragList::placeholderIcon(), QString::fromStdWString(a.name), list_);
        const QString path = QString::fromStdWString(a.path);
        it->setData(Qt::UserRole, path);
        it->setToolTip(path);
        if (auto ic = icons_.find(path); ic != icons_.end() && !ic.value().isNull()) {
            it->setIcon(ic.value());
            it->setData(kHasThumbRole, true);
        }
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
        // Every item starts with the transparent placeholder, so "has an icon" says nothing: track real thumbnails.
        if (it->data(kHasThumbRole).toBool()) continue;
        const QRect r = list_->visualItemRect(it);
        if (!r.intersects(list_->viewport()->rect().adjusted(0, -200, 0, 400))) continue;
        const QString path = it->data(Qt::UserRole).toString();
        if (icons_.contains(path)) {  // done (or still pending: the result fills it in)
            if (!icons_.value(path).isNull()) {
                it->setIcon(icons_.value(path));
                it->setData(kHasThumbRole, true);
            }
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
                if (pm.isNull()) pm = renderIconPixmap(QStringLiteral("grid"), 40, QStringLiteral("#6b6b73"));  // undecodable: a neutral glyph
                const QIcon icon(pm);
                self->icons_.insert(path, icon);
                if (*genptr != gen) return;
                for (int i = 0; i < self->list_->count(); ++i)
                    if (self->list_->item(i)->data(Qt::UserRole).toString() == path) {
                        self->list_->item(i)->setIcon(icon);
                        self->list_->item(i)->setData(kHasThumbRole, true);
                    }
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

void FloatingBrowser::mousePressEvent(QMouseEvent* e) {
    if (e->button() == Qt::LeftButton && windowHandle() && windowHandle()->startSystemMove()) return;
    drag_offset_ = e->globalPosition().toPoint() - frameGeometry().topLeft();
}

void FloatingBrowser::mouseMoveEvent(QMouseEvent* e) {
    if (e->buttons() & Qt::LeftButton) move(e->globalPosition().toPoint() - drag_offset_);
}

}  // namespace iao::ui
