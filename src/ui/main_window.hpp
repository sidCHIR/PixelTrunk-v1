#pragma once

#include "core/asset_index.hpp"
#include "core/data_migrator.hpp"
#include "core/directory_scanner.hpp"
#include "core/filesystem_engine.hpp"
#include "core/filesystem_watcher.hpp"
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
#include "ui/dialogs.hpp"
#include "ui/filter_bar.hpp"
#include "ui/inspector.hpp"
#include "ui/presentation_models.hpp"
#include "ui/sidebar.hpp"
#include "ui/theme.hpp"

#include <QLabel>
#include <QMainWindow>
#include <QProgressBar>
#include <QPushButton>
#include <QSlider>
#include <QSplitter>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace iao::ui {

struct AppStartupOptions {
    std::wstring data_dir;
    std::wstring projects_file;
    std::wstring prefs_file;
    bool allow_rc62_import_prompt = true;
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
    void requestAsyncProjectScan(const std::vector<std::wstring>& select_paths_after = {});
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

    AppStartupOptions startup_opts_;
    std::wstring data_dir_;
    PreferencesStore prefs_store_;
    ProjectRegistry registry_;
    MetadataRepository metadata_repo_;
    AssetIndex asset_index_;
    ThumbnailPipeline thumbnails_;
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

    // Top bar widgets
    QLabel* top_logo_ = nullptr;
    QPushButton* btn_new_folder_ = nullptr;
    QPushButton* btn_undo_ = nullptr;
    QPushButton* btn_actions_ = nullptr;
    QPushButton* btn_theme_cycle_ = nullptr;
    QPushButton* btn_appearance_ = nullptr;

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
