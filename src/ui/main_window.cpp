#include "ui/main_window.hpp"
#include "core/project_backup.hpp"
#include "ui/selection_bar.hpp"
#include "ui/feature_dialogs.hpp"
#include "ui/tool_dialogs.hpp"
#include "ui/media_dialogs.hpp"
#include "ui/release_dialogs.hpp"
#include "ui/floating_browser.hpp"
#include "ui/export_dialog.hpp"
#include "ui/smart_search_ui.hpp"
#include "ui/dialog_chrome.hpp"
#include "ui/prompt_dialogs.hpp"
#include "ui/blender_dialogs.hpp"
#include "ui/drop_forwarder.hpp"
#include "core/engine_sync.hpp"
#include "core/edition.hpp"
#include "core/online_drive.hpp"
#include "ui/online_backup_dialog.hpp"
#include <QThread>
#include "core/release_tools.hpp"
#include "core/credits.hpp"
#include <QPainter>
#include <QGuiApplication>
#include <QScreen>
#include <QRegularExpression>
#include <set>
#include "core/library_ops.hpp"
#include <QFileInfo>
#include <QProcess>
#include <QThreadPool>
#include <QPointer>
#include <QSettings>
#include "core/asset_tools.hpp"
#include "platform/cloud_folders.hpp"

#include "core/credits.hpp"
#include "core/search_query.hpp"
#include "pixeltrunk_version.h"
#include "platform/diagnostics_log.hpp"
#include "ui/icons.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifdef _WIN32
#include <windows.h>
#endif

#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QDesktopServices>
#include <QDir>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QMenu>
#include <QMessageBox>
#include <QMetaObject>
#include <QMimeData>
#include <QShortcut>
#include <QStyle>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <filesystem>

namespace iao::ui {

namespace {

// The PixelTrunk mark from the design: five pixels in a checker, drawn crisp at any size.
QPixmap pixelMark(int size, const QString& color) {
    QPixmap pm(size * 2, size * 2);
    pm.setDevicePixelRatio(2.0);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    const double c = size / 3.0;
    for (const auto& [x, y] : {std::pair{0, 0}, {2, 0}, {1, 1}, {0, 2}, {2, 2}}) p.fillRect(QRectF(x * c, y * c, c, c), QColor(color));
    return pm;
}

// A rounded square with a project's initials, coloured from its name so each project keeps its colour.
QPixmap initialsBadge(const QString& name, int size) {
    static const char* colors[] = {"#5EE08A", "#FF7AC6", "#FFC83D", "#5BC8FF", "#A98BFF", "#FF8A3D"};
    QString ini;
    for (const QString& w : name.split(QRegularExpression(QStringLiteral("[\\s_-]+")), Qt::SkipEmptyParts)) {
        ini += w.at(0).toUpper();
        if (ini.size() == 2) break;
    }
    if (ini.size() < 2 && name.size() > 1) ini = name.left(2).toUpper();
    const auto h = static_cast<std::size_t>(qHash(name));
    QPixmap pm(size * 2, size * 2);
    pm.setDevicePixelRatio(2.0);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(QString::fromLatin1(colors[h % 6])));
    p.drawRoundedRect(QRectF(0, 0, size, size), size * 0.27, size * 0.27);
    QFont f(uiFontFamily());
    f.setPixelSize(static_cast<int>(size * 0.46));
    f.setWeight(QFont::Bold);
    p.setFont(f);
    p.setPen(QColor(QStringLiteral("#101010")));
    p.drawText(QRectF(0, 0, size, size), Qt::AlignCenter, ini);
    return pm;
}

}  // namespace

MainWindow::MainWindow(const AppStartupOptions& opts, QWidget* parent)
    : QMainWindow(parent),
      startup_opts_(opts),
      data_dir_(opts.data_dir.empty() ? platform::defaultNativeDataDirectory()
                                      : platform::normalizeSeparators(opts.data_dir)),
      prefs_store_(opts.prefs_file.empty() ? (data_dir_ + platform::nat(L"\\preferences_v09.json"))
                                           : platform::normalizeSeparators(opts.prefs_file)),
      registry_(opts.projects_file.empty() ? (data_dir_ + platform::nat(L"\\projects.json"))
                                           : platform::normalizeSeparators(opts.projects_file)),
      engine_links_(data_dir_ + platform::nat(L"\\engine_links.json")),
      metadata_repo_(data_dir_ + platform::nat(L"\\metadata")),
      library_cache_(data_dir_ + platform::nat(L"\\cache\\library_cache.db")),
      thumbnails_(ThumbnailPipeline::kDefaultMaxCacheBytes, 0, nullptr),
      header_probe_(asset_index_, 0, nullptr),
      watcher_(this, 260),
      coordinator_(this) {
    coordinator_.setSubsystems(&watcher_, &thumbnails_);
    if (opts.enable_persistent_cache && library_cache_.open()) {
        thumbnails_.setPersistentCache(&library_cache_);
        header_probe_.setPersistentCache(&library_cache_);
    }

    prefs_ = prefs_store_.load();
    registry_.load();

    setWindowTitle(QStringLiteral("PixelTrunk %1 — Indie Asset Organizer v" PIXELTRUNK_VERSION).arg(QString::fromLatin1(editionName())));
    setWindowIcon(officialAppIcon());
    resize(1380, 860);
    setMinimumSize(940, 580);

    buildUi();
    bindShortcuts();
    QTimer::singleShot(0, this, &MainWindow::registerGlobalHotkey);
    auto_sync_timer_.setSingleShot(true);
    auto_sync_timer_.setInterval(1500);
    connect(&auto_sync_timer_, &QTimer::timeout, this, [this]() { runEngineSync(false, true); });
    applyPreferences(prefs_, false);

    // Thumbnail batch signal -> patch dimensions/alpha in-place and repaint viewport
    connect(&thumbnails_, &ThumbnailPipeline::batchReady, this,
            [this](const std::vector<ThumbnailDecodedItem>& items) {
                if (shutting_down_ || items.empty()) return;
                std::vector<AssetIndex::DecodedMetaPatch> patches;
                patches.reserve(items.size());
                std::vector<AssetId> ids;
                ids.reserve(items.size());
                for (const auto& it : items) {
                    ids.push_back(it.asset_id);
                    AssetIndex::DecodedMetaPatch p;
                    p.asset_id = it.asset_id;
                    p.path_cf = it.path_cf;
                    p.width = it.orig_width;
                    p.height = it.orig_height;
                    p.fmt = it.fmt;
                    p.has_alpha = it.has_alpha;
                    p.decode_failed = it.decode_failed;
                    p.identity = it.identity;
                    p.has_dhash = it.has_dhash;
                    p.dhash = it.dhash;
                    p.has_color = it.has_color;
                    p.dominant_rgb = it.dominant_rgb;
                    patches.push_back(std::move(p));
                }
                const auto patched = asset_index_.applyDecodedMetadataPatches(patches);
                if (!patched.empty()) {
                    grid_model_->notifyAssetsUpdated(patched);
                    // New fingerprints can add matches to an open "Find similar" view.
                    if (virtual_view_.kind == VirtualViewKind::Similar && !header_resync_timer_.isActive()) {
                        header_resync_timer_.start();
                    }
                }
                grid_panel_->view()->viewport()->update();
                inspector_->notifyThumbnailsReady();
            });

    // FilesystemWatcher refresh. Changes seen while a filesystem operation runs are not dropped: they
    // schedule one follow-up scan once the coordinator is idle again.
    connect(&watcher_, &FilesystemWatcher::changedPaths, this, [this](const QStringList& paths, bool overflow) {
        if (overflow) pending_change_overflow_ = true;
        for (const QString& p : paths) pending_change_paths_.push_back(p.toStdWString());
        if (pending_change_paths_.size() > IncrementalScanner::kMaxChangedPaths) pending_change_overflow_ = true;
    });
    connect(&watcher_, &FilesystemWatcher::changed, this, [this]() {
        if (shutting_down_) return;
        if (coordinator_.isBusy()) {
            rescan_pending_ = true;
            return;
        }
        requestAsyncProjectScan({}, ScanTrigger::Watcher);
    });
    connect(&coordinator_, &OperationCoordinator::busyChanged, this, [this](bool busy) {
        if (busy || shutting_down_ || !rescan_pending_ || scan_in_flight_) return;
        rescan_pending_ = false;
        requestAsyncProjectScan({}, ScanTrigger::Watcher);
    });

    // Background header probes refine dimensions/alpha in place; views repaint, and filters or sorts
    // that depend on those values are re-evaluated at most once per second (and once at the end).
    header_resync_timer_.setSingleShot(true);
    header_resync_timer_.setInterval(1000);
    connect(&header_resync_timer_, &QTimer::timeout, this, [this]() {
        if (!shutting_down_ && (filtersNeedDecodedDims() || virtual_view_.kind == VirtualViewKind::Similar)) {
            syncAllPresentations(grid_panel_->selectedAssetIds());
        }
    });
    connect(&header_probe_, &HeaderProbeService::headersUpdated, this,
            [this](const std::vector<AssetId>& ids, int remaining) {
                if (shutting_down_ || ids.empty()) return;
                grid_model_->notifyAssetsUpdated(ids);
                if (filtersNeedDecodedDims()) {
                    if (remaining == 0) {
                        header_resync_timer_.stop();
                        syncAllPresentations(grid_panel_->selectedAssetIds());
                    } else if (!header_resync_timer_.isActive()) {
                        header_resync_timer_.start();
                    }
                }
                inspector_->refreshMetadataIfShowing(ids, grid_panel_->selectedAssets());
            });

    similarity_progress_timer_.setInterval(1000);
    connect(&similarity_progress_timer_, &QTimer::timeout, this, [this]() {
        const std::size_t left = thumbnails_.backgroundPending();
        if (virtual_view_.kind != VirtualViewKind::Similar && left == 0) {
            similarity_progress_timer_.stop();
            return;
        }
        if (left == 0) {
            similarity_progress_timer_.stop();
            setStatusMessage(QStringLiteral("Similarity fingerprints ready (%1 match(es)).").arg(grid_model_->rowCount()));
        } else {
            setStatusMessage(QStringLiteral("Finding similar images — %1 file(s) left to fingerprint…").arg(left));
        }
    });

    // Folder clicks only mark navigation state dirty; it is written to disk once things settle.
    view_persist_timer_.setSingleShot(true);
    view_persist_timer_.setInterval(1500);
    connect(&view_persist_timer_, &QTimer::timeout, this, [this]() { registry_.flushPendingView(); });

    // OperationCoordinator progress & completion signals
    connect(&coordinator_, &OperationCoordinator::progressChanged, this, [this](const OperationProgress& prog) {
        if (shutting_down_) return;
        if (isTerminalPhase(prog.current_phase)) {
            op_progress_label_->setVisible(false);
            op_progress_bar_->setVisible(false);
            return;
        }
        op_progress_label_->setVisible(true);
        op_progress_bar_->setVisible(true);
        if (prog.total_files > 0) {
            op_progress_bar_->setRange(0, 100);
            op_progress_bar_->setValue(prog.percent());
            op_progress_label_->setText(
                QStringLiteral("%1: %2/%3 (%4%)")
                    .arg(QString::fromStdString(prog.current_status))
                    .arg(prog.processedFiles())
                    .arg(prog.total_files)
                    .arg(prog.percent()));
        } else {
            op_progress_bar_->setRange(0, 0);
            op_progress_label_->setText(QStringLiteral("%1...").arg(QString::fromStdString(prog.current_status)));
        }
    });

    connect(&coordinator_, &OperationCoordinator::operationRejected, this, [this](const QString&, const QString& reason) {
        setStatusMessage(reason);
    });

    // External clipboard monitor
    connect(QApplication::clipboard(), &QClipboard::dataChanged, this, &MainWindow::onClipboardChanged);

    // Load active project if any
    sidebar_->setProjects(registry_.projects(), registry_.activeId());
    syncProjectButton();
    if (const auto* act = registry_.active()) {
        activateProjectById(act->id, true);
    } else {
        syncAllPresentations();
        // Non-destructive RC6.2 import offer on first clean launch when RC6.2 projects exist
        if (startup_opts_.allow_rc62_import_prompt) {
            const std::wstring rc_dir = platform::defaultPythonRc62DataDirectory();
            std::error_code ec;
            if (!platform::equalsOrdinalIgnoreCase(rc_dir, data_dir_) &&
                std::filesystem::exists(rc_dir + platform::nat(L"\\projects.json"), ec)) {
                QTimer::singleShot(150, this, [this, rc_dir]() {
                    if (shutting_down_ || !registry_.projects().empty()) return;
                    ConfirmationRequest req;
                    req.kind = "rc62_import";
                    req.title = "Import Existing v0.9 RC6.2 Projects?";
                    req.message = "Existing Indie Asset Organizer v0.9 RC6.2 projects and metadata were detected. "
                                  "Import a non-destructive read-only copy into Native edition? "
                                  "(Your original RC6.2 files will remain untouched.)";
                    req.undoable = false;
                    req.default_cancel = false;
                    if (ConfirmationDialog::ask(this, req, QStringLiteral("Import Copy"), false, tokens_)) {
                        const auto sum = DataMigrator::importFromRc62Directory(rc_dir, data_dir_, true);
                        if (sum.ok) {
                            prefs_ = prefs_store_.load();
                            applyPreferences(prefs_, false);
                            registry_.load();
                            sidebar_->setProjects(registry_.projects(), registry_.activeId());
    syncProjectButton();
                            if (const auto* a = registry_.active()) {
                                activateProjectById(a->id, true);
                            }
                            setStatusMessage(QString::fromStdString(sum.message));
                        } else {
                            NoticeDialog::showNotice(
                                this, QStringLiteral("Import Notice"), QString::fromStdString(sum.message), tokens_);
                        }
                    }
                });
            }
        }
    }
}

MainWindow::~MainWindow() {
    shutdownBackgroundSubsystems();
}

void MainWindow::buildUi() {
    auto* central = new QWidget(this);
    auto* outer = new QVBoxLayout(central);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    // 1. Top Command Header Bar (50px)
    auto* top_bar = new QFrame(central);
    top_bar->setObjectName(QStringLiteral("TopBar"));
    top_bar->setFixedHeight(52);
    auto* tlay = new QHBoxLayout(top_bar);
    tlay->setContentsMargins(18, 0, 14, 0);
    tlay->setSpacing(8);

    // Design: pixel mark + PIXELTRUNK wordmark on the left; on the right only what you reach for constantly (undo, the
    // mini browser, the project you're in, more actions, appearance). Everything else lives in the command bar (Ctrl+K).
    top_logo_ = new QLabel(top_bar);
    top_logo_->setFixedSize(18, 18);
    tlay->addWidget(top_logo_);
    tlay->addSpacing(2);
    auto* app_title = new QLabel(QStringLiteral("PIXELTRUNK"), top_bar);
    app_title->setObjectName(QStringLiteral("Wordmark"));
    app_title->setToolTip(QStringLiteral("PixelTrunk " PIXELTRUNK_VERSION " — Indie Asset Organizer"));
    tlay->addWidget(app_title);

    tlay->addStretch(1);

    auto iconButton = [top_bar](const QString& tip) {
        auto* b = new QPushButton(top_bar);
        b->setProperty("variant", QStringLiteral("ghost"));
        b->setFixedSize(34, 34);
        b->setIconSize(QSize(16, 16));
        b->setToolTip(tip);
        b->setAccessibleName(tip);
        b->setCursor(Qt::PointingHandCursor);
        return b;
    };

    btn_new_folder_ = new QPushButton(QStringLiteral("New Folder"), top_bar);  // kept for the shortcut path; lives in the sidebar
    btn_new_folder_->setVisible(false);
    connect(btn_new_folder_, &QPushButton::clicked, this, [this]() { actionNewFolder(kInvalidFolderId); });

    btn_undo_ = iconButton(QStringLiteral("Undo (Ctrl+Z)"));
    btn_undo_->setEnabled(false);
    connect(btn_undo_, &QPushButton::clicked, this, &MainWindow::actionUndo);
    tlay->addWidget(btn_undo_);

    btn_mini_ = iconButton(QStringLiteral("Mini browser: a small always-on-top window to drag assets into your engine (Ctrl+Alt+Space)"));
    connect(btn_mini_, &QPushButton::clicked, this, [this]() { if (requirePro(ProFeature::FloatingBrowser)) floating_->toggle(); });
    btn_mini_->setVisible(isPro());
    tlay->addWidget(btn_mini_);
    tlay->addSpacing(4);

    // Project switcher: always shows which game project you are in; menu lists every project.
    project_btn_ = new QPushButton(top_bar);
    project_btn_->setObjectName(QStringLiteral("ProjectSwitchButton"));
    project_btn_->setAccessibleName(QStringLiteral("Switch project"));
    project_btn_->setMinimumHeight(34);
    project_btn_->setIconSize(QSize(22, 22));
    connect(project_btn_, &QPushButton::clicked, this, &MainWindow::showProjectSwitcher);
    tlay->addWidget(project_btn_);
    tlay->addSpacing(4);

    btn_actions_ = iconButton(QStringLiteral("More actions (or press Ctrl+K and type /)"));
    connect(btn_actions_, &QPushButton::clicked, this, &MainWindow::showActionsDropdown);
    tlay->addWidget(btn_actions_);

    btn_theme_cycle_ = new QPushButton(top_bar);  // theme is chosen in Appearance now
    btn_theme_cycle_->setVisible(false);
    connect(btn_theme_cycle_, &QPushButton::clicked, this, &MainWindow::actionCycleTheme);

    btn_appearance_ = iconButton(QStringLiteral("Appearance and settings"));
    connect(btn_appearance_, &QPushButton::clicked, this, &MainWindow::actionOpenAppearanceDialog);
    tlay->addWidget(btn_appearance_);

    outer->addWidget(top_bar);

    // 2. Three-Panel Body Splitter
    auto* body_wrap = new QWidget(central);
    auto* bw_lay = new QHBoxLayout(body_wrap);
    bw_lay->setContentsMargins(0, 0, 0, 0);
    bw_lay->setSpacing(0);

    main_splitter_ = new QSplitter(Qt::Horizontal, body_wrap);
    main_splitter_->setChildrenCollapsible(false);
    main_splitter_->setHandleWidth(1);

    sidebar_ = new ExplorerSidebar(main_splitter_);

    auto* center_panel = new QFrame(main_splitter_);
    center_panel->setObjectName(QStringLiteral("CenterPanel"));
    center_panel->setMinimumWidth(360);
    auto* c_lay = new QVBoxLayout(center_panel);
    c_lay->setContentsMargins(0, 0, 0, 0);
    c_lay->setSpacing(0);

    breadcrumbs_ = new BreadcrumbBar(center_panel);
    filter_bar_ = new FilterBar(center_panel);
    grid_model_ = new AssetGridModel(this);
    grid_panel_ = new AssetGridPanel(grid_model_, &thumbnails_, center_panel);

    c_lay->addWidget(breadcrumbs_);
    c_lay->addWidget(filter_bar_);
    c_lay->addWidget(grid_panel_, 1);

    // The floating search / command bar from the design. Plain text searches the library; "/" lists every command.
    command_bar_ = new CommandBar(center_panel);
    command_bar_->setCommandProvider([this]() { return buildCommands(); });
    connect(command_bar_, &CommandBar::searchTextChanged, this, [this](const QString& t) { filter_bar_->setSearchText(t); });
    connect(command_bar_, &CommandBar::importRequested, this, &MainWindow::actionImportFiles);
    grid_panel_->setBottomInset(76);

    inspector_ = new InspectorPanel(&thumbnails_, main_splitter_);

    main_splitter_->addWidget(sidebar_);
    main_splitter_->addWidget(center_panel);
    main_splitter_->addWidget(inspector_);
    main_splitter_->setStretchFactor(0, 0);
    main_splitter_->setStretchFactor(1, 1);
    main_splitter_->setStretchFactor(2, 0);

    if (prefs_.splitter_sizes.has_value()) {
        const auto& s = *prefs_.splitter_sizes;
        main_splitter_->setSizes({s[0], s[1], s[2]});
    } else if (isCompactScreen()) {
        main_splitter_->setSizes({236, 744, 270});  // handheld / small laptop: leave the grid the room
    } else {
        main_splitter_->setSizes({280, 776, 314});
    }

    bw_lay->addWidget(main_splitter_);
    outer->addWidget(body_wrap, 1);

    // 3. Bottom Status Bar (34px)
    auto* status_bar = new QFrame(central);
    status_bar->setObjectName(QStringLiteral("StatusFooter"));
    status_bar->setFixedHeight(34);
    auto* slay = new QHBoxLayout(status_bar);
    slay->setContentsMargins(14, 0, 14, 0);
    slay->setSpacing(12);

    status_message_ = new QLabel(QStringLiteral("Ready · Offline mode"), status_bar);
    status_message_->setProperty("role", QStringLiteral("secondary"));
    slay->addWidget(status_message_, 1);

    op_progress_label_ = new QLabel(status_bar);
    op_progress_label_->setProperty("role", QStringLiteral("secondary"));
    op_progress_label_->setVisible(false);
    slay->addWidget(op_progress_label_, 0);

    op_progress_bar_ = new QProgressBar(status_bar);
    op_progress_bar_->setFixedSize(130, 10);
    op_progress_bar_->setTextVisible(false);
    op_progress_bar_->setVisible(false);
    slay->addWidget(op_progress_bar_, 0);

    // N14: background indexing you can pause, stop and resume, and roots that went offline.
    index_box_ = new QWidget(status_bar);
    {
        auto* il = new QHBoxLayout(index_box_);
        il->setContentsMargins(0, 0, 0, 0);
        il->setSpacing(4);
        index_lbl_ = new QLabel(index_box_);
        index_lbl_->setProperty("role", QStringLiteral("secondary"));
        index_pause_btn_ = new QPushButton(QStringLiteral("Pause"), index_box_);
        index_pause_btn_->setProperty("variant", QStringLiteral("ghost"));
        index_pause_btn_->setToolTip(QStringLiteral("Pause reading file details in the background (results so far stay usable)"));
        index_stop_btn_ = new QPushButton(QStringLiteral("Stop"), index_box_);
        index_stop_btn_->setProperty("variant", QStringLiteral("ghost"));
        index_stop_btn_->setToolTip(QStringLiteral("Stop indexing now; Resume picks up the files that are left"));
        il->addWidget(index_lbl_);
        il->addWidget(index_pause_btn_);
        il->addWidget(index_stop_btn_);
        connect(index_pause_btn_, &QPushButton::clicked, this, [this]() {
            if (index_stopped_) {  // "Resume" after a stop: queue whatever is still unread
                index_stopped_ = false;
                header_probe_.setPaused(false);
                if (scan_stopped_) {
                    scan_stopped_ = false;
                    requestAsyncProjectScan();
                } else if (auto snap = asset_index_.snapshot()) {
                    header_probe_.probeMissing(*snap);
                }
            } else {
                header_probe_.setPaused(!header_probe_.isPaused());
            }
            syncIndexingStatus();
        });
        connect(index_stop_btn_, &QPushButton::clicked, this, [this]() {
            if (scan_in_flight_) {  // the folder walk itself: cancel it; Resume starts a fresh scan
                scan_cancel_flag_.store(true, std::memory_order_release);
                joinScanThread();
                scan_in_flight_ = false;
                scan_stopped_ = true;
            }
            header_probe_.cancel();
            header_probe_.setPaused(false);
            index_stopped_ = true;
            syncIndexingStatus();
        });
    }
    index_box_->setVisible(false);
    slay->addWidget(index_box_, 0);
    offline_btn_ = new QPushButton(status_bar);
    offline_btn_->setProperty("variant", QStringLiteral("ghost"));
    offline_btn_->setVisible(false);
    connect(offline_btn_, &QPushButton::clicked, this, &MainWindow::actionLibraryHealth);
    slay->addWidget(offline_btn_, 0);
    index_status_timer_.setInterval(400);
    connect(&index_status_timer_, &QTimer::timeout, this, &MainWindow::syncIndexingStatus);
    index_status_timer_.start();
    offline_poll_timer_.setInterval(4000);
    connect(&offline_poll_timer_, &QTimer::timeout, this, [this]() {
        // A reconnected drive / share comes back on its own: rescan as soon as any offline root is reachable.
        std::error_code ec;
        for (const auto& r : offline_roots_) {
            if (std::filesystem::is_directory(r, ec)) {
                setStatusMessage(QStringLiteral("%1 is back — re-indexing.").arg(QString::fromStdWString(r)));
                offline_poll_timer_.stop();
                requestAsyncProjectScan();
                return;
            }
        }
    });

    tray_btn_ = new QPushButton(QStringLiteral("Tray (0)"), status_bar);
    tray_btn_->setProperty("variant", QStringLiteral("ghost"));
    tray_btn_->setToolTip(QStringLiteral("Selection tray: collect candidates across folders (Ctrl+T adds the selection)"));
    connect(tray_btn_, &QPushButton::clicked, this, &MainWindow::showTrayMenu);
    DropForwarder::install(tray_btn_, [this](const std::vector<std::wstring>& paths) {
        if (!requirePro(ProFeature::AdvancedDragDrop)) return;
        std::unordered_set<std::wstring> have;
        for (const auto& t : tray_paths_) have.insert(platform::caseFold(t));
        for (const auto& pth : paths)
            if (have.insert(platform::caseFold(pth)).second) tray_paths_.push_back(pth);
        syncTrayButton();
    });
    slay->addWidget(tray_btn_, 0);

    count_label_ = new QLabel(QStringLiteral("0 of 0 assets · 0 B"), status_bar);
    count_label_->setProperty("role", QStringLiteral("muted"));
    slay->addWidget(count_label_, 0);

    auto* th_lbl = new QLabel(QStringLiteral("Thumbnails:"), status_bar);
    th_lbl->setProperty("role", QStringLiteral("muted"));
    slay->addWidget(th_lbl, 0);

    status_thumb_slider_ = new QSlider(Qt::Horizontal, status_bar);
    status_thumb_slider_->setRange(96, 232);
    status_thumb_slider_->setSingleStep(8);
    status_thumb_slider_->setFixedWidth(115);
    status_thumb_slider_->setValue(prefs_.thumbnail_size);
    slay->addWidget(status_thumb_slider_, 0);

    status_thumb_lbl_ = new QLabel(QStringLiteral("%1px").arg(prefs_.thumbnail_size), status_bar);
    status_thumb_lbl_->setProperty("role", QStringLiteral("muted"));
    status_thumb_lbl_->setFixedWidth(36);
    slay->addWidget(status_thumb_lbl_, 0);

    connect(status_thumb_slider_, &QSlider::valueChanged, this, [this](int val) {
        if (updating_thumb_slider_) return;
        prefs_.thumbnail_size = val;
        status_thumb_lbl_->setText(QStringLiteral("%1px").arg(val));
        grid_panel_->setAppearance(tokens_, prefs_);
        prefs_store_.save(prefs_);
    });

    outer->addWidget(status_bar);
    setCentralWidget(central);

    // Wire Sidebar signals
    connect(sidebar_, &ExplorerSidebar::projectActivated, this, [this](const std::string& pid) {
        activateProjectById(pid, true);
    });
    connect(sidebar_, &ExplorerSidebar::newProjectRequested, this, &MainWindow::actionNewProject);
    connect(sidebar_, &ExplorerSidebar::renameProjectRequested, this, &MainWindow::actionRenameProject);
    connect(sidebar_, &ExplorerSidebar::importFromRc62Requested, this, &MainWindow::actionImportFromRc62);
    connect(sidebar_, &ExplorerSidebar::removeProjectRequested, this, &MainWindow::actionRemoveProject);

    connect(sidebar_, &ExplorerSidebar::scopeModeChanged, this, [this](ScopeKind sc) {
        active_scope_ = sc;
        virtual_view_ = {};
        all_assets_mode_ = false;
        const auto snap = asset_index_.snapshot();
        if (sc == ScopeKind::Workspace) {
            current_folder_id_ = snap ? snap->workspace_root_id : kInvalidFolderId;
        } else {
            current_folder_id_ = (snap && !snap->source_root_ids.empty()) ? snap->source_root_ids.front() : kInvalidFolderId;
        }
        syncAllPresentations();
    });
    connect(sidebar_, &ExplorerSidebar::allAssetsSelected, this, [this]() {
        virtual_view_ = {};
        all_assets_mode_ = true;
        syncAllPresentations();
    });
    connect(sidebar_, &ExplorerSidebar::favoritesSelected, this, [this]() {
        virtual_view_ = {VirtualViewKind::Favorites, {}, "Favorites"};
        all_assets_mode_ = true;
        syncAllPresentations();
    });
    connect(sidebar_, &ExplorerSidebar::collectionSelected, this, [this](const std::string& cid, const std::string& cname) {
        virtual_view_ = {VirtualViewKind::Collection, cid, "Collection: " + cname};
        all_assets_mode_ = true;
        syncAllPresentations();
    });
    connect(sidebar_, &ExplorerSidebar::newCollectionRequested, this, [this]() {
        if (!registry_.active()) return;
        bool ok = false;
        PromptSpec spec;
        spec.title = QStringLiteral("New collection");
        spec.headline = QStringLiteral("Name the new collection");
        spec.hint = QStringLiteral("Collections group assets from any folder without moving them, like a playlist.");
        spec.placeholder = QStringLiteral("e.g. Level 1 props");
        spec.ok_text = QStringLiteral("Create");
        spec.icon = QStringLiteral("collection");
        const QString name = PromptDialog::ask(this, spec, &ok);
        if (!ok || name.trimmed().isEmpty()) return;
        std::string err;
        auto col = metadata_repo_.createCollection(registry_.activeId(), name.trimmed().toStdString(), "#4F8CFF", &err);
        if (!col.has_value()) {
            NoticeDialog::showNotice(this, QStringLiteral("Collection"), QString::fromStdString(err), tokens_);
            return;
        }
        refreshMetadataOnly();
        setStatusMessage(QStringLiteral("Created collection '%1'.").arg(name.trimmed()));
    });
    connect(sidebar_, &ExplorerSidebar::deleteCollectionRequested, this, [this](const std::string& cid) {
        if (!registry_.active()) return;
        metadata_repo_.deleteCollection(registry_.activeId(), cid);
        if (virtual_view_.kind == VirtualViewKind::Collection && virtual_view_.id_or_tag == cid) {
            virtual_view_ = {};
        }
        refreshMetadataOnly();
    });
    connect(sidebar_, &ExplorerSidebar::tagSelected, this, [this](const std::string& tag) {
        virtual_view_ = {VirtualViewKind::Tag, tag, "Tag: #" + tag};
        all_assets_mode_ = true;
        syncAllPresentations();
    });
    connect(sidebar_, &ExplorerSidebar::savedSearchSelected, this, [this](const SavedSearchItem& ss) {
        virtual_view_ = {VirtualViewKind::SavedSearch, ss.id, "Saved Search: " + ss.name};
        all_assets_mode_ = true;
        filter_bar_->applySavedSearch(ss);
        syncAllPresentations();
    });
    connect(sidebar_, &ExplorerSidebar::deleteSavedSearchRequested, this, [this](const std::string& sid) {
        if (!registry_.active()) return;
        metadata_repo_.deleteSavedSearch(registry_.activeId(), sid);
        if (virtual_view_.kind == VirtualViewKind::SavedSearch && virtual_view_.id_or_tag == sid) {
            virtual_view_ = {};
        }
        refreshMetadataOnly();
    });

    connect(sidebar_, &ExplorerSidebar::folderSelected, this, [this](FolderId fid) {
        const auto snap = asset_index_.snapshot();
        const FolderEntry* f = snap ? snap->findFolder(fid) : nullptr;
        if (!f) return;
        active_scope_ = f->scope;
        sidebar_->setScopeMode(active_scope_);
        virtual_view_ = {};
        all_assets_mode_ = false;
        current_folder_id_ = fid;
        if (const auto* act = registry_.active()) {
            registry_.updateViewDeferred(act->id, active_scope_ == ScopeKind::Source ? "source" : "workspace", f->path);
            persistViewSoon();
        }
        syncAllPresentations();
    });
    connect(sidebar_, &ExplorerSidebar::addSourceFolderRequested, this, &MainWindow::actionAddSourceFolder);
    connect(sidebar_, &ExplorerSidebar::addCloudSourceRequested, this, &MainWindow::actionAddCloudSource);
    connect(sidebar_, &ExplorerSidebar::linkEngineRequested, this, &MainWindow::actionLinkEngine);
    connect(sidebar_, &ExplorerSidebar::recentRequested, this, [this](int kind) { showRecent(static_cast<RecentKind>(kind)); });
    connect(sidebar_, &ExplorerSidebar::missingCreditsRequested, this, &MainWindow::showMissingCredits);
    connect(sidebar_, &ExplorerSidebar::engineClicked, this, &MainWindow::showEngineMenu);
    connect(sidebar_, &ExplorerSidebar::filesDroppedOnEngine, this, [this](const std::wstring& root, const std::vector<std::wstring>& paths) {
        actionSendToEngine(root, paths);
    });
    connect(sidebar_, &ExplorerSidebar::filesDroppedOnCollection, this, [this](const std::string& cid, const std::vector<std::wstring>& paths) {
        if (!requirePro(ProFeature::AdvancedDragDrop)) return;
        const ProjectEntry* p = registry_.active();
        if (!p) return;
        metadata_repo_.addToCollectionBulk(p->id, paths, cid);
        refreshMetadataOnly();
        setStatusMessage(QStringLiteral("Added %1 asset(s) to the collection.").arg(paths.size()));
    });
    connect(sidebar_, &ExplorerSidebar::importFilesRequested, this, [this](FolderId target, bool whole_folder) {
        std::vector<std::wstring> paths;
        if (whole_folder) {
            const QString dir = QFileDialog::getExistingDirectory(this, QStringLiteral("Import a folder into the workspace"));
            if (!dir.isEmpty()) paths.push_back(platform::normalizeSeparators(QDir::toNativeSeparators(dir).toStdWString()));
        } else {
            const QStringList files = QFileDialog::getOpenFileNames(this, QStringLiteral("Import files into the workspace"));
            for (const QString& f : files) paths.push_back(platform::normalizeSeparators(QDir::toNativeSeparators(f).toStdWString()));
        }
        if (!paths.empty()) actionDropExternalFiles(target, paths);
    });
    connect(sidebar_, &ExplorerSidebar::reconnectSourceRequested, this, &MainWindow::actionReconnectSource);
    connect(sidebar_, &ExplorerSidebar::removeSourceReferenceRequested, this, &MainWindow::actionRemoveSourceReference);
    connect(sidebar_, &ExplorerSidebar::renameWorkspaceRequested, this, &MainWindow::actionRenameWorkspace);
    connect(sidebar_, &ExplorerSidebar::reconnectWorkspaceRequested, this, &MainWindow::actionReconnectWorkspace);
    connect(sidebar_, &ExplorerSidebar::newFolderInRequested, this, &MainWindow::actionNewFolder);
    connect(sidebar_, &ExplorerSidebar::renameFolderRequested, this, &MainWindow::actionRenameFolder);
    connect(sidebar_, &ExplorerSidebar::cutFolderRequested, this, &MainWindow::actionCutFolder);
    connect(sidebar_, &ExplorerSidebar::pasteIntoFolderRequested, this, &MainWindow::actionPaste);
    connect(sidebar_, &ExplorerSidebar::copyFolderPathRequested, this, [this](const std::wstring& p) {
        ignore_clipboard_signal_ = true;
        QApplication::clipboard()->setText(QString::fromStdWString(p));
        ignore_clipboard_signal_ = false;
        setStatusMessage(QStringLiteral("Copied folder path to clipboard."));
    });
    connect(sidebar_, &ExplorerSidebar::revealInExplorerRequested, this, [](const std::wstring& p) {
        platform::revealInExplorer(p);
    });
    connect(sidebar_, &ExplorerSidebar::hideFolderFromLibraryRequested, this, &MainWindow::actionHideFolderFromLibrary);
    connect(sidebar_, &ExplorerSidebar::deleteOrRecycleFolderRequested, this, &MainWindow::actionDeleteOrRecycleFolder);
    connect(sidebar_, &ExplorerSidebar::undoRequested, this, &MainWindow::actionUndo);
    connect(sidebar_, &ExplorerSidebar::filesDroppedOnFolder, this, &MainWindow::actionDropExternalFiles);
    connect(sidebar_, &ExplorerSidebar::treeContextMenuQuery, this, [this](bool& can_paste, bool& can_undo) {
        can_paste = clipboardHasLocalUrls() || cut_manager_.hasFolderCut();
        can_undo = registry_.active() && undo_manager_.canUndo(registry_.activeId());
    });

    // Wire Breadcrumbs & FilterBar
    connect(breadcrumbs_, &BreadcrumbBar::folderClicked, this, [this](FolderId fid) {
        virtual_view_ = {};
        all_assets_mode_ = false;
        current_folder_id_ = fid;
        syncAllPresentations();
    });
    connect(breadcrumbs_, &BreadcrumbBar::allAssetsToggled, this, [this](bool all) {
        if (!all) virtual_view_ = {};
        all_assets_mode_ = all;
        syncAllPresentations();
    });
    connect(breadcrumbs_, &BreadcrumbBar::clearVirtualViewRequested, this, [this]() {
        virtual_view_ = {};
        all_assets_mode_ = false;
        syncAllPresentations();
    });

    connect(filter_bar_, &FilterBar::filtersChanged, this, [this]() {
        syncAllPresentations(grid_panel_->selectedAssetIds());
    });
    connect(filter_bar_, &FilterBar::saveSearchRequested, this, [this]() {
        if (!registry_.active()) return;
        bool ok = false;
        PromptSpec spec;
        spec.title = QStringLiteral("Save search");
        spec.headline = QStringLiteral("Save this search");
        spec.hint = QStringLiteral("The search text and filters are kept in the sidebar so you can run them again in one click.");
        spec.placeholder = QStringLiteral("e.g. Unused UI sprites");
        spec.ok_text = QStringLiteral("Save");
        spec.icon = QStringLiteral("bookmark");
        const QString name = PromptDialog::ask(this, spec, &ok);
        if (!ok || name.trimmed().isEmpty()) return;
        const FilterCriteria c = filter_bar_->criteria();
        SavedSearchItem item;
        item.name = name.trimmed().toStdString();
        item.query = c.query;
        item.fmt = c.fmt;
        item.dimension_filter = c.dimension_filter;
        item.transparency_filter = c.transparency_filter;
        item.favorites_only = c.favorites_only;
        item.tag = c.tag;
        item.orientation = c.orientation;
        std::string err;
        if (!metadata_repo_.saveSearch(registry_.activeId(), item, &err).has_value()) {
            NoticeDialog::showNotice(this, QStringLiteral("Save Search"), QString::fromStdString(err), tokens_);
            return;
        }
        refreshMetadataOnly();
        setStatusMessage(QStringLiteral("Saved search '%1'.").arg(name.trimmed()));
    });

    // Wire AssetGridPanel
    floating_ = new FloatingBrowser(this);
    connect(floating_, &FloatingBrowser::sendToEngineRequested, this, [this](const std::vector<std::wstring>& paths) { actionSendToEngine({}, paths); });
    connect(floating_, &FloatingBrowser::revealInLibraryRequested, this, &MainWindow::revealAssetInLibrary);
    selection_bar_ = new SelectionBar(grid_panel_);
    selection_bar_->setThemeTokens(tokens_);
    selection_bar_->setBottomOffset(82);
    connect(selection_bar_, &SelectionBar::batchRenameClicked, this, &MainWindow::actionBatchRenameSelected);
    connect(selection_bar_, &SelectionBar::moveClicked, this, [this]() {
        actionCutSelected();
        setStatusMessage(QStringLiteral("Cut %1 assets. Open the destination folder and press Ctrl+V to move them.")
                             .arg(grid_panel_->selectedAssetIds().size()));
    });
    connect(selection_bar_, &SelectionBar::tagClicked, this, [this]() {
        emit grid_panel_->addTagDialogRequested(grid_panel_->selectedAssetIds());
    });
    connect(selection_bar_, &SelectionBar::sendToEngineClicked, this, [this]() { actionSendToEngine({}); });
    connect(selection_bar_, &SelectionBar::clearClicked, this, [this]() { grid_panel_->restoreSelectedAssetIds({}); });
    connect(grid_panel_, &AssetGridPanel::selectionChangedSignal, this, [this]() {
        selection_bar_->setSelectionCount(grid_panel_->selectedAssetIds().size());
        updateOriginInfo();
        const auto snap = asset_index_.snapshot();
        inspector_->setSelection(
            grid_panel_->selectedAssets(),
            snap ? snap->collections : std::vector<CollectionItem>{});
        syncTopAndStatusBars();
    });
    // Double-click opens Quick Look (pixel-perfect preview); "Show in Explorer" stays in the context menu.
    connect(grid_panel_, &AssetGridPanel::assetActivated, this, [this](AssetId) { actionQuickLook(); });
    connect(grid_panel_, &AssetGridPanel::quickLookRequested, this, &MainWindow::actionQuickLook);
    connect(inspector_, &InspectorPanel::sendToEngineRequested, this, [this]() { actionSendToEngine({}); });
    connect(inspector_, &InspectorPanel::noteEdited, this, [this](const std::wstring& path, const std::string& note) {
        const ProjectEntry* p = registry_.active();
        if (!p) return;
        std::string err;
        if (!metadata_repo_.setNote(p->id, path, note, &err)) {
            setStatusMessage(QStringLiteral("Couldn't save the note: %1").arg(QString::fromStdString(err)));
            return;
        }
        refreshMetadataOnly();
    });
    connect(grid_panel_, &AssetGridPanel::toolRequested, this, &MainWindow::runTool);
    connect(grid_panel_, &AssetGridPanel::sendToEngineRequested, this, [this](int idx) {
        const ProjectEntry* p = registry_.active();
        if (!p) return;
        auto links = engine_links_.linksFor(p->id);
        std::stable_sort(links.begin(), links.end(), [](const EngineLink& a, const EngineLink& b) { return a.is_default > b.is_default; });
        if (idx >= 0 && static_cast<std::size_t>(idx) < links.size()) actionSendToEngine(links[static_cast<std::size_t>(idx)].project_root);
    });
    connect(grid_panel_, &AssetGridPanel::openExternallyRequested, this, &MainWindow::actionOpenExternally);
    connect(grid_panel_, &AssetGridPanel::revealRequested, this, [this](AssetId id) {
        if (const AssetEntry* a = grid_model_->assetById(id)) platform::revealInExplorer(a->path);
    });
    connect(grid_panel_, &AssetGridPanel::findSimilarRequested, this, &MainWindow::actionFindSimilar);
    connect(grid_panel_, &AssetGridPanel::smartSimilarRequested, this, [this](AssetId id) {
        if (const AssetEntry* a = grid_model_->assetById(id)) actionSmartSearch(a->path);
    });
    connect(grid_panel_, &AssetGridPanel::copyReferenceRequested, this, &MainWindow::actionCopyReference);
    connect(grid_panel_, &AssetGridPanel::packInfoRequested, this, &MainWindow::actionEditPackInfoForAsset);
    connect(grid_panel_, &AssetGridPanel::assetCreditsRequested, this, &MainWindow::actionEditAssetCredits);
    connect(grid_panel_, &AssetGridPanel::showOriginRequested, this, &MainWindow::actionShowOrigin);
    connect(grid_panel_, &AssetGridPanel::exportCreditsRequested, this, [this]() { actionExportCredits(); });
    connect(grid_panel_, &AssetGridPanel::favoriteToggleRequested, this, [this](AssetId id) {
        if (!registry_.active()) return;
        const AssetEntry* a = grid_model_->assetById(id);
        if (!a) return;
        metadata_repo_.setFavoritesBulk(registry_.activeId(), {a->path}, !a->favorite);
        refreshMetadataOnly();
    });
    connect(grid_panel_, &AssetGridPanel::addToCollectionRequested, this,
            [this](const std::vector<AssetId>& ids, const std::string& cid) {
                if (!registry_.active()) return;
                std::vector<std::wstring> paths;
                for (AssetId id : ids) {
                    if (const AssetEntry* a = grid_model_->assetById(id)) paths.push_back(a->path);
                }
                metadata_repo_.addToCollectionBulk(registry_.activeId(), paths, cid);
                refreshMetadataOnly();
            });
    connect(grid_panel_, &AssetGridPanel::addTagDialogRequested, this, [this](const std::vector<AssetId>& ids) {
        if (!registry_.active() || ids.empty()) return;
        bool ok = false;
        PromptSpec spec;
        spec.title = QStringLiteral("Add tag");
        spec.headline = ids.size() == 1 ? QStringLiteral("Tag this asset") : QStringLiteral("Tag %1 assets").arg(ids.size());
        spec.hint = QStringLiteral("Tags are searchable: type #tag in the search bar. Separate several with commas.");
        spec.placeholder = QStringLiteral("e.g. enemy, pixel-art");
        spec.ok_text = QStringLiteral("Add tag");
        spec.icon = QStringLiteral("tag");
        const QString raw = PromptDialog::ask(this, spec, &ok);
        if (!ok || raw.trimmed().isEmpty()) return;
        std::vector<std::wstring> paths;
        for (AssetId id : ids) {
            if (const AssetEntry* a = grid_model_->assetById(id)) paths.push_back(a->path);
        }
        std::string err;
        for (const QString& tag : raw.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
            if (tag.trimmed().isEmpty()) continue;
            if (!metadata_repo_.addTagBulk(registry_.activeId(), paths, tag.trimmed().toStdString(), &err)) {
                NoticeDialog::showNotice(this, QStringLiteral("Tag"), QString::fromStdString(err), tokens_);
                break;
            }
        }
        refreshMetadataOnly();
    });
    connect(grid_panel_, &AssetGridPanel::copyRequested, this, &MainWindow::actionCopySelected);
    connect(grid_panel_, &AssetGridPanel::cutRequested, this, &MainWindow::actionCutSelected);
    connect(grid_panel_, &AssetGridPanel::pasteRequested, this, [this]() { actionPaste(kInvalidFolderId); });
    connect(grid_panel_, &AssetGridPanel::renameSingleRequested, this, &MainWindow::actionRenameSelectedAsset);
    connect(grid_panel_, &AssetGridPanel::batchRenameRequested, this, &MainWindow::actionBatchRenameSelected);
    connect(grid_panel_, &AssetGridPanel::hideFromLibraryRequested, this, [this](const std::vector<AssetId>& ids) {
        if (!registry_.active() || ids.empty()) return;
        std::vector<std::wstring> paths;
        std::vector<std::pair<std::wstring, bool>> hide_pairs;
        for (AssetId id : ids) {
            if (const AssetEntry* a = grid_model_->assetById(id); a && a->scope == ScopeKind::Source) {
                paths.push_back(a->path);
                hide_pairs.emplace_back(a->path, false);
            }
        }
        if (hide_pairs.empty()) return;
        if (!metadata_repo_.hideItems(registry_.activeId(), hide_pairs).empty()) {
            undo_manager_.recordHideLibrary(registry_.activeId(), paths);
            requestAsyncProjectScan();
            setStatusMessage(QStringLiteral("Hidden %1 Source asset(s) from library.").arg(paths.size()));
        }
    });
    connect(grid_panel_, &AssetGridPanel::deleteRequested, this, &MainWindow::actionDeleteSelected);
    connect(grid_panel_, &AssetGridPanel::newFolderRequested, this, [this]() { actionNewFolder(kInvalidFolderId); });
    connect(grid_panel_, &AssetGridPanel::undoRequested, this, &MainWindow::actionUndo);
    connect(grid_panel_, &AssetGridPanel::externalFilesDropped, this, [this](const std::vector<std::wstring>& paths) {
        actionDropExternalFiles(kInvalidFolderId, paths);
    });
    connect(grid_panel_, &AssetGridPanel::emptyStateActionTriggered, this, [this](EmptyStateKind kind) {
        switch (kind) {
            case EmptyStateKind::NoProject:
                actionNewProject();
                break;
            case EmptyStateKind::NoFilterMatches:
                virtual_view_ = {};
                filter_bar_->clearAllFilters(true);
                break;
            case EmptyStateKind::NoSourcesLinked:
                active_scope_ = ScopeKind::Workspace;
                sidebar_->setScopeMode(ScopeKind::Workspace);
                if (const auto snap = asset_index_.snapshot()) current_folder_id_ = snap->workspace_root_id;
                syncAllPresentations();
                break;
            case EmptyStateKind::EmptyFolder:
                all_assets_mode_ = true;
                syncAllPresentations();
                break;
            case EmptyStateKind::None:
                break;
        }
    });
    connect(grid_panel_, &AssetGridPanel::contextMenuAboutToShow, this,
            [this](bool& can_paste, bool& can_undo, std::vector<CollectionItem>& cols) {
                can_paste = !all_assets_mode_ && (clipboardHasLocalUrls() || cut_manager_.hasFolderCut());
                can_undo = registry_.active() && undo_manager_.canUndo(registry_.activeId());
                if (const auto snap = asset_index_.snapshot()) {
                    cols = snap->collections;
                }
            });

    // Wire InspectorPanel (Multi-Select Safe — Fixes RC6.2 Bug B7!)
    connect(inspector_, &InspectorPanel::checkerboardToggled, this, [this](bool enabled) {
        prefs_.show_checkerboard_inspector = enabled;
        inspector_->setAppearance(tokens_, prefs_);
        prefs_store_.save(prefs_);
    });
    connect(inspector_, &InspectorPanel::setFavoriteRequested, this,
            [this](const std::vector<AssetId>& ids, bool fav) {
                if (!registry_.active() || ids.empty()) return;
                std::vector<std::wstring> paths;
                for (AssetId id : ids) {
                    if (const AssetEntry* a = grid_model_->assetById(id)) paths.push_back(a->path);
                }
                metadata_repo_.setFavoritesBulk(registry_.activeId(), paths, fav);
                refreshMetadataOnly();
            });
    connect(inspector_, &InspectorPanel::addTagRequested, this,
            [this](const std::vector<AssetId>& ids, const std::string& tag) {
                if (!registry_.active() || ids.empty()) return;
                std::vector<std::wstring> paths;
                for (AssetId id : ids) {
                    if (const AssetEntry* a = grid_model_->assetById(id)) paths.push_back(a->path);
                }
                std::string err;
                if (!metadata_repo_.addTagBulk(registry_.activeId(), paths, tag, &err)) {
                    NoticeDialog::showNotice(this, QStringLiteral("Tag"), QString::fromStdString(err), tokens_);
                    return;
                }
                refreshMetadataOnly();
            });
    connect(inspector_, &InspectorPanel::removeTagRequested, this,
            [this](const std::vector<AssetId>& ids, const std::string& tag) {
                if (!registry_.active() || ids.empty()) return;
                for (AssetId id : ids) {
                    if (const AssetEntry* a = grid_model_->assetById(id)) {
                        metadata_repo_.removeTag(registry_.activeId(), a->path, tag);
                    }
                }
                refreshMetadataOnly();
            });
    connect(inspector_, &InspectorPanel::assignCollectionRequested, this,
            [this](const std::vector<AssetId>& ids, const std::string& cid) {
                if (!registry_.active() || ids.empty()) return;
                std::vector<std::wstring> paths;
                for (AssetId id : ids) {
                    if (const AssetEntry* a = grid_model_->assetById(id)) paths.push_back(a->path);
                }
                metadata_repo_.addToCollectionBulk(registry_.activeId(), paths, cid);
                refreshMetadataOnly();
            });
    connect(inspector_, &InspectorPanel::newCollectionForSelectionRequested, this, [this](const std::vector<AssetId>& ids) {
        if (!registry_.active() || ids.empty()) return;
        bool ok = false;
        PromptSpec spec;
        spec.title = QStringLiteral("New collection");
        spec.headline = QStringLiteral("Name the new collection");
        spec.hint = ids.size() == 1 ? QStringLiteral("The selected asset goes into it right away.")
                                    : QStringLiteral("The %1 selected assets go into it right away.").arg(ids.size());
        spec.placeholder = QStringLiteral("e.g. Level 1 props");
        spec.ok_text = QStringLiteral("Create");
        spec.icon = QStringLiteral("collection");
        const QString name = PromptDialog::ask(this, spec, &ok);
        if (!ok || name.trimmed().isEmpty()) return;
        std::string err;
        auto col = metadata_repo_.createCollection(registry_.activeId(), name.trimmed().toStdString(), "#C6F432", &err);
        if (!col) {
            NoticeDialog::showNotice(this, QStringLiteral("Collection"), QString::fromStdString(err), tokens_);
            return;
        }
        std::vector<std::wstring> paths;
        for (AssetId id : ids)
            if (const AssetEntry* a = grid_model_->assetById(id)) paths.push_back(a->path);
        metadata_repo_.addToCollectionBulk(registry_.activeId(), paths, col->id);
        refreshMetadataOnly();
        setStatusMessage(QStringLiteral("Created collection '%1' with %2 asset(s).").arg(name.trimmed()).arg(paths.size()));
    });
    connect(inspector_, &InspectorPanel::removeCollectionRequested, this,
            [this](const std::vector<AssetId>& ids, const std::string& cid) {
                if (!registry_.active() || ids.empty()) return;
                for (AssetId id : ids) {
                    if (const AssetEntry* a = grid_model_->assetById(id)) {
                        metadata_repo_.removeFromCollection(registry_.activeId(), a->path, cid);
                    }
                }
                refreshMetadataOnly();
            });
    connect(inspector_, &InspectorPanel::copyPathRequested, this, [this](const std::wstring& p) {
        ignore_clipboard_signal_ = true;
        QApplication::clipboard()->setText(QString::fromStdWString(p));
        ignore_clipboard_signal_ = false;
        setStatusMessage(QStringLiteral("Copied path to clipboard."));
    });
    connect(inspector_, &InspectorPanel::copyAssetsRequested, this, &MainWindow::actionCopySelected);
    connect(inspector_, &InspectorPanel::cutAssetsRequested, this, &MainWindow::actionCutSelected);
    connect(inspector_, &InspectorPanel::renameAssetRequested, this, &MainWindow::actionRenameSelectedAsset);
    connect(inspector_, &InspectorPanel::deleteAssetsRequested, this, &MainWindow::actionDeleteSelected);
}

void MainWindow::showProjectSwitcher() {
    QMenu menu(this);
    const auto& projects = registry_.projects();
    int n = 0;
    for (const auto& p : projects) {
        ++n;
        QString label = QString::fromStdString(p.name);
        QAction* a = menu.addAction(label);
        a->setCheckable(true);
        a->setChecked(p.id == registry_.activeId());
        a->setToolTip(QString::fromStdWString(p.workspace));
        if (n <= 9) a->setShortcut(QKeySequence(QStringLiteral("Ctrl+%1").arg(n)));
        const std::string pid = p.id;
        connect(a, &QAction::triggered, this, [this, pid]() { activateProjectById(pid, true); });
    }
    if (!projects.empty()) menu.addSeparator();
    menu.addAction(QStringLiteral("New project…"), this, &MainWindow::actionNewProject);
    if (registry_.active()) {
        menu.addAction(QStringLiteral("Rename project…"), this, &MainWindow::actionRenameProject);
        menu.addAction(QStringLiteral("Remove project from list…"), this, &MainWindow::actionRemoveProject);
    }
    menu.exec(project_btn_->mapToGlobal(QPoint(project_btn_->width() - menu.sizeHint().width(), project_btn_->height() + 4)));
}

void MainWindow::syncProjectButton() {
    refreshEngines();
    if (!project_btn_) return;
    if (const auto* act = registry_.active()) {
        const QString name = QString::fromStdString(act->name);
        project_btn_->setText(QStringLiteral("%1   ▾").arg(name));
        project_btn_->setIcon(QIcon(initialsBadge(name, 22)));
        project_btn_->setToolTip(QStringLiteral("%1\n%2\nClick to switch project (Ctrl+1…9)")
                                     .arg(name, QString::fromStdWString(act->workspace)));
    } else {
        project_btn_->setText(QStringLiteral("No project   ▾"));
        project_btn_->setIcon(QIcon());
        project_btn_->setToolTip(QStringLiteral("Create or open a project"));
    }
}

void MainWindow::registerGlobalHotkey() {
    if (!isPro()) return;  // no notice at start-up
    // Ctrl+Alt+Space opens the mini browser even while the game engine has focus.
    if (!hotkey_registered_) {
#ifdef _WIN32
        hotkey_registered_ = RegisterHotKey(reinterpret_cast<HWND>(winId()), kMiniBrowserHotkeyId, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_SPACE) != 0;
#else
        // Linux desktops (Wayland above all) don't let an app grab a key system-wide, so Ctrl+Alt+Space works
        // while PixelTrunk or the mini browser has focus.
        auto* sc = new QShortcut(QKeySequence(QStringLiteral("Ctrl+Alt+Space")), this);
        sc->setContext(Qt::ApplicationShortcut);
        connect(sc, &QShortcut::activated, this, [this]() { if (floating_) floating_->toggle(); });
        hotkey_registered_ = true;
#endif
    }
}

void MainWindow::revealAssetInLibrary(const std::wstring& path) {
    const auto snap = asset_index_.snapshot();
    if (!snap) return;
    const std::wstring cf = platform::caseFold(platform::normalizeSeparators(path));
    for (const auto& a : snap->assets) {
        if (a.path_cf != cf) continue;
        virtual_view_ = {};
        all_assets_mode_ = false;
        active_scope_ = a.scope;
        sidebar_->setScopeMode(active_scope_);
        current_folder_id_ = a.folder_id;
        syncAllPresentations({a.id});
        grid_panel_->restoreSelectedAssetIds({a.id});
        bringToFrontAndRestore();
        return;
    }
}

void MainWindow::syncIndexingStatus() {
    if (index_box_ == nullptr) return;
    const std::size_t left = header_probe_.pendingCount();
    const bool paused = header_probe_.isPaused();
    std::size_t unread = 0;
    if (index_stopped_) {
        if (auto snap = asset_index_.snapshot()) unread = header_probe_.countMissing(*snap);
        if (unread == 0 && !scan_stopped_) index_stopped_ = false;
    }
    const bool show = scan_in_flight_ || left > 0 || paused || index_stopped_;
    index_box_->setVisible(show);
    if (!show) return;
    if (index_stopped_) {
        index_lbl_->setText(scan_stopped_ ? QStringLiteral("Scan stopped · library may be incomplete")
                                          : QStringLiteral("Indexing stopped · %1 file(s) not read").arg(unread));
        index_pause_btn_->setText(QStringLiteral("Resume"));
        index_stop_btn_->setVisible(false);
    } else if (paused) {
        index_lbl_->setText(QStringLiteral("Indexing paused · %1 left").arg(left));
        index_pause_btn_->setText(QStringLiteral("Resume"));
        index_stop_btn_->setVisible(true);
    } else {
        index_lbl_->setText(scan_in_flight_ && left == 0 ? QStringLiteral("Scanning folders…") : QStringLiteral("Indexing · %1 left").arg(left));
        index_pause_btn_->setText(QStringLiteral("Pause"));
        index_stop_btn_->setVisible(true);
    }
}

void MainWindow::syncOfflineRoots() {
    offline_roots_.clear();
    if (auto snap = asset_index_.snapshot()) {
        for (const auto& f : snap->folders)
            if (f.is_root && !f.available) offline_roots_.push_back(f.path);
    }
    if (offline_roots_.empty()) {
        offline_btn_->setVisible(false);
        offline_poll_timer_.stop();
        return;
    }
    offline_btn_->setText(QStringLiteral("⚠ %1 folder(s) offline").arg(offline_roots_.size()));
    QStringList lines;
    for (const auto& r : offline_roots_) lines << QString::fromStdWString(r);
    offline_btn_->setToolTip(QStringLiteral("Not reachable (drive unplugged, network share or cloud app offline):\n%1\n\n"
                                            "Tags, notes and credits are kept. PixelTrunk re-indexes them automatically when they come back.")
                                 .arg(lines.join(QLatin1Char('\n'))));
    offline_btn_->setVisible(true);
    if (!offline_poll_timer_.isActive()) offline_poll_timer_.start();
}

void MainWindow::feedSmartSearch(const std::shared_ptr<const IndexSnapshot>& snap) {
    if (!isPro() || !snap) return;
    if (!smart_) {
        if (!clipModelInstalled(data_dir_)) return;  // nothing to do until the model is there (the dialog offers it)
        smart_ = new SmartSearchController(data_dir_, this);
    }
    std::vector<SmartIndexer::Item> items;
    items.reserve(snap->assets.size());
    for (const auto& a : snap->assets)
        if (!a.online_only) items.push_back({a.path, a.path_cf, a.size_bytes, a.mtime_100ns});
    smart_->setProject(snap->project_id, std::move(items));
}

void MainWindow::actionSmartSearch(const std::wstring& like_path) {
    if (!requirePro(ProFeature::SmartSearch)) return;
    if (!registry_.active()) return;
    if (!smart_) {
        smart_ = new SmartSearchController(data_dir_, this);
        feedSmartSearch(asset_index_.snapshot());
    }
    if (!smart_dlg_) {
        smart_dlg_ = new SmartSearchDialog(smart_, tokens_, this);
        smart_dlg_->setAttribute(Qt::WA_DeleteOnClose, false);
        connect(smart_dlg_, &SmartSearchDialog::revealRequested, this, &MainWindow::revealAssetInLibrary);
        connect(smart_dlg_, &SmartSearchDialog::benchmarkRequested, this, [this]() {
            const auto snap = asset_index_.snapshot();
            if (!snap || !smart_->ready()) return;
            std::unordered_map<std::wstring, std::vector<std::string>> tags;
            for (const auto& a : snap->assets)
                if (!a.tags.empty()) tags[a.path_cf] = a.tags;
            QApplication::setOverrideCursor(Qt::WaitCursor);
            const RelevanceReport rep = smart_->benchmark(tags);
            QApplication::restoreOverrideCursor();
            if (rep.rows.empty()) {
                NoticeDialog::showNotice(smart_dlg_, QStringLiteral("Check Relevance"),
                                         QStringLiteral("This needs tags: give a few tags (e.g. #potion, #skeleton, #wall) to at least 3 assets each, "
                                                        "let indexing finish, then try again. Each tag becomes a search and PixelTrunk counts how many "
                                                        "of the top %1 results really have that tag.").arg(rep.k),
                                         tokens_);
                return;
            }
            QStringList lines;
            lines << QStringLiteral("Precision of the top %1 results for each tag used as a search (higher is better):\n").arg(rep.k);
            for (const auto& r : rep.rows)
                lines << QStringLiteral("  #%1  (%2 assets):  %3%").arg(QString::fromStdString(r.tag)).arg(r.tagged).arg(qRound(r.precision_at_k * 100));
            lines << QString()
                  << QStringLiteral("Average: %1%   ·   picking at random would give about %2%")
                         .arg(qRound(rep.mean_precision * 100))
                         .arg(qRound(rep.random_baseline * 100));
            NoticeDialog::showNotice(smart_dlg_, QStringLiteral("Smart Search Relevance"), lines.join(QLatin1Char('\n')), tokens_);
        });
    }
    smart_dlg_->show();
    smart_dlg_->raise();
    smart_dlg_->activateWindow();
    if (!like_path.empty()) smart_dlg_->searchLike(platform::caseFold(like_path), QString::fromStdWString(std::filesystem::path(like_path).filename().wstring()));
}

void MainWindow::actionExportProfiles() {
    const ProjectEntry* p = registry_.active();
    if (!p) return;
    if (!export_profiles_) export_profiles_ = std::make_unique<ExportProfileStore>((std::filesystem::path(data_dir_) / L"export_profiles.json").wstring());
    const auto selected = grid_panel_->selectedAssets();
    const auto& source = !selected.empty() ? selected : grid_model_->visibleAssetsCopy();
    const auto snap = asset_index_.snapshot();
    if (!snap) return;
    std::vector<const AssetEntry*> assets;
    for (const auto& a : source) {
        if (const AssetEntry* e = snap->findAsset(a.id)) assets.push_back(e);
    }
    const std::wstring ws_root = snap->findFolder(snap->workspace_root_id) ? snap->findFolder(snap->workspace_root_id)->path : std::wstring{};
    auto relFolder = [this, ws_root](const AssetEntry& a) -> std::wstring {
        const std::wstring root = a.scope == ScopeKind::Source ? sourceRootOf(a.path) : ws_root;
        const std::wstring parent = std::filesystem::path(a.path).parent_path().wstring();
        if (root.empty() || !platform::isSubpathOrEqual(parent, root) || parent.size() <= root.size()) return {};
        std::wstring rel = parent.substr(root.size());
        while (!rel.empty() && rel.front() == platform::kSep) rel.erase(rel.begin());
        return rel;
    };
    const std::string pid = p->id;
    ExportProfilesDialog dlg(export_profiles_->profilesFor(pid), assets.size(),
                             [this, assets, relFolder, snap, pid](const ExportProfile& prof, bool dry) {
                                 auto rep = runExportProfile(prof, assets, relFolder, dry);
                                 if (!dry) {
                                     std::vector<std::wstring> ex;
                                     for (const auto& w : rep.writes)
                                         if (w.status != ProfileWrite::Status::Skipped && w.status != ProfileWrite::Status::Failed) ex.push_back(w.source);
                                     metadata_repo_.recordRecent(pid, RecentKind::Exported, ex);
                                     setStatusMessage(QString::fromStdString(rep.summary()));
                                 }
                                 return rep;
                             },
                             this);
    dlg.exec();
    export_profiles_->setProfiles(pid, dlg.profiles());
    std::string err;
    if (!export_profiles_->save(&err)) setStatusMessage(QStringLiteral("Could not save export profiles: %1").arg(QString::fromStdString(err)));
}

void MainWindow::actionExport() {
    const ProjectEntry* p = registry_.active();
    const auto selected = grid_panel_->selectedAssets();
    const auto& source = !selected.empty() ? selected : grid_model_->visibleAssetsCopy();
    if (source.empty()) return;
    const auto snap = asset_index_.snapshot();
    const std::wstring ws_root = snap && snap->findFolder(snap->workspace_root_id) ? snap->findFolder(snap->workspace_root_id)->path : std::wstring{};
    std::vector<ExportItem> items;
    std::vector<const AssetEntry*> credit_assets;
    for (const auto& a : source) {
        ExportItem it{a.path, {}};
        const std::wstring root = a.scope == ScopeKind::Source ? sourceRootOf(a.path) : ws_root;
        const std::wstring parent = std::filesystem::path(a.path).parent_path().wstring();
        if (!root.empty() && platform::isSubpathOrEqual(parent, root) && parent.size() > root.size()) {
            it.relative_folder = parent.substr(root.size());
            while (!it.relative_folder.empty() && it.relative_folder.front() == platform::kSep) it.relative_folder.erase(it.relative_folder.begin());
        }
        items.push_back(it);
        if (snap) {
            if (const AssetEntry* e = snap->findAsset(a.id)) credit_assets.push_back(e);
        }
    }
    ExportDialog dlg(source.size(), QString::fromStdWString(std::filesystem::path(p ? p->workspace : std::wstring()).parent_path().wstring()),
                     p ? QString::fromStdString(p->name) : QString(), tokens_, this);
    dlg.setItems(items);
    if (dlg.exec() != QDialog::Accepted) return;
    ExportOptions o = dlg.options();
    if (dlg.includeCredits() && p) {
        std::vector<std::wstring> roots;
        for (const auto& s2 : p->sources) roots.push_back(platform::canonicalPath(s2, false).value_or(s2));
        o.credits_markdown = CreditsBuilder::build(credit_assets, roots, metadata_repo_.getAssetOriginsMap(p->id), metadata_repo_.listSourcePacks(p->id),
                                                   CreditsFormat::Markdown, p->name, platform::currentUtcIso8601().substr(0, 10),
                                                   metadata_repo_.getAssetCreditOverrides(p->id)).text;
    }
    OperationCoordinator::TaskSpec spec;
    spec.operation_type = "export";
    spec.project_id = p ? p->id : std::string();
    spec.initial_total_files = static_cast<std::int64_t>(items.size());
    spec.work_fn = [items, o](const EngineProgressSink& sink) { return exportAssets(items, o, &sink); };
    spec.on_complete_gui = [this, pid = spec.project_id, items](const OperationOutcome& out) {
        if (!pid.empty()) {
            std::vector<std::wstring> ex;
            for (const auto& i : items) ex.push_back(i.source);
            metadata_repo_.recordRecent(pid, RecentKind::Exported, ex);
        }
        if (!out.ok && !out.cancelled) NoticeDialog::showNotice(this, QStringLiteral("Export"), QString::fromStdString(out.message), tokens_);
        setStatusMessage(QString::fromStdString(out.message));
    };
    coordinator_.submit(std::move(spec), true);
}

void MainWindow::bindShortcuts() {
    auto* mini_sc = new QShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+Space")), this);
    connect(mini_sc, &QShortcut::activated, this, [this]() { if (requirePro(ProFeature::FloatingBrowser)) floating_->toggle(); });
    auto* export_sc = new QShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+X")), this);
    connect(export_sc, &QShortcut::activated, this, &MainWindow::actionExport);
    auto* bar_sc = new QShortcut(QKeySequence(QStringLiteral("Ctrl+K")), this);
    connect(bar_sc, &QShortcut::activated, this, [this]() { command_bar_->focusSearch(); });
    auto* help_sc = new QShortcut(QKeySequence(Qt::Key_F1), this);
    connect(help_sc, &QShortcut::activated, this, &MainWindow::actionOpenAboutDialog);
    auto* cmd_sc = new QShortcut(QKeySequence(QStringLiteral("Ctrl+/")), this);
    connect(cmd_sc, &QShortcut::activated, this, [this]() { command_bar_->openCommands(); });
    auto* smart_sc = new QShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+K")), this);
    connect(smart_sc, &QShortcut::activated, this, [this]() { actionSmartSearch({}); });
    auto* profiles_sc = new QShortcut(QKeySequence(QStringLiteral("Ctrl+Alt+X")), this);
    connect(profiles_sc, &QShortcut::activated, this, &MainWindow::actionExportProfiles);
    auto* tray_sc = new QShortcut(QKeySequence(QStringLiteral("Ctrl+T")), this);
    connect(tray_sc, &QShortcut::activated, this, [this]() { runTool(QStringLiteral("tray_add")); });
    auto* send_sc = new QShortcut(QKeySequence(QStringLiteral("Ctrl+E")), this);
    connect(send_sc, &QShortcut::activated, this, [this]() { actionSendToEngine({}); });
    for (int i = 1; i <= 9; ++i) {
        auto* sc = new QShortcut(QKeySequence(QStringLiteral("Ctrl+%1").arg(i)), this);
        connect(sc, &QShortcut::activated, this, [this, i]() {
            const auto& projects = registry_.projects();
            if (static_cast<std::size_t>(i) <= projects.size()) activateProjectById(projects[static_cast<std::size_t>(i - 1)].id, true);
        });
    }
    auto bind = [this](const QKeySequence& seq, auto handler) {
        auto* sc = new QShortcut(seq, this);
        connect(sc, &QShortcut::activated, this, handler);
    };
    bind(QKeySequence(QStringLiteral("Ctrl+F")), [this]() { command_bar_->focusSearch(); });
    bind(QKeySequence(QStringLiteral("Ctrl+C")), [this]() { actionCopySelected(); });
    bind(QKeySequence(QStringLiteral("Ctrl+X")), [this]() { actionCutSelected(); });
    bind(QKeySequence(QStringLiteral("Ctrl+V")), [this]() { actionPaste(kInvalidFolderId); });
    bind(QKeySequence(QStringLiteral("F2")), [this]() { actionRenameSelectedAsset(); });
    bind(QKeySequence(Qt::Key_Delete), [this]() { actionDeleteSelected(); });
    bind(QKeySequence(QStringLiteral("Ctrl+Z")), [this]() { actionUndo(); });
    bind(QKeySequence(Qt::Key_Escape), [this]() { actionCancelCut(); });
    // Grid-scoped keys (must not steal Space/Enter from the search box or dialogs).
    auto bindGrid = [this](const QKeySequence& seq, auto handler) {
        auto* sc = new QShortcut(seq, grid_panel_->view());
        sc->setContext(Qt::WidgetWithChildrenShortcut);
        connect(sc, &QShortcut::activated, this, handler);
    };
    bindGrid(QKeySequence(Qt::Key_Space), [this]() { actionQuickLook(); });
    bindGrid(QKeySequence(QStringLiteral("Ctrl+Return")), [this]() { actionOpenExternally(); });
    bindGrid(QKeySequence(QStringLiteral("Ctrl+Enter")), [this]() { actionOpenExternally(); });
    bindGrid(QKeySequence(QStringLiteral("Ctrl+Shift+C")), [this]() { actionCopyReference(1); });
}

void MainWindow::applyPreferences(const UserPreferences& prefs, bool persist) {
    prefs_ = prefs.normalized();
    tokens_ = buildThemeTokens(prefs_);
    const bool reduced = isReducedMotionActive(prefs_);

    qApp->setPalette(buildPalette(tokens_));
    setStyleSheet(buildStylesheet(tokens_));
    DialogChrome::install(qobject_cast<QApplication*>(QCoreApplication::instance()), &tokens_);

    top_logo_->setPixmap(pixelMark(18, tokens_.accent));
    btn_undo_->setIcon(renderIcon(QStringLiteral("undo"), 16, tokens_.icon_secondary));
    btn_actions_->setIcon(renderIcon(QStringLiteral("more"), 16, tokens_.icon_secondary));

    QString t_icon = QStringLiteral("moon");
    QString t_label = QStringLiteral("Dark");
    if (prefs_.theme_mode == "black") {
        t_icon = QStringLiteral("moon");
        t_label = QStringLiteral("OLED");
    } else if (prefs_.theme_mode == "light") {
        t_icon = QStringLiteral("sun");
        t_label = QStringLiteral("Light");
    } else if (prefs_.theme_mode == "system") {
        t_icon = QStringLiteral("settings");
        t_label = QStringLiteral("System");
    }
    btn_theme_cycle_->setIcon(renderIcon(t_icon, 14, tokens_.icon_secondary));
    btn_theme_cycle_->setText(t_label);
    btn_appearance_->setIcon(renderIcon(QStringLiteral("settings"), 16, tokens_.icon_secondary));
    if (command_bar_) command_bar_->reposition();
    if (selection_bar_) selection_bar_->setThemeTokens(tokens_);
    if (floating_) floating_->setTokens(tokens_);
    if (btn_mini_) btn_mini_->setIcon(renderIcon(QStringLiteral("grid"), 16, tokens_.icon_secondary));
    syncProjectButton();

    updating_thumb_slider_ = true;
    status_thumb_slider_->setValue(prefs_.thumbnail_size);
    status_thumb_lbl_->setText(QStringLiteral("%1px").arg(prefs_.thumbnail_size));
    updating_thumb_slider_ = false;

    sidebar_->setAppearance(tokens_, reduced);
    breadcrumbs_->setThemeTokens(tokens_);
    filter_bar_->setThemeTokens(tokens_, reduced);
    grid_panel_->setAppearance(tokens_, prefs_);
    inspector_->setAppearance(tokens_, prefs_);

    syncAllPresentations(grid_panel_->selectedAssetIds());
    if (persist) {
        prefs_store_.save(prefs_);
    }
}

bool MainWindow::createAndActivateProject(
    std::string_view name,
    std::wstring_view workspace,
    const std::vector<std::wstring>& sources,
    std::string* error_out) {
    auto created = registry_.create(name, workspace, sources, error_out);
    if (!created.has_value()) {
        return false;
    }
    sidebar_->setProjects(registry_.projects(), registry_.activeId());
    syncProjectButton();
    activateProjectById(created->id, false);
    return true;
}

void MainWindow::activateProjectById(const std::string& project_id, bool async_scan) {
    if (coordinator_.isBusy()) {
        setStatusMessage(QStringLiteral("Wait for the active filesystem operation to finish before switching projects."));
        sidebar_->setProjects(registry_.projects(), registry_.activeId());
    syncProjectButton();
        return;
    }

    // Cancel any owned cut when switching projects so cuts never paste across project boundaries
    if (cut_manager_.hasAnyCut()) {
        cut_manager_.clear();
        publishClipboardPaths({});
    }

    std::string err;
    const ProjectEntry* p = registry_.activate(project_id, &err);
    if (!p) {
        NoticeDialog::showNotice(this, QStringLiteral("Project Error"), QString::fromStdString(err), tokens_);
        return;
    }

    // Acquire cross-process / cross-edition workspace mutation lock
    workspace_lock_.release();
    std::string lock_err;
    if (!workspace_lock_.acquire(p->workspace, &lock_err)) {
        NoticeDialog::showNotice(
            this, QStringLiteral("Workspace In Use"), QString::fromStdString(lock_err), tokens_);
    }

    if (!p->workspace_identity.has_value()) {
        std::error_code ec;
        if (std::filesystem::is_directory(p->workspace, ec)) {
            if (const auto fid = platform::queryFileIdentity(p->workspace); fid.has_value()) {
                registry_.updateWorkspaceIdentity(p->id, *fid);
            }
        }
    }

    active_scope_ = (p->last_mode == "source") ? ScopeKind::Source : ScopeKind::Workspace;
    sidebar_->setProjects(registry_.projects(), registry_.activeId());
    syncProjectButton();
    sidebar_->setScopeMode(active_scope_);
    virtual_view_ = {};
    all_assets_mode_ = false;
    current_folder_id_ = kInvalidFolderId;

    if (async_scan) {
        requestAsyncProjectScan();
    } else {
        refreshCurrentProjectSync();
    }
}

void MainWindow::refreshCurrentProjectSync(const std::vector<std::wstring>& select_paths_after) {
    scan_cancel_flag_.store(true, std::memory_order_release);
    joinScanThread();
    scan_cancel_flag_.store(false, std::memory_order_release);
    scan_epoch_.fetch_add(1);  // any queued publication from an older scan is now stale
    scan_in_flight_ = false;
    pending_change_paths_.clear();  // the full synchronous scan covers every pending change
    pending_change_overflow_ = false;
    const ProjectEntry* p = registry_.active();
    if (!p) {
        header_probe_.cancel();
        asset_index_.clear();
        watcher_.setWatchRoots({});
        syncAllPresentations();
        return;
    }

    QElapsedTimer timer;
    timer.start();
    // The synchronous refresh promises a complete index (dimensions included) when it returns, so headers
    // are probed inline here (in parallel by the scan workers). Async scans defer this to HeaderProbeService.
    ProjectScanOutput scan_out = DirectoryScanner::scanProjectRoots(*p, false, nullptr);
    library_cache_.prefillScannedAssets(scan_out.assets);
    probeUncachedHeadersInline(scan_out.assets);
    const auto hidden = metadata_repo_.listHiddenItems(p->id);
    const auto meta_map = metadata_repo_.getProjectAssetMetadataMap(p->id);
    auto cols = metadata_repo_.listCollections(p->id);
    auto searches = metadata_repo_.listSavedSearches(p->id);

    const auto snap = asset_index_.rebuildFromScan(
        p->id, p->name, scan_out.folders, scan_out.assets, hidden, meta_map, std::move(cols), std::move(searches));
    onScanPublished(snap, p->last_folder, select_paths_after, std::move(scan_out.diagnostics), false, timer.elapsed());
}

void MainWindow::requestAsyncProjectScan(
    const std::vector<std::wstring>& select_paths_after,
    ScanTrigger trigger) {
    const ProjectEntry* p = registry_.active();
    if (!p) {
        header_probe_.cancel();
        asset_index_.clear();
        watcher_.setWatchRoots({});
        syncAllPresentations();
        return;
    }

    if (trigger == ScanTrigger::Watcher && scan_in_flight_) {
        rescan_pending_ = true;  // coalesce: rescan once the current scan has been published
        return;
    }

    const std::uint64_t my_epoch = scan_epoch_.fetch_add(1) + 1;
    scan_cancel_flag_.store(true, std::memory_order_release);
    joinScanThread();
    scan_cancel_flag_.store(false, std::memory_order_release);
    scan_in_flight_ = true;
    if (trigger == ScanTrigger::Explicit) {
        rescan_pending_ = false;  // the explicit scan sees those changes
        scan_stopped_ = false;    // and an explicit scan is the user resuming
        index_stopped_ = false;
    }

    // Watcher-triggered scans re-list only what changed; explicit scans and overflows rescan everything.
    std::vector<std::wstring> changed_paths;
    std::shared_ptr<const IndexSnapshot> base_snapshot;
    if (trigger == ScanTrigger::Watcher && !pending_change_overflow_ && !pending_change_paths_.empty()) {
        changed_paths = std::move(pending_change_paths_);
        base_snapshot = asset_index_.snapshot();
    }
    pending_change_paths_.clear();
    pending_change_overflow_ = false;

    const ProjectEntry proj_copy = *p;
    const std::wstring remembered_folder = p->last_folder;
    const std::uint64_t meta_epoch_at_start = metadata_epoch_.load();

    std::lock_guard lk(scan_thread_mutex_);
    scan_thread_ = std::thread([this, my_epoch, proj_copy, remembered_folder, select_paths_after, meta_epoch_at_start,
                                changed_paths = std::move(changed_paths), base_snapshot]() {
        QElapsedTimer timer;
        timer.start();
        ProjectScanOutput scan_out;
        bool incremental = false;
        if (base_snapshot && base_snapshot->project_id == proj_copy.id) {
            if (auto inc = IncrementalScanner::reconcile(*base_snapshot, changed_paths, &scan_cancel_flag_)) {
                scan_out.folders = std::move(inc->folders);
                scan_out.assets = std::move(inc->assets);
                scan_out.diagnostics = std::move(inc->diagnostics);
                incremental = true;
            }
        }
        if (!incremental) {
            scan_out = DirectoryScanner::scanProjectRoots(proj_copy, false, &scan_cancel_flag_);
        }
        if (scan_out.cancelled || scan_epoch_.load() != my_epoch) return;
        // Publish first; dimensions/fingerprints from earlier sessions are restored in the background by
        // HeaderProbeService (cache hit) so the grid appears without waiting on 20k cache lookups.

        const auto hidden = metadata_repo_.listHiddenItems(proj_copy.id);
        const auto meta_map = metadata_repo_.getProjectAssetMetadataMap(proj_copy.id);
        auto cols = metadata_repo_.listCollections(proj_copy.id);
        auto searches = metadata_repo_.listSavedSearches(proj_copy.id);

        if (scan_epoch_.load() != my_epoch) return;
        const auto snap = asset_index_.rebuildFromScan(
            proj_copy.id,
            proj_copy.name,
            scan_out.folders,
            scan_out.assets,
            hidden,
            meta_map,
            std::move(cols),
            std::move(searches));
        const qint64 elapsed = timer.elapsed();

        QMetaObject::invokeMethod(
            this,
            [this, my_epoch, snap, remembered_folder, select_paths_after, meta_epoch_at_start, elapsed, incremental,
             diag = std::move(scan_out.diagnostics)]() mutable {
                if (shutting_down_ || scan_epoch_.load() != my_epoch) return;
                scan_in_flight_ = false;
                const bool meta_changed = metadata_epoch_.load() != meta_epoch_at_start;
                onScanPublished(snap, remembered_folder, select_paths_after, std::move(diag), meta_changed, elapsed,
                                incremental);
                if (rescan_pending_ && !coordinator_.isBusy()) {
                    rescan_pending_ = false;
                    requestAsyncProjectScan({}, ScanTrigger::Watcher);
                }
            },
            Qt::QueuedConnection);
    });
}

void MainWindow::remapNavigationTo(const IndexSnapshot& next) {
    if (!presented_snap_ || current_folder_id_ == kInvalidFolderId) return;
    if (presented_snap_->project_id != next.project_id) return;
    const FolderEntry* old_f = presented_snap_->findFolder(current_folder_id_);
    if (old_f == nullptr) return;
    std::wstring path = old_f->path;
    while (!path.empty()) {
        if (const FolderEntry* nf = next.findFolderByPath(path)) {
            current_folder_id_ = nf->id;
            return;
        }
        const auto sep = path.find_last_of(platform::kSep);
        if (sep == std::wstring::npos || sep < 3) break;
        path.resize(sep);
    }
    current_folder_id_ = kInvalidFolderId;
}

void MainWindow::onScanPublished(
    const std::shared_ptr<const IndexSnapshot>& snap,
    const std::wstring& remembered_folder,
    const std::vector<std::wstring>& select_paths_after,
    ScanDiagnostics diagnostics,
    bool metadata_changed_during_scan,
    qint64 elapsed_ms,
    bool incremental) {
    feedSmartSearch(snap);
    if (const ProjectEntry* ap = registry_.active();
        ap && QSettings().value(QStringLiteral("sync/auto/") + QString::fromStdString(ap->id), false).toBool()) {
        auto_sync_timer_.start();  // debounced: a burst of saves syncs once
    }
    if (incremental) {
        ++incremental_scans_;
    } else {
        ++full_scans_;
    }
    remapNavigationTo(*snap);
    if (current_folder_id_ == kInvalidFolderId || !snap->findFolder(current_folder_id_)) {
        current_folder_id_ = kInvalidFolderId;
        if (!remembered_folder.empty()) {
            if (const FolderEntry* lf = snap->findFolderByPath(remembered_folder)) {
                current_folder_id_ = lf->id;
            }
        }
        if (current_folder_id_ == kInvalidFolderId) {
            current_folder_id_ = (active_scope_ == ScopeKind::Source && !snap->source_root_ids.empty())
                                     ? snap->source_root_ids.front()
                                     : snap->workspace_root_id;
        }
    }

    syncWatcherRoots();
    if (metadata_changed_during_scan) {
        // A tag/favorite/collection edit landed while this scan was reading metadata: re-apply it.
        refreshMetadataOnly();
    }
    syncAllPresentations(
        select_paths_after.empty() ? grid_panel_->selectedAssetIds() : std::vector<AssetId>{},
        select_paths_after);
    if (!index_stopped_) header_probe_.probeMissing(*asset_index_.snapshot());
    syncOfflineRoots();

    // Make indexing gaps visible instead of silently "missing" folders. An incremental pass only saw the
    // folders it re-listed, so its findings are merged into (not substituted for) the last full report.
    const bool had_gaps = !diagnostics.empty();
    if (incremental) {
        auto mergeUnique = [](std::vector<std::wstring>& dst, const std::vector<std::wstring>& src) {
            for (const auto& p : src) {
                if (std::none_of(dst.begin(), dst.end(), [&](const std::wstring& d) {
                        return platform::equalsOrdinalIgnoreCase(d, p);
                    })) {
                    dst.push_back(p);
                }
            }
        };
        mergeUnique(last_scan_diag_.unreadable_dirs, diagnostics.unreadable_dirs);
        mergeUnique(last_scan_diag_.skipped_links, diagnostics.skipped_links);
        mergeUnique(last_scan_diag_.depth_limited, diagnostics.depth_limited);
    } else {
        last_scan_diag_ = std::move(diagnostics);
    }
    if (had_gaps) {
        QStringList parts;
        if (!last_scan_diag_.unreadable_dirs.empty()) {
            parts << QStringLiteral("%1 folder(s) could not be read").arg(last_scan_diag_.unreadable_dirs.size());
        }
        if (!last_scan_diag_.skipped_links.empty()) {
            parts << QStringLiteral("%1 linked folder(s) skipped").arg(last_scan_diag_.skipped_links.size());
        }
        if (!last_scan_diag_.depth_limited.empty()) {
            parts << QStringLiteral("%1 folder(s) deeper than %2 levels skipped")
                         .arg(last_scan_diag_.depth_limited.size())
                         .arg(DirectoryScanner::kMaxDirectoryDepth);
        }
        setStatusMessage(QStringLiteral("Indexed %1 assets in %2 ms · %3 (Actions → Library Health)")
                             .arg(snap->assets.size())
                             .arg(elapsed_ms)
                             .arg(parts.join(QStringLiteral(" · "))));
    }
}

void MainWindow::probeUncachedHeadersInline(std::vector<ScannedAssetRaw>& assets) {
    for (std::size_t idx : DirectoryScanner::probeHeaders(assets)) {
        const auto& a = assets[idx];
        CachedImageMeta m;
        m.width = a.width;
        m.height = a.height;
        m.fmt = a.fmt;
        m.has_alpha = a.has_alpha;
        m.header_probed = true;
        library_cache_.putMeta(platform::caseFold(platform::normalizeSeparators(a.path)), a.size_bytes, a.mtime_100ns, m);
    }
}

void MainWindow::persistViewSoon() {
    view_persist_timer_.start();
}

bool MainWindow::filtersNeedDecodedDims() const {
    const FilterCriteria crit = filter_bar_->criteria();
    return crit.dimension_filter != "ANY" || crit.transparency_filter != "ANY" ||
           crit.orientation != "ANY" || crit.sort_key == "dim_desc" ||
           SearchQuery::parse(crit.query).usesDecodedMetadata();
}

void MainWindow::refreshMetadataOnly() {
    metadata_epoch_.fetch_add(1);
    const ProjectEntry* p = registry_.active();
    if (!p) return;
    const auto prev_sel = grid_panel_->selectedAssetIds();
    const auto meta_map = metadata_repo_.getProjectAssetMetadataMap(p->id);
    auto cols = metadata_repo_.listCollections(p->id);
    auto searches = metadata_repo_.listSavedSearches(p->id);
    asset_index_.updateMetadataOnly(meta_map, std::move(cols), std::move(searches));
    syncAllPresentations(prev_sel);
}

void MainWindow::syncWatcherRoots() {
    const auto snap = asset_index_.snapshot();
    if (!snap || snap->project_id.empty()) {
        watcher_.setWatchRoots({});
        return;
    }
    // Unavailable roots are watched too: the watcher retries them and reports when they come back
    // (e.g. an external drive holding a Source pack is plugged in again).
    std::vector<std::wstring> roots;
    if (const auto* wf = snap->findFolder(snap->workspace_root_id)) {
        roots.push_back(wf->path);
    }
    for (FolderId sid : snap->source_root_ids) {
        if (const auto* sf = snap->findFolder(sid)) {
            roots.push_back(sf->path);
        }
    }
    watcher_.setWatchRoots(roots);
}

void MainWindow::syncAllPresentations(
    const std::vector<AssetId>& preserve_ids,
    const std::vector<std::wstring>& select_paths) {
    if (floating_) floating_->setSnapshot(asset_index_.snapshot());
    auto snap = asset_index_.snapshot();
    const bool has_proj = (registry_.active() != nullptr && snap && !snap->project_id.empty());

    // Dimension/alpha data comes from HeaderProbeService in the background; never probe on the GUI thread.
    presented_snap_ = has_proj ? snap : nullptr;
    const FilterCriteria crit = filter_bar_->criteria();

    filter_bar_->setAvailableTags(has_proj ? snap->tag_counts : std::vector<std::pair<std::string, int>>{});

    grid_model_->setSnapshotAndQuery(
        has_proj ? snap : nullptr,
        all_assets_mode_,
        current_folder_id_,
        recursive_browsing_,
        virtual_view_,
        crit);
    grid_model_->setPendingCutPathsCaseFolded(cut_manager_.pendingCutPathsCaseFolded());

    const std::wstring cut_folder_cf = cut_manager_.hasFolderCut() ? cut_manager_.folderCut()->path_cf : std::wstring{};
    sidebar_->refreshFromSnapshot(
        has_proj ? snap.get() : nullptr,
        recursive_browsing_,
        all_assets_mode_,
        current_folder_id_,
        virtual_view_,
        cut_folder_cf);

    breadcrumbs_->updateState(
        has_proj ? snap.get() : nullptr,
        all_assets_mode_,
        current_folder_id_,
        virtual_view_);

    // Contextual empty state determination
    if (!has_proj) {
        grid_panel_->setEmptyState(EmptyStateKind::NoProject);
    } else if (grid_model_->rowCount() == 0) {
        if (filter_bar_->criteria().totalActiveCount() > 0 || virtual_view_.kind != VirtualViewKind::None) {
            grid_panel_->setEmptyState(EmptyStateKind::NoFilterMatches);
        } else if (!all_assets_mode_ && active_scope_ == ScopeKind::Source && snap->source_root_ids.empty()) {
            grid_panel_->setEmptyState(EmptyStateKind::NoSourcesLinked);
        } else {
            grid_panel_->setEmptyState(EmptyStateKind::EmptyFolder);
        }
    } else {
        grid_panel_->setEmptyState(EmptyStateKind::None);
    }

    if (!select_paths.empty()) {
        std::unordered_set<std::wstring> cf_set;
        for (const auto& p : select_paths) cf_set.insert(platform::caseFold(p));
        grid_panel_->restoreSelectedPathsCaseFolded(cf_set);
    } else if (!preserve_ids.empty()) {
        grid_panel_->restoreSelectedAssetIds(preserve_ids);
    }

    if (const ProjectEntry* ap = registry_.active()) {
        inspector_->setProjectRoots(ap->workspace, ap->sources);
    } else {
        inspector_->setProjectRoots({}, {});
    }
    inspector_->setSelection(
        grid_panel_->selectedAssets(),
        has_proj ? snap->collections : std::vector<CollectionItem>{});
    syncTopAndStatusBars();
    grid_panel_->scheduleViewportThumbnails();
}

void MainWindow::syncTopAndStatusBars() {
    const ProjectEntry* p = registry_.active();
    const std::size_t u_cnt = p ? undo_manager_.undoCount(p->id) : 0;
    btn_undo_->setEnabled(u_cnt > 0 && !coordinator_.isBusy());
    btn_undo_->setToolTip(u_cnt > 0 ? QStringLiteral("Undo (Ctrl+Z) · %1 step(s) to undo").arg(u_cnt) : QStringLiteral("Nothing to undo"));

    updateHeaderStats();
    const int shown = grid_model_->rowCount();
    const std::size_t total = grid_model_->totalProjectAssets();
    const std::size_t sel_n = grid_panel_->selectedAssetIds().size();
    const QString sz_str = QString::fromStdString(formatByteSize(grid_model_->visibleTotalBytes()));

    if (sel_n > 0) {
        count_label_->setText(
            QStringLiteral("%1 of %2 assets · %3 selected · %4").arg(shown).arg(total).arg(sel_n).arg(sz_str));
    } else {
        count_label_->setText(
            QStringLiteral("%1 of %2 assets · %3").arg(shown).arg(total).arg(sz_str));
    }
}

void MainWindow::setStatusMessage(const QString& msg) {
    status_message_->setText(msg);
}

std::optional<ProjectRootsContext> MainWindow::currentRootsContext() const {
    const ProjectEntry* p = registry_.active();
    if (!p) return std::nullopt;
    ProjectRootsContext ctx;
    ctx.project_id = p->id;
    ctx.workspace_root = platform::canonicalPath(p->workspace, false).value_or(p->workspace);
    for (const auto& s : p->sources) {
        if (auto cs = platform::canonicalPath(s, true)) {
            ctx.source_roots.push_back(*cs);
        }
    }
    return ctx;
}

std::unique_ptr<DurableRecoveryJournal> MainWindow::openActiveJournal() const {
    const ProjectEntry* p = registry_.active();
    if (!p) return nullptr;
    std::error_code ec;
    if (!std::filesystem::is_directory(p->workspace, ec)) {
        return nullptr;
    }
    return DurableRecoveryJournal::forWorkspace(p->workspace, p->id);
}

bool MainWindow::ensureRecoveryClearInteractive(DurableRecoveryJournal& journal) {
    const auto blocking = journal.pendingBlockingBatches(true);
    if (blocking.empty()) return true;
    RecoveryReviewDialog dlg(journal, blocking, tokens_, this);
    dlg.exec();
    requestAsyncProjectScan();
    return dlg.unblocked();
}

std::optional<FolderId> MainWindow::resolveTargetFolderId(FolderId explicit_id) const {
    if (explicit_id != kInvalidFolderId) return explicit_id;
    if (all_assets_mode_ || virtual_view_.kind != VirtualViewKind::None) {
        return std::nullopt;
    }
    if (current_folder_id_ != kInvalidFolderId) return current_folder_id_;
    return std::nullopt;
}

bool MainWindow::clipboardHasLocalUrls(std::vector<std::wstring>* paths_out, std::string* token_out) const {
    const QMimeData* mime = QApplication::clipboard()->mimeData();
    if (!mime) return false;
    if (token_out) {
        const QByteArray raw_tok = mime->data(QString::fromLatin1(PendingCutManager::kCutMimeType));
        *token_out = std::string(raw_tok.constData(), static_cast<std::size_t>(raw_tok.size()));
    }
    if (!mime->hasUrls()) return false;
    std::vector<std::wstring> local;
    for (const QUrl& u : mime->urls()) {
        if (u.isLocalFile()) {
            local.push_back(platform::normalizeSeparators(u.toLocalFile().toStdWString()));
        }
    }
    if (paths_out) *paths_out = local;
    return !local.empty();
}

void MainWindow::publishClipboardPaths(const std::vector<std::wstring>& paths, std::string_view cut_token) {
    ignore_clipboard_signal_ = true;
    if (paths.empty()) {
        QApplication::clipboard()->clear();
    } else {
        auto* mime = new QMimeData();
        QList<QUrl> urls;
        urls.reserve(static_cast<qsizetype>(paths.size()));
        for (const auto& p : paths) {
            urls.push_back(QUrl::fromLocalFile(QString::fromStdWString(p)));
        }
        mime->setUrls(urls);
        if (!cut_token.empty()) {
            mime->setData(
                QString::fromLatin1(PendingCutManager::kCutMimeType),
                QByteArray(cut_token.data(), static_cast<qsizetype>(cut_token.size())));
        }
        QApplication::clipboard()->setMimeData(mime);
    }
    ignore_clipboard_signal_ = false;
}

void MainWindow::onClipboardChanged() {
    if (ignore_clipboard_signal_ || !cut_manager_.hasAnyCut()) return;
    std::vector<std::wstring> clip_paths;
    std::string clip_tok;
    clipboardHasLocalUrls(&clip_paths, &clip_tok);
    if (cut_manager_.hasFileCut() && !cut_manager_.matchesFileClipboard(clip_tok, clip_paths)) {
        cut_manager_.clear();
        grid_model_->setPendingCutPathsCaseFolded({});
        setStatusMessage(QStringLiteral("Pending cut cleared because clipboard changed."));
    } else if (cut_manager_.hasFolderCut() && !cut_manager_.matchesFolderClipboard(clip_tok, clip_paths)) {
        cut_manager_.clear();
        syncAllPresentations(grid_panel_->selectedAssetIds());
    }
}

// ---------------------------------------------------------------------------
// Project & Source Actions (Fixes RC6.2 Bugs B1 & B2!)
// ---------------------------------------------------------------------------
void MainWindow::actionNewProject() {
    NewProjectDialog dlg(tokens_, this);
    if (dlg.exec() != QDialog::Accepted) return;
    const auto inp = dlg.resultInput();
    std::string err;
    if (!createAndActivateProject(inp.name, inp.workspace_dir, inp.source_dirs, &err)) {
        NoticeDialog::showNotice(this, QStringLiteral("Cannot Create Project"), QString::fromStdString(err), tokens_);
        return;
    }
    setStatusMessage(QStringLiteral("Created project '%1'.").arg(QString::fromStdString(inp.name)));
}

void MainWindow::actionRenameProject() {
    const ProjectEntry* p = registry_.active();
    if (!p) return;
    bool ok = false;
    PromptSpec spec;
    spec.title = QStringLiteral("Rename project");
    spec.headline = QStringLiteral("Rename the project");
    spec.hint = QStringLiteral("Only the name shown in PixelTrunk changes; no folders are moved.");
    spec.initial = QString::fromStdString(p->name);
    spec.ok_text = QStringLiteral("Rename");
    const QString next_name = PromptDialog::ask(this, spec, &ok);
    if (!ok || next_name.trimmed().isEmpty()) return;
    std::string err;
    if (!registry_.renameProject(p->id, next_name.trimmed().toStdString(), &err)) {
        NoticeDialog::showNotice(this, QStringLiteral("Rename Project"), QString::fromStdString(err), tokens_);
        return;
    }
    sidebar_->setProjects(registry_.projects(), registry_.activeId());
    syncProjectButton();
    setStatusMessage(QStringLiteral("Renamed project to '%1'.").arg(next_name.trimmed()));
}

void MainWindow::actionImportFromRc62() {
    const QString default_dir = QString::fromStdWString(platform::defaultPythonRc62DataDirectory());
    const QString chosen = QFileDialog::getExistingDirectory(
        this, QStringLiteral("Select v0.9 RC6.2 Data Directory (.indie_asset_organizer)"), default_dir);
    if (chosen.isEmpty()) return;

    const auto sum = DataMigrator::importFromRc62Directory(
        platform::normalizeSeparators(chosen.toStdWString()), data_dir_, true);
    if (!sum.ok) {
        NoticeDialog::showNotice(this, QStringLiteral("Import Failed"), QString::fromStdString(sum.message), tokens_);
        return;
    }
    prefs_ = prefs_store_.load();
    applyPreferences(prefs_, false);
    registry_.load();
    sidebar_->setProjects(registry_.projects(), registry_.activeId());
    syncProjectButton();
    if (const auto* act = registry_.active()) {
        activateProjectById(act->id, true);
    }
    NoticeDialog::showNotice(this, QStringLiteral("Import Complete"), QString::fromStdString(sum.message), tokens_);
}

void MainWindow::actionRemoveProject() {
    const ProjectEntry* p = registry_.active();
    if (!p) return;

    ConfirmationRequest req;
    req.kind = "remove_project";
    req.title = "Remove Project Reference";
    req.message = "Remove '" + p->name + "' from Indie Asset Organizer? "
                  "No Workspace or Source files on disk will be deleted.";
    req.paths = {p->workspace};
    req.undoable = false;
    req.default_cancel = true;
    if (!ConfirmationDialog::ask(this, req, QStringLiteral("Remove Reference"), true, tokens_)) {
        return;
    }

    auto j = openActiveJournal();
    const bool has_blocking = j && j->hasBlockingBatches(true);
    if (has_blocking) {
        if (!ensureRecoveryClearInteractive(*j)) {
            return;
        }
    }

    const std::string pid = p->id;
    std::string err;
    if (!registry_.removeProject(pid, true, nullptr, &err)) {
        NoticeDialog::showNotice(this, QStringLiteral("Remove Project"), QString::fromStdString(err), tokens_);
        return;
    }
    undo_manager_.clearProject(pid);
    workspace_lock_.release();
    sidebar_->setProjects(registry_.projects(), registry_.activeId());
    syncProjectButton();
    if (const auto* next = registry_.active()) {
        activateProjectById(next->id, true);
    } else {
        asset_index_.clear();
        watcher_.setWatchRoots({});
        syncAllPresentations();
    }
    setStatusMessage(QStringLiteral("Removed project reference."));
}

void MainWindow::actionAddSourceFolder() {
    const ProjectEntry* p = registry_.active();
    if (!p) return;
    const QString dir = QFileDialog::getExistingDirectory(this, QStringLiteral("Add Protected Source Pack Folder"));
    if (dir.isEmpty()) return;
    addSourceFolderAt(platform::normalizeSeparators(dir.toStdWString()));
}

void MainWindow::addSourceFolderAt(const std::wstring& path) {
    const ProjectEntry* p = registry_.active();
    if (!p) return;
    std::string err;
    auto added = registry_.addSource(p->id, path, &err);
    if (!added.has_value()) {
        NoticeDialog::showNotice(this, QStringLiteral("Cannot Link Source"), QString::fromStdString(err), tokens_);
        return;
    }
    active_scope_ = ScopeKind::Source;
    sidebar_->setScopeMode(ScopeKind::Source);
    requestAsyncProjectScan();
    setStatusMessage(QStringLiteral("Linked Source folder '%1'.").arg(
        QString::fromStdWString(std::filesystem::path(*added).filename().wstring())));
}

void MainWindow::refreshEngines() {
    const ProjectEntry* p = registry_.active();
    std::vector<ExplorerSidebar::EngineRow> rows;
    QStringList targets;
    QString default_name;
    if (p && isPro()) {  // Free keeps engine links on disk but doesn't offer them
        auto links = engine_links_.linksFor(p->id);
        std::stable_sort(links.begin(), links.end(), [](const EngineLink& a, const EngineLink& b) { return a.is_default > b.is_default; });
        for (const auto& l : links) {
            ExplorerSidebar::EngineRow r;
            const QString engine = QString::fromLatin1(engineKindName(l.kind));
            r.label = QStringLiteral("%1 (%2)").arg(QString::fromStdString(l.name), engine);
            r.badge = l.kind == EngineKind::Godot ? QStringLiteral("G") : l.kind == EngineKind::Unity ? QStringLiteral("U") : QStringLiteral("UE");
            r.badge_color = l.kind == EngineKind::Godot ? QStringLiteral("#478CBF") : l.kind == EngineKind::Unity ? QStringLiteral("#3A3A3A") : QStringLiteral("#0E1128");
            r.project_root = l.project_root;
            std::error_code ec;
            r.ok = std::filesystem::is_directory(l.project_root, ec);
            r.is_default = l.is_default;
            rows.push_back(r);
            targets.push_back(QStringLiteral("%1 · %2").arg(QString::fromStdString(l.name), engine));
            if (default_name.isEmpty()) default_name = engine == QStringLiteral("Unreal Engine") ? QStringLiteral("Unreal") : engine;
        }
    }
    sidebar_->setEngines(rows);
    grid_panel_->setEngineTargets(targets);
    if (selection_bar_) selection_bar_->setEngineTarget(default_name);
    inspector_->setEngineTarget(targets.isEmpty() ? QString() : targets.front());
    if (floating_) floating_->setEngineLabel(targets.isEmpty() ? QString() : targets.front());
}

void MainWindow::actionLinkEngine() {
    if (!requirePro(ProFeature::EngineIntegration)) return;
    const ProjectEntry* p = registry_.active();
    if (!p) {
        NoticeDialog::showNotice(this, QStringLiteral("Link engine"), QStringLiteral("Create or open a project first."), tokens_);
        return;
    }
    const QString dir = QFileDialog::getExistingDirectory(
        this, QStringLiteral("Choose your Godot, Unity or Unreal project folder"));
    if (dir.isEmpty()) return;
    auto found = detectEngineProject(platform::normalizeSeparators(QDir::toNativeSeparators(dir).toStdWString()));
    if (!found) {
        NoticeDialog::showNotice(this, QStringLiteral("No engine project found"),
                                 QStringLiteral("That folder isn't a Godot, Unity or Unreal project.\n\n"
                                                "PixelTrunk looks for project.godot (Godot), a .uproject file (Unreal), "
                                                "or Assets and ProjectSettings folders (Unity)."),
                                 tokens_);
        return;
    }
    for (const auto& existing : engine_links_.linksFor(p->id)) {
        if (platform::equalsOrdinalIgnoreCase(existing.project_root, found->project_root)) {
            found = existing;  // edit the existing link instead of adding a duplicate
            break;
        }
    }
    EngineLinkDialog dlg(*found, true, tokens_, this);
    if (dlg.exec() != QDialog::Accepted) return;
    std::string err;
    if (!engine_links_.addOrUpdate(p->id, dlg.result(), &err)) {
        NoticeDialog::showNotice(this, QStringLiteral("Link engine"), QString::fromStdString(err), tokens_);
        return;
    }
    refreshEngines();
    setStatusMessage(QStringLiteral("Linked %1 (%2). Select assets and press Ctrl+E to send them.")
                         .arg(QString::fromStdString(found->name), QString::fromLatin1(engineKindName(found->kind))));
}

void MainWindow::showEngineMenu(const std::wstring& engine_root, const QPoint& global_pos) {
    if (!requirePro(ProFeature::EngineIntegration)) return;
    const ProjectEntry* p = registry_.active();
    if (!p) return;
    std::optional<EngineLink> link;
    for (const auto& l : engine_links_.linksFor(p->id)) {
        if (platform::equalsOrdinalIgnoreCase(l.project_root, engine_root)) link = l;
    }
    if (!link) return;
    const std::string pid = p->id;
    QMenu m(this);
    const auto n_sel = grid_panel_->selectedAssetIds().size();
    QAction* send = m.addAction(QStringLiteral("Send %1 selected asset(s) here").arg(n_sel));
    send->setEnabled(n_sel > 0);
    connect(send, &QAction::triggered, this, [this, engine_root]() { actionSendToEngine(engine_root); });
    {
        auto statuses = engineSync(pid).status(true);
        int changed = 0, engine_edits = 0;
        for (const auto& st : statuses) {
            if (platform::caseFold(st.record.engine_root) != platform::caseFold(engine_root)) continue;
            changed += st.state == SyncState::SourceChanged || st.state == SyncState::EngineMissing;
            engine_edits += st.state == SyncState::EngineChanged || st.state == SyncState::BothChanged;
        }
        QAction* sync = m.addAction(changed ? QStringLiteral("Sync now (%1 changed)").arg(changed) : QStringLiteral("Sync now (all up to date)"));
        connect(sync, &QAction::triggered, this, [this]() { runEngineSync(true, false); });
        QAction* auto_sync = m.addAction(QStringLiteral("Auto-sync when assets change"));
        auto_sync->setCheckable(true);
        auto_sync->setChecked(QSettings().value(QStringLiteral("sync/auto/") + QString::fromStdString(pid), false).toBool());
        connect(auto_sync, &QAction::toggled, this, [this, pid](bool on) {
            QSettings().setValue(QStringLiteral("sync/auto/") + QString::fromStdString(pid), on);
            setStatusMessage(on ? QStringLiteral("Auto-sync on: edits to sent assets are copied into the engine as you save them.")
                                : QStringLiteral("Auto-sync off."));
        });
        m.addAction(engine_edits ? QStringLiteral("Sync status… (%1 edited in engine)").arg(engine_edits) : QStringLiteral("Sync status…"), this,
                    [this]() { showSyncStatus(); });
        m.addSeparator();
    }
    m.addAction(QStringLiteral("Open import folder"), this, [l = *link]() {
        const std::wstring dir = (std::filesystem::path(l.project_root) / l.import_subdir).wstring();
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromStdWString(dir)));
    });
    m.addAction(QStringLiteral("Settings…"), this, [this, pid, l = *link]() {
        EngineLinkDialog dlg(l, false, tokens_, this);
        if (dlg.exec() != QDialog::Accepted) return;
        engine_links_.addOrUpdate(pid, dlg.result());
        refreshEngines();
    });
    if (!link->is_default) {
        m.addAction(QStringLiteral("Make default"), this, [this, pid, l = *link]() mutable {
            l.is_default = true;
            engine_links_.addOrUpdate(pid, l);
            refreshEngines();
        });
    }
    m.addSeparator();
    m.addAction(QStringLiteral("Unlink (keeps all files)"), this, [this, pid, engine_root]() {
        engine_links_.remove(pid, engine_root);
        engineSync(pid).forget(engine_root);
        refreshEngines();
    });
    m.exec(global_pos);
}

void MainWindow::actionSendToEngine(const std::wstring& engine_root, const std::vector<std::wstring>& explicit_paths) {
    if (!requirePro(ProFeature::SendToEngine)) return;
    const ProjectEntry* p = registry_.active();
    if (!p) return;
    std::optional<EngineLink> link;
    if (engine_root.empty()) {
        link = engine_links_.defaultFor(p->id);
    } else {
        for (const auto& l : engine_links_.linksFor(p->id)) {
            if (platform::equalsOrdinalIgnoreCase(l.project_root, engine_root)) link = l;
        }
    }
    if (!link) {
        actionLinkEngine();
        return;
    }
    struct Pick { std::wstring path; ScopeKind scope; };
    std::vector<Pick> selected;
    const auto snap = asset_index_.snapshot();
    const std::wstring ws_root = snap && snap->findFolder(snap->workspace_root_id) ? snap->findFolder(snap->workspace_root_id)->path : std::wstring{};
    if (!explicit_paths.empty()) {
        for (const auto& pth : explicit_paths) {
            std::error_code ec;
            if (std::filesystem::is_regular_file(pth, ec))
                selected.push_back({pth, (!ws_root.empty() && platform::isSubpathOrEqual(pth, ws_root)) ? ScopeKind::Workspace : ScopeKind::Source});
        }
    } else {
        for (const auto& a : grid_panel_->selectedAssets()) selected.push_back({a.path, a.scope});
    }
    if (selected.empty()) {
        setStatusMessage(QStringLiteral("Select one or more assets to send to %1.").arg(QString::fromStdString(link->name)));
        return;
    }
    // Unreal can't import .blend: those go through the Blender conversion (FBX), the rest is copied as usual.
    if (link->kind == EngineKind::Unreal) {
        std::vector<std::wstring> blends;
        std::erase_if(selected, [&blends](const Pick& a) {
            if (platform::caseFold(std::filesystem::path(a.path).extension().wstring()) != L".blend") return false;
            blends.push_back(a.path);
            return true;
        });
        if (!blends.empty()) {
            const std::wstring root = link->project_root;
            QTimer::singleShot(0, this, [this, blends, root]() { actionConvertBlendForUnreal(blends, root); });
            if (selected.empty()) return;
        }
    }
    std::vector<EngineSendItem> items;
    items.reserve(selected.size());
    for (const auto& a : selected) {
        EngineSendItem it;
        it.source_path = a.path;
        const std::wstring root = a.scope == ScopeKind::Source ? sourceRootOf(a.path) : ws_root;
        const std::wstring parent = std::filesystem::path(a.path).parent_path().wstring();
        if (!root.empty() && platform::isSubpathOrEqual(parent, root) && parent.size() > root.size()) {
            it.relative_folder = parent.substr(root.size());
            while (!it.relative_folder.empty() && it.relative_folder.front() == platform::kSep) it.relative_folder.erase(it.relative_folder.begin());
        }
        items.push_back(std::move(it));
    }
    // H4: bring along what each asset needs (glTF buffers and textures, OBJ materials and maps, Godot resources).
    std::vector<std::string> missing_deps;
    {
        std::unordered_set<std::wstring> have;
        for (const auto& it : items) have.insert(platform::caseFold(it.source_path));
        const std::size_t n = items.size();
        for (std::size_t i = 0; i < n; ++i) {
            const auto deps = findDependencies(items[i].source_path);
            for (const auto& m : deps.missing) missing_deps.push_back(platform::wideToUtf8(std::filesystem::path(items[i].source_path).filename().wstring()) + " → " + m);
            const std::filesystem::path base = std::filesystem::path(items[i].source_path).parent_path();
            for (const auto& d : deps.found) {
                if (!have.insert(platform::caseFold(d)).second) continue;
                EngineSendItem dep;
                dep.source_path = d;
                std::error_code ec;
                const auto rel = std::filesystem::relative(std::filesystem::path(d).parent_path(), base, ec);
                dep.relative_folder = items[i].relative_folder;
                if (!ec && !rel.empty() && rel != L".") dep.relative_folder = (std::filesystem::path(dep.relative_folder) / rel).lexically_normal().wstring();
                items.push_back(std::move(dep));
            }
        }
    }

    submitEngineSend(*link, std::move(items), std::move(missing_deps), true);
}

void MainWindow::submitEngineSend(const EngineLink& link_in, std::vector<EngineSendItem> items, std::vector<std::string> missing_deps,
                                  bool remember_sync, QString lead_message) {
    const ProjectEntry* p = registry_.active();
    if (!p || items.empty()) return;
    const EngineLink link = link_in;
    OperationCoordinator::TaskSpec spec;
    spec.operation_type = "send_to_engine";
    spec.project_id = p->id;
    spec.initial_total_files = static_cast<std::int64_t>(items.size());
    auto refs = std::make_shared<std::vector<std::string>>();
    spec.work_fn = [l = link, items, refs](const EngineProgressSink& sink) {
        auto r = sendToEngine(l, items, &sink);
        *refs = r.references;
        return r.outcome;
    };
    spec.on_complete_gui = [this, refs, pid = p->id, missing_deps, engine_root_sent = link.project_root, remember_sync, lead_message](const OperationOutcome& out) {
        {
            std::vector<std::pair<std::wstring, std::wstring>> pairs;
            for (const auto& c : out.completed) pairs.emplace_back(c.source, c.target);
            if (remember_sync && !pairs.empty()) engineSync(pid).remember(engine_root_sent, pairs);
        }
        if (remember_sync) {
            std::vector<std::wstring> sent;
            for (const auto& c : out.completed) sent.push_back(c.source);
            metadata_repo_.recordRecent(pid, RecentKind::Exported, sent);
        }
        QString msg = lead_message.isEmpty() ? QString::fromStdString(out.message) : lead_message + QLatin1Char(' ') + QString::fromStdString(out.message);
        if (!refs->empty()) {
            QStringList lines;
            for (const auto& r : *refs) lines.push_back(QString::fromStdString(r));
            ignore_clipboard_signal_ = true;
            QApplication::clipboard()->setText(lines.join(QLatin1Char('\n')));
            ignore_clipboard_signal_ = false;
            msg += refs->size() == 1 ? QStringLiteral(" Its engine path is on the clipboard.")
                                     : QStringLiteral(" Their engine paths are on the clipboard.");
        }
        if (!missing_deps.empty()) {
            QStringList l;
            for (const auto& m : missing_deps) l << QString::fromStdString(m);
            msg += QStringLiteral("\n\nMissing dependencies (referenced but not found):\n") + l.join(QLatin1Char('\n'));
        }
        if (!out.failed.empty() || !missing_deps.empty()) NoticeDialog::showNotice(this, QStringLiteral("Send to engine"), msg, tokens_);
        setStatusMessage(msg);
    };
    coordinator_.submit(std::move(spec), true);
}

void MainWindow::showPathSet(const std::vector<std::wstring>& paths, const std::string& label) {
    auto set = std::make_shared<std::unordered_set<std::wstring>>();
    for (const auto& pth : paths) set->insert(platform::caseFold(platform::normalizeSeparators(pth)));
    virtual_view_ = {VirtualViewKind::PathSet, {}, label, set};
    all_assets_mode_ = true;
    syncAllPresentations();
    setStatusMessage(QStringLiteral("%1: %2 asset(s).").arg(QString::fromStdString(label)).arg(set->size()));
}

void MainWindow::showRecent(RecentKind kind) {
    const ProjectEntry* p = registry_.active();
    if (!p) return;
    std::vector<std::wstring> paths;
    for (const auto& r : metadata_repo_.listRecent(p->id, kind, 300)) paths.push_back(r.path);
    const char* label = kind == RecentKind::Viewed ? "Recently viewed" : kind == RecentKind::Imported ? "Recently imported" : "Recently exported";
    showPathSet(paths, label);
}

void MainWindow::showMissingCredits() {
    const ProjectEntry* p = registry_.active();
    const auto snap = asset_index_.snapshot();
    if (!p || !snap) return;
    std::vector<std::wstring> roots;
    for (const auto& s : p->sources) roots.push_back(platform::canonicalPath(s, false).value_or(s));
    const auto origins = metadata_repo_.getAssetOriginsMap(p->id);
    const auto packs = metadata_repo_.listSourcePacks(p->id);
    const auto overrides = metadata_repo_.getAssetCreditOverrides(p->id);
    std::vector<std::wstring> missing;
    for (const auto& a : snap->assets) {
        if (a.scope != ScopeKind::Workspace) continue;
        if (CreditsBuilder::creditLineFor(a, roots, origins, packs, overrides).empty()) missing.push_back(a.path);
    }
    showPathSet(missing, "Missing credits");
}

void MainWindow::syncTrayButton() {
    if (tray_btn_) tray_btn_->setText(QStringLiteral("Tray (%1)").arg(tray_paths_.size()));
}

void MainWindow::showTrayMenu() {
    QMenu m(this);
    const bool any = !tray_paths_.empty();
    m.addAction(QStringLiteral("Show tray (%1)").arg(tray_paths_.size()), this, [this]() { showPathSet(tray_paths_, "Selection tray"); })->setEnabled(any);
    m.addAction(QStringLiteral("Add selection (Ctrl+T)"), this, [this]() { runTool(QStringLiteral("tray_add")); });
    m.addAction(QStringLiteral("Remove selection from tray"), this, [this]() {
        std::unordered_set<std::wstring> sel;
        for (const auto& a : grid_panel_->selectedAssets()) sel.insert(a.path_cf);
        std::erase_if(tray_paths_, [&](const std::wstring& pth) { return sel.contains(platform::caseFold(pth)); });
        syncTrayButton();
    });
    m.addSeparator();
    m.addAction(QStringLiteral("Save tray as collection…"), this, [this]() {
        const ProjectEntry* p = registry_.active();
        if (!p || tray_paths_.empty()) return;
        bool ok = false;
        PromptSpec spec;
        spec.title = QStringLiteral("Save tray");
        spec.headline = QStringLiteral("Save the tray as a collection");
        spec.hint = QStringLiteral("All %1 item(s) in the tray go into the new collection.").arg(tray_paths_.size());
        spec.initial = QStringLiteral("Candidates");
        spec.ok_text = QStringLiteral("Save");
        spec.icon = QStringLiteral("collection");
        const QString name = PromptDialog::ask(this, spec, &ok);
        if (!ok || name.trimmed().isEmpty()) return;
        std::string err;
        auto col = metadata_repo_.createCollection(p->id, name.trimmed().toStdString(), "#C6F432", &err);
        if (!col) {
            NoticeDialog::showNotice(this, QStringLiteral("Collection"), QString::fromStdString(err), tokens_);
            return;
        }
        metadata_repo_.addToCollectionBulk(p->id, tray_paths_, col->id);
        refreshMetadataOnly();
        setStatusMessage(QStringLiteral("Saved %1 tray item(s) as '%2'.").arg(tray_paths_.size()).arg(name.trimmed()));
    })->setEnabled(any);
    m.addAction(QStringLiteral("Clear tray"), this, [this]() {
        tray_paths_.clear();
        syncTrayButton();
    })->setEnabled(any);
    m.exec(tray_btn_->mapToGlobal(QPoint(0, -m.sizeHint().height())));
}

void MainWindow::runTool(const QString& id) {
    const ProjectEntry* p = registry_.active();
    const auto selected = grid_panel_->selectedAssets();
    auto load = [](const AssetEntry& a) {
        ThumbnailRequest req;
        req.path = a.path;
        req.bucket_px = 4096;
        if (auto ident = platform::queryFileIdentity(a.path)) {
            req.identity = *ident;
            req.size_bytes = ident->size_bytes;
        }
        auto item = ThumbnailPipeline::decodeThumbnailSafe(req);
        return item.decode_failed ? QImage() : item.image;
    };
    const QString default_dir = p ? QString::fromStdWString(p->workspace) : QString();

    if (id == QStringLiteral("blend_unreal")) {
        actionConvertBlendForUnreal();
        return;
    }
    if (id == QStringLiteral("tray_add")) {
        std::unordered_set<std::wstring> have;
        for (const auto& t : tray_paths_) have.insert(platform::caseFold(t));
        int added = 0;
        for (const auto& a : selected) {
            if (have.insert(a.path_cf).second) {
                tray_paths_.push_back(a.path);
                ++added;
            }
        }
        syncTrayButton();
        setStatusMessage(QStringLiteral("Added %1 asset(s) to the tray (%2 in total).").arg(added).arg(tray_paths_.size()));
    } else if (id == QStringLiteral("compare")) {
        if (selected.size() < 2) return;
        std::vector<std::pair<QString, QImage>> imgs;
        for (std::size_t i = 0; i < std::min<std::size_t>(4, selected.size()); ++i) imgs.emplace_back(QString::fromStdWString(selected[i].name), load(selected[i]));
        CompareDialog dlg(imgs, tokens_, this);
        dlg.exec();
    } else if (id == QStringLiteral("contact_sheet")) {
        std::vector<ContactSheetItem> items;
        const auto& source = selected.size() >= 2 ? selected : grid_model_->visibleAssetsCopy();
        for (const auto& a : source) items.push_back({a.path, QString::fromStdWString(a.name)});
        if (items.empty()) return;
        const QString out = QFileDialog::getSaveFileName(this, QStringLiteral("Save contact sheet"),
                                                         QDir(default_dir).filePath(QStringLiteral("contact_sheet.png")), QStringLiteral("PNG (*.png)"));
        if (out.isEmpty()) return;
        ContactSheetOptions o;
        o.title = p ? QString::fromStdString(p->name) : QStringLiteral("PixelTrunk");
        o.dark_background = tokens_.mode != "light";
        QApplication::setOverrideCursor(Qt::WaitCursor);
        const QImage sheet = buildContactSheet(items, o);
        QApplication::restoreOverrideCursor();
        if (sheet.isNull() || !sheet.save(out, "PNG")) {
            NoticeDialog::showNotice(this, QStringLiteral("Contact sheet"), QStringLiteral("Couldn't write %1").arg(out), tokens_);
            return;
        }
        setStatusMessage(QStringLiteral("Contact sheet with %1 asset(s) saved to %2").arg(items.size()).arg(out));
        if (p) {
            std::vector<std::wstring> ex;
            for (const auto& it : items) ex.push_back(it.path);
            metadata_repo_.recordRecent(p->id, RecentKind::Exported, ex);
        }
    } else if (id == QStringLiteral("atlas")) {
        std::vector<AtlasInput> inputs;
        for (const auto& a : selected) {
            if (isModelFormat(a.fmt.load())) continue;
            inputs.push_back({platform::wideToUtf8(std::filesystem::path(a.name).stem().wstring()), load(a)});
        }
        if (inputs.size() < 2) return;
        AtlasDialog dlg(std::move(inputs), default_dir, tokens_, this);
        if (dlg.exec() == QDialog::Accepted) {
            setStatusMessage(QStringLiteral("Atlas saved: %1 (+ .json)").arg(dlg.writtenPng()));
            requestAsyncProjectScan();
        }
    } else if (id == QStringLiteral("nine_slice") || id == QStringLiteral("sprite_frames")) {
        if (selected.size() != 1) return;
        const AssetEntry& a = selected[0];
        const QImage img = load(a);
        if (img.isNull()) return;
        // Texture reference inside the engine: the asset's own res:// path, or where "Send to Godot" would put it.
        QString res_path = referenceTextFor(a, 2);
        if (p) {
            for (const auto& l : engine_links_.linksFor(p->id)) {
                if (l.kind == EngineKind::Godot && platform::isSubpathOrEqual(a.path, l.project_root)) {
                    res_path = QString::fromStdString(engineReferencePath(l, a.path));
                }
            }
        }
        if (id == QStringLiteral("nine_slice")) {
            NineSliceDialog dlg(img, res_path, tokens_, this);
            dlg.exec();
        } else {
            const QSize guess(std::min(img.width(), img.height()), std::min(img.width(), img.height()));
            SheetAnimationTargets tg;
            tg.sheet_path = a.path;
            tg.godot_res_path = res_path;
            tg.godot_out = QString::fromStdWString(std::filesystem::path(a.path).replace_extension(L".tres").wstring());
            tg.engines_allowed = isPro();
            if (p) {
                // Default to the linked Unity / Unreal project's import folder (or the sheet's own folder if it is inside it).
                for (const auto& l : engine_links_.linksFor(p->id)) {
                    std::wstring dir = platform::isSubpathOrEqual(a.path, l.project_root)
                                           ? std::filesystem::path(a.path).parent_path().wstring()
                                           : (std::filesystem::path(l.project_root) / l.import_subdir).wstring();
                    if (l.kind == EngineKind::Unity && (tg.unity_dir.empty() || l.is_default)) tg.unity_dir = dir;
                    if (l.kind == EngineKind::Unreal && (tg.unreal_dir.empty() || l.is_default)) tg.unreal_dir = dir;
                }
            }
            SpriteFramesDialog dlg(img.size(), guess, tg, tokens_, this);
            if (dlg.exec() == QDialog::Accepted) setStatusMessage(QStringLiteral("Animation written: %1").arg(dlg.writtenPath()));
        }
    } else if (id == QStringLiteral("validate")) {
        const auto snap = asset_index_.snapshot();
        if (!snap) return;
        std::vector<const AssetEntry*> assets;
        if (!selected.empty()) {
            for (const auto& a : selected) {
                if (const AssetEntry* e = snap->findAsset(a.id)) assets.push_back(e);
            }
        } else {
            for (const auto& a : grid_model_->visibleAssetsCopy()) {
                if (const AssetEntry* e = snap->findAsset(a.id)) assets.push_back(e);
            }
        }
        ValidationDialog dlg(std::move(assets), tokens_, this);
        dlg.exec();
    } else if (id == QStringLiteral("tileset")) {
        if (selected.size() != 1) return;
        const QImage img = load(selected[0]);
        if (img.isNull()) return;
        const int guess = (img.width() % 32 == 0 && img.height() % 32 == 0 && img.width() >= 128) ? 32 : 16;
        TilesetCanvasDialog dlg(img, QSize(guess, guess), tokens_, this);
        dlg.exec();
    } else if (id == QStringLiteral("open_editor")) {
        actionOpenInEditor(false);
    } else if (id == QStringLiteral("choose_editor")) {
        actionOpenInEditor(true);
    } else if (id == QStringLiteral("rules")) {
        if (!p) return;
        const std::string pid = p->id;
        QSettings st;
        const QString key = QStringLiteral("rules/") + QString::fromStdString(pid);
        auto snap = asset_index_.snapshot();
        RulesDialog dlg(
            orgRulesFromJson(st.value(key).toString().toStdString()),
            [snap](const OrgRule& r) {
                std::pair<int, std::vector<std::wstring>> out{0, {}};
                if (!snap) return out;
                const auto m = orgRuleMatches(r, snap->assets);
                out.first = static_cast<int>(m.size());
                for (std::size_t i = 0; i < std::min<std::size_t>(12, m.size()); ++i) out.second.push_back(m[i]->path);
                return out;
            },
            [this, snap, pid](const OrgRule& r) {
                if (!snap || r.target.empty()) return 0;
                std::vector<std::wstring> paths;
                for (const AssetEntry* a : orgRuleMatches(r, snap->assets)) paths.push_back(a->path);
                if (paths.empty()) return 0;
                if (r.action == OrgRule::Action::AddTag) {
                    metadata_repo_.addTagBulk(pid, paths, r.target);
                } else {
                    std::string cid;
                    for (const auto& c : metadata_repo_.listCollections(pid)) {
                        if (c.name == r.target) cid = c.id;
                    }
                    if (cid.empty()) {
                        if (auto c = metadata_repo_.createCollection(pid, r.target, "#5BC8FF")) cid = c->id;
                    }
                    if (cid.empty()) return 0;
                    metadata_repo_.addToCollectionBulk(pid, paths, cid);
                }
                return static_cast<int>(paths.size());
            },
            tokens_, this);
        dlg.exec();
        st.setValue(key, QString::fromStdString(orgRulesToJson(dlg.rules())));
        refreshMetadataOnly();
    } else if (id == QStringLiteral("search_all")) {
        std::vector<CrossProjectRoot> roots;
        for (const auto& pr : registry_.projects()) {
            roots.push_back({pr.id, pr.name, pr.workspace, false});
            for (const auto& s2 : pr.sources) roots.push_back({pr.id, pr.name, s2, true});
        }
        auto* dlg = new CrossProjectSearchDialog(roots, metadata_repo_, tokens_, this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        connect(dlg, &CrossProjectSearchDialog::openRequested, this, [this](const std::string& pid, const std::wstring& path) {
            if (!registry_.active() || registry_.activeId() != pid) activateProjectById(pid, false);
            platform::revealInExplorer(path);
            setStatusMessage(QStringLiteral("Found in project: %1").arg(QString::fromStdWString(path)));
        });
        dlg->open();
    } else if (id == QStringLiteral("zip")) {
        const QString zip = QFileDialog::getOpenFileName(this, QStringLiteral("Browse a ZIP pack"), QString(), QStringLiteral("ZIP archives (*.zip)"));
        if (zip.isEmpty()) return;
        std::wstring dest = p ? p->workspace : std::wstring();
        if (const auto snap = asset_index_.snapshot()) {
            if (const FolderEntry* f = snap->findFolder(current_folder_id_); f && f->scope == ScopeKind::Workspace) dest = f->path;
        }
        ZipBrowserDialog dlg(QDir::toNativeSeparators(zip).toStdWString(), dest, tokens_, this);
        if (dlg.exec() == QDialog::Accepted) {
            if (p) metadata_repo_.recordRecent(p->id, RecentKind::Imported, dlg.written());
            requestAsyncProjectScan(dlg.written());
            setStatusMessage(QStringLiteral("Imported %1 file(s) from the pack.").arg(dlg.written().size()));
        }
    } else if (id == QStringLiteral("restore")) {
        actionRestoreFromBackup();
    } else if (id == QStringLiteral("versions")) {
        if (selected.size() != 1 || !p) return;
        VersionStore store(data_dir_ + platform::nat(L"\\versions\\") + platform::utf8ToWide(p->id));
        VersionHistoryDialog dlg(selected[0].path, store, tokens_, this);
        dlg.exec();
        if (!dlg.restoredPath().empty()) requestAsyncProjectScan({dlg.restoredPath()});
    } else if (id == QStringLiteral("variant")) {
        if (selected.size() != 1 || !p) return;
        VariantStore store(data_dir_ + platform::nat(L"\\variants\\") + platform::utf8ToWide(p->id) + L".json");
        VariantDialog dlg(selected[0].path, store, tokens_, this);
        if (dlg.exec() == QDialog::Accepted) requestAsyncProjectScan({dlg.builtPath()});
    } else if (id == QStringLiteral("rebuild_variants")) {
        if (!p) return;
        VariantStore store(data_dir_ + platform::nat(L"\\variants\\") + platform::utf8ToWide(p->id) + L".json");
        const auto stale = store.stale();
        std::string err;
        const int n = store.rebuildStale(&err);
        requestAsyncProjectScan();
        NoticeDialog::showNotice(this, QStringLiteral("Variants"),
                                 QStringLiteral("%1 variant(s) recorded, %2 out of date, %3 rebuilt.%4").arg(store.records().size()).arg(stale.size()).arg(n)
                                     .arg(err.empty() ? QString() : QStringLiteral("\n") + QString::fromStdString(err)), tokens_);
    } else if (id == QStringLiteral("alignment")) {
        if (selected.size() != 1) return;
        const QImage img = load(selected[0]);
        if (img.isNull()) return;
        const int side = std::min(img.width(), img.height());
        AlignmentDialog dlg(img, QSize(side, side), tokens_, this);
        dlg.exec();
    } else if (id == QStringLiteral("usage")) {
        if (selected.size() != 1 || !p) return;
        std::optional<EngineLink> godot;
        for (const auto& l : engine_links_.linksFor(p->id)) if (l.kind == EngineKind::Godot) godot = l;
        if (!godot) {
            NoticeDialog::showNotice(this, QStringLiteral("Where is this used?"), QStringLiteral("Link a Godot project first (Library → Engines)."), tokens_);
            return;
        }
        QApplication::setOverrideCursor(Qt::WaitCursor);
        const UsageMap map = buildGodotUsageMap(godot->project_root);
        QApplication::restoreOverrideCursor();
        // The asset may be inside the Godot project, or be the source of a copy sent there with the same name.
        const std::wstring name = std::filesystem::path(selected[0].path).filename().wstring();
        std::vector<QStringList> rows;
        for (const auto& [res, refs] : map.by_res_path) {
            const bool same_file = platform::isSubpathOrEqual(selected[0].path, godot->project_root)
                                       ? res == engineReferencePath(*godot, selected[0].path)
                                       : QString::fromStdString(res).endsWith(QLatin1Char('/') + QString::fromStdWString(name), Qt::CaseInsensitive);
            if (!same_file) continue;
            for (const auto& r : refs) {
                rows.push_back({QString::fromStdString(res), QString::fromStdWString(std::filesystem::relative(r.file, godot->project_root).wstring()),
                                QString::number(r.line), QStringLiteral("confirmed")});
            }
        }
        QString summary = QStringLiteral("%1 reference(s) in %2 scanned Godot file(s).").arg(rows.size()).arg(map.files_scanned);
        if (!map.dynamic_loaders.empty())
            summary += QStringLiteral(" %1 script(s) build resource paths at runtime, so usage there can't be confirmed.").arg(map.dynamic_loaders.size());
        for (const auto& d : map.dynamic_loaders)
            rows.push_back({QStringLiteral("(runtime path)"), QString::fromStdWString(std::filesystem::relative(d, godot->project_root).wstring()), QString(), QStringLiteral("unknown")});
        ReportDialog dlg(QStringLiteral("Where is %1 used?").arg(QString::fromStdWString(name)), summary,
                         {QStringLiteral("Resource"), QStringLiteral("Used in"), QStringLiteral("Line"), QStringLiteral("Certainty")}, rows, tokens_, this);
        dlg.exec();
    } else if (id == QStringLiteral("pack_update")) {
        if (!p || p->sources.empty()) {
            NoticeDialog::showNotice(this, QStringLiteral("Pack update"), QStringLiteral("Link a Source pack first."), tokens_);
            return;
        }
        QStringList names;
        for (const auto& s2 : p->sources) names << QString::fromStdWString(s2);
        bool ok = false;
        PromptSpec spec;
        spec.title = QStringLiteral("Pack update");
        spec.headline = QStringLiteral("Which Source pack has a new version?");
        spec.hint = QStringLiteral("Next you'll pick the folder of the new version; PixelTrunk then shows what changed.");
        spec.choices = names;
        spec.ok_text = QStringLiteral("Continue");
        spec.icon = QStringLiteral("source_folder");
        const QString old_root = names.size() == 1 ? names[0] : PromptDialog::ask(this, spec, &ok);
        if (old_root.isEmpty() || (names.size() > 1 && !ok)) return;
        const QString new_root = QFileDialog::getExistingDirectory(this, QStringLiteral("Choose the folder of the NEW version of the pack"));
        if (new_root.isEmpty()) return;
        std::map<std::wstring, std::wstring> ws_by_source;
        for (const auto& [ws_cf, o] : metadata_repo_.getAssetOriginsMap(p->id))
            ws_by_source[platform::caseFold(platform::normalizeSeparators(o.source_path))] = o.asset_path;
        QApplication::setOverrideCursor(Qt::WaitCursor);
        auto items = reviewPackUpdate(old_root.toStdWString(), platform::normalizeSeparators(QDir::toNativeSeparators(new_root).toStdWString()), ws_by_source);
        QApplication::restoreOverrideCursor();
        PackUpdateDialog dlg(items, tokens_, this);
        if (dlg.exec() != QDialog::Accepted) return;
        int updated = 0;
        std::vector<std::wstring> changed;
        for (const auto& it : dlg.items()) {
            if (it.kind != PackUpdateKind::SafeUpdate || it.workspace_copy.empty()) continue;
            std::error_code ec;
            std::filesystem::copy_file(it.new_file, it.workspace_copy, std::filesystem::copy_options::overwrite_existing, ec);
            if (!ec) {
                ++updated;
                changed.push_back(it.workspace_copy);
            }
        }
        if (dlg.switchPack()) {
            std::string err;
            auto upd = registry_.reconnectSource(p->id, old_root.toStdWString(), platform::normalizeSeparators(QDir::toNativeSeparators(new_root).toStdWString()), &err);
            if (upd) {
                MetadataPathUpdate u;
                u.kind = "source_reconnect";
                u.old_path = old_root.toStdWString();
                u.new_path = *upd;
                u.is_dir = true;
                metadata_repo_.applyPathUpdates(p->id, {u});
            }
        }
        requestAsyncProjectScan(changed);
        setStatusMessage(QStringLiteral("Updated %1 Workspace file(s) from the new pack.").arg(updated));
    } else if (id == QStringLiteral("release_record")) {
        if (!p) return;
        bool ok = false;
        PromptSpec spec;
        spec.title = QStringLiteral("Record release");
        spec.headline = QStringLiteral("Name this release");
        spec.hint = QStringLiteral("PixelTrunk saves which assets (and which versions) this build ships, for credits and later comparisons.");
        spec.placeholder = QStringLiteral("e.g. v0.3 demo");
        spec.ok_text = QStringLiteral("Record");
        spec.icon = QStringLiteral("check");
        const QString name = PromptDialog::ask(this, spec, &ok);
        if (!ok || name.trimmed().isEmpty()) return;
        std::map<std::wstring, std::wstring> origins;
        for (const auto& [k, o] : metadata_repo_.getAssetOriginsMap(p->id)) origins[platform::caseFold(platform::normalizeSeparators(o.asset_path))] = o.source_path;
        QApplication::setOverrideCursor(Qt::WaitCursor);
        auto rec = recordRelease(name.trimmed().toStdString(), p->workspace, origins);
        if (auto l = engine_links_.defaultFor(p->id)) {
            rec.settings["engine"] = engineKindName(l->kind);
            rec.settings["engine_version"] = l->engine_version;
            rec.settings["import_folder"] = platform::wideToUtf8(l->import_subdir);
        }
        QApplication::restoreOverrideCursor();
        const std::wstring dir = data_dir_ + platform::nat(L"\\releases\\") + platform::utf8ToWide(p->id);
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        QString safe = name.trimmed();
        safe.replace(QRegularExpression(QStringLiteral("[<>:\"/\\\\|?*]")), QStringLiteral("_"));
        const std::wstring file = dir + platform::kSepStr + safe.toStdWString() + L".json";
        std::string err;
        if (!platform::atomicWriteFile(file, releaseToJson(rec), &err)) {
            NoticeDialog::showNotice(this, QStringLiteral("Record release"), QString::fromStdString(err), tokens_);
            return;
        }
        NoticeDialog::showNotice(this, QStringLiteral("Release recorded"),
                                 QStringLiteral("Recorded %1 file(s) with their content hashes as \"%2\".\n\nUse Verify Release on any PC to check it has "
                                                "exactly these files. The record is also usable with pixeltrunk-cli in a build script:\n%3")
                                     .arg(rec.entries.size()).arg(name.trimmed(), QString::fromStdWString(file)), tokens_);
    } else if (id == QStringLiteral("release_verify")) {
        if (!p) return;
        const QString f = QFileDialog::getOpenFileName(this, QStringLiteral("Choose a release record"),
                                                       QString::fromStdWString(data_dir_ + platform::nat(L"\\releases\\") + platform::utf8ToWide(p->id)), QStringLiteral("Release (*.json)"));
        if (f.isEmpty()) return;
        QFile rf(f);
        rf.open(QIODevice::ReadOnly);
        const auto rec = releaseFromJson(rf.readAll().toStdString());
        if (!rec) {
            NoticeDialog::showNotice(this, QStringLiteral("Verify release"), QStringLiteral("That isn't a PixelTrunk release record."), tokens_);
            return;
        }
        QApplication::setOverrideCursor(Qt::WaitCursor);
        const auto c = verifyRelease(*rec, p->workspace);
        QApplication::restoreOverrideCursor();
        std::vector<QStringList> rows;
        for (const auto& m : c.missing) rows.push_back({QStringLiteral("Missing"), QString::fromStdString(m)});
        for (const auto& m : c.changed) rows.push_back({QStringLiteral("Changed"), QString::fromStdString(m)});
        for (const auto& m : c.extra) rows.push_back({QStringLiteral("Not in release"), QString::fromStdString(m)});
        ReportDialog dlg(QStringLiteral("Verify \"%1\"").arg(QString::fromStdString(rec->name)),
                         c.exact() ? QStringLiteral("✓ This PC has exactly the %1 files of the release.").arg(c.matching)
                                   : QStringLiteral("%1 matching, %2 missing, %3 changed, %4 extra.").arg(c.matching).arg(c.missing.size()).arg(c.changed.size()).arg(c.extra.size()),
                         {QStringLiteral("Status"), QStringLiteral("File")}, rows, tokens_, this);
        dlg.exec();
    } else if (id == QStringLiteral("audit")) {
        actionReleaseAudit();
    } else if (id == QStringLiteral("review_export")) {
        if (selected.empty()) return;
        const QString f = QFileDialog::getSaveFileName(this, QStringLiteral("Export review package"), QStringLiteral("review.ptreview"),
                                                       QStringLiteral("PixelTrunk review (*.ptreview)"));
        if (f.isEmpty()) return;
        std::vector<std::pair<std::wstring, QImage>> items;
        for (const auto& a : selected) items.emplace_back(a.path, load(a));
        std::string err;
        if (!exportReviewPackage(items, p ? p->name : std::string("Review"), QDir::toNativeSeparators(f).toStdWString(), &err)) {
            NoticeDialog::showNotice(this, QStringLiteral("Review package"), QString::fromStdString(err), tokens_);
            return;
        }
        setStatusMessage(QStringLiteral("Review package with %1 asset(s) saved. Send it to a teammate; they open it in PixelTrunk (Actions → Open Review Package).").arg(items.size()));
    } else if (id == QStringLiteral("review_open")) {
        const QString f = QFileDialog::getOpenFileName(this, QStringLiteral("Open review package"), QString(), QStringLiteral("PixelTrunk review (*.ptreview)"));
        if (f.isEmpty()) return;
        std::string err;
        auto pkg = openReviewPackage(QDir::toNativeSeparators(f).toStdWString(), &err);
        if (!pkg) {
            NoticeDialog::showNotice(this, QStringLiteral("Review package"), QString::fromStdString(err), tokens_);
            return;
        }
        ReviewDialog dlg(std::move(*pkg), tokens_, this);
        dlg.exec();
    } else if (id == QStringLiteral("review_import")) {
        if (!p) return;
        const QString f = QFileDialog::getOpenFileName(this, QStringLiteral("Import review feedback"), QString(), QStringLiteral("Feedback (*.ptfeedback)"));
        if (f.isEmpty()) return;
        QFile ff(f);
        ff.open(QIODevice::ReadOnly);
        std::string reviewer;
        const auto items = parseReviewFeedback(ff.readAll().toStdString(), &reviewer);
        if (!items) {
            NoticeDialog::showNotice(this, QStringLiteral("Review feedback"), QStringLiteral("That isn't a PixelTrunk feedback file."), tokens_);
            return;
        }
        // Match by content hash, so feedback still lands after renames.
        std::map<std::string, const AssetEntry*> by_hash;
        const auto snap = asset_index_.snapshot();
        QApplication::setOverrideCursor(Qt::WaitCursor);
        if (snap) {
            std::set<std::string> wanted;
            std::map<std::string, std::string> wanted_names;
            for (const auto& it : *items) wanted_names[platform::caseFoldUtf8(it.name)] = it.id;
            for (const auto& a : snap->assets) {
                if (!wanted_names.contains(a.name_folded_utf8) && items->size() > 50) continue;  // big libraries: check same-named files first
                std::string err2;
                if (auto h = platform::sha256FileHex(a.path, &err2)) by_hash[*h] = &a;
            }
        }
        QApplication::restoreOverrideCursor();
        int applied = 0;
        for (const auto& it : *items) {
            auto m = by_hash.find(it.id);
            if (m == by_hash.end()) continue;
            const AssetEntry* a = m->second;
            if (it.favourite) metadata_repo_.setFavorite(p->id, a->path, true);
            if (!it.comment.empty()) {
                std::string text = a->note;
                if (!text.empty()) text += "\n";
                text += "Review" + (reviewer.empty() ? std::string() : " (" + reviewer + ")") + ": " + it.comment;
                metadata_repo_.setNote(p->id, a->path, text);
            }
            metadata_repo_.addTag(p->id, a->path, "reviewed");
            ++applied;
        }
        refreshMetadataOnly();
        setStatusMessage(QStringLiteral("Merged feedback on %1 of %2 asset(s): favourites starred, comments added to notes, tagged #reviewed.").arg(applied).arg(items->size()));
    } else if (id == QStringLiteral("export")) {
        actionExport();
    } else if (id == QStringLiteral("clean_tags")) {
        if (!p) return;
        const std::string pid = p->id;
        TagCleanupDialog dlg(metadata_repo_.listTagUsage(pid),
                             [this, pid](const std::string& from, const std::string& to) {
                                 std::string err;
                                 const int n = metadata_repo_.renameOrMergeTag(pid, from, to, &err);
                                 if (n < 0) NoticeDialog::showNotice(this, QStringLiteral("Tags"), QString::fromStdString(err), tokens_);
                                 return n;
                             },
                             tokens_, this);
        dlg.exec();
        if (dlg.changes() > 0) refreshMetadataOnly();
    }
}

void MainWindow::actionOpenInEditor(bool choose) {
    const auto selected = grid_panel_->selectedAssets();
    if (selected.empty()) return;
    const std::wstring& path = selected.front().path;
    QString ext = QString::fromStdWString(std::filesystem::path(path).extension().wstring()).toLower();
    QSettings st;
    const QString key = QStringLiteral("editors/") + ext.mid(1);
    QString exe = st.value(key).toString();
    if (choose || exe.isEmpty() || !QFileInfo::exists(exe)) {
        exe = QFileDialog::getOpenFileName(this, QStringLiteral("Choose the editor for %1 files (e.g. Aseprite, Krita, Blender)").arg(ext),
                                           exe, QStringLiteral("Programs (*.exe)"));
        if (exe.isEmpty()) return;
        st.setValue(key, exe);
    }
    int opened = 0;
    for (const auto& a : selected) {
        if (opened >= 12) break;
        if (QProcess::startDetached(exe, {QString::fromStdWString(a.path)})) ++opened;
    }
    // The folder watcher refreshes the thumbnail as soon as the editor saves.
    setStatusMessage(opened ? QStringLiteral("Opened %1 file(s) in %2. PixelTrunk refreshes them when you save.")
                                  .arg(opened).arg(QFileInfo(exe).completeBaseName())
                            : QStringLiteral("Couldn't start %1.").arg(exe));
}

void MainWindow::actionRestoreFromBackup(const QString& preset_dir, const QString& preset_target) {
    const QString dir = !preset_dir.isEmpty() ? preset_dir
                                              : QFileDialog::getExistingDirectory(this, QStringLiteral("Choose a backup folder (it contains manifest.json)"));
    if (dir.isEmpty()) return;
    const BackupManifest m = readBackupManifest(QDir::toNativeSeparators(dir).toStdWString());
    if (!m.ok) {
        NoticeDialog::showNotice(this, QStringLiteral("Restore"), QString::fromStdString(m.error), tokens_);
        return;
    }
    const QString target = !preset_target.isEmpty() ? preset_target
                                                    : QFileDialog::getExistingDirectory(
        this, QStringLiteral("Where should the Workspace of '%1' be restored? (an empty folder)").arg(QString::fromStdString(m.project_name)));
    if (target.isEmpty()) return;
    const std::wstring ws = platform::normalizeSeparators(QDir::toNativeSeparators(target).toStdWString());
    // Copy files first (in the background: a large Workspace takes a while), then create the project and bring back
    // its metadata (rewritten to the new location).
    auto* progress = new TaskProgressDialog(QStringLiteral("Restore"), QStringLiteral("folder"),
                                            QStringLiteral("Restoring “%1”").arg(QString::fromStdString(m.project_name)), tokens_, this);
    progress->setStep(QStringLiteral("Copying and checking the Workspace files"));
    progress->setBusy(QStringLiteral("Reading the backup…"));
    progress->show();
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    auto counts = std::make_shared<std::pair<std::atomic<std::int64_t>, std::atomic<std::int64_t>>>();  // done, total
    connect(progress, &TaskProgressDialog::canceled, this, [cancel]() { cancel->store(true); });
    QPointer<MainWindow> self(this);
    QPointer<TaskProgressDialog> pd(progress);
    QThread* t = QThread::create([self, pd, cancel, counts, m, ws]() {
        EngineProgressSink sink;
        sink.isCancelled = [cancel]() { return cancel->load(); };
        sink.onStartRunning = [counts](std::int64_t total, std::uint64_t) { counts->second = total; };
        sink.onAdvance = [counts, pd](std::int64_t c, std::int64_t f, std::int64_t sk, std::uint64_t, std::string_view item) {
            const std::int64_t done = counts->first += c + f + sk;
            const std::int64_t total = counts->second.load();
            const QString name = QString::fromUtf8(item.data(), static_cast<qsizetype>(item.size()));
            QMetaObject::invokeMethod(qApp, [pd, done, total, name]() {
                if (!pd || pd->wasCanceled()) return;
                if (!name.isEmpty()) pd->setStep(QStringLiteral("Restored %1").arg(name));
                pd->setCount(static_cast<int>(done), static_cast<int>(total), QStringLiteral("files"));
            }, Qt::QueuedConnection);
        };
        const OperationOutcome out = restoreWorkspaceFiles(m, ws, &sink);
        QMetaObject::invokeMethod(qApp, [self, pd, m, ws, out]() {
            if (pd) pd->deleteLater();
            if (self) self->finishRestore(m, ws, out);
        }, Qt::QueuedConnection);
    });
    connect(t, &QThread::finished, t, &QObject::deleteLater);
    t->start();
}

void MainWindow::finishRestore(const BackupManifest& m, const std::wstring& ws, const OperationOutcome& out) {
    if (out.cancelled && out.completed.empty()) {
        NoticeDialog::showNotice(this, QStringLiteral("Restore"), QStringLiteral("Restore cancelled. Nothing was restored."), tokens_);
        return;
    }
    std::vector<std::wstring> sources, missing;
    for (const auto& s : m.linked_sources) {
        std::error_code ec;
        (std::filesystem::is_directory(s, ec) ? sources : missing).push_back(s);
    }
    std::string err;
    const std::string name = m.project_name.empty() ? "Restored project" : m.project_name + " (restored)";
    if (!createAndActivateProject(name, ws, sources, &err)) {
        NoticeDialog::showNotice(this, QStringLiteral("Restore"), QString::fromStdString(err), tokens_);
        return;
    }
    const std::string pid = registry_.activeId();
    const std::wstring db = (std::filesystem::path(m.backup_dir) / L"metadata.db").wstring();
    QString meta_note;
    if (metadata_repo_.restoreProjectDb(pid, db, &err)) {
        MetadataPathUpdate up;
        up.kind = "workspace_reconnect";
        up.old_path = m.workspace_root;
        up.new_path = ws;
        metadata_repo_.applyPathUpdates(pid, {up});
    } else {
        meta_note = QStringLiteral("\n\nTags, notes, collections and credits couldn't be restored: %1").arg(QString::fromStdString(err));
    }
    requestAsyncProjectScan();
    QString msg = QString::fromStdString(out.message) + meta_note;
    if (!missing.empty()) {
        QStringList l;
        for (const auto& s : missing) l << QString::fromStdWString(s);
        msg += QStringLiteral("\n\nThese Source packs weren't found on this PC; reconnect them from Sources when they're available:\n") +
               l.join(QLatin1Char('\n'));
    }
    const bool clean = out.ok && meta_note.isEmpty() && m.complete;
    NoticeDialog::showNotice(this, clean ? QStringLiteral("Project restored") : QStringLiteral("Project restored, with problems"), msg, tokens_);
}

void MainWindow::updateOriginInfo() {
    inspector_->setOriginInfo({});
    const auto sel = grid_panel_->selectedAssets();
    const ProjectEntry* p = registry_.active();
    if (sel.size() != 1 || !p || sel[0].scope != ScopeKind::Workspace) return;
    const auto origin = metadata_repo_.getAssetOrigin(p->id, sel[0].path);
    if (!origin) return;
    const QString name = QString::fromStdWString(std::filesystem::path(origin->source_path).filename().wstring());
    inspector_->setOriginInfo(QStringLiteral("%1 · checking…").arg(name));
    QPointer<MainWindow> self(this);
    const std::wstring a = sel[0].path, b = origin->source_path;
    const AssetId id = sel[0].id;
    QThreadPool::globalInstance()->start([self, a, b, name, id]() {
        std::error_code ec;
        QString state;
        if (!std::filesystem::exists(b, ec)) {
            state = QStringLiteral("%1 · original no longer in its pack").arg(name);
        } else {
            const bool same_size = std::filesystem::file_size(a, ec) == std::filesystem::file_size(b, ec);
            std::string e1, e2;
            const bool same = same_size && platform::sha256FileHex(a, &e1) == platform::sha256FileHex(b, &e2);
            state = same ? QStringLiteral("%1 · unchanged since import").arg(name)
                         : QStringLiteral("%1 · edited since import (differs from the Source)").arg(name);
        }
        QMetaObject::invokeMethod(qApp, [self, state, id]() {
            if (!self) return;
            const auto now = self->grid_panel_->selectedAssetIds();
            if (now.size() == 1 && now[0] == id) self->inspector_->setOriginInfo(state);
        }, Qt::QueuedConnection);
    });
}

void MainWindow::actionReleaseAudit() {
    const ProjectEntry* p = registry_.active();
    const auto snap = asset_index_.snapshot();
    if (!p || !snap) return;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    std::vector<std::wstring> roots;
    for (const auto& s : p->sources) roots.push_back(platform::canonicalPath(s, false).value_or(s));
    const auto origins = metadata_repo_.getAssetOriginsMap(p->id);
    const auto packs = metadata_repo_.listSourcePacks(p->id);
    std::optional<EngineLink> godot;
    for (const auto& l : engine_links_.linksFor(p->id)) if (l.kind == EngineKind::Godot) godot = l;
    UsageMap usage;
    std::set<std::wstring> used_names;
    if (godot) {
        usage = buildGodotUsageMap(godot->project_root);
        for (const auto& [res, refs] : usage.by_res_path) {
            const auto slash = res.find_last_of('/');
            used_names.insert(platform::caseFold(platform::utf8ToWide(slash == std::string::npos ? res : res.substr(slash + 1))));
        }
    }
    const auto credit_overrides = metadata_repo_.getAssetCreditOverrides(p->id);
    std::vector<QStringList> rows;
    int issues = 0;
    for (const auto& a : snap->assets) {
        if (a.scope != ScopeKind::Workspace) continue;
        const bool credited = !CreditsBuilder::creditLineFor(a, roots, origins, packs, credit_overrides).empty();
        QString changed = QStringLiteral("—");
        if (auto o = origins.find(a.path_cf); o != origins.end()) {
            std::error_code ec;
            if (!std::filesystem::exists(o->second.source_path, ec)) changed = QStringLiteral("original missing");
            else if (std::filesystem::file_size(o->second.source_path, ec) != a.size_bytes) changed = QStringLiteral("edited");
            else changed = QStringLiteral("unchanged");
        } else {
            changed = QStringLiteral("unknown origin");
        }
        const QString used = !godot ? QStringLiteral("(no Godot link)")
                           : used_names.contains(platform::caseFold(a.name)) ? QStringLiteral("used")
                           : usage.dynamic_loaders.empty() ? QStringLiteral("not referenced") : QStringLiteral("unknown");
        const bool problem = !credited || a.decode_failed || changed == QStringLiteral("unknown origin") || changed == QStringLiteral("original missing");
        if (problem) ++issues;
        rows.push_back({problem ? QStringLiteral("⚠") : QStringLiteral("✓"), QString::fromStdWString(a.name), used,
                        credited ? QStringLiteral("credited") : QStringLiteral("missing credits"), changed,
                        a.decode_failed ? QStringLiteral("unreadable") : QStringLiteral("ok"), QString::fromStdWString(a.path)});
    }
    std::stable_sort(rows.begin(), rows.end(), [](const QStringList& x, const QStringList& y) { return x[0] > y[0]; });
    QApplication::restoreOverrideCursor();
    ReportDialog dlg(QStringLiteral("Release audit: %1").arg(QString::fromStdString(p->name)),
                     QStringLiteral("%1 Workspace asset(s), %2 need attention (missing credits, unknown or missing originals, unreadable files). "
                                    "Engine usage comes from the linked Godot project.").arg(rows.size()).arg(issues),
                     {QString(), QStringLiteral("Asset"), QStringLiteral("In engine"), QStringLiteral("Credits"), QStringLiteral("Since import"),
                      QStringLiteral("File"), QStringLiteral("Path")},
                     rows, tokens_, this);
    connect(&dlg, &ReportDialog::rowActivated, this, [this, rows](int r) {
        if (r >= 0 && static_cast<std::size_t>(r) < rows.size()) platform::revealInExplorer(rows[static_cast<std::size_t>(r)][6].toStdWString());
    });
    dlg.exec();
}

EngineSyncStore& MainWindow::engineSync(const std::string& pid) {
    auto& slot = sync_stores_[pid];
    if (!slot) slot = std::make_unique<EngineSyncStore>(data_dir_ + platform::nat(L"\\engine_sync\\") + platform::utf8ToWide(pid) + L".json");
    return *slot;
}

void MainWindow::runEngineSync(bool interactive, bool quiet_if_nothing) {
    if (!isPro()) { if (interactive) requirePro(ProFeature::EngineSync); return; }
    const ProjectEntry* p = registry_.active();
    if (!p || sync_running_) return;
    sync_running_ = true;
    EngineSyncStore* store = &engineSync(p->id);
    QPointer<MainWindow> self(this);
    QThreadPool::globalInstance()->start([self, store, interactive, quiet_if_nothing]() {
        std::vector<std::wstring> updated;
        std::string err;
        const int n = store->pushChanges(true, &updated, &err);
        int engine_edits = 0;
        for (const auto& st : store->status(true)) engine_edits += st.state == SyncState::EngineChanged || st.state == SyncState::BothChanged;
        QMetaObject::invokeMethod(qApp, [self, n, engine_edits, err, interactive, quiet_if_nothing]() {
            if (!self) return;
            self->sync_running_ = false;
            if (n == 0 && engine_edits == 0 && quiet_if_nothing) return;
            QString msg = n ? QStringLiteral("Synced %1 changed asset(s) into the engine.").arg(n) : QStringLiteral("Engine copies are up to date.");
            if (engine_edits) msg += QStringLiteral(" %1 file(s) were edited inside the engine and were left alone (Engines → Sync status).").arg(engine_edits);
            if (!err.empty()) msg += QStringLiteral(" ") + QString::fromStdString(err);
            self->setStatusMessage(msg);
            if (interactive && (!err.empty())) NoticeDialog::showNotice(self, QStringLiteral("Sync"), msg, self->tokens_);
        }, Qt::QueuedConnection);
    });
}

void MainWindow::showSyncStatus() {
    const ProjectEntry* p = registry_.active();
    if (!p) return;
    auto& store = engineSync(p->id);
    const auto statuses = store.status(false);
    std::vector<QStringList> rows;
    int problems = 0;
    for (const auto& st : statuses) {
        problems += st.state != SyncState::InSync;
        rows.push_back({QString::fromLatin1(syncStateLabel(st.state)), QString::fromStdWString(std::filesystem::path(st.record.source).filename().wstring()),
                        QString::fromStdWString(st.record.dest), QString::fromStdWString(st.record.source)});
    }
    ReportDialog dlg(QStringLiteral("Engine sync"),
                     QStringLiteral("%1 file(s) tracked, %2 need attention. Double-click a file edited inside the engine to bring that version back "
                                    "into PixelTrunk (your current file is saved in Version History first).").arg(rows.size()).arg(problems),
                     {QStringLiteral("State"), QStringLiteral("Asset"), QStringLiteral("Engine copy"), QStringLiteral("Original")}, rows, tokens_, this);
    connect(&dlg, &ReportDialog::rowActivated, this, [this, statuses, pid = p->id](int r) {
        if (r < 0 || static_cast<std::size_t>(r) >= statuses.size()) return;
        const auto& st = statuses[static_cast<std::size_t>(r)];
        if (st.state != SyncState::EngineChanged && st.state != SyncState::BothChanged) return;
        ConfirmationRequest creq;
        creq.kind = "pull_engine";
        creq.title = "Use the engine's version";
        creq.message = "Replace " + platform::wideToUtf8(std::filesystem::path(st.record.source).filename().wstring()) +
                       " with the copy edited inside the engine? Your current file is saved in Version History first.";
        creq.paths = {st.record.source};
        creq.undoable = false;
        creq.default_cancel = true;
        if (!ConfirmationDialog::ask(this, creq, QStringLiteral("Use engine version"), false, tokens_)) return;
        VersionStore vs(data_dir_ + platform::nat(L"\\versions\\") + platform::utf8ToWide(pid));
        vs.save(st.record.source, "before taking the engine's version");
        std::string err;
        if (!engineSync(pid).pullFromEngine(st.record.source, &err)) {
            NoticeDialog::showNotice(this, QStringLiteral("Sync"), QString::fromStdString(err), tokens_);
            return;
        }
        requestAsyncProjectScan({st.record.source});
        setStatusMessage(QStringLiteral("Took the engine's version of %1.").arg(QString::fromStdWString(std::filesystem::path(st.record.source).filename().wstring())));
    });
    dlg.exec();
}

void MainWindow::actionOnlineBackup() {
    if (!requirePro(ProFeature::OnlineBackup)) return;
    const ProjectEntry* p = registry_.active();
    if (!p) return;
    OnlineBackupDialog dlg(loadDriveAppConfigs(data_dir_), data_dir_ + platform::nat(L"\\cloud_tokens.bin"), tokens_, this);
    if (dlg.exec() != QDialog::Accepted || !dlg.chosenProvider()) return;
    const DriveProvider provider = *dlg.chosenProvider();
    const DriveAppConfig cfg = dlg.config(provider);
    auto token = std::make_shared<DriveToken>(dlg.tokenFor(provider));
    const std::wstring tokens_file = dlg.tokensFile();
    ProjectBackupOptions opts;
    opts.project_name = p->name;
    opts.project_id = p->id;
    opts.workspace_root = p->workspace;
    opts.source_roots = p->sources;
    opts.include_workspace_files = dlg.includeWorkspaceFiles();
    const std::wstring staging = data_dir_ + platform::nat(L"\\tmp\\online_backup");
    std::error_code ec;
    std::filesystem::remove_all(staging, ec);
    std::filesystem::create_directories(staging, ec);
    opts.destination_root = staging;

    const QString drive_name = QString::fromLatin1(driveProviderName(provider));
    auto* progress = new TaskProgressDialog(QStringLiteral("Online backup"), QStringLiteral("cloud"),
                                            QStringLiteral("Backing up “%1” to %2").arg(QString::fromStdString(p->name), drive_name), tokens_, this);
    progress->setStep(QStringLiteral("Preparing the backup"));
    progress->setBusy(QStringLiteral("Packing the manifest, metadata and files…"));
    progress->show();
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    connect(progress, &TaskProgressDialog::canceled, this, [cancel]() { cancel->store(true); });
    QPointer<MainWindow> self(this);
    QPointer<TaskProgressDialog> pd(progress);
    const QString remote_root = QStringLiteral("PixelTrunk Backups/") + QString::fromStdWString(safeBackupFolderName(p->name));
    QThread* t = QThread::create([self, pd, opts, cfg, token, tokens_file, provider, cancel, staging, remote_root, pid = p->id]() {
        std::string err;
        std::wstring dir;
        EngineProgressSink sink;
        sink.isCancelled = [cancel]() { return cancel->load(); };
        // 1. Same backup as "Back up to folder": manifest, metadata and (optionally) the Workspace files.
        OperationOutcome local;
        local = writeProjectBackup(opts, [self, pid](const std::wstring& db, std::string* e) {
            bool okdb = false;
            QMetaObject::invokeMethod(qApp, [self, pid, db, e, &okdb]() { if (self) okdb = self->metadata_repo_.backupProjectDb(pid, db, e); }, Qt::BlockingQueuedConnection);
            return okdb;
        }, &sink, &dir);
        bool ok = local.ok;
        if (!ok) err = local.message;
        // 2. Upload it, chunked, refreshing the sign-in as needed.
        if (ok && !cancel->load()) {
            DriveProgress prog;
            prog.cancel = cancel.get();
            prog.onProgress = [pd](std::uint64_t done, std::uint64_t total, const QString& current) {
                QMetaObject::invokeMethod(qApp, [pd, done, total, current]() {
                    if (!pd) return;
                    if (pd->wasCanceled()) return;
                    pd->setStep(QStringLiteral("Uploading %1").arg(QFileInfo(current).fileName()));
                    pd->setBytes(done, total);
                }, Qt::QueuedConnection);
            };
            ok = uploadFolder(cfg, *token, dir, remote_root, prog, &err);
            std::map<DriveProvider, DriveToken> all = loadDriveTokens(tokens_file);
            all[provider] = *token;  // keep a refreshed token
            saveDriveTokens(tokens_file, all);
        }
        std::error_code ec2;
        std::filesystem::remove_all(staging, ec2);
        QMetaObject::invokeMethod(qApp, [self, pd, ok, err, provider, remote_root, cancel]() {
            if (pd) pd->deleteLater();
            if (!self) return;
            if (ok) {
                self->setStatusMessage(QStringLiteral("Backed up to %1 › %2").arg(QString::fromLatin1(driveProviderName(provider)), remote_root));
                NoticeDialog::showNotice(self, QStringLiteral("Online backup"),
                                         QStringLiteral("The backup is in your %1, in the folder “%2”.").arg(QString::fromLatin1(driveProviderName(provider)), remote_root),
                                         self->tokens_);
            } else if (!cancel->load()) {
                NoticeDialog::showNotice(self, QStringLiteral("Online backup"), QString::fromStdString(err), self->tokens_);
            }
        }, Qt::QueuedConnection);
    });
    connect(t, &QThread::finished, t, &QObject::deleteLater);
    t->start();
}

void MainWindow::actionBrowseOnlineDrive() {
    if (!requirePro(ProFeature::OnlineBackup)) return;
    const ProjectEntry* p = registry_.active();
    if (!p) return;
    CloudBrowserDialog dlg(loadDriveAppConfigs(data_dir_), data_dir_ + platform::nat(L"\\cloud_tokens.bin"), tokens_, this);
    if (dlg.exec() != QDialog::Accepted || dlg.action() == CloudBrowserDialog::Action::None || !dlg.provider()) return;
    const DriveProvider provider = *dlg.provider();
    const DriveAppConfig cfg = dlg.config(provider);
    auto token = std::make_shared<DriveToken>(dlg.tokenFor(provider));
    const std::wstring tokens_file = data_dir_ + platform::nat(L"\\cloud_tokens.bin");
    const bool restore = dlg.action() == CloudBrowserDialog::Action::Restore;
    const std::vector<DriveEntry> entries = dlg.chosen();

    // Where the files go: the folder open in the Workspace (or its root); a restore stages in a temp folder first.
    std::wstring target;
    if (restore) {
        target = data_dir_ + platform::nat(L"\\tmp\\cloud_restore\\") + safeBackupFolderName(dlg.backupName().toStdString());
        std::error_code ec;
        std::filesystem::remove_all(target, ec);
        std::filesystem::create_directories(target, ec);
    } else {
        target = p->workspace;
        if (auto snap = asset_index_.snapshot()) {
            if (const FolderEntry* f = snap->findFolder(current_folder_id_); f && f->scope == ScopeKind::Workspace && f->available) target = f->path;
        }
    }
    const QString drive_name = QString::fromLatin1(driveProviderName(provider));
    auto* progress = new TaskProgressDialog(QStringLiteral("Online drive"), QStringLiteral("cloud"),
                                            restore ? QStringLiteral("Downloading the backup from %1").arg(drive_name)
                                                    : QStringLiteral("Downloading from %1").arg(drive_name),
                                            tokens_, this);
    progress->setStep(restore ? QStringLiteral("It's restored as soon as the download finishes")
                              : QStringLiteral("Into %1").arg(QDir::toNativeSeparators(QString::fromStdWString(target))));
    progress->setBusy(QStringLiteral("Connecting…"));
    progress->show();
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    connect(progress, &TaskProgressDialog::canceled, this, [cancel]() { cancel->store(true); });
    QPointer<MainWindow> self(this);
    QPointer<TaskProgressDialog> pd(progress);
    QThread* t = QThread::create([self, pd, cfg, token, tokens_file, provider, cancel, target, entries, restore, pid = p->id]() {
        DriveProgress prog;
        prog.cancel = cancel.get();
        prog.onProgress = [pd](std::uint64_t done, std::uint64_t total, const QString& current) {
            QMetaObject::invokeMethod(qApp, [pd, done, total, current]() {
                if (!pd) return;
                if (pd->wasCanceled()) return;
                pd->setStep(QStringLiteral("Downloading %1").arg(QFileInfo(current).fileName().remove(QStringLiteral(".pt-download"))));
                pd->setBytes(done, total);
            }, Qt::QueuedConnection);
        };
        std::vector<std::wstring> written;
        std::string err;
        const bool ok = downloadDriveEntries(cfg, *token, entries, target, prog, &written, &err);
        auto all = loadDriveTokens(tokens_file);
        all[provider] = *token;
        saveDriveTokens(tokens_file, all);
        QMetaObject::invokeMethod(qApp, [self, pd, ok, err, written, target, restore, cancel, pid]() {
            if (pd) pd->deleteLater();
            if (!self) return;
            if (!ok) {
                if (!cancel->load()) NoticeDialog::showNotice(self, QStringLiteral("Online drive"), QString::fromStdString(err), self->tokens_);
                if (!written.empty() && !restore) self->requestAsyncProjectScan(written);  // keep what did arrive
                return;
            }
            if (restore) {
                self->actionRestoreFromBackup(QString::fromStdWString(target));
                return;
            }
            self->metadata_repo_.recordRecent(pid, RecentKind::Imported, written);
            self->setStatusMessage(QStringLiteral("Downloaded %1 file(s) into %2.").arg(written.size()).arg(QString::fromStdWString(target)));
            self->requestAsyncProjectScan(written);
        }, Qt::QueuedConnection);
    });
    connect(t, &QThread::finished, t, &QObject::deleteLater);
    t->start();
}

void MainWindow::actionAddCloudSource() {
    if (!registry_.active()) return;
    CloudFolderDialog dlg(CloudFolderDialog::Purpose::AddSource, platform::detectCloudFolders(), tokens_, this);
    if (dlg.exec() != QDialog::Accepted || dlg.chosenPath().empty()) return;
    addSourceFolderAt(platform::normalizeSeparators(dlg.chosenPath()));
}

void MainWindow::actionBackupToCloud() {
    const ProjectEntry* p = registry_.active();
    if (!p) return;
    CloudFolderDialog dlg(CloudFolderDialog::Purpose::Backup, platform::detectCloudFolders(), tokens_, this);
    if (dlg.exec() != QDialog::Accepted || dlg.chosenPath().empty()) return;
    backupProjectToFolder(dlg.chosenPath(), dlg.includeWorkspaceFiles());
}

void MainWindow::backupProjectToFolder(const std::wstring& destination_root, bool include_workspace_files) {
    const ProjectEntry* p = registry_.active();
    if (!p) return;
    ProjectBackupOptions opts;
    opts.destination_root = destination_root;
    opts.project_name = p->name;
    opts.project_id = p->id;
    opts.workspace_root = p->workspace;
    opts.source_roots = p->sources;
    opts.include_workspace_files = include_workspace_files;

    OperationCoordinator::TaskSpec spec;
    spec.operation_type = "backup";
    spec.project_id = p->id;
    spec.work_fn = [this, opts](const EngineProgressSink& sink) {
        std::wstring dir;
        auto out = writeProjectBackup(
            opts,
            [this, pid = opts.project_id](const std::wstring& db, std::string* err) {
                return metadata_repo_.backupProjectDb(pid, db, err);
            },
            &sink, &dir);
        if (out.ok) out.message += " Saved to " + platform::wideToUtf8(dir);
        return out;
    };
    spec.on_complete_gui = [this](const OperationOutcome& out) {
        if (!out.ok && !out.cancelled) {
            NoticeDialog::showNotice(this, QStringLiteral("Backup"), QString::fromStdString(out.message), tokens_);
        }
        setStatusMessage(QString::fromStdString(out.message));
    };
    coordinator_.submit(std::move(spec), true);
}

void MainWindow::actionReconnectSource(const std::wstring& old_source) {
    const ProjectEntry* p = registry_.active();
    if (!p) return;
    const QString dir = QFileDialog::getExistingDirectory(this, QStringLiteral("Select New Location for Source Pack"));
    if (dir.isEmpty()) return;

    std::string err;
    auto updated = registry_.reconnectSource(
        p->id, old_source, platform::normalizeSeparators(dir.toStdWString()), &err);
    if (!updated.has_value()) {
        NoticeDialog::showNotice(this, QStringLiteral("Reconnect Source"), QString::fromStdString(err), tokens_);
        return;
    }
    MetadataPathUpdate upd;
    upd.kind = "source_reconnect";
    upd.old_path = old_source;
    upd.new_path = *updated;
    upd.is_dir = true;
    metadata_repo_.applyPathUpdates(p->id, {upd});
    requestAsyncProjectScan();
    setStatusMessage(QStringLiteral("Reconnected Source folder and updated metadata paths."));
}

void MainWindow::actionRenameWorkspace() {
    if (coordinator_.isBusy()) {
        setStatusMessage(QStringLiteral("Wait for the active filesystem operation to finish before renaming the Workspace."));
        return;
    }
    const ProjectEntry* p = registry_.active();
    if (!p) return;

    const std::wstring old_ws = p->workspace;
    const std::string pid = p->id;

    {
        auto journal = openActiveJournal();
        if (!journal) {
            NoticeDialog::showNotice(
                this,
                QStringLiteral("Workspace Unavailable"),
                QStringLiteral("The registered Workspace folder is currently unavailable. Reconnect it first."),
                tokens_);
            return;
        }
        if (!ensureRecoveryClearInteractive(*journal)) return;
    }

    const std::filesystem::path old_fs(old_ws);
    const std::wstring current_leaf = old_fs.filename().wstring();
    bool ok = false;
    PromptSpec spec;
    spec.title = QStringLiteral("Rename Workspace");
    spec.headline = QStringLiteral("Rename the Workspace folder");
    spec.hint = QStringLiteral("The folder is renamed on disk; everything inside, and your tags and notes, stay as they are.");
    spec.initial = QString::fromStdWString(current_leaf);
    spec.ok_text = QStringLiteral("Rename");
    spec.icon = QStringLiteral("workspace");
    const QString input = PromptDialog::ask(this, spec, &ok);
    if (!ok) return;
    const std::wstring new_leaf = input.trimmed().toStdWString();
    if (new_leaf.empty() || new_leaf == current_leaf) return;

    std::string val_err;
    if (!platform::validateWindowsLeafName(new_leaf, &val_err)) {
        NoticeDialog::showNotice(this, QStringLiteral("Invalid Workspace Name"), QString::fromStdString(val_err), tokens_);
        return;
    }

    const std::filesystem::path parent_fs = old_fs.parent_path();
    if (parent_fs.empty() || parent_fs == old_fs) {
        NoticeDialog::showNotice(
            this, QStringLiteral("Rename Workspace"), QStringLiteral("Cannot rename a filesystem root drive."), tokens_);
        return;
    }

    const std::wstring proposed_new_ws = platform::normalizeSeparators((parent_fs / std::filesystem::path(new_leaf)).wstring());
    if (!registry_.validateWorkspaceCandidate(proposed_new_ws, pid, false, &val_err).has_value()) {
        NoticeDialog::showNotice(this, QStringLiteral("Rename Workspace"), QString::fromStdString(val_err), tokens_);
        return;
    }

    const ProjectEntry snapshot = *registry_.active();

    // Release watchers and workspace lock before renaming the root directory on disk
    watcher_.suppress();
    watcher_.setWatchRoots({});
    workspace_lock_.release();

    const auto rename_out = FilesystemEngine::renameWorkspaceRoot(old_ws, new_leaf);
    if (!rename_out.ok || rename_out.completed.empty()) {
        std::string lock_err;
        workspace_lock_.acquire(old_ws, &lock_err);
        watcher_.resume(false);
        syncWatcherRoots();
        NoticeDialog::showNotice(
            this, QStringLiteral("Rename Workspace Failed"), QString::fromStdString(rename_out.message), tokens_);
        return;
    }

    const std::wstring actual_new_ws = rename_out.completed[0].target;
    std::string reg_err;
    auto updated = registry_.reconnectWorkspace(pid, actual_new_ws, &reg_err);
    if (!updated.has_value()) {
        // Roll back disk rename so the project never points to an invalid location
        FilesystemEngine::renameWorkspaceRoot(actual_new_ws, current_leaf);
        std::string lock_err;
        workspace_lock_.acquire(old_ws, &lock_err);
        watcher_.resume(false);
        syncWatcherRoots();
        NoticeDialog::showNotice(
            this, QStringLiteral("Rename Workspace Failed"), QString::fromStdString(reg_err), tokens_);
        return;
    }

    MetadataPathUpdate upd;
    upd.kind = "workspace_rename";
    upd.old_path = old_ws;
    upd.new_path = *updated;
    upd.is_dir = true;
    std::string meta_err;
    if (!metadata_repo_.applyPathUpdates(pid, {upd}, &meta_err)) {
        // PT-AUD-005: the metadata rekey is transactional (nothing changed). Restore registry, then disk.
        std::string snap_err;
        const bool reg_back = registry_.restoreWorkspaceSnapshot(snapshot, &snap_err);
        const auto back_out = FilesystemEngine::renameWorkspaceRoot(actual_new_ws, current_leaf);
        const bool disk_back = back_out.ok;
        std::string lock_err;
        workspace_lock_.acquire(disk_back ? old_ws : actual_new_ws, &lock_err);
        watcher_.resume(false);
        syncWatcherRoots();
        QString msg = QStringLiteral("Workspace metadata (Favorites, Tags, Collections) could not be updated: %1\n\n")
                          .arg(QString::fromStdString(meta_err));
        if (reg_back && disk_back) {
            msg += QStringLiteral("The Workspace rename was fully rolled back. Nothing was changed.");
        } else {
            msg += QStringLiteral(
                       "Automatic rollback was incomplete. The Workspace folder is now at:\n%1\n"
                       "Use \"Reconnect Workspace\" to point the project at it; your metadata is still stored for the previous path "
                       "and will be migrated on reconnect.")
                       .arg(QString::fromStdWString(disk_back ? old_ws : actual_new_ws));
        }
        NoticeDialog::showNotice(this, QStringLiteral("Rename Workspace Failed"), msg, tokens_);
        if (reg_back) refreshCurrentProjectSync();
        return;
    }

    // PT-AUD-005: stale Undo / pending Cut entries refer to the previous root; invalidate them.
    undo_manager_.clearProject(pid);
    if (cut_manager_.hasAnyCut()) {
        cut_manager_.clear();
        publishClipboardPaths({});
    }

    std::string lock_err;
    if (!workspace_lock_.acquire(*updated, &lock_err)) {
        setStatusMessage(QStringLiteral("Workspace renamed, but the mutation lock could not be re-acquired: %1")
                             .arg(QString::fromStdString(lock_err)));
    }
    watcher_.resume(false);
    syncWatcherRoots();
    current_folder_id_ = kInvalidFolderId;
    refreshCurrentProjectSync();
    setStatusMessage(QString::fromStdString(rename_out.message));
}

void MainWindow::actionReconnectWorkspace() {
    if (coordinator_.isBusy()) {
        setStatusMessage(QStringLiteral("Wait for the active filesystem operation to finish before reconnecting the Workspace."));
        return;
    }
    const ProjectEntry* p = registry_.active();
    if (!p) return;

    const std::wstring old_ws = p->workspace;
    const std::string pid = p->id;
    std::wstring chosen_dir;

    if (p->workspace_identity.has_value()) {
        if (const auto suggested = ProjectRegistry::findSuggestedWorkspaceByIdentity(old_ws, *p->workspace_identity)) {
            if (!platform::equalsOrdinalIgnoreCase(*suggested, old_ws)) {
                QMessageBox box(this);
                box.setIcon(QMessageBox::Question);
                box.setWindowTitle(QStringLiteral("Verified Workspace Match Found"));
                box.setText(QStringLiteral(
                                "The registered Workspace folder was not found at its previous location, "
                                "but a folder with the exact same filesystem identity was found at:\n\n%1\n\n"
                                "Reconnect this project's Workspace to this folder?")
                                .arg(QString::fromStdWString(*suggested)));
                QPushButton* btn_use = box.addButton(QStringLiteral("Reconnect to Suggested"), QMessageBox::AcceptRole);
                QPushButton* btn_browse = box.addButton(QStringLiteral("Browse Manually..."), QMessageBox::ActionRole);
                QPushButton* btn_cancel = box.addButton(QStringLiteral("Cancel"), QMessageBox::RejectRole);
                box.setDefaultButton(btn_use);
                box.exec();
                if (box.clickedButton() == btn_cancel) {
                    return;
                }
                if (box.clickedButton() == btn_use) {
                    chosen_dir = *suggested;
                }
                (void)btn_browse;
            }
        }
    }

    if (chosen_dir.empty()) {
        const QString dir = QFileDialog::getExistingDirectory(
            this, QStringLiteral("Select New Location for Workspace Folder"));
        if (dir.isEmpty()) return;
        chosen_dir = platform::normalizeSeparators(dir.toStdWString());
    }

    const ProjectEntry snapshot = *registry_.active();
    std::string err;
    auto updated = registry_.reconnectWorkspace(pid, chosen_dir, &err);
    if (!updated.has_value()) {
        NoticeDialog::showNotice(this, QStringLiteral("Reconnect Workspace"), QString::fromStdString(err), tokens_);
        return;
    }

    MetadataPathUpdate upd;
    upd.kind = "workspace_reconnect";
    upd.old_path = old_ws;
    upd.new_path = *updated;
    upd.is_dir = true;
    std::string meta_err;
    if (!metadata_repo_.applyPathUpdates(pid, {upd}, &meta_err)) {
        // PT-AUD-005: rekey is transactional; revert the registry so registry and metadata stay consistent.
        std::string snap_err;
        const bool reg_back = registry_.restoreWorkspaceSnapshot(snapshot, &snap_err);
        QString msg = QStringLiteral("Workspace metadata (Favorites, Tags, Collections) could not be updated: %1\n\n").arg(QString::fromStdString(meta_err));
        msg += reg_back ? QStringLiteral("The reconnect was cancelled and the project was left unchanged.")
                        : QStringLiteral("The project registry could not be restored automatically (%1). Reconnect the Workspace again to retry.")
                              .arg(QString::fromStdString(snap_err));
        NoticeDialog::showNotice(this, QStringLiteral("Reconnect Workspace Failed"), msg, tokens_);
        return;
    }

    // PT-AUD-005: invalidate stale Undo / pending Cut state tied to the previous root.
    undo_manager_.clearProject(pid);
    if (cut_manager_.hasAnyCut()) {
        cut_manager_.clear();
        publishClipboardPaths({});
    }

    watcher_.suppress();
    workspace_lock_.release();
    std::string lock_err;
    if (!workspace_lock_.acquire(*updated, &lock_err)) {
        setStatusMessage(QStringLiteral("Reconnected, but the mutation lock could not be re-acquired: %1").arg(QString::fromStdString(lock_err)));
    }
    watcher_.resume(false);
    syncWatcherRoots();
    current_folder_id_ = kInvalidFolderId;
    requestAsyncProjectScan();
    setStatusMessage(QStringLiteral("Reconnected Workspace folder and updated metadata paths."));
}

void MainWindow::actionRemoveSourceReference(const std::wstring& source_path) {
    const ProjectEntry* p = registry_.active();
    if (!p) return;
    ConfirmationRequest req;
    req.kind = "remove_source";
    req.title = "Remove Source Reference";
    req.message = "Unlink this Source folder from the project? Original files on disk will not be touched.";
    req.paths = {source_path};
    req.undoable = false;
    req.default_cancel = true;
    if (!ConfirmationDialog::ask(this, req, QStringLiteral("Remove Source"), false, tokens_)) return;

    std::string err;
    if (!registry_.removeSource(p->id, source_path, &err)) {
        NoticeDialog::showNotice(this, QStringLiteral("Remove Source"), QString::fromStdString(err), tokens_);
        return;
    }
    current_folder_id_ = kInvalidFolderId;
    requestAsyncProjectScan();
    setStatusMessage(QStringLiteral("Removed Source folder reference."));
}

// ---------------------------------------------------------------------------
// File & Folder Actions
// ---------------------------------------------------------------------------
void MainWindow::actionNewFolder(FolderId explicit_parent_id) {
    const auto ctx = currentRootsContext();
    if (!ctx.has_value()) return;

    const auto snap = asset_index_.snapshot();
    if (!snap) return;

    FolderId parent_id = explicit_parent_id;
    if (parent_id == kInvalidFolderId) {
        if (!all_assets_mode_ && current_folder_id_ != kInvalidFolderId) {
            parent_id = current_folder_id_;
        } else {
            parent_id = snap->workspace_root_id;
        }
    }
    const FolderEntry* pf = snap->findFolder(parent_id);
    if (!pf) {
        NoticeDialog::showNotice(
            this, QStringLiteral("New Folder"), QStringLiteral("Select a destination folder first."), tokens_);
        return;
    }
    if (!pf->available) {
        NoticeDialog::showNotice(
            this,
            QStringLiteral("Folder Unavailable"),
            QStringLiteral("The selected root folder is unavailable on disk:\n%1\n\nUse 'Reconnect Workspace...' or 'Reconnect Source Folder...' in the sidebar to locate it.")
                .arg(QString::fromStdWString(pf->path)),
            tokens_);
        return;
    }

    bool ok = false;
    PromptSpec spec;
    spec.title = QStringLiteral("New folder");
    spec.headline = QStringLiteral("Name the new folder");
    spec.hint = QStringLiteral("Created inside %1.").arg(QString::fromStdWString(pf->name));
    spec.placeholder = QStringLiteral("e.g. Enemies");
    spec.ok_text = QStringLiteral("Create");
    spec.icon = QStringLiteral("new_folder");
    const QString name = PromptDialog::ask(this, spec, &ok);
    if (!ok || name.trimmed().isEmpty()) return;

    watcher_.suppress();
    FileIdentity fid;
    const auto out = FilesystemEngine::createNewFolder(pf->path, name.trimmed().toStdWString(), *ctx, &fid);
    watcher_.resume(false);

    if (!out.ok) {
        NoticeDialog::showNotice(this, QStringLiteral("New Folder"), QString::fromStdString(out.message), tokens_);
        return;
    }
    undo_manager_.recordNewFolder(ctx->project_id, out.completed[0].target, fid);
    refreshCurrentProjectSync();
    if (const auto s2 = asset_index_.snapshot()) {
        if (const auto* created = s2->findFolderByPath(out.completed[0].target)) {
            active_scope_ = created->scope;
            sidebar_->setScopeMode(active_scope_);
            all_assets_mode_ = false;
            virtual_view_ = {};
            current_folder_id_ = created->id;
            syncAllPresentations();
        }
    }
    setStatusMessage(QString::fromStdString(out.message));
}

void MainWindow::actionRenameSelectedAsset() {
    const auto selected = grid_panel_->selectedAssets();
    if (selected.size() != 1) return;
    const auto ctx = currentRootsContext();
    auto journal = openActiveJournal();
    if (!ctx.has_value() || !journal) return;
    if (!ensureRecoveryClearInteractive(*journal)) return;

    RenameFilenameDialog dlg(selected[0].name, selected[0].scope, tokens_, this);
    if (dlg.exec() != QDialog::Accepted) return;
    const std::wstring new_leaf = dlg.finalFilename();

    watcher_.suppress();
    std::vector<UndoableRenameOrMoveItem> uitems;
    const auto out = FilesystemEngine::executeSingleFileRename(
        selected[0].path, new_leaf, *ctx, *journal, &uitems);
    watcher_.resume(false);

    if (out.requires_recovery_review) {
        ensureRecoveryClearInteractive(*journal);
        return;
    }
    if (!out.ok) {
        NoticeDialog::showNotice(this, QStringLiteral("Rename Failed"), QString::fromStdString(out.message), tokens_);
        return;
    }
    if (!out.completed.empty()) {
        undo_manager_.recordRename(ctx->project_id, std::move(uitems));
        metadata_repo_.applyPathUpdates(ctx->project_id, out.metadata_updates);
        requestAsyncProjectScan({out.completed[0].target});
    }
    setStatusMessage(QString::fromStdString(out.message));
}

void MainWindow::actionBatchRenameSelected() {
    const auto selected = grid_panel_->selectedAssets();
    if (selected.size() < 2) return;
    const auto ctx = currentRootsContext();
    auto journal = openActiveJournal();
    if (!ctx.has_value() || !journal) return;
    if (!ensureRecoveryClearInteractive(*journal)) return;

    std::vector<std::wstring> paths;
    paths.reserve(selected.size());
    for (const auto& a : selected) paths.push_back(a.path);

    std::vector<RenameTokenValues> info;
    info.reserve(selected.size());
    for (const auto& a : selected) {
        RenameTokenValues tv;
        tv.width = a.width;
        tv.height = a.height;
        tv.mtime_100ns = a.mtime_100ns;
        info.push_back(tv);
    }
    BatchRenameDialog dlg(paths, *ctx, tokens_, this, std::move(info));
    if (dlg.exec() != QDialog::Accepted) return;
    const auto plan = dlg.validatedPlan();
    if (plan.empty()) return;

    OperationCoordinator::TaskSpec spec;
    spec.operation_type = "batch_rename";
    spec.project_id = ctx->project_id;
    spec.initial_total_files = static_cast<std::int64_t>(plan.size());
    spec.work_fn = [this, plan, ctx = *ctx](const EngineProgressSink& sink) {
        auto j = DurableRecoveryJournal::forWorkspace(ctx.workspace_root, ctx.project_id);
        std::vector<UndoableRenameOrMoveItem> uitems;
        auto out = FilesystemEngine::executeBatchRename(plan, ctx, *j, &uitems, &sink);
        if (out.ok && !uitems.empty()) {
            undo_manager_.recordRename(ctx.project_id, std::move(uitems));
            metadata_repo_.applyPathUpdates(ctx.project_id, out.metadata_updates);
        }
        return out;
    };
    spec.on_complete_gui = [this](const OperationOutcome& out) {
        if (out.requires_recovery_review) {
            if (auto j = openActiveJournal()) ensureRecoveryClearInteractive(*j);
        } else if (!out.ok) {
            NoticeDialog::showNotice(
                this, QStringLiteral("Batch Rename"), QString::fromStdString(out.message), tokens_);
        }
        std::vector<std::wstring> sel;
        sel.reserve(out.completed.size());
        for (const auto& c : out.completed) sel.push_back(c.target);
        requestAsyncProjectScan(sel);
        setStatusMessage(QString::fromStdString(out.message));
    };
    coordinator_.submit(std::move(spec), true);
}

void MainWindow::actionCopySelected() {
    const auto selected = grid_panel_->selectedAssets();
    if (selected.empty()) return;
    cut_manager_.clear();
    grid_model_->setPendingCutPathsCaseFolded({});

    std::vector<std::wstring> paths;
    paths.reserve(selected.size());
    for (const auto& a : selected) paths.push_back(a.path);
    publishClipboardPaths(paths);
    setStatusMessage(QStringLiteral("Copied %1 asset(s) to clipboard.").arg(paths.size()));
}

void MainWindow::actionCutSelected() {
    // Lightweight O(N) FileIdentity capture (< 10 ms for 1,000 files; zero SHA-256 read on Ctrl+X!)
    const auto selected = grid_panel_->selectedAssets();
    if (selected.empty()) return;
    const auto ctx = currentRootsContext();
    if (!ctx.has_value()) return;

    std::vector<std::wstring> paths;
    paths.reserve(selected.size());
    for (const auto& a : selected) paths.push_back(a.path);

    std::string err;
    if (!cut_manager_.beginFileCut(paths, *ctx, &err)) {
        NoticeDialog::showNotice(this, QStringLiteral("Cut Assets"), QString::fromStdString(err), tokens_);
        return;
    }

    std::vector<std::wstring> canon_paths;
    canon_paths.reserve(cut_manager_.files().size());
    for (const auto& e : cut_manager_.files()) canon_paths.push_back(e.path);
    publishClipboardPaths(canon_paths, cut_manager_.token());

    grid_model_->setPendingCutPathsCaseFolded(cut_manager_.pendingCutPathsCaseFolded());
    setStatusMessage(QStringLiteral("Cut %1 asset(s) — select destination folder and press Ctrl+V.").arg(canon_paths.size()));
}

void MainWindow::actionCancelCut() {
    if (!cut_manager_.hasAnyCut()) return;
    std::vector<std::wstring> downgrade_paths;
    for (const auto& f : cut_manager_.files()) downgrade_paths.push_back(f.path);
    cut_manager_.clear();
    if (!downgrade_paths.empty()) {
        publishClipboardPaths(downgrade_paths);
    }
    syncAllPresentations(grid_panel_->selectedAssetIds());
    setStatusMessage(QStringLiteral("Cancelled pending cut."));
}

void MainWindow::actionCutFolder(FolderId folder_id) {
    const auto ctx = currentRootsContext();
    const auto snap = asset_index_.snapshot();
    if (!ctx.has_value() || !snap) return;
    const FolderEntry* f = snap->findFolder(folder_id);
    if (!f) return;

    std::string err;
    if (!cut_manager_.beginFolderCut(f->path, *ctx, &err)) {
        NoticeDialog::showNotice(this, QStringLiteral("Cut Folder"), QString::fromStdString(err), tokens_);
        return;
    }
    publishClipboardPaths({cut_manager_.folderCut()->path}, cut_manager_.token());
    syncAllPresentations(grid_panel_->selectedAssetIds());
    setStatusMessage(QStringLiteral("Cut folder '%1' — right-click destination folder and choose Paste Here.")
                         .arg(QString::fromStdWString(f->name)));
}

void MainWindow::actionPaste(FolderId explicit_dest_id) {
    const auto ctx = currentRootsContext();
    const auto snap = asset_index_.snapshot();
    if (!ctx.has_value() || !snap) return;

    const auto target_fid = resolveTargetFolderId(explicit_dest_id);
    if (!target_fid.has_value()) {
        NoticeDialog::showNotice(
            this,
            QStringLiteral("Select Destination Folder"),
            QStringLiteral("Switch from All Assets to a specific Workspace or Source folder before pasting."),
            tokens_);
        return;
    }
    const FolderEntry* dest_folder = snap->findFolder(*target_fid);
    if (!dest_folder) return;

    std::vector<std::wstring> clip_paths;
    std::string clip_token;
    clipboardHasLocalUrls(&clip_paths, &clip_token);

    // Case 1: Authorized Pending Folder Move
    if (cut_manager_.hasFolderCut() && cut_manager_.matchesFolderClipboard(clip_token, clip_paths)) {
        auto j = openActiveJournal();
        if (!j || !ensureRecoveryClearInteractive(*j)) return;

        const PendingFolderCut fcut = *cut_manager_.folderCut();
        watcher_.suppress();
        const auto out = FilesystemEngine::moveSubfolder(fcut, dest_folder->path, *ctx, *j);
        watcher_.resume(false);

        if (!out.ok) {
            NoticeDialog::showNotice(this, QStringLiteral("Move Folder"), QString::fromStdString(out.message), tokens_);
            return;
        }
        if (!out.completed.empty()) {
            undo_manager_.recordFolderMove(ctx->project_id, fcut.path, out.completed[0].target, fcut.tree);
            metadata_repo_.applyPathUpdates(ctx->project_id, out.metadata_updates);
            cut_manager_.clear();
            publishClipboardPaths({});
            requestAsyncProjectScan();
        }
        setStatusMessage(QString::fromStdString(out.message));
        return;
    }

    // Case 2: Authorized Pending File Move
    if (cut_manager_.hasFileCut() && cut_manager_.matchesFileClipboard(clip_token, clip_paths)) {
        auto j = openActiveJournal();
        if (!j || !ensureRecoveryClearInteractive(*j)) return;

        const auto entries = cut_manager_.files();
        const std::wstring dest_path = dest_folder->path;

        OperationCoordinator::TaskSpec spec;
        spec.operation_type = "move";
        spec.project_id = ctx->project_id;
        spec.initial_total_files = static_cast<std::int64_t>(entries.size());
        spec.work_fn = [this, entries, dest_path, ctx = *ctx](const EngineProgressSink& sink) {
            auto worker_j = DurableRecoveryJournal::forWorkspace(ctx.workspace_root, ctx.project_id);
            std::vector<UndoableRenameOrMoveItem> uitems;
            auto collision_cb = [this](const std::wstring& ddir, const auto& cols) {
                return coordinator_.invokeBlockingOnGui([this, &ddir, &cols]() {
                    return promptCollisionChoice(this, ddir, cols);
                });
            };
            auto out = FilesystemEngine::executeMoveFiles(
                entries, dest_path, ctx, *worker_j, collision_cb, &uitems, &sink);
            if (!uitems.empty()) {
                undo_manager_.recordMove(ctx.project_id, std::move(uitems));
                metadata_repo_.applyPathUpdates(ctx.project_id, out.metadata_updates);
            }
            return out;
        };
        spec.on_complete_gui = [this](const OperationOutcome& out) {
            if (out.cancelled) {
                setStatusMessage(QString::fromStdString(out.message));
                return;
            }
            std::vector<std::wstring> done_sources;
            std::vector<std::wstring> new_targets;
            for (const auto& c : out.completed) {
                done_sources.push_back(c.source);
                new_targets.push_back(c.target);
            }
            for (const auto& s : out.skipped) done_sources.push_back(s);
            cut_manager_.markCompletedSources(done_sources);
            if (!cut_manager_.hasFileCut()) {
                publishClipboardPaths({});
            } else {
                std::vector<std::wstring> rem;
                for (const auto& f : cut_manager_.files()) rem.push_back(f.path);
                publishClipboardPaths(rem, cut_manager_.token());
            }
            if (out.requires_recovery_review) {
                if (auto j = openActiveJournal()) ensureRecoveryClearInteractive(*j);
            } else if (!out.ok && !out.failed.empty()) {
                NoticeDialog::showNotice(this, QStringLiteral("Move Files"), QString::fromStdString(out.message), tokens_);
            }
            requestAsyncProjectScan(new_targets);
            setStatusMessage(QString::fromStdString(out.message));
        };
        coordinator_.submit(std::move(spec), true);
        return;
    }

    // Case 3: Copy / External Paste (copy clipboard persists across repeated pastes!)
    if (clip_paths.empty()) return;
    actionDropExternalFiles(*target_fid, clip_paths);
}

void MainWindow::actionDropExternalFiles(FolderId explicit_dest_id, const std::vector<std::wstring>& local_paths) {
    if (local_paths.empty()) return;
    const auto ctx = currentRootsContext();
    const auto snap = asset_index_.snapshot();
    if (!ctx.has_value() || !snap) return;

    const auto target_fid = resolveTargetFolderId(explicit_dest_id);
    if (!target_fid.has_value()) {
        NoticeDialog::showNotice(
            this,
            QStringLiteral("Import Destination Required"),
            QStringLiteral("Open a Workspace or Source folder (or drop directly onto a folder in Explorer) to import assets."),
            tokens_);
        return;
    }
    const FolderEntry* dest_folder = snap->findFolder(*target_fid);
    if (!dest_folder) return;

    // Cross-project Workspace copy confirmation check
    for (const auto& other_proj : registry_.projects()) {
        if (other_proj.id == ctx->project_id) continue;
        for (const auto& lp : local_paths) {
            if (platform::pathsOverlap(lp, other_proj.workspace)) {
                ConfirmationRequest creq;
                creq.kind = "project_copy";
                creq.title = "Copy Between Projects";
                creq.message = "Copy selected item(s) from project '" + other_proj.name + "' into '" +
                               snap->project_name + "'?";
                creq.paths = local_paths;
                creq.destination = dest_folder->path;
                creq.undoable = true;
                creq.default_cancel = true;
                if (!ConfirmationDialog::ask(this, creq, QStringLiteral("Copy Assets"), false, tokens_)) {
                    return;
                }
                break;
            }
        }
    }

    std::string err;
    auto plan = FilesystemEngine::planCopyOrImport(local_paths, dest_folder->path, *ctx, &err);
    if (!plan.has_value()) {
        NoticeDialog::showNotice(this, QStringLiteral("Copy / Import"), QString::fromStdString(err), tokens_);
        return;
    }

    // Refuse up front when the files cannot fit, instead of failing halfway through the copy.
    {
        std::error_code sec;
        const auto sp = std::filesystem::space(plan->destination_dir, sec);
        if (!sec && plan->total_bytes > sp.available) {
            const QLocale loc;
            NoticeDialog::showNotice(this, QStringLiteral("Not enough space"),
                QStringLiteral("These files need %1, but the drive with '%2' only has %3 free.\n\nFree up some space or choose "
                               "another folder. Nothing was copied.")
                    .arg(loc.formattedDataSize(static_cast<qint64>(plan->total_bytes), 1, QLocale::DataSizeTraditionalFormat),
                         QString::fromStdWString(std::filesystem::path(plan->destination_dir).filename().wstring()),
                         loc.formattedDataSize(static_cast<qint64>(sp.available), 1, QLocale::DataSizeTraditionalFormat)),
                tokens_);
            return;
        }
    }
    CollisionChoice policy = CollisionChoice::RenameCopy;
    // B5: show what will happen (new files, clashes, size, free space) before anything is copied.
    if (plan->eligible_sources.size() > 1 || !plan->collisions.empty() || !plan->pre_errors.empty()) {
        ImportSummary sum;
        sum.conflicts = static_cast<int>(plan->collisions.size());
        sum.new_files = static_cast<int>(plan->eligible_sources.size()) - sum.conflicts;
        sum.skipped = static_cast<int>(plan->pre_errors.size());
        sum.bytes = plan->total_bytes;
        sum.conflict_pairs = plan->collisions;
        sum.destination = QString::fromStdWString(std::filesystem::path(plan->destination_dir).filename().wstring());
        std::error_code sec;
        sum.free_bytes = std::filesystem::space(plan->destination_dir, sec).available;
        for (std::size_t i = 0; i < std::min<std::size_t>(5, plan->pre_errors.size()); ++i) {
            sum.problems.push_back(platform::wideToUtf8(std::filesystem::path(plan->pre_errors[i].path).filename().wstring()) + ": " +
                                   plan->pre_errors[i].error);
        }
        ImportSummaryDialog dlg(sum, tokens_, this);
        dlg.exec();
        if (dlg.choice() == ImportSummaryDialog::Choice::Cancel) {
            setStatusMessage(QStringLiteral("Copy cancelled — destination unchanged."));
            return;
        }
        policy = dlg.choice() == ImportSummaryDialog::Choice::SkipExisting ? CollisionChoice::SkipExisting : CollisionChoice::RenameCopy;
    }

    OperationCoordinator::TaskSpec spec;
    spec.operation_type = "copy";
    spec.project_id = ctx->project_id;
    spec.initial_total_files = static_cast<std::int64_t>(plan->eligible_sources.size());
    spec.initial_total_bytes = plan->total_bytes;
    spec.work_fn = [this, cplan = std::move(*plan), policy, pid = ctx->project_id](const EngineProgressSink& sink) {
        std::vector<UndoableCopyItem> uitems;
        auto out = FilesystemEngine::executeCopyPlan(cplan, policy, &uitems, &sink);
        if (!uitems.empty()) {
            undo_manager_.recordCopy(pid, std::move(uitems));
        }
        return out;
    };
    spec.on_complete_gui = [this, pid = ctx->project_id](const OperationOutcome& out) {
        if (!out.ok && !out.cancelled) {
            NoticeDialog::showNotice(this, QStringLiteral("Copy / Import"), QString::fromStdString(out.message), tokens_);
        }
        std::vector<std::wstring> created;
        for (const auto& c : out.completed) created.push_back(c.target);
        // Provenance (B2): remember where every imported file came from, so credits and "Show Original"
        // keep working after the Workspace copy is renamed or moved.
        std::vector<AssetOrigin> origins;
        for (const auto& c : out.completed) {
            if (c.is_dir || c.source.empty() || c.target.empty()) continue;
            AssetOrigin o;
            o.asset_path = c.target;
            o.source_path = c.source;
            o.source_root = sourceRootOf(platform::canonicalPath(c.source, false).value_or(c.source));
            origins.push_back(std::move(o));
        }
        metadata_repo_.recordAssetOrigins(pid, origins);
        {
            std::vector<std::wstring> imported;
            for (const auto& c : out.completed) {
                if (!c.is_dir && !c.target.empty()) imported.push_back(c.target);
            }
            metadata_repo_.recordRecent(pid, RecentKind::Imported, imported);
        }
        requestAsyncProjectScan(created);
        setStatusMessage(QString::fromStdString(out.message));
    };
    coordinator_.submit(std::move(spec), true);
}

void MainWindow::actionDeleteSelected() {
    const auto selected = grid_panel_->selectedAssets();
    if (selected.empty()) return;
    const auto ctx = currentRootsContext();
    if (!ctx.has_value()) return;

    std::vector<std::wstring> paths;
    paths.reserve(selected.size());
    bool any_source = false;
    for (const auto& a : selected) {
        paths.push_back(a.path);
        if (a.scope == ScopeKind::Source) any_source = true;
    }

    // Single confirmation prompt per path (fixes RC6.2 Bug B6 double confirmation!)
    if (any_source) {
        ConfirmationRequest req;
        req.kind = "recycle_source";
        req.title = "Move Assets to Recycle Bin";
        req.message = "Move " + std::to_string(paths.size()) +
                      " selected asset(s) (including Source files) to the Windows Recycle Bin?";
        req.paths = paths;
        req.undoable = false;
        req.default_cancel = true;
        if (!ConfirmationDialog::ask(this, req, QStringLiteral("Move to Recycle Bin"), true, tokens_)) {
            return;
        }

        OperationCoordinator::TaskSpec spec;
        spec.operation_type = "recycle";
        spec.project_id = ctx->project_id;
        spec.initial_total_files = static_cast<std::int64_t>(paths.size());
        spec.work_fn = [paths, ctx = *ctx, trash = custom_trash_fn_](const EngineProgressSink& sink) {
            return FilesystemEngine::recycleFiles(paths, ctx, trash, &sink);
        };
        spec.on_complete_gui = [this](const OperationOutcome& out) {
            if (!out.ok) {
                NoticeDialog::showNotice(this, QStringLiteral("Recycle Bin"), QString::fromStdString(out.message), tokens_);
            }
            requestAsyncProjectScan();
            setStatusMessage(QString::fromStdString(out.message));
        };
        coordinator_.submit(std::move(spec), true);
        return;
    }

    const WorkspaceDeleteMode mode = promptWorkspaceDeleteMode(this, paths.size(), false);
    if (mode == WorkspaceDeleteMode::Cancel) return;

    if (mode == WorkspaceDeleteMode::ManagedDelete) {
        auto j = openActiveJournal();
        if (!j || !ensureRecoveryClearInteractive(*j)) return;

        OperationCoordinator::TaskSpec spec;
        spec.operation_type = "managed_delete";
        spec.project_id = ctx->project_id;
        spec.initial_total_files = static_cast<std::int64_t>(paths.size());
        spec.work_fn = [this, paths, ctx = *ctx](const EngineProgressSink& sink) {
            auto wj = DurableRecoveryJournal::forWorkspace(ctx.workspace_root, ctx.project_id);
            std::vector<std::string> bids;
            auto out = FilesystemEngine::managedDeleteFiles(paths, ctx, *wj, &bids, &sink);
            if (!bids.empty()) {
                undo_manager_.recordManagedDelete(ctx.project_id, std::move(bids));
            }
            return out;
        };
        spec.on_complete_gui = [this](const OperationOutcome& out) {
            if (!out.ok) {
                NoticeDialog::showNotice(this, QStringLiteral("Delete"), QString::fromStdString(out.message), tokens_);
            }
            requestAsyncProjectScan();
            setStatusMessage(QString::fromStdString(out.message));
        };
        coordinator_.submit(std::move(spec), true);
    } else {
        OperationCoordinator::TaskSpec spec;
        spec.operation_type = "recycle";
        spec.project_id = ctx->project_id;
        spec.initial_total_files = static_cast<std::int64_t>(paths.size());
        spec.work_fn = [paths, ctx = *ctx, trash = custom_trash_fn_](const EngineProgressSink& sink) {
            return FilesystemEngine::recycleFiles(paths, ctx, trash, &sink);
        };
        spec.on_complete_gui = [this](const OperationOutcome& out) {
            if (!out.ok) {
                NoticeDialog::showNotice(this, QStringLiteral("Recycle Bin"), QString::fromStdString(out.message), tokens_);
            }
            requestAsyncProjectScan();
            setStatusMessage(QString::fromStdString(out.message));
        };
        coordinator_.submit(std::move(spec), true);
    }
}

void MainWindow::actionRenameFolder(FolderId folder_id) {
    const auto ctx = currentRootsContext();
    const auto snap = asset_index_.snapshot();
    auto journal = openActiveJournal();
    if (!ctx.has_value() || !snap || !journal) return;

    const FolderEntry* f = snap->findFolder(folder_id);
    if (!f || f->is_root) return;
    if (!ensureRecoveryClearInteractive(*journal)) return;

    bool ok = false;
    PromptSpec spec;
    spec.title = QStringLiteral("Rename folder");
    spec.headline = QStringLiteral("Rename “%1”").arg(QString::fromStdWString(f->name));
    spec.hint = QStringLiteral("Tags, notes and collections follow the files to the new name.");
    spec.initial = QString::fromStdWString(f->name);
    spec.ok_text = QStringLiteral("Rename");
    spec.icon = QStringLiteral("folder");
    const QString new_name = PromptDialog::ask(this, spec, &ok);
    if (!ok || new_name.trimmed().isEmpty()) return;

    watcher_.suppress();
    FolderTreeSnapshot tree_before;
    const auto out = FilesystemEngine::renameSubfolder(
        f->path, new_name.trimmed().toStdWString(), *ctx, *journal, &tree_before);
    watcher_.resume(false);

    if (!out.ok) {
        NoticeDialog::showNotice(this, QStringLiteral("Rename Folder"), QString::fromStdString(out.message), tokens_);
        return;
    }
    if (!out.completed.empty()) {
        // Single undo entry (fixes RC6.2 Bug B3!)
        undo_manager_.recordFolderRename(ctx->project_id, f->path, out.completed[0].target, std::move(tree_before));
        metadata_repo_.applyPathUpdates(ctx->project_id, out.metadata_updates);
        refreshCurrentProjectSync();
        if (const auto s2 = asset_index_.snapshot()) {
            if (const auto* nf = s2->findFolderByPath(out.completed[0].target)) {
                current_folder_id_ = nf->id;
                syncAllPresentations();
            }
        }
    }
    setStatusMessage(QString::fromStdString(out.message));
}

void MainWindow::actionHideFolderFromLibrary(FolderId folder_id) {
    const auto snap = asset_index_.snapshot();
    if (!registry_.active() || !snap) return;
    const FolderEntry* f = snap->findFolder(folder_id);
    if (!f || f->scope != ScopeKind::Source || f->is_root) return;

    const std::vector<std::pair<std::wstring, bool>> hide_pairs = {{f->path, true}};
    if (!metadata_repo_.hideItems(registry_.activeId(), hide_pairs).empty()) {
        undo_manager_.recordHideLibrary(registry_.activeId(), {f->path});
        if (current_folder_id_ == folder_id) {
            current_folder_id_ = f->parent_id;
        }
        requestAsyncProjectScan();
        setStatusMessage(QStringLiteral("Hidden Source folder '%1' from library.").arg(QString::fromStdWString(f->name)));
    }
}

void MainWindow::actionDeleteOrRecycleFolder(FolderId folder_id) {
    const auto ctx = currentRootsContext();
    const auto snap = asset_index_.snapshot();
    if (!ctx.has_value() || !snap) return;
    const FolderEntry* f = snap->findFolder(folder_id);
    if (!f || f->is_root) return;

    if (f->scope == ScopeKind::Source) {
        ConfirmationRequest req;
        req.kind = "recycle_source_folder";
        req.title = "Move Source Subfolder to Recycle Bin";
        req.message = "Move subfolder '" + platform::wideToUtf8(f->name) + "' to Windows Recycle Bin?";
        req.paths = {f->path};
        req.undoable = false;
        req.default_cancel = true;
        if (!ConfirmationDialog::ask(this, req, QStringLiteral("Move to Recycle Bin"), true, tokens_)) return;

        watcher_.suppress();
        const auto out = FilesystemEngine::recycleSubfolder(f->path, *ctx, custom_trash_fn_);
        watcher_.resume(false);
        if (!out.ok) {
            NoticeDialog::showNotice(this, QStringLiteral("Recycle Folder"), QString::fromStdString(out.message), tokens_);
            return;
        }
        if (current_folder_id_ == folder_id) current_folder_id_ = f->parent_id;
        requestAsyncProjectScan();
        setStatusMessage(QString::fromStdString(out.message));
        return;
    }

    const WorkspaceDeleteMode mode = promptWorkspaceDeleteMode(this, 1, true);
    if (mode == WorkspaceDeleteMode::Cancel) return;

    if (mode == WorkspaceDeleteMode::ManagedDelete) {
        auto j = openActiveJournal();
        if (!j || !ensureRecoveryClearInteractive(*j)) return;

        watcher_.suppress();
        std::string bid;
        const auto out = FilesystemEngine::managedDeleteFolder(f->path, *ctx, *j, &bid);
        watcher_.resume(false);
        if (!out.ok) {
            NoticeDialog::showNotice(this, QStringLiteral("Delete Folder"), QString::fromStdString(out.message), tokens_);
            return;
        }
        undo_manager_.recordManagedDelete(ctx->project_id, {bid});
        if (current_folder_id_ == folder_id) current_folder_id_ = f->parent_id;
        requestAsyncProjectScan();
        setStatusMessage(QString::fromStdString(out.message));
    } else {
        watcher_.suppress();
        const auto out = FilesystemEngine::recycleSubfolder(f->path, *ctx, custom_trash_fn_);
        watcher_.resume(false);
        if (!out.ok) {
            NoticeDialog::showNotice(this, QStringLiteral("Recycle Folder"), QString::fromStdString(out.message), tokens_);
            return;
        }
        if (current_folder_id_ == folder_id) current_folder_id_ = f->parent_id;
        requestAsyncProjectScan();
        setStatusMessage(QString::fromStdString(out.message));
    }
}

void MainWindow::actionUndo() {
    const auto ctx = currentRootsContext();
    if (!ctx.has_value() || !undo_manager_.canUndo(ctx->project_id)) return;
    auto j = openActiveJournal();
    if (!j) return;

    OperationCoordinator::TaskSpec spec;
    spec.operation_type = "undo";
    spec.project_id = ctx->project_id;
    spec.work_fn = [this, ctx = *ctx](const EngineProgressSink& sink) {
        auto wj = DurableRecoveryJournal::forWorkspace(ctx.workspace_root, ctx.project_id);
        auto out = undo_manager_.undoLast(ctx, *wj, &sink);
        if (out.ok && !out.metadata_updates.empty()) {
            metadata_repo_.applyPathUpdates(ctx.project_id, out.metadata_updates);
        }
        return out;
    };
    spec.on_complete_gui = [this](const OperationOutcome& out) {
        if (out.requires_recovery_review) {
            if (auto j2 = openActiveJournal()) ensureRecoveryClearInteractive(*j2);
        } else if (!out.ok) {
            NoticeDialog::showNotice(this, QStringLiteral("Undo"), QString::fromStdString(out.message), tokens_);
        }
        std::vector<std::wstring> restored_sel;
        for (const auto& c : out.completed) {
            if (!c.target.empty() && !c.is_dir) restored_sel.push_back(c.target);
        }
        requestAsyncProjectScan(restored_sel);
        setStatusMessage(QString::fromStdString(out.message));
    };
    coordinator_.submit(std::move(spec), true);
}

// ---------------------------------------------------------------------------
// Actions Menu Commands (Duplicates, CSV, Backup/Restore, Hidden Items)
// ---------------------------------------------------------------------------
void MainWindow::actionScanDuplicates() {
    const auto ctx = currentRootsContext();
    const auto snap = asset_index_.snapshot();
    if (!ctx.has_value() || !snap) return;

    std::vector<std::wstring> ws_paths;
    for (const auto& a : snap->assets) {
        if (a.scope == ScopeKind::Workspace) ws_paths.push_back(a.path);
    }
    if (ws_paths.size() < 2) {
        NoticeDialog::showNotice(
            this, QStringLiteral("Duplicate Scan"), QStringLiteral("No duplicate assets found in Workspace."), tokens_);
        return;
    }

    const auto scan = FilesystemEngine::scanWorkspaceDuplicates(ws_paths);
    if (scan.groups.empty()) {
        NoticeDialog::showNotice(
            this, QStringLiteral("Duplicate Scan"), QStringLiteral("No identical duplicate assets found in Workspace."), tokens_);
        return;
    }

    DuplicateReviewDialog dlg(scan, tokens_, this);
    if (dlg.exec() != QDialog::Accepted) return;
    const auto to_recycle = dlg.selectedPathsToRecycle();
    if (to_recycle.empty()) return;

    watcher_.suppress();
    const auto out = FilesystemEngine::recycleDuplicateSelection(scan, to_recycle, *ctx, custom_trash_fn_);
    watcher_.resume(false);

    if (!out.ok) {
        NoticeDialog::showNotice(this, QStringLiteral("Duplicate Cleanup"), QString::fromStdString(out.message), tokens_);
        return;
    }
    requestAsyncProjectScan();
    setStatusMessage(QString::fromStdString(out.message));
}

void MainWindow::actionExportCsv() {
    const auto visible = grid_model_->visibleAssetsCopy();
    if (visible.empty()) return;

    const QString out_file = QFileDialog::getSaveFileName(
        this, QStringLiteral("Export Current View to CSV"), QStringLiteral("asset_inventory.csv"), QStringLiteral("CSV Files (*.csv)"));
    if (out_file.isEmpty()) return;

    std::string err;
    if (!FilesystemEngine::exportAssetsCsv(visible, platform::normalizeSeparators(out_file.toStdWString()), &err)) {
        NoticeDialog::showNotice(this, QStringLiteral("CSV Export"), QString::fromStdString(err), tokens_);
        return;
    }
    setStatusMessage(QStringLiteral("Exported %1 asset(s) to CSV.").arg(visible.size()));
}

void MainWindow::actionBackupMetadata() {
    const ProjectEntry* p = registry_.active();
    if (!p) return;
    const QString out_file = QFileDialog::getSaveFileName(
        this,
        QStringLiteral("Backup Project Metadata"),
        QStringLiteral("%1_metadata_backup.db").arg(QString::fromStdString(p->name)),
        QStringLiteral("SQLite Backup (*.db)"));
    if (out_file.isEmpty()) return;

    std::string err;
    if (!metadata_repo_.backupProjectDb(p->id, platform::normalizeSeparators(out_file.toStdWString()), &err)) {
        NoticeDialog::showNotice(this, QStringLiteral("Metadata Backup"), QString::fromStdString(err), tokens_);
        return;
    }
    setStatusMessage(QStringLiteral("Backed up project metadata."));
}

void MainWindow::actionManageHiddenItems() {
    const ProjectEntry* p = registry_.active();
    if (!p) return;
    const auto items = metadata_repo_.listHiddenItems(p->id);
    HiddenItemsDialog dlg(items, tokens_, this);
    if (dlg.exec() == QDialog::Accepted && !dlg.pathsToRestore().empty()) {
        metadata_repo_.unhideItems(p->id, dlg.pathsToRestore());
        requestAsyncProjectScan();
        setStatusMessage(QStringLiteral("Restored %1 hidden library item(s).").arg(dlg.pathsToRestore().size()));
    }
}

void MainWindow::actionRestoreMetadata() {
    const ProjectEntry* p = registry_.active();
    if (!p) return;
    const QString in_file = QFileDialog::getOpenFileName(
        this, QStringLiteral("Restore Project Metadata"), {}, QStringLiteral("SQLite Backup (*.db)"));
    if (in_file.isEmpty()) return;

    ConfirmationRequest req;
    req.kind = "restore_metadata";
    req.title = "Restore Project Metadata";
    req.message = "Replace current Favorites, Tags, Collections, Saved Searches, and Hidden Items for '" +
                  p->name + "' with the selected backup? (A pre-restore safety snapshot is saved automatically.)";
    req.paths = {platform::normalizeSeparators(in_file.toStdWString())};
    req.undoable = false;
    req.default_cancel = true;
    if (!ConfirmationDialog::ask(this, req, QStringLiteral("Restore Metadata"), false, tokens_)) return;

    std::string err;
    if (!metadata_repo_.restoreProjectDb(p->id, platform::normalizeSeparators(in_file.toStdWString()), &err)) {
        NoticeDialog::showNotice(this, QStringLiteral("Restore Failed"), QString::fromStdString(err), tokens_);
        return;
    }
    requestAsyncProjectScan();
    setStatusMessage(QStringLiteral("Restored project metadata from backup."));
}

std::vector<AppCommand> MainWindow::buildCommands() {
    const ProjectEntry* p = registry_.active();
    const bool has_p = p != nullptr;
    const auto selected = grid_panel_->selectedAssets();
    auto always = []() { return true; };
    auto needProject = [this]() { return registry_.active() != nullptr; };
    auto pro = [](const QString& t) { return isPro() ? t : t + QStringLiteral("  (Pro)"); };

    std::wstring pack_root;
    if (!selected.empty() && selected.front().scope == ScopeKind::Source) {
        pack_root = sourceRootOf(selected.front().path);
    } else if (const auto snap = asset_index_.snapshot()) {
        if (const FolderEntry* f = snap->findFolder(current_folder_id_); f && f->scope == ScopeKind::Source) pack_root = sourceRootOf(f->path);
    }
    const int hidden_cnt = has_p ? static_cast<int>(metadata_repo_.listHiddenItems(p->id).size()) : 0;
    const std::size_t sel_n = selected.size();

    std::vector<AppCommand> c;
    auto add = [&c](QString group, QString id, QString title, QString detail, QString shortcut, QString keywords, std::function<bool()> en,
                    std::function<void()> run) {
        AppCommand a;
        a.group = std::move(group);
        a.id = std::move(id);
        a.title = std::move(title);
        a.detail = std::move(detail);
        a.shortcut = std::move(shortcut);
        a.keywords = std::move(keywords);
        a.enabled = std::move(en);
        a.run = std::move(run);
        c.push_back(std::move(a));
    };

    const QString g_files = QStringLiteral("Files");
    add(g_files, QStringLiteral("import"), QStringLiteral("Import files…"), QStringLiteral("Copy images, models, sounds or fonts into the folder you're viewing."),
        {}, QStringLiteral("add copy drop"), needProject, [this]() { actionImportFiles(); });
    add(g_files, QStringLiteral("new_folder"), QStringLiteral("New folder"), QStringLiteral("Create a folder inside the one you're viewing."), {},
        QStringLiteral("create directory"), needProject, [this]() { actionNewFolder(kInvalidFolderId); });
    add(g_files, QStringLiteral("rename"), QStringLiteral("Rename…"), QStringLiteral("Rename the selected file."), QStringLiteral("F2"), {},
        [sel_n]() { return sel_n == 1; }, [this]() { actionRenameSelectedAsset(); });
    add(g_files, QStringLiteral("batch_rename"), QStringLiteral("Batch rename…"), QStringLiteral("Rename several files at once with a pattern."), {},
        QStringLiteral("pattern numbering"), [sel_n]() { return sel_n > 1; }, [this]() { actionBatchRenameSelected(); });
    add(g_files, QStringLiteral("delete"), QStringLiteral("Delete"), QStringLiteral("Move the selection to the Recycle Bin (you can undo)."), QStringLiteral("Del"),
        QStringLiteral("remove recycle trash"), [sel_n]() { return sel_n > 0; }, [this]() { actionDeleteSelected(); });
    {
        AppCommand a;
        a.group = g_files;
        a.id = QStringLiteral("recursive");
        a.title = QStringLiteral("Show files in subfolders too");
        a.detail = QStringLiteral("List everything below the current folder, not just its own files.");
        a.keywords = QStringLiteral("recursive include subfolders");
        a.checkable = true;
        a.checked = [this]() { return recursive_browsing_; };
        a.enabled = always;
        a.run = [this]() {
            recursive_browsing_ = !recursive_browsing_;
            syncAllPresentations(grid_panel_->selectedAssetIds());
        };
        c.push_back(std::move(a));
    }

    const QString g_find = QStringLiteral("Find");
    add(g_find, QStringLiteral("smart"), pro(QStringLiteral("Smart search…")), QStringLiteral("Describe what you want, or show a picture, and find look-alikes."),
        QStringLiteral("Ctrl+Shift+K"), QStringLiteral("ai visual similar describe"), needProject, [this]() { actionSmartSearch({}); });
    add(g_find, QStringLiteral("search_all"), QStringLiteral("Search all projects…"), QStringLiteral("Look for an asset across every project at once."), {}, {}, always,
        [this]() { runTool(QStringLiteral("search_all")); });
    add(g_find, QStringLiteral("duplicates"), QStringLiteral("Find duplicates…"), QStringLiteral("Spot identical files in the Workspace and clear out the extras."), {},
        QStringLiteral("same copies"), needProject, [this]() { actionScanDuplicates(); });
    add(g_find, QStringLiteral("zip"), QStringLiteral("Browse a ZIP pack…"), QStringLiteral("Look inside a downloaded .zip and import only what you need."), {},
        QStringLiteral("archive"), needProject, [this]() { runTool(QStringLiteral("zip")); });

    const QString g_org = QStringLiteral("Organise");
    add(g_org, QStringLiteral("rules"), QStringLiteral("Organise with rules…"), QStringLiteral("Sort files into folders automatically by name, type or size."), {},
        QStringLiteral("auto sort"), needProject, [this]() { runTool(QStringLiteral("rules")); });
    add(g_org, QStringLiteral("clean_tags"), QStringLiteral("Clean up tags…"), QStringLiteral("Merge, rename or remove tags in one place."), {}, {}, needProject,
        [this]() { runTool(QStringLiteral("clean_tags")); });
    add(g_org, QStringLiteral("hidden"), QStringLiteral("Hidden items (%1)…").arg(hidden_cnt), QStringLiteral("Bring back folders or files you hid from the library."),
        {}, QStringLiteral("unhide restore"), needProject, [this]() { actionManageHiddenItems(); });
    add(g_org, QStringLiteral("variants"), QStringLiteral("Rebuild variants"), QStringLiteral("Re-create resized or recoloured copies after the original changed."),
        {}, {}, needProject, [this]() { runTool(QStringLiteral("rebuild_variants")); });

    const QString g_exp = QStringLiteral("Export & credits");
    add(g_exp, QStringLiteral("export"), QStringLiteral("Export selection…"), QStringLiteral("Copy the selection to a folder or a .zip, optionally resized."),
        QStringLiteral("Ctrl+Shift+X"), QStringLiteral("zip save"), always, [this]() { actionExport(); });
    {
        bool any_blend = false;
        for (const auto& a : selected) any_blend = any_blend || platform::caseFold(std::filesystem::path(a.path).extension().wstring()) == L".blend";
        add(g_exp, QStringLiteral("blend_unreal"), pro(QStringLiteral("Convert .blend for Unreal…")),
            QStringLiteral("Export the selected Blender files as FBX that Unreal imports at the right size, with collision, rigs and textures."), {},
            QStringLiteral("blender fbx unreal ue5 ue4 convert export"), [any_blend]() { return any_blend; },
            [this]() { actionConvertBlendForUnreal(); });
    }
    add(g_exp, QStringLiteral("profiles"), QStringLiteral("Export profiles…"), QStringLiteral("Saved export settings you can reuse with one click."),
        QStringLiteral("Ctrl+Alt+X"), {}, needProject, [this]() { actionExportProfiles(); });
    add(g_exp, QStringLiteral("credits"), sel_n ? QStringLiteral("Export credits for selection…") : QStringLiteral("Export credits…"),
        QStringLiteral("Write the attribution text your game needs for the assets you use."), {}, QStringLiteral("license attribution"), needProject,
        [this]() { actionExportCredits(); });
    add(g_exp, QStringLiteral("pack_info"), QStringLiteral("Pack info & license…"), QStringLiteral("Record who made a source pack and its license."), {},
        QStringLiteral("author license source"), [pack_root]() { return !pack_root.empty(); }, [this, pack_root]() { actionEditPackInfo(pack_root); });
    add(g_exp, QStringLiteral("csv"), QStringLiteral("Export list as CSV…"), QStringLiteral("Save the assets you're viewing as a spreadsheet."), {},
        QStringLiteral("spreadsheet excel"), [this]() { return grid_model_->rowCount() > 0; }, [this]() { actionExportCsv(); });

    const QString g_rel = QStringLiteral("Release & review");
    add(g_rel, QStringLiteral("audit"), QStringLiteral("Release audit…"), QStringLiteral("Check for missing credits, huge files and broken references before shipping."),
        {}, QStringLiteral("check ship"), needProject, [this]() { runTool(QStringLiteral("audit")); });
    add(g_rel, QStringLiteral("validate"), QStringLiteral("Validate assets…"), QStringLiteral("Find files that are broken, oversized or the wrong format."), {}, {},
        needProject, [this]() { runTool(QStringLiteral("validate")); });
    add(g_rel, QStringLiteral("release_record"), QStringLiteral("Record release…"), QStringLiteral("Save a fingerprint of exactly what went into a build."), {}, {},
        needProject, [this]() { runTool(QStringLiteral("release_record")); });
    add(g_rel, QStringLiteral("release_verify"), QStringLiteral("Verify release…"), QStringLiteral("Compare a build folder with a recorded release."), {}, {}, needProject,
        [this]() { runTool(QStringLiteral("release_verify")); });
    add(g_rel, QStringLiteral("review_open"), QStringLiteral("Open review package…"), QStringLiteral("Open a package a teammate sent you for feedback."), {}, {}, always,
        [this]() { runTool(QStringLiteral("review_open")); });
    add(g_rel, QStringLiteral("review_import"), QStringLiteral("Import review feedback…"), QStringLiteral("Bring a teammate's comments back into this project."), {}, {},
        needProject, [this]() { runTool(QStringLiteral("review_import")); });
    add(g_rel, QStringLiteral("pack_update"), QStringLiteral("Review a pack update…"), QStringLiteral("See what changed in a new version of a source pack."), {}, {},
        needProject, [this]() { runTool(QStringLiteral("pack_update")); });

    const QString g_bak = QStringLiteral("Backup & online drives");
    add(g_bak, QStringLiteral("drives"), pro(QStringLiteral("Online drives…")), QStringLiteral("Sign in to Google Drive or Dropbox and back up there."), {},
        QStringLiteral("google dropbox onedrive cloud sign in"), needProject, [this]() { actionOnlineBackup(); });
    add(g_bak, QStringLiteral("drive_browse"), pro(QStringLiteral("Browse online drive…")), QStringLiteral("Download or restore files from a connected drive."), {},
        QStringLiteral("cloud download restore"), needProject, [this]() { actionBrowseOnlineDrive(); });
    add(g_bak, QStringLiteral("backup"), QStringLiteral("Back up project…"), QStringLiteral("Save the whole project to a folder (or a synced cloud folder)."), {},
        {}, needProject, [this]() { actionBackupToCloud(); });
    add(g_bak, QStringLiteral("restore"), QStringLiteral("Restore project from backup…"), QStringLiteral("Bring a project back from a backup you made earlier."), {}, {},
        always, [this]() { runTool(QStringLiteral("restore")); });
    add(g_bak, QStringLiteral("cloud_source"), QStringLiteral("Add cloud folder as source…"), QStringLiteral("Use a Dropbox/Drive/OneDrive folder on this PC as a source pack."),
        {}, {}, needProject, [this]() { actionAddCloudSource(); });
    add(g_bak, QStringLiteral("meta_backup"), QStringLiteral("Back up tags & notes…"), QStringLiteral("Save just favorites, tags, notes and collections to one file."),
        {}, QStringLiteral("metadata"), needProject, [this]() { actionBackupMetadata(); });
    add(g_bak, QStringLiteral("meta_restore"), QStringLiteral("Restore tags & notes…"), QStringLiteral("Load favorites, tags, notes and collections from a backup file."),
        {}, QStringLiteral("metadata"), needProject, [this]() { actionRestoreMetadata(); });

    const QString g_app = QStringLiteral("PixelTrunk");
    add(g_app, QStringLiteral("health"), QStringLiteral("Library health…"), QStringLiteral("See indexing status, offline drives and anything that needs attention."),
        {}, QStringLiteral("status offline index"), needProject, [this]() { actionLibraryHealth(); });
    add(g_app, QStringLiteral("mini"), pro(QStringLiteral("Mini browser")), QStringLiteral("A small always-on-top window to drag assets into your engine."),
        QStringLiteral("Ctrl+Alt+Space"), QStringLiteral("floating"), always, [this]() { if (requirePro(ProFeature::FloatingBrowser)) floating_->toggle(); });
    add(g_app, QStringLiteral("appearance"), QStringLiteral("Appearance…"), QStringLiteral("Theme (System, Dark, OLED), accent colour, thumbnail size."), {},
        QStringLiteral("theme dark light color settings"), always, [this]() { actionOpenAppearanceDialog(); });
    add(g_app, QStringLiteral("about"), QStringLiteral("Help & about"), QStringLiteral("Shortcuts, version and where your data is kept."), QStringLiteral("F1"),
        QStringLiteral("shortcuts version"), always, [this]() { actionOpenAboutDialog(); });
    return c;
}

void MainWindow::actionImportFiles() {
    if (!registry_.active()) {
        actionNewProject();
        return;
    }
    const QStringList files = QFileDialog::getOpenFileNames(this, QStringLiteral("Import into this folder"), {},
                                                            QStringLiteral("Assets (*.png *.jpg *.jpeg *.webp *.bmp *.gif *.tga *.psd *.aseprite *.ase "
                                                                           "*.glb *.gltf *.fbx *.obj *.blend *.wav *.ogg *.mp3 *.flac *.ttf *.otf);;All files (*)"));
    if (files.isEmpty()) return;
    std::vector<std::wstring> paths;
    for (const QString& f : files) paths.push_back(platform::normalizeSeparators(QDir::toNativeSeparators(f).toStdWString()));
    actionDropExternalFiles(kInvalidFolderId, paths);
}

bool MainWindow::isCompactScreen() const {
    // 1280 x 800 handhelds (Steam Deck and similar) and small laptops: the default 1380 x 860 window wouldn't fit.
    const QScreen* s = screen() ? screen() : QGuiApplication::primaryScreen();
    if (!s) return false;
    const QSize avail = s->availableGeometry().size();
    return avail.width() < 1440 || avail.height() < 900;
}

void MainWindow::showFittingScreen() {
    if (isCompactScreen()) {
        // Size to the screen first: some sessions (gamescope, kiosk, no window manager) ignore "maximise".
        if (const QScreen* s = QGuiApplication::primaryScreen()) setGeometry(s->availableGeometry());
        showMaximized();
        return;
    }
    if (const QScreen* s = QGuiApplication::primaryScreen()) {
        const QRect avail = s->availableGeometry();
        move(avail.center() - QPoint(width() / 2, height() / 2));
    }
    show();
}

void MainWindow::showActionsDropdown() {
    // A short menu: one entry per group, each opening its own list; every entry has a plain tooltip. Copy, cut, paste
    // and delete are on the right-click menu and the selection bar, where you already are when you need them.
    QMenu m(this);
    m.setToolTipsVisible(true);
    QAction* all = m.addAction(renderIcon(QStringLiteral("search"), 14, tokens_.icon_secondary), QStringLiteral("All commands…\tCtrl+/"));
    connect(all, &QAction::triggered, this, [this]() { command_bar_->openCommands(); });
    m.addSeparator();
    const auto cmds = buildCommands();
    QMenu* sub = nullptr;
    QString group;
    for (const AppCommand& cmd : cmds) {
        if (cmd.group != group) {
            group = cmd.group;
            sub = m.addMenu(QString(group).replace(QLatin1Char('&'), QStringLiteral("&&")));
            sub->setToolTipsVisible(true);
        }
        QString text = cmd.title;
        text.replace(QLatin1Char('&'), QStringLiteral("&&"));
        if (!cmd.shortcut.isEmpty()) text += QLatin1Char('\t') + cmd.shortcut;
        QAction* a = sub->addAction(text);
        a->setToolTip(cmd.detail);
        a->setStatusTip(cmd.detail);
        if (cmd.checkable) {
            a->setCheckable(true);
            a->setChecked(cmd.checked && cmd.checked());
        }
        a->setEnabled(!cmd.enabled || cmd.enabled());
        const auto run = cmd.run;
        connect(a, &QAction::triggered, this, [run]() { if (run) run(); });
    }
    m.exec(btn_actions_->mapToGlobal(QPoint(btn_actions_->width() - m.sizeHint().width(), btn_actions_->height() + 4)));
}

void MainWindow::updateHeaderStats() {
    int sprites = 0, models = 0;
    const int n = grid_model_->rowCount();
    for (int i = 0; i < n; ++i) {
        const AssetEntry* a = grid_model_->assetAtRow(i);
        if (!a) continue;
        const ImageFormat f = a->fmt.load();
        if (isModelFormat(f)) ++models;
        else if (!isNonImageFormat(f)) ++sprites;
    }
    breadcrumbs_->setStats(n, sprites, models, QString::fromStdString(formatByteSize(grid_model_->visibleTotalBytes())));
    if (command_bar_) command_bar_->setSearchText(filter_bar_->searchText());
}

void MainWindow::actionCycleTheme() {
    if (prefs_.theme_mode == "dark") prefs_.theme_mode = "black";
    else if (prefs_.theme_mode == "black") prefs_.theme_mode = "light";
    else if (prefs_.theme_mode == "light") prefs_.theme_mode = "system";
    else prefs_.theme_mode = "dark";
    applyPreferences(prefs_, true);
}

void MainWindow::actionOpenAppearanceDialog() {
    AppearanceDialog dlg(
        prefs_,
        [this](const UserPreferences& live) { applyPreferences(live, false); },
        this);
    dlg.exec();
    applyPreferences(dlg.preferences(), true);
}

void MainWindow::actionOpenAboutDialog() {
    AboutDialog dlg(tokens_, this);
    dlg.exec();
}

void MainWindow::bringToFrontAndRestore() {
    if (isMinimized()) {
        setWindowState((windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
    }
    show();
    raise();
    activateWindow();
}

void MainWindow::joinScanThread() {
    std::lock_guard lk(scan_thread_mutex_);
    if (scan_thread_.joinable()) {
        scan_thread_.join();
    }
}

void MainWindow::shutdownBackgroundSubsystems() {
    if (shutting_down_) return;
    shutting_down_ = true;

    scan_cancel_flag_.store(true, std::memory_order_release);
    joinScanThread();
    view_persist_timer_.stop();
    header_resync_timer_.stop();
    similarity_progress_timer_.stop();
    if (quick_look_) quick_look_->close();
    registry_.flushPendingView();
    header_probe_.shutdown();
    watcher_.stop();
    thumbnails_.shutdown();
    library_cache_.close();
    coordinator_.shutdown();
    metadata_repo_.closeAll();
    workspace_lock_.release();
}

void MainWindow::closeEvent(QCloseEvent* event) {
    if (hotkey_registered_) {
#ifdef _WIN32
        UnregisterHotKey(reinterpret_cast<HWND>(winId()), kMiniBrowserHotkeyId);
#endif
        hotkey_registered_ = false;
    }
    if (floating_) floating_->hide();
    // Persist splitter proportions before closing
    if (main_splitter_) {
        const QList<int> sz = main_splitter_->sizes();
        if (sz.size() == 3) {
            prefs_.splitter_sizes = std::array<int, 3>{sz[0], sz[1], sz[2]};
            prefs_store_.save(prefs_);
        }
    }
    shutdownBackgroundSubsystems();
    QMainWindow::closeEvent(event);
}

bool MainWindow::nativeEvent(const QByteArray& eventType, void* message, qintptr* result) {
#ifdef _WIN32
    if (eventType == "windows_generic_MSG" || eventType == "windows_dispatcher_MSG") {
        const auto* msg = static_cast<const MSG*>(message);
        if (msg && msg->message == WM_HOTKEY && msg->wParam == kMiniBrowserHotkeyId) {
            if (floating_) floating_->toggle();
            if (result) *result = 0;
            return true;
        }
        if (msg && msg->message == WM_QUERYENDSESSION) {
            // Allow clean OS logoff/shutdown while flushing active coordinator mutations safely
            if (!coordinator_.isBusy()) {
                if (result) *result = TRUE;
                return true;
            }
        }
    }
#endif
    return QMainWindow::nativeEvent(eventType, message, result);
}

// ---------------------------------------------------------------------------
// v1.1 Features: Quick Look, similarity, references, provenance & credits, health
// ---------------------------------------------------------------------------
std::wstring MainWindow::sourceRootOf(const std::wstring& path) const {
    std::wstring best;
    if (const ProjectEntry* p = registry_.active()) {
        for (const auto& s : p->sources) {
            const std::wstring c = platform::canonicalPath(s, false).value_or(platform::normalizeSeparators(s));
            if (platform::isSubpathOrEqual(path, c) && c.size() > best.size()) best = c;
        }
    }
    return best;
}

std::wstring MainWindow::relativeFolderInLibrary(const std::wstring& path) const {
    std::wstring root = sourceRootOf(path);
    if (root.empty()) {
        if (const auto snap = asset_index_.snapshot())
            if (const FolderEntry* w = snap->findFolder(snap->workspace_root_id)) root = w->path;
    }
    const std::wstring parent = std::filesystem::path(path).parent_path().wstring();
    if (root.empty() || !platform::isSubpathOrEqual(parent, root) || parent.size() <= root.size()) return {};
    std::wstring rel = parent.substr(root.size());
    while (!rel.empty() && (rel.front() == platform::kSep || rel.front() == L'/')) rel.erase(rel.begin());
    return rel;
}

void MainWindow::actionConvertBlendForUnreal(std::vector<std::wstring> blends, const std::wstring& engine_root) {
    if (!requirePro(ProFeature::BlenderToUnreal)) return;
    const ProjectEntry* p = registry_.active();
    if (!p) return;
    auto isBlend = [](const std::wstring& f) { return platform::caseFold(std::filesystem::path(f).extension().wstring()) == L".blend"; };
    if (blends.empty())
        for (const auto& a : grid_panel_->selectedAssets())
            if (isBlend(a.path)) blends.push_back(a.path);
    std::erase_if(blends, [&](const std::wstring& f) { return !isBlend(f); });
    if (blends.empty()) {
        NoticeDialog::showNotice(this, QStringLiteral("Convert for Unreal"),
                                 QStringLiteral("Select one or more .blend files first. Type .blend in the search bar to list them."), tokens_);
        return;
    }
    // The project's Unreal links, the requested (or default) one first.
    std::vector<EngineLink> unreal;
    for (const auto& l : engine_links_.linksFor(p->id))
        if (l.kind == EngineKind::Unreal) unreal.push_back(l);
    std::stable_sort(unreal.begin(), unreal.end(), [&engine_root](const EngineLink& a, const EngineLink& b) {
        auto rank = [&engine_root](const EngineLink& l) {
            if (!engine_root.empty() && platform::equalsOrdinalIgnoreCase(l.project_root, engine_root)) return 0;
            return l.is_default ? 1 : 2;
        };
        return rank(a) < rank(b);
    });
    const std::wstring exports = (std::filesystem::path(p->workspace) / L"Unreal exports").wstring();
    BlenderUnrealDialog dlg(static_cast<int>(blends.size()), unreal, exports, tokens_, this);
    if (dlg.exec() != QDialog::Accepted) return;
    const BlenderUnrealDialog::Destination dest = dlg.destination();
    const UnrealFbxOptions opts = dlg.options();
    const std::wstring exe = dlg.blenderExe();
    const std::wstring work = data_dir_ + platform::nat(L"\\tmp");
    const std::wstring staging = data_dir_ + platform::nat(L"\\tmp\\unreal_convert");
    if (dest.engine) {
        std::error_code ec;
        std::filesystem::remove_all(staging, ec);  // the previous batch's files were sent long ago
    }
    std::vector<std::wstring> rels;
    for (const auto& b : blends) rels.push_back(relativeFolderInLibrary(b));

    const int n = static_cast<int>(blends.size());
    auto* progress = new TaskProgressDialog(QStringLiteral("Convert for Unreal"), QStringLiteral("export"),
                                            n == 1 ? QStringLiteral("Converting for Unreal Engine") : QStringLiteral("Converting %1 files for Unreal Engine").arg(n),
                                            tokens_, this);
    progress->setStep(QStringLiteral("Starting Blender…"));
    progress->setCount(0, n, QStringLiteral("files"));
    progress->show();
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    connect(progress, &TaskProgressDialog::canceled, this, [cancel]() { cancel->store(true); });
    QPointer<MainWindow> self(this);
    QPointer<TaskProgressDialog> pd(progress);
    QThread* t = QThread::create([self, pd, cancel, blends, rels, dest, opts, exe, work, staging, n]() {
        auto results = std::make_shared<std::vector<BlendConversion>>();
        std::vector<std::string> taken;
        for (int i = 0; i < n && !cancel->load(); ++i) {
            const QString name = QString::fromStdWString(std::filesystem::path(blends[static_cast<std::size_t>(i)]).filename().wstring());
            QMetaObject::invokeMethod(qApp, [pd, name, i, n]() {
                if (!pd || pd->wasCanceled()) return;
                pd->setStep(QStringLiteral("Exporting %1 in Blender").arg(name));
                pd->setCount(i, n, QStringLiteral("files"));
            }, Qt::QueuedConnection);
            const std::wstring out_dir = dest.engine ? staging + platform::nat(L"\\") + std::to_wstring(i) : dest.folder;
            BlendConversion r = convertBlendForUnreal(exe, blends[static_cast<std::size_t>(i)], out_dir, work, opts, taken,
                                                      [cancel]() { return cancel->load(); });
            for (const auto& o : r.outputs) taken.push_back(o.name);
            if (r.cancelled) break;
            results->push_back(std::move(r));
        }
        QMetaObject::invokeMethod(qApp, [self, pd, cancel, results, rels, dest]() {
            if (pd) pd->deleteLater();
            if (!self) return;
            std::size_t meshes = 0;
            for (const auto& r : *results) meshes += r.outputs.size();
            if (results->empty()) {
                if (cancel->load()) self->setStatusMessage(QStringLiteral("Conversion cancelled."));
                return;
            }
            QString label, folder;
            if (dest.engine) {
                const EngineLink& l = *dest.engine;
                label = QStringLiteral("%1 › %2").arg(QString::fromStdString(l.name), QDir::fromNativeSeparators(QString::fromStdWString(l.import_subdir)));
                folder = QString::fromStdWString((std::filesystem::path(l.project_root) / l.import_subdir).wstring());
                std::vector<EngineSendItem> items;
                for (std::size_t i = 0; i < results->size(); ++i)
                    for (const auto& o : (*results)[i].outputs) items.push_back({o.path, i < rels.size() ? rels[i] : std::wstring()});
                if (!items.empty())
                    self->submitEngineSend(l, std::move(items), {}, false,
                                           QStringLiteral("Converted %1 mesh(es) from .blend for Unreal.").arg(meshes));
            } else {
                label = QDir::toNativeSeparators(QString::fromStdWString(dest.folder));
                folder = QString::fromStdWString(dest.folder);
                std::vector<std::wstring> written;
                for (const auto& r : *results)
                    for (const auto& o : r.outputs) written.push_back(o.path);
                if (!written.empty()) self->requestAsyncProjectScan(written);
                self->setStatusMessage(QStringLiteral("Converted %1 mesh(es) for Unreal into %2.").arg(meshes).arg(label));
            }
            BlendConversionReportDialog report(*results, label, folder, dest.engine.has_value(), self->tokens_, self);
            report.exec();
        }, Qt::QueuedConnection);
    });
    connect(t, &QThread::finished, t, &QObject::deleteLater);
    t->start();
}

void MainWindow::actionQuickLook() {
    const auto sel = grid_panel_->selectedAssetIds();
    if (grid_model_->rowCount() == 0) return;
    {
        const auto chosen = grid_panel_->selectedAssets();
        if (!chosen.empty() && isAudioFormat(chosen.front().fmt.load())) {
            std::vector<std::wstring> sounds;
            int start = 0;
            for (const auto& a : grid_model_->visibleAssetsCopy()) {
                if (!isAudioFormat(a.fmt.load())) continue;
                if (a.id == chosen.front().id) start = static_cast<int>(sounds.size());
                sounds.push_back(a.path);
            }
            AudioPreviewDialog dlg(sounds, start, tokens_, this);
            dlg.exec();
            if (const ProjectEntry* p = registry_.active()) metadata_repo_.recordRecent(p->id, RecentKind::Viewed, {chosen.front().path});
            return;
        }
        if (!chosen.empty() && isFontFormat(chosen.front().fmt.load())) {
            FontPreviewDialog dlg(chosen.front().path, tokens_, this);
            dlg.exec();
            return;
        }
    }
    std::vector<AssetEntry> sequence = grid_model_->visibleAssetsCopy();
    int index = 0;
    if (!sel.empty()) index = std::max(0, grid_model_->rowForAssetId(sel.front()));
    if (!quick_look_) {
        quick_look_ = new QuickLookDialog(this);
        connect(quick_look_, &QuickLookDialog::currentAssetChanged, this, [this](AssetId id) {
            grid_panel_->restoreSelectedAssetIds({id});
        });
    }
    quick_look_->setTokens(tokens_);
    quick_look_->showSequence(std::move(sequence), index);
    if (const ProjectEntry* p = registry_.active()) {
        std::vector<std::wstring> viewed;
        for (const auto& a : grid_panel_->selectedAssets()) viewed.push_back(a.path);
        metadata_repo_.recordRecent(p->id, RecentKind::Viewed, viewed);
    }
}

void MainWindow::actionOpenExternally() {
    const auto selected = grid_panel_->selectedAssets();
    int opened = 0;
    for (const auto& a : selected) {
        if (opened >= 12) break;  // guard against accidentally launching hundreds of editor windows
        if (QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromStdWString(a.path)))) ++opened;
    }
    if (const ProjectEntry* p = registry_.active()) {
        std::vector<std::wstring> viewed;
        for (const auto& a : selected) viewed.push_back(a.path);
        metadata_repo_.recordRecent(p->id, RecentKind::Viewed, viewed);
    }
    if (selected.size() > 12) {
        setStatusMessage(QStringLiteral("Opened the first 12 of %1 selected files.").arg(selected.size()));
    }
}

void MainWindow::actionFindSimilar(AssetId reference_id) {
    const auto snap = asset_index_.snapshot();
    const AssetEntry* ref = snap ? snap->findAsset(reference_id) : nullptr;
    if (!ref) return;
    virtual_view_ = {VirtualViewKind::Similar, std::to_string(reference_id), "Similar to " + ref->name_utf8};
    all_assets_mode_ = true;

    // Fingerprints come from decoded thumbnails. Make sure the reference is fingerprinted first, then the rest
    // of the library in the background (which also warms the thumbnail cache).
    auto requestFor = [](const AssetEntry& a) {
        ThumbnailRequest r;
        r.asset_id = a.id;
        r.path = a.path;
        r.path_cf = a.path_cf;
        r.identity = a.identity;
        r.size_bytes = a.size_bytes;
        r.mtime_100ns = a.mtime_100ns;
        r.bucket_px = 160;
        return r;
    };
    if (!ref->has_dhash.load() && !ref->decode_failed.load()) {
        ThumbnailRequest r = requestFor(*ref);
        r.priority = ThumbnailPriority::InspectorPreview;
        thumbnails_.submitSingle(r);
    }
    std::vector<ThumbnailRequest> todo;
    for (const auto& a : snap->assets) {
        if (a.has_dhash.load() || a.decode_failed.load() || a.online_only || a.id == reference_id) continue;
        todo.push_back(requestFor(a));
    }
    const std::size_t queued = thumbnails_.submitBackground(todo);
    syncAllPresentations();
    if (queued > 0) {
        setStatusMessage(QStringLiteral("Finding similar images — fingerprinting %1 file(s) in the background…").arg(queued));
        similarity_progress_timer_.start();
    }
}

QString MainWindow::referenceTextFor(const AssetEntry& a, int kind) const {
    const auto snap = asset_index_.snapshot();
    auto rootOf = [&]() -> std::wstring {
        if (a.scope == ScopeKind::Source) return sourceRootOf(a.path);
        if (const FolderEntry* w = snap ? snap->findFolder(snap->workspace_root_id) : nullptr) return w->path;
        return {};
    };
    auto relativeTo = [&](const std::wstring& root) {
        std::wstring rel = a.path;
        if (!root.empty() && platform::isSubpathOrEqual(a.path, root)) {
            rel = a.path.substr(root.size());
            while (!rel.empty() && rel.front() == platform::kSep) rel.erase(rel.begin());
        }
        std::replace(rel.begin(), rel.end(), platform::kSep, L'/');
        return rel;
    };
    switch (kind) {
        case 0:
            return QString::fromStdWString(a.path);
        case 1:
            return QString::fromStdWString(relativeTo(rootOf()));
        case 2: {
            // res:// is relative to the folder containing project.godot (searched upwards from the asset).
            std::filesystem::path dir = std::filesystem::path(a.path).parent_path();
            const std::wstring stop = rootOf();
            for (int guard = 0; guard < 64 && !dir.empty(); ++guard) {
                std::error_code ec;
                if (std::filesystem::exists(dir / L"project.godot", ec)) {
                    return QStringLiteral("res://") + QString::fromStdWString(relativeTo(dir.wstring()));
                }
                if (platform::equalsOrdinalIgnoreCase(dir.wstring(), stop) || dir == dir.parent_path()) break;
                dir = dir.parent_path();
            }
            return QStringLiteral("res://") + QString::fromStdWString(relativeTo(rootOf()));
        }
        case 3: {
            const ProjectEntry* p = registry_.active();
            if (!p) return {};
            std::vector<std::wstring> roots;
            for (const auto& s : p->sources) roots.push_back(platform::canonicalPath(s, false).value_or(s));
            auto& repo = const_cast<MetadataRepository&>(metadata_repo_);
            return QString::fromStdString(CreditsBuilder::creditLineFor(a, roots, repo.getAssetOriginsMap(p->id),
                                                                        repo.listSourcePacks(p->id), repo.getAssetCreditOverrides(p->id)));
        }
        case 4: {
            // Original Source file a Workspace copy came from (B6); Source assets are their own original.
            if (a.scope == ScopeKind::Source) return QString::fromStdWString(a.path);
            const ProjectEntry* p = registry_.active();
            if (!p) return {};
            auto& repo = const_cast<MetadataRepository&>(metadata_repo_);
            if (auto o = repo.getAssetOrigin(p->id, a.path)) return QString::fromStdWString(o->source_path);
            return {};
        }
        default:
            return {};
    }
}

void MainWindow::actionCopyReference(int kind) {
    const auto selected = grid_panel_->selectedAssets();
    if (selected.empty()) return;
    QStringList lines;
    for (const auto& a : selected) {
        const QString t = referenceTextFor(a, kind);
        if (!t.isEmpty() && (kind != 3 || !lines.contains(t))) lines << t;
    }
    if (lines.isEmpty()) {
        setStatusMessage(kind == 3 ? QStringLiteral("No credit information recorded — use “Pack Info & License” on the Source pack.")
                                   : QStringLiteral("Nothing to copy."));
        return;
    }
    ignore_clipboard_signal_ = true;
    QApplication::clipboard()->setText(lines.join(QLatin1Char('\n')));
    ignore_clipboard_signal_ = false;
    setStatusMessage(QStringLiteral("Copied %1 reference(s).").arg(lines.size()));
}

void MainWindow::actionEditPackInfo(const std::wstring& source_root) {
    const ProjectEntry* p = registry_.active();
    if (!p || source_root.empty()) return;
    SourcePackInfo info = metadata_repo_.getSourcePack(p->id, source_root).value_or(SourcePackInfo{});
    info.root = source_root;
    if (info.pack_name.empty()) info.pack_name = std::filesystem::path(source_root).filename().string();
    auto edited = PackInfoDialog::edit(this, info, tokens_);
    if (!edited) return;
    std::string err;
    if (!metadata_repo_.upsertSourcePack(p->id, *edited, &err)) {
        NoticeDialog::showNotice(this, QStringLiteral("Pack Info"), QString::fromStdString(err), tokens_);
        return;
    }
    setStatusMessage(QStringLiteral("Saved pack info for %1.").arg(QString::fromStdString(edited->pack_name)));
}

void MainWindow::actionEditPackInfoForAsset(AssetId asset_id) {
    const AssetEntry* a = grid_model_->assetById(asset_id);
    if (!a) return;
    actionEditPackInfo(sourceRootOf(a->path));
}

void MainWindow::actionEditAssetCredits(AssetId asset_id) {
    const ProjectEntry* p = registry_.active();
    const AssetEntry* a = grid_model_->assetById(asset_id);
    if (!p || !a) return;
    std::vector<std::wstring> roots;
    for (const auto& s : p->sources) roots.push_back(platform::canonicalPath(s, false).value_or(s));
    // Placeholders show what the pack alone gives this asset.
    const ResolvedCredit pack_only = CreditsBuilder::resolve(*a, roots, metadata_repo_.getAssetOriginsMap(p->id), metadata_repo_.listSourcePacks(p->id));
    AssetCreditOverride cur = metadata_repo_.getAssetCreditOverride(p->id, a->path).value_or(AssetCreditOverride{});
    cur.asset_path = a->path;
    auto edited = AssetCreditDialog::edit(this, QString::fromStdWString(a->name), cur, pack_only);
    if (!edited) return;
    edited->asset_path = a->path;
    std::string err;
    if (!metadata_repo_.setAssetCreditOverride(p->id, *edited, &err)) {
        NoticeDialog::showNotice(this, QStringLiteral("Credits"), QString::fromStdString(err), tokens_);
        return;
    }
    setStatusMessage(edited->empty() ? QStringLiteral("%1 uses its pack's credits again.").arg(QString::fromStdWString(a->name))
                                     : QStringLiteral("Saved credits for %1.").arg(QString::fromStdWString(a->name)));

}

void MainWindow::actionShowOrigin(AssetId asset_id) {
    const ProjectEntry* p = registry_.active();
    const AssetEntry* a = grid_model_->assetById(asset_id);
    if (!p || !a) return;
    const auto origin = metadata_repo_.getAssetOrigin(p->id, a->path);
    if (!origin) {
        NoticeDialog::showNotice(this, QStringLiteral("Original Source"),
                                 QStringLiteral("No origin is recorded for this file. Origins are recorded for files "
                                                "copied into the Workspace with PixelTrunk 1.1 or later."),
                                 tokens_);
        return;
    }
    const auto snap = asset_index_.snapshot();
    const AssetEntry* src = snap ? snap->findAssetByPath(origin->source_path) : nullptr;
    if (!src) {
        NoticeDialog::showNotice(this, QStringLiteral("Original Source"),
                                 QStringLiteral("Copied from:\n%1\n\nThat file is not in a linked Source right now.")
                                     .arg(QString::fromStdWString(origin->source_path)),
                                 tokens_);
        return;
    }
    active_scope_ = ScopeKind::Source;
    sidebar_->setScopeMode(active_scope_);
    virtual_view_ = {};
    all_assets_mode_ = false;
    current_folder_id_ = src->folder_id;
    syncAllPresentations({}, {src->path});
    setStatusMessage(QStringLiteral("Original: %1").arg(QString::fromStdWString(origin->source_path)));
}

void MainWindow::actionExportCredits(const std::wstring& output_path) {
    const ProjectEntry* p = registry_.active();
    const auto snap = asset_index_.snapshot();
    if (!p || !snap) return;
    // Selection, or every Workspace asset (what ships with the game) when nothing is selected.
    const auto selected_ids = grid_panel_->selectedAssetIds();
    std::vector<const AssetEntry*> assets;
    if (!selected_ids.empty()) {
        for (AssetId id : selected_ids) {
            if (const AssetEntry* a = snap->findAsset(id)) assets.push_back(a);
        }
    } else {
        for (const auto& a : snap->assets) {
            if (a.scope == ScopeKind::Workspace) assets.push_back(&a);
        }
    }
    std::wstring out_path = output_path;
    CreditsFormat fmt = CreditsFormat::Markdown;
    if (out_path.empty()) {
        QString selected_filter;
        const QString start = QString::fromStdWString(p->workspace + platform::nat(L"\\CREDITS.md"));
        const QString chosen = QFileDialog::getSaveFileName(
            this, QStringLiteral("Export Credits"), start,
            QStringLiteral("Markdown (*.md);;Plain text (*.txt);;CSV (*.csv)"), &selected_filter);
        if (chosen.isEmpty()) return;
        out_path = platform::normalizeSeparators(chosen.toStdWString());
    }
    const std::wstring lower = platform::caseFold(out_path);
    if (lower.ends_with(L".csv")) fmt = CreditsFormat::Csv;
    else if (lower.ends_with(L".txt")) fmt = CreditsFormat::PlainText;

    std::vector<std::wstring> roots;
    for (const auto& s : p->sources) roots.push_back(platform::canonicalPath(s, false).value_or(s));
    const auto report = CreditsBuilder::build(assets, roots, metadata_repo_.getAssetOriginsMap(p->id),
                                              metadata_repo_.listSourcePacks(p->id), fmt, p->name,
                                              platform::currentUtcIso8601().substr(0, 10), metadata_repo_.getAssetCreditOverrides(p->id));
    std::string err;
    if (!platform::atomicWriteFile(out_path, report.text, &err)) {
        NoticeDialog::showNotice(this, QStringLiteral("Export Credits"), QString::fromStdString(err), tokens_);
        return;
    }
    QString msg = QStringLiteral("Credits written for %1 asset(s): %2 attributed.")
                      .arg(report.asset_count)
                      .arg(report.attributed_count);
    if (!report.packs_missing_info.empty()) {
        msg += QStringLiteral(" %1 pack(s) still need licence info.").arg(report.packs_missing_info.size());
    }
    if (!report.unknown_origin.empty()) {
        msg += QStringLiteral(" %1 file(s) have no recorded Source.").arg(report.unknown_origin.size());
    }
    setStatusMessage(msg);
}

LibraryHealthData MainWindow::collectLibraryHealth() const {
    LibraryHealthData d;
    const auto snap = asset_index_.snapshot();
    if (snap) {
        d.asset_count = snap->assets.size();
        d.folder_count = snap->folders.size() > 0 ? snap->folders.size() - 1 : 0;
        for (const auto& a : snap->assets) {
            if (a.decode_failed.load()) {
                ++d.decode_failures;
                if (d.broken_files.size() < 25) d.broken_files.push_back(a.path);
            }
            if (a.online_only) ++d.online_only;
            if (!a.header_probed.load() && !a.online_only) ++d.not_yet_probed;
        }
        for (const auto& f : snap->folders) {
            if (f.is_root && !f.available && !f.path.empty()) d.unavailable_roots.push_back(f.path);
        }
    }
    d.diagnostics = last_scan_diag_;
    d.cache = const_cast<LibraryCache&>(library_cache_).stats();
    d.log_path = platform::diagnosticsLogPath();
    return d;
}

void MainWindow::actionLibraryHealth() {
    switch (LibraryHealthDialog::show(this, collectLibraryHealth(), tokens_)) {
        case LibraryHealthDialog::Action::Rescan:
            requestAsyncProjectScan();
            setStatusMessage(QStringLiteral("Rescanning library…"));
            break;
        case LibraryHealthDialog::Action::ClearCache:
            actionClearCache();
            break;
        case LibraryHealthDialog::Action::OpenLogFolder:
            if (const std::wstring log = platform::diagnosticsLogPath(); !log.empty()) platform::revealInExplorer(log);
            break;
        case LibraryHealthDialog::Action::None:
            break;
    }
}

void MainWindow::actionClearCache() {
    thumbnails_.cancelPending();
    thumbnails_.clearCache();
    std::string err;
    if (!library_cache_.clear(&err)) {
        NoticeDialog::showNotice(this, QStringLiteral("Clear Cache"), QString::fromStdString(err), tokens_);
        return;
    }
    grid_panel_->view()->viewport()->update();
    grid_panel_->scheduleViewportThumbnails();
    setStatusMessage(QStringLiteral("Thumbnail cache cleared."));
}

bool MainWindow::requirePro(ProFeature f) {
    if (featureAvailable(f)) return true;
    NoticeDialog::showNotice(this, QStringLiteral("Available in PixelTrunk Pro"),
                             QStringLiteral("%1 is part of PixelTrunk Pro, the advanced workflow edition for game developers.\n\n"
                                            "Free keeps everything for organizing assets: 3D and audio previews, the extra game formats, "
                                            "importing and exporting.").arg(QString::fromLatin1(proFeatureName(f))),
                             tokens_);
    return false;
}

}  // namespace iao::ui
