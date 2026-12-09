#include "core/recovery_journal.hpp"
#include "platform/windows_platform.hpp"

#include <sqlite3.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "platform/win32_compat.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <filesystem>

namespace iao {

namespace {

bool execJournalSql(sqlite3* db, const char* sql, std::string* error_out) {
    char* errmsg = nullptr;
    if (sqlite3_exec(db, sql, nullptr, nullptr, &errmsg) != SQLITE_OK) {
        if (error_out) *error_out = errmsg ? std::string(errmsg) : std::string(sqlite3_errmsg(db));
        if (errmsg) sqlite3_free(errmsg);
        return false;
    }
    return true;
}

struct JStmt {
    sqlite3_stmt* s = nullptr;
    ~JStmt() {
        if (s != nullptr) sqlite3_finalize(s);
    }
    bool prep(sqlite3* db, const char* sql, std::string* err = nullptr) {
        if (sqlite3_prepare_v2(db, sql, -1, &s, nullptr) != SQLITE_OK) {
            if (err) *err = sqlite3_errmsg(db);
            return false;
        }
        return true;
    }
    void bindStr(int idx, std::string_view v) {
        sqlite3_bind_text(s, idx, v.data() ? v.data() : "", static_cast<int>(v.size()), SQLITE_TRANSIENT);
    }
    void bindInt(int idx, int v) {
        sqlite3_bind_int(s, idx, v);
    }
    void bindI64(int idx, sqlite3_int64 v) {
        sqlite3_bind_int64(s, idx, v);
    }
    std::string colStr(int idx) const {
        const unsigned char* p = sqlite3_column_text(s, idx);
        const int n = sqlite3_column_bytes(s, idx);
        return (p && n > 0) ? std::string(reinterpret_cast<const char*>(p), static_cast<std::size_t>(n)) : std::string{};
    }
};

bool isTerminalBatchStatus(std::string_view st) noexcept {
    return st == "completed" || st == "reviewed" || st == "rolled_back" || st == "aborted_clean";
}

bool pathExistsLinkFree(const std::wstring& path) noexcept {
    const DWORD attrs = GetFileAttributesW(platform::toExtendedPath(path).c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !platform::pathIsLinkReparse(path, attrs);
}

}  // namespace

std::wstring DurableRecoveryJournal::recoveryDirForWorkspace(std::wstring_view workspace_path) {
    const std::filesystem::path ws(platform::normalizeSeparators(workspace_path));
    const std::wstring name = ws.filename().wstring();
    return (ws.parent_path() / (L"." + name + L".iao-recovery")).wstring();
}

bool DurableRecoveryJournal::rewriteRecordedRoots(
    std::wstring_view recovery_dir,
    std::wstring_view old_workspace,
    std::wstring_view new_workspace,
    std::wstring_view old_recovery_dir,
    std::wstring_view new_recovery_dir,
    std::string* error_out) {
    const std::wstring db_path = platform::normalizeSeparators(recovery_dir) + platform::nat(L"\\journal_v2.db");
    const DWORD attrs = GetFileAttributesW(platform::toExtendedPath(db_path).c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        return true;  // nothing recorded yet
    }
    if (platform::pathIsLinkReparse(db_path, attrs) || !platform::verifyNoReparseAncestors(db_path, error_out)) {
        if (error_out && error_out->empty()) *error_out = "Recovery journal is a reparse point.";
        return false;
    }

    sqlite3* db = nullptr;
    if (sqlite3_open_v2(platform::wideToUtf8(db_path).c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX, nullptr) != SQLITE_OK ||
        db == nullptr) {
        if (error_out) *error_out = db ? sqlite3_errmsg(db) : "Cannot open journal_v2.db.";
        if (db) sqlite3_close_v2(db);
        return false;
    }
    sqlite3_busy_timeout(db, 15000);

    auto cpCount = [](const std::string& u8) {
        std::int64_t n = 0;
        for (unsigned char ch : u8) {
            if ((ch & 0xC0) != 0x80) ++n;
        }
        return n;
    };
    struct Pair {
        std::string from;
        std::string to;
    };
    const Pair pairs[2] = {
        {platform::wideToUtf8(platform::normalizeSeparators(old_recovery_dir)), platform::wideToUtf8(platform::normalizeSeparators(new_recovery_dir))},
        {platform::wideToUtf8(platform::normalizeSeparators(old_workspace)), platform::wideToUtf8(platform::normalizeSeparators(new_workspace))},
    };

    bool ok = execJournalSql(db, "BEGIN IMMEDIATE;", error_out);
    auto rewriteColumn = [&](const char* table, const char* column, const Pair& p) {
        // exact match OR prefix followed by a path separator (never a sibling like "<name>2")
        const std::string sql = std::string("UPDATE ") + table + " SET " + column + " = ?3 || substr(" + column +
                                ", ?1 + 1) WHERE lower(" + column + ") = lower(?2) OR lower(substr(" + column +
                                ", 1, ?1 + 1)) = lower(?2 || '" + std::string(1, platform::kSepA) + "');";
        JStmt st;
        if (!st.prep(db, sql.c_str(), error_out)) return false;
        st.bindI64(1, cpCount(p.from));
        st.bindStr(2, p.from);
        st.bindStr(3, p.to);
        if (sqlite3_step(st.s) != SQLITE_DONE) {
            if (error_out) *error_out = sqlite3_errmsg(db);
            return false;
        }
        return true;
    };
    if (ok) {
        for (const auto& p : pairs) {
            if (p.from.empty() || p.from == p.to) continue;
            ok = rewriteColumn("journal_batches", "workspace", p) && rewriteColumn("journal_entries", "source", p) &&
                 rewriteColumn("journal_entries", "target", p) && rewriteColumn("journal_entries", "temporary", p);
            if (!ok) break;
        }
    }
    if (ok) {
        ok = execJournalSql(db, "COMMIT;", error_out);
    }
    if (!ok) {
        execJournalSql(db, "ROLLBACK;", nullptr);
    }
    sqlite3_close_v2(db);
    return ok;
}

std::unique_ptr<DurableRecoveryJournal> DurableRecoveryJournal::forWorkspace(
    std::wstring_view workspace_path,
    std::string project_id) {
    const std::wstring c_ws = platform::canonicalPath(workspace_path, false).value_or(platform::normalizeSeparators(workspace_path));
    return std::make_unique<DurableRecoveryJournal>(
        recoveryDirForWorkspace(c_ws),
        std::move(project_id),
        c_ws);
}

DurableRecoveryJournal::DurableRecoveryJournal(
    std::wstring recovery_dir,
    std::string project_id,
    std::wstring workspace)
    : recovery_dir_(platform::normalizeSeparators(recovery_dir)),
      project_id_(std::move(project_id)),
      workspace_(platform::normalizeSeparators(workspace)) {}

DurableRecoveryJournal::~DurableRecoveryJournal() {
    close();
}

void DurableRecoveryJournal::close() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (db_ != nullptr) {
        sqlite3_close_v2(db_);
        db_ = nullptr;
    }
}

sqlite3* DurableRecoveryJournal::ensureDbOpenLocked(std::string* error_out) {
    if (db_ != nullptr) return db_;

    if (!platform::verifyNoReparseAncestors(recovery_dir_, error_out)) {
        return nullptr;
    }
    std::error_code ec;
    std::filesystem::create_directories(recovery_dir_, ec);

    const std::wstring db_path = recovery_dir_ + platform::nat(L"\\journal_v2.db");
    if (!platform::verifyNoReparseAncestors(db_path, error_out)) {
        return nullptr;
    }

    sqlite3* db = nullptr;
    const int rc = sqlite3_open_v2(
        platform::wideToUtf8(db_path).c_str(),
        &db,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
        nullptr);
    if (rc != SQLITE_OK || db == nullptr) {
        if (error_out) *error_out = db ? sqlite3_errmsg(db) : "Cannot open journal_v2.db.";
        if (db) sqlite3_close_v2(db);
        return nullptr;
    }

    sqlite3_busy_timeout(db, 15000);
    static constexpr const char* kDdl = R"SQL(
        PRAGMA foreign_keys = ON;
        PRAGMA journal_mode = WAL;
        PRAGMA synchronous = FULL;
        CREATE TABLE IF NOT EXISTS journal_batches (
            id TEXT PRIMARY KEY,
            kind TEXT NOT NULL,
            project_id TEXT NOT NULL DEFAULT '',
            workspace TEXT NOT NULL,
            status TEXT NOT NULL,
            error_text TEXT NOT NULL DEFAULT '',
            restored INTEGER NOT NULL DEFAULT 0,
            created_at TEXT NOT NULL,
            updated_at TEXT NOT NULL
        );
        CREATE TABLE IF NOT EXISTS journal_entries (
            batch_id TEXT NOT NULL,
            idx INTEGER NOT NULL,
            source TEXT NOT NULL,
            target TEXT NOT NULL,
            temporary TEXT NOT NULL DEFAULT '',
            state TEXT NOT NULL,
            error_text TEXT NOT NULL DEFAULT '',
            vol_serial INTEGER NOT NULL DEFAULT 0,
            file_id_low INTEGER NOT NULL DEFAULT 0,
            file_id_high INTEGER NOT NULL DEFAULT 0,
            size_bytes INTEGER NOT NULL DEFAULT 0,
            mtime_100ns INTEGER NOT NULL DEFAULT 0,
            ctime_100ns INTEGER NOT NULL DEFAULT 0,
            sha256_hex TEXT NOT NULL DEFAULT '',
            is_dir INTEGER NOT NULL DEFAULT 0,
            tree_json TEXT NOT NULL DEFAULT '',
            PRIMARY KEY (batch_id, idx),
            FOREIGN KEY (batch_id) REFERENCES journal_batches(id) ON DELETE CASCADE
        );
        CREATE INDEX IF NOT EXISTS idx_journal_batches_status ON journal_batches(status);
    )SQL";

    if (!execJournalSql(db, kDdl, error_out)) {
        sqlite3_close_v2(db);
        return nullptr;
    }
    db_ = db;
    return db_;
}

bool DurableRecoveryJournal::ownsBatch(const JournalBatchRecord& rec) const {
    if (rec.status == "unreadable") return true;
    if (!workspace_.empty() && !rec.workspace.empty()) {
        const auto c_my = platform::canonicalPath(workspace_, false).value_or(workspace_);
        const auto c_rec = platform::canonicalPath(rec.workspace, false).value_or(rec.workspace);
        if (!platform::equalsOrdinalIgnoreCase(c_my, c_rec)) {
            return false;
        }
    }
    if (!project_id_.empty() && !rec.project_id.empty() && rec.project_id != project_id_) {
        return false;
    }
    return true;
}

std::optional<std::string> DurableRecoveryJournal::beginBatch(
    std::string_view kind,
    const std::vector<JournalEntryRecord>& entries,
    std::string* error_out) {
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = ensureDbOpenLocked(error_out);
    if (db == nullptr) return std::nullopt;

    if (!execJournalSql(db, "BEGIN IMMEDIATE;", error_out)) return std::nullopt;

    const std::string batch_id = platform::generateHexId32();
    const std::string now = platform::currentUtcIso8601();
    const std::wstring c_ws = platform::canonicalPath(workspace_, false).value_or(workspace_);

    bool ok = true;
    {
        JStmt ins_b;
        ok = ins_b.prep(db,
                        "INSERT INTO journal_batches (id, kind, project_id, workspace, status, created_at, updated_at) "
                        "VALUES (?, ?, ?, ?, 'running', ?, ?);",
                        error_out);
        if (ok) {
            ins_b.bindStr(1, batch_id);
            ins_b.bindStr(2, kind);
            ins_b.bindStr(3, project_id_);
            ins_b.bindStr(4, platform::wideToUtf8(c_ws));
            ins_b.bindStr(5, now);
            ins_b.bindStr(6, now);
            ok = (sqlite3_step(ins_b.s) == SQLITE_DONE);
        }
    }

    if (ok && !entries.empty()) {
        JStmt ins_e;
        ok = ins_e.prep(db,
                        "INSERT INTO journal_entries ("
                        "batch_id, idx, source, target, temporary, state, error_text, "
                        "vol_serial, file_id_low, file_id_high, size_bytes, mtime_100ns, ctime_100ns, "
                        "sha256_hex, is_dir, tree_json"
                        ") VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);",
                        error_out);
        for (std::size_t i = 0; ok && i < entries.size(); ++i) {
            const auto& e = entries[i];
            sqlite3_reset(ins_e.s);
            sqlite3_clear_bindings(ins_e.s);
            ins_e.bindStr(1, batch_id);
            ins_e.bindInt(2, static_cast<int>(i));
            ins_e.bindStr(3, platform::wideToUtf8(e.source));
            ins_e.bindStr(4, platform::wideToUtf8(e.target));
            ins_e.bindStr(5, platform::wideToUtf8(e.temporary));
            ins_e.bindStr(6, e.state.empty() ? "planned" : e.state);
            ins_e.bindStr(7, e.error_text);
            ins_e.bindI64(8, static_cast<sqlite3_int64>(e.before_id.volume_serial));
            ins_e.bindI64(9, static_cast<sqlite3_int64>(e.before_id.file_id_low));
            ins_e.bindI64(10, static_cast<sqlite3_int64>(e.before_id.file_id_high));
            ins_e.bindI64(11, static_cast<sqlite3_int64>(e.before_id.size_bytes));
            ins_e.bindI64(12, e.before_id.mtime_100ns);
            ins_e.bindI64(13, e.before_id.ctime_100ns);
            ins_e.bindStr(14, e.sha256_hex);
            ins_e.bindInt(15, e.is_dir ? 1 : 0);
            ins_e.bindStr(16, e.tree_json);
            ok = (sqlite3_step(ins_e.s) == SQLITE_DONE);
        }
    }

    if (!ok) {
        if (error_out && error_out->empty()) *error_out = sqlite3_errmsg(db);
        execJournalSql(db, "ROLLBACK;", nullptr);
        return std::nullopt;
    }
    if (!execJournalSql(db, "COMMIT;", error_out)) {
        execJournalSql(db, "ROLLBACK;", nullptr);
        return std::nullopt;
    }
    return batch_id;
}

bool DurableRecoveryJournal::updateEntryState(
    std::string_view batch_id,
    int idx,
    std::string_view new_state,
    std::string_view error_text,
    const std::string* sha256_override,
    std::string* error_out) {
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = ensureDbOpenLocked(error_out);
    if (db == nullptr) return false;

    JStmt st;
    if (sha256_override != nullptr) {
        if (!st.prep(db, "UPDATE journal_entries SET state = ?, error_text = ?, sha256_hex = ? WHERE batch_id = ? AND idx = ?;", error_out)) {
            return false;
        }
        st.bindStr(1, new_state);
        st.bindStr(2, error_text);
        st.bindStr(3, *sha256_override);
        st.bindStr(4, batch_id);
        st.bindInt(5, idx);
    } else {
        if (!st.prep(db, "UPDATE journal_entries SET state = ?, error_text = ? WHERE batch_id = ? AND idx = ?;", error_out)) {
            return false;
        }
        st.bindStr(1, new_state);
        st.bindStr(2, error_text);
        st.bindStr(3, batch_id);
        st.bindInt(4, idx);
    }
    if (sqlite3_step(st.s) != SQLITE_DONE) {
        if (error_out) *error_out = sqlite3_errmsg(db);
        return false;
    }
    return true;
}

bool DurableRecoveryJournal::updateAllEntriesState(
    std::string_view batch_id,
    std::string_view new_state,
    std::string* error_out) {
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = ensureDbOpenLocked(error_out);
    if (db == nullptr) return false;

    JStmt st;
    if (!st.prep(db, "UPDATE journal_entries SET state = ? WHERE batch_id = ?;", error_out)) {
        return false;
    }
    st.bindStr(1, new_state);
    st.bindStr(2, batch_id);
    if (sqlite3_step(st.s) != SQLITE_DONE) {
        if (error_out) *error_out = sqlite3_errmsg(db);
        return false;
    }
    return true;
}

bool DurableRecoveryJournal::finishBatch(
    std::string_view batch_id,
    std::string_view final_status,
    std::string_view error_text,
    std::string* error_out) {
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = ensureDbOpenLocked(error_out);
    if (db == nullptr) return false;

    JStmt st;
    if (!st.prep(db, "UPDATE journal_batches SET status = ?, error_text = ?, updated_at = ? WHERE id = ?;", error_out)) {
        return false;
    }
    st.bindStr(1, final_status);
    st.bindStr(2, error_text);
    st.bindStr(3, platform::currentUtcIso8601());
    st.bindStr(4, batch_id);
    if (sqlite3_step(st.s) != SQLITE_DONE) {
        if (error_out) *error_out = sqlite3_errmsg(db);
        return false;
    }
    return true;
}

bool DurableRecoveryJournal::markRestored(std::string_view batch_id, std::string* error_out) {
    std::lock_guard<std::mutex> lock(mutex_);
    sqlite3* db = ensureDbOpenLocked(error_out);
    if (db == nullptr) return false;

    JStmt st;
    if (!st.prep(db, "UPDATE journal_batches SET restored = 1, status = 'completed', updated_at = ? WHERE id = ?;", error_out)) {
        return false;
    }
    st.bindStr(1, platform::currentUtcIso8601());
    st.bindStr(2, batch_id);
    return sqlite3_step(st.s) == SQLITE_DONE;
}

bool DurableRecoveryJournal::markReviewed(std::string_view batch_id, std::string* error_out) {
    // Handle legacy JSON manifest if batch_id corresponds to a .json file
    {
        std::error_code ec;
        const std::filesystem::path legacy_p = std::filesystem::path(recovery_dir_) / (platform::utf8ToWide(batch_id) + L".json");
        if (std::filesystem::exists(legacy_p, ec)) {
            QFile f(QString::fromStdWString(legacy_p.wstring()));
            if (f.open(QIODevice::ReadOnly)) {
                QJsonParseError perr{};
                QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &perr);
                f.close();
                if (perr.error == QJsonParseError::NoError && doc.isObject()) {
                    QJsonObject obj = doc.object();
                    obj.insert(QStringLiteral("status"), QStringLiteral("reviewed"));
                    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Indented);
                    return platform::atomicWriteFile(
                        legacy_p.wstring(),
                        std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())),
                        error_out);
                }
            }
            if (error_out) *error_out = "Unreadable legacy recovery manifest requires manual inspection.";
            return false;
        }
    }
    return finishBatch(batch_id, "reviewed", {}, error_out);
}

std::optional<JournalBatchRecord> DurableRecoveryJournal::getBatch(std::string_view batch_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string err;
    sqlite3* db = ensureDbOpenLocked(&err);
    if (db == nullptr) return std::nullopt;

    JStmt b;
    if (!b.prep(db, "SELECT id, kind, project_id, workspace, status, error_text, restored, created_at FROM journal_batches WHERE id = ?;")) {
        return std::nullopt;
    }
    b.bindStr(1, batch_id);
    if (sqlite3_step(b.s) != SQLITE_ROW) return std::nullopt;

    JournalBatchRecord rec;
    rec.id = b.colStr(0);
    rec.kind = b.colStr(1);
    rec.project_id = b.colStr(2);
    rec.workspace = platform::utf8ToWide(b.colStr(3));
    rec.status = b.colStr(4);
    rec.error_text = b.colStr(5);
    rec.restored = sqlite3_column_int(b.s, 6) != 0;
    rec.created_at = b.colStr(7);

    JStmt e;
    if (e.prep(db,
               "SELECT idx, source, target, temporary, state, error_text, "
               "vol_serial, file_id_low, file_id_high, size_bytes, mtime_100ns, ctime_100ns, "
               "sha256_hex, is_dir, tree_json FROM journal_entries WHERE batch_id = ? ORDER BY idx ASC;")) {
        e.bindStr(1, batch_id);
        while (sqlite3_step(e.s) == SQLITE_ROW) {
            JournalEntryRecord je;
            je.idx = sqlite3_column_int(e.s, 0);
            je.source = platform::utf8ToWide(e.colStr(1));
            je.target = platform::utf8ToWide(e.colStr(2));
            je.temporary = platform::utf8ToWide(e.colStr(3));
            je.state = e.colStr(4);
            je.error_text = e.colStr(5);
            je.before_id.volume_serial = static_cast<std::uint64_t>(sqlite3_column_int64(e.s, 6));
            je.before_id.file_id_low = static_cast<std::uint64_t>(sqlite3_column_int64(e.s, 7));
            je.before_id.file_id_high = static_cast<std::uint64_t>(sqlite3_column_int64(e.s, 8));
            je.before_id.size_bytes = static_cast<std::uint64_t>(sqlite3_column_int64(e.s, 9));
            je.before_id.mtime_100ns = sqlite3_column_int64(e.s, 10);
            je.before_id.ctime_100ns = sqlite3_column_int64(e.s, 11);
            je.before_id.is_directory = sqlite3_column_int(e.s, 13) != 0;
            je.before_id.valid = (je.before_id.volume_serial != 0 || je.before_id.file_id_low != 0);
            je.sha256_hex = e.colStr(12);
            je.is_dir = je.before_id.is_directory;
            je.tree_json = e.colStr(14);
            rec.entries.push_back(std::move(je));
        }
    }
    return rec;
}

std::vector<JournalBatchRecord> DurableRecoveryJournal::loadLegacyJsonPendingLocked() const {
    std::vector<JournalBatchRecord> out;
    std::error_code ec;
    if (!std::filesystem::exists(recovery_dir_, ec)) return out;
    if (!platform::verifyNoReparseAncestors(recovery_dir_)) return out;

    // Explicit increment(ec): a range-for's operator++ throws on an I/O error, which would end the app at startup.
    for (auto it = std::filesystem::directory_iterator(recovery_dir_, ec); !ec && it != std::filesystem::directory_iterator();
         it.increment(ec)) {
        const auto& dir_ent = *it;
        std::error_code fe;
        if (!dir_ent.is_regular_file(fe)) continue;
        const std::filesystem::path p = dir_ent.path();
        if (!platform::equalsOrdinalIgnoreCase(p.extension().wstring(), L".json")) continue;
        if (!platform::verifyNoReparseAncestors(p.wstring())) continue;

        QFile f(QString::fromStdWString(p.wstring()));
        if (!f.open(QIODevice::ReadOnly)) continue;
        QJsonParseError perr{};
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &perr);
        f.close();

        if (perr.error != QJsonParseError::NoError || !doc.isObject() ||
            !doc.object().value(QStringLiteral("entries")).isArray()) {
            JournalBatchRecord corrupt;
            corrupt.id = QString::fromStdWString(p.stem().wstring()).toStdString();
            corrupt.status = "unreadable";
            corrupt.is_legacy_json = true;
            corrupt.legacy_json_file = p.wstring();
            corrupt.error_text = "Unreadable legacy JSON recovery record: " + platform::wideToUtf8(p.wstring());
            out.push_back(std::move(corrupt));
            continue;
        }

        const QJsonObject obj = doc.object();
        const std::string st = obj.value(QStringLiteral("status")).toString().toStdString();
        if (isTerminalBatchStatus(st)) continue;

        JournalBatchRecord rec;
        rec.id = obj.value(QStringLiteral("id")).toString(QString::fromStdWString(p.stem().wstring())).toStdString();
        rec.kind = obj.value(QStringLiteral("kind")).toString().toStdString();
        rec.project_id = obj.value(QStringLiteral("project_id")).toString().toStdString();
        rec.workspace = platform::normalizeSeparators(obj.value(QStringLiteral("workspace")).toString().toStdWString());
        rec.status = st;
        rec.is_legacy_json = true;
        rec.legacy_json_file = p.wstring();

        int idx = 0;
        for (const QJsonValue& ev : obj.value(QStringLiteral("entries")).toArray()) {
            if (!ev.isObject()) continue;
            const QJsonObject eo = ev.toObject();
            JournalEntryRecord je;
            je.idx = idx++;
            je.source = platform::normalizeSeparators(eo.value(QStringLiteral("source")).toString().toStdWString());
            je.target = platform::normalizeSeparators(eo.value(QStringLiteral("target")).toString().toStdWString());
            je.temporary = platform::normalizeSeparators(eo.value(QStringLiteral("temporary")).toString().toStdWString());
            je.state = eo.value(QStringLiteral("state")).toString().toStdString();
            if (eo.value(QStringLiteral("before")).isObject()) {
                const QJsonObject bo = eo.value(QStringLiteral("before")).toObject();
                je.sha256_hex = bo.value(QStringLiteral("digest")).toString().toStdString();
                je.before_id.size_bytes = static_cast<std::uint64_t>(bo.value(QStringLiteral("size")).toInteger());
            }
            rec.entries.push_back(std::move(je));
        }
        out.push_back(std::move(rec));
    }
    return out;
}

bool DurableRecoveryJournal::tryAutoReconcileLocked(JournalBatchRecord& batch) {
    // Genuinely ambiguous, failed, or legacy unreadable records are NEVER auto-dismissed.
    if (batch.is_legacy_json || batch.status != "running" || batch.entries.empty()) {
        return false;
    }

    // Case 1: Crash occurred right after beginBatch BEFORE any mutation touched disk:
    // Every entry's source exists with exact FileIdentity AND neither temporary nor target exists!
    bool all_untouched = true;
    for (const auto& e : batch.entries) {
        if (!e.before_id.valid) {
            all_untouched = false;
            break;
        }
        auto src_id = platform::queryFileIdentity(e.source);
        if (!src_id.has_value() || !e.before_id.matchesRelocated(*src_id)) {
            all_untouched = false;
            break;
        }
        if ((!e.temporary.empty() && pathExistsLinkFree(e.temporary)) ||
            (!e.target.empty() && !platform::equalsOrdinalIgnoreCase(e.source, e.target) && pathExistsLinkFree(e.target))) {
            all_untouched = false;
            break;
        }
    }
    if (all_untouched) {
        JStmt st;
        if (st.prep(db_, "UPDATE journal_batches SET status = 'aborted_clean', updated_at = ? WHERE id = ?;")) {
            st.bindStr(1, platform::currentUtcIso8601());
            st.bindStr(2, batch.id);
            if (sqlite3_step(st.s) == SQLITE_DONE) {
                batch.status = "aborted_clean";
                return true;
            }
        }
    }

    // Case 2: Crash occurred right before final finishBatch('completed') commit:
    // Every entry's source & temporary are absent AND target exists with exact verified FileIdentity!
    bool all_completed_verified = true;
    for (const auto& e : batch.entries) {
        if (!e.before_id.valid || e.target.empty()) {
            all_completed_verified = false;
            break;
        }
        if (!platform::equalsOrdinalIgnoreCase(e.source, e.target) && pathExistsLinkFree(e.source)) {
            all_completed_verified = false;
            break;
        }
        if (!e.temporary.empty() && pathExistsLinkFree(e.temporary)) {
            all_completed_verified = false;
            break;
        }
        auto dst_id = platform::queryFileIdentity(e.target);
        if (!dst_id.has_value() || !e.before_id.matchesRelocated(*dst_id)) {
            all_completed_verified = false;
            break;
        }
    }
    if (all_completed_verified) {
        JStmt st;
        if (st.prep(db_, "UPDATE journal_batches SET status = 'completed', updated_at = ? WHERE id = ?;")) {
            st.bindStr(1, platform::currentUtcIso8601());
            st.bindStr(2, batch.id);
            if (sqlite3_step(st.s) == SQLITE_DONE) {
                batch.status = "completed";
                return true;
            }
        }
    }

    // Ambiguous mid-flight state: transition running -> needs_review so operator review is required
    {
        JStmt st;
        if (st.prep(db_, "UPDATE journal_batches SET status = 'needs_review', updated_at = ? WHERE id = ?;")) {
            st.bindStr(1, platform::currentUtcIso8601());
            st.bindStr(2, batch.id);
            if (sqlite3_step(st.s) == SQLITE_DONE) {
                batch.status = "needs_review";
            }
        }
    }

    return false;
}

std::vector<JournalBatchRecord> DurableRecoveryJournal::pendingBlockingBatches(bool auto_reconcile_unambiguous) {
    std::vector<JournalBatchRecord> result;
    std::error_code ec;
    if (!std::filesystem::exists(recovery_dir_, ec)) {
        return result;
    }

    std::lock_guard<std::mutex> lock(mutex_);

    // 1. Inspect legacy RC6.2 *.json manifests
    for (auto& leg : loadLegacyJsonPendingLocked()) {
        if (ownsBatch(leg)) {
            result.push_back(std::move(leg));
        }
    }

    // 2. Inspect native journal_v2.db if present
    const std::wstring db_file = recovery_dir_ + platform::nat(L"\\journal_v2.db");
    if (!std::filesystem::exists(db_file, ec)) {
        return result;
    }

    std::string err;
    sqlite3* db = ensureDbOpenLocked(&err);
    if (db == nullptr) {
        JournalBatchRecord corrupt;
        corrupt.id = "journal_v2";
        corrupt.status = "unreadable";
        corrupt.error_text = err;
        result.push_back(std::move(corrupt));
        return result;
    }

    std::vector<std::string> candidate_ids;
    {
        JStmt q;
        if (q.prep(db,
                   "SELECT id FROM journal_batches "
                   "WHERE status NOT IN ('completed', 'reviewed', 'rolled_back', 'aborted_clean') "
                   "ORDER BY created_at ASC;")) {
            while (sqlite3_step(q.s) == SQLITE_ROW) {
                candidate_ids.push_back(q.colStr(0));
            }
        }
    }

    for (const auto& cid : candidate_ids) {
        JStmt b;
        if (!b.prep(db, "SELECT id, kind, project_id, workspace, status, error_text, restored, created_at FROM journal_batches WHERE id = ?;")) {
            continue;
        }
        b.bindStr(1, cid);
        if (sqlite3_step(b.s) != SQLITE_ROW) continue;

        JournalBatchRecord rec;
        rec.id = b.colStr(0);
        rec.kind = b.colStr(1);
        rec.project_id = b.colStr(2);
        rec.workspace = platform::utf8ToWide(b.colStr(3));
        rec.status = b.colStr(4);
        rec.error_text = b.colStr(5);
        rec.restored = sqlite3_column_int(b.s, 6) != 0;
        rec.created_at = b.colStr(7);

        if (!ownsBatch(rec)) continue;

        JStmt e;
        if (e.prep(db,
                   "SELECT idx, source, target, temporary, state, error_text, "
                   "vol_serial, file_id_low, file_id_high, size_bytes, mtime_100ns, ctime_100ns, "
                   "sha256_hex, is_dir, tree_json FROM journal_entries WHERE batch_id = ? ORDER BY idx ASC;")) {
            e.bindStr(1, cid);
            while (sqlite3_step(e.s) == SQLITE_ROW) {
                JournalEntryRecord je;
                je.idx = sqlite3_column_int(e.s, 0);
                je.source = platform::utf8ToWide(e.colStr(1));
                je.target = platform::utf8ToWide(e.colStr(2));
                je.temporary = platform::utf8ToWide(e.colStr(3));
                je.state = e.colStr(4);
                je.error_text = e.colStr(5);
                je.before_id.volume_serial = static_cast<std::uint64_t>(sqlite3_column_int64(e.s, 6));
                je.before_id.file_id_low = static_cast<std::uint64_t>(sqlite3_column_int64(e.s, 7));
                je.before_id.file_id_high = static_cast<std::uint64_t>(sqlite3_column_int64(e.s, 8));
                je.before_id.size_bytes = static_cast<std::uint64_t>(sqlite3_column_int64(e.s, 9));
                je.before_id.mtime_100ns = sqlite3_column_int64(e.s, 10);
                je.before_id.ctime_100ns = sqlite3_column_int64(e.s, 11);
                je.before_id.is_directory = sqlite3_column_int(e.s, 13) != 0;
                je.before_id.valid = (je.before_id.volume_serial != 0 || je.before_id.file_id_low != 0);
                je.sha256_hex = e.colStr(12);
                je.is_dir = je.before_id.is_directory;
                je.tree_json = e.colStr(14);
                rec.entries.push_back(std::move(je));
            }
        }

        if (auto_reconcile_unambiguous && tryAutoReconcileLocked(rec)) {
            continue;
        }
        result.push_back(std::move(rec));
    }
    return result;
}

bool DurableRecoveryJournal::hasBlockingBatches(bool auto_reconcile_unambiguous) {
    return !pendingBlockingBatches(auto_reconcile_unambiguous).empty();
}

std::vector<JournalBatchRecord> DurableRecoveryJournal::listStoredDeletions() {
    std::vector<JournalBatchRecord> out;
    std::error_code ec;
    const std::wstring db_file = recovery_dir_ + platform::nat(L"\\journal_v2.db");
    if (!std::filesystem::exists(db_file, ec)) return out;

    std::vector<std::string> ids;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::string err;
        sqlite3* db = ensureDbOpenLocked(&err);
        if (db == nullptr) return out;
        JStmt q;
        if (q.prep(db,
                   "SELECT id FROM journal_batches "
                   "WHERE kind = 'managed_delete' AND restored = 0 AND status IN ('completed', 'reviewed') "
                   "ORDER BY created_at DESC;")) {
            while (sqlite3_step(q.s) == SQLITE_ROW) {
                ids.push_back(q.colStr(0));
            }
        }
    }
    for (const auto& id : ids) {
        if (auto rec = getBatch(id); rec.has_value() && ownsBatch(*rec)) {
            out.push_back(std::move(*rec));
        }
    }
    return out;
}

RecoveryBatchSummary DurableRecoveryJournal::summarizeBatch(const JournalBatchRecord& batch) {
    RecoveryBatchSummary s;
    s.batch_id = batch.id;
    s.kind = batch.kind;
    s.status = batch.status;
    s.is_legacy_json = batch.is_legacy_json;
    s.total_entries = static_cast<int>(batch.entries.size());

    for (const auto& e : batch.entries) {
        const bool src_exists = !e.source.empty() && pathExistsLinkFree(e.source);
        const bool dst_exists = !e.target.empty() && pathExistsLinkFree(e.target);
        const bool tmp_exists = !e.temporary.empty() && pathExistsLinkFree(e.temporary);

        if (src_exists && dst_exists && !platform::equalsOrdinalIgnoreCase(e.source, e.target)) {
            ++s.occupied_conflict;
        } else if (src_exists && !dst_exists && !tmp_exists) {
            ++s.untouched_at_source;
        } else if (!src_exists && dst_exists && !tmp_exists) {
            ++s.completed_at_target;
            ++s.recoverable_from_temp_or_target;
        } else if (!src_exists && tmp_exists) {
            ++s.recoverable_from_temp_or_target;
        } else {
            ++s.missing_or_unverified;
        }

        if (s.sample_lines.size() < 8) {
            const std::filesystem::path sp(e.source.empty() ? e.target : e.source);
            std::string line = platform::wideToUtf8(sp.filename().wstring()) + ": source [" +
                               (src_exists ? "exists" : "missing") + "] | target [" +
                               (dst_exists ? "exists" : "missing") + "]";
            if (tmp_exists) line += " | staging [exists]";
            s.sample_lines.push_back(std::move(line));
        }
    }
    return s;
}

OperationOutcome DurableRecoveryJournal::recoverMissingOriginals(std::string_view batch_id) {
    OperationOutcome out;
    auto batch_opt = getBatch(batch_id);
    if (!batch_opt.has_value()) {
        out.message = "Recovery batch not found.";
        return out;
    }
    const auto& batch = *batch_opt;
    if (!ownsBatch(batch)) {
        out.message = "Recovery batch belongs to another project or Workspace.";
        return out;
    }

    const auto c_ws = platform::canonicalPath(workspace_, true);
    if (!c_ws.has_value()) {
        out.message = "Workspace directory is unavailable.";
        return out;
    }

    for (const auto& e : batch.entries) {
        if (e.is_dir || e.source.empty()) continue;
        std::string err;
        auto c_src = platform::canonicalPath(e.source, false, &err);
        if (!c_src.has_value() || !platform::isStrictSubpath(*c_src, *c_ws)) {
            out.failed.push_back({e.source, "Original path is outside Workspace."});
            continue;
        }
        if (pathExistsLinkFree(*c_src)) {
            out.failed.push_back({*c_src, "Original path is already occupied; left untouched."});
            continue;
        }

        // Locate verified candidate from target or temporary (never delete evidence!)
        std::wstring verified_candidate;
        for (const std::wstring& cand_raw : {e.target, e.temporary}) {
            if (cand_raw.empty() || !pathExistsLinkFree(cand_raw)) continue;
            auto c_cand = platform::canonicalPath(cand_raw, true);
            if (!c_cand.has_value()) continue;
            auto cid = platform::queryFileIdentity(*c_cand);
            if (!cid.has_value() || cid->is_directory) continue;

            if (e.before_id.valid) {
                if (cid->size_bytes != e.before_id.size_bytes) continue;
                if (cid->volume_serial == e.before_id.volume_serial && !e.before_id.matchesRelocated(*cid)) {
                    continue;
                }
            }
            if (!e.sha256_hex.empty()) {
                auto dig = platform::sha256FileHex(*c_cand);
                if (!dig.has_value() || *dig != e.sha256_hex) continue;
            }
            verified_candidate = *c_cand;
            break;
        }

        if (verified_candidate.empty()) {
            out.failed.push_back({*c_src, "No verified recovery candidate found on disk."});
            continue;
        }

        if (!platform::copyFileNoOverwrite(verified_candidate, *c_src, true, nullptr, &err)) {
            out.failed.push_back({*c_src, err});
            continue;
        }
        out.completed.push_back({verified_candidate, *c_src, false});
    }

    out.ok = out.failed.empty() && !out.completed.empty();
    out.message = "Recovered " + std::to_string(out.completed.size()) + " missing original(s); " +
                  std::to_string(out.failed.size()) + " conflict/unverified item(s) left untouched.";
    return out;
}

}  // namespace iao
