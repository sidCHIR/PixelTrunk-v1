#pragma once

#include "core/asset_index.hpp"

#include <QObject>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace iao {

class LibraryCache;

// Reads image headers (dimensions, alpha, real container format) for indexed assets on background
// threads and refines the live AssetIndex snapshot in place.
//
// Before this service existed, headers were only probed for the first 256 files of a scan, and any
// dimension/transparency/orientation filter made the GUI thread synchronously probe every remaining file
// on every refresh (and re-probe files whose probe failed, forever).
class HeaderProbeService : public QObject {
    Q_OBJECT

public:
    struct Job {
        AssetId asset_id = kInvalidAssetId;
        std::wstring path;
        std::wstring path_cf;
        std::uint64_t size_bytes = 0;
        std::int64_t mtime_100ns = 0;
        bool cache_only = false;  // online-only cloud file: never read it, only consult the cache
    };

    explicit HeaderProbeService(AssetIndex& index, unsigned int worker_count = 0, QObject* parent = nullptr);
    ~HeaderProbeService() override;

    HeaderProbeService(const HeaderProbeService&) = delete;
    HeaderProbeService& operator=(const HeaderProbeService&) = delete;

    // Replaces any pending work with the un-probed assets of `snapshot`. Each asset is first looked up in the
    // persistent cache (dimensions, alpha, fingerprints from earlier sessions); only misses read the file.
    // Cloud placeholders are never read.
    void probeMissing(const IndexSnapshot& snapshot);
    void cancel();
    void shutdown();
    // Probe results are also recorded here so the next launch does not re-read headers. Not owned.
    void setPersistentCache(LibraryCache* cache) noexcept { cache_.store(cache); }

    std::size_t pendingCount() const;
    bool isIdle() const;   // nothing queued or running (a paused service with work queued is not idle)
    // N14: pause / resume background indexing. Queued work is kept; workers finish their current file and wait.
    void setPaused(bool paused);
    // How many assets of `snapshot` still need their header read (what Resume would queue).
    std::size_t countMissing(const IndexSnapshot& snapshot) const;
    static bool needsProbe(const AssetEntry& a, bool have_cache);
    bool isPaused() const;

signals:
    // Emitted on the GUI thread, coalesced (~every 120 ms) while work is in progress.
    void headersUpdated(const std::vector<iao::AssetId>& ids, int remaining);

private:
    void workerLoop();
    void flushToGui();

    AssetIndex& index_;
    std::atomic<LibraryCache*> cache_{nullptr};
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<Job> queue_;
    std::size_t active_ = 0;
    std::uint64_t epoch_ = 0;
    bool stopping_ = false;
    bool paused_ = false;
    std::vector<std::thread> workers_;

    std::mutex done_mutex_;
    std::vector<AssetId> done_ids_;
    std::atomic<bool> flush_scheduled_{false};
};

}  // namespace iao
