#pragma once

#include "core/types.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace iao {

struct ProjectEntry {
    std::string id;
    std::string name;
    std::wstring workspace;
    std::vector<std::wstring> sources;
    std::wstring last_folder;
    std::string last_mode = "workspace";  // "workspace" or "source"
    std::optional<std::wstring> last_source;
    std::string created_at;
    std::string last_opened;
    std::optional<FileIdentity> workspace_identity;
};

class ProjectRegistry {
public:
    using UnresolvedRecoveryCheck = std::function<bool(const std::wstring& workspace, const std::string& project_id)>;

    explicit ProjectRegistry(std::wstring registry_path = {});

    const std::wstring& path() const noexcept { return path_; }
    std::wstring dataDirectory() const;
    const std::vector<ProjectEntry>& projects() const noexcept { return projects_; }
    const std::string& activeId() const noexcept { return active_id_; }
    const std::string& loadError() const noexcept { return load_error_; }

    bool load(std::string* error_out = nullptr);
    bool save(std::string* error_out = nullptr);

    const ProjectEntry* get(std::string_view project_id) const noexcept;
    ProjectEntry* getMutable(std::string_view project_id) noexcept;
    const ProjectEntry* active() const noexcept;

    std::optional<ProjectEntry> create(
        std::string_view name,
        std::wstring_view workspace,
        const std::vector<std::wstring>& sources = {},
        std::string* error_out = nullptr);

    std::optional<std::wstring> addSource(
        std::string_view project_id,
        std::wstring_view source_dir,
        std::string* error_out = nullptr);

    std::optional<std::wstring> reconnectSource(
        std::string_view project_id,
        std::wstring_view old_source,
        std::wstring_view new_source,
        std::string* error_out = nullptr);

    bool removeSource(
        std::string_view project_id,
        std::wstring_view source_dir,
        std::string* error_out = nullptr);

    bool renameProject(
        std::string_view project_id,
        std::string_view new_name,
        std::string* error_out = nullptr);

    const ProjectEntry* activate(
        std::string_view project_id,
        std::string* error_out = nullptr);

    bool removeProject(
        std::string_view project_id,
        bool reviewed_unresolved = false,
        const UnresolvedRecoveryCheck& has_pending_recovery = nullptr,
        std::string* error_out = nullptr);

    bool updateView(
        std::string_view project_id,
        std::string_view mode,
        std::wstring_view folder,
        const std::optional<std::wstring>& source = std::nullopt,
        std::string* error_out = nullptr);

    // Navigation state (last folder / mode) changes on every folder click. Writing projects.json with a
    // FlushFileBuffers on each click stalled the GUI on slower disks, so view updates are only marked
    // dirty here and persisted by flushPendingView() (debounced by the UI, and on exit). Any other save()
    // persists the pending view state too.
    void updateViewDeferred(
        std::string_view project_id,
        std::string_view mode,
        std::wstring_view folder,
        const std::optional<std::wstring>& source = std::nullopt);
    bool hasPendingView() const noexcept { return view_dirty_; }
    bool flushPendingView(std::string* error_out = nullptr);

    std::optional<std::wstring> validateSourceCandidate(
        std::wstring_view source_dir,
        std::wstring_view project_workspace,
        const std::vector<std::wstring>& existing_sources,
        std::string* error_out = nullptr) const;

    std::optional<std::wstring> validateWorkspaceCandidate(
        std::wstring_view workspace_dir,
        std::string_view exclude_project_id,
        bool require_exists = true,
        std::string* error_out = nullptr) const;

    std::optional<std::wstring> reconnectWorkspace(
        std::string_view project_id,
        std::wstring_view new_workspace,
        std::string* error_out = nullptr);

    // PT-AUD-005: restore Workspace-related fields of an existing project from a prior snapshot
    // (used to roll back a reconnect/rename whose metadata rekey failed). No path validation.
    bool restoreWorkspaceSnapshot(const ProjectEntry& snapshot, std::string* error_out = nullptr);

    bool updateWorkspaceIdentity(
        std::string_view project_id,
        const FileIdentity& identity,
        std::string* error_out = nullptr);

    static std::optional<std::wstring> findSuggestedWorkspaceByIdentity(
        std::wstring_view old_workspace,
        const FileIdentity& expected_identity);

private:
    std::wstring path_;
    std::vector<ProjectEntry> projects_;
    std::string active_id_;
    std::string load_error_;
    bool view_dirty_ = false;
};

}  // namespace iao
