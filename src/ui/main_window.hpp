#pragma once

#include "core/engine_link.hpp"
#include "core/library_ops.hpp"
#include "core/engine_sync.hpp"
#include "core/edition.hpp"
#include "core/export_profiles.hpp"
#include <map>
#include <memory>
#include <QTimer>

#include "core/asset_index.hpp"
#include "core/data_migrator.hpp"
#include "core/directory_scanner.hpp"
#include "core/filesystem_engine.hpp"
#include "core/filesystem_watcher.hpp"
#include "core/header_probe_service.hpp"
#include "core/incremental_scan.hpp"
#include "core/library_cache.hpp"
#include "core/metadata_repository.hpp"
#include "core/operation_coordinator.hpp"
#include "core/preferences_store.hpp"
#include "core/project_registry.hpp"
#include "core/recovery_journal.hpp"
#include "core/thumbnail_pipeline.hpp"
#include "core/undo_manager.hpp"
#include "platform/windows_platform.hpp"
#include "ui/asset_grid.hpp"
#include "ui/breadcrumbs.hpp"
#include "ui/command_bar.hpp"
#include "ui/dialogs.hpp"
#include "ui/feature_dialogs.hpp"
#include "ui/filter_bar.hpp"
#include "ui/inspector.hpp"
#include "ui/presentation_models.hpp"
#include "ui/quick_look.hpp"
#include "ui/sidebar.hpp"
#include "ui/theme.hpp"

#include <QLabel>
#include <QMainWindow>
#include <QProgressBar>
#include <QPushButton>
#include <QSlider>
#include <QSplitter>
#include <QTimer>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace iao::ui {

class SelectionBar;
class FloatingBrowser;
class SmartSearchController;
class SmartSearchDialog;

struct AppStartupOptions {
    std::wstring data_dir;
    std::wstring projects_file;
    std::wstring prefs_file;
    bool allow_rc62_import_prompt = true;
    bool enable_persistent_cache = true;  // cache/library_cache.db (thumbnails + image metadata)
};

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(const AppStartupOptions& opts = {}, QWidget* parent = nullptr);
    ~MainWindow() override;

    // Subsystem accessors (used by integration tests & benchmark harness)
    ProjectRegistry& projectRegistry() noexcept { return registry_; }
    PreferencesStore& preferencesStore() noexcept { return prefs_store_; }
    MetadataRepository& metadataRepo() noexcept { return metadata_repo_; }
    AssetIndex& assetIndex() noexcept { return asset_index_; }
    ThumbnailPipeline& thumbnailPipeline() noexcept { return thumbnails_; }
    OperationCoordinator& coordinator() noexcept { return coordinator_; }
    UndoManager& undoManager() noexcept { return undo_manager_; }
    PendingCutManager& cutManager() noexcept { return cut_manager_; }

    AssetGridModel* gridModel() const noexcept { return grid_model_; }
    AssetGridPanel* gridPanel() const noexcept { return grid_panel_; }
    ExplorerSidebar* sidebar() const noexcept { return sidebar_; }
    BreadcrumbBar* breadcrumbBar() const noexcept { return breadcrumbs_; }
    FilterBar* filterBar() const noexcept { return filter_bar_; }
    InspectorPanel* inspectorPanel() const noexcept { return inspector_; }
    const ThemeTokens& themeTokens() const noexcept { return tokens_; }

    bool createAndActivateProject(
        std::string_view name,
        std::wstring_view workspace,
        const std::vector<std::wstring>& sources = {},
        std::string* error_out = nullptr);

    void activateProjectById(const std::string& project_id, bool async_scan = true);
    // Explicit scans (project switch, own operations) supersede an in-flight scan. Watcher-triggered scans
    // never cancel one: they coalesce into a single follow-up scan, so a continuous stream of external
    // changes (e.g. Explorer copying 1,000 files) can no longer starve the scanner indefinitely.
    enum class ScanTrigger { Explicit, Watcher };
    void requestAsyncProjectScan(
        const std::vector<std::wstring>& select_paths_after = {},
        ScanTrigger trigger = ScanTrigger::Explicit);
    bool isScanInFlight() const noexcept { return scan_in_flight_; }
    std::uint64_t incrementalScanCount() const noexcept { return incremental_scans_; }
    std::uint64_t fullScanCount() const noexcept { return full_scans_; }
    const ScanDiagnostics& lastScanDiagnostics() const noexcept { return last_scan_diag_; }
    HeaderProbeService& headerProbeService() noexcept { return header_probe_; }
    LibraryCache& libraryCache() noexcept { return library_cache_; }
    void refreshCurrentProjectSync(const std::vector<std::wstring>& select_paths_after = {});
    void refreshMetadataOnly();

    void applyPreferences(const UserPreferences& prefs, bool persist = true);
    void setCustomTrashFunction(platform::TrashFunction fn) { custom_trash_fn_ = std::move(fn); }

    // Direct action slots (bound to menus, buttons, and shortcuts)
    void actionNewProject();
    void actionRenameProject();
    void actionImportFromRc62();
    void actionRemoveProject();
    void actionAddSourceFolder();
    void actionAddCloudSource();
    void actionBackupToCloud();
    void actionLinkEngine();
    void actionSendToEngine(const std::wstring& engine_root, const std::vector<std::wstring>& explicit_paths = {});  // empty root = default engine
    // .blend -> Unreal-ready FBX with the user's Blender. Empty paths: the selected .blend files. engine_root: preselect
    // that Unreal project as the destination.
    void finishRestore(const BackupManifest& m, const std::wstring& workspace, const OperationOutcome& out);
    void actionConvertBlendForUnreal(std::vector<std::wstring> blend_paths = {}, const std::wstring& engine_root = {});
    void showEngineMenu(const std::wstring& engine_root, const QPoint& global_pos);
    void refreshEngines();
    void runTool(const QString& id);
    void actionOpenInEditor(bool choose_editor);
    void actionRestoreFromBackup(const QString& preset_dir = {}, const QString& preset_target = {});
    // The project backup behind "Back up to a folder…" (actionBackupToCloud asks for the folder first). Runs on the
    // operation coordinator; the outcome shows in the status bar.
    void backupProjectToFolder(const std::wstring& destination_root, bool include_workspace_files);
    void actionBrowseOnlineDrive();
    void updateOriginInfo();
    void actionReleaseAudit();
    void actionExport();
    void actionExportProfiles();
    void actionSmartSearch(const std::wstring& like_path);
    void feedSmartSearch(const std::shared_ptr<const IndexSnapshot>& snap);
    void syncIndexingStatus();
    void syncOfflineRoots();
    EngineSyncStore& engineSync(const std::string& project_id);
    void runEngineSync(bool interactive, bool quiet_if_nothing);
    void showSyncStatus();
    void actionOnlineBackup();
    void revealAssetInLibrary(const std::wstring& path);
    void registerGlobalHotkey();
    bool requirePro(ProFeature f);
    FloatingBrowser* floatingBrowser() const noexcept { return floating_; }
    void showRecent(RecentKind kind);
    void showMissingCredits();
    void showPathSet(const std::vector<std::wstring>& paths, const std::string& label);
    void showTrayMenu();
    void syncTrayButton();
    const std::vector<std::wstring>& trayPaths() const noexcept { return tray_paths_; }
    const EngineLinkStore& engineLinks() const noexcept { return engine_links_; }
    void addSourceFolderAt(const std::wstring& path);
    void showProjectSwitcher();
    void syncProjectButton();
    void actionReconnectSource(const std::wstring& old_source);
    void actionRemoveSourceReference(const std::wstring& source_path);
    void actionRenameWorkspace();
    void actionReconnectWorkspace();

    void actionNewFolder(FolderId explicit_parent_id = kInvalidFolderId);
    void actionRenameSelectedAsset();
    void actionBatchRenameSelected();
    void actionCopySelected();
    void actionCutSelected();
    void actionCancelCut();
    void actionPaste(FolderId explicit_dest_id = kInvalidFolderId);
    void actionDeleteSelected();
    void actionUndo();

    void actionRenameFolder(FolderId folder_id);
    void actionCutFolder(FolderId folder_id);
    void actionHideFolderFromLibrary(FolderId folder_id);
    void actionDeleteOrRecycleFolder(FolderId folder_id);

    void actionDropExternalFiles(FolderId target_folder_id, const std::vector<std::wstring>& local_paths);
    void actionScanDuplicates();
    void actionExportCsv();
    void actionBackupMetadata();
    void actionManageHiddenItems();
    void actionRestoreMetadata();
    void actionCycleTheme();
    void actionOpenAppearanceDialog();
    void actionOpenAboutDialog();

    void bringToFrontAndRestore();

    // v1.1 features
    void actionQuickLook();
    void actionOpenExternally();
    void actionFindSimilar(AssetId reference_id);
    void actionCopyReference(int kind);  // 0 full, 1 project-relative, 2 Godot res://, 3 credit line
    void actionEditPackInfo(const std::wstring& source_root);
    void actionEditPackInfoForAsset(AssetId asset_id);
    void actionEditAssetCredits(AssetId asset_id);
    void actionShowOrigin(AssetId asset_id);
    void actionExportCredits(const std::wstring& output_path = {});  // empty: ask with a save dialog
    void actionLibraryHealth();
    void actionClearCache();
    QuickLookDialog* quickLookDialog() const noexcept { return quick_look_; }
    LibraryHealthData collectLibraryHealth() const;
    // Text for "Copy Reference" (exposed for tests).
    QString referenceTextFor(const AssetEntry& asset, int kind) const;
    std::wstring sourceRootOf(const std::wstring& path) const;
    // The asset's folder relative to its Workspace or Source root (what "keep structure" recreates in an engine).
    std::wstring relativeFolderInLibrary(const std::wstring& path) const;
    // Copies items into an engine project in the background. remember_sync: record source -> engine copy pairs for
    // Engine sync (off for generated files such as converted FBX).
    void submitEngineSend(const EngineLink& link, std::vector<EngineSendItem> items, std::vector<std::string> missing_deps, bool remember_sync,
                          QString lead_message = {});
    void syncAllPresentationsForTest() { syncAllPresentations(grid_panel_->selectedAssetIds()); }

protected:
    void closeEvent(QCloseEvent* event) override;
    bool nativeEvent(const QByteArray& eventType, void* message, qintptr* result) override;

private:
    void buildUi();
    void bindShortcuts();
    void syncAllPresentations(const std::vector<AssetId>& preserve_ids = {}, const std::vector<std::wstring>& select_paths = {});
    void syncTopAndStatusBars();
    void syncWatcherRoots();
    void showActionsDropdown();

public:
    // Opens maximised with a compact layout on small screens (handhelds, small laptops), centred otherwise.
    void showFittingScreen();
    bool isCompactScreen() const;

private:
    void setStatusMessage(const QString& msg);

    std::optional<ProjectRootsContext> currentRootsContext() const;
    std::unique_ptr<DurableRecoveryJournal> openActiveJournal() const;
    bool ensureRecoveryClearInteractive(DurableRecoveryJournal& journal);
    std::optional<FolderId> resolveTargetFolderId(FolderId explicit_id) const;
    bool clipboardHasLocalUrls(std::vector<std::wstring>* paths_out = nullptr, std::string* token_out = nullptr) const;
    void publishClipboardPaths(const std::vector<std::wstring>& paths, std::string_view cut_token = {});
    void onClipboardChanged();

    void joinScanThread();
    void shutdownBackgroundSubsystems();
    // Keeps the user in the same folder (by path) when a rescan renumbers FolderIds; falls back to the
    // nearest surviving ancestor when the folder itself disappeared.
    void remapNavigationTo(const IndexSnapshot& next);
    void onScanPublished(
        const std::shared_ptr<const IndexSnapshot>& snap,
        const std::wstring& remembered_folder,
        const std::vector<std::wstring>& select_paths_after,
        ScanDiagnostics diagnostics,
        bool metadata_changed_during_scan,
        qint64 elapsed_ms,
        bool incremental = false);
    void persistViewSoon();
    void probeUncachedHeadersInline(std::vector<ScannedAssetRaw>& assets);
    bool filtersNeedDecodedDims() const;

    AppStartupOptions startup_opts_;
    std::wstring data_dir_;
    PreferencesStore prefs_store_;
    ProjectRegistry registry_;
    EngineLinkStore engine_links_;
    MetadataRepository metadata_repo_;
    AssetIndex asset_index_;
    LibraryCache library_cache_;
    ThumbnailPipeline thumbnails_;
    HeaderProbeService header_probe_;
    FilesystemWatcher watcher_;
    OperationCoordinator coordinator_;
    UndoManager undo_manager_;
    PendingCutManager cut_manager_;
    platform::WorkspaceMutationLock workspace_lock_;
    platform::TrashFunction custom_trash_fn_;

    ThemeTokens tokens_;
    UserPreferences prefs_;

    // Navigation state
    ScopeKind active_scope_ = ScopeKind::Workspace;
    bool all_assets_mode_ = false;
    bool recursive_browsing_ = true;
    FolderId current_folder_id_ = kInvalidFolderId;
    VirtualViewState virtual_view_;

    bool ignore_clipboard_signal_ = false;
    bool shutting_down_ = false;

    // Background scan thread management
    std::atomic<std::uint64_t> scan_epoch_{0};
    std::atomic<bool> scan_cancel_flag_{false};
    std::mutex scan_thread_mutex_;
    std::thread scan_thread_;
    bool scan_in_flight_ = false;             // GUI thread only
    bool rescan_pending_ = false;             // GUI thread only
    std::vector<std::wstring> pending_change_paths_;  // watcher paths awaiting an incremental reconcile
    bool pending_change_overflow_ = false;            // a watcher buffer overflowed: next scan must be full
    std::uint64_t incremental_scans_ = 0;             // diagnostics / tests
    std::uint64_t full_scans_ = 0;
    std::atomic<std::uint64_t> metadata_epoch_{0};
    ScanDiagnostics last_scan_diag_;
    std::shared_ptr<const IndexSnapshot> presented_snap_;  // snapshot currently shown by the views
    QTimer view_persist_timer_;
    QTimer header_resync_timer_;
    QTimer similarity_progress_timer_;
    QuickLookDialog* quick_look_ = nullptr;

    // Top bar widgets
    QLabel* top_logo_ = nullptr;
    QPushButton* btn_new_folder_ = nullptr;
    QPushButton* btn_undo_ = nullptr;
    QPushButton* btn_actions_ = nullptr;
    QPushButton* btn_theme_cycle_ = nullptr;
    QPushButton* btn_appearance_ = nullptr;
    QPushButton* project_btn_ = nullptr;
    QPushButton* tray_btn_ = nullptr;
    QPushButton* btn_mini_ = nullptr;
    FloatingBrowser* floating_ = nullptr;
    bool hotkey_registered_ = false;
    std::map<std::string, std::unique_ptr<EngineSyncStore>> sync_stores_;
    std::unique_ptr<ExportProfileStore> export_profiles_;
    SmartSearchController* smart_ = nullptr;
    SmartSearchDialog* smart_dlg_ = nullptr;
    QWidget* index_box_ = nullptr;
    QLabel* index_lbl_ = nullptr;
    QPushButton* index_pause_btn_ = nullptr;
    QPushButton* index_stop_btn_ = nullptr;
    QPushButton* offline_btn_ = nullptr;
    QTimer index_status_timer_;
    QTimer offline_poll_timer_;
    bool index_stopped_ = false;
    bool scan_stopped_ = false;
    std::vector<std::wstring> offline_roots_;
    bool sync_running_ = false;
    QTimer auto_sync_timer_;
    static constexpr int kMiniBrowserHotkeyId = 0xB10;
    std::vector<std::wstring> tray_paths_;
    SelectionBar* selection_bar_ = nullptr;
    CommandBar* command_bar_ = nullptr;
    std::vector<AppCommand> buildCommands();
    void actionImportFiles();
    void updateHeaderStats();

    // Body 3-panel splitter & views
    QSplitter* main_splitter_ = nullptr;
    ExplorerSidebar* sidebar_ = nullptr;
    BreadcrumbBar* breadcrumbs_ = nullptr;
    FilterBar* filter_bar_ = nullptr;
    AssetGridModel* grid_model_ = nullptr;
    AssetGridPanel* grid_panel_ = nullptr;
    InspectorPanel* inspector_ = nullptr;

    // Bottom status bar widgets
    QLabel* status_message_ = nullptr;
    QLabel* op_progress_label_ = nullptr;
    QProgressBar* op_progress_bar_ = nullptr;
    QLabel* count_label_ = nullptr;
    QSlider* status_thumb_slider_ = nullptr;
    QLabel* status_thumb_lbl_ = nullptr;
    bool updating_thumb_slider_ = false;
};

}  // namespace iao::ui
