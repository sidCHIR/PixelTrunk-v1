#include "core/library_cache.hpp"
#include "platform/windows_platform.hpp"

#include "sqlite3.h"

#include <QByteArray>

#include <chrono>
#include <cstring>
#include <filesystem>

namespace iao {

namespace {

constexpr std::size_t kFlushBatch = 96;
constexpr auto kFlushInterval = std::chrono::milliseconds(400);
constexpr std::uint64_t kMaxMetaRows = 750000;
constexpr int kMaxThumbSide = 1024;

std::int64_t nowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

struct Stmt {
    sqlite3_stmt* s = nullptr;
    Stmt(sqlite3* db, const char* sql) {
        if (db == nullptr || sqlite3_prepare_v2(db, sql, -1, &s, nullptr) != SQLITE_OK) s = nullptr;
    }
    ~Stmt() {
        if (s) sqlite3_finalize(s);
    }
    Stmt(const Stmt&) = delete;
    Stmt& operator=(const Stmt&) = delete;
    explicit operator bool() const noexcept { return s != nullptr; }
};

bool exec(sqlite3* db, const char* sql) {
    return db != nullptr && sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
}

void bindText16(sqlite3_stmt* s, int idx, std::wstring_view w) {
    const std::string u = platform::wideToUtf8(w);
    sqlite3_bind_text(s, idx, u.data(), static_cast<int>(u.size()), SQLITE_TRANSIENT);
}

constexpr char kSchema[] = R"SQL(
CREATE TABLE IF NOT EXISTS thumbs (
    id INTEGER PRIMARY KEY,
    key TEXT NOT NULL UNIQUE,
    data BLOB NOT NULL,
    bytes INTEGER NOT NULL,
    width INTEGER NOT NULL DEFAULT 0,
    height INTEGER NOT NULL DEFAULT 0,
    fmt INTEGER NOT NULL DEFAULT 0,
    alpha INTEGER NOT NULL DEFAULT 0,
    last_used INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS idx_thumbs_lru ON thumbs(last_used);
CREATE TABLE IF NOT EXISTS meta (
    path_cf TEXT PRIMARY KEY,
    size INTEGER NOT NULL,
    mtime INTEGER NOT NULL,
    width INTEGER NOT NULL DEFAULT 0,
    height INTEGER NOT NULL DEFAULT 0,
    fmt INTEGER NOT NULL DEFAULT 0,
    alpha INTEGER NOT NULL DEFAULT 0,
    failed INTEGER NOT NULL DEFAULT 0,
    probed INTEGER NOT NULL DEFAULT 0,
    has_dhash INTEGER NOT NULL DEFAULT 0,
    dhash INTEGER NOT NULL DEFAULT 0,
    has_color INTEGER NOT NULL DEFAULT 0,
    color INTEGER NOT NULL DEFAULT 0,
    updated_at INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS idx_meta_updated ON meta(updated_at);
)SQL";

CachedImageMeta readMetaRow(sqlite3_stmt* s, int first_col) {
    CachedImageMeta m;
    m.width = static_cast<std::uint32_t>(sqlite3_column_int64(s, first_col + 0));
    m.height = static_cast<std::uint32_t>(sqlite3_column_int64(s, first_col + 1));
    m.fmt = static_cast<ImageFormat>(sqlite3_column_int(s, first_col + 2));
    m.has_alpha = sqlite3_column_int(s, first_col + 3) != 0;
    m.decode_failed = sqlite3_column_int(s, first_col + 4) != 0;
    m.header_probed = sqlite3_column_int(s, first_col + 5) != 0;
    m.has_dhash = sqlite3_column_int(s, first_col + 6) != 0;
    m.dhash = static_cast<std::uint64_t>(sqlite3_column_int64(s, first_col + 7));
    m.has_color = sqlite3_column_int(s, first_col + 8) != 0;
    m.dominant_rgb = static_cast<std::uint32_t>(sqlite3_column_int64(s, first_col + 9));
    return m;
}

}  // namespace

LibraryCache::LibraryCache(std::wstring db_path, std::uint64_t max_thumb_bytes)
    : db_path_(platform::normalizeSeparators(db_path)),
      max_thumb_bytes_(std::max<std::uint64_t>(16ULL * 1024 * 1024, max_thumb_bytes)) {}

LibraryCache::~LibraryCache() {
    close();
}

bool LibraryCache::open(std::string* error_out) {
    if (db_ != nullptr) return true;
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(db_path_).parent_path(), ec);
    const std::string utf8 = platform::wideToUtf8(db_path_);

    auto tryOpen = [&]() -> bool {
        sqlite3* db = nullptr;
        if (sqlite3_open_v2(utf8.c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
            if (error_out) *error_out = db ? sqlite3_errmsg(db) : "Cannot open library cache.";
            if (db) sqlite3_close(db);
            return false;
        }
        sqlite3_busy_timeout(db, 5000);
        int version = 0;
        {
            Stmt st(db, "PRAGMA user_version;");
            if (st && sqlite3_step(st.s) == SQLITE_ROW) version = sqlite3_column_int(st.s, 0);
        }
        bool ok = exec(db, "PRAGMA journal_mode = WAL; PRAGMA synchronous = NORMAL; PRAGMA temp_store = MEMORY;");
        {
            Stmt chk(db, "PRAGMA quick_check;");
            ok = ok && chk && sqlite3_step(chk.s) == SQLITE_ROW &&
                 std::strcmp(reinterpret_cast<const char*>(sqlite3_column_text(chk.s, 0)), "ok") == 0;
        }
        if (ok && version != 0 && version != kSchemaVersion) {
            // Disposable cache: an incompatible layout is simply rebuilt.
            ok = exec(db, "DROP TABLE IF EXISTS thumbs; DROP TABLE IF EXISTS meta;");
        }
        ok = ok && exec(db, kSchema) && exec(db, ("PRAGMA user_version = " + std::to_string(kSchemaVersion) + ";").c_str());
        if (!ok) {
            if (error_out) *error_out = sqlite3_errmsg(db);
            sqlite3_close(db);
            return false;
        }
        db_ = db;
        return true;
    };

    std::lock_guard lk(db_mutex_);
    if (!tryOpen()) {
        // Corrupt or unreadable cache: discard it and start fresh (it only holds derived data).
        std::filesystem::remove(db_path_, ec);
        std::filesystem::remove(db_path_ + L"-wal", ec);
        std::filesystem::remove(db_path_ + L"-shm", ec);
        if (!tryOpen()) return false;
    }
    {
        Stmt st(db_, "SELECT COALESCE(SUM(bytes), 0) FROM thumbs;");
        if (st && sqlite3_step(st.s) == SQLITE_ROW) thumb_bytes_ = static_cast<std::uint64_t>(sqlite3_column_int64(st.s, 0));
    }
    {
        std::lock_guard qlk(queue_mutex_);
        stopping_ = false;
    }
    writer_ = std::thread(&LibraryCache::writerLoop, this);
    return true;
}

void LibraryCache::close() {
    {
        std::lock_guard qlk(queue_mutex_);
        if (stopping_ && !writer_.joinable()) return;
        stopping_ = true;
    }
    queue_cv_.notify_all();
    if (writer_.joinable()) writer_.join();
    std::lock_guard lk(db_mutex_);
    if (db_ != nullptr) {
        exec(db_, "PRAGMA optimize;");
        sqlite3_close(db_);
        db_ = nullptr;
    }
}

std::string LibraryCache::thumbKey(const FileIdentity& identity, std::wstring_view path_cf, std::uint64_t size,
                                   std::int64_t mtime_100ns, std::uint16_t bucket_px) {
    char buf[160];
    if (identity.valid && (identity.file_id_low | identity.file_id_high) != 0) {
        std::snprintf(buf, sizeof(buf), "i:%llx:%llx:%llx:%llx:%llx:%u",
                      static_cast<unsigned long long>(identity.volume_serial),
                      static_cast<unsigned long long>(identity.file_id_low),
                      static_cast<unsigned long long>(identity.file_id_high),
                      static_cast<unsigned long long>(identity.size_bytes),
                      static_cast<unsigned long long>(identity.mtime_100ns), static_cast<unsigned>(bucket_px));
        return buf;
    }
    std::snprintf(buf, sizeof(buf), ":%llx:%llx:%u", static_cast<unsigned long long>(size),
                  static_cast<unsigned long long>(mtime_100ns), static_cast<unsigned>(bucket_px));
    return "p:" + platform::wideToUtf8(path_cf) + buf;
}

QByteArray LibraryCache::encodeThumb(const QImage& image) {
    if (image.isNull() || image.width() > kMaxThumbSide || image.height() > kMaxThumbSide) return {};
    const bool alpha = image.hasAlphaChannel();
    const QImage src = image.convertToFormat(alpha ? QImage::Format_ARGB32_Premultiplied : QImage::Format_RGB32);
    QByteArray raw;
    raw.reserve(static_cast<qsizetype>(src.width()) * src.height() * 4);
    for (int y = 0; y < src.height(); ++y) {
        raw.append(reinterpret_cast<const char*>(src.constScanLine(y)), static_cast<qsizetype>(src.width()) * 4);
    }
    QByteArray out("PTT1", 4);
    const quint16 w = static_cast<quint16>(src.width());
    const quint16 h = static_cast<quint16>(src.height());
    out.append(reinterpret_cast<const char*>(&w), 2);
    out.append(reinterpret_cast<const char*>(&h), 2);
    out.append(alpha ? '\1' : '\0');
    out.append(qCompress(raw, 1));
    return out;
}

QImage LibraryCache::decodeThumb(const QByteArray& blob) {
    if (blob.size() < 9 || !blob.startsWith("PTT1")) return {};
    quint16 w = 0;
    quint16 h = 0;
    std::memcpy(&w, blob.constData() + 4, 2);
    std::memcpy(&h, blob.constData() + 6, 2);
    const bool alpha = blob[8] != '\0';
    if (w == 0 || h == 0 || w > kMaxThumbSide || h > kMaxThumbSide) return {};
    const QByteArray raw = qUncompress(blob.mid(9));
    const qsizetype expected = static_cast<qsizetype>(w) * h * 4;
    if (raw.size() != expected) return {};
    QImage img(w, h, alpha ? QImage::Format_ARGB32_Premultiplied : QImage::Format_RGB32);
    if (img.isNull()) return {};
    for (int y = 0; y < h; ++y) {
        std::memcpy(img.scanLine(y), raw.constData() + static_cast<qsizetype>(y) * w * 4, static_cast<std::size_t>(w) * 4);
    }
    return img;
}

std::size_t LibraryCache::prefillScannedAssets(std::vector<ScannedAssetRaw>& assets) {
    std::lock_guard lk(db_mutex_);
    if (db_ == nullptr || assets.empty()) return 0;
    Stmt st(db_,
            "SELECT size, mtime, width, height, fmt, alpha, failed, probed, has_dhash, dhash, has_color, color "
            "FROM meta WHERE path_cf = ?1;");
    if (!st) return 0;
    std::size_t filled = 0;
    exec(db_, "BEGIN;");
    for (auto& a : assets) {
        if (a.header_probed) continue;
        sqlite3_reset(st.s);
        bindText16(st.s, 1, platform::caseFold(platform::normalizeSeparators(a.path)));
        if (sqlite3_step(st.s) != SQLITE_ROW) continue;
        if (static_cast<std::uint64_t>(sqlite3_column_int64(st.s, 0)) != a.size_bytes ||
            sqlite3_column_int64(st.s, 1) != a.mtime_100ns) {
            continue;  // file changed since it was cached
        }
        const CachedImageMeta m = readMetaRow(st.s, 2);
        if (!m.header_probed && m.width == 0) continue;
        a.width = m.width;
        a.height = m.height;
        a.has_alpha = m.has_alpha;
        if (m.fmt != ImageFormat::Unknown) a.fmt = m.fmt;
        a.header_probed = true;
        a.decode_failed = m.decode_failed;
        a.has_dhash = m.has_dhash;
        a.dhash = m.dhash;
        a.has_color = m.has_color;
        a.dominant_rgb = m.dominant_rgb;
        ++filled;
    }
    exec(db_, "COMMIT;");
    return filled;
}

std::optional<CachedImageMeta> LibraryCache::lookupMeta(std::wstring_view path_cf, std::uint64_t size,
                                                         std::int64_t mtime_100ns) {
    std::lock_guard lk(db_mutex_);
    if (db_ == nullptr) return std::nullopt;
    Stmt st(db_,
            "SELECT size, mtime, width, height, fmt, alpha, failed, probed, has_dhash, dhash, has_color, color "
            "FROM meta WHERE path_cf = ?1;");
    if (!st) return std::nullopt;
    bindText16(st.s, 1, path_cf);
    if (sqlite3_step(st.s) != SQLITE_ROW) return std::nullopt;
    if (static_cast<std::uint64_t>(sqlite3_column_int64(st.s, 0)) != size || sqlite3_column_int64(st.s, 1) != mtime_100ns) {
        return std::nullopt;
    }
    return readMetaRow(st.s, 2);
}

void LibraryCache::putMeta(std::wstring path_cf, std::uint64_t size, std::int64_t mtime_100ns, const CachedImageMeta& meta) {
    {
        std::lock_guard qlk(queue_mutex_);
        if (stopping_) return;
        pending_metas_.push_back(PendingMeta{std::move(path_cf), size, mtime_100ns, meta});
        if (pending_metas_.size() + pending_thumbs_.size() < kFlushBatch) return;
    }
    queue_cv_.notify_one();
}

std::optional<CachedThumbnail> LibraryCache::getThumbnail(const std::string& key) {
    QByteArray blob;
    CachedImageMeta meta;
    {
        std::lock_guard lk(db_mutex_);
        if (db_ == nullptr) return std::nullopt;
        Stmt st(db_, "SELECT data, width, height, fmt, alpha FROM thumbs WHERE key = ?1;");
        if (!st) return std::nullopt;
        sqlite3_bind_text(st.s, 1, key.data(), static_cast<int>(key.size()), SQLITE_TRANSIENT);
        if (sqlite3_step(st.s) != SQLITE_ROW) return std::nullopt;
        const void* data = sqlite3_column_blob(st.s, 0);
        const int n = sqlite3_column_bytes(st.s, 0);
        blob = QByteArray(static_cast<const char*>(data), n);
        meta.width = static_cast<std::uint32_t>(sqlite3_column_int64(st.s, 1));
        meta.height = static_cast<std::uint32_t>(sqlite3_column_int64(st.s, 2));
        meta.fmt = static_cast<ImageFormat>(sqlite3_column_int(st.s, 3));
        meta.has_alpha = sqlite3_column_int(st.s, 4) != 0;
        meta.header_probed = true;
    }
    QImage img = decodeThumb(blob);  // decompress outside the DB lock
    if (img.isNull()) return std::nullopt;
    {
        std::lock_guard qlk(queue_mutex_);
        if (!stopping_) touched_keys_.push_back(key);
    }
    return CachedThumbnail{std::move(img), meta};
}

void LibraryCache::putThumbnail(std::string key, const QImage& image, const CachedImageMeta& meta) {
    QByteArray blob = encodeThumb(image);
    if (blob.isEmpty()) return;
    {
        std::lock_guard qlk(queue_mutex_);
        if (stopping_) return;
        pending_thumbs_.push_back(PendingThumb{std::move(key), std::move(blob), meta});
        if (pending_metas_.size() + pending_thumbs_.size() < kFlushBatch) return;
    }
    queue_cv_.notify_one();
}

void LibraryCache::writerLoop() {
    while (true) {
        std::vector<PendingThumb> thumbs;
        std::vector<PendingMeta> metas;
        std::vector<std::string> touched;
        bool stop = false;
        {
            std::unique_lock qlk(queue_mutex_);
            queue_cv_.wait_for(qlk, kFlushInterval, [&] {
                return stopping_ || pending_thumbs_.size() + pending_metas_.size() >= kFlushBatch;
            });
            thumbs.swap(pending_thumbs_);
            metas.swap(pending_metas_);
            touched.swap(touched_keys_);
            stop = stopping_;
        }
        if (!thumbs.empty() || !metas.empty() || !touched.empty()) {
            std::lock_guard lk(db_mutex_);
            flushLocked(thumbs, metas, touched);
        }
        if (stop) return;
    }
}

void LibraryCache::flush() {
    std::vector<PendingThumb> thumbs;
    std::vector<PendingMeta> metas;
    std::vector<std::string> touched;
    {
        std::lock_guard qlk(queue_mutex_);
        thumbs.swap(pending_thumbs_);
        metas.swap(pending_metas_);
        touched.swap(touched_keys_);
    }
    std::lock_guard lk(db_mutex_);
    flushLocked(thumbs, metas, touched);
}

void LibraryCache::flushLocked(std::vector<PendingThumb>& thumbs, std::vector<PendingMeta>& metas,
                               std::vector<std::string>& touched) {
    if (db_ == nullptr) return;
    const std::int64_t now = nowSeconds();
    if (!exec(db_, "BEGIN IMMEDIATE;")) return;
    bool ok = true;
    if (!thumbs.empty()) {
        Stmt old_sz(db_, "SELECT bytes FROM thumbs WHERE key = ?1;");
        Stmt up(db_,
                "INSERT INTO thumbs (key, data, bytes, width, height, fmt, alpha, last_used) "
                "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8) "
                "ON CONFLICT(key) DO UPDATE SET data = excluded.data, bytes = excluded.bytes, width = excluded.width, "
                "height = excluded.height, fmt = excluded.fmt, alpha = excluded.alpha, last_used = excluded.last_used;");
        ok = old_sz && up;
        for (const auto& t : thumbs) {
            if (!ok) break;
            sqlite3_reset(old_sz.s);
            sqlite3_bind_text(old_sz.s, 1, t.key.data(), static_cast<int>(t.key.size()), SQLITE_TRANSIENT);
            if (sqlite3_step(old_sz.s) == SQLITE_ROW) {
                thumb_bytes_ -= std::min<std::uint64_t>(thumb_bytes_, static_cast<std::uint64_t>(sqlite3_column_int64(old_sz.s, 0)));
            }
            sqlite3_reset(up.s);
            sqlite3_bind_text(up.s, 1, t.key.data(), static_cast<int>(t.key.size()), SQLITE_TRANSIENT);
            sqlite3_bind_blob(up.s, 2, t.blob.constData(), static_cast<int>(t.blob.size()), SQLITE_TRANSIENT);
            sqlite3_bind_int64(up.s, 3, t.blob.size());
            sqlite3_bind_int64(up.s, 4, t.meta.width);
            sqlite3_bind_int64(up.s, 5, t.meta.height);
            sqlite3_bind_int(up.s, 6, static_cast<int>(t.meta.fmt));
            sqlite3_bind_int(up.s, 7, t.meta.has_alpha ? 1 : 0);
            sqlite3_bind_int64(up.s, 8, now);
            ok = sqlite3_step(up.s) == SQLITE_DONE;
            if (ok) thumb_bytes_ += static_cast<std::uint64_t>(t.blob.size());
        }
    }
    if (ok && !metas.empty()) {
        // Merge: a header probe must not wipe a previously computed dhash/colour and vice versa.
        Stmt up(db_,
                "INSERT INTO meta (path_cf, size, mtime, width, height, fmt, alpha, failed, probed, has_dhash, dhash, "
                "has_color, color, updated_at) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14) "
                "ON CONFLICT(path_cf) DO UPDATE SET "
                "width = CASE WHEN excluded.width > 0 THEN excluded.width ELSE (CASE WHEN meta.size = excluded.size AND meta.mtime = excluded.mtime THEN meta.width ELSE 0 END) END, "
                "height = CASE WHEN excluded.height > 0 THEN excluded.height ELSE (CASE WHEN meta.size = excluded.size AND meta.mtime = excluded.mtime THEN meta.height ELSE 0 END) END, "
                "fmt = CASE WHEN excluded.fmt <> 0 THEN excluded.fmt ELSE meta.fmt END, "
                "alpha = CASE WHEN excluded.probed <> 0 OR excluded.width > 0 THEN excluded.alpha ELSE meta.alpha END, "
                "failed = excluded.failed, "
                "probed = MAX(excluded.probed, CASE WHEN meta.size = excluded.size AND meta.mtime = excluded.mtime THEN meta.probed ELSE 0 END), "
                "has_dhash = CASE WHEN excluded.has_dhash <> 0 THEN 1 WHEN meta.size = excluded.size AND meta.mtime = excluded.mtime THEN meta.has_dhash ELSE 0 END, "
                "dhash = CASE WHEN excluded.has_dhash <> 0 THEN excluded.dhash ELSE meta.dhash END, "
                "has_color = CASE WHEN excluded.has_color <> 0 THEN 1 WHEN meta.size = excluded.size AND meta.mtime = excluded.mtime THEN meta.has_color ELSE 0 END, "
                "color = CASE WHEN excluded.has_color <> 0 THEN excluded.color ELSE meta.color END, "
                "size = excluded.size, mtime = excluded.mtime, updated_at = excluded.updated_at;");
        ok = static_cast<bool>(up);
        for (const auto& m : metas) {
            if (!ok) break;
            sqlite3_reset(up.s);
            bindText16(up.s, 1, m.path_cf);
            sqlite3_bind_int64(up.s, 2, static_cast<sqlite3_int64>(m.size));
            sqlite3_bind_int64(up.s, 3, m.mtime);
            sqlite3_bind_int64(up.s, 4, m.meta.width);
            sqlite3_bind_int64(up.s, 5, m.meta.height);
            sqlite3_bind_int(up.s, 6, static_cast<int>(m.meta.fmt));
            sqlite3_bind_int(up.s, 7, m.meta.has_alpha ? 1 : 0);
            sqlite3_bind_int(up.s, 8, m.meta.decode_failed ? 1 : 0);
            sqlite3_bind_int(up.s, 9, m.meta.header_probed ? 1 : 0);
            sqlite3_bind_int(up.s, 10, m.meta.has_dhash ? 1 : 0);
            sqlite3_bind_int64(up.s, 11, static_cast<sqlite3_int64>(m.meta.dhash));
            sqlite3_bind_int(up.s, 12, m.meta.has_color ? 1 : 0);
            sqlite3_bind_int64(up.s, 13, m.meta.dominant_rgb);
            sqlite3_bind_int64(up.s, 14, now);
            ok = sqlite3_step(up.s) == SQLITE_DONE;
        }
    }
    if (ok && !touched.empty()) {
        Stmt touch(db_, "UPDATE thumbs SET last_used = ?2 WHERE key = ?1;");
        if (touch) {
            for (const auto& k : touched) {
                sqlite3_reset(touch.s);
                sqlite3_bind_text(touch.s, 1, k.data(), static_cast<int>(k.size()), SQLITE_TRANSIENT);
                sqlite3_bind_int64(touch.s, 2, now);
                sqlite3_step(touch.s);
            }
        }
    }
    if (!ok) {
        exec(db_, "ROLLBACK;");
        Stmt st(db_, "SELECT COALESCE(SUM(bytes), 0) FROM thumbs;");
        if (st && sqlite3_step(st.s) == SQLITE_ROW) thumb_bytes_ = static_cast<std::uint64_t>(sqlite3_column_int64(st.s, 0));
        return;
    }
    evictIfNeededLocked();
    exec(db_, "COMMIT;");
}

void LibraryCache::evictIfNeededLocked() {
    if (thumb_bytes_ > max_thumb_bytes_) {
        // Trim to 85% of the cap, least recently used first.
        const std::uint64_t target = max_thumb_bytes_ / 100 * 85;
        Stmt pick(db_, "SELECT id, bytes FROM thumbs ORDER BY last_used ASC, id ASC LIMIT 512;");
        Stmt del(db_, "DELETE FROM thumbs WHERE id = ?1;");
        if (pick && del) {
            std::vector<std::pair<sqlite3_int64, sqlite3_int64>> victims;
            while (sqlite3_step(pick.s) == SQLITE_ROW && thumb_bytes_ > target) {
                const auto id = sqlite3_column_int64(pick.s, 0);
                const auto bytes = sqlite3_column_int64(pick.s, 1);
                victims.emplace_back(id, bytes);
                thumb_bytes_ -= std::min<std::uint64_t>(thumb_bytes_, static_cast<std::uint64_t>(bytes));
            }
            sqlite3_reset(pick.s);
            for (const auto& v : victims) {
                sqlite3_reset(del.s);
                sqlite3_bind_int64(del.s, 1, v.first);
                sqlite3_step(del.s);
            }
        }
    }
    Stmt cnt(db_, "SELECT COUNT(*) FROM meta;");
    if (cnt && sqlite3_step(cnt.s) == SQLITE_ROW && static_cast<std::uint64_t>(sqlite3_column_int64(cnt.s, 0)) > kMaxMetaRows) {
        exec(db_,
             "DELETE FROM meta WHERE path_cf IN (SELECT path_cf FROM meta ORDER BY updated_at ASC LIMIT 100000);");
    }
}

bool LibraryCache::clear(std::string* error_out) {
    {
        std::lock_guard qlk(queue_mutex_);
        pending_thumbs_.clear();
        pending_metas_.clear();
        touched_keys_.clear();
    }
    std::lock_guard lk(db_mutex_);
    if (db_ == nullptr) return true;
    if (!exec(db_, "DELETE FROM thumbs; DELETE FROM meta;")) {
        if (error_out) *error_out = sqlite3_errmsg(db_);
        return false;
    }
    exec(db_, "VACUUM;");
    thumb_bytes_ = 0;
    return true;
}

LibraryCache::Stats LibraryCache::stats() {
    Stats s;
    std::lock_guard lk(db_mutex_);
    if (db_ == nullptr) return s;
    Stmt a(db_, "SELECT COUNT(*), COALESCE(SUM(bytes), 0) FROM thumbs;");
    if (a && sqlite3_step(a.s) == SQLITE_ROW) {
        s.thumb_count = static_cast<std::uint64_t>(sqlite3_column_int64(a.s, 0));
        s.thumb_bytes = static_cast<std::uint64_t>(sqlite3_column_int64(a.s, 1));
    }
    Stmt b(db_, "SELECT COUNT(*) FROM meta;");
    if (b && sqlite3_step(b.s) == SQLITE_ROW) s.meta_count = static_cast<std::uint64_t>(sqlite3_column_int64(b.s, 0));
    return s;
}

}  // namespace iao
