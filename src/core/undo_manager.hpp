#pragma once

#include "core/filesystem_engine.hpp"
#include "core/recovery_journal.hpp"
#include "core/types.hpp"

#include <cstddef>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace iao {

enum class UndoOpKind : std::uint8_t {
    Copy = 0,
    NewFolder,
    Rename,
    Move,
    FolderRename,
    FolderMove,
    ManagedDelete,
    HideLibrary,
};

struct UndoOperation {
    UndoOpKind kind = UndoOpKind::Copy;
    std::string label;

    // Copy
    std::vector<UndoableCopyItem> copy_items;

    // NewFolder
    std::wstring folder_path;
    FileIdentity folder_identity;

    // Rename / Move
    std::vector<UndoableRenameOrMoveItem> relocate_items;

    // FolderRename / FolderMove
    std::wstring original_dir;
    std::wstring current_dir;
    FolderTreeSnapshot folder_tree;

    // ManagedDelete
    std::vector<std::string> journal_batch_ids;

    // HideLibrary
    std::vector<std::wstring> hidden_paths;
};

class UndoManager {
public:
    UndoManager() = default;

    void recordCopy(std::string_view project_id, std::vector<UndoableCopyItem> items);
    void recordNewFolder(std::string_view project_id, std::wstring folder_path, const FileIdentity& identity);
    void recordRename(std::string_view project_id, std::vector<UndoableRenameOrMoveItem> items);
    void recordMove(std::string_view project_id, std::vector<UndoableRenameOrMoveItem> items);
    void recordFolderRename(
        std::string_view project_id,
        std::wstring original_dir,
        std::wstring current_dir,
        FolderTreeSnapshot tree);
    void recordFolderMove(
        std::string_view project_id,
        std::wstring original_dir,
        std::wstring current_dir,
        FolderTreeSnapshot tree);
    void recordManagedDelete(std::string_view project_id, std::vector<std::string> batch_ids);
    void recordHideLibrary(std::string_view project_id, std::vector<std::wstring> hidden_paths);

    bool canUndo(std::string_view project_id) const;
    std::size_t undoCount(std::string_view project_id) const;
    std::string peekUndoLabel(std::string_view project_id) const;

    void clearProject(std::string_view project_id);
    void clearAll();

    // Execute chronological LIFO undo for the active project
    OperationOutcome undoLast(
        const ProjectRootsContext& ctx,
        DurableRecoveryJournal& journal,
        const EngineProgressSink* progress = nullptr);

private:
    OperationOutcome executeUndoCopy(UndoOperation& op, const ProjectRootsContext& ctx);
    OperationOutcome executeUndoNewFolder(UndoOperation& op, const ProjectRootsContext& ctx);
    OperationOutcome executeUndoRename(
        UndoOperation& op,
        const ProjectRootsContext& ctx,
        DurableRecoveryJournal& journal,
        const EngineProgressSink* progress,
        std::vector<std::pair<std::wstring, FileIdentity>>* restored_identities);
    OperationOutcome executeUndoMove(
        UndoOperation& op,
        const ProjectRootsContext& ctx,
        DurableRecoveryJournal& journal,
        const EngineProgressSink* progress,
        std::vector<std::pair<std::wstring, FileIdentity>>* restored_identities);
    OperationOutcome executeUndoFolderRelocate(
        UndoOperation& op,
        const ProjectRootsContext& ctx,
        DurableRecoveryJournal& journal,
        std::vector<std::pair<std::wstring, FileIdentity>>* restored_identities);
    OperationOutcome executeUndoManagedDelete(
        UndoOperation& op,
        const ProjectRootsContext& ctx,
        DurableRecoveryJournal& journal,
        std::vector<std::pair<std::wstring, FileIdentity>>* restored_identities);

    void refreshPriorIdentitiesLocked(
        const std::string& project_id,
        const std::vector<std::pair<std::wstring, FileIdentity>>& restored_identities);

    mutable std::mutex mutex_;
    std::unordered_map<std::string, std::vector<UndoOperation>> stacks_;
};

}  // namespace iao
