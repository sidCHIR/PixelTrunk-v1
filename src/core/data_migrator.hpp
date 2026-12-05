#pragma once

#include <string>
#include <vector>

namespace iao {

struct MigrationSummary {
    bool ok = false;
    int imported_projects = 0;
    int imported_databases = 0;
    bool imported_preferences = false;
    std::string message;
    std::vector<std::string> warnings;
};

class DataMigrator {
public:
    // Non-destructively imports projects.json, preferences_v09.json, and metadata/*.db
    // from an existing Python v0.9 RC6.2 data directory into an isolated Native data directory.
    // Opens source files strictly read-only; never modifies or deletes RC6.2 files.
    static MigrationSummary importFromRc62Directory(
        const std::wstring& rc62_data_dir,
        const std::wstring& native_data_dir,
        bool check_live_python_mutex = true);
};

}  // namespace iao
