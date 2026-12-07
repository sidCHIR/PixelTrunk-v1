#include "ui/asset_grid.hpp"

#include <QApplication>
#include "platform/windows_platform.hpp"
#include "ui/icons.hpp"

#include <QDrag>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFontMetrics>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace iao::ui {

namespace {

QColor formatBadgeColor(ImageFormat fmt) noexcept {
    switch (fmt) {
        case ImageFormat::PNG:  return QColor(0x3B, 0x82, 0xF6, 220);
        case ImageFormat::JPG:  return QColor(0xF9, 0x73, 0x16, 220);
        case ImageFormat::WEBP: return QColor(0x10, 0xB9, 0x81, 220);
        case ImageFormat::BMP:  return QColor(0x63, 0x66, 0xF1, 220);
        case ImageFormat::GIF:  return QColor(0x8B, 0x5C, 0xF6, 220);
        case ImageFormat::TGA:  return QColor(0x0E, 0x9F, 0x8E, 220);
        case ImageFormat::GLB:
        case ImageFormat::GLTF: return QColor(0x84, 0xCC, 0x16, 230);
        case ImageFormat::FBX:  return QColor(0xEC, 0x48, 0x99, 230);
        case ImageFormat::OBJ:  return QColor(0x06, 0xB6, 0xD4, 230);
        case ImageFormat::BLEND: return QColor(0xEA, 0x76, 0x00, 230);  // Blender orange
        case ImageFormat::WAV:
        case ImageFormat::OGG:
        case ImageFormat::MP3:
        case ImageFormat::FLAC: return QColor(0x0E, 0xA5, 0xE9, 230);
        case ImageFormat::TTF:
        case ImageFormat::OTF:  return QColor(0xA8, 0x55, 0xF7, 230);
        default:                return QColor(0x47, 0x55, 0x69, 220);
    }
}

std::pair<QString, QString> wrapFilenameTwoLines(
    const QString& name,
    const QFontMetrics& fm,
    int max_width) {
    if (fm.horizontalAdvance(name) <= max_width) {
        return {name, {}};
    }
    int best_split = -1;
    for (int i = 1; i < name.size(); ++i) {
        if (fm.horizontalAdvance(name.left(i)) > max_width) {
            if (best_split <= 0) best_split = std::max(1, i - 1);
            break;
        }
        const QChar prev = name.at(i - 1);
        if (prev == u'_' || prev == u'-' || prev == u'.' || prev == u' ') {
            best_split = i;
        } else if (best_split <= 0) {
            best_split = i;
        }
    }
    if (best_split <= 0 || best_split >= name.size()) {
        return {fm.elidedText(name, Qt::ElideMiddle, max_width), {}};
    }
    const QString line1 = name.left(best_split).trimmed();
    const QString line2 = fm.elidedText(name.mid(best_split).trimmed(), Qt::ElideMiddle, max_width);
    return {line1, line2};
}

}  // namespace

// ---------------------------------------------------------------------------
// AssetCardDelegate
// ---------------------------------------------------------------------------
AssetCardDelegate::AssetCardDelegate(
    AssetGridModel* model,
    ThumbnailPipeline* pipeline,
    QObject* parent)
    : QStyledItemDelegate(parent),
      model_(model),
      pipeline_(pipeline) {}

void AssetCardDelegate::setAppearance(const ThemeTokens& tokens, const UserPreferences& prefs) {
    tokens_ = tokens;
    prefs_ = prefs;
    // Decode for device pixels: on a 150%/200% display a 140 px card needs a 210/280 px thumbnail.
    const qreal dpr = qApp ? qApp->devicePixelRatio() : 1.0;
    thumb_bucket_ = ThumbnailPipeline::quantizeBucket(
        static_cast<int>(std::ceil(prefs_.thumbnail_size * std::max<qreal>(1.0, dpr))));
}

QSize AssetCardDelegate::sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const {
    const int T = std::clamp(prefs_.thumbnail_size, 96, 232);
    const int footer_h = prefs_.show_dimensions_on_card ? 60 : 44;
    return QSize(T + 22, T + 14 + footer_h);
}

QRect AssetCardDelegate::favoriteHitRect(const QRect& item_rect) const {
    const QRect card = item_rect.adjusted(5, 5, -5, -5);
    const int thumb_right = card.right() - 8;
    const int thumb_top = card.top() + 8;
    return QRect(thumb_right - 26, thumb_top + 5, 22, 22);
}

void AssetCardDelegate::paint(
    QPainter* painter,
    const QStyleOptionViewItem& option,
    const QModelIndex& index) const {
    const AssetEntry* asset = model_ ? model_->assetAtRow(index.row()) : nullptr;
    if (!asset) return;

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setRenderHint(QPainter::SmoothPixmapTransform, true);

    const bool is_selected = (option.state & QStyle::State_Selected) != 0;
    const bool is_hovered = (option.state & QStyle::State_MouseOver) != 0;
    const bool is_cut = model_->isRowCut(index.row());
    const int T = std::clamp(prefs_.thumbnail_size, 96, 232);

    const QRectF card_rect = QRectF(option.rect).adjusted(5.0, 5.0, -5.0, -5.0);
    QColor card_bg(tokens_.bg_card);
    QColor card_border(tokens_.border_subtle);
    qreal border_w = 1.0;

    if (is_selected) {
        card_bg = QColor(tokens_.bg_card_selected);
        card_border = QColor(tokens_.accent);
        border_w = 1.6;
    } else if (is_hovered) {
        card_bg = QColor(tokens_.bg_card_hover);
        card_border = QColor(tokens_.border_strong);
    }

    // Design tiles: no box around the card, just the rounded preview with its name underneath. Hover lifts the outline,
    // selection draws an accent ring around the preview. A pending cut shows a dashed outline.
    (void)card_bg;
    (void)card_border;
    (void)border_w;

    // Pending Cut visual contract: 45% opacity on card contents (filename never mutated)
    if (is_cut) {
        painter->setOpacity(0.45);
    }

    const QRectF thumb_rect(
        card_rect.left() + 8.0,
        card_rect.top() + 8.0,
        card_rect.width() - 16.0,
        static_cast<qreal>(T - 4));

    QPainterPath thumb_clip;
    thumb_clip.addRoundedRect(thumb_rect, 10.0, 10.0);
    painter->save();
    painter->setClipPath(thumb_clip);
    if (asset->has_alpha && prefs_.show_checkerboard_cards) {
        drawCheckerboard(painter, thumb_rect, QColor(tokens_.checker_a), QColor(tokens_.checker_b), 9);
    } else {
        painter->fillRect(thumb_rect, QColor(tokens_.bg_input));
    }

    // Zero disk I/O in paint(): synchronous O(1) memory lookup only
    const QImage thumb = pipeline_ ? pipeline_->lookupCached(*asset, thumb_bucket_) : QImage{};
    if (!thumb.isNull()) {
        const qreal inset = asset->has_alpha ? 8.0 : 4.0;
        const QRectF avail = thumb_rect.adjusted(inset, inset, -inset, -inset);
        const QSizeF img_sz = thumb.size();
        if (img_sz.width() > 0 && img_sz.height() > 0) {
            const qreal scale = std::min({
                avail.width() / img_sz.width(),
                avail.height() / img_sz.height(),
                4.0});  //Gentle upscale cap for tiny pixel-art sprites
            const qreal dw = img_sz.width() * scale;
            const qreal dh = img_sz.height() * scale;
            const QRectF dst(
                avail.center().x() - dw * 0.5,
                avail.center().y() - dh * 0.5,
                dw,
                dh);
            if (scale >= 2.0 && asset->width > 0 && asset->width <= 64 && asset->height <= 64) {
                painter->setRenderHint(QPainter::SmoothPixmapTransform, false);
            }
            painter->drawImage(dst, thumb);
            painter->setRenderHint(QPainter::SmoothPixmapTransform, true);
        }
    } else if (asset->online_only) {
        const QPixmap cloud_pm = renderIconPixmap(QStringLiteral("cloud"), 26, tokens_.icon_muted);
        painter->drawPixmap(
            static_cast<int>(thumb_rect.center().x() - 13),
            static_cast<int>(thumb_rect.center().y() - 18),
            26,
            26,
            cloud_pm);
        QFont uf = option.font;
        uf.setPixelSize(10);
        painter->setFont(uf);
        painter->setPen(QColor(tokens_.text_muted));
        painter->drawText(
            QRectF(thumb_rect.left(), thumb_rect.center().y() + 8.0, thumb_rect.width(), 16.0),
            Qt::AlignCenter,
            QStringLiteral("Cloud file"));
    } else if (asset->decode_failed) {
        const QPixmap warn_pm = renderIconPixmap(QStringLiteral("shield"), 24, tokens_.warning);
        painter->drawPixmap(
            static_cast<int>(thumb_rect.center().x() - 12),
            static_cast<int>(thumb_rect.center().y() - 18),
            24,
            24,
            warn_pm);
        QFont uf = option.font;
        uf.setPixelSize(10);
        painter->setFont(uf);
        painter->setPen(QColor(tokens_.text_muted));
        painter->drawText(
            QRectF(thumb_rect.left(), thumb_rect.center().y() + 8.0, thumb_rect.width(), 16.0),
            Qt::AlignCenter,
            QStringLiteral("Unsupported"));
    } else {
        const QPixmap ph = renderIconPixmap(QStringLiteral("grid"), 24, tokens_.icon_muted);
        painter->drawPixmap(
            static_cast<int>(thumb_rect.center().x() - 12),
            static_cast<int>(thumb_rect.center().y() - 12),
            24,
            24,
            ph);
    }
    painter->restore();

    painter->setBrush(Qt::NoBrush);
    if (is_selected) {
        painter->setPen(QPen(QColor(tokens_.accent), 2.0));
        painter->drawRoundedRect(thumb_rect.adjusted(-3.0, -3.0, 3.0, 3.0), 12.0, 12.0);
    } else {
        painter->setPen(QPen(QColor(is_hovered ? tokens_.border_strong : tokens_.border), 1.0, is_cut ? Qt::DashLine : Qt::SolidLine));
        painter->drawRoundedRect(thumb_rect, 10.0, 10.0);
    }

    // Top-left Format Badge
    if (prefs_.show_format_badges) {
        const QString fmt_txt = QString::fromLatin1(imageFormatLabel(asset->fmt));
        QFont bf(monoFontFamily());
        bf.setPixelSize(10);
        bf.setWeight(QFont::DemiBold);
        painter->setFont(bf);
        const QFontMetrics bfm(bf);
        const qreal bw = bfm.horizontalAdvance(fmt_txt) + 12.0;
        const QRectF brect(thumb_rect.left() + 7.0, thumb_rect.top() + 7.0, bw, 18.0);
        painter->setPen(Qt::NoPen);
        painter->setBrush(QColor(tokens_.bg_app));
        painter->drawRoundedRect(brect, 5.0, 5.0);
        painter->setPen(QColor(isModelFormat(asset->fmt) ? tokens_.accent : tokens_.text_muted));
        painter->drawText(brect, Qt::AlignCenter, fmt_txt);
    }

    // Top-right Favorite Star
    if (asset->favorite || is_hovered || is_selected) {
        const QRectF sbox(thumb_rect.right() - 25.0, thumb_rect.top() + 5.0, 20.0, 20.0);
        painter->setPen(Qt::NoPen);
        painter->setBrush(tokens_.mode == "light" ? QColor(255, 255, 255, 215) : QColor(12, 16, 24, 185));
        painter->drawRoundedRect(sbox, 5.0, 5.0);
        const QPixmap spm = renderIconPixmap(
            asset->favorite ? QStringLiteral("star_filled") : QStringLiteral("star"),
            13,
            asset->favorite ? tokens_.star_active : tokens_.star_inactive);
        painter->drawPixmap(
            static_cast<int>(sbox.left() + 3.5),
            static_cast<int>(sbox.top() + 3.5),
            13,
            13,
            spm);
    }

    // Bottom-left Source Shield
    if (asset->scope == ScopeKind::Source) {
        const QRectF sh_box(thumb_rect.left() + 6.0, thumb_rect.bottom() - 21.0, 18.0, 16.0);
        QColor sbg(tokens_.source_bg);
        sbg.setAlpha(230);
        painter->setBrush(sbg);
        painter->setPen(QPen(QColor(tokens_.source_border), 0.8));
        painter->drawRoundedRect(sh_box, 4.0, 4.0);
        const QPixmap sh_pm = renderIconPixmap(QStringLiteral("shield"), 11, tokens_.source_fg);
        painter->drawPixmap(
            static_cast<int>(sh_box.left() + 3.5),
            static_cast<int>(sh_box.top() + 2.5),
            11,
            11,
            sh_pm);
    }

    // Footer Two-Line Filename + Optional Dimensions/Size Subtitle
    const int text_w = static_cast<int>(thumb_rect.width());
    QFont nf = option.font;
    nf.setPixelSize(11);
    nf.setWeight(is_selected ? QFont::DemiBold : QFont::Medium);
    painter->setFont(nf);
    painter->setPen(QColor(tokens_.text_primary));
    const QFontMetrics nfm(nf);
    const QString qname = QString::fromUtf8(asset->name_utf8.data(), static_cast<qsizetype>(asset->name_utf8.size()));
    const auto [line1, line2] = wrapFilenameTwoLines(qname, nfm, text_w);
    const qreal name_y = thumb_rect.bottom() + 6.0;
    painter->drawText(QRectF(thumb_rect.left(), name_y, text_w, 15.0), Qt::AlignLeft | Qt::AlignVCenter, line1);
    if (!line2.isEmpty()) {
        painter->drawText(QRectF(thumb_rect.left(), name_y + 15.0, text_w, 15.0), Qt::AlignLeft | Qt::AlignVCenter, line2);
    }

    if (prefs_.show_dimensions_on_card) {
        QFont sf = option.font;
        sf.setPixelSize(10);
        sf.setWeight(QFont::Normal);
        painter->setFont(sf);
        painter->setPen(QColor(tokens_.text_muted));
        QString sub_txt;
        if (asset->width > 0 && asset->height > 0) {
            sub_txt = QStringLiteral("%1×%2 · %3")
                          .arg(asset->width)
                          .arg(asset->height)
                          .arg(QString::fromStdString(formatByteSize(asset->size_bytes)));
        } else {
            sub_txt = QString::fromStdString(formatByteSize(asset->size_bytes));
        }
        const QFontMetrics sfm(sf);
        painter->drawText(
            QRectF(thumb_rect.left(), name_y + 33.0, text_w, 14.0),
            Qt::AlignLeft | Qt::AlignVCenter,
            sfm.elidedText(sub_txt, Qt::ElideRight, text_w));
    }

    // Full-opacity CUT badge overlay
    if (is_cut) {
        painter->setOpacity(1.0);
        const QRectF cut_rect(thumb_rect.right() - 38.0, thumb_rect.bottom() - 21.0, 32.0, 16.0);
        painter->setPen(Qt::NoPen);
        painter->setBrush(QColor(tokens_.warning));
        painter->drawRoundedRect(cut_rect, 4.0, 4.0);
        QFont cf = option.font;
        cf.setPixelSize(9);
        cf.setWeight(QFont::Bold);
        painter->setFont(cf);
        painter->setPen(QColor(0x11, 0x14, 0x1C));
        painter->drawText(cut_rect, Qt::AlignCenter, QStringLiteral("CUT"));
    }

    painter->restore();
}

// ---------------------------------------------------------------------------
// AssetListView
// ---------------------------------------------------------------------------
AssetListView::AssetListView(
    AssetGridModel* model,
    AssetCardDelegate* delegate,
    ThumbnailPipeline* pipeline,
    QWidget* parent)
    : QListView(parent),
      model_(model),
      delegate_(delegate),
      pipeline_(pipeline) {
    setObjectName(QStringLiteral("AssetGridView"));
    setAccessibleName(QStringLiteral("Assets"));
    setAccessibleDescription(QStringLiteral("Arrow keys move, Space opens Quick Look, Enter opens, Ctrl+E sends to the engine, Ctrl+T adds to the tray"));
    setModel(model_);
    setItemDelegate(delegate_);
    setViewMode(QListView::IconMode);
    setResizeMode(QListView::Adjust);
    setMovement(QListView::Static);
    setSelectionMode(QAbstractItemView::ExtendedSelection);
    setSelectionRectVisible(true);
    setUniformItemSizes(true);
    setSpacing(4);
    setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setMouseTracking(true);
    setDragEnabled(true);
    setDragDropMode(QAbstractItemView::DragOnly);
    setDefaultDropAction(Qt::CopyAction);
}

void AssetListView::setThemeTokens(const ThemeTokens& tokens) {
    tokens_ = tokens;
}

void AssetListView::justifyGrid() {
    if (!delegate_) return;
    // In icon mode Qt advances by gridSize + spacing per cell, and wraps when the next cell would reach
    // the edge. Size the cells so a whole number of columns fills the width exactly.
    const QSize card = delegate_->sizeHint(QStyleOptionViewItem(), QModelIndex());
    const int sp = spacing();
    const int avail = viewport()->width() - sp - 2;
    const int base_step = card.width() + 2 * sp + sp;
    if (avail <= 0 || base_step <= 0) return;
    const int cols = std::max(1, avail / base_step);
    const int cell_w = std::max(card.width() + 2 * sp, avail / cols - sp);
    const QSize grid(cell_w, card.height() + 2 * sp);
    if (gridSize() != grid) {
        setGridSize(grid);
        doItemsLayout();  // lay out now so thumbnail scheduling sees the final item rectangles
    }
}

void AssetListView::resizeEvent(QResizeEvent* event) {
    justifyGrid();
    QListView::resizeEvent(event);
}

void AssetListView::mousePressEvent(QMouseEvent* event) {
    pressed_star_id_ = kInvalidAssetId;
    if (event->button() == Qt::LeftButton && event->modifiers() == Qt::NoModifier) {
        const QModelIndex idx = indexAt(event->pos());
        if (idx.isValid() && delegate_ && delegate_->favoriteHitRect(visualRect(idx)).contains(event->pos())) {
            if (const AssetEntry* a = model_->assetAtRow(idx.row())) {
                pressed_star_id_ = a->id;
                event->accept();
                return;
            }
        }
    }
    QListView::mousePressEvent(event);
}

void AssetListView::mouseReleaseEvent(QMouseEvent* event) {
    if (pressed_star_id_ != kInvalidAssetId && event->button() == Qt::LeftButton) {
        const AssetId target = pressed_star_id_;
        pressed_star_id_ = kInvalidAssetId;
        const QModelIndex idx = indexAt(event->pos());
        if (idx.isValid() && delegate_ && delegate_->favoriteHitRect(visualRect(idx)).contains(event->pos())) {
            if (const AssetEntry* a = model_->assetAtRow(idx.row()); a && a->id == target) {
                emit favoriteStarClicked(target);
            }
        }
        event->accept();
        return;
    }
    QListView::mouseReleaseEvent(event);
}

QPixmap AssetListView::buildDragPreviewPixmap(const std::vector<const AssetEntry*>& assets) const {
    QPixmap pm(76 * 2, 76 * 2);
    pm.setDevicePixelRatio(2.0);
    pm.fill(Qt::transparent);
    if (assets.empty()) return pm;

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);

    // 22% translucent card preview so drop targets remain clearly visible underneath
    p.setOpacity(0.22);
    const QRectF card(2.0, 2.0, 72.0, 72.0);
    p.setBrush(QColor(tokens_.bg_card.isEmpty() ? QStringLiteral("#202227") : tokens_.bg_card));
    p.setPen(QPen(QColor(tokens_.border_subtle.isEmpty() ? QStringLiteral("#24272E") : tokens_.border_subtle), 1.5));
    p.drawRoundedRect(card, 10.0, 10.0);

    const QImage img = pipeline_ ? pipeline_->lookupCached(*assets[0], delegate_->thumbBucket()) : QImage{};
    if (!img.isNull()) {
        const QSize sz = img.size().scaled(64, 64, Qt::KeepAspectRatio);
        const QRectF dst(38.0 - sz.width() * 0.5, 38.0 - sz.height() * 0.5, sz.width(), sz.height());
        p.drawImage(dst, img);
    }

    if (assets.size() > 1) {
        p.setOpacity(0.55);
        const QString digits = QString::number(assets.size());
        const qreal pw = std::max<qreal>(20.0, 10.0 + 7.0 * digits.size());
        const QRectF badge(74.0 - pw, 56.0, pw, 18.0);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(tokens_.accent.isEmpty() ? QStringLiteral("#4F8EFF") : tokens_.accent));
        p.drawRoundedRect(badge, 9.0, 9.0);
        QFont f(QStringLiteral("Segoe UI"), 8, QFont::Bold);
        p.setFont(f);
        p.setPen(QColor(255, 255, 255));
        p.drawText(badge, Qt::AlignCenter, digits);
    }
    p.end();
    return pm;
}

void AssetListView::startDrag(Qt::DropActions) {
    const QModelIndexList idxs = selectionModel() ? selectionModel()->selectedIndexes() : QModelIndexList{};
    if (idxs.isEmpty() || !model_) return;

    QMimeData* mime = model_->mimeData(idxs);
    if (!mime) return;

    std::vector<const AssetEntry*> assets;
    assets.reserve(static_cast<std::size_t>(idxs.size()));
    for (const QModelIndex& i : idxs) {
        if (const AssetEntry* a = model_->assetAtRow(i.row())) {
            assets.push_back(a);
        }
    }

    auto* drag = new QDrag(this);
    drag->setMimeData(mime);
    const QPixmap preview = buildDragPreviewPixmap(assets);
    drag->setPixmap(preview);
    drag->setHotSpot(QPoint(38, 38));
    drag->exec(Qt::CopyAction, Qt::CopyAction);
}

// ---------------------------------------------------------------------------
// AssetGridPanel
// ---------------------------------------------------------------------------
AssetGridPanel::AssetGridPanel(
    AssetGridModel* model,
    ThumbnailPipeline* pipeline,
    QWidget* parent)
    : QWidget(parent),
      model_(model),
      pipeline_(pipeline) {
    setAcceptDrops(true);

    stack_ = new QStackedLayout(this);
    stack_->setContentsMargins(0, 0, 0, 0);

    delegate_ = new AssetCardDelegate(model_, pipeline_, this);
    list_view_ = new AssetListView(model_, delegate_, pipeline_, this);
    v_scroll_ = new FluidScrollBar(Qt::Vertical, list_view_);
    list_view_->setVerticalScrollBar(v_scroll_);
    list_view_->setContextMenuPolicy(Qt::CustomContextMenu);

    stack_->addWidget(list_view_);

    // Contextual Empty State Page
    empty_widget_ = new QWidget(this);
    auto* ev = new QVBoxLayout(empty_widget_);
    ev->setContentsMargins(24, 24, 24, 24);
    ev->setSpacing(10);
    ev->addStretch(1);

    empty_icon_ = new QLabel(empty_widget_);
    empty_icon_->setAlignment(Qt::AlignCenter);
    ev->addWidget(empty_icon_, 0, Qt::AlignHCenter);

    empty_title_ = new QLabel(empty_widget_);
    empty_title_->setAlignment(Qt::AlignCenter);
    QFont tf = empty_title_->font();
    tf.setPixelSize(16);
    tf.setWeight(QFont::DemiBold);
    empty_title_->setFont(tf);
    ev->addWidget(empty_title_, 0, Qt::AlignHCenter);

    empty_desc_ = new QLabel(empty_widget_);
    empty_desc_->setProperty("role", QStringLiteral("secondary"));
    empty_desc_->setWordWrap(true);
    // A word-wrapped label placed with an alignment flag only gets its one-line size hint, which cut the text off
    // mid-sentence. A fixed width plus a height computed for that width (see setEmptyState) shows every line.
    empty_desc_->setFixedWidth(380);
    empty_desc_->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
    ev->addWidget(empty_desc_, 0, Qt::AlignHCenter);

    empty_btn_ = new QPushButton(empty_widget_);
    empty_btn_->setProperty("variant", QStringLiteral("primary"));
    connect(empty_btn_, &QPushButton::clicked, this, [this]() {
        emit emptyStateActionTriggered(empty_kind_);
    });
    ev->addSpacing(4);
    ev->addWidget(empty_btn_, 0, Qt::AlignHCenter);
    ev->addStretch(1);

    stack_->addWidget(empty_widget_);

    viewport_timer_.setSingleShot(true);
    viewport_timer_.setInterval(16);
    connect(&viewport_timer_, &QTimer::timeout, this, &AssetGridPanel::flushViewportThumbnailRequests);

    connect(v_scroll_, &QScrollBar::valueChanged, this, [this]() { scheduleViewportThumbnails(); });
    connect(model_, &QAbstractItemModel::modelReset, this, [this]() { scheduleViewportThumbnails(); });

    connect(list_view_->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this]() {
        emit selectionChangedSignal();
    });
    connect(list_view_, &QListView::doubleClicked, this, [this](const QModelIndex& idx) {
        if (const AssetEntry* a = model_->assetAtRow(idx.row())) {
            emit assetActivated(a->id);
        }
    });
    connect(list_view_, &AssetListView::favoriteStarClicked, this, &AssetGridPanel::favoriteToggleRequested);
    connect(list_view_, &QWidget::customContextMenuRequested, this, &AssetGridPanel::showContextMenu);
}

void AssetGridPanel::setAppearance(const ThemeTokens& tokens, const UserPreferences& prefs) {
    tokens_ = tokens;
    prefs_ = prefs;
    delegate_->setAppearance(tokens, prefs);
    list_view_->setThemeTokens(tokens);
    list_view_->justifyGrid();
    v_scroll_->setThemeTokens(tokens, isReducedMotionActive(prefs));
    setEmptyState(empty_kind_);
    list_view_->doItemsLayout();
    list_view_->viewport()->update();
    scheduleViewportThumbnails();
}

QPixmap AssetGridPanel::emptyIllustration(const QString& glyph) const {
    // A soft tile with a dashed outline and the glyph in the accent colour, like the empty drop zone in the design.
    const qreal dpr = devicePixelRatioF();
    QPixmap pm(QSize(96, 96) * dpr);
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setBrush(QColor(tokens_.bg_surface));
    QPen pen(QColor(tokens_.border_strong), 1.4, Qt::DashLine);
    pen.setDashPattern({4.0, 3.0});
    p.setPen(pen);
    p.drawRoundedRect(QRectF(4.5, 4.5, 87, 87), 18, 18);
    p.drawPixmap(QRect(28, 28, 40, 40), renderIconPixmap(glyph, 40, tokens_.accent));
    return pm;
}

void AssetGridPanel::setEmptyState(EmptyStateKind kind) {
    empty_kind_ = kind;
    if (kind == EmptyStateKind::None) {
        stack_->setCurrentWidget(list_view_);
        return;
    }

    const char* glyph = kind == EmptyStateKind::NoFilterMatches   ? "filter"
                        : kind == EmptyStateKind::NoSourcesLinked ? "source_folder"
                        : kind == EmptyStateKind::NoProject       ? "workspace"
                                                                  : "folder";
    empty_icon_->setPixmap(emptyIllustration(QString::fromLatin1(glyph)));
    switch (kind) {
        case EmptyStateKind::NoProject:
            empty_title_->setText(QStringLiteral("No Project Selected"));
            empty_desc_->setText(QStringLiteral("Create a project with a dedicated Workspace folder and optional protected Source packs to begin organizing."));
            empty_btn_->setText(QStringLiteral("New Project"));
            break;
        case EmptyStateKind::NoFilterMatches:
            empty_title_->setText(QStringLiteral("No matching assets"));
            empty_desc_->setText(QStringLiteral("No assets match the active search query or filter criteria."));
            empty_btn_->setText(QStringLiteral("Clear All Filters"));
            break;
        case EmptyStateKind::NoSourcesLinked:
            empty_title_->setText(QStringLiteral("No Source folders linked"));
            empty_desc_->setText(QStringLiteral("Link downloaded asset pack folders as protected Sources, or switch back to your editable Workspace."));
            empty_btn_->setText(QStringLiteral("Show Workspace"));
            break;
        case EmptyStateKind::EmptyFolder:
        default:
            empty_title_->setText(QStringLiteral("This folder is empty"));
            empty_desc_->setText(QStringLiteral("Drag files in from File Explorer, paste with Ctrl+V, or press Import below."));
            empty_btn_->setText(QStringLiteral("Browse All Assets"));
            break;
    }
    empty_desc_->setFixedHeight(empty_desc_->heightForWidth(empty_desc_->width()));
    stack_->setCurrentWidget(empty_widget_);
}

void AssetGridPanel::scheduleViewportThumbnails() {
    if (!viewport_timer_.isActive()) {
        viewport_timer_.start();
    }
}

void AssetGridPanel::flushViewportThumbnailRequests() {
    if (!model_ || !pipeline_ || model_->rowCount() == 0 || !list_view_->isVisible()) {
        return;
    }

    const QRect vp = list_view_->viewport()->rect();
    if (!vp.isValid() || vp.height() <= 0) return;

    const QRect prefetch_vp = vp.adjusted(0, -vp.height(), 0, vp.height() * 2);
    const std::uint16_t bucket = delegate_->thumbBucket();

    std::vector<ThumbnailRequest> visible_reqs;
    std::vector<ThumbnailRequest> prefetch_reqs;
    visible_reqs.reserve(64);
    prefetch_reqs.reserve(128);

    const int total = model_->rowCount();
    // Rows are laid out in reading order, so visualRect(row).bottom() is non-decreasing: binary-search the
    // first row that reaches the prefetch window instead of walking every row from 0 on each scroll tick
    // (that was O(N) per scroll event and noticeable at the bottom of 20k+ asset folders).
    int lo = 0;
    int hi = total;
    while (lo < hi) {
        const int mid = lo + (hi - lo) / 2;
        if (list_view_->visualRect(model_->index(mid, 0)).bottom() < prefetch_vp.top()) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    for (int r = lo; r < total; ++r) {
        const QModelIndex idx = model_->index(r, 0);
        const QRect rect = list_view_->visualRect(idx);
        if (rect.bottom() < prefetch_vp.top()) continue;
        if (rect.top() > prefetch_vp.bottom()) break;

        const AssetEntry* a = model_->assetAtRow(r);
        // Online-only cloud files are never auto-decoded: reading them would download the whole library.
        if (!a || a->decode_failed || a->online_only || pipeline_->isCached(*a, bucket)) {
            continue;
        }

        ThumbnailRequest req;
        req.asset_id = a->id;
        req.path = a->path;
        req.path_cf = a->path_cf;
        req.identity = a->identity;
        req.size_bytes = a->size_bytes;
        req.mtime_100ns = a->mtime_100ns;
        req.bucket_px = bucket;

        if (vp.intersects(rect)) {
            req.priority = ThumbnailPriority::VisibleViewport;
            visible_reqs.push_back(std::move(req));
        } else {
            req.priority = ThumbnailPriority::PrefetchNearby;
            prefetch_reqs.push_back(std::move(req));
        }
    }

    if (!visible_reqs.empty() || !prefetch_reqs.empty()) {
        pipeline_->submitViewportRequests(visible_reqs, prefetch_reqs);
    }
}

std::vector<AssetId> AssetGridPanel::selectedAssetIds() const {
    std::vector<AssetId> out;
    if (!list_view_->selectionModel()) return out;
    QModelIndexList idxs = list_view_->selectionModel()->selectedIndexes();
    std::sort(idxs.begin(), idxs.end(), [](const QModelIndex& a, const QModelIndex& b) {
        return a.row() < b.row();
    });
    out.reserve(static_cast<std::size_t>(idxs.size()));
    for (const QModelIndex& idx : idxs) {
        if (const AssetEntry* a = model_->assetAtRow(idx.row())) {
            out.push_back(a->id);
        }
    }
    return out;
}

std::vector<AssetEntry> AssetGridPanel::selectedAssets() const {
    std::vector<AssetEntry> out;
    if (!list_view_->selectionModel()) return out;
    QModelIndexList idxs = list_view_->selectionModel()->selectedIndexes();
    std::sort(idxs.begin(), idxs.end(), [](const QModelIndex& a, const QModelIndex& b) {
        return a.row() < b.row();
    });
    out.reserve(static_cast<std::size_t>(idxs.size()));
    for (const QModelIndex& idx : idxs) {
        if (const AssetEntry* a = model_->assetAtRow(idx.row())) {
            out.push_back(*a);
        }
    }
    return out;
}

void AssetGridPanel::restoreSelectedAssetIds(const std::vector<AssetId>& ids) {
    if (!list_view_->selectionModel()) return;
    const QItemSelection sel = model_->buildSelectionForAssetIds(ids);
    list_view_->selectionModel()->select(sel, QItemSelectionModel::ClearAndSelect);
}

void AssetGridPanel::restoreSelectedPathsCaseFolded(const std::unordered_set<std::wstring>& paths_cf) {
    if (!list_view_->selectionModel()) return;
    const QItemSelection sel = model_->buildSelectionForPathsCaseFolded(paths_cf);
    list_view_->selectionModel()->select(sel, QItemSelectionModel::ClearAndSelect);
}

void AssetGridPanel::dragEnterEvent(QDragEnterEvent* event) {
    if (event->source() != list_view_ && event->mimeData() && event->mimeData()->hasUrls()) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        return;
    }
    event->ignore();
}

void AssetGridPanel::dragMoveEvent(QDragMoveEvent* event) {
    if (event->source() != list_view_ && event->mimeData() && event->mimeData()->hasUrls()) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        return;
    }
    event->ignore();
}

void AssetGridPanel::dropEvent(QDropEvent* event) {
    if (event->source() == list_view_ || !event->mimeData() || !event->mimeData()->hasUrls()) {
        event->ignore();
        return;
    }
    std::vector<std::wstring> paths;
    for (const QUrl& u : event->mimeData()->urls()) {
        if (u.isLocalFile()) {
            paths.push_back(platform::normalizeSeparators(u.toLocalFile().toStdWString()));
        }
    }
    if (!paths.empty()) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        emit externalFilesDropped(paths);
    } else {
        event->ignore();
    }
}

void AssetGridPanel::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    scheduleViewportThumbnails();
}

void AssetGridPanel::showContextMenu(const QPoint& pos) {
    bool can_paste = false;
    bool can_undo = false;
    std::vector<CollectionItem> collections;
    emit contextMenuAboutToShow(can_paste, can_undo, collections);

    const QModelIndex clicked = list_view_->indexAt(pos);
    QMenu menu(this);

    if (!clicked.isValid()) {
        QAction* act_paste = menu.addAction(
            renderIcon(QStringLiteral("paste"), 14, tokens_.icon_secondary),
            QStringLiteral("Paste Here\tCtrl+V"));
        act_paste->setEnabled(can_paste);
        connect(act_paste, &QAction::triggered, this, &AssetGridPanel::pasteRequested);

        QAction* act_nf = menu.addAction(
            renderIcon(QStringLiteral("new_folder"), 14, tokens_.icon_secondary),
            QStringLiteral("New Folder..."));
        connect(act_nf, &QAction::triggered, this, &AssetGridPanel::newFolderRequested);

        menu.addSeparator();

        QAction* act_undo = menu.addAction(
            renderIcon(QStringLiteral("undo"), 14, tokens_.icon_secondary),
            QStringLiteral("Undo\tCtrl+Z"));
        act_undo->setEnabled(can_undo);
        connect(act_undo, &QAction::triggered, this, &AssetGridPanel::undoRequested);

        menu.exec(list_view_->viewport()->mapToGlobal(pos));
        return;
    }

    if (!list_view_->selectionModel()->isSelected(clicked)) {
        list_view_->selectionModel()->select(clicked, QItemSelectionModel::ClearAndSelect);
    }

    const auto selected = selectedAssets();
    if (selected.empty()) return;

    std::vector<AssetId> ids;
    ids.reserve(selected.size());
    bool any_source = false;
    for (const auto& a : selected) {
        ids.push_back(a.id);
        if (a.scope == ScopeKind::Source) any_source = true;
    }

    {
        QAction* act_ql = menu.addAction(renderIcon(QStringLiteral("search"), 14, tokens_.icon_secondary),
                                         QStringLiteral("Quick Look\tSpace"));
        connect(act_ql, &QAction::triggered, this, &AssetGridPanel::quickLookRequested);
        QAction* act_open = menu.addAction(QStringLiteral("Open in Default App\tCtrl+Enter"));
        connect(act_open, &QAction::triggered, this, &AssetGridPanel::openExternallyRequested);
        if (selected.size() == 1) {
            const AssetId rid = selected[0].id;
            QAction* act_rev = menu.addAction(QStringLiteral("Show in Explorer"));
            connect(act_rev, &QAction::triggered, this, [this, rid]() { emit revealRequested(rid); });
            QAction* act_sim = menu.addAction(renderIcon(QStringLiteral("compare"), 14, tokens_.icon_secondary),
                                              QStringLiteral("Find Visually Similar"));
            connect(act_sim, &QAction::triggered, this, [this, rid]() { emit findSimilarRequested(rid); });
            QAction* act_smart = menu.addAction(QStringLiteral("Find Similar (Smart Search)"));
            connect(act_smart, &QAction::triggered, this, [this, rid]() { emit smartSimilarRequested(rid); });
        }
        if (!engine_targets_.isEmpty()) {
            QMenu* send_menu = menu.addMenu(QStringLiteral("Send to Engine"));
            for (int k = 0; k < engine_targets_.size(); ++k) {
                QAction* ea = send_menu->addAction(engine_targets_[k]);
                if (k == 0) ea->setShortcut(QKeySequence(QStringLiteral("Ctrl+E")));
                connect(ea, &QAction::triggered, this, [this, k]() { emit sendToEngineRequested(k); });
            }
        }
        {
            int blends = 0;
            for (const auto& a : selected) {
                const std::wstring& n = a.name;
                blends += n.size() > 6 && platform::caseFold(n.substr(n.size() - 6)) == L".blend" ? 1 : 0;
            }
            if (blends > 0) {
                QAction* ue = menu.addAction(renderIcon(QStringLiteral("export"), 14, tokens_.icon_secondary),
                                             blends == 1 ? QStringLiteral("Convert for Unreal Engine…") : QStringLiteral("Convert %1 .blend Files for Unreal…").arg(blends));
                ue->setToolTip(QStringLiteral("Export as FBX that Unreal imports at the right size, with collision, rigs and textures"));
                connect(ue, &QAction::triggered, this, [this]() { emit toolRequested(QStringLiteral("blend_unreal")); });
            }
        }
        {
            QMenu* tools = menu.addMenu(QStringLiteral("Tools"));
            auto tool = [this, tools](const QString& label, const QString& id, bool enabled, const QString& shortcut = {}) {
                QAction* a = tools->addAction(label);
                a->setEnabled(enabled);
                if (!shortcut.isEmpty()) a->setShortcut(QKeySequence(shortcut));
                connect(a, &QAction::triggered, this, [this, id]() { emit toolRequested(id); });
            };
            const bool single_image = selected.size() == 1 && !isNonImageFormat(selected[0].fmt.load());
            tool(QStringLiteral("Add to Selection Tray"), QStringLiteral("tray_add"), true, QStringLiteral("Ctrl+T"));
            tool(QStringLiteral("Compare Side by Side"), QStringLiteral("compare"), selected.size() >= 2 && selected.size() <= 4);
            tool(QStringLiteral("Export Contact Sheet..."), QStringLiteral("contact_sheet"), true);
            tool(QStringLiteral("Build Atlas..."), QStringLiteral("atlas"), selected.size() >= 2);
            tool(QStringLiteral("Sheet to Animation (Godot, Unity, Unreal)..."), QStringLiteral("sprite_frames"), single_image);
            tool(QStringLiteral("Nine-slice Tester..."), QStringLiteral("nine_slice"), single_image);
            tool(QStringLiteral("Tileset Test Canvas..."), QStringLiteral("tileset"), single_image);
            tool(QStringLiteral("Animation Alignment..."), QStringLiteral("alignment"), single_image);
            tool(QStringLiteral("Make Variant (2×, outline, palette)..."), QStringLiteral("variant"), single_image);
            tool(QStringLiteral("Version History..."), QStringLiteral("versions"), selected.size() == 1, QStringLiteral("Ctrl+Shift+H"));
            tool(QStringLiteral("Where Is This Used? (Godot)"), QStringLiteral("usage"), selected.size() == 1);
            tool(QStringLiteral("Export Review Package..."), QStringLiteral("review_export"), true);
            tool(QStringLiteral("Export (Folder or ZIP)..."), QStringLiteral("export"), true, QStringLiteral("Ctrl+Shift+X"));
            tools->addSeparator();
            tool(QStringLiteral("Open in Editor"), QStringLiteral("open_editor"), true, QStringLiteral("Ctrl+Shift+E"));
            tool(QStringLiteral("Choose Editor for This Type..."), QStringLiteral("choose_editor"), true);
            tool(QStringLiteral("Validate Against a Rule..."), QStringLiteral("validate"), true);
        }
        QMenu* ref_menu = menu.addMenu(renderIcon(QStringLiteral("copy"), 14, tokens_.icon_secondary),
                                       QStringLiteral("Copy Reference"));
        const QStringList ref_labels = {QStringLiteral("Full Path"), QStringLiteral("Project-Relative Path"),
                                        QStringLiteral("Godot res:// Path"), QStringLiteral("Credit Line"),
                                        QStringLiteral("Original Source Path")};
        for (int k = 0; k < ref_labels.size(); ++k) {
            QAction* ra = ref_menu->addAction(ref_labels[k]);
            connect(ra, &QAction::triggered, this, [this, k]() { emit copyReferenceRequested(k); });
        }
        if (selected.size() == 1) {
            const AssetId rid = selected[0].id;
            if (selected[0].scope == ScopeKind::Source) {
                QAction* act_pack = menu.addAction(QStringLiteral("Pack Info && License..."));
                connect(act_pack, &QAction::triggered, this, [this, rid]() { emit packInfoRequested(rid); });
            } else {
                QAction* act_origin = menu.addAction(QStringLiteral("Show Original in Source"));
                connect(act_origin, &QAction::triggered, this, [this, rid]() { emit showOriginRequested(rid); });
            }
            QAction* act_cred = menu.addAction(QStringLiteral("Credits for This Asset..."));
            connect(act_cred, &QAction::triggered, this, [this, rid]() { emit assetCreditsRequested(rid); });
        }
        QAction* act_credits = menu.addAction(QStringLiteral("Export Credits for Selection..."));
        connect(act_credits, &QAction::triggered, this, &AssetGridPanel::exportCreditsRequested);
        menu.addSeparator();
    }

    if (selected.size() == 1) {
        const bool is_fav = selected[0].favorite;
        QAction* act_fav = menu.addAction(
            renderIcon(is_fav ? QStringLiteral("star_filled") : QStringLiteral("star"), 14, tokens_.star_active),
            is_fav ? QStringLiteral("Remove from Favorites") : QStringLiteral("Add to Favorites"));
        const AssetId fid = selected[0].id;
        connect(act_fav, &QAction::triggered, this, [this, fid]() { emit favoriteToggleRequested(fid); });
    }

    QMenu* col_menu = menu.addMenu(
        renderIcon(QStringLiteral("collection"), 14, tokens_.icon_secondary),
        QStringLiteral("Add to Collection"));
    if (collections.empty()) {
        QAction* none_act = col_menu->addAction(QStringLiteral("No collections yet"));
        none_act->setEnabled(false);
    } else {
        for (const auto& col : collections) {
            QAction* ca = col_menu->addAction(QString::fromStdString(col.name));
            const std::string cid = col.id;
            connect(ca, &QAction::triggered, this, [this, ids, cid]() {
                emit addToCollectionRequested(ids, cid);
            });
        }
    }

    QAction* act_tag = menu.addAction(
        renderIcon(QStringLiteral("tag"), 14, tokens_.icon_secondary),
        QStringLiteral("Add Tag..."));
    connect(act_tag, &QAction::triggered, this, [this, ids]() { emit addTagDialogRequested(ids); });

    menu.addSeparator();

    QAction* act_copy = menu.addAction(
        renderIcon(QStringLiteral("copy"), 14, tokens_.icon_secondary),
        QStringLiteral("Copy\tCtrl+C"));
    connect(act_copy, &QAction::triggered, this, &AssetGridPanel::copyRequested);

    QAction* act_cut = menu.addAction(
        renderIcon(QStringLiteral("cut"), 14, tokens_.icon_secondary),
        QStringLiteral("Cut\tCtrl+X"));
    connect(act_cut, &QAction::triggered, this, &AssetGridPanel::cutRequested);

    if (selected.size() == 1) {
        QAction* act_ren = menu.addAction(
            renderIcon(QStringLiteral("rename"), 14, tokens_.icon_secondary),
            QStringLiteral("Rename\tF2"));
        connect(act_ren, &QAction::triggered, this, &AssetGridPanel::renameSingleRequested);
    } else {
        QAction* act_bren = menu.addAction(
            renderIcon(QStringLiteral("rename"), 14, tokens_.icon_secondary),
            QStringLiteral("Batch Rename..."));
        connect(act_bren, &QAction::triggered, this, &AssetGridPanel::batchRenameRequested);
    }

    if (any_source) {
        std::vector<AssetId> src_ids;
        for (const auto& a : selected) {
            if (a.scope == ScopeKind::Source) src_ids.push_back(a.id);
        }
        QAction* act_hide = menu.addAction(
            renderIcon(QStringLiteral("eye_off"), 14, tokens_.icon_secondary),
            QStringLiteral("Remove from Library (Hide)"));
        connect(act_hide, &QAction::triggered, this, [this, src_ids]() {
            emit hideFromLibraryRequested(src_ids);
        });
    }

    QAction* act_del = menu.addAction(
        renderIcon(QStringLiteral("trash"), 14, tokens_.danger),
        any_source ? QStringLiteral("Move to Recycle Bin\tDel") : QStringLiteral("Delete / Recycle\tDel"));
    connect(act_del, &QAction::triggered, this, &AssetGridPanel::deleteRequested);

    menu.exec(list_view_->viewport()->mapToGlobal(pos));
}

}  // namespace iao::ui
