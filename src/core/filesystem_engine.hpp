#pragma once

#include "core/rename_pattern.hpp"

#include "core/asset_index.hpp"
#include "core/recovery_journal.hpp"
#include "core/types.hpp"
#include "platform/windows_platform.hpp"

#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace iao {

struct ProjectRootsContext {
    std::string project_id;
    std::wstring workspace_root;              // Canonical normalized path
    std::vector<std::wstring> source_roots;   // Canonical normalized accessible source roots

    ItemScopeClass classifyExisting(
        std::wstring_view raw_path,
        std::wstring* canonical_out = nullptr,
        std::wstring* owning_root_out = nullptr,
        std::string* error_out = nullptr) const;

    ItemScopeClass classifyTargetDestinationDir(
        std::wstring_view raw_dir,
        std::wstring* canonical_dir_out = nullptr,
        std::wstring* owning_root_out = nullptr,
        std::string* error_out = nullptr) const;
};

struct PendingCutEntry {
    std::wstring path;
    std::wstring path_cf;
    ScopeKind scope = ScopeKind::Workspace;
    FileIdentity identity;
};

struct FolderTreeSnapshot {
    // Key: relative normalized path ("." for root dir, "sub\\a.png" for children)
    std::unordered_map<std::wstring, FileIdentity> entries;
    std::vector<std::wstring> relative_files;  // Non-directory relative paths for metadata updates

    std::string toJson() const;
    static std::optional<FolderTreeSnapshot> fromJson(std::string_view json_utf8);
};

struct PendingFolderCut {
    std::wstring path;
    std::wstring path_cf;
    ScopeKind scope = ScopeKind::Workspace;
    FolderTreeSnapshot tree;
    std::string token;
};

class PendingCutManager {
public:
    static constexpr const char* kCutMimeType = "application/x-indie-asset-organizer-cut-token";

    void clear() noexcept;

    bool beginFileCut(
        const std::vector<std::wstring>& paths,
        const ProjectRootsContext& ctx,
        std::string* error_out = nullptr);

    bool beginFolderCut(
        std::wstring_view folder_path,
        const ProjectRootsContext& ctx,
        std::string* error_out = nullptr);

    bool hasFileCut() const noexcept { return !token_.empty() && !files_.empty(); }
    bool hasFolderCut() const noexcept { return folder_cut_.has_value(); }
    bool hasAnyCut() const noexcept { return hasFileCut() || hasFolderCut(); }

    const std::string& token() const noexcept { return token_; }
    const std::vector<PendingCutEntry>& files() const noexcept { return files_; }
    const std::optional<PendingFolderCut>& folderCut() const noexcept { return folder_cut_; }

    bool matchesFileClipboard(std::string_view clip_token, const std::vector<std::wstring>& clip_paths) const;
    bool matchesFolderClipboard(std::string_view clip_token, const std::vector<std::wstring>& clip_paths) const;

    void markCompletedSources(const std::vector<std::wstring>& completed_or_unchanged_sources);
    std::unordered_set<std::wstring> pendingCutPathsCaseFolded() const;

private:
    std::string project_id_;
    std::string token_;
    std::vector<PendingCutEntry> files_;
    std::optional<PendingFolderCut> folder_cut_;
};

// Progress sink interface passed by OperationCoordinator into long-running engine calls
struct EngineProgressSink {
    std::function<void(std::int64_t total_files, std::uint64_t total_bytes)> onStartRunning;
    std::function<void(std::int64_t comp_delta, std::int64_t fail_delta, std::int64_t skip_delta, std::uint64_t bytes_delta, std::string_view current_item)> onAdvance;
    std::function<bool()> isCancelled;
};

struct CopyPreFlightPlan {
    std::wstring destination_dir;
    ScopeKind destination_scope = ScopeKind::Workspace;
    std::vector<std::wstring> eligible_sources;
    std::vector<std::pair<std::wstring, std::wstring>> collisions;  // (source, existing_dest)
    std::vector<FailedItemInfo> pre_errors;
    std::unordered_set<std::wstring> existing_dest_names_cf;
    std::uint64_t total_bytes = 0;
};

struct BatchRenamePreviewResult {
    bool valid = false;
    std::string error_message;
    std::vector<std::pair<std::wstring, std::wstring>> plan;  // (canonical_src, target)
    std::vector<std::string> preview_rows;
};

struct DuplicateItemRecord {
    std::wstring path;
    FileIdentity identity;
    std::string sha256_hex;
};

struct DuplicateScanResult {
    // Ordered SHA-256 -> >=2 identical Workspace files
    std::vector<std::pair<std::string, std::vector<DuplicateItemRecord>>> groups;
    std::vector<FailedItemInfo> errors;
};

struct UndoableCopyItem {
    std::wstring created_path;
    FileIdentity identity;
    std::string sha256_hex;
};

struct UndoableRenameOrMoveItem {
    std::wstring original_path;
    std::wstring current_path;
    FileIdentity current_identity;
    std::string sha256_hex;
};

// Plain-language reason for a failed file operation ("the destination drive is full"), from the OS message.
std::string friendlyFileError(const std::string& os_message);

class FilesystemEngine {
public:
    // Directory tree identity capture & verification (no-link traversal)
    static std::optional<FolderTreeSnapshot> captureFolderTree(
        std::wstring_view dir_path,
        std::string* error_out = nullptr);

    static bool verifyFolderTree(
        std::wstring_view dir_path,
        const FolderTreeSnapshot& expected,
        std::string* error_out = nullptr);

    // 1. Copy & Drop Import (Pre-Flight + Execution)
    static std::optional<CopyPreFlightPlan> planCopyOrImport(
        const std::vector<std::wstring>& input_paths,
        std::wstring_view destination_dir,
        const ProjectRootsContext& ctx,
        std::string* error_out = nullptr);

    static OperationOutcome executeCopyPlan(
        const CopyPreFlightPlan& plan,
        CollisionChoice collision_policy,
        std::vector<UndoableCopyItem>* out_undo_items = nullptr,
        const EngineProgressSink* progress = nullptr);

    // 2. Cut/Paste File Move (Same-volume MFT rename + Cross-volume CopyFile2/SHA-256/ADS)
    using CollisionPromptCallback = std::function<CollisionChoice(
        const std::wstring& dest_dir,
        const std::vector<std::pair<std::wstring, std::wstring>>& collisions)>;

    static OperationOutcome executeMoveFiles(
        const std::vector<PendingCutEntry>& cut_entries,
        std::wstring_view destination_dir,
        const ProjectRootsContext& ctx,
        DurableRecoveryJournal& journal,
        const CollisionPromptCallback& collision_cb,
        std::vector<UndoableRenameOrMoveItem>* out_undo_items = nullptr,
        const EngineProgressSink* progress = nullptr);

    // 3. Single Rename & Batch Rename
    static BatchRenamePreviewResult buildAndValidateBatchRename(
        const std::vector<std::wstring>& source_paths,
        std::wstring_view prefix,
        const ProjectRootsContext& ctx,
        const std::unordered_map<std::wstring, std::unordered_map<std::wstring, std::wstring>>* cached_dir_entries = nullptr);

    // v2 pattern rename ({name}, {n:03}, {w}x{h}, {folder}, {date}, find & replace, case).
    // `file_info` (optional, same order as source_paths) supplies dimensions / dates for {w} {h} {date}.
    static BatchRenamePreviewResult buildAndValidateBatchRenamePattern(
        const std::vector<std::wstring>& source_paths,
        const RenamePatternOptions& opts,
        const ProjectRootsContext& ctx,
        const std::unordered_map<std::wstring, std::unordered_map<std::wstring, std::wstring>>* cached_dir_entries = nullptr,
        const std::vector<RenameTokenValues>* file_info = nullptr);

    static OperationOutcome executeSingleFileRename(
        std::wstring_view source_path,
        std::wstring_view new_leaf_name,
        const ProjectRootsContext& ctx,
        DurableRecoveryJournal& journal,
        std::vector<UndoableRenameOrMoveItem>* out_undo_items = nullptr);

    static OperationOutcome executeBatchRename(
        const std::vector<std::pair<std::wstring, std::wstring>>& validated_plan,
        const ProjectRootsContext& ctx,
        DurableRecoveryJournal& journal,
        std::vector<UndoableRenameOrMoveItem>* out_undo_items = nullptr,
        const EngineProgressSink* progress = nullptr);

    // 4. Folder Operations (New Folder, Rename Folder, Same-Volume Folder Move)
    static OperationOutcome createNewFolder(
        std::wstring_view parent_dir,
        std::wstring_view folder_name,
        const ProjectRootsContext& ctx,
        FileIdentity* out_created_identity = nullptr);

    static OperationOutcome renameSubfolder(
        std::wstring_view folder_path,
        std::wstring_view new_name,
        const ProjectRootsContext& ctx,
        DurableRecoveryJournal& journal,
        FolderTreeSnapshot* out_tree_before = nullptr,
        std::string* out_batch_id = nullptr);

    static OperationOutcome renameWorkspaceRoot(
        std::wstring_view old_workspace,
        std::wstring_view new_leaf_name);

    static OperationOutcome moveSubfolder(
        const PendingFolderCut& folder_cut,
        std::wstring_view destination_parent_dir,
        const ProjectRootsContext& ctx,
        DurableRecoveryJournal& journal,
        std::string* out_batch_id = nullptr);

    // 5. Two-Mode Deletion: Managed Undoable Retention vs Windows Recycle Bin
    static OperationOutcome managedDeleteFiles(
        const std::vector<std::wstring>& workspace_files,
        const ProjectRootsContext& ctx,
        DurableRecoveryJournal& journal,
        std::vector<std::string>* out_journal_batch_ids = nullptr,
        const EngineProgressSink* progress = nullptr);

    static OperationOutcome managedDeleteFolder(
        std::wstring_view workspace_subfolder,
        const ProjectRootsContext& ctx,
        DurableRecoveryJournal& journal,
        std::string* out_journal_batch_id = nullptr);

    static OperationOutcome restoreManagedDeleteBatch(
        std::string_view batch_id,
        const ProjectRootsContext& ctx,
        DurableRecoveryJournal& journal);

    static OperationOutcome recycleFiles(
        const std::vector<std::wstring>& paths,
        const ProjectRootsContext& ctx,
        const platform::TrashFunction& custom_trash = nullptr,
        const EngineProgressSink* progress = nullptr);

    static OperationOutcome recycleSubfolder(
        std::wstring_view folder_path,
        const ProjectRootsContext& ctx,
        const platform::TrashFunction& custom_trash = nullptr);

    // 6. Workspace Duplicate Detection & Guarded Recycling
    static DuplicateScanResult scanWorkspaceDuplicates(
        const std::vector<std::wstring>& workspace_asset_paths,
        const EngineProgressSink* progress = nullptr);

    static std::vector<std::wstring> suggestedDuplicateSelection(const DuplicateScanResult& scan);

    static OperationOutcome recycleDuplicateSelection(
        const DuplicateScanResult& scan,
        const std::vector<std::wstring>& selected_paths,
        const ProjectRootsContext& ctx,
        const platform::TrashFunction& custom_trash = nullptr);

    // 7. UTF-8-BOM CSV Export
    static bool exportAssetsCsv(
        const std::vector<AssetEntry>& assets,
        std::wstring_view output_csv_path,
        std::string* error_out = nullptr);

    // Fast single-directory listing helper (case-folded name -> full canonical path)
    static std::unordered_map<std::wstring, std::wstring> enumerateDirectoryCaseFolded(std::wstring_view dir_path);
};

}  // namespace iao
