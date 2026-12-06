#pragma once

#include "core/asset_index.hpp"

#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace iao {

// N9: named export profiles. A profile is a list of rules; each asset goes to the FIRST rule whose search
// matches it (the same search syntax as the search box: `in:ui ext:png`, `is:audio`, `#character` …).
// One run can send UI icons to one folder and character art to another, and reports every file it wrote.
enum class ProfileConflict : std::uint8_t { KeepBoth, Replace, Skip };

struct ExportProfileRule {
    std::string match;              // search query; empty matches everything
    std::wstring destination;       // folder
    bool keep_folders = false;
    std::wstring rename_pattern;    // optional, e.g. L"ico_{name}" (batch-rename tokens)
    ProfileConflict on_conflict = ProfileConflict::KeepBoth;
};

struct ExportProfile {
    std::string name;
    std::vector<ExportProfileRule> rules;
};

struct ProfileWrite {
    enum class Status : std::uint8_t { Written, Replaced, Renamed, Skipped, Failed };
    std::wstring source;
    std::wstring target;
    int rule = -1;
    Status status = Status::Written;
    std::string error;
};

struct ProfileRunReport {
    std::vector<ProfileWrite> writes;
    std::vector<std::wstring> unmatched;   // assets no rule took
    std::vector<int> per_rule;             // how many assets each rule took
    std::size_t written = 0, skipped = 0, failed = 0;
    std::string summary() const;
};

// `relative_folder(a)` gives the asset's folder below its Workspace/Source root (for keep_folders).
// With dry_run nothing is written; the report shows what would happen.
ProfileRunReport runExportProfile(const ExportProfile& profile, const std::vector<const AssetEntry*>& assets,
                                  const std::function<std::wstring(const AssetEntry&)>& relative_folder, bool dry_run);

// Profiles per project in <data>\export_profiles.json.
class ExportProfileStore {
public:
    explicit ExportProfileStore(std::wstring file) : file_(std::move(file)) { load(); }
    std::vector<ExportProfile> profilesFor(const std::string& project_id) const;
    void setProfiles(const std::string& project_id, std::vector<ExportProfile> profiles);
    bool save(std::string* error_out = nullptr) const;

private:
    void load();
    std::wstring file_;
    mutable std::mutex mutex_;
    std::map<std::string, std::vector<ExportProfile>> by_project_;
};

}  // namespace iao
