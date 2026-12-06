#pragma once

#include "core/types.hpp"
#include "platform/windows_platform.hpp"

#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct sqlite3;

namespace iao {

struct JournalEntryRecord {
    int idx = 0;
    std::wstring source;
    std::wstring target;
    std::wstring temporary;
    std::string state = "planned";  // "planned", "copying", "staged", "published", "relocated", "done", "restored"
    std::string error_text;
    FileIdentity before_id;
    std::string sha256_hex;
    bool is_dir = false;
    std::string tree_json;  // Serialized directory tree snapshot for folder relocate / managed_delete
};

struct JournalBatchRecord {
    std::string id;
    std::string kind;  // "move", "rename", "folder_move", "folder_rename", "managed_delete", "managed_restore"
    std::string project_id;
    std::wstring workspace;
    std::string status = "running";  // "running", "completed", "needs_review", "reviewed", "rolled_back", "aborted_clean", "unreadable"
    std::string error_text;
    bool restored = false;
    bool is_legacy_json = false;
    std::wstring legacy_json_file;
    std::string created_at;
    std::vector<JournalEntryRecord> entries;
};

struct RecoveryBatchSummary {
    std::string batch_id;
    std::string kind;
    std::string status;
    bool is_legacy_json = false;
    int total_entries = 0;
    int untouched_at_source = 0;
    int completed_at_target = 0;
    int recoverable_from_temp_or_target = 0;
    int occupied_conflict = 0;
    int missing_or_unverified = 0;
    std::vector<std::string> sample_lines;
};

class DurableRecoveryJournal {
public:
    static std::wstring recoveryDirForWorkspace(std::wstring_view workspace_path);

    // PT-AUD-001: After a Workspace root rename, atomically (single SQLite transaction) rewrite every
    // recorded absolute path in <recovery_dir>\journal_v2.db that lies under the old Workspace or the
    // old recovery directory so it points at the renamed locations. No-op (true) if no journal exists.
    // On any failure the transaction is rolled back and the journal is left byte-for-byte logically unchanged.
    static bool rewriteRecordedRoots(
        std::wstring_view recovery_dir,
        std::wstring_view old_workspace,
        std::wstring_view new_workspace,
        std::wstring_view old_recovery_dir,
        std::wstring_view new_recovery_dir,
        std::string* error_out = nullptr);

    DurableRecoveryJournal(
        std::wstring recovery_dir,
        std::string project_id = {},
        std::wstring workspace = {});
    ~DurableRecoveryJournal();

    DurableRecoveryJournal(const DurableRecoveryJournal&) = delete;
    DurableRecoveryJournal& operator=(const DurableRecoveryJournal&) = delete;

    static std::unique_ptr<DurableRecoveryJournal> forWorkspace(
        std::wstring_view workspace_path,
        std::string project_id = {});

    const std::wstring& directory() const noexcept { return recovery_dir_; }
    const std::string& projectId() const noexcept { return project_id_; }
    const std::wstring& workspace() const noexcept { return workspace_; }
    std::wstring managedStorageRoot() const { return recovery_dir_ + platform::nat(L"\\stored"); }

    void close();

    // Begin a durable journal batch (writes header + all planned entries in 1 synchronous WAL commit)
    std::optional<std::string> beginBatch(
        std::string_view kind,
        const std::vector<JournalEntryRecord>& entries,
        std::string* error_out = nullptr);

    // Update a range/subset or single entry state durably
    bool updateEntryState(
        std::string_view batch_id,
        int idx,
        std::string_view new_state,
        std::string_view error_text = {},
        const std::string* sha256_override = nullptr,
        std::string* error_out = nullptr);

    bool updateAllEntriesState(
        std::string_view batch_id,
        std::string_view new_state,
        std::string* error_out = nullptr);

    bool finishBatch(
        std::string_view batch_id,
        std::string_view final_status,
        std::string_view error_text = {},
        std::string* error_out = nullptr);

    bool markRestored(std::string_view batch_id, std::string* error_out = nullptr);
    bool markReviewed(std::string_view batch_id, std::string* error_out = nullptr);

    // Inspect pending/interrupted records (both journal_v2.db and legacy RC6.2 *.json!)
    // Reconciles ONLY unambiguous crash states backed by verified FileIdentity evidence.
    std::vector<JournalBatchRecord> pendingBlockingBatches(bool auto_reconcile_unambiguous = true);
    bool hasBlockingBatches(bool auto_reconcile_unambiguous = true);

    std::optional<JournalBatchRecord> getBatch(std::string_view batch_id);
    std::vector<JournalBatchRecord> listStoredDeletions();

    // Build human-readable summary for large recovery batches
    static RecoveryBatchSummary summarizeBatch(const JournalBatchRecord& batch);

    // Explicit copy-only recovery of missing originals from verified target/temporary candidates
    OperationOutcome recoverMissingOriginals(std::string_view batch_id);

private:
    sqlite3* ensureDbOpenLocked(std::string* error_out);
    bool ownsBatch(const JournalBatchRecord& rec) const;
    std::vector<JournalBatchRecord> loadLegacyJsonPendingLocked() const;
    bool tryAutoReconcileLocked(JournalBatchRecord& batch);

    std::wstring recovery_dir_;
    std::string project_id_;
    std::wstring workspace_;
    mutable std::mutex mutex_;
    sqlite3* db_ = nullptr;
};

}  // namespace iao
