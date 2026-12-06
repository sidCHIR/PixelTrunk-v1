#pragma once

#include "core/engine_link.hpp"

#include <mutex>
#include <string>
#include <vector>

namespace iao {

// Remembers every file sent to an engine so later edits can flow across automatically.
struct SyncRecord {
    std::wstring engine_root;
    std::wstring source;        // file in the Workspace / Source
    std::wstring dest;          // copy inside the engine project
    std::string source_sha;     // content when last synced
    std::string dest_sha;
    std::uint64_t source_size = 0;
    std::int64_t source_mtime = 0;  // FILETIME, for a cheap "did it change?" check
};

enum class SyncState : std::uint8_t {
    InSync,
    SourceChanged,    // you edited the asset: safe to push to the engine
    EngineChanged,    // someone edited the copy inside the engine project: never overwritten automatically
    BothChanged,      // conflict
    SourceMissing,
    EngineMissing,    // deleted in the engine project
};

const char* syncStateLabel(SyncState s) noexcept;

struct SyncStatus {
    SyncRecord record;
    SyncState state = SyncState::InSync;
};

class EngineSyncStore {
public:
    explicit EngineSyncStore(std::wstring file);
    std::vector<SyncRecord> records() const { std::lock_guard lk(mutex_); return records_; }
    // Called after a send: remembers (source -> dest) pairs with their current content.
    void remember(const std::wstring& engine_root, const std::vector<std::pair<std::wstring, std::wstring>>& sent);
    void forget(const std::wstring& engine_root);
    // Status of every record. `quick` skips hashing when size and modified time are unchanged.
    std::vector<SyncStatus> status(bool quick = true) const;
    // Pushes SourceChanged files (and re-sends EngineMissing ones when `resend_missing`). Returns files updated.
    int pushChanges(bool resend_missing = false, std::vector<std::wstring>* updated = nullptr, std::string* error_out = nullptr);
    // Copies an engine-side edit back over the source (only used when the user asks, per file).
    bool pullFromEngine(const std::wstring& source, std::string* error_out = nullptr);
    bool save(std::string* error_out = nullptr) const;

private:
    void load();
    std::wstring file_;
    std::vector<SyncRecord> records_;
    mutable std::recursive_mutex mutex_;  // auto-sync runs on a worker thread
};

}  // namespace iao
