#pragma once

#include "core/asset_index.hpp"
#include "core/filesystem_engine.hpp"
#include "core/metadata_repository.hpp"

#include <atomic>
#include <functional>
#include <optional>
#include <string>
#include <map>
#include <vector>

namespace iao {

// ---------------------------------------------------------------- N8 rule-based organisation
struct OrgRule {
    enum class Condition : std::uint8_t { FolderContains, ExtensionIs, NameContains, TypeIs };
    enum class Action : std::uint8_t { AddTag, AddToCollection };
    Condition condition = Condition::FolderContains;
    std::string value;   // "Footsteps", "wav", "_icon", "audio|model|font|image"
    Action action = Action::AddTag;
    std::string target;  // tag name, or collection name (created if missing)
    bool enabled = true;
};

bool orgRuleMatches(const OrgRule& rule, const AssetEntry& asset);
std::vector<const AssetEntry*> orgRuleMatches(const OrgRule& rule, const std::vector<AssetEntry>& assets);
std::string orgRulesToJson(const std::vector<OrgRule>& rules);
std::vector<OrgRule> orgRulesFromJson(const std::string& json);
std::string describeOrgRule(const OrgRule& rule);

// ---------------------------------------------------------------- B15 restore a backup
struct BackupManifest {
    bool ok = false;
    std::string error;
    std::string project_name;
    std::string app_version;
    std::string created;
    std::wstring workspace_root;           // where the Workspace lived when backed up
    std::vector<std::wstring> linked_sources;
    bool includes_workspace_files = false;
    std::wstring backup_dir;
    // Format 2+: false when some Workspace files couldn't be copied at backup time (listed in failed_files).
    bool complete = true;
    std::vector<std::wstring> failed_files;
    // Format 2+: relative path ('/' separated) -> size and SHA-256 of each file as it was backed up.
    struct Checksum {
        std::uint64_t size = 0;
        std::string sha256;
    };
    std::map<std::wstring, Checksum> checksums;
};

BackupManifest readBackupManifest(const std::wstring& manifest_or_dir);

// Copies <backup>/Workspace/** into `target_workspace` (never overwrites; existing files are reported as skipped).
// With checksums in the manifest, every restored file is verified: a file whose content differs from what was backed
// up, or that the manifest lists but the backup no longer has, is reported in `failed`. The message always states
// failures and cancellation; it never reads as a full success when it wasn't one.
OperationOutcome restoreWorkspaceFiles(const BackupManifest& m, const std::wstring& target_workspace,
                                       const EngineProgressSink* progress = nullptr);

// ---------------------------------------------------------------- N12 search across projects
struct CrossProjectRoot {
    std::string project_id;
    std::string project_name;
    std::wstring root;
    bool is_source = false;
};

struct CrossProjectHit {
    std::string project_id;
    std::string project_name;
    std::wstring path;
    bool is_source = false;
    std::string matched;  // "name", "tag #enemy", "note"
};

// Walks every project's folders (names only, no decoding) and matches the words of `query` against file names,
// tags and notes. Stops early at `limit` hits or when `cancel` is set.
std::vector<CrossProjectHit> searchAcrossProjects(const std::vector<CrossProjectRoot>& roots, const std::string& query,
                                                  MetadataRepository& repo, std::size_t limit = 500,
                                                  const std::atomic<bool>* cancel = nullptr);

// ---------------------------------------------------------------- standard export
struct ExportItem {
    std::wstring source;
    std::wstring relative_folder;  // kept when ExportOptions::keep_folders
};

struct ExportOptions {
    std::wstring destination;        // a folder, or a .zip file when as_zip
    bool as_zip = false;
    bool keep_folders = true;
    bool convert_to_png = false;     // PSD / DDS / Aseprite / TGA … written as PNG (images only)
    bool include_dependencies = true;  // glTF buffers & textures, OBJ materials & maps
    std::string credits_markdown;    // written as CREDITS.md when not empty
};

// H4: what an export would write, before anything is written — every file with its place in the destination,
// whether it is a dependency pulled in by a model or scene, whether it is converted or renamed to avoid a clash,
// and the referenced files that could not be found.
struct ExportPlanEntry {
    std::wstring source;
    std::wstring relative_target;  // inside the destination folder or ZIP
    bool dependency = false;
    bool converts = false;
    bool renamed = false;          // " (2)" added because the name was taken
};
struct ExportPlan {
    std::vector<ExportPlanEntry> entries;
    std::vector<std::string> missing;
    std::uint64_t bytes = 0;
};
ExportPlan planExport(const std::vector<ExportItem>& items, const ExportOptions& opts);

// Copies (or zips) a selection, never overwriting existing files in a folder export.
OperationOutcome exportAssets(const std::vector<ExportItem>& items, const ExportOptions& opts, const EngineProgressSink* progress = nullptr);

}  // namespace iao
