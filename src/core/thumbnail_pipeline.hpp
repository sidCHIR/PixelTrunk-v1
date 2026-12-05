#pragma once

#include "core/asset_index.hpp"
#include "core/types.hpp"

#include <QImage>
#include <QObject>
#include <QTimer>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <list>
#include <mutex>
#include <optional>
#include <queue>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace iao {

struct ThumbCacheKey {
    std::uint64_t volume_serial = 0;
    std::uint64_t file_id_low = 0;
    std::uint64_t file_id_high = 0;
    std::uint64_t size_bytes = 0;
    std::int64_t mtime_100ns = 0;
    std::uint16_t bucket_px = 256;
    std::wstring fallback_path_cf;  // Used only when volume_serial == 0 && file_id_low == 0

    bool operator==(const ThumbCacheKey& o) const noexcept {
        return volume_serial == o.volume_serial &&
               file_id_low == o.file_id_low &&
               file_id_high == o.file_id_high &&
               size_bytes == o.size_bytes &&
               mtime_100ns == o.mtime_100ns &&
               bucket_px == o.bucket_px &&
               fallback_path_cf == o.fallback_path_cf;
    }

    static ThumbCacheKey fromAsset(const AssetEntry& asset, std::uint16_t bucket_px);
    static ThumbCacheKey fromIdentity(
        const FileIdentity& id,
        std::wstring_view fallback_path_cf,
        std::uint64_t size_bytes,
        std::int64_t mtime_100ns,
        std::uint16_t bucket_px);
};

struct ThumbCacheKeyHash {
    std::size_t operator()(const ThumbCacheKey& k) const noexcept {
        std::size_t h = std::hash<std::uint64_t>{}(k.volume_serial);
        h ^= std::hash<std::uint64_t>{}(k.file_id_low) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        h ^= std::hash<std::uint64_t>{}(k.file_id_high) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        h ^= std::hash<std::uint64_t>{}(k.size_bytes) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        h ^= std::hash<std::int64_t>{}(k.mtime_100ns) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        h ^= std::hash<std::uint16_t>{}(k.bucket_px) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        if (!k.fallback_path_cf.empty()) {
            h ^= std::hash<std::wstring>{}(k.fallback_path_cf) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        }
        return h;
    }
};

enum class ThumbnailPriority : std::uint8_t {
    VisibleViewport = 0,
    InspectorPreview = 1,
    PrefetchNearby = 2,
    Background = 3,
};

struct ThumbnailRequest {
    AssetId asset_id = kInvalidAssetId;
    std::wstring path;
    std::wstring path_cf;
    FileIdentity identity;
    std::uint64_t size_bytes = 0;
    std::int64_t mtime_100ns = 0;
    std::uint16_t bucket_px = 256;
    ThumbnailPriority priority = ThumbnailPriority::VisibleViewport;
};

struct ThumbnailDecodedItem {
    AssetId asset_id = kInvalidAssetId;
    std::wstring path_cf;
    std::uint16_t bucket_px = 256;
    QImage image;
    std::uint32_t orig_width = 0;
    std::uint32_t orig_height = 0;
    ImageFormat fmt = ImageFormat::Unknown;
    bool has_alpha = false;
    bool decode_failed = false;
    FileIdentity identity;
    std::string error_text;
};

class ThumbnailPipeline : public QObject {
    Q_OBJECT

public:
    static constexpr std::size_t kDefaultMaxCacheBytes = 96ULL * 1024ULL * 1024ULL;  // 96 MB bounded LRU
    static constexpr int kMaxImageDimension = 16384;

    explicit ThumbnailPipeline(
        std::size_t max_cache_bytes = kDefaultMaxCacheBytes,
        unsigned int worker_count = 0,
        QObject* parent = nullptr);
    ~ThumbnailPipeline() override;

    static unsigned int chooseOptimalWorkerCount() noexcept;
    static std::uint16_t quantizeBucket(int ui_thumb_px) noexcept;

    // Synchronous O(1) lookup from byte-bounded identity-keyed LRU cache (safe for paint())
    QImage lookupCached(const AssetEntry& asset, std::uint16_t bucket_px) const;
    bool isCached(const AssetEntry& asset, std::uint16_t bucket_px) const;

    // Submit viewport-prioritized + prefetch requests (drops stale unstarted jobs)
    void submitViewportRequests(
        const std::vector<ThumbnailRequest>& visible,
        const std::vector<ThumbnailRequest>& prefetch);

    // Submit a single high-priority request (e.g. Inspector 512px preview)
    void submitSingle(const ThumbnailRequest& req);

    void cancelPending();
    void clearCache();
    void setHeavyMutationActive(bool active) noexcept;
    void shutdown();

    std::size_t cachedBytes() const;
    std::size_t cachedEntryCount() const;
    unsigned int workerCount() const noexcept { return worker_count_; }

    // Standalone synchronous decode helper (used by workers & benchmarks)
    static ThumbnailDecodedItem decodeThumbnailSafe(const ThumbnailRequest& req);

signals:
    void batchReady(const std::vector<iao::ThumbnailDecodedItem>& items);

private slots:
    void flushCompletedBatch();

private:
    struct QueuedJob {
        ThumbnailRequest req;
        ThumbCacheKey dedup_key;
        std::uint64_t epoch = 0;
        std::uint64_t seq = 0;

        bool operator<(const QueuedJob& other) const noexcept {
            if (req.priority != other.req.priority) {
                return static_cast<int>(req.priority) > static_cast<int>(other.req.priority);
            }
            if (epoch != other.epoch) {
                return epoch < other.epoch;  // Newer viewport epoch wins!
            }
            return seq > other.seq;
        }
    };

    struct CacheNode {
        ThumbCacheKey key;
        QImage image;
        std::size_t byte_cost = 0;
    };

    void workerLoop(unsigned int worker_index);
    void putCacheInternal(const ThumbCacheKey& key, const QImage& img);

    std::size_t max_cache_bytes_;
    unsigned int worker_count_;

    // Separate cache mutex so GUI paint() lookups never contend with job queue scheduling
    mutable std::mutex cache_mutex_;
    mutable std::list<CacheNode> lru_list_;
    mutable std::unordered_map<ThumbCacheKey, std::list<CacheNode>::iterator, ThumbCacheKeyHash> cache_map_;
    mutable std::size_t current_cache_bytes_ = 0;

    mutable std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::priority_queue<QueuedJob> job_queue_;
    std::unordered_set<ThumbCacheKey, ThumbCacheKeyHash> in_flight_;
    std::uint64_t next_seq_ = 1;
    std::atomic<std::uint64_t> viewport_epoch_{1};
    std::atomic<bool> heavy_mutation_active_{false};
    std::atomic<bool> stopping_{false};
    std::vector<std::thread> workers_;

    std::mutex completed_mutex_;
    std::vector<ThumbnailDecodedItem> completed_buffer_;
    std::atomic<bool> flush_scheduled_{false};
};

}  // namespace iao
