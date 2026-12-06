#include "ui/sidebar.hpp"

#include "core/edition.hpp"
#include "platform/windows_platform.hpp"
#include "ui/icons.hpp"

#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QMenu>
#include "ui/drop_forwarder.hpp"
#include <QPainter>
#include <QMimeData>
#include <QResizeEvent>
#include <QScrollBar>
#include <QStyle>
#include <QUrl>

#include <algorithm>

namespace iao::ui {

namespace {

constexpr int kRoleNodeKind = Qt::UserRole + 10;
constexpr int kRoleFolderId = Qt::UserRole + 11;
constexpr int kRoleFolderPath = Qt::UserRole + 12;
constexpr int kRoleFolderAvailable = Qt::UserRole + 13;

void clearLayoutWidgets(QLayout* layout) {
    if (!layout) return;
    while (QLayoutItem* item = layout->takeAt(0)) {
        if (QWidget* w = item->widget()) {
            w->deleteLater();
        }
        delete item;
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// ElidedLabel & ElidedNavButton
// ---------------------------------------------------------------------------
ElidedLabel::ElidedLabel(const QString& text, QWidget* parent)
    : QLabel(parent), full_text_(text) {
    setMinimumWidth(0);
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    setFullText(text);
}

void ElidedLabel::setFullText(const QString& text) {
    full_text_ = text;
    setToolTip(full_text_);
    updateElidedText();
}

QSize ElidedLabel::minimumSizeHint() const {
    const QSize base = QLabel::minimumSizeHint();
    return QSize(0, base.height());
}

void ElidedLabel::resizeEvent(QResizeEvent* event) {
    QLabel::resizeEvent(event);
    updateElidedText();
}

void ElidedLabel::updateElidedText() {
    const int avail = width() - contentsMargins().left() - contentsMargins().right();
    if (avail > 8 && !full_text_.isEmpty()) {
        QLabel::setText(fontMetrics().elidedText(full_text_, Qt::ElideRight, avail));
    } else {
        QLabel::setText(full_text_);
    }
}

ElidedNavButton::ElidedNavButton(const QString& text, QWidget* parent)
    : QPushButton(parent), full_text_(text) {
    setMinimumWidth(0);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setFullText(text);
}

void ElidedNavButton::setFullText(const QString& text) {
    full_text_ = text;
    setToolTip(full_text_);
    updateElidedText();
}

QSize ElidedNavButton::minimumSizeHint() const {
    const QSize base = QPushButton::minimumSizeHint();
    return QSize(48, base.height());
}

void ElidedNavButton::resizeEvent(QResizeEvent* event) {
    QPushButton::resizeEvent(event);
    updateElidedText();
}

void ElidedNavButton::updateElidedText() {
    const int icon_pad = icon().isNull() ? 0 : (iconSize().width() + 6);
    const int avail = width() - 20 - icon_pad;
    if (avail > 16 && !full_text_.isEmpty()) {
        QPushButton::setText(fontMetrics().elidedText(full_text_, Qt::ElideRight, avail));
    } else {
        QPushButton::setText(full_text_);
    }
}

// ---------------------------------------------------------------------------
// CollapsibleSection
// ---------------------------------------------------------------------------
CollapsibleSection::CollapsibleSection(
    const QString& title,
    bool expanded,
    bool show_add_btn,
    const QString& add_tooltip,
    QWidget* parent)
    : QWidget(parent), expanded_(expanded) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 2, 0, 2);
    root->setSpacing(4);

    auto* hdr = new QHBoxLayout();
    hdr->setContentsMargins(2, 0, 2, 0);
    hdr->setSpacing(4);

    toggle_btn_ = new QToolButton(this);
    toggle_btn_->setProperty("variant", QStringLiteral("ghost"));
    toggle_btn_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    toggle_btn_->setIconSize(QSize(12, 12));
    toggle_btn_->setText(title);
    toggle_btn_->setToolTip(title);
    toggle_btn_->setMinimumWidth(0);
    toggle_btn_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    connect(toggle_btn_, &QToolButton::clicked, this, [this]() {
        expanded_ = !expanded_;
        body_->setVisible(expanded_);
        syncHeaderIcons();
    });
    hdr->addWidget(toggle_btn_, 1);

    if (show_add_btn) {
        add_btn_ = new QToolButton(this);
        add_btn_->setProperty("variant", QStringLiteral("ghost"));
        add_btn_->setProperty("iconOnly", QStringLiteral("true"));
        add_btn_->setFixedSize(22, 22);
        add_btn_->setIconSize(QSize(13, 13));
        add_btn_->setToolTip(add_tooltip);
        connect(add_btn_, &QToolButton::clicked, this, &CollapsibleSection::addClicked);
        hdr->addWidget(add_btn_, 0);
    }

    root->addLayout(hdr);

    body_ = new QWidget(this);
    body_layout_ = new QVBoxLayout(body_);
    body_layout_->setContentsMargins(6, 0, 0, 2);
    body_layout_->setSpacing(3);
    body_->setVisible(expanded_);
    root->addWidget(body_);
}

void CollapsibleSection::setTitle(const QString& title) {
    toggle_btn_->setText(title);
    toggle_btn_->setToolTip(title);
}

void CollapsibleSection::setThemeTokens(const ThemeTokens& tokens) {
    tokens_ = tokens;
    syncHeaderIcons();
}

void CollapsibleSection::syncHeaderIcons() {
    const QString muted = tokens_.icon_muted.isEmpty() ? QStringLiteral("#94949E") : tokens_.icon_muted;
    toggle_btn_->setIcon(renderIcon(
        expanded_ ? QStringLiteral("chevron_down") : QStringLiteral("chevron_right"), 12, muted));
    if (add_btn_) {
        add_btn_->setIcon(renderIcon(QStringLiteral("plus"), 13, muted));
    }
}

// ---------------------------------------------------------------------------
// ExplorerTreeWidget
// ---------------------------------------------------------------------------
ExplorerTreeWidget::ExplorerTreeWidget(QWidget* parent)
    : QTreeWidget(parent) {
    setHeaderHidden(true);
    setIndentation(14);
    setIconSize(QSize(16, 16));
    setUniformRowHeights(true);
    setTextElideMode(Qt::ElideRight);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setMinimumWidth(0);
    header()->setStretchLastSection(true);
    setAcceptDrops(true);
    setDropIndicatorShown(true);
}

void ExplorerTreeWidget::dragEnterEvent(QDragEnterEvent* event) {
    if (event->mimeData() && event->mimeData()->hasUrls()) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        return;
    }
    event->ignore();
}

void ExplorerTreeWidget::dragMoveEvent(QDragMoveEvent* event) {
    if (event->mimeData() && event->mimeData()->hasUrls()) {
        QTreeWidgetItem* item = itemAt(event->position().toPoint());
        if (item) {
            const FolderId fid = static_cast<FolderId>(item->data(0, kRoleFolderId).toUInt());
            if (fid != kInvalidFolderId) {
                event->setDropAction(Qt::CopyAction);
                event->accept();
                return;
            }
        }
    }
    event->ignore();
}

void ExplorerTreeWidget::dropEvent(QDropEvent* event) {
    if (!event->mimeData() || !event->mimeData()->hasUrls()) {
        event->ignore();
        return;
    }
    QTreeWidgetItem* item = itemAt(event->position().toPoint());
    if (!item) {
        event->ignore();
        return;
    }
    const FolderId fid = static_cast<FolderId>(item->data(0, kRoleFolderId).toUInt());
    if (fid == kInvalidFolderId) {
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
        emit filesDroppedOnFolder(fid, paths);
    } else {
        event->ignore();
    }
}

// ---------------------------------------------------------------------------
// ExplorerSidebar
// ---------------------------------------------------------------------------
ExplorerSidebar::ExplorerSidebar(QWidget* parent)
    : QFrame(parent) {
    setObjectName(QStringLiteral("SidebarPanel"));
    setMinimumWidth(200);
    setMaximumWidth(440);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    // 1. PROJECT Section
    auto* proj_lbl = new QLabel(QStringLiteral("Project"), this);
    proj_lbl->setProperty("role", QStringLiteral("section-title"));
    root->addWidget(proj_lbl);

    auto* proj_row = new QHBoxLayout();
    proj_row->setContentsMargins(0, 0, 0, 0);
    proj_row->setSpacing(6);
    project_combo_ = new QComboBox(this);
    project_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    project_combo_->setMinimumContentsLength(6);
    project_combo_->setMinimumWidth(0);
    project_combo_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    connect(project_combo_, &QComboBox::currentIndexChanged, this, [this](int idx) {
        if (suppress_signals_ || idx < 0) return;
        const std::string pid = project_combo_->itemData(idx).toString().toStdString();
        if (!pid.empty()) emit projectActivated(pid);
    });
    proj_row->addWidget(project_combo_, 1);

    project_menu_btn_ = new QToolButton(this);
    project_menu_btn_->setProperty("iconOnly", QStringLiteral("true"));
    project_menu_btn_->setFixedSize(30, 30);
    project_menu_btn_->setIconSize(QSize(15, 15));
    project_menu_btn_->setToolTip(QStringLiteral("Project Actions"));
    connect(project_menu_btn_, &QToolButton::clicked, this, &ExplorerSidebar::showProjectMenu);
    proj_row->addWidget(project_menu_btn_, 0);
    root->addLayout(proj_row);

    // 2. Mode Switch (Source | Workspace)
    auto* mode_box = new QFrame(this);
    mode_box->setObjectName(QStringLiteral("ModeSwitchContainer"));
    auto* mlay = new QHBoxLayout(mode_box);
    mlay->setContentsMargins(3, 3, 3, 3);
    mlay->setSpacing(3);

    btn_mode_source_ = new QPushButton(QStringLiteral("Sources"), mode_box);
    btn_mode_source_->setProperty("variant", QStringLiteral("segment"));
    btn_mode_source_->setCheckable(true);
    btn_mode_source_->setMinimumWidth(0);
    btn_mode_source_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);

    btn_mode_workspace_ = new QPushButton(QStringLiteral("Workspace"), mode_box);
    btn_mode_workspace_->setProperty("variant", QStringLiteral("segment"));
    btn_mode_workspace_->setCheckable(true);
    btn_mode_workspace_->setChecked(true);
    btn_mode_workspace_->setMinimumWidth(0);
    btn_mode_workspace_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);

    connect(btn_mode_source_, &QPushButton::clicked, this, [this]() {
        if (suppress_signals_) return;
        scope_mode_ = ScopeKind::Source;
        syncModeBannerAndButtons();
        emit scopeModeChanged(ScopeKind::Source);
    });
    connect(btn_mode_workspace_, &QPushButton::clicked, this, [this]() {
        if (suppress_signals_) return;
        scope_mode_ = ScopeKind::Workspace;
        syncModeBannerAndButtons();
        emit scopeModeChanged(ScopeKind::Workspace);
    });

    mlay->addWidget(btn_mode_workspace_, 1);
    mlay->addWidget(btn_mode_source_, 1);
    root->addWidget(mode_box);

    // 3. Mode Safety Banner
    scope_pill_ = new QFrame(this);
    scope_pill_->setObjectName(QStringLiteral("ScopeHint"));
    scope_pill_->setMinimumWidth(0);
    auto* splay = new QHBoxLayout(scope_pill_);
    splay->setContentsMargins(4, 0, 4, 4);
    splay->setSpacing(6);
    scope_icon_ = new QLabel(scope_pill_);
    scope_label_ = new ElidedLabel(QString(), scope_pill_);
    scope_icon_->setVisible(false);
    splay->addWidget(scope_icon_, 0);
    splay->addWidget(scope_label_, 1);
    root->addWidget(scope_pill_);

    // 4. Vertical FluidSidebarSplitter (Library + Explorer)
    v_splitter_ = new FluidSidebarSplitter(Qt::Vertical, this);
    v_splitter_->setChildrenCollapsible(false);

    // Top Pane: LIBRARY
    auto* lib_pane = new QWidget(v_splitter_);
    lib_pane->setMinimumHeight(96);
    lib_pane->setMinimumWidth(0);
    auto* lib_lay = new QVBoxLayout(lib_pane);
    lib_lay->setContentsMargins(0, 2, 0, 2);
    lib_lay->setSpacing(4);

    auto* lib_hdr = new QLabel(QStringLiteral("Library"), lib_pane);
    lib_hdr->setProperty("role", QStringLiteral("section-title"));
    lib_lay->addWidget(lib_hdr);

    auto* lib_scroll = new QScrollArea(lib_pane);
    lib_scroll->setWidgetResizable(true);
    lib_scroll->setMinimumWidth(0);
    lib_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    lib_scroll_bar_ = new FluidScrollBar(Qt::Vertical, lib_scroll);
    lib_scroll->setVerticalScrollBar(lib_scroll_bar_);

    auto* lib_content = new QWidget(lib_scroll);
    lib_content->setObjectName(QStringLiteral("ScrollContent"));
    lib_content->setMinimumWidth(0);
    lib_content->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* lc_lay = new QVBoxLayout(lib_content);
    lc_lay->setContentsMargins(0, 0, 4, 0);
    lc_lay->setSpacing(3);

    nav_all_assets_ = new ElidedNavButton(QStringLiteral("All Assets  (0)"), lib_content);
    nav_all_assets_->setProperty("variant", QStringLiteral("nav"));
    nav_all_assets_->setCheckable(true);
    connect(nav_all_assets_, &QPushButton::clicked, this, [this]() {
        if (!suppress_signals_) emit allAssetsSelected();
    });
    lc_lay->addWidget(nav_all_assets_);

    nav_favorites_ = new ElidedNavButton(QStringLiteral("Favorites  (0)"), lib_content);
    nav_favorites_->setProperty("variant", QStringLiteral("nav"));
    nav_favorites_->setCheckable(true);
    connect(nav_favorites_, &QPushButton::clicked, this, [this]() {
        if (!suppress_signals_) emit favoritesSelected();
    });
    lc_lay->addWidget(nav_favorites_);

    // v2.0 smart lists: recently used and assets whose credits are unknown.
    auto* nav_recent = new ElidedNavButton(QStringLiteral("Recently used"), lib_content);
    nav_recent->setProperty("variant", QStringLiteral("nav"));
    connect(nav_recent, &QPushButton::clicked, this, [this, nav_recent]() {
        QMenu m(this);
        m.addAction(QStringLiteral("Viewed"), this, [this]() { emit recentRequested(0); });
        m.addAction(QStringLiteral("Imported"), this, [this]() { emit recentRequested(1); });
        m.addAction(QStringLiteral("Exported / sent to engine"), this, [this]() { emit recentRequested(2); });
        m.exec(nav_recent->mapToGlobal(QPoint(0, nav_recent->height())));
    });
    lc_lay->addWidget(nav_recent);
    auto* nav_missing = new ElidedNavButton(QStringLiteral("Missing credits"), lib_content);
    nav_missing->setProperty("variant", QStringLiteral("nav"));
    nav_missing->setToolTip(QStringLiteral("Workspace assets whose creator or licence is unknown"));
    connect(nav_missing, &QPushButton::clicked, this, &ExplorerSidebar::missingCreditsRequested);
    lc_lay->addWidget(nav_missing);

    sec_engines_ = new CollapsibleSection(
        QStringLiteral("Engines  (0)"), true, true, QStringLiteral("Link a Godot, Unity or Unreal project"), lib_content);
    connect(sec_engines_, &CollapsibleSection::addClicked, this, &ExplorerSidebar::linkEngineRequested);
    lc_lay->addWidget(sec_engines_);

    sec_collections_ = new CollapsibleSection(
        QStringLiteral("Collections  (0)"), false, true, QStringLiteral("New Collection"), lib_content);
    connect(sec_collections_, &CollapsibleSection::addClicked, this, &ExplorerSidebar::newCollectionRequested);
    lc_lay->addWidget(sec_collections_);

    sec_tags_ = new CollapsibleSection(QStringLiteral("Tags  (0)"), false, false, {}, lib_content);
    tags_flow_host_ = new QWidget(sec_tags_->bodyWidget());
    tags_flow_host_->setMinimumWidth(0);
    tags_flow_ = new FlowLayout(tags_flow_host_, 0, 5, 5);
    sec_tags_->bodyLayout()->addWidget(tags_flow_host_);
    lc_lay->addWidget(sec_tags_);

    sec_saved_searches_ = new CollapsibleSection(
        QStringLiteral("Saved Searches  (0)"), false, false, {}, lib_content);
    lc_lay->addWidget(sec_saved_searches_);

    lc_lay->addStretch(1);
    lib_scroll->setWidget(lib_content);
    lib_lay->addWidget(lib_scroll, 1);

    // Bottom Pane: EXPLORER
    auto* exp_pane = new QWidget(v_splitter_);
    exp_pane->setMinimumHeight(140);
    exp_pane->setMinimumWidth(0);
    auto* exp_lay = new QVBoxLayout(exp_pane);
    exp_lay->setContentsMargins(0, 2, 0, 0);
    exp_lay->setSpacing(4);

    auto* exp_hdr = new QHBoxLayout();
    exp_hdr->setContentsMargins(0, 0, 0, 0);
    explorer_title_ = new QLabel(QStringLiteral("Project folders"), exp_pane);
    explorer_title_->setProperty("role", QStringLiteral("section-title"));
    exp_hdr->addWidget(explorer_title_, 1);

    explorer_action_btn_ = new QToolButton(exp_pane);
    explorer_action_btn_->setProperty("iconOnly", QStringLiteral("true"));
    explorer_action_btn_->setFixedSize(26, 26);
    explorer_action_btn_->setIconSize(QSize(14, 14));
    connect(explorer_action_btn_, &QToolButton::clicked, this, [this]() {
        FolderId target = kInvalidFolderId;
        if (QTreeWidgetItem* sel = folder_tree_->currentItem()) {
            target = static_cast<FolderId>(sel->data(0, kRoleFolderId).toUInt());
        }
        QMenu menu(this);
        if (scope_mode_ == ScopeKind::Source) {
            menu.addAction(QStringLiteral("Add source folder…"), this, [this]() { emit addSourceFolderRequested(); });
            menu.addAction(QStringLiteral("Add cloud folder (Dropbox, Google Drive, OneDrive)…"), this,
                           [this]() { emit addCloudSourceRequested(); });
        } else {
            menu.addAction(QStringLiteral("New folder"), this, [this, target]() { emit newFolderInRequested(target); });
            menu.addAction(QStringLiteral("Import files…"), this, [this, target]() { emit importFilesRequested(target, false); });
            menu.addAction(QStringLiteral("Import a folder…"), this, [this, target]() { emit importFilesRequested(target, true); });
        }
        menu.exec(explorer_action_btn_->mapToGlobal(QPoint(0, explorer_action_btn_->height() + 2)));
    });
    exp_hdr->addWidget(explorer_action_btn_, 0);
    exp_lay->addLayout(exp_hdr);

    folder_tree_ = new ExplorerTreeWidget(exp_pane);
    tree_scroll_bar_ = new FluidScrollBar(Qt::Vertical, folder_tree_);
    folder_tree_->setVerticalScrollBar(tree_scroll_bar_);
    folder_tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(folder_tree_, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item, int) {
        if (suppress_signals_ || !item) return;
        const FolderId fid = static_cast<FolderId>(item->data(0, kRoleFolderId).toUInt());
        if (fid != kInvalidFolderId) {
            emit folderSelected(fid);
        }
    });
    connect(folder_tree_, &QWidget::customContextMenuRequested, this, &ExplorerSidebar::showTreeContextMenu);
    connect(folder_tree_, &ExplorerTreeWidget::filesDroppedOnFolder, this, &ExplorerSidebar::filesDroppedOnFolder);
    exp_lay->addWidget(folder_tree_, 1);

    v_splitter_->addWidget(lib_pane);
    v_splitter_->addWidget(exp_pane);
    v_splitter_->setSizes({195, 420});
    root->addWidget(v_splitter_, 1);
}

void ExplorerSidebar::setAppearance(const ThemeTokens& tokens, bool reduced_motion) {
    // Theme change: icons and colors are baked into items/widgets, so force a full rebuild next refresh.
    tree_structure_sig_ = 0;
    collections_sig_.clear();
    tags_sig_.clear();
    saved_searches_sig_.clear();
    tokens_ = tokens;
    reduced_motion_ = reduced_motion;

    project_menu_btn_->setIcon(renderIcon(QStringLiteral("more"), 15, tokens_.icon_secondary));
    v_splitter_->setThemeTokens(tokens, reduced_motion);
    lib_scroll_bar_->setThemeTokens(tokens, reduced_motion);
    tree_scroll_bar_->setThemeTokens(tokens, reduced_motion);
    sec_collections_->setThemeTokens(tokens);
    sec_tags_->setThemeTokens(tokens);
    sec_saved_searches_->setThemeTokens(tokens);
    sec_engines_->setThemeTokens(tokens);
    setEngines(engine_rows_);
    syncModeBannerAndButtons();
}

void ExplorerSidebar::setEngines(const std::vector<EngineRow>& rows) {
    engine_rows_ = rows;
    clearLayoutWidgets(sec_engines_->bodyLayout());
    sec_engines_->setTitle(isPro() ? QStringLiteral("Engines  (%1)").arg(rows.size()) : QStringLiteral("Engines  · Pro"));
    if (rows.empty() || !isPro()) {
        auto* hint = new QPushButton(isPro() ? QStringLiteral("+ Link Godot, Unity or Unreal") : QStringLiteral("Godot, Unity, Unreal in Pro"),
                                     sec_engines_->bodyWidget());
        hint->setObjectName(QStringLiteral("engineHint"));
        hint->setProperty("variant", QStringLiteral("nav"));
        connect(hint, &QPushButton::clicked, this, &ExplorerSidebar::linkEngineRequested);
        sec_engines_->bodyLayout()->addWidget(hint);
        return;
    }
    for (const auto& r : rows) {
        const QString status = r.ok ? (r.is_default ? QStringLiteral("Default") : QStringLiteral("Linked")) : QStringLiteral("Missing");
        auto* btn = new ElidedNavButton(QStringLiteral("%1  ·  %2").arg(r.label, status), sec_engines_->bodyWidget());
        btn->setProperty("variant", QStringLiteral("nav"));
        btn->setToolTip(QString::fromStdWString(r.project_root) +
                        (r.ok ? QString() : QStringLiteral("\nFolder not found: click to re-link or remove.")));
        // Small coloured badge with the engine's initial, so engines are recognisable at a glance.
        QPixmap pm(18 * 2, 18 * 2);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::transparent);
        {
            QPainter p(&pm);
            p.setRenderHint(QPainter::Antialiasing, true);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(r.ok ? r.badge_color : tokens_.danger));
            p.drawRoundedRect(QRectF(0.5, 0.5, 17, 17), 4, 4);
            p.setPen(QColor(QStringLiteral("#FFFFFF")));
            QFont f = font();
            f.setPixelSize(r.badge.size() > 1 ? 8 : 10);
            f.setBold(true);
            p.setFont(f);
            p.drawText(QRectF(0, 0, 18, 18), Qt::AlignCenter, r.badge);
        }
        btn->setIcon(QIcon(pm));
        btn->setIconSize(QSize(18, 18));
        const std::wstring root = r.project_root;
        connect(btn, &QPushButton::clicked, this, [this, btn, root]() {
            emit engineClicked(root, btn->mapToGlobal(QPoint(0, btn->height())));
        });
        btn->setToolTip(btn->toolTip() + QStringLiteral("\nDrop assets here to send them to this engine."));
        DropForwarder::install(btn, [this, root](const std::vector<std::wstring>& paths) { emit filesDroppedOnEngine(root, paths); });
        sec_engines_->bodyLayout()->addWidget(btn);
    }
}

void ExplorerSidebar::setProjects(const std::vector<ProjectEntry>& projects, const std::string& active_id) {
    suppress_signals_ = true;
    project_combo_->clear();
    has_active_project_ = false;
    if (projects.empty()) {
        project_combo_->addItem(QStringLiteral("No projects yet"), QStringLiteral(""));
    } else {
        int active_idx = 0;
        for (std::size_t i = 0; i < projects.size(); ++i) {
            project_combo_->addItem(
                QString::fromStdString(projects[i].name),
                QString::fromStdString(projects[i].id));
            if (projects[i].id == active_id) {
                active_idx = static_cast<int>(i);
                has_active_project_ = true;
            }
        }
        project_combo_->setCurrentIndex(active_idx);
        project_combo_->setToolTip(project_combo_->currentText());
    }
    suppress_signals_ = false;
}

void ExplorerSidebar::setScopeMode(ScopeKind scope) {
    scope_mode_ = scope;
    syncModeBannerAndButtons();
}

void ExplorerSidebar::syncModeBannerAndButtons() {
    suppress_signals_ = true;
    const bool is_src = (scope_mode_ == ScopeKind::Source);
    btn_mode_source_->setChecked(is_src);
    btn_mode_workspace_->setChecked(!is_src);

    btn_mode_source_->setIcon(renderIcon(
        QStringLiteral("shield"), 14, is_src ? tokens_.accent_text : tokens_.icon_secondary));
    btn_mode_workspace_->setIcon(renderIcon(
        QStringLiteral("workspace"), 14, !is_src ? tokens_.accent_text : tokens_.icon_secondary));

    const QString scope_str = is_src ? QStringLiteral("source") : QStringLiteral("workspace");
    scope_pill_->setProperty("scope", scope_str);
    scope_label_->setProperty("scopeText", QStringLiteral("hint"));
    scope_label_->setToolTip(is_src ? QStringLiteral("Sources are protected: PixelTrunk never moves or renames files in them.")
                                    : QStringLiteral("The Workspace is your game's own asset folder: organise freely."));
    if (is_src) {
        scope_icon_->setPixmap(renderIconPixmap(QStringLiteral("shield"), 14, tokens_.source_fg));
        scope_label_->setFullText(QStringLiteral("Your downloaded packs. Pick from here to add to the game."));
        explorer_title_->setText(QStringLiteral("Source packs"));
        explorer_action_btn_->setIcon(renderIcon(QStringLiteral("plus"), 14, tokens_.icon_secondary));
        explorer_action_btn_->setToolTip(QStringLiteral("Add source folder, pack or cloud folder"));
        explorer_action_btn_->setAccessibleName(explorer_action_btn_->toolTip());
    } else {
        scope_icon_->setPixmap(renderIconPixmap(QStringLiteral("workspace"), 14, tokens_.workspace_fg));
        scope_label_->setFullText(QStringLiteral("Assets copied into this game, ready for your engine."));
        explorer_title_->setText(QStringLiteral("Project folders"));
        explorer_action_btn_->setIcon(renderIcon(QStringLiteral("plus"), 14, tokens_.icon_secondary));
        explorer_action_btn_->setToolTip(QStringLiteral("Add to workspace: new folder or import files"));
        explorer_action_btn_->setAccessibleName(explorer_action_btn_->toolTip());
    }
    scope_pill_->style()->unpolish(scope_pill_);
    scope_pill_->style()->polish(scope_pill_);
    scope_label_->style()->unpolish(scope_label_);
    scope_label_->style()->polish(scope_label_);
    suppress_signals_ = false;
}

void ExplorerSidebar::refreshFromSnapshot(
    const IndexSnapshot* snapshot,
    bool recursive_counts,
    bool all_assets_mode,
    FolderId current_folder_id,
    const VirtualViewState& virtual_view,
    const std::wstring& cut_folder_path_cf) {
    suppress_signals_ = true;

    std::size_t total_assets = 0;
    std::size_t fav_count = 0;
    std::unordered_map<std::string, int> col_counts;

    if (snapshot) {
        total_assets = snapshot->assets.size();
        for (const auto& a : snapshot->assets) {
            if (a.favorite) ++fav_count;
            for (const auto& cid : a.collection_ids) {
                ++col_counts[cid];
            }
        }
    }

    nav_all_assets_->setFullText(QStringLiteral("All Assets  (%1)").arg(total_assets));
    nav_all_assets_->setChecked(all_assets_mode && virtual_view.kind == VirtualViewKind::None);
    nav_all_assets_->setIcon(renderIcon(QStringLiteral("grid"), 14, tokens_.icon_secondary));

    nav_favorites_->setFullText(QStringLiteral("Favorites  (%1)").arg(fav_count));
    const bool fav_active = (virtual_view.kind == VirtualViewKind::Favorites);
    nav_favorites_->setChecked(fav_active);
    nav_favorites_->setIcon(renderIcon(
        fav_active ? QStringLiteral("star_filled") : QStringLiteral("star"),
        14,
        fav_active ? tokens_.star_active : tokens_.icon_secondary));

    // Collections section (rebuilt only when names, counts or the active collection change)
    {
        QString sig = QStringLiteral("%1|").arg(static_cast<int>(virtual_view.kind)) + QString::fromStdString(virtual_view.id_or_tag);
        if (snapshot) {
            for (const auto& col : snapshot->collections) {
                sig += QStringLiteral("|%1:%2:%3:%4").arg(QString::fromStdString(col.id), QString::fromStdString(col.name),
                                                       QString::fromStdString(col.color_hex)).arg(col_counts[col.id]);
            }
        }
        if (sig != collections_sig_) {
            collections_sig_ = sig;
            clearLayoutWidgets(sec_collections_->bodyLayout());
            const std::size_t n_cols = snapshot ? snapshot->collections.size() : 0;
            sec_collections_->setTitle(QStringLiteral("Collections  (%1)").arg(n_cols));
            if (snapshot) {
                for (const auto& col : snapshot->collections) {
                    const int cnt = col_counts[col.id];
                    auto* btn = new ElidedNavButton(
                        QStringLiteral("%1  (%2)").arg(QString::fromStdString(col.name)).arg(cnt),
                        sec_collections_->bodyWidget());
                    btn->setProperty("variant", QStringLiteral("nav"));
                    btn->setCheckable(true);
                    btn->setChecked(virtual_view.kind == VirtualViewKind::Collection && virtual_view.id_or_tag == col.id);
                    btn->setIcon(renderIcon(QStringLiteral("collection"), 14, QString::fromStdString(col.color_hex)));
                    btn->setContextMenuPolicy(Qt::CustomContextMenu);
                    const std::string cid = col.id;
                    const std::string cname = col.name;
                    connect(btn, &QPushButton::clicked, this, [this, cid, cname]() {
                        emit collectionSelected(cid, cname);
                    });
                    DropForwarder::install(btn, [this, cid](const std::vector<std::wstring>& paths) { emit filesDroppedOnCollection(cid, paths); });
                    connect(btn, &QWidget::customContextMenuRequested, this, [this, btn, cid](const QPoint& p) {
                        QMenu m(this);
                        QAction* del = m.addAction(
                            renderIcon(QStringLiteral("trash"), 14, tokens_.danger),
                            QStringLiteral("Delete Collection"));
                        connect(del, &QAction::triggered, this, [this, cid]() { emit deleteCollectionRequested(cid); });
                        m.exec(btn->mapToGlobal(p));
                    });
                    sec_collections_->bodyLayout()->addWidget(btn);
                }
            }
        }
    }

    // Tags section (rebuilt only when tags/counts or the active tag change)
    {
        QString sig = QStringLiteral("%1|").arg(static_cast<int>(virtual_view.kind)) + QString::fromStdString(virtual_view.id_or_tag);
        if (snapshot) {
            for (const auto& [tag, cnt] : snapshot->tag_counts) {
                sig += QStringLiteral("|%1:%2").arg(QString::fromStdString(tag)).arg(cnt);
            }
        }
        if (sig != tags_sig_) {
            tags_sig_ = sig;
            clearLayoutWidgets(tags_flow_);
            const std::size_t n_tags = snapshot ? snapshot->tag_counts.size() : 0;
            sec_tags_->setTitle(QStringLiteral("Tags  (%1)").arg(n_tags));
            if (snapshot) {
                for (const auto& [tag, cnt] : snapshot->tag_counts) {
                    const QString tag_label = QStringLiteral("#%1 · %2").arg(QString::fromStdString(tag)).arg(cnt);
                    auto* chip = new QPushButton(tag_label, tags_flow_host_);
                    chip->setProperty("variant", QStringLiteral("chip"));
                    chip->setCheckable(true);
                    chip->setChecked(virtual_view.kind == VirtualViewKind::Tag && virtual_view.id_or_tag == tag);
                    chip->setMaximumWidth(170);
                    chip->setToolTip(tag_label);
                    const std::string t_copy = tag;
                    connect(chip, &QPushButton::clicked, this, [this, t_copy]() { emit tagSelected(t_copy); });
                    tags_flow_->addWidget(chip);
                }
            }
        }
    }

    // Saved Searches section (rebuilt only when the list or the active search changes)
    {
        QString sig = QStringLiteral("%1|").arg(static_cast<int>(virtual_view.kind)) + QString::fromStdString(virtual_view.id_or_tag);
        if (snapshot) {
            for (const auto& item : snapshot->saved_searches) {
                sig += QStringLiteral("|%1:%2").arg(QString::fromStdString(item.id), QString::fromStdString(item.name));
            }
        } else {
            sig += QStringLiteral("|<none>");
        }
        if (sig != saved_searches_sig_) {
            saved_searches_sig_ = sig;
            clearLayoutWidgets(sec_saved_searches_->bodyLayout());
            const std::size_t n_ss = snapshot ? snapshot->saved_searches.size() : 0;
            sec_saved_searches_->setTitle(QStringLiteral("Saved Searches  (%1)").arg(n_ss));
            if (!snapshot || snapshot->saved_searches.empty()) {
                auto* none_lbl = new QLabel(QStringLiteral("No saved searches yet"), sec_saved_searches_->bodyWidget());
                none_lbl->setProperty("role", QStringLiteral("muted"));
                none_lbl->setMinimumWidth(0);
                none_lbl->setWordWrap(true);
                sec_saved_searches_->bodyLayout()->addWidget(none_lbl);
            } else {
                for (const auto& ss : snapshot->saved_searches) {
                    auto* btn = new ElidedNavButton(QString::fromStdString(ss.name), sec_saved_searches_->bodyWidget());
                    btn->setProperty("variant", QStringLiteral("nav"));
                    btn->setCheckable(true);
                    btn->setChecked(virtual_view.kind == VirtualViewKind::SavedSearch && virtual_view.id_or_tag == ss.id);
                    btn->setIcon(renderIcon(QStringLiteral("bookmark"), 14, tokens_.icon_secondary));
                    btn->setContextMenuPolicy(Qt::CustomContextMenu);
                    const SavedSearchItem ss_copy = ss;
                    connect(btn, &QPushButton::clicked, this, [this, ss_copy]() {
                        emit savedSearchSelected(ss_copy);
                    });
                    connect(btn, &QWidget::customContextMenuRequested, this, [this, btn, ss_copy](const QPoint& p) {
                        QMenu m(this);
                        QAction* ap = m.addAction(QStringLiteral("Apply Saved Search"));
                        QAction* dl = m.addAction(
                            renderIcon(QStringLiteral("trash"), 14, tokens_.danger),
                            QStringLiteral("Delete Saved Search"));
                        connect(ap, &QAction::triggered, this, [this, ss_copy]() { emit savedSearchSelected(ss_copy); });
                        connect(dl, &QAction::triggered, this, [this, ss_copy]() { emit deleteSavedSearchRequested(ss_copy.id); });
                        m.exec(btn->mapToGlobal(p));
                    });
                    sec_saved_searches_->bodyLayout()->addWidget(btn);
                }
            }
        }
    }

    refreshFolderTree(snapshot, recursive_counts, all_assets_mode, current_folder_id, virtual_view, cut_folder_path_cf);
    suppress_signals_ = false;
}

QTreeWidget* ExplorerSidebar::folderTree() const noexcept {
    return folder_tree_;
}

void ExplorerSidebar::refreshFolderTree(
    const IndexSnapshot* snapshot,
    bool recursive_counts,
    bool all_assets_mode,
    FolderId current_folder_id,
    const VirtualViewState& virtual_view,
    const std::wstring& cut_folder_path_cf) {
    auto countForFolder = [&](const FolderEntry& f) -> std::uint32_t {
        return recursive_counts ? f.recursive_asset_count : f.direct_asset_count;
    };
    auto labelFor = [&](const FolderEntry& f, bool is_root) -> QString {
        const QString name = QString::fromStdWString(f.name);
        if (!f.available) return QStringLiteral("%1  (Unavailable)").arg(name);
        const std::uint32_t cnt = (is_root && f.scope == ScopeKind::Workspace) ? f.recursive_asset_count : countForFolder(f);
        if (is_root) return QStringLiteral("%1  (%2)").arg(name).arg(cnt);
        return cnt > 0 ? QStringLiteral("%1  (%2)").arg(name).arg(cnt) : name;
    };

    // 1. Structure signature: project + mode + every visible folder path and availability, in tree order.
    std::size_t sig = std::hash<int>{}(static_cast<int>(scope_mode_));
    auto mix = [&sig](std::size_t h) { sig ^= h + 0x9e3779b97f4a7c15ULL + (sig << 6) + (sig >> 2); };
    std::vector<FolderId> roots;
    if (snapshot) {
        mix(std::hash<std::string>{}(snapshot->project_id));
        if (scope_mode_ == ScopeKind::Source) {
            roots = snapshot->source_root_ids;
        } else if (snapshot->findFolder(snapshot->workspace_root_id)) {
            roots.push_back(snapshot->workspace_root_id);
        }
        std::vector<FolderId> stack(roots.rbegin(), roots.rend());
        while (!stack.empty()) {
            const FolderEntry* f = snapshot->findFolder(stack.back());
            stack.pop_back();
            if (!f) continue;
            mix(std::hash<std::wstring>{}(f->path_cf));
            mix(f->available ? 1u : 2u);
            mix(f->children.size());
            for (auto it = f->children.rbegin(); it != f->children.rend(); ++it) stack.push_back(*it);
        }
    } else {
        sig = 0;
    }

    const bool rebuild = (sig != tree_structure_sig_) || tree_items_by_path_cf_.empty() != (snapshot == nullptr);
    std::unordered_map<std::wstring, bool> expanded_before;
    const int scroll_before = folder_tree_->verticalScrollBar() ? folder_tree_->verticalScrollBar()->value() : 0;
    QTreeWidgetItem* item_to_select = nullptr;

    if (rebuild) {
        for (const auto& [path_cf, item] : tree_items_by_path_cf_) {
            expanded_before.emplace(path_cf, item->isExpanded());
        }
        folder_tree_->setUpdatesEnabled(false);
        folder_tree_->clear();
        tree_items_by_path_cf_.clear();
        tree_structure_sig_ = sig;
    }

    auto applyItemState = [&](QTreeWidgetItem* item, const FolderEntry& f, bool is_root) {
        const QString label = labelFor(f, is_root);
        if (item->text(0) != label) item->setText(0, label);
        item->setData(0, kRoleFolderId, static_cast<uint>(f.id));
        const bool is_cut = (!cut_folder_path_cf.empty() && f.path_cf == cut_folder_path_cf);
        const bool cut_before = item->data(0, Qt::UserRole + 20).toBool();
        if (rebuild || is_cut != cut_before) {
            item->setData(0, Qt::UserRole + 20, is_cut);
            QString icon_name = QStringLiteral("folder");
            QString icon_color = is_cut ? tokens_.text_disabled : tokens_.icon_secondary;
            if (is_root && f.scope == ScopeKind::Source) {
                icon_name = QStringLiteral("source_folder");
                icon_color = f.available ? tokens_.source_fg : tokens_.text_disabled;
            } else if (is_root) {
                icon_name = QStringLiteral("workspace");
                icon_color = f.available ? tokens_.workspace_fg : tokens_.text_disabled;
            }
            item->setIcon(0, renderIcon(icon_name, is_root ? 16 : 15, icon_color));
            if (is_cut || !f.available) {
                item->setForeground(0, QColor(tokens_.text_disabled));
            } else {
                item->setData(0, Qt::ForegroundRole, QVariant());
            }
        }
        if (!all_assets_mode && virtual_view.kind == VirtualViewKind::None && f.id == current_folder_id) {
            item_to_select = item;
        }
    };

    auto restoreExpansion = [&](QTreeWidgetItem* item, const std::wstring& path_cf, bool default_expanded) {
        const auto it = expanded_before.find(path_cf);
        item->setExpanded(it != expanded_before.end() ? it->second : default_expanded);
    };

    auto populateChildren = [&](auto& self, QTreeWidgetItem* parent_item, FolderId fid, const QString& sub_kind,
                                bool default_expanded) -> void {
        const FolderEntry* f = snapshot->findFolder(fid);
        if (!f) return;
        for (FolderId cid : f->children) {
            const FolderEntry* cf = snapshot->findFolder(cid);
            if (!cf) continue;
            QTreeWidgetItem* child = nullptr;
            if (rebuild) {
                child = new QTreeWidgetItem(parent_item);
                child->setData(0, kRoleNodeKind, sub_kind);
                child->setData(0, kRoleFolderPath, QString::fromStdWString(cf->path));
                child->setToolTip(0, QString::fromStdWString(cf->path));
                tree_items_by_path_cf_[cf->path_cf] = child;
            } else {
                const auto it = tree_items_by_path_cf_.find(cf->path_cf);
                if (it == tree_items_by_path_cf_.end()) continue;
                child = it->second;
            }
            applyItemState(child, *cf, false);
            self(self, child, cid, sub_kind, default_expanded);
            if (rebuild && child->childCount() > 0) restoreExpansion(child, cf->path_cf, default_expanded);
        }
    };

    if (snapshot) {
        if (scope_mode_ == ScopeKind::Source) {
            QTreeWidgetItem* heading = nullptr;
            if (rebuild) {
                heading = new QTreeWidgetItem(folder_tree_, {QStringLiteral("Source packs")});
                heading->setFlags(Qt::ItemIsEnabled);
                heading->setData(0, kRoleNodeKind, QStringLiteral("sources_heading"));
                heading->setData(0, kRoleFolderId, static_cast<uint>(kInvalidFolderId));
                heading->setForeground(0, QColor(tokens_.text_muted));
            }
            for (FolderId sroot_id : snapshot->source_root_ids) {
                const FolderEntry* sf = snapshot->findFolder(sroot_id);
                if (!sf) continue;
                QTreeWidgetItem* sitem = nullptr;
                if (rebuild) {
                    sitem = new QTreeWidgetItem(heading);
                    sitem->setData(0, kRoleNodeKind, QStringLiteral("source_root"));
                    sitem->setData(0, kRoleFolderPath, QString::fromStdWString(sf->path));
                    sitem->setToolTip(0, QString::fromStdWString(sf->path));
                    tree_items_by_path_cf_[sf->path_cf] = sitem;
                } else {
                    const auto it = tree_items_by_path_cf_.find(sf->path_cf);
                    if (it == tree_items_by_path_cf_.end()) continue;
                    sitem = it->second;
                }
                applyItemState(sitem, *sf, true);
                populateChildren(populateChildren, sitem, sroot_id, QStringLiteral("source_sub"), false);
                if (rebuild) restoreExpansion(sitem, sf->path_cf, true);
            }
            if (rebuild && heading) heading->setExpanded(true);
        } else if (const FolderEntry* wf = snapshot->findFolder(snapshot->workspace_root_id)) {
            QTreeWidgetItem* witem = nullptr;
            if (rebuild) {
                witem = new QTreeWidgetItem(folder_tree_);
                witem->setData(0, kRoleNodeKind, QStringLiteral("workspace_root"));
                witem->setData(0, kRoleFolderPath, QString::fromStdWString(wf->path));
                QFont bf = witem->font(0);
                bf.setWeight(QFont::DemiBold);
                witem->setFont(0, bf);
                tree_items_by_path_cf_[wf->path_cf] = witem;
            } else {
                const auto it = tree_items_by_path_cf_.find(wf->path_cf);
                if (it != tree_items_by_path_cf_.end()) witem = it->second;
            }
            if (witem) {
                witem->setData(0, kRoleFolderAvailable, wf->available);
                witem->setToolTip(
                    0,
                    wf->available
                        ? QString::fromStdWString(wf->path)
                        : QStringLiteral("%1\n(Workspace folder not found — use Reconnect Workspace...)")
                              .arg(QString::fromStdWString(wf->path)));
                applyItemState(witem, *wf, true);
                populateChildren(populateChildren, witem, wf->id, QStringLiteral("workspace_sub"), true);
                if (rebuild) restoreExpansion(witem, wf->path_cf, true);
            }
        }
    }

    if (rebuild) {
        folder_tree_->setUpdatesEnabled(true);
        if (folder_tree_->verticalScrollBar()) folder_tree_->verticalScrollBar()->setValue(scroll_before);
    }
    if (item_to_select) {
        if (folder_tree_->currentItem() != item_to_select) {
            folder_tree_->setCurrentItem(item_to_select);
            folder_tree_->scrollToItem(item_to_select);
        }
    } else if (folder_tree_->currentItem()) {
        folder_tree_->setCurrentItem(nullptr);
    }
}

void ExplorerSidebar::showProjectMenu() {
    QMenu m(this);
    QAction* a_new = m.addAction(
        renderIcon(QStringLiteral("plus"), 14, tokens_.icon_secondary),
        QStringLiteral("New Project..."));
    connect(a_new, &QAction::triggered, this, &ExplorerSidebar::newProjectRequested);

    QAction* a_ren = m.addAction(
        renderIcon(QStringLiteral("rename"), 14, tokens_.icon_secondary),
        QStringLiteral("Rename Project..."));
    a_ren->setEnabled(has_active_project_);
    connect(a_ren, &QAction::triggered, this, &ExplorerSidebar::renameProjectRequested);

    QAction* a_imp = m.addAction(
        renderIcon(QStringLiteral("copy"), 14, tokens_.icon_secondary),
        QStringLiteral("Import from v0.9 RC6.2..."));
    connect(a_imp, &QAction::triggered, this, &ExplorerSidebar::importFromRc62Requested);

    m.addSeparator();

    QAction* a_rem = m.addAction(
        renderIcon(QStringLiteral("trash"), 14, tokens_.danger),
        QStringLiteral("Remove Project Reference..."));
    a_rem->setEnabled(has_active_project_);
    connect(a_rem, &QAction::triggered, this, &ExplorerSidebar::removeProjectRequested);

    m.exec(project_menu_btn_->mapToGlobal(project_menu_btn_->rect().bottomLeft()));
}

void ExplorerSidebar::showTreeContextMenu(const QPoint& pos) {
    bool can_paste = false;
    bool can_undo = false;
    emit treeContextMenuQuery(can_paste, can_undo);

    QTreeWidgetItem* item = folder_tree_->itemAt(pos);
    QMenu m(this);

    if (!item) {
        if (scope_mode_ == ScopeKind::Source) {
            QAction* a = m.addAction(
                renderIcon(QStringLiteral("plus"), 14, tokens_.icon_secondary),
                QStringLiteral("Add Source Folder..."));
            connect(a, &QAction::triggered, this, &ExplorerSidebar::addSourceFolderRequested);
        } else {
            QAction* a = m.addAction(
                renderIcon(QStringLiteral("new_folder"), 14, tokens_.icon_secondary),
                QStringLiteral("New Folder..."));
            connect(a, &QAction::triggered, this, [this]() { emit newFolderInRequested(kInvalidFolderId); });
        }
        m.exec(folder_tree_->viewport()->mapToGlobal(pos));
        return;
    }

    const QString kind = item->data(0, kRoleNodeKind).toString();
    const FolderId fid = static_cast<FolderId>(item->data(0, kRoleFolderId).toUInt());
    const std::wstring fpath = item->data(0, kRoleFolderPath).toString().toStdWString();

    if (kind == QStringLiteral("sources_heading")) {
        QAction* a = m.addAction(
            renderIcon(QStringLiteral("plus"), 14, tokens_.icon_secondary),
            QStringLiteral("Add Source Folder..."));
        connect(a, &QAction::triggered, this, &ExplorerSidebar::addSourceFolderRequested);
    } else if (kind == QStringLiteral("source_root")) {
        // Source Root: NEVER Rename, Cut, Hide, or Delete!
        connect(m.addAction(QStringLiteral("Open Source")), &QAction::triggered, this, [this, fid]() {
            emit folderSelected(fid);
        });
        connect(m.addAction(
                    renderIcon(QStringLiteral("new_folder"), 14, tokens_.icon_secondary),
                    QStringLiteral("New Folder...")),
                &QAction::triggered, this, [this, fid]() { emit newFolderInRequested(fid); });
        QAction* ap = m.addAction(
            renderIcon(QStringLiteral("paste"), 14, tokens_.icon_secondary),
            QStringLiteral("Paste Here\tCtrl+V"));
        ap->setEnabled(can_paste);
        connect(ap, &QAction::triggered, this, [this, fid]() { emit pasteIntoFolderRequested(fid); });
        connect(m.addAction(
                    renderIcon(QStringLiteral("copy"), 14, tokens_.icon_secondary),
                    QStringLiteral("Copy Path")),
                &QAction::triggered, this, [this, fpath]() { emit copyFolderPathRequested(fpath); });
        connect(m.addAction(QStringLiteral("Open in Explorer")), &QAction::triggered, this, [this, fpath]() {
            emit revealInExplorerRequested(fpath);
        });
        m.addSeparator();
        connect(m.addAction(QStringLiteral("Reconnect Source Folder...")), &QAction::triggered, this, [this, fpath]() {
            emit reconnectSourceRequested(fpath);
        });
        connect(m.addAction(
                    renderIcon(QStringLiteral("trash"), 14, tokens_.danger),
                    QStringLiteral("Remove Source Reference")),
                &QAction::triggered, this, [this, fpath]() { emit removeSourceReferenceRequested(fpath); });
    } else if (kind == QStringLiteral("source_sub")) {
        connect(m.addAction(QStringLiteral("Open Folder")), &QAction::triggered, this, [this, fid]() {
            emit folderSelected(fid);
        });
        connect(m.addAction(
                    renderIcon(QStringLiteral("new_folder"), 14, tokens_.icon_secondary),
                    QStringLiteral("New Subfolder...")),
                &QAction::triggered, this, [this, fid]() { emit newFolderInRequested(fid); });
        m.addSeparator();
        connect(m.addAction(
                    renderIcon(QStringLiteral("rename"), 14, tokens_.icon_secondary),
                    QStringLiteral("Rename Folder...")),
                &QAction::triggered, this, [this, fid]() { emit renameFolderRequested(fid); });
        connect(m.addAction(
                    renderIcon(QStringLiteral("cut"), 14, tokens_.icon_secondary),
                    QStringLiteral("Cut Folder")),
                &QAction::triggered, this, [this, fid]() { emit cutFolderRequested(fid); });
        QAction* ap = m.addAction(
            renderIcon(QStringLiteral("paste"), 14, tokens_.icon_secondary),
            QStringLiteral("Paste Here\tCtrl+V"));
        ap->setEnabled(can_paste);
        connect(ap, &QAction::triggered, this, [this, fid]() { emit pasteIntoFolderRequested(fid); });
        connect(m.addAction(
                    renderIcon(QStringLiteral("copy"), 14, tokens_.icon_secondary),
                    QStringLiteral("Copy Path")),
                &QAction::triggered, this, [this, fpath]() { emit copyFolderPathRequested(fpath); });
        connect(m.addAction(QStringLiteral("Open in Explorer")), &QAction::triggered, this, [this, fpath]() {
            emit revealInExplorerRequested(fpath);
        });
        m.addSeparator();
        connect(m.addAction(
                    renderIcon(QStringLiteral("eye_off"), 14, tokens_.icon_secondary),
                    QStringLiteral("Remove from Library (Hide)")),
                &QAction::triggered, this, [this, fid]() { emit hideFolderFromLibraryRequested(fid); });
        connect(m.addAction(
                    renderIcon(QStringLiteral("trash"), 14, tokens_.danger),
                    QStringLiteral("Move Folder to Recycle Bin")),
                &QAction::triggered, this, [this, fid]() { emit deleteOrRecycleFolderRequested(fid); });
        QAction* au = m.addAction(
            renderIcon(QStringLiteral("undo"), 14, tokens_.icon_secondary),
            QStringLiteral("Undo"));
        au->setEnabled(can_undo);
        connect(au, &QAction::triggered, this, &ExplorerSidebar::undoRequested);
    } else if (kind == QStringLiteral("workspace_root")) {
        const bool ws_available = item->data(0, kRoleFolderAvailable).toBool();
        QAction* anf = m.addAction(
            renderIcon(QStringLiteral("new_folder"), 14, tokens_.icon_secondary),
            QStringLiteral("New Folder..."));
        anf->setEnabled(ws_available);
        connect(anf, &QAction::triggered, this, [this, fid]() { emit newFolderInRequested(fid); });

        QAction* ap = m.addAction(
            renderIcon(QStringLiteral("paste"), 14, tokens_.icon_secondary),
            QStringLiteral("Paste Here"));
        ap->setEnabled(ws_available && can_paste);
        connect(ap, &QAction::triggered, this, [this, fid]() { emit pasteIntoFolderRequested(fid); });

        m.addSeparator();

        QAction* aren_ws = m.addAction(
            renderIcon(QStringLiteral("rename"), 14, tokens_.icon_secondary),
            QStringLiteral("Rename Workspace..."));
        aren_ws->setEnabled(ws_available);
        connect(aren_ws, &QAction::triggered, this, &ExplorerSidebar::renameWorkspaceRequested);

        QAction* arec_ws = m.addAction(
            renderIcon(QStringLiteral("workspace"), 14, tokens_.icon_secondary),
            QStringLiteral("Reconnect Workspace..."));
        connect(arec_ws, &QAction::triggered, this, &ExplorerSidebar::reconnectWorkspaceRequested);

        m.addSeparator();

        QAction* au = m.addAction(
            renderIcon(QStringLiteral("undo"), 14, tokens_.icon_secondary),
            QStringLiteral("Undo"));
        au->setEnabled(ws_available && can_undo);
        connect(au, &QAction::triggered, this, &ExplorerSidebar::undoRequested);

        connect(m.addAction(
                    renderIcon(QStringLiteral("copy"), 14, tokens_.icon_secondary),
                    QStringLiteral("Copy Path")),
                &QAction::triggered, this, [this, fpath]() { emit copyFolderPathRequested(fpath); });

        QAction* aexp = m.addAction(QStringLiteral("Open in Explorer"));
        aexp->setEnabled(ws_available);
        connect(aexp, &QAction::triggered, this, [this, fpath]() {
            emit revealInExplorerRequested(fpath);
        });
    } else if (kind == QStringLiteral("workspace_sub")) {
        connect(m.addAction(
                    renderIcon(QStringLiteral("new_folder"), 14, tokens_.icon_secondary),
                    QStringLiteral("New Subfolder...")),
                &QAction::triggered, this, [this, fid]() { emit newFolderInRequested(fid); });
        m.addSeparator();
        connect(m.addAction(
                    renderIcon(QStringLiteral("rename"), 14, tokens_.icon_secondary),
                    QStringLiteral("Rename Folder...")),
                &QAction::triggered, this, [this, fid]() { emit renameFolderRequested(fid); });
        connect(m.addAction(
                    renderIcon(QStringLiteral("cut"), 14, tokens_.icon_secondary),
                    QStringLiteral("Cut Folder")),
                &QAction::triggered, this, [this, fid]() { emit cutFolderRequested(fid); });
        QAction* ap = m.addAction(
            renderIcon(QStringLiteral("paste"), 14, tokens_.icon_secondary),
            QStringLiteral("Paste Here"));
        ap->setEnabled(can_paste);
        connect(ap, &QAction::triggered, this, [this, fid]() { emit pasteIntoFolderRequested(fid); });
        m.addSeparator();
        connect(m.addAction(
                    renderIcon(QStringLiteral("trash"), 14, tokens_.danger),
                    QStringLiteral("Delete / Recycle Folder")),
                &QAction::triggered, this, [this, fid]() { emit deleteOrRecycleFolderRequested(fid); });
        QAction* au = m.addAction(
            renderIcon(QStringLiteral("undo"), 14, tokens_.icon_secondary),
            QStringLiteral("Undo"));
        au->setEnabled(can_undo);
        connect(au, &QAction::triggered, this, &ExplorerSidebar::undoRequested);
    }

    if (!m.isEmpty()) {
        m.exec(folder_tree_->viewport()->mapToGlobal(pos));
    }
}

}  // namespace iao::ui
