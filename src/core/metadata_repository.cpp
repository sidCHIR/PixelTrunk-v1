#include "core/metadata_repository.hpp"
#include "platform/windows_platform.hpp"

#include <sqlite3.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "platform/win32_compat.hpp"

#include <QString>

#include <algorithm>
#include <filesystem>
#include <unordered_set>

namespace iao {

namespace {

bool execSql(sqlite3* db, const char* sql, std::string* error_out) {
    char* errmsg = nullptr;
    const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &errmsg);
    if (rc != SQLITE_OK) {
        if (error_out) {
            *error_out = errmsg ? std::string(errmsg) : std::string(sqlite3_errmsg(db));
        }
        if (errmsg) sqlite3_free(errmsg);
        return false;
    }
    return true;
}

struct ScopedStmt {
    sqlite3_stmt* stmt = nullptr;
    ~ScopedStmt() {
        if (stmt != nullptr) sqlite3_finalize(stmt);
    }
    bool prepare(sqlite3* db, const char* sql, std::string* error_out = nullptr) {
        if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
            if (error_out) *error_out = sqlite3_errmsg(db);
            return false;
        }
        return true;
    }
    void bindText(int idx, std::string_view s) {
        sqlite3_bind_text(stmt, idx, s.data() ? s.data() : "", static_cast<int>(s.size()), SQLITE_TRANSIENT);
    }
    void bindInt(int idx, int val) {
        sqlite3_bind_int(stmt, idx, val);
    }
    void bindInt64(int idx, sqlite3_int64 val) {
        sqlite3_bind_int64(stmt, idx, val);
    }
    std::string colText(int idx) const {
        const unsigned char* p = sqlite3_column_text(stmt, idx);
        const int n = sqlite3_column_bytes(stmt, idx);
        return (p != nullptr && n > 0) ? std::string(reinterpret_cast<const char*>(p), static_cast<std::size_t>(n)) : std::string{};
    }
};

struct TxGuard {
    sqlite3* db = nullptr;
    bool committed = false;
    explicit TxGuard(sqlite3* d) : db(d) {}
    bool begin(std::string* err) {
        return execSql(db, "BEGIN IMMEDIATE;", err);
    }
    bool commit(std::string* err) {
        if (execSql(db, "COMMIT;", err)) {
            committed = true;
            return true;
        }
        return false;
    }
    ~TxGuard() {
        if (db != nullptr && !committed && sqlite3_get_autocommit(db) == 0) {
            sqlite3_exec(db, "ROLLBACK;", nullptr, nullptr, nullptr);
        }
    }
};

int queryUserVersion(sqlite3* db) {
    ScopedStmt st;
    if (!st.prepare(db, "PRAGMA user_version;")) return 0;
    return (sqlite3_step(st.stmt) == SQLITE_ROW) ? sqlite3_column_int(st.stmt, 0) : 0;
}

}  // namespace

MetadataRepository::MetadataRepository(std::wstring metadata_dir) {
    if (metadata_dir.empty()) {
        metadata_dir_ = platform::defaultNativeDataDirectory() + platform::nat(L"\\metadata");
    } else {
        metadata_dir_ = platform::normalizeSeparators(metadata_dir);
    }
    std::error_code ec;
    std::filesystem::create_directories(metadata_dir_, ec);
}

MetadataRepository::~MetadataRepository() {
    closeAll();
}

std::wstring MetadataRepository::dbPath(std::string_view project_id, std::string* error_out) const {
    std::string safe_id;
    safe_id.reserve(project_id.size());
    for (char c : project_id) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_') {
            safe_id.push_back(c);
        }
    }
    if (safe_id.empty()) {
        if (error_out) *error_out = "Invalid project_id for metadata database.";
        return {};
    }
    return metadata_dir_ + platform::kSepStr + platform::utf8ToWide(safe_id) + L".db";
}

void MetadataRepository::closeProjectConnection(std::string_view project_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = connections_.find(std::string(project_id));
    if (it != connections_.end()) {
        sqlite3_close_v2(it->second);
        connections_.erase(it);
    }
}

void MetadataRepository::closeAll() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& [_, db] : connections_) {
        if (db != nullptr) {
            sqlite3_close_v2(db);
        }
    }
    connections_.clear();
}

std::wstring MetadataRepository::normalizeDbAssetPath(std::wstring_view raw_path) {
    auto resolved = platform::canonicalPath(raw_path, false);
    return resolved.value_or(platform::normalizeSeparators(raw_path));
}

sqlite3* MetadataRepository::openOrGetConnectionLocked(std::string_view project_id, std::string* error_out) {
    const std::string key(project_id);
    if (auto it = connections_.find(key); it != connections_.end() && it->second != nullptr) {
        return it->second;
    }

    const std::wstring path = dbPath(project_id, error_out);
    if (path.empty()) return nullptr;

    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);

    sqlite3* db = nullptr;
    const std::string utf8_path = platform::wideToUtf8(path);
    const int rc = sqlite3_open_v2(
        utf8_path.c_str(),
        &db,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
        nullptr);
    if (rc != SQLITE_OK || db == nullptr) {
        if (error_out) *error_out = db ? sqlite3_errmsg(db) : "sqlite3_open_v2 failed.";
        if (db != nullptr) sqlite3_close_v2(db);
        return nullptr;
    }

    sqlite3_busy_timeout(db, 15000);
    if (!execSql(db, "PRAGMA foreign_keys = ON; PRAGMA journal_mode = WAL; PRAGMA synchronous = NORMAL; PRAGMA temp_store = MEMORY;", error_out) ||
        !ensureMigrated(db, error_out)) {
        sqlite3_close_v2(db);
        return nullptr;
    }

    connections_[key] = db;
    return db;
}

bool MetadataRepository::ensureMigrated(sqlite3* db, std::string* error_out) {
    int ver = queryUserVersion(db);
    if (ver >= kCurrentSchemaVersion) {
        return true;
    }
    TxGuard tx(db);
    if (!tx.begin(error_out)) return false;
    ver = queryUserVersion(db);
    if (ver < 1) {
        if (!migrateToV1(db, error_out) || !execSql(db, "PRAGMA user_version = 1;", error_out)) {
            return false;
        }
    }
    if (ver < 2) {
        if (!migrateToV2(db, error_out) || !execSql(db, "PRAGMA user_version = 2;", error_out)) {
            return false;
        }
    }
    if (ver < 3) {
        if (!migrateToV3(db, error_out) || !execSql(db, "PRAGMA user_version = 3;", error_out)) {
            return false;
        }
    }
    if (ver < 4) {
        if (!migrateToV4(db, error_out) || !execSql(db, "PRAGMA user_version = 4;", error_out)) {
            return false;
        }
    }
    if (ver < 5) {
        if (!migrateToV5(db, error_out) || !execSql(db, "PRAGMA user_version = 5;", error_out)) {
            return false;
        }
    }
    return tx.commit(error_out);
}

// v3 (PixelTrunk 1.1): Source pack licensing records and Workspace provenance. Purely additive, so v1.0
// builds keep working on a v3 database (they only check user_version >= 2) and v3 backups restore there.
bool MetadataRepository::migrateToV3(sqlite3* db, std::string* error_out) {
    static constexpr const char* kSchemaV3 = R"SQL(
        CREATE TABLE IF NOT EXISTS source_packs (
            root_cf TEXT PRIMARY KEY,
            root TEXT NOT NULL,
            pack_name TEXT NOT NULL DEFAULT '',
            creator TEXT NOT NULL DEFAULT '',
            version TEXT NOT NULL DEFAULT '',
            url TEXT NOT NULL DEFAULT '',
            license TEXT NOT NULL DEFAULT '',
            credit_line TEXT NOT NULL DEFAULT '',
            notes TEXT NOT NULL DEFAULT '',
            updated_at TEXT NOT NULL
        );
        CREATE TABLE IF NOT EXISTS asset_origins (
            asset_path TEXT PRIMARY KEY,
            asset_path_cf TEXT NOT NULL,
            source_path TEXT NOT NULL,
            source_path_cf TEXT NOT NULL DEFAULT '',
            source_root TEXT NOT NULL DEFAULT '',
            source_root_cf TEXT NOT NULL DEFAULT '',
            imported_at TEXT NOT NULL
        );
        CREATE INDEX IF NOT EXISTS idx_asset_origins_src ON asset_origins(source_path_cf);
        CREATE INDEX IF NOT EXISTS idx_asset_origins_cf ON asset_origins(asset_path_cf);
    )SQL";
    if (!execSql(db, kSchemaV3, error_out)) return false;
    const std::string now = platform::currentUtcIso8601();
    ScopedStmt st;
    if (!st.prepare(db, "INSERT OR IGNORE INTO schema_migrations (version, applied_at) VALUES (3, ?);", error_out)) {
        return false;
    }
    st.bindText(1, now);
    return sqlite3_step(st.stmt) == SQLITE_DONE;
}

// v4 (PixelTrunk 2.0): asset notes and the recently-used log. Additive, like v3.
bool MetadataRepository::migrateToV4(sqlite3* db, std::string* error_out) {
    static constexpr const char* kSchemaV4 = R"SQL(
        CREATE TABLE IF NOT EXISTS asset_notes (
            asset_path TEXT PRIMARY KEY,
            asset_path_cf TEXT NOT NULL,
            note TEXT NOT NULL,
            updated_at TEXT NOT NULL
        );
        CREATE INDEX IF NOT EXISTS idx_asset_notes_cf ON asset_notes(asset_path_cf);
        CREATE TABLE IF NOT EXISTS recent_items (
            kind INTEGER NOT NULL,
            asset_path_cf TEXT NOT NULL,
            asset_path TEXT NOT NULL,
            at TEXT NOT NULL,
            PRIMARY KEY (kind, asset_path_cf)
        );
        CREATE INDEX IF NOT EXISTS idx_recent_at ON recent_items(kind, at DESC);
    )SQL";
    if (!execSql(db, kSchemaV4, error_out)) return false;
    ScopedStmt st;
    if (!st.prepare(db, "INSERT OR IGNORE INTO schema_migrations (version, applied_at) VALUES (4, ?);", error_out)) return false;
    st.bindText(1, platform::currentUtcIso8601());
    return sqlite3_step(st.stmt) == SQLITE_DONE;
}

// v5 (PixelTrunk 2.2): a licence file per pack and per-asset credit exceptions (B1). Additive.
bool MetadataRepository::migrateToV5(sqlite3* db, std::string* error_out) {
    bool has_col = false;
    {
        ScopedStmt q;
        if (q.prepare(db, "PRAGMA table_info(source_packs);")) {
            while (sqlite3_step(q.stmt) == SQLITE_ROW) has_col = has_col || q.colText(1) == "license_file";
        }
    }
    if (!has_col && !execSql(db, "ALTER TABLE source_packs ADD COLUMN license_file TEXT NOT NULL DEFAULT '';", error_out)) return false;
    static constexpr const char* kSchemaV5 = R"SQL(
        CREATE TABLE IF NOT EXISTS asset_credits (
            asset_path TEXT PRIMARY KEY,
            asset_path_cf TEXT NOT NULL,
            creator TEXT NOT NULL DEFAULT '',
            license TEXT NOT NULL DEFAULT '',
            credit_line TEXT NOT NULL DEFAULT '',
            updated_at TEXT NOT NULL
        );
        CREATE UNIQUE INDEX IF NOT EXISTS idx_asset_credits_cf ON asset_credits(asset_path_cf);
    )SQL";
    if (!execSql(db, kSchemaV5, error_out)) return false;
    ScopedStmt st;
    if (!st.prepare(db, "INSERT OR IGNORE INTO schema_migrations (version, applied_at) VALUES (5, ?);", error_out)) return false;
    st.bindText(1, platform::currentUtcIso8601());
    return sqlite3_step(st.stmt) == SQLITE_DONE;
}

bool MetadataRepository::setAssetCreditOverride(std::string_view project_id, const AssetCreditOverride& ov, std::string* error_out) {
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return false;
    const std::string path = platform::wideToUtf8(normalizeDbAssetPath(ov.asset_path));
    if (path.empty()) {
        if (error_out) *error_out = "An asset path is required.";
        return false;
    }
    ScopedStmt st;
    if (ov.empty()) {
        if (!st.prepare(db, "DELETE FROM asset_credits WHERE asset_path_cf = ?;", error_out)) return false;
        st.bindText(1, platform::caseFoldUtf8(path));
    } else {
        if (!st.prepare(db,
                        "INSERT INTO asset_credits (asset_path, asset_path_cf, creator, license, credit_line, updated_at) "
                        "VALUES (?, ?, ?, ?, ?, ?) ON CONFLICT(asset_path_cf) DO UPDATE SET asset_path = excluded.asset_path, "
                        "creator = excluded.creator, license = excluded.license, credit_line = excluded.credit_line, "
                        "updated_at = excluded.updated_at;",
                        error_out)) {
            return false;
        }
        st.bindText(1, path);
        st.bindText(2, platform::caseFoldUtf8(path));
        st.bindText(3, ov.creator);
        st.bindText(4, ov.license);
        st.bindText(5, ov.credit_line);
        st.bindText(6, platform::currentUtcIso8601());
    }
    if (sqlite3_step(st.stmt) != SQLITE_DONE) {
        if (error_out) *error_out = sqlite3_errmsg(db);
        return false;
    }
    return true;
}

std::unordered_map<std::wstring, AssetCreditOverride> MetadataRepository::getAssetCreditOverrides(std::string_view project_id,
                                                                                                  std::string* error_out) {
    std::unordered_map<std::wstring, AssetCreditOverride> out;
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return out;
    ScopedStmt st;
    if (!st.prepare(db, "SELECT asset_path, creator, license, credit_line, updated_at FROM asset_credits;", error_out)) return out;
    while (sqlite3_step(st.stmt) == SQLITE_ROW) {
        AssetCreditOverride o;
        o.asset_path = platform::utf8ToWide(st.colText(0));
        o.creator = st.colText(1);
        o.license = st.colText(2);
        o.credit_line = st.colText(3);
        o.updated_at = st.colText(4);
        out[platform::caseFold(o.asset_path)] = std::move(o);
    }
    return out;
}

std::optional<AssetCreditOverride> MetadataRepository::getAssetCreditOverride(std::string_view project_id, std::wstring_view asset_path,
                                                                              std::string* error_out) {
    auto all = getAssetCreditOverrides(project_id, error_out);
    const auto it = all.find(platform::caseFold(normalizeDbAssetPath(asset_path)));
    if (it == all.end()) return std::nullopt;
    return it->second;
}

bool MetadataRepository::setNote(std::string_view project_id, std::wstring_view asset_path, std::string_view note, std::string* error_out) {
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return false;
    const std::string path = platform::wideToUtf8(normalizeDbAssetPath(asset_path));
    std::string text(note);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\n')) text.pop_back();
    if (text.size() > 2000) text.resize(2000);
    ScopedStmt st;
    if (text.empty()) {
        if (!st.prepare(db, "DELETE FROM asset_notes WHERE asset_path_cf = ?;", error_out)) return false;
        st.bindText(1, platform::caseFoldUtf8(path));
    } else {
        if (!st.prepare(db,
                        "INSERT INTO asset_notes (asset_path, asset_path_cf, note, updated_at) VALUES (?, ?, ?, ?) "
                        "ON CONFLICT(asset_path) DO UPDATE SET note = excluded.note, updated_at = excluded.updated_at;",
                        error_out)) {
            return false;
        }
        st.bindText(1, path);
        st.bindText(2, platform::caseFoldUtf8(path));
        st.bindText(3, text);
        st.bindText(4, platform::currentUtcIso8601());
    }
    if (sqlite3_step(st.stmt) != SQLITE_DONE) {
        if (error_out) *error_out = sqlite3_errmsg(db);
        return false;
    }
    return true;
}

std::vector<TagUsage> MetadataRepository::listTagUsage(std::string_view project_id, std::string* error_out) {
    std::vector<TagUsage> out;
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return out;
    ScopedStmt st;
    if (!st.prepare(db,
                    "SELECT t.name, COUNT(at.asset_path) FROM tags t LEFT JOIN asset_tags at ON at.tag_id = t.id "
                    "GROUP BY t.id ORDER BY t.name ASC;",
                    error_out)) {
        return out;
    }
    while (sqlite3_step(st.stmt) == SQLITE_ROW) out.push_back({st.colText(0), sqlite3_column_int(st.stmt, 1)});
    return out;
}

int MetadataRepository::renameOrMergeTag(std::string_view project_id, std::string_view from, std::string_view to, std::string* error_out) {
    const std::string src = normalizeTag(from);
    const std::string dst = normalizeTag(to);
    if (src.empty() || dst.empty()) {
        if (error_out) *error_out = "Both tag names are required.";
        return -1;
    }
    if (src == dst) return 0;
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return -1;
    TxGuard tx(db);
    if (!tx.begin(error_out)) return -1;
    auto run = [&](const char* sql, std::initializer_list<std::string> args) -> bool {
        ScopedStmt st;
        if (!st.prepare(db, sql, error_out)) return false;
        int i = 1;
        for (const auto& a : args) st.bindText(i++, a);
        if (sqlite3_step(st.stmt) != SQLITE_DONE) {
            if (error_out) *error_out = sqlite3_errmsg(db);
            return false;
        }
        return true;
    };
    int affected = 0;
    {
        ScopedStmt c;
        if (!c.prepare(db, "SELECT COUNT(*) FROM asset_tags WHERE tag_id = (SELECT id FROM tags WHERE name = ?);", error_out)) return -1;
        c.bindText(1, src);
        if (sqlite3_step(c.stmt) == SQLITE_ROW) affected = sqlite3_column_int(c.stmt, 0);
    }
    if (!run("INSERT OR IGNORE INTO tags (name) VALUES (?);", {dst}) ||
        !run("INSERT OR IGNORE INTO asset_tags (asset_path, tag_id) SELECT asset_path, (SELECT id FROM tags WHERE name = ?) "
             "FROM asset_tags WHERE tag_id = (SELECT id FROM tags WHERE name = ?);",
             {dst, src}) ||
        !run("DELETE FROM tags WHERE name = ?;", {src}) ||
        // Saved searches that filtered on the old tag keep working.
        !run("UPDATE saved_searches SET tag = ? WHERE tag = ?;", {dst, src}) ||
        !run("UPDATE saved_searches SET query = REPLACE(query, ?, ?) WHERE query LIKE ?;", {"#" + src, "#" + dst, "%#" + src + "%"})) {
        return -1;
    }
    if (!tx.commit(error_out)) return -1;
    return affected;
}

bool MetadataRepository::recordRecent(std::string_view project_id, RecentKind kind, const std::vector<std::wstring>& paths, std::string* error_out) {
    if (paths.empty()) return true;
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return false;
    TxGuard tx(db);
    if (!tx.begin(error_out)) return false;
    const std::string now = platform::currentUtcIso8601();
    for (const auto& p : paths) {
        ScopedStmt st;
        if (!st.prepare(db,
                        "INSERT INTO recent_items (kind, asset_path_cf, asset_path, at) VALUES (?, ?, ?, ?) "
                        "ON CONFLICT(kind, asset_path_cf) DO UPDATE SET at = excluded.at, asset_path = excluded.asset_path;",
                        error_out)) {
            return false;
        }
        const std::string path = platform::wideToUtf8(normalizeDbAssetPath(p));
        sqlite3_bind_int(st.stmt, 1, static_cast<int>(kind));
        st.bindText(2, platform::caseFoldUtf8(path));
        st.bindText(3, path);
        st.bindText(4, now);
        if (sqlite3_step(st.stmt) != SQLITE_DONE) {
            if (error_out) *error_out = sqlite3_errmsg(db);
            return false;
        }
    }
    // Keep the log small: 500 newest per kind.
    {
        ScopedStmt prune;
        if (prune.prepare(db,
                          "DELETE FROM recent_items WHERE kind = ? AND asset_path_cf NOT IN "
                          "(SELECT asset_path_cf FROM recent_items WHERE kind = ? ORDER BY at DESC LIMIT 500);",
                          error_out)) {
            sqlite3_bind_int(prune.stmt, 1, static_cast<int>(kind));
            sqlite3_bind_int(prune.stmt, 2, static_cast<int>(kind));
            sqlite3_step(prune.stmt);
        }
    }
    return tx.commit(error_out);
}

std::vector<RecentItem> MetadataRepository::listRecent(std::string_view project_id, RecentKind kind, int limit, std::string* error_out) {
    std::vector<RecentItem> out;
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return out;
    ScopedStmt st;
    if (!st.prepare(db, "SELECT asset_path, at FROM recent_items WHERE kind = ? ORDER BY at DESC LIMIT ?;", error_out)) return out;
    sqlite3_bind_int(st.stmt, 1, static_cast<int>(kind));
    sqlite3_bind_int(st.stmt, 2, limit);
    while (sqlite3_step(st.stmt) == SQLITE_ROW) {
        out.push_back({platform::normalizeSeparators(platform::utf8ToWide(st.colText(0))), kind, st.colText(1)});
    }
    return out;
}

bool MetadataRepository::migrateToV1(sqlite3* db, std::string* error_out) {
    static constexpr const char* kSchemaV1 = R"SQL(
        CREATE TABLE IF NOT EXISTS schema_migrations (
            version INTEGER PRIMARY KEY,
            applied_at TEXT NOT NULL
        );
        CREATE TABLE IF NOT EXISTS assets_meta (
            path TEXT PRIMARY KEY,
            path_cf TEXT NOT NULL,
            favorite INTEGER NOT NULL DEFAULT 0,
            updated_at TEXT NOT NULL
        );
        CREATE INDEX IF NOT EXISTS idx_assets_meta_cf ON assets_meta(path_cf);
        CREATE TABLE IF NOT EXISTS tags (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            name TEXT NOT NULL UNIQUE
        );
        CREATE TABLE IF NOT EXISTS asset_tags (
            asset_path TEXT NOT NULL,
            tag_id INTEGER NOT NULL,
            PRIMARY KEY (asset_path, tag_id),
            FOREIGN KEY (tag_id) REFERENCES tags(id) ON DELETE CASCADE
        );
        CREATE INDEX IF NOT EXISTS idx_asset_tags_path ON asset_tags(asset_path);
        CREATE TABLE IF NOT EXISTS collections (
            id TEXT PRIMARY KEY,
            name TEXT NOT NULL,
            color_hex TEXT NOT NULL DEFAULT '#4F8CFF',
            sort_order INTEGER NOT NULL DEFAULT 0,
            created_at TEXT NOT NULL
        );
        CREATE TABLE IF NOT EXISTS collection_assets (
            collection_id TEXT NOT NULL,
            asset_path TEXT NOT NULL,
            PRIMARY KEY (collection_id, asset_path),
            FOREIGN KEY (collection_id) REFERENCES collections(id) ON DELETE CASCADE
        );
        CREATE INDEX IF NOT EXISTS idx_collection_assets_path ON collection_assets(asset_path);
        CREATE TABLE IF NOT EXISTS saved_searches (
            id TEXT PRIMARY KEY,
            name TEXT NOT NULL,
            query TEXT NOT NULL DEFAULT '',
            fmt TEXT NOT NULL DEFAULT 'ALL',
            dimension_filter TEXT NOT NULL DEFAULT 'ANY',
            transparency_filter TEXT NOT NULL DEFAULT 'ANY',
            favorites_only INTEGER NOT NULL DEFAULT 0,
            tag TEXT NOT NULL DEFAULT '',
            orientation TEXT NOT NULL DEFAULT 'ANY',
            created_at TEXT NOT NULL
        );
    )SQL";

    if (!execSql(db, kSchemaV1, error_out)) return false;
    ScopedStmt st;
    if (!st.prepare(db, "INSERT OR IGNORE INTO schema_migrations (version, applied_at) VALUES (1, ?);", error_out)) {
        return false;
    }
    st.bindText(1, platform::currentUtcIso8601());
    return sqlite3_step(st.stmt) == SQLITE_DONE;
}

bool MetadataRepository::migrateToV2(sqlite3* db, std::string* error_out) {
    static constexpr const char* kSchemaV2 = R"SQL(
        CREATE TABLE IF NOT EXISTS hidden_items (
            path TEXT PRIMARY KEY,
            path_cf TEXT NOT NULL,
            is_dir INTEGER NOT NULL DEFAULT 0,
            hidden_at TEXT NOT NULL
        );
        CREATE INDEX IF NOT EXISTS idx_hidden_items_cf ON hidden_items(path_cf);
    )SQL";

    if (!execSql(db, kSchemaV2, error_out)) return false;
    ScopedStmt st;
    if (!st.prepare(db, "INSERT OR IGNORE INTO schema_migrations (version, applied_at) VALUES (2, ?);", error_out)) {
        return false;
    }
    st.bindText(1, platform::currentUtcIso8601());
    return sqlite3_step(st.stmt) == SQLITE_DONE;
}

int MetadataRepository::schemaVersion(std::string_view project_id, std::string* error_out) {
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    return db ? queryUserVersion(db) : 0;
}

std::unordered_map<std::wstring, AssetMetadataBundle> MetadataRepository::getProjectAssetMetadataMap(
    std::string_view project_id,
    std::string* error_out) {
    std::unordered_map<std::wstring, AssetMetadataBundle> out;
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return out;

    {
        ScopedStmt st;
        if (st.prepare(db, "SELECT path, favorite FROM assets_meta WHERE favorite != 0;", error_out)) {
            while (sqlite3_step(st.stmt) == SQLITE_ROW) {
                const std::wstring key = platform::caseFold(platform::normalizeSeparators(platform::utf8ToWide(st.colText(0))));
                out[key].favorite = sqlite3_column_int(st.stmt, 1) != 0;
            }
        }
    }
    {
        ScopedStmt st;
        if (st.prepare(db,
                       "SELECT at.asset_path, t.name FROM asset_tags at "
                       "JOIN tags t ON t.id = at.tag_id ORDER BY t.name ASC;",
                       error_out)) {
            while (sqlite3_step(st.stmt) == SQLITE_ROW) {
                const std::wstring key = platform::caseFold(platform::normalizeSeparators(platform::utf8ToWide(st.colText(0))));
                out[key].tags.push_back(st.colText(1));
            }
        }
    }
    {
        ScopedStmt st;
        if (st.prepare(db, "SELECT asset_path, collection_id FROM collection_assets;", error_out)) {
            while (sqlite3_step(st.stmt) == SQLITE_ROW) {
                const std::wstring key = platform::caseFold(platform::normalizeSeparators(platform::utf8ToWide(st.colText(0))));
                out[key].collection_ids.push_back(st.colText(1));
            }
        }
    }
    {
        ScopedStmt st;
        if (st.prepare(db, "SELECT asset_path, note FROM asset_notes;", error_out)) {
            while (sqlite3_step(st.stmt) == SQLITE_ROW) {
                const std::wstring key = platform::caseFold(platform::normalizeSeparators(platform::utf8ToWide(st.colText(0))));
                out[key].note = st.colText(1);
            }
        }
    }
    return out;
}

bool MetadataRepository::setFavorite(
    std::string_view project_id,
    std::wstring_view asset_path,
    bool favorite,
    std::string* error_out) {
    return setFavoritesBulk(project_id, {std::wstring(asset_path)}, favorite, error_out);
}

bool MetadataRepository::setFavoritesBulk(
    std::string_view project_id,
    const std::vector<std::wstring>& asset_paths,
    bool favorite,
    std::string* error_out) {
    if (asset_paths.empty()) return true;
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return false;

    TxGuard tx(db);
    if (!tx.begin(error_out)) return false;

    ScopedStmt st;
    if (!st.prepare(db,
                    "INSERT INTO assets_meta (path, path_cf, favorite, updated_at) VALUES (?, ?, ?, ?) "
                    "ON CONFLICT(path) DO UPDATE SET favorite = excluded.favorite, updated_at = excluded.updated_at;",
                    error_out)) {
        return false;
    }

    const std::string now = platform::currentUtcIso8601();
    for (const auto& raw : asset_paths) {
        const std::wstring norm = normalizeDbAssetPath(raw);
        const std::string p_utf8 = platform::wideToUtf8(norm);
        const std::string cf_utf8 = platform::wideToUtf8(platform::caseFold(norm));
        sqlite3_reset(st.stmt);
        sqlite3_clear_bindings(st.stmt);
        st.bindText(1, p_utf8);
        st.bindText(2, cf_utf8);
        st.bindInt(3, favorite ? 1 : 0);
        st.bindText(4, now);
        if (sqlite3_step(st.stmt) != SQLITE_DONE) {
            if (error_out) *error_out = sqlite3_errmsg(db);
            return false;
        }
    }
    return tx.commit(error_out);
}

std::string MetadataRepository::normalizeTag(std::string_view raw_tag) {
    QString q = QString::fromUtf8(raw_tag.data(), static_cast<qsizetype>(raw_tag.size())).trimmed();
    while (q.startsWith(QLatin1Char('#'))) {
        q.remove(0, 1);
    }
    return q.trimmed().toLower().toStdString();
}

bool MetadataRepository::addTag(
    std::string_view project_id,
    std::wstring_view asset_path,
    std::string_view tag,
    std::string* error_out) {
    return addTagBulk(project_id, {std::wstring(asset_path)}, tag, error_out);
}

bool MetadataRepository::addTagBulk(
    std::string_view project_id,
    const std::vector<std::wstring>& asset_paths,
    std::string_view tag,
    std::string* error_out) {
    const std::string clean = normalizeTag(tag);
    if (clean.empty() || asset_paths.empty()) return true;

    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return false;

    TxGuard tx(db);
    if (!tx.begin(error_out)) return false;

    {
        ScopedStmt ins_tag;
        if (!ins_tag.prepare(db, "INSERT OR IGNORE INTO tags (name) VALUES (?);", error_out)) return false;
        ins_tag.bindText(1, clean);
        if (sqlite3_step(ins_tag.stmt) != SQLITE_DONE) {
            if (error_out) *error_out = sqlite3_errmsg(db);
            return false;
        }
    }

    sqlite3_int64 tag_id = 0;
    {
        ScopedStmt sel_tag;
        if (!sel_tag.prepare(db, "SELECT id FROM tags WHERE name = ?;", error_out)) return false;
        sel_tag.bindText(1, clean);
        if (sqlite3_step(sel_tag.stmt) != SQLITE_ROW) {
            if (error_out) *error_out = "Failed to resolve tag ID.";
            return false;
        }
        tag_id = sqlite3_column_int64(sel_tag.stmt, 0);
    }

    ScopedStmt link_stmt;
    if (!link_stmt.prepare(db, "INSERT OR IGNORE INTO asset_tags (asset_path, tag_id) VALUES (?, ?);", error_out)) {
        return false;
    }
    for (const auto& raw : asset_paths) {
        const std::string p_utf8 = platform::wideToUtf8(normalizeDbAssetPath(raw));
        sqlite3_reset(link_stmt.stmt);
        sqlite3_clear_bindings(link_stmt.stmt);
        link_stmt.bindText(1, p_utf8);
        link_stmt.bindInt64(2, tag_id);
        if (sqlite3_step(link_stmt.stmt) != SQLITE_DONE) {
            if (error_out) *error_out = sqlite3_errmsg(db);
            return false;
        }
    }
    return tx.commit(error_out);
}

bool MetadataRepository::removeTag(
    std::string_view project_id,
    std::wstring_view asset_path,
    std::string_view tag,
    std::string* error_out) {
    const std::string clean = normalizeTag(tag);
    if (clean.empty()) return true;

    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return false;

    TxGuard tx(db);
    if (!tx.begin(error_out)) return false;

    sqlite3_int64 tag_id = -1;
    {
        ScopedStmt sel;
        if (!sel.prepare(db, "SELECT id FROM tags WHERE name = ?;", error_out)) return false;
        sel.bindText(1, clean);
        if (sqlite3_step(sel.stmt) == SQLITE_ROW) {
            tag_id = sqlite3_column_int64(sel.stmt, 0);
        }
    }
    if (tag_id >= 0) {
        const std::string p_utf8 = platform::wideToUtf8(normalizeDbAssetPath(asset_path));
        {
            ScopedStmt del;
            if (!del.prepare(db, "DELETE FROM asset_tags WHERE asset_path = ? AND tag_id = ?;", error_out)) return false;
            del.bindText(1, p_utf8);
            del.bindInt64(2, tag_id);
            sqlite3_step(del.stmt);
        }
        {
            ScopedStmt prune;
            if (!prune.prepare(db, "DELETE FROM tags WHERE id = ? AND NOT EXISTS (SELECT 1 FROM asset_tags WHERE tag_id = ?);", error_out)) return false;
            prune.bindInt64(1, tag_id);
            prune.bindInt64(2, tag_id);
            sqlite3_step(prune.stmt);
        }
    }
    return tx.commit(error_out);
}

std::vector<CollectionItem> MetadataRepository::listCollections(
    std::string_view project_id,
    std::string* error_out) {
    std::vector<CollectionItem> out;
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return out;

    ScopedStmt st;
    if (!st.prepare(db, "SELECT id, name, color_hex, sort_order FROM collections ORDER BY sort_order ASC, created_at ASC;", error_out)) {
        return out;
    }
    while (sqlite3_step(st.stmt) == SQLITE_ROW) {
        CollectionItem item;
        item.id = st.colText(0);
        item.name = st.colText(1);
        item.color_hex = st.colText(2);
        item.sort_order = sqlite3_column_int(st.stmt, 3);
        out.push_back(std::move(item));
    }
    return out;
}

std::optional<CollectionItem> MetadataRepository::createCollection(
    std::string_view project_id,
    std::string_view name,
    std::string_view color_hex,
    std::string* error_out) {
    const std::string clean = QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size())).trimmed().toStdString();
    if (clean.empty()) {
        if (error_out) *error_out = "Collection name cannot be empty.";
        return std::nullopt;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return std::nullopt;

    TxGuard tx(db);
    if (!tx.begin(error_out)) return std::nullopt;

    int next_order = 1;
    {
        ScopedStmt mx;
        if (mx.prepare(db, "SELECT COALESCE(MAX(sort_order), 0) FROM collections;")) {
            if (sqlite3_step(mx.stmt) == SQLITE_ROW) {
                next_order = sqlite3_column_int(mx.stmt, 0) + 1;
            }
        }
    }

    const std::string cid = platform::generateUuidV4();
    const std::string col_str = color_hex.empty() ? std::string("#4F8CFF") : std::string(color_hex);
    {
        ScopedStmt ins;
        if (!ins.prepare(db, "INSERT INTO collections (id, name, color_hex, sort_order, created_at) VALUES (?, ?, ?, ?, ?);", error_out)) {
            return std::nullopt;
        }
        ins.bindText(1, cid);
        ins.bindText(2, clean);
        ins.bindText(3, col_str);
        ins.bindInt(4, next_order);
        ins.bindText(5, platform::currentUtcIso8601());
        if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
            if (error_out) *error_out = sqlite3_errmsg(db);
            return std::nullopt;
        }
    }

    if (!tx.commit(error_out)) return std::nullopt;
    return CollectionItem{cid, clean, col_str, next_order};
}

bool MetadataRepository::deleteCollection(
    std::string_view project_id,
    std::string_view collection_id,
    std::string* error_out) {
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return false;

    TxGuard tx(db);
    if (!tx.begin(error_out)) return false;
    ScopedStmt st;
    if (!st.prepare(db, "DELETE FROM collections WHERE id = ?;", error_out)) return false;
    st.bindText(1, collection_id);
    if (sqlite3_step(st.stmt) != SQLITE_DONE) {
        if (error_out) *error_out = sqlite3_errmsg(db);
        return false;
    }
    return tx.commit(error_out);
}

bool MetadataRepository::addToCollection(
    std::string_view project_id,
    std::wstring_view asset_path,
    std::string_view collection_id,
    std::string* error_out) {
    return addToCollectionBulk(project_id, {std::wstring(asset_path)}, collection_id, error_out);
}

bool MetadataRepository::addToCollectionBulk(
    std::string_view project_id,
    const std::vector<std::wstring>& asset_paths,
    std::string_view collection_id,
    std::string* error_out) {
    if (asset_paths.empty() || collection_id.empty()) return true;

    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return false;

    TxGuard tx(db);
    if (!tx.begin(error_out)) return false;

    ScopedStmt st;
    if (!st.prepare(db, "INSERT OR IGNORE INTO collection_assets (collection_id, asset_path) VALUES (?, ?);", error_out)) {
        return false;
    }
    for (const auto& raw : asset_paths) {
        const std::string p_utf8 = platform::wideToUtf8(normalizeDbAssetPath(raw));
        sqlite3_reset(st.stmt);
        sqlite3_clear_bindings(st.stmt);
        st.bindText(1, collection_id);
        st.bindText(2, p_utf8);
        if (sqlite3_step(st.stmt) != SQLITE_DONE) {
            if (error_out) *error_out = sqlite3_errmsg(db);
            return false;
        }
    }
    return tx.commit(error_out);
}

bool MetadataRepository::removeFromCollection(
    std::string_view project_id,
    std::wstring_view asset_path,
    std::string_view collection_id,
    std::string* error_out) {
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return false;

    TxGuard tx(db);
    if (!tx.begin(error_out)) return false;
    ScopedStmt st;
    if (!st.prepare(db, "DELETE FROM collection_assets WHERE collection_id = ? AND asset_path = ?;", error_out)) {
        return false;
    }
    st.bindText(1, collection_id);
    st.bindText(2, platform::wideToUtf8(normalizeDbAssetPath(asset_path)));
    if (sqlite3_step(st.stmt) != SQLITE_DONE) {
        if (error_out) *error_out = sqlite3_errmsg(db);
        return false;
    }
    return tx.commit(error_out);
}

std::vector<SavedSearchItem> MetadataRepository::listSavedSearches(
    std::string_view project_id,
    std::string* error_out) {
    std::vector<SavedSearchItem> out;
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return out;

    ScopedStmt st;
    if (!st.prepare(db,
                    "SELECT id, name, query, fmt, dimension_filter, transparency_filter, "
                    "favorites_only, tag, orientation FROM saved_searches ORDER BY created_at ASC;",
                    error_out)) {
        return out;
    }
    while (sqlite3_step(st.stmt) == SQLITE_ROW) {
        SavedSearchItem s;
        s.id = st.colText(0);
        s.name = st.colText(1);
        s.query = st.colText(2);
        s.fmt = st.colText(3);
        s.dimension_filter = st.colText(4);
        s.transparency_filter = st.colText(5);
        s.favorites_only = sqlite3_column_int(st.stmt, 6) != 0;
        s.tag = st.colText(7);
        s.orientation = st.colText(8);
        out.push_back(std::move(s));
    }
    return out;
}

std::optional<SavedSearchItem> MetadataRepository::saveSearch(
    std::string_view project_id,
    const SavedSearchItem& item,
    std::string* error_out) {
    SavedSearchItem out = item;
    out.name = QString::fromStdString(item.name).trimmed().toStdString();
    if (out.name.empty()) {
        if (error_out) *error_out = "Saved search name cannot be empty.";
        return std::nullopt;
    }
    if (out.id.empty()) {
        out.id = platform::generateUuidV4();
    }

    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return std::nullopt;

    TxGuard tx(db);
    if (!tx.begin(error_out)) return std::nullopt;
    ScopedStmt st;
    if (!st.prepare(db,
                    "INSERT OR REPLACE INTO saved_searches ("
                    "id, name, query, fmt, dimension_filter, transparency_filter, "
                    "favorites_only, tag, orientation, created_at"
                    ") VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?);",
                    error_out)) {
        return std::nullopt;
    }
    st.bindText(1, out.id);
    st.bindText(2, out.name);
    st.bindText(3, out.query);
    st.bindText(4, out.fmt);
    st.bindText(5, out.dimension_filter);
    st.bindText(6, out.transparency_filter);
    st.bindInt(7, out.favorites_only ? 1 : 0);
    st.bindText(8, out.tag);
    st.bindText(9, out.orientation);
    st.bindText(10, platform::currentUtcIso8601());
    if (sqlite3_step(st.stmt) != SQLITE_DONE) {
        if (error_out) *error_out = sqlite3_errmsg(db);
        return std::nullopt;
    }
    if (!tx.commit(error_out)) return std::nullopt;
    return out;
}

bool MetadataRepository::deleteSavedSearch(
    std::string_view project_id,
    std::string_view search_id,
    std::string* error_out) {
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return false;

    TxGuard tx(db);
    if (!tx.begin(error_out)) return false;
    ScopedStmt st;
    if (!st.prepare(db, "DELETE FROM saved_searches WHERE id = ?;", error_out)) return false;
    st.bindText(1, search_id);
    if (sqlite3_step(st.stmt) != SQLITE_DONE) {
        if (error_out) *error_out = sqlite3_errmsg(db);
        return false;
    }
    return tx.commit(error_out);
}

std::vector<HiddenItemRecord> MetadataRepository::hideItems(
    std::string_view project_id,
    const std::vector<std::pair<std::wstring, bool>>& items,
    std::string* error_out) {
    std::vector<HiddenItemRecord> added;
    if (items.empty()) return added;

    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return added;

    TxGuard tx(db);
    if (!tx.begin(error_out)) return added;

    ScopedStmt chk;
    ScopedStmt ins;
    if (!chk.prepare(db, "SELECT 1 FROM hidden_items WHERE path_cf = ?;", error_out) ||
        !ins.prepare(db, "INSERT INTO hidden_items (path, path_cf, is_dir, hidden_at) VALUES (?, ?, ?, ?);", error_out)) {
        return added;
    }

    const std::string now = platform::currentUtcIso8601();
    for (const auto& [raw_p, is_dir] : items) {
        const std::wstring norm = normalizeDbAssetPath(raw_p);
        const std::wstring cf = platform::caseFold(norm);
        const std::string p_utf8 = platform::wideToUtf8(norm);
        const std::string cf_utf8 = platform::wideToUtf8(cf);

        sqlite3_reset(chk.stmt);
        sqlite3_clear_bindings(chk.stmt);
        chk.bindText(1, cf_utf8);
        if (sqlite3_step(chk.stmt) == SQLITE_ROW) {
            continue;
        }

        sqlite3_reset(ins.stmt);
        sqlite3_clear_bindings(ins.stmt);
        ins.bindText(1, p_utf8);
        ins.bindText(2, cf_utf8);
        ins.bindInt(3, is_dir ? 1 : 0);
        ins.bindText(4, now);
        if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
            if (error_out) *error_out = sqlite3_errmsg(db);
            added.clear();
            return added;
        }
        added.push_back(HiddenItemRecord{norm, cf, is_dir, now, true});
    }

    if (!tx.commit(error_out)) {
        added.clear();
    }
    return added;
}

int MetadataRepository::unhideItems(
    std::string_view project_id,
    const std::vector<std::wstring>& paths,
    std::string* error_out) {
    if (paths.empty()) return 0;
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return 0;

    TxGuard tx(db);
    if (!tx.begin(error_out)) return 0;

    ScopedStmt del;
    if (!del.prepare(db, "DELETE FROM hidden_items WHERE path_cf = ?;", error_out)) return 0;
    int removed = 0;
    for (const auto& p : paths) {
        const std::string cf_utf8 = platform::wideToUtf8(platform::caseFold(normalizeDbAssetPath(p)));
        sqlite3_reset(del.stmt);
        sqlite3_clear_bindings(del.stmt);
        del.bindText(1, cf_utf8);
        if (sqlite3_step(del.stmt) == SQLITE_DONE) {
            removed += sqlite3_changes(db);
        }
    }
    return tx.commit(error_out) ? removed : 0;
}

int MetadataRepository::unhideAll(std::string_view project_id, std::string* error_out) {
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return 0;

    TxGuard tx(db);
    if (!tx.begin(error_out)) return 0;
    if (!execSql(db, "DELETE FROM hidden_items;", error_out)) return 0;
    const int removed = sqlite3_changes(db);
    return tx.commit(error_out) ? removed : 0;
}

std::vector<HiddenItemRecord> MetadataRepository::listHiddenItems(
    std::string_view project_id,
    std::string* error_out) {
    std::vector<HiddenItemRecord> out;
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return out;

    ScopedStmt st;
    if (!st.prepare(db, "SELECT path, path_cf, is_dir, hidden_at FROM hidden_items ORDER BY hidden_at DESC, path ASC;", error_out)) {
        return out;
    }
    while (sqlite3_step(st.stmt) == SQLITE_ROW) {
        HiddenItemRecord r;
        r.path = platform::utf8ToWide(st.colText(0));
        r.path_cf = platform::utf8ToWide(st.colText(1));
        r.is_dir = sqlite3_column_int(st.stmt, 2) != 0;
        r.hidden_at = st.colText(3);
        r.exists_on_disk = GetFileAttributesW(platform::toExtendedPath(r.path).c_str()) != INVALID_FILE_ATTRIBUTES;
        out.push_back(std::move(r));
    }
    return out;
}

bool MetadataRepository::rekeyAssetPathInTx(
    sqlite3* db,
    const std::string& old_utf8,
    const std::string& new_utf8,
    std::string* error_out) {
    if (old_utf8 == new_utf8) return true;
    const std::string temp_p = "__iao_rekey_" + platform::generateHexId32() + "__";
    const std::string now = platform::currentUtcIso8601();
    const std::string old_cf = platform::caseFoldUtf8(old_utf8);
    const std::string new_cf = platform::caseFoldUtf8(new_utf8);

    auto runUpdate = [&](const char* sql, const std::vector<std::string>& args) -> bool {
        ScopedStmt st;
        if (!st.prepare(db, sql, error_out)) return false;
        for (std::size_t i = 0; i < args.size(); ++i) {
            st.bindText(static_cast<int>(i + 1), args[i]);
        }
        if (sqlite3_step(st.stmt) != SQLITE_DONE) {
            if (error_out) *error_out = sqlite3_errmsg(db);
            return false;
        }
        return true;
    };

    return runUpdate("UPDATE assets_meta SET path = ?, path_cf = ?, updated_at = ? WHERE path_cf = ?;",
                     {temp_p, temp_p, now, old_cf}) &&
           runUpdate("UPDATE OR IGNORE asset_tags SET asset_path = ? WHERE lower(asset_path) = ?;",
                     {temp_p, old_cf}) &&
           runUpdate("UPDATE OR IGNORE collection_assets SET asset_path = ? WHERE lower(asset_path) = ?;",
                     {temp_p, old_cf}) &&
           runUpdate("UPDATE assets_meta SET path = ?, path_cf = ?, updated_at = ? WHERE path = ?;",
                     {new_utf8, new_cf, now, temp_p}) &&
           runUpdate("UPDATE OR IGNORE asset_tags SET asset_path = ? WHERE asset_path = ?;",
                     {new_utf8, temp_p}) &&
           runUpdate("UPDATE OR IGNORE collection_assets SET asset_path = ? WHERE asset_path = ?;",
                     {new_utf8, temp_p}) &&
           runUpdate("UPDATE OR IGNORE hidden_items SET path = ?, path_cf = ? WHERE path_cf = ?;",
                     {new_utf8, new_cf, old_cf}) &&
           runUpdate("UPDATE OR REPLACE asset_notes SET asset_path = ?, asset_path_cf = ? WHERE asset_path_cf = ?;",
                     {new_utf8, new_cf, old_cf}) &&
           runUpdate("UPDATE OR REPLACE recent_items SET asset_path = ?, asset_path_cf = ? WHERE asset_path_cf = ?;",
                     {new_utf8, new_cf, old_cf}) &&
           runUpdate("UPDATE OR REPLACE asset_credits SET asset_path = ?, asset_path_cf = ? WHERE asset_path_cf = ?;",
                     {new_utf8, new_cf, old_cf}) &&
           // v3 provenance follows the Workspace file, and its reference follows a renamed Source file.
           runUpdate("UPDATE OR REPLACE asset_origins SET asset_path = ?, asset_path_cf = ? WHERE asset_path_cf = ?;",
                     {temp_p, temp_p, old_cf}) &&
           runUpdate("UPDATE OR REPLACE asset_origins SET asset_path = ?, asset_path_cf = ? WHERE asset_path = ?;",
                     {new_utf8, new_cf, temp_p}) &&
           runUpdate("UPDATE asset_origins SET source_path = ?, source_path_cf = ? WHERE source_path_cf = ?;",
                     {new_utf8, new_cf, old_cf}) &&
           runUpdate("UPDATE asset_origins SET source_root = ?, source_root_cf = ? WHERE source_root_cf = ?;",
                     {new_utf8, new_cf, old_cf}) &&
           runUpdate("UPDATE OR REPLACE source_packs SET root = ?, root_cf = ? WHERE root_cf = ?;",
                     {new_utf8, new_cf, old_cf});
}

bool MetadataRepository::applyPathUpdates(
    std::string_view project_id,
    const std::vector<MetadataPathUpdate>& updates,
    std::string* error_out) {
    if (updates.empty()) return true;

    std::vector<std::pair<std::wstring, std::wstring>> pairs;
    std::vector<std::pair<std::wstring, std::wstring>> prefix_rewrites;
    std::vector<std::wstring> unhide_paths;

    for (const auto& u : updates) {
        if (u.kind == "file_rename" || u.kind == "file_move") {
            if (!u.old_path.empty() && !u.new_path.empty()) {
                pairs.emplace_back(normalizeDbAssetPath(u.old_path), normalizeDbAssetPath(u.new_path));
            }
        } else if (u.kind == "folder_rename" || u.kind == "folder_move") {
            if (!u.old_path.empty() && !u.new_path.empty()) {
                pairs.emplace_back(normalizeDbAssetPath(u.old_path), normalizeDbAssetPath(u.new_path));
                if (u.descendant_mappings.empty()) {
                    prefix_rewrites.emplace_back(normalizeDbAssetPath(u.old_path), normalizeDbAssetPath(u.new_path));
                }
            }
            for (const auto& [old_d, new_d] : u.descendant_mappings) {
                pairs.emplace_back(normalizeDbAssetPath(old_d), normalizeDbAssetPath(new_d));
            }
        } else if (u.kind == "source_reconnect" || u.kind == "workspace_rename" || u.kind == "workspace_reconnect") {
            if (!u.old_path.empty() && !u.new_path.empty()) {
                prefix_rewrites.emplace_back(normalizeDbAssetPath(u.old_path), normalizeDbAssetPath(u.new_path));
            }
        } else if (u.kind == "unhide_items") {
            for (const auto& p : u.paths) unhide_paths.push_back(p);
        }
    }

    if (!unhide_paths.empty()) {
        unhideItems(project_id, unhide_paths, error_out);
    }
    if (pairs.empty() && prefix_rewrites.empty()) {
        return true;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return false;

    TxGuard tx(db);
    if (!tx.begin(error_out)) return false;

    for (const auto& [old_w, new_w] : pairs) {
        if (!rekeyAssetPathInTx(db, platform::wideToUtf8(old_w), platform::wideToUtf8(new_w), error_out)) {
            return false;
        }
    }

    for (const auto& [old_pref_w, new_pref_w] : prefix_rewrites) {
        if (old_pref_w == new_pref_w) continue;
        std::wstring old_sep = old_pref_w;
        if (!old_sep.empty() && old_sep.back() != platform::kSep) old_sep.push_back(platform::kSep);
        const std::string pattern = platform::wideToUtf8(platform::caseFold(old_sep)) + "%";

        std::vector<std::string> matched_paths;
        {
            ScopedStmt q;
            if (!q.prepare(db,
                           "SELECT path FROM assets_meta WHERE path_cf LIKE ? "
                           "UNION SELECT asset_path FROM asset_tags WHERE lower(asset_path) LIKE ? "
                           "UNION SELECT asset_path FROM collection_assets WHERE lower(asset_path) LIKE ? "
                           "UNION SELECT path FROM hidden_items WHERE path_cf LIKE ? "
                           "UNION SELECT asset_path FROM asset_origins WHERE asset_path_cf LIKE ? "
                           "UNION SELECT source_path FROM asset_origins WHERE source_path_cf LIKE ? "
                           "UNION SELECT asset_path FROM asset_notes WHERE asset_path_cf LIKE ? "
                           "UNION SELECT asset_path FROM recent_items WHERE asset_path_cf LIKE ? "
                           "UNION SELECT asset_path FROM asset_credits WHERE asset_path_cf LIKE ?;",
                           error_out)) {
                return false;
            }
            for (int bi = 1; bi <= 9; ++bi) q.bindText(bi, pattern);
            while (sqlite3_step(q.stmt) == SQLITE_ROW) {
                matched_paths.push_back(q.colText(0));
            }
        }
        // The prefix itself is a key for v3 rows (a pack's Source root, an origin's source_root).
        {
            const std::string old_root_utf8 = platform::wideToUtf8(old_pref_w);
            const std::string new_root_utf8 = platform::wideToUtf8(new_pref_w);
            ScopedStmt up1;
            ScopedStmt up2;
            if (!up1.prepare(db, "UPDATE OR REPLACE source_packs SET root = ?, root_cf = ? WHERE root_cf = ?;", error_out) ||
                !up2.prepare(db, "UPDATE asset_origins SET source_root = ?, source_root_cf = ? WHERE source_root_cf = ?;",
                             error_out)) {
                return false;
            }
            up1.bindText(1, new_root_utf8);
            up1.bindText(2, platform::caseFoldUtf8(new_root_utf8));
            up1.bindText(3, platform::caseFoldUtf8(old_root_utf8));
            up2.bindText(1, new_root_utf8);
            up2.bindText(2, platform::caseFoldUtf8(new_root_utf8));
            up2.bindText(3, platform::caseFoldUtf8(old_root_utf8));
            if (sqlite3_step(up1.stmt) != SQLITE_DONE || sqlite3_step(up2.stmt) != SQLITE_DONE) {
                if (error_out) *error_out = sqlite3_errmsg(db);
                return false;
            }
        }
        for (const auto& cur_utf8 : matched_paths) {
            const std::wstring cur_w = platform::normalizeSeparators(platform::utf8ToWide(cur_utf8));
            if (cur_w.size() > old_sep.size() && platform::isSubpathOrEqual(cur_w, old_pref_w)) {
                std::wstring rel = cur_w.substr(old_sep.size());
                std::wstring updated_w = new_pref_w;
                if (!updated_w.empty() && updated_w.back() != platform::kSep) updated_w.push_back(platform::kSep);
                updated_w += rel;
                if (!rekeyAssetPathInTx(db, cur_utf8, platform::wideToUtf8(updated_w), error_out)) {
                    return false;
                }
            }
        }
    }

    return tx.commit(error_out);
}

std::vector<SourcePackInfo> MetadataRepository::listSourcePacks(std::string_view project_id, std::string* error_out) {
    std::vector<SourcePackInfo> out;
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return out;
    ScopedStmt st;
    if (!st.prepare(db,
                    "SELECT root, pack_name, creator, version, url, license, credit_line, notes, updated_at, license_file "
                    "FROM source_packs ORDER BY root_cf;",
                    error_out)) {
        return out;
    }
    while (sqlite3_step(st.stmt) == SQLITE_ROW) {
        SourcePackInfo p;
        p.root = platform::utf8ToWide(st.colText(0));
        p.pack_name = st.colText(1);
        p.creator = st.colText(2);
        p.version = st.colText(3);
        p.url = st.colText(4);
        p.license = st.colText(5);
        p.credit_line = st.colText(6);
        p.notes = st.colText(7);
        p.updated_at = st.colText(8);
        p.license_file = platform::utf8ToWide(st.colText(9));
        out.push_back(std::move(p));
    }
    return out;
}

std::optional<SourcePackInfo> MetadataRepository::getSourcePack(
    std::string_view project_id, std::wstring_view root, std::string* error_out) {
    const std::wstring root_cf = platform::caseFold(normalizeDbAssetPath(root));
    for (auto& p : listSourcePacks(project_id, error_out)) {
        if (platform::caseFold(p.root) == root_cf) return p;
    }
    return std::nullopt;
}

bool MetadataRepository::upsertSourcePack(std::string_view project_id, const SourcePackInfo& info, std::string* error_out) {
    if (info.root.empty()) {
        if (error_out) *error_out = "A Source root is required.";
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return false;
    const std::string root = platform::wideToUtf8(normalizeDbAssetPath(info.root));
    ScopedStmt st;
    if (!st.prepare(db,
                    "INSERT INTO source_packs (root_cf, root, pack_name, creator, version, url, license, credit_line, "
                    "notes, updated_at, license_file) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
                    "ON CONFLICT(root_cf) DO UPDATE SET root = excluded.root, pack_name = excluded.pack_name, "
                    "creator = excluded.creator, version = excluded.version, url = excluded.url, "
                    "license = excluded.license, credit_line = excluded.credit_line, notes = excluded.notes, "
                    "updated_at = excluded.updated_at, license_file = excluded.license_file;",
                    error_out)) {
        return false;
    }
    st.bindText(1, platform::caseFoldUtf8(root));
    st.bindText(2, root);
    st.bindText(3, info.pack_name);
    st.bindText(4, info.creator);
    st.bindText(5, info.version);
    st.bindText(6, info.url);
    st.bindText(7, info.license);
    st.bindText(8, info.credit_line);
    st.bindText(9, info.notes);
    st.bindText(10, platform::currentUtcIso8601());
    st.bindText(11, platform::wideToUtf8(info.license_file));
    if (sqlite3_step(st.stmt) != SQLITE_DONE) {
        if (error_out) *error_out = sqlite3_errmsg(db);
        return false;
    }
    return true;
}

bool MetadataRepository::recordAssetOrigins(
    std::string_view project_id, const std::vector<AssetOrigin>& origins, std::string* error_out) {
    if (origins.empty()) return true;
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return false;
    TxGuard tx(db);
    if (!tx.begin(error_out)) return false;
    ScopedStmt st;
    if (!st.prepare(db,
                    "INSERT OR REPLACE INTO asset_origins (asset_path, asset_path_cf, source_path, source_path_cf, "
                    "source_root, source_root_cf, imported_at) VALUES (?, ?, ?, ?, ?, ?, ?);",
                    error_out)) {
        return false;
    }
    const std::string now = platform::currentUtcIso8601();
    for (const auto& o : origins) {
        const std::string ap = platform::wideToUtf8(normalizeDbAssetPath(o.asset_path));
        sqlite3_reset(st.stmt);
        st.bindText(1, ap);
        st.bindText(2, platform::caseFoldUtf8(ap));
        const std::string sp = platform::wideToUtf8(normalizeDbAssetPath(o.source_path));
        const std::string sr = o.source_root.empty() ? std::string{} : platform::wideToUtf8(normalizeDbAssetPath(o.source_root));
        st.bindText(3, sp);
        st.bindText(4, platform::caseFoldUtf8(sp));
        st.bindText(5, sr);
        st.bindText(6, platform::caseFoldUtf8(sr));
        st.bindText(7, o.imported_at.empty() ? now : o.imported_at);
        if (sqlite3_step(st.stmt) != SQLITE_DONE) {
            if (error_out) *error_out = sqlite3_errmsg(db);
            return false;
        }
    }
    return tx.commit(error_out);
}

std::unordered_map<std::wstring, AssetOrigin> MetadataRepository::getAssetOriginsMap(
    std::string_view project_id, std::string* error_out) {
    std::unordered_map<std::wstring, AssetOrigin> out;
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = openOrGetConnectionLocked(project_id, error_out);
    if (db == nullptr) return out;
    ScopedStmt st;
    if (!st.prepare(db, "SELECT asset_path, asset_path_cf, source_path, source_root, imported_at FROM asset_origins;",
                    error_out)) {
        return out;
    }
    while (sqlite3_step(st.stmt) == SQLITE_ROW) {
        AssetOrigin o;
        o.asset_path = platform::utf8ToWide(st.colText(0));
        o.source_path = platform::utf8ToWide(st.colText(2));
        o.source_root = platform::utf8ToWide(st.colText(3));
        o.imported_at = st.colText(4);
        out.emplace(platform::utf8ToWide(st.colText(1)), std::move(o));
    }
    return out;
}

std::optional<AssetOrigin> MetadataRepository::getAssetOrigin(
    std::string_view project_id, std::wstring_view asset_path, std::string* error_out) {
    const std::wstring key = platform::caseFold(normalizeDbAssetPath(asset_path));
    auto all = getAssetOriginsMap(project_id, error_out);
    if (auto it = all.find(key); it != all.end()) return it->second;
    return std::nullopt;
}

bool MetadataRepository::backupProjectDb(
    std::string_view project_id,
    std::wstring_view destination_file,
    std::string* error_out) {
    if (!platform::verifyNoReparseAncestors(destination_file, error_out)) return false;

    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* src_db = openOrGetConnectionLocked(project_id, error_out);
    if (src_db == nullptr) return false;

    const std::filesystem::path dst_path(platform::normalizeSeparators(destination_file));
    std::error_code ec;
    if (dst_path.has_parent_path()) {
        std::filesystem::create_directories(dst_path.parent_path(), ec);
    }
    const std::filesystem::path tmp_path =
        dst_path.parent_path() / (L".iao_meta_bak_" + platform::utf8ToWide(platform::generateHexId32().substr(0, 12)) + L".db");

    sqlite3* dst_db = nullptr;
    if (sqlite3_open_v2(
            platform::wideToUtf8(tmp_path.wstring()).c_str(),
            &dst_db,
            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
            nullptr) != SQLITE_OK || dst_db == nullptr) {
        if (error_out) *error_out = dst_db ? sqlite3_errmsg(dst_db) : "Cannot open backup staging DB.";
        if (dst_db) sqlite3_close_v2(dst_db);
        std::filesystem::remove(tmp_path, ec);
        return false;
    }

    sqlite3_backup* bak = sqlite3_backup_init(dst_db, "main", src_db, "main");
    int bak_rc = SQLITE_ERROR;
    if (bak != nullptr) {
        sqlite3_backup_step(bak, -1);
        bak_rc = sqlite3_backup_finish(bak);
    }
    sqlite3_close_v2(dst_db);

    if (bak_rc != SQLITE_OK) {
        std::filesystem::remove(tmp_path, ec);
        if (error_out) *error_out = "SQLite online backup failed.";
        return false;
    }

    const std::wstring tmp_ext = platform::toExtendedPath(tmp_path.wstring());
    const std::wstring dst_ext = platform::toExtendedPath(dst_path.wstring());
    if (!MoveFileExW(tmp_ext.c_str(), dst_ext.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(tmp_path, ec);
        if (error_out) *error_out = "Cannot finalize backup file on disk.";
        return false;
    }
    return true;
}

bool MetadataRepository::restoreProjectDb(
    std::string_view project_id,
    std::wstring_view backup_file,
    std::string* error_out) {
    if (!platform::verifyNoReparseAncestors(backup_file, error_out)) return false;
    const std::wstring bak_norm = platform::normalizeSeparators(backup_file);
    if (GetFileAttributesW(platform::toExtendedPath(bak_norm).c_str()) == INVALID_FILE_ATTRIBUTES) {
        if (error_out) *error_out = "Backup file does not exist: " + platform::wideToUtf8(bak_norm);
        return false;
    }

    // 1. Open backup read-only and verify PRAGMA integrity_check & required v1/v2 tables
    sqlite3* bak_db = nullptr;
    if (sqlite3_open_v2(
            platform::wideToUtf8(bak_norm).c_str(),
            &bak_db,
            SQLITE_OPEN_READONLY,
            nullptr) != SQLITE_OK || bak_db == nullptr) {
        if (error_out) *error_out = "Cannot open backup file as SQLite database.";
        if (bak_db) sqlite3_close_v2(bak_db);
        return false;
    }

    bool valid = true;
    int bak_ver = 0;
    {
        ScopedStmt chk;
        if (!chk.prepare(bak_db, "PRAGMA integrity_check;", error_out) || sqlite3_step(chk.stmt) != SQLITE_ROW) {
            valid = false;
        } else if (platform::caseFoldUtf8(chk.colText(0)) != "ok") {
            valid = false;
            if (error_out) *error_out = "Backup database failed integrity check: " + chk.colText(0);
        }
    }
    if (valid) {
        bak_ver = queryUserVersion(bak_db);
        if (bak_ver < 1) {
            valid = false;
            if (error_out) *error_out = "Backup file has an invalid schema version.";
        }
    }
    if (valid) {
        std::unordered_set<std::string> tables;
        ScopedStmt tbl;
        if (tbl.prepare(bak_db, "SELECT name FROM sqlite_master WHERE type='table';")) {
            while (sqlite3_step(tbl.stmt) == SQLITE_ROW) {
                tables.insert(tbl.colText(0));
            }
        }
        // Fixes RC6.2 Bug B5: Schema v1 backups legitimately precede `hidden_items`, which ensureMigrated adds!
        static constexpr const char* kV1Required[] = {
            "assets_meta", "tags", "asset_tags", "collections",
            "collection_assets", "saved_searches", "schema_migrations"
        };
        for (const char* req : kV1Required) {
            if (!tables.contains(req)) {
                valid = false;
                if (error_out) *error_out = std::string("Backup file is missing required metadata table: ") + req;
                break;
            }
        }
        if (valid && bak_ver >= 2 && !tables.contains("hidden_items")) {
            valid = false;
            if (error_out) *error_out = "Schema v2 backup file is missing required table: hidden_items";
        }
    }

    if (!valid) {
        sqlite3_close_v2(bak_db);
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    const std::string key(project_id);
    if (auto it = connections_.find(key); it != connections_.end()) {
        sqlite3_close_v2(it->second);
        connections_.erase(it);
    }

    const std::wstring target_path = dbPath(project_id, error_out);
    if (target_path.empty()) {
        sqlite3_close_v2(bak_db);
        return false;
    }

    std::error_code ec;
    const std::filesystem::path safety_copy =
        std::filesystem::path(target_path).parent_path() /
        (L".iao_pre_restore_" + platform::utf8ToWide(platform::generateHexId32().substr(0, 12)) + L".db");
    const bool had_existing = std::filesystem::exists(target_path, ec);
    if (had_existing) {
        std::filesystem::copy_file(target_path, safety_copy, std::filesystem::copy_options::overwrite_existing, ec);
    }

    sqlite3* dst_db = nullptr;
    bool ok = false;
    if (sqlite3_open_v2(
            platform::wideToUtf8(target_path).c_str(),
            &dst_db,
            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
            nullptr) == SQLITE_OK && dst_db != nullptr) {
        sqlite3_backup* b = sqlite3_backup_init(dst_db, "main", bak_db, "main");
        if (b != nullptr) {
            sqlite3_backup_step(b, -1);
            if (sqlite3_backup_finish(b) == SQLITE_OK) {
                execSql(dst_db, "PRAGMA foreign_keys = ON; PRAGMA journal_mode = WAL; PRAGMA synchronous = NORMAL;", nullptr);
                ok = ensureMigrated(dst_db, error_out);
            }
        }
        if (ok) {
            connections_[key] = dst_db;
            dst_db = nullptr;
        } else {
            sqlite3_close_v2(dst_db);
        }
    }
    sqlite3_close_v2(bak_db);

    if (!ok) {
        if (had_existing && std::filesystem::exists(safety_copy, ec)) {
            std::filesystem::copy_file(safety_copy, target_path, std::filesystem::copy_options::overwrite_existing, ec);
        }
    }
    if (std::filesystem::exists(safety_copy, ec)) {
        std::filesystem::remove(safety_copy, ec);
    }
    return ok;
}

}  // namespace iao
