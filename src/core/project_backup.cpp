#include "core/project_backup.hpp"
#include "platform/windows_platform.hpp"
#include "pixeltrunk_version.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

#include <filesystem>
#include <system_error>

namespace iao {

namespace fs = std::filesystem;

bool copyFileHashed(const std::wstring& src, const std::wstring& dst, std::string* sha256_hex, std::uint64_t* bytes,
                    std::string* error) {
    auto fail = [error](const std::string& m) {
        if (error) *error = m;
        return false;
    };
    QFile in(QString::fromStdWString(src));
    if (!in.open(QIODevice::ReadOnly)) return fail("can't read the file: " + in.errorString().toStdString());
    const QString tmp = QString::fromStdWString(dst) + QStringLiteral(".ptpart");
    QFile out(tmp);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) return fail("can't write the copy: " + out.errorString().toStdString());
    QCryptographicHash h(QCryptographicHash::Sha256);
    QByteArray buf(1 << 20, Qt::Uninitialized);
    std::uint64_t total = 0;
    for (;;) {
        const qint64 n = in.read(buf.data(), buf.size());
        if (n < 0) {
            out.close();
            QFile::remove(tmp);
            return fail("reading stopped: " + in.errorString().toStdString());
        }
        if (n == 0) break;
        h.addData(QByteArrayView(buf.constData(), n));
        if (out.write(buf.constData(), n) != n) {
            const std::string why = out.errorString().toStdString();
            out.close();
            QFile::remove(tmp);
            return fail("writing stopped (is the disk full?): " + why);
        }
        total += static_cast<std::uint64_t>(n);
    }
    const QDateTime mtime = in.fileTime(QFileDevice::FileModificationTime);
    if (!out.flush()) {
        out.close();
        QFile::remove(tmp);
        return fail("writing stopped (is the disk full?): " + out.errorString().toStdString());
    }
    if (mtime.isValid()) out.setFileTime(mtime, QFileDevice::FileModificationTime);
    out.close();
    std::error_code ec;
    fs::remove(dst, ec);
    fs::rename(tmp.toStdWString(), dst, ec);
    if (ec) {
        QFile::remove(tmp);
        return fail("couldn't finish the copy: " + ec.message());
    }
    if (sha256_hex) *sha256_hex = h.result().toHex().toStdString();
    if (bytes) *bytes = total;
    return true;
}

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
    fs::path dir = fs::path(opts.destination_root) / L"PixelTrunk Backups" / safeBackupFolderName(opts.project_name) /
                   QString::fromStdString(stamp).toStdWString();
    // Two backups in the same second must not write into one folder.
    for (int n = 2; fs::exists(dir, ec) && n < 1000; ++n)
        dir.replace_filename(QString::fromStdString(stamp).toStdWString() + L"_" + std::to_wstring(n));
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

    // 3. Workspace files, each hashed while it is copied.
    std::int64_t failed = 0;
    QJsonArray file_list;
    QJsonArray failed_list;
    for (const auto& src : files) {
        if (progress && progress->isCancelled && progress->isCancelled()) {
            out.cancelled = true;
            out.message = "Backup cancelled. It has no manifest, so it won't be offered for restore; you can delete its folder.";
            return out;
        }
        const fs::path rel = fs::relative(src, opts.workspace_root, ec);
        const QString rel_q = QString::fromStdWString(rel.generic_wstring());
        if (ec) {
            ec.clear();
            ++failed;
            failed_list.append(QString::fromStdWString(src.wstring()));
            continue;
        }
        const fs::path dst = dir / L"Workspace" / rel;
        fs::create_directories(dst.parent_path(), ec);
        std::string sha, why;
        std::uint64_t size = 0;
        if (!copyFileHashed(src.wstring(), dst.wstring(), &sha, &size, &why)) {
            ++failed;
            out.failed.push_back({src.wstring(), why});
            failed_list.append(rel_q);
            if (progress && progress->onAdvance) progress->onAdvance(0, 1, 0, 0, platform::wideToUtf8(src.filename().wstring()));
            continue;
        }
        out.bytes_transferred += size;
        QJsonObject fo;
        fo.insert(QStringLiteral("path"), rel_q);
        fo.insert(QStringLiteral("size"), static_cast<qint64>(size));
        fo.insert(QStringLiteral("sha256"), QString::fromStdString(sha));
        file_list.append(fo);
        if (progress && progress->onAdvance) progress->onAdvance(1, 0, 0, size, platform::wideToUtf8(src.filename().wstring()));
    }

    // 4. Manifest last, so a manifest only exists for a finished backup.
    QJsonObject m;
    m.insert(QStringLiteral("format"), QStringLiteral("pixeltrunk-backup"));
    m.insert(QStringLiteral("format_version"), 2);  // 2: per-file checksums, "complete", "failed_files"
    m.insert(QStringLiteral("app_version"), QStringLiteral(PIXELTRUNK_VERSION));
    m.insert(QStringLiteral("created"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    m.insert(QStringLiteral("project_name"), QString::fromStdString(opts.project_name));
    m.insert(QStringLiteral("project_id"), QString::fromStdString(opts.project_id));
    m.insert(QStringLiteral("workspace_root"), QString::fromStdWString(opts.workspace_root));
    m.insert(QStringLiteral("includes_workspace_files"), opts.include_workspace_files);
    m.insert(QStringLiteral("workspace_file_count"), static_cast<qint64>(files.size()) - failed);
    m.insert(QStringLiteral("complete"), failed == 0);
    m.insert(QStringLiteral("files"), file_list);
    if (!failed_list.isEmpty()) m.insert(QStringLiteral("failed_files"), failed_list);
    {
        std::string db_err;
        if (const auto db_sha = platform::sha256FileHex(db.wstring(), &db_err)) m.insert(QStringLiteral("metadata_sha256"), QString::fromStdString(*db_sha));
    }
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
