#include "core/data_migrator.hpp"
#include "core/metadata_repository.hpp"
#include "core/preferences_store.hpp"
#include "core/project_registry.hpp"
#include "platform/single_instance.hpp"
#include "platform/windows_platform.hpp"

#include <QFile>
#include <filesystem>

namespace iao {

MigrationSummary DataMigrator::importFromRc62Directory(
    const std::wstring& rc62_data_dir,
    const std::wstring& native_data_dir,
    bool check_live_python_mutex) {
    MigrationSummary sum;
    const std::wstring src_dir = platform::normalizeSeparators(rc62_data_dir);
    const std::wstring dst_dir = platform::normalizeSeparators(native_data_dir);

    if (platform::equalsOrdinalIgnoreCase(src_dir, dst_dir)) {
        sum.message = "Source and destination data directories must be distinct.";
        return sum;
    }

    if (check_live_python_mutex &&
        platform::equalsOrdinalIgnoreCase(src_dir, platform::defaultPythonRc62DataDirectory()) &&
        platform::SingleInstanceGuard::isPythonRc62InstanceRunning()) {
        sum.message = "Close the running Python Indie Asset Organizer v0.9 instance before importing a snapshot.";
        return sum;
    }

    std::string err;
    if (!platform::verifyNoReparseAncestors(src_dir, &err) ||
        !platform::verifyNoReparseAncestors(dst_dir, &err)) {
        sum.message = err;
        return sum;
    }

    const std::filesystem::path src_reg_path = std::filesystem::path(src_dir) / L"projects.json";
    std::error_code ec;
    if (!std::filesystem::exists(src_reg_path, ec)) {
        sum.message = "No RC6.2 projects.json found in: " + platform::wideToUtf8(src_dir);
        return sum;
    }

    // Load & validate RC6.2 registry read-only (constructor only calls load())
    ProjectRegistry src_reg(src_reg_path.wstring());
    if (!src_reg.loadError().empty()) {
        sum.message = "Cannot import invalid RC6.2 registry: " + src_reg.loadError();
        return sum;
    }

    std::filesystem::create_directories(dst_dir, ec);
    const std::wstring dst_reg_path = (std::filesystem::path(dst_dir) / L"projects.json").wstring();

    // Copy projects.json payload via atomicWriteFile into destination
    {
        QFile f(QString::fromStdWString(src_reg_path.wstring()));
        if (!f.open(QIODevice::ReadOnly)) {
            sum.message = "Cannot read RC6.2 projects.json.";
            return sum;
        }
        const QByteArray bytes = f.readAll();
        f.close();
        if (!platform::atomicWriteFile(
                dst_reg_path,
                std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())),
                &err)) {
            sum.message = err;
            return sum;
        }
        sum.imported_projects = static_cast<int>(src_reg.projects().size());
    }

    // Import preferences_v09.json if present
    const std::filesystem::path src_prefs = std::filesystem::path(src_dir) / L"preferences_v09.json";
    if (std::filesystem::exists(src_prefs, ec)) {
        PreferencesStore src_p(src_prefs.wstring());
        PreferencesStore dst_p((std::filesystem::path(dst_dir) / L"preferences_v09.json").wstring());
        if (dst_p.save(src_p.prefs(), &err)) {
            sum.imported_preferences = true;
        } else {
            sum.warnings.push_back("Preferences import warning: " + err);
        }
    }

    // Import each project's metadata SQLite DB using verified read-only restoreProjectDb
    const std::filesystem::path src_meta_dir = std::filesystem::path(src_dir) / L"metadata";
    MetadataRepository dst_meta((std::filesystem::path(dst_dir) / L"metadata").wstring());
    for (const auto& p : src_reg.projects()) {
        std::string id_err;
        const std::wstring dst_db_rel = dst_meta.dbPath(p.id, &id_err);
        if (dst_db_rel.empty()) continue;
        const std::filesystem::path db_name = std::filesystem::path(dst_db_rel).filename();
        const std::filesystem::path src_db = src_meta_dir / db_name;
        if (!std::filesystem::exists(src_db, ec)) {
            continue;
        }
        std::string db_err;
        if (dst_meta.restoreProjectDb(p.id, src_db.wstring(), &db_err)) {
            ++sum.imported_databases;
        } else {
            sum.warnings.push_back("Metadata DB '" + p.id + "' skipped: " + db_err);
        }
    }

    sum.ok = true;
    sum.message = "Imported " + std::to_string(sum.imported_projects) + " project(s) and " +
                  std::to_string(sum.imported_databases) + " SQLite metadata database(s) non-destructively.";
    return sum;
}

}  // namespace iao
