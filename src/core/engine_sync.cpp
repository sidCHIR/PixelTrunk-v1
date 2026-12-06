#include "core/engine_sync.hpp"
#include "platform/windows_platform.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

#include "platform/win32_compat.hpp"

#include <filesystem>

namespace iao {

namespace fs = std::filesystem;

namespace {
std::string sha(const std::wstring& p) {
    std::string err;
    auto h = platform::sha256FileHex(p, &err);
    return h ? *h : std::string();
}
std::int64_t mtimeOf(const std::wstring& p) {
    if (auto id = platform::queryFileIdentity(p)) return id->mtime_100ns;
    return 0;
}
bool swapCopy(const std::wstring& from, const std::wstring& to, std::string* err) {
    const fs::path dst(to);
    const fs::path tmp = dst.parent_path() / (L".pixeltrunk-" + dst.filename().wstring() + L".tmp");
    std::error_code ec;
    fs::create_directories(dst.parent_path(), ec);
    if (!CopyFileW(platform::toExtendedPath(from).c_str(), platform::toExtendedPath(tmp.wstring()).c_str(), FALSE) ||
        !MoveFileExW(platform::toExtendedPath(tmp.wstring()).c_str(), platform::toExtendedPath(to).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        if (err) *err = "Windows error " + std::to_string(GetLastError()) + " while copying " + platform::wideToUtf8(fs::path(from).filename().wstring());
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}
}  // namespace

const char* syncStateLabel(SyncState s) noexcept {
    switch (s) {
        case SyncState::InSync: return "In sync";
        case SyncState::SourceChanged: return "Changed in PixelTrunk";
        case SyncState::EngineChanged: return "Edited inside the engine";
        case SyncState::BothChanged: return "Conflict: changed in both";
        case SyncState::SourceMissing: return "Original removed";
        case SyncState::EngineMissing: return "Deleted in the engine";
    }
    return "";
}

EngineSyncStore::EngineSyncStore(std::wstring file) : file_(std::move(file)) { load(); }

void EngineSyncStore::load() {
    records_.clear();
    QFile f(QString::fromStdWString(file_));
    if (!f.open(QIODevice::ReadOnly)) return;
    for (const QJsonValue& v : QJsonDocument::fromJson(f.readAll()).array()) {
        const QJsonObject o = v.toObject();
        SyncRecord r;
        r.engine_root = o.value(QStringLiteral("engine")).toString().toStdWString();
        r.source = o.value(QStringLiteral("source")).toString().toStdWString();
        r.dest = o.value(QStringLiteral("dest")).toString().toStdWString();
        r.source_sha = o.value(QStringLiteral("source_sha")).toString().toStdString();
        r.dest_sha = o.value(QStringLiteral("dest_sha")).toString().toStdString();
        r.source_size = static_cast<std::uint64_t>(o.value(QStringLiteral("source_size")).toInteger());
        r.source_mtime = o.value(QStringLiteral("source_mtime")).toInteger();
        records_.push_back(std::move(r));
    }
}

bool EngineSyncStore::save(std::string* err) const {
    std::lock_guard lk(mutex_);
    QJsonArray arr;
    for (const auto& r : records_) {
        QJsonObject o;
        o.insert(QStringLiteral("engine"), QString::fromStdWString(r.engine_root));
        o.insert(QStringLiteral("source"), QString::fromStdWString(r.source));
        o.insert(QStringLiteral("dest"), QString::fromStdWString(r.dest));
        o.insert(QStringLiteral("source_sha"), QString::fromStdString(r.source_sha));
        o.insert(QStringLiteral("dest_sha"), QString::fromStdString(r.dest_sha));
        o.insert(QStringLiteral("source_size"), static_cast<qint64>(r.source_size));
        o.insert(QStringLiteral("source_mtime"), static_cast<qint64>(r.source_mtime));
        arr.append(o);
    }
    std::error_code ec;
    fs::create_directories(fs::path(file_).parent_path(), ec);
    const QByteArray b = QJsonDocument(arr).toJson(QJsonDocument::Compact);
    return platform::atomicWriteFile(file_, std::string_view(b.constData(), static_cast<std::size_t>(b.size())), err);
}

void EngineSyncStore::remember(const std::wstring& engine_root, const std::vector<std::pair<std::wstring, std::wstring>>& sent) {
    std::lock_guard lk(mutex_);
    for (const auto& [src, dst] : sent) {
        std::erase_if(records_, [&](const SyncRecord& r) { return platform::caseFold(r.dest) == platform::caseFold(dst); });
        SyncRecord r;
        r.engine_root = engine_root;
        r.source = src;
        r.dest = dst;
        r.source_sha = sha(src);
        r.dest_sha = sha(dst);
        std::error_code ec;
        r.source_size = fs::file_size(src, ec);
        r.source_mtime = mtimeOf(src);
        records_.push_back(std::move(r));
    }
    save();
}

void EngineSyncStore::forget(const std::wstring& engine_root) {
    std::lock_guard lk(mutex_);
    std::erase_if(records_, [&](const SyncRecord& r) { return platform::caseFold(r.engine_root) == platform::caseFold(engine_root); });
    save();
}

std::vector<SyncStatus> EngineSyncStore::status(bool quick) const {
    std::lock_guard lk(mutex_);
    std::vector<SyncStatus> out;
    for (const auto& r : records_) {
        SyncStatus s{r, SyncState::InSync};
        std::error_code ec;
        const bool src_exists = fs::is_regular_file(r.source, ec);
        const bool dst_exists = fs::is_regular_file(r.dest, ec);
        if (!src_exists) s.state = SyncState::SourceMissing;
        else if (!dst_exists) s.state = SyncState::EngineMissing;
        else {
            bool src_changed = false;
            if (!quick || fs::file_size(r.source, ec) != r.source_size || mtimeOf(r.source) != r.source_mtime) src_changed = sha(r.source) != r.source_sha;
            const bool dst_changed = sha(r.dest) != r.dest_sha;
            s.state = src_changed && dst_changed ? SyncState::BothChanged : src_changed ? SyncState::SourceChanged
                    : dst_changed ? SyncState::EngineChanged : SyncState::InSync;
        }
        out.push_back(std::move(s));
    }
    return out;
}

int EngineSyncStore::pushChanges(bool resend_missing, std::vector<std::wstring>* updated, std::string* err) {
    std::lock_guard lk(mutex_);
    int n = 0;
    for (const auto& st : status(true)) {
        if (st.state != SyncState::SourceChanged && !(resend_missing && st.state == SyncState::EngineMissing)) continue;
        if (!swapCopy(st.record.source, st.record.dest, err)) continue;
        for (auto& r : records_) {
            if (platform::caseFold(r.dest) != platform::caseFold(st.record.dest)) continue;
            r.source_sha = sha(r.source);
            r.dest_sha = r.source_sha;
            std::error_code ec;
            r.source_size = fs::file_size(r.source, ec);
            r.source_mtime = mtimeOf(r.source);
        }
        if (updated) updated->push_back(st.record.dest);
        ++n;
    }
    save();
    return n;
}

bool EngineSyncStore::pullFromEngine(const std::wstring& source, std::string* err) {
    std::lock_guard lk(mutex_);
    for (auto& r : records_) {
        if (platform::caseFold(r.source) != platform::caseFold(source)) continue;
        if (!swapCopy(r.dest, r.source, err)) return false;
        r.source_sha = r.dest_sha = sha(r.source);
        std::error_code ec;
        r.source_size = fs::file_size(r.source, ec);
        r.source_mtime = mtimeOf(r.source);
        save();
        return true;
    }
    if (err) *err = "That file was never sent to an engine.";
    return false;
}

}  // namespace iao
