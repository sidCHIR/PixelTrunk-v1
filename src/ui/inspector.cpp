#include "ui/inspector.hpp"
#include <QMenu>
#include "core/model_loader.hpp"
#include "core/audio.hpp"
#include "core/font_preview.hpp"
#include <QLocale>
#include "platform/windows_platform.hpp"
#include "ui/icons.hpp"

#include <QClipboard>
#include <QPlainTextEdit>
#include <QDateTime>
#include <QEasingCurve>
#include <QGuiApplication>
#include <QApplication>
#include <QPointer>
#include <QThreadPool>
#include <QFontMetrics>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QPainter>
#include <QPainterPath>
#include <QScrollArea>
#include <QStyle>
#include <QVBoxLayout>

#include <algorithm>
#include <filesystem>
#include <set>

namespace iao::ui {

namespace {

constexpr std::uint16_t kInspectorBucketPx = 512;

QString insertZeroWidthBreaks(const QString& text) {
    QString out;
    out.reserve(text.size() + 8);
    for (QChar ch : text) {
        out.push_back(ch);
        if (ch == u'_' || ch == u'-' || ch == u'\\' || ch == u'/') {
            out.push_back(QChar(0x200B));
        }
    }
    return out;
}

void clearFlow(QLayout* layout, QWidget* keep = nullptr) {
    if (!layout) return;
    while (QLayoutItem* it = layout->takeAt(0)) {
        if (QWidget* w = it->widget(); w && w != keep) w->deleteLater();
        delete it;
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// PreviewCanvas (Async 512px ThumbnailPipeline — zero disk I/O in paintEvent!)
// ---------------------------------------------------------------------------
PreviewCanvas::PreviewCanvas(ThumbnailPipeline* pipeline, QWidget* parent)
    : QWidget(parent), pipeline_(pipeline) {
    setMinimumHeight(215);
    setMaximumHeight(250);
    fade_anim_ = new QPropertyAnimation(this, "fadeOpacity", this);
    fade_anim_->setDuration(140);
    fade_anim_->setEasingCurve(QEasingCurve::OutCubic);
}

void PreviewCanvas::setAppearance(const ThemeTokens& tokens, bool show_checkerboard, bool reduced_motion) {
    tokens_ = tokens;
    show_checkerboard_ = show_checkerboard;
    reduced_motion_ = reduced_motion;
    update();
}

void PreviewCanvas::setFadeOpacity(qreal v) {
    fade_opacity_ = std::clamp(v, 0.0, 1.0);
    update();
}

void PreviewCanvas::setAsset(const AssetEntry* asset) {
    if (!asset) {
        current_asset_.reset();
        cached_preview_ = QImage{};
        update();
        return;
    }

    const bool changed_asset = (!current_asset_.has_value() || current_asset_->id != asset->id);
    current_asset_ = *asset;

    if (pipeline_) {
        cached_preview_ = pipeline_->lookupCached(*asset, kInspectorBucketPx);
        if (cached_preview_.isNull()) {
            // Fall back immediately to any already-decoded card thumbnail while 512px decodes asynchronously
            for (const std::uint16_t b : {std::uint16_t{384}, std::uint16_t{256}, std::uint16_t{160}}) {
                cached_preview_ = pipeline_->lookupCached(*asset, b);
                if (!cached_preview_.isNull()) break;
            }
            // Selecting an asset is an explicit request, so online-only cloud files are fetched here.
            if (!asset->decode_failed) {
                ThumbnailRequest req;
                req.asset_id = asset->id;
                req.path = asset->path;
                req.path_cf = asset->path_cf;
                req.identity = asset->identity;
                req.size_bytes = asset->size_bytes;
                req.mtime_100ns = asset->mtime_100ns;
                req.bucket_px = kInspectorBucketPx;
                req.priority = ThumbnailPriority::InspectorPreview;
                pipeline_->submitSingle(req);
            }
        }
    }

    if (changed_asset && !reduced_motion_) {
        fade_anim_->stop();
        fade_opacity_ = 0.65;
        fade_anim_->setStartValue(0.65);
        fade_anim_->setEndValue(1.0);
        fade_anim_->start();
    } else {
        fade_opacity_ = 1.0;
    }
    update();
}

void PreviewCanvas::notifyThumbnailsReady() {
    if (!current_asset_.has_value() || !pipeline_) return;
    const QImage hi = pipeline_->lookupCached(*current_asset_, kInspectorBucketPx);
    if (!hi.isNull()) {
        cached_preview_ = hi;
        update();
    }
}

void PreviewCanvas::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);

    const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    QPainterPath clip;
    clip.addRoundedRect(box, 10.0, 10.0);

    p.save();
    p.setClipPath(clip);
    if (current_asset_.has_value() && current_asset_->has_alpha && show_checkerboard_) {
        drawCheckerboard(&p, box, QColor(tokens_.checker_a), QColor(tokens_.checker_b), 11);
    } else {
        p.fillRect(box, QColor(tokens_.bg_input.isEmpty() ? QStringLiteral("#131418") : tokens_.bg_input));
    }

    if (!current_asset_.has_value()) {
        const QPixmap ph = renderIconPixmap(QStringLiteral("grid"), 32, tokens_.icon_muted);
        p.drawPixmap(static_cast<int>(box.center().x() - 16), static_cast<int>(box.center().y() - 16), 32, 32, ph);
    } else if (!cached_preview_.isNull()) {
        p.setOpacity(fade_opacity_);
        const QRectF avail = box.adjusted(10.0, 10.0, -10.0, -10.0);
        const QSizeF isz = cached_preview_.size();
        if (isz.width() > 0 && isz.height() > 0) {
            const qreal sc = std::min({avail.width() / isz.width(), avail.height() / isz.height(), 6.0});
            const qreal dw = isz.width() * sc;
            const qreal dh = isz.height() * sc;
            const QRectF dst(avail.center().x() - dw * 0.5, avail.center().y() - dh * 0.5, dw, dh);
            if (sc >= 2.0 && current_asset_->width > 0 && current_asset_->width <= 64 && current_asset_->height <= 64) {
                p.setRenderHint(QPainter::SmoothPixmapTransform, false);
            }
            p.drawImage(dst, cached_preview_);
        }
        p.setOpacity(1.0);
    } else if (current_asset_->decode_failed) {
        const QPixmap warn = renderIconPixmap(QStringLiteral("shield"), 28, tokens_.warning);
        p.drawPixmap(static_cast<int>(box.center().x() - 14), static_cast<int>(box.center().y() - 14), 28, 28, warn);
    }

    // Bottom-right overlay pill
    if (current_asset_.has_value()) {
        QString overlay_txt;
        if (current_asset_->decode_failed) {
            overlay_txt = QStringLiteral("UNSUPPORTED");
        } else if (current_asset_->width > 0 && current_asset_->height > 0) {
            overlay_txt = QStringLiteral("%1×%2 · %3")
                              .arg(current_asset_->width)
                              .arg(current_asset_->height)
                              .arg(current_asset_->has_alpha ? QStringLiteral("RGBA") : QStringLiteral("RGB"));
        }
        if (!overlay_txt.isEmpty()) {
            QFont of = font();
            of.setPixelSize(10);
            of.setWeight(QFont::Bold);
            p.setFont(of);
            const QFontMetrics ofm(of);
            const qreal pw = ofm.horizontalAdvance(overlay_txt) + 14.0;
            const QRectF prect(box.right() - pw - 8.0, box.bottom() - 26.0, pw, 18.0);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(12, 16, 24, 195));
            p.drawRoundedRect(prect, 5.0, 5.0);
            p.setPen(QColor(0xED, 0xF2, 0xFA));
            p.drawText(prect, Qt::AlignCenter, overlay_txt);
        }
    }
    p.restore();

    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(QColor(tokens_.border_subtle.isEmpty() ? QStringLiteral("#24272E") : tokens_.border_subtle), 1.0));
    p.drawRoundedRect(box, 10.0, 10.0);
}

// ---------------------------------------------------------------------------
// InspectorPanel
// ---------------------------------------------------------------------------
InspectorPanel::InspectorPanel(ThumbnailPipeline* pipeline, QWidget* parent)
    : QFrame(parent) {
    setObjectName(QStringLiteral("InspectorPanel"));
    setMinimumWidth(250);
    setMaximumWidth(440);

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    // Header
    auto* hdr = new QHBoxLayout();
    hdr->setContentsMargins(12, 10, 12, 6);
    hdr->setSpacing(6);
    auto* title = new QLabel(QStringLiteral("Inspector"), this);
    title->setProperty("role", QStringLiteral("section-title"));
    hdr->addWidget(title, 1);

    checker_btn_ = new QToolButton(this);
    checker_btn_->setProperty("variant", QStringLiteral("ghost"));
    checker_btn_->setProperty("iconOnly", QStringLiteral("true"));
    checker_btn_->setFixedSize(26, 26);
    checker_btn_->setIconSize(QSize(14, 14));
    checker_btn_->setCheckable(true);
    checker_btn_->setChecked(true);
    checker_btn_->setToolTip(QStringLiteral("Toggle Alpha Checkerboard"));
    connect(checker_btn_, &QToolButton::toggled, this, [this](bool checked) {
        if (!suppress_signals_) emit checkerboardToggled(checked);
    });
    hdr->addWidget(checker_btn_);

    fav_btn_ = new QToolButton(this);
    fav_btn_->setProperty("variant", QStringLiteral("ghost"));
    fav_btn_->setProperty("iconOnly", QStringLiteral("true"));
    fav_btn_->setFixedSize(26, 26);
    fav_btn_->setIconSize(QSize(15, 15));
    fav_btn_->setEnabled(false);
    fav_btn_->setToolTip(QStringLiteral("Toggle Favorite"));
    connect(fav_btn_, &QToolButton::clicked, this, [this]() {
        if (!selected_ids_.empty()) {
            emit setFavoriteRequested(selected_ids_, !all_selected_favorite_);
        }
    });
    hdr->addWidget(fav_btn_);
    outer->addLayout(hdr);

    // Scrollable Body
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    v_scroll_ = new FluidScrollBar(Qt::Vertical, scroll);
    scroll->setVerticalScrollBar(v_scroll_);

    auto* content = new QWidget(scroll);
    content->setObjectName(QStringLiteral("ScrollContent"));
    auto* body = new QVBoxLayout(content);
    body->setContentsMargins(12, 4, 12, 14);
    body->setSpacing(10);

    canvas_ = new PreviewCanvas(pipeline, content);
    body->addWidget(canvas_);

    filename_lbl_ = new QLabel(QStringLiteral("No asset selected"), content);
    filename_lbl_->setWordWrap(true);
    filename_lbl_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    QFont nf = filename_lbl_->font();
    nf.setPixelSize(14);
    nf.setWeight(QFont::DemiBold);
    filename_lbl_->setFont(nf);
    body->addWidget(filename_lbl_);

    scope_pill_ = new QFrame(content);
    scope_pill_->setObjectName(QStringLiteral("ScopePill"));
    scope_pill_->setVisible(false);
    auto* splay = new QHBoxLayout(scope_pill_);
    splay->setContentsMargins(8, 4, 8, 4);
    splay->setSpacing(5);
    scope_icon_ = new QLabel(scope_pill_);
    scope_text_ = new QLabel(scope_pill_);
    splay->addWidget(scope_icon_, 0);
    splay->addWidget(scope_text_, 1);
    body->addWidget(scope_pill_);

    // Metadata CardBox
    auto* meta_card = new QFrame(content);
    meta_card->setObjectName(QStringLiteral("CardBox"));
    auto* mgrid = new QGridLayout(meta_card);
    mgrid->setContentsMargins(10, 9, 10, 9);
    mgrid->setHorizontalSpacing(10);
    mgrid->setVerticalSpacing(6);

    auto addMetaRow = [&](int row, const QString& key, QLabel*& val_out) {
        auto* kl = new QLabel(key, meta_card);
        kl->setProperty("role", QStringLiteral("muted"));
        val_out = new QLabel(QStringLiteral("—"), meta_card);
        val_out->setWordWrap(true);
        val_out->setTextInteractionFlags(Qt::TextSelectableByMouse);
        mgrid->addWidget(kl, row, 0, Qt::AlignTop);
        mgrid->addWidget(val_out, row, 1);
    };

    addMetaRow(0, QStringLiteral("Dimensions"), val_dims_);
    addMetaRow(1, QStringLiteral("Format"), val_format_);
    addMetaRow(2, QStringLiteral("File Size"), val_size_);
    key_dims_ = qobject_cast<QLabel*>(mgrid->itemAtPosition(0, 0)->widget());
    key_format_ = qobject_cast<QLabel*>(mgrid->itemAtPosition(1, 0)->widget());
    addMetaRow(3, QStringLiteral("Modified"), val_modified_);
    addMetaRow(4, QStringLiteral("SHA-256"), val_hash_);
    val_hash_->setProperty("role", QStringLiteral("mono"));
    key_size_ = qobject_cast<QLabel*>(mgrid->itemAtPosition(2, 0)->widget());
    key_modified_ = qobject_cast<QLabel*>(mgrid->itemAtPosition(3, 0)->widget());
    key_hash_ = qobject_cast<QLabel*>(mgrid->itemAtPosition(4, 0)->widget());

    // Path rows: full path and path relative to its Workspace/Source root, each with its own copy button.
    auto addPathRow = [&](int row, const QString& key, QLabel*& key_out, QLabel*& val_out, QPushButton*& btn_out) {
        key_out = new QLabel(key, meta_card);
        key_out->setProperty("role", QStringLiteral("muted"));
        auto* host = new QWidget(meta_card);
        auto* hl = new QHBoxLayout(host);
        hl->setContentsMargins(0, 0, 0, 0);
        hl->setSpacing(6);
        val_out = new QLabel(QStringLiteral("—"), host);
        val_out->setProperty("role", QStringLiteral("mono"));
        val_out->setWordWrap(true);
        val_out->setTextInteractionFlags(Qt::TextSelectableByMouse);
        btn_out = new QPushButton(host);
        btn_out->setProperty("variant", QStringLiteral("ghost"));
        btn_out->setFixedSize(26, 26);
        btn_out->setToolTip(QStringLiteral("Copy %1").arg(key.toLower()));
        btn_out->setAccessibleName(QStringLiteral("Copy %1").arg(key.toLower()));
        btn_out->setEnabled(false);
        hl->addWidget(val_out, 1);
        hl->addWidget(btn_out, 0, Qt::AlignTop);
        mgrid->addWidget(key_out, row, 0, Qt::AlignTop);
        mgrid->addWidget(host, row, 1);
    };
    addMetaRow(7, QStringLiteral("Original"), val_origin_);
    key_origin_ = qobject_cast<QLabel*>(mgrid->itemAtPosition(7, 0)->widget());
    key_origin_->setVisible(false);
    val_origin_->setVisible(false);
    addPathRow(5, QStringLiteral("Full path"), key_location_, val_location_, btn_copy_path_);
    addPathRow(6, QStringLiteral("Relative"), key_relative_, val_relative_, btn_copy_rel_);
    connect(btn_copy_path_, &QPushButton::clicked, this, [this]() {
        if (!current_copy_path_.empty()) emit copyPathRequested(current_copy_path_);
    });
    connect(btn_copy_rel_, &QPushButton::clicked, this, [this]() {
        if (!current_relative_.isEmpty()) {
            QGuiApplication::clipboard()->setText(current_relative_);
        }
    });
    mgrid->setColumnStretch(1, 1);
    body->addWidget(meta_card);

    // ACTIONS 2x2 Grid
    auto* act_hdr = new QLabel(QStringLiteral("Actions"), content);
    act_hdr->setProperty("role", QStringLiteral("section-title"));
    body->addWidget(act_hdr);

    btn_send_engine_ = new QPushButton(content);
    btn_send_engine_->setProperty("variant", QStringLiteral("send"));
    btn_send_engine_->setMinimumHeight(42);
    btn_send_engine_->setToolTip(QStringLiteral("Copy the selected assets into the linked engine project (Ctrl+E)"));
    btn_send_engine_->setVisible(false);
    btn_send_engine_->setEnabled(false);
    connect(btn_send_engine_, &QPushButton::clicked, this, &InspectorPanel::sendToEngineRequested);
    body->addWidget(btn_send_engine_);

    auto* act_grid = new QGridLayout();
    act_grid->setContentsMargins(0, 0, 0, 0);
    act_grid->setSpacing(6);

    btn_copy_ = new QPushButton(QStringLiteral("Copy"), content);
    btn_cut_ = new QPushButton(QStringLiteral("Cut"), content);
    btn_rename_ = new QPushButton(QStringLiteral("Rename"), content);
    btn_delete_ = new QPushButton(QStringLiteral("Delete"), content);
    btn_delete_->setProperty("variant", QStringLiteral("danger"));

    btn_copy_->setEnabled(false);
    btn_cut_->setEnabled(false);
    btn_rename_->setEnabled(false);
    btn_delete_->setEnabled(false);

    connect(btn_copy_, &QPushButton::clicked, this, &InspectorPanel::copyAssetsRequested);
    connect(btn_cut_, &QPushButton::clicked, this, &InspectorPanel::cutAssetsRequested);
    connect(btn_rename_, &QPushButton::clicked, this, &InspectorPanel::renameAssetRequested);
    connect(btn_delete_, &QPushButton::clicked, this, &InspectorPanel::deleteAssetsRequested);

    act_grid->addWidget(btn_copy_, 0, 0);
    act_grid->addWidget(btn_cut_, 0, 1);
    act_grid->addWidget(btn_rename_, 1, 0);
    act_grid->addWidget(btn_delete_, 1, 1);
    body->addLayout(act_grid);

    // TAGS Section
    auto* tags_hdr = new QLabel(QStringLiteral("Tags"), content);
    tags_hdr->setProperty("role", QStringLiteral("section-title"));
    body->addWidget(tags_hdr);

    tags_host_ = new QWidget(content);
    tags_flow_ = new FlowLayout(tags_host_, 0, 5, 5);
    body->addWidget(tags_host_);

    auto* tag_row = new QHBoxLayout();
    tag_row->setSpacing(6);
    tag_input_ = new QLineEdit(content);
    tag_input_->setPlaceholderText(QStringLiteral("Add tag (e.g. sprite, ui)..."));
    tag_input_->setEnabled(false);
    btn_add_tag_ = new QPushButton(QStringLiteral("Add"), content);
    btn_add_tag_->setEnabled(false);

    auto submitTag = [this]() {
        const std::string raw = tag_input_->text().trimmed().toStdString();
        if (!raw.empty() && !selected_ids_.empty()) {
            tag_input_->clear();
            emit addTagRequested(selected_ids_, raw);
        }
    };
    connect(tag_input_, &QLineEdit::returnPressed, this, submitTag);
    connect(btn_add_tag_, &QPushButton::clicked, this, submitTag);
    tag_row->addWidget(tag_input_, 1);
    tag_row->addWidget(btn_add_tag_, 0);
    body->addLayout(tag_row);

    // NOTES Section
    auto* notes_hdr = new QLabel(QStringLiteral("Notes"), content);
    notes_hdr->setProperty("role", QStringLiteral("section-title"));
    body->addWidget(notes_hdr);
    note_edit_ = new QPlainTextEdit(content);
    note_edit_->setPlaceholderText(QStringLiteral("e.g. outline disappears on snow; use the 32 px version for the inventory"));
    note_edit_->setAccessibleName(QStringLiteral("Note for this asset (searchable)"));
    note_edit_->setFixedHeight(64);
    note_edit_->setEnabled(false);
    note_timer_.setSingleShot(true);
    note_timer_.setInterval(700);
    connect(note_edit_, &QPlainTextEdit::textChanged, this, [this]() {
        if (!suppress_signals_) note_timer_.start();
    });
    connect(&note_timer_, &QTimer::timeout, this, [this]() {
        if (last_single_asset_) emit noteEdited(last_single_asset_->path, note_edit_->toPlainText().toStdString());
    });
    body->addWidget(note_edit_);

    auto* cols_hdr = new QLabel(QStringLiteral("Collections"), content);
    cols_hdr->setProperty("role", QStringLiteral("section-title"));
    body->addWidget(cols_hdr);

    cols_host_ = new QWidget(content);
    cols_flow_ = new FlowLayout(cols_host_, 0, 6, 6);
    body->addWidget(cols_host_);
    // The add button lives in the chip flow (after the collections the asset is in) and is re-added on each selection.
    btn_add_col_ = new QPushButton(QStringLiteral("+  Add to collection"), cols_host_);
    btn_add_col_->setProperty("variant", QStringLiteral("add-chip"));
    btn_add_col_->setCursor(Qt::PointingHandCursor);
    btn_add_col_->setAccessibleName(QStringLiteral("Add to collection"));
    btn_add_col_->setMenu(new QMenu(btn_add_col_));
    btn_add_col_->setEnabled(false);

    body->addStretch(1);
    scroll->setWidget(content);
    outer->addWidget(scroll, 1);
}

void InspectorPanel::setProjectRoots(std::wstring workspace_root, std::vector<std::wstring> source_roots) {
    workspace_root_ = platform::normalizeSeparators(workspace_root);
    source_roots_.clear();
    source_roots_.reserve(source_roots.size());
    for (const auto& s : source_roots) {
        source_roots_.push_back(platform::normalizeSeparators(s));
    }
}

QString InspectorPanel::displayedLocationText() const {
    QLabel* shown = (prefs_.path_display == "relative") ? val_relative_ : val_location_;
    return shown ? shown->text().remove(QChar(0x200B)) : QString();
}

void InspectorPanel::setAppearance(const ThemeTokens& tokens, const UserPreferences& prefs) {
    tokens_ = tokens;
    prefs_ = prefs;
    suppress_signals_ = true;
    checker_btn_->setChecked(prefs.show_checkerboard_inspector);
    suppress_signals_ = false;

    checker_btn_->setIcon(renderIcon(
        QStringLiteral("grid"),
        14,
        prefs.show_checkerboard_inspector ? tokens_.accent : tokens_.icon_secondary));
    fav_btn_->setIcon(renderIcon(
        all_selected_favorite_ ? QStringLiteral("star_filled") : QStringLiteral("star"),
        15,
        all_selected_favorite_ ? tokens_.star_active : tokens_.icon_secondary));

    btn_copy_path_->setIcon(renderIcon(QStringLiteral("copy"), 13, tokens_.icon_secondary));
    btn_copy_rel_->setIcon(renderIcon(QStringLiteral("copy"), 13, tokens_.icon_secondary));
    btn_copy_->setIcon(renderIcon(QStringLiteral("copy"), 14, tokens_.icon_secondary));
    btn_cut_->setIcon(renderIcon(QStringLiteral("cut"), 14, tokens_.icon_secondary));
    btn_rename_->setIcon(renderIcon(QStringLiteral("rename"), 14, tokens_.icon_secondary));
    btn_delete_->setIcon(renderIcon(QStringLiteral("trash"), 14, tokens_.danger));

    v_scroll_->setThemeTokens(tokens, isReducedMotionActive(prefs));
    canvas_->setAppearance(tokens, prefs.show_checkerboard_inspector, isReducedMotionActive(prefs));

    if (last_single_asset_.has_value()) {
        showPathRows(*last_single_asset_);
    } else {
        applyFileInfoVisibility(false);
    }
}

void InspectorPanel::setOriginInfo(const QString& text) {
    key_origin_->setVisible(!text.isEmpty());
    val_origin_->setVisible(!text.isEmpty());
    val_origin_->setText(text);
}

void InspectorPanel::setEngineTarget(const QString& engine_label) {
    btn_send_engine_->setVisible(!engine_label.isEmpty());
    btn_send_engine_->setText(QStringLiteral("Send to %1").arg(engine_label));
}

std::wstring InspectorPanel::relativeDisplayFor(const AssetEntry& a) const {
    const std::wstring norm_path = platform::normalizeSeparators(a.path);
    auto tryRoot = [&](const std::wstring& root_path) -> std::optional<std::wstring> {
        if (root_path.empty() || !platform::isSubpathOrEqual(norm_path, root_path)) return std::nullopt;
        const std::wstring root_name = std::filesystem::path(root_path).filename().wstring();
        const std::wstring display_root = root_name.empty() ? root_path : root_name;
        if (norm_path.size() <= root_path.size()) return display_root;
        std::wstring rel = norm_path.substr(root_path.size());
        if (!rel.empty() && (rel.front() == platform::kSep || rel.front() == L'/')) {
            rel.erase(rel.begin());
        }
        return rel.empty() ? display_root : (display_root + platform::kSepStr + rel);
    };
    std::wstring rel_disp;
    if (a.scope == ScopeKind::Workspace) {
        if (auto r = tryRoot(workspace_root_)) rel_disp = *r;
    } else {
        for (const auto& sr : source_roots_) {
            if (auto r = tryRoot(sr)) {
                rel_disp = *r;
                break;
            }
        }
    }
    if (rel_disp.empty()) {
        rel_disp = std::filesystem::path(norm_path).filename().wstring();
    }
    return rel_disp;
}

void InspectorPanel::applyFileInfoVisibility(bool single) {
    const bool show_full = prefs_.path_display != "relative";
    const bool show_rel = single && prefs_.path_display != "full";
    key_location_->setVisible(show_full);
    val_location_->parentWidget()->setVisible(show_full);
    key_relative_->setVisible(show_rel);
    val_relative_->parentWidget()->setVisible(show_rel);
    key_size_->setVisible(prefs_.show_file_size);
    val_size_->setVisible(prefs_.show_file_size);
    key_modified_->setVisible(single && prefs_.show_file_dates);
    val_modified_->setVisible(single && prefs_.show_file_dates);
    key_hash_->setVisible(single && prefs_.show_file_hash);
    val_hash_->setVisible(single && prefs_.show_file_hash);
}

void InspectorPanel::showPathRows(const AssetEntry& a) {
    const QString full = QString::fromStdWString(a.path);
    current_relative_ = QString::fromStdWString(relativeDisplayFor(a));
    val_location_->setText(insertZeroWidthBreaks(full));
    val_relative_->setText(insertZeroWidthBreaks(current_relative_));
    filename_lbl_->setToolTip(prefs_.path_display == "relative" ? current_relative_ : full);
    btn_copy_rel_->setEnabled(true);
    if (a.mtime_100ns > 0) {
        // FILETIME (100 ns since 1601) -> Unix ms
        const qint64 unix_ms = (a.mtime_100ns - 116444736000000000LL) / 10000;
        val_modified_->setText(QDateTime::fromMSecsSinceEpoch(unix_ms).toString(QStringLiteral("dd MMM yyyy, HH:mm")));
    } else {
        val_modified_->setText(QStringLiteral("—"));
    }
    applyFileInfoVisibility(true);
    if (prefs_.show_file_hash) requestHash(a);
}

void InspectorPanel::requestHash(const AssetEntry& a) {
    const QString key = QString::fromStdWString(a.path) + QLatin1Char('|') + QString::number(a.mtime_100ns);
    if (auto it = hash_cache_.find(key); it != hash_cache_.end()) {
        val_hash_->setText(it.value());
        return;
    }
    val_hash_->setText(QStringLiteral("Calculating…"));
    hash_pending_key_ = key;
    QPointer<InspectorPanel> self(this);
    const std::wstring path = a.path;
    QThreadPool::globalInstance()->start([self, key, path]() {
        std::string err;
        const auto hex = platform::sha256FileHex(path, &err);
        const QString text = hex ? QString::fromStdString(*hex) : QStringLiteral("Unavailable");
        QMetaObject::invokeMethod(qApp, [self, key, text]() {
            if (!self) return;
            self->hash_cache_.insert(key, text);
            if (self->hash_pending_key_ == key) self->val_hash_->setText(text);
        }, Qt::QueuedConnection);
    });
}

void InspectorPanel::notifyThumbnailsReady() {
    canvas_->notifyThumbnailsReady();
}

void InspectorPanel::showDimsAndFormat(const AssetEntry& a) {
    const QString fmt_label = QString::fromLatin1(imageFormatLabel(a.fmt.load()));
    const bool model = isModelFormat(a.fmt.load()) || isModelExtension(std::filesystem::path(a.path).extension().wstring());
    key_dims_->setText(model ? QStringLiteral("Geometry") : QStringLiteral("Dimensions"));
    key_format_->setText(model ? QStringLiteral("Model") : QStringLiteral("Format"));
    if (model) {
        showModelFacts(a);
        return;
    }
    if (isAudioFormat(a.fmt.load()) || isFontFormat(a.fmt.load())) {
        showMediaFacts(a);
        return;
    }
    if (a.decode_failed) {
        val_dims_->setText(QStringLiteral("Unavailable (invalid image)"));
        val_format_->setText(QStringLiteral("%1 · Unreadable").arg(fmt_label));
        return;
    }
    const std::uint32_t w = a.width.load();
    const std::uint32_t h = a.height.load();
    if (w > 0 && h > 0) {
        val_dims_->setText(QStringLiteral("%1 × %2 px").arg(w).arg(h));
    } else if (a.online_only) {
        val_dims_->setText(QStringLiteral("Cloud file (not downloaded)"));
    } else if (a.header_probed) {
        val_dims_->setText(QStringLiteral("Unknown"));
    } else {
        val_dims_->setText(QStringLiteral("Reading…"));
    }
    val_format_->setText(QStringLiteral("%1 · %2")
                             .arg(fmt_label)
                             .arg(a.has_alpha ? QStringLiteral("RGBA Alpha") : QStringLiteral("RGB Opaque")));
}

void InspectorPanel::showModelFacts(const AssetEntry& a) {
    const QString key = QString::fromStdWString(a.path) + QLatin1Char('|') + QString::number(a.mtime_100ns);
    auto apply = [this](const ModelInfo& m, const QString& err) {
        if (!err.isEmpty() && m.triangles == 0) {
            val_dims_->setText(QStringLiteral("Unreadable"));
            val_format_->setText(err);
            return;
        }
        QString dims = QStringLiteral("%1 triangles · %2 vertices").arg(QLocale().toString(m.triangles), QLocale().toString(m.vertices));
        if (m.size[0] > 0 || m.size[1] > 0 || m.size[2] > 0) {
            dims += QStringLiteral("\n%1 × %2 × %3 m").arg(m.size[0], 0, 'g', 3).arg(m.size[1], 0, 'g', 3).arg(m.size[2], 0, 'g', 3);
        }
        val_dims_->setText(dims);
        QStringList parts;
        parts << QString::fromStdString(m.format);
        parts << QStringLiteral("%1 mesh(es), %2 material(s)%3").arg(m.meshes).arg(m.materials).arg(m.pbr ? QStringLiteral(" · PBR") : QString());
        if (m.textures) parts << QStringLiteral("%1 texture(s)").arg(m.textures);
        if (m.has_skin) parts << QStringLiteral("Rigged · %1 bones").arg(m.bones);
        if (m.animations) {
            QStringList names;
            for (std::size_t i = 0; i < std::min<std::size_t>(6, m.animation_names.size()); ++i) names << QString::fromStdString(m.animation_names[i]);
            parts << QStringLiteral("%1 animation(s): %2").arg(m.animations).arg(names.join(QStringLiteral(", ")));
        }
        val_format_->setText(parts.join(QStringLiteral("\n")));
    };
    if (auto it = model_cache_.find(key); it != model_cache_.end()) {
        apply(it->first, it->second);
        return;
    }
    val_dims_->setText(QStringLiteral("Reading model…"));
    val_format_->setText(QString::fromLatin1(imageFormatLabel(a.fmt.load())));
    model_pending_key_ = key;
    QPointer<InspectorPanel> self(this);
    const std::wstring path = a.path;
    QThreadPool::globalInstance()->start([self, key, path, apply]() {
        ModelInfo info;
        std::string err;
        loadModel(path, &info, nullptr, &err);
        const QString qerr = QString::fromStdString(err);
        QMetaObject::invokeMethod(qApp, [self, key, info, qerr, apply]() {
            if (!self) return;
            self->model_cache_.insert(key, {info, qerr});
            if (self->model_pending_key_ == key) apply(info, qerr);
        }, Qt::QueuedConnection);
    });
}

void InspectorPanel::showMediaFacts(const AssetEntry& a) {
    const bool audio = isAudioFormat(a.fmt.load());
    key_dims_->setText(audio ? QStringLiteral("Length") : QStringLiteral("Typeface"));
    key_format_->setText(QStringLiteral("Format"));
    const QString key = QString::fromStdWString(a.path) + QLatin1Char('|') + QString::number(a.mtime_100ns);
    if (auto it = media_cache_.find(key); it != media_cache_.end()) {
        val_dims_->setText(it->first);
        val_format_->setText(it->second);
        return;
    }
    val_dims_->setText(QStringLiteral("Reading…"));
    val_format_->setText(QString::fromLatin1(imageFormatLabel(a.fmt.load())));
    media_pending_key_ = key;
    QPointer<InspectorPanel> self(this);
    const std::wstring path = a.path;
    QThreadPool::globalInstance()->start([self, key, path, audio]() {
        QString dims, fmt;
        std::string err;
        if (audio) {
            AudioClip clip;
            if (decodeAudio(path, &clip, &err)) {
                const double s = clip.seconds();
                dims = s < 60 ? QStringLiteral("%1 s").arg(s, 0, 'f', 2)
                              : QStringLiteral("%1:%2").arg(int(s) / 60).arg(int(s) % 60, 2, 10, QLatin1Char('0'));
                fmt = QStringLiteral("%1 · %2 Hz · %3").arg(QString::fromStdString(clip.format)).arg(clip.sample_rate)
                          .arg(clip.channels == 1 ? QStringLiteral("mono") : clip.channels == 2 ? QStringLiteral("stereo") : QStringLiteral("%1 ch").arg(clip.channels));
            }
        } else {
            FontInfo fi;
            if (readFontInfo(path, &fi, &err)) {
                dims = QStringLiteral("%1 %2").arg(fi.family, fi.style);
                fmt = QStringLiteral("%1 characters covered (Latin, symbols…)").arg(fi.glyph_count);
            }
        }
        if (dims.isEmpty()) {
            dims = QStringLiteral("Unreadable");
            fmt = QString::fromStdString(err);
        }
        QMetaObject::invokeMethod(qApp, [self, key, dims, fmt]() {
            if (!self) return;
            self->media_cache_.insert(key, {dims, fmt});
            if (self->media_pending_key_ == key) {
                self->val_dims_->setText(dims);
                self->val_format_->setText(fmt);
            }
        }, Qt::QueuedConnection);
    });
}

void InspectorPanel::refreshMetadataIfShowing(
    const std::vector<AssetId>& updated_ids,
    const std::vector<AssetEntry>& selected_assets) {
    if (selected_ids_.size() != 1 || selected_assets.size() != 1) return;
    const AssetId shown = selected_ids_.front();
    if (selected_assets.front().id != shown) return;
    if (std::find(updated_ids.begin(), updated_ids.end(), shown) == updated_ids.end()) return;
    last_single_asset_ = selected_assets.front();
    showDimsAndFormat(selected_assets.front());
}

void InspectorPanel::setSelection(
    const std::vector<AssetEntry>& selected_assets,
    const std::vector<CollectionItem>& all_collections) {
    selected_ids_.clear();
    for (const auto& a : selected_assets) {
        selected_ids_.push_back(a.id);
    }

    clearFlow(tags_flow_);
    clearFlow(cols_flow_, btn_add_col_);


    if (selected_assets.empty()) {
        last_single_asset_.reset();
        all_selected_favorite_ = false;
        current_copy_path_.clear();
        canvas_->setAsset(nullptr);
        suppress_signals_ = true;
        note_edit_->clear();
        note_edit_->setEnabled(false);
        suppress_signals_ = false;
        filename_lbl_->setText(QStringLiteral("No asset selected"));
        filename_lbl_->setToolTip({});
        scope_pill_->setVisible(false);

        val_dims_->setText(QStringLiteral("—"));
        val_format_->setText(QStringLiteral("—"));
        val_size_->setText(QStringLiteral("—"));
        val_location_->setText(QStringLiteral("—"));

        fav_btn_->setEnabled(false);
        fav_btn_->setIcon(renderIcon(QStringLiteral("star"), 15, tokens_.icon_secondary));
        btn_copy_path_->setEnabled(false);
        btn_copy_->setEnabled(false);
        btn_send_engine_->setEnabled(false);
        btn_cut_->setEnabled(false);
        btn_rename_->setEnabled(false);
        btn_delete_->setEnabled(false);
        tag_input_->setEnabled(false);
        btn_add_tag_->setEnabled(false);
        tags_host_->setVisible(false);
        btn_add_col_->setEnabled(false);
        btn_add_col_->setText(QStringLiteral("+  Add to collection"));
        cols_flow_->addWidget(btn_add_col_);
        return;
    }

    canvas_->setAsset(&selected_assets[0]);

    all_selected_favorite_ = std::all_of(
        selected_assets.begin(), selected_assets.end(), [](const AssetEntry& a) { return a.favorite; });
    fav_btn_->setEnabled(true);
    fav_btn_->setIcon(renderIcon(
        all_selected_favorite_ ? QStringLiteral("star_filled") : QStringLiteral("star"),
        15,
        all_selected_favorite_ ? tokens_.star_active : tokens_.icon_secondary));

    const bool all_ws = std::all_of(
        selected_assets.begin(), selected_assets.end(), [](const AssetEntry& a) { return a.scope == ScopeKind::Workspace; });
    const QString sprop = all_ws ? QStringLiteral("workspace") : QStringLiteral("source");
    scope_pill_->setProperty("scope", sprop);
    scope_text_->setProperty("scopeText", sprop);
    scope_icon_->setPixmap(renderIconPixmap(
        all_ws ? QStringLiteral("workspace") : QStringLiteral("shield"),
        13,
        all_ws ? tokens_.workspace_fg : tokens_.source_fg));
    scope_text_->setText(all_ws ? QStringLiteral("Workspace · Editable")
                                : QStringLiteral("Source · Editable (Protected Roots)"));
    scope_pill_->setVisible(true);
    scope_pill_->style()->unpolish(scope_pill_);
    scope_pill_->style()->polish(scope_pill_);
    scope_text_->style()->unpolish(scope_text_);
    scope_text_->style()->polish(scope_text_);

    if (selected_assets.size() == 1) {
        const AssetEntry& a = selected_assets[0];
        last_single_asset_ = a;
        filename_lbl_->setText(insertZeroWidthBreaks(
            QString::fromUtf8(a.name_utf8.data(), static_cast<qsizetype>(a.name_utf8.size()))));

        showDimsAndFormat(a);
        val_size_->setText(QString::fromStdString(formatByteSize(a.size_bytes)));
        showPathRows(a);
        if (note_timer_.isActive()) note_timer_.stop();
        suppress_signals_ = true;
        note_edit_->setPlainText(QString::fromStdString(a.note));
        note_edit_->setEnabled(true);
        suppress_signals_ = false;
        current_copy_path_ = a.path;
        btn_copy_path_->setEnabled(true);
        btn_rename_->setEnabled(true);
    } else {
        last_single_asset_.reset();
        filename_lbl_->setText(QStringLiteral("%1 assets selected").arg(selected_assets.size()));
        QStringList tip_names;
        for (std::size_t i = 0; i < std::min<std::size_t>(10, selected_assets.size()); ++i) {
            tip_names.push_back(QString::fromStdString(selected_assets[i].name_utf8));
        }
        filename_lbl_->setToolTip(tip_names.join(QStringLiteral("\n")));

        val_dims_->setText(QStringLiteral("Multiple"));
        std::set<QString> fmts;
        std::uint64_t total_sz = 0;
        std::set<std::wstring> folders;
        for (const auto& a : selected_assets) {
            fmts.insert(QString::fromLatin1(imageFormatLabel(a.fmt)));
            total_sz += a.size_bytes;
            folders.insert(std::filesystem::path(a.path).parent_path().wstring());
        }
        QStringList fmt_list(fmts.begin(), fmts.end());
        val_format_->setText(fmt_list.join(QStringLiteral(", ")));
        val_size_->setText(QStringLiteral("%1 total").arg(QString::fromStdString(formatByteSize(total_sz))));
        if (folders.size() == 1) {
            current_copy_path_ = *folders.begin();
            val_location_->setText(insertZeroWidthBreaks(QString::fromStdWString(current_copy_path_)));
            btn_copy_path_->setEnabled(true);
        } else {
            current_copy_path_.clear();
            val_location_->setText(QStringLiteral("%1 folders").arg(folders.size()));
            btn_copy_path_->setEnabled(false);
        }
        btn_rename_->setEnabled(false);
        current_relative_.clear();
        btn_copy_rel_->setEnabled(false);
        suppress_signals_ = true;
        note_edit_->clear();
        note_edit_->setEnabled(false);
        suppress_signals_ = false;
        applyFileInfoVisibility(false);
    }

    btn_copy_->setEnabled(true);
    btn_send_engine_->setEnabled(true);
    btn_cut_->setEnabled(true);
    btn_delete_->setEnabled(true);
    btn_delete_->setText(all_ws ? QStringLiteral("Delete") : QStringLiteral("Recycle"));

    tag_input_->setEnabled(true);
    btn_add_tag_->setEnabled(true);

    // Union of tags across selected assets (clicking × removes from all selected assets!)
    std::set<std::string> union_tags;
    std::set<std::string> union_cols;
    for (const auto& a : selected_assets) {
        for (const auto& t : a.tags) union_tags.insert(t);
        for (const auto& c : a.collection_ids) union_cols.insert(c);
    }

    tags_host_->setVisible(!union_tags.empty());  // the "Add tag" field right below says the rest
    if (!union_tags.empty()) {
        for (const auto& t : union_tags) {
            auto* chip = new QPushButton(QStringLiteral("#%1  ×").arg(QString::fromStdString(t)), tags_host_);
            chip->setProperty("variant", QStringLiteral("chip"));
            const auto ids_copy = selected_ids_;
            connect(chip, &QPushButton::clicked, this, [this, ids_copy, t]() {
                emit removeTagRequested(ids_copy, t);
            });
            tags_flow_->addWidget(chip);
        }
    }

    for (const auto& col : all_collections) {
        if (!union_cols.contains(col.id)) continue;
        auto* chip = new QPushButton(QStringLiteral("%1  ×").arg(QString::fromStdString(col.name)), cols_host_);
        chip->setProperty("variant", QStringLiteral("chip"));
        chip->setIcon(renderIcon(QStringLiteral("collection"), 12, QString::fromStdString(col.color_hex)));
        chip->setToolTip(QStringLiteral("Remove from “%1”").arg(QString::fromStdString(col.name)));
        const auto ids_copy = selected_ids_;
        const std::string cid = col.id;
        connect(chip, &QPushButton::clicked, this, [this, ids_copy, cid]() {
            emit removeCollectionRequested(ids_copy, cid);
        });
        cols_flow_->addWidget(chip);
    }

    // "+ Add to collection" menu: every collection (ticked = the selection is already in it; picking a ticked one
    // takes it out) and "New collection…", which creates one and adds the selection straight away.
    QMenu* menu = btn_add_col_->menu();
    menu->clear();
    const auto ids_copy = selected_ids_;
    for (const auto& col : all_collections) {
        QAction* a = menu->addAction(renderIcon(QStringLiteral("collection"), 14, QString::fromStdString(col.color_hex)),
                                     QString::fromStdString(col.name));
        a->setCheckable(true);
        a->setChecked(union_cols.contains(col.id));
        const std::string cid = col.id;
        connect(a, &QAction::triggered, this, [this, ids_copy, cid](bool on) {
            if (on) emit assignCollectionRequested(ids_copy, cid);
            else emit removeCollectionRequested(ids_copy, cid);
        });
    }
    if (!all_collections.empty()) menu->addSeparator();
    connect(menu->addAction(renderIcon(QStringLiteral("plus"), 14, tokens_.accent), QStringLiteral("New collection…")), &QAction::triggered, this,
            [this, ids_copy]() { emit newCollectionForSelectionRequested(ids_copy); });
    btn_add_col_->setEnabled(true);
    btn_add_col_->setText(union_cols.empty() ? QStringLiteral("+  Add to collection") : QStringLiteral("+  Add"));
    cols_flow_->addWidget(btn_add_col_);
}

}  // namespace iao::ui
