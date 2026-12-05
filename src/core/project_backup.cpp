#include "core/project_backup.hpp"
#include "platform/windows_platform.hpp"
#include "pixeltrunk_version.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

#include <filesystem>
#include <system_error>

namespace iao {

namespace fs = std::filesystem;

std::wstring safeBackupFolderName(const std::string& name_utf8) {
    std::wstring w = QString::fromStdString(name_utf8).toStdWString();
    for (wchar_t& c : w) {
        if (c < 32 || wcschr(L"<>:\"/\\|?*", c) != nullptr) c = L'_';
    }
    while (!w.empty() && (w.back() == L' ' || w.back() == L'.')) w.pop_back();
    if (w.empty()) w = L"Project";
    return w;
}

OperationOutcome writeProjectBackup(
    const ProjectBackupOptions& opts,
    const std::function<bool(const std::wstring&, std::string*)>& write_metadata_db,
    const EngineProgressSink* progress,
    std::wstring* backup_dir_out) {
    OperationOutcome out;
    std::error_code ec;
    if (opts.destination_root.empty() || !fs::is_directory(opts.destination_root, ec)) {
        out.message = "The backup destination folder does not exist.";
        return out;
    }
    const std::string stamp = opts.timestamp.empty()
        ? QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd_HHmmss")).toStdString()
        : opts.timestamp;
    const fs::path dir = fs::path(opts.destination_root) / L"PixelTrunk Backups" / safeBackupFolderName(opts.project_name) /
                         QString::fromStdString(stamp).toStdWString();
    fs::create_directories(dir, ec);
    if (ec) {
        out.message = "Could not create the backup folder: " + ec.message();
        return out;
    }
    if (backup_dir_out) *backup_dir_out = dir.wstring();

    // 1. Gather Workspace files first so progress has a total.
    std::vector<fs::path> files;
    std::uint64_t total_bytes = 0;
    if (opts.include_workspace_files && !opts.workspace_root.empty()) {
        for (auto it = fs::recursive_directory_iterator(opts.workspace_root, fs::directory_options::skip_permission_denied, ec);
             !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            const auto& e = *it;
            std::error_code e2;
            if (e.is_symlink(e2)) {
                if (e.is_directory(e2)) it.disable_recursion_pending();
                continue;
            }
            const std::wstring leaf = e.path().filename().wstring();
            if (e.is_directory(e2)) {
                if (leaf == L".pixeltrunk" || leaf == L".iao") it.disable_recursion_pending();  // app-internal state
                continue;
            }
            if (e.is_regular_file(e2)) {
                files.push_back(e.path());
                total_bytes += e.file_size(e2);
            }
        }
        ec.clear();
    }
    if (progress && progress->onStartRunning) progress->onStartRunning(static_cast<std::int64_t>(files.size()) + 2, total_bytes);

    // 2. Metadata database
    std::string err;
    const fs::path db = dir / L"metadata.db";
    if (write_metadata_db && !write_metadata_db(db.wstring(), &err)) {
        out.message = "Could not back up project metadata: " + err;
        return out;
    }
    if (progress && progress->onAdvance) progress->onAdvance(1, 0, 0, 0, "metadata.db");

    // 3. Workspace files
    std::int64_t failed = 0;
    for (const auto& src : files) {
        if (progress && progress->isCancelled && progress->isCancelled()) {
            out.cancelled = true;
            out.message = "Backup cancelled. Files copied so far were kept.";
            return out;
        }
        const fs::path rel = fs::relative(src, opts.workspace_root, ec);
        if (ec) { ec.clear(); ++failed; continue; }
        const fs::path dst = dir / L"Workspace" / rel;
        fs::create_directories(dst.parent_path(), ec);
        std::error_code ce;
        fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ce);
        std::error_code se;
        const auto sz = fs::file_size(src, se);
        if (ce) {
            ++failed;
            out.failed.push_back({src.wstring(), ce.message()});
            if (progress && progress->onAdvance) progress->onAdvance(0, 1, 0, 0, platform::wideToUtf8(src.filename().wstring()));
        } else {
            out.bytes_transferred += se ? 0 : sz;
            if (progress && progress->onAdvance) progress->onAdvance(1, 0, 0, se ? 0 : sz, platform::wideToUtf8(src.filename().wstring()));
        }
    }

    // 4. Manifest last, so a manifest only exists for a finished backup.
    QJsonObject m;
    m.insert(QStringLiteral("format"), QStringLiteral("pixeltrunk-backup"));
    m.insert(QStringLiteral("format_version"), 1);
    m.insert(QStringLiteral("app_version"), QStringLiteral(PIXELTRUNK_VERSION));
    m.insert(QStringLiteral("created"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    m.insert(QStringLiteral("project_name"), QString::fromStdString(opts.project_name));
    m.insert(QStringLiteral("project_id"), QString::fromStdString(opts.project_id));
    m.insert(QStringLiteral("workspace_root"), QString::fromStdWString(opts.workspace_root));
    m.insert(QStringLiteral("includes_workspace_files"), opts.include_workspace_files);
    m.insert(QStringLiteral("workspace_file_count"), static_cast<qint64>(files.size()) - failed);
    QJsonArray srcs;
    for (const auto& s : opts.source_roots) srcs.append(QString::fromStdWString(s));
    m.insert(QStringLiteral("linked_sources"), srcs);
    const QByteArray payload = QJsonDocument(m).toJson(QJsonDocument::Indented);
    if (!platform::atomicWriteFile((dir / L"manifest.json").wstring(),
                                   std::string_view(payload.constData(), static_cast<std::size_t>(payload.size())), &err)) {
        out.message = "Could not write the backup manifest: " + err;
        return out;
    }
    if (progress && progress->onAdvance) progress->onAdvance(1, 0, 0, 0, "manifest.json");

    out.ok = failed == 0;
    out.message = failed == 0
        ? "Backed up " + std::to_string(files.size()) + " files and project metadata."
        : "Backup finished, but " + std::to_string(failed) + " file(s) could not be copied.";
    return out;
}

}  // namespace iao
