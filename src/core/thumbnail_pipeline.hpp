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

// Decodes PSD / Aseprite (first frame) / DDS / QOI / SVG / TIFF / ICO at full size (SVG rendered to fit target_px).
QImage decodeExtraImage(const std::wstring& path, ImageFormat fmt, int target_px, std::string* error_out = nullptr);

class LibraryCache;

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

// Lower value = scheduled first. The inspector preview reflects the user's most recent explicit intent
// (they just clicked an asset), so it outranks the dozens of grid cells that are merely visible.
enum class ThumbnailPriority : std::uint8_t {
    InspectorPreview = 0,
    VisibleViewport = 1,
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
    bool has_dhash = false;
    std::uint64_t dhash = 0;
    bool has_color = false;
    std::uint32_t dominant_rgb = 0;
    bool from_disk_cache = false;
    std::uint64_t size_bytes = 0;
    std::int64_t mtime_100ns = 0;
};

// Image fingerprints computed from an already-decoded thumbnail (microseconds).
// dHash: 9x8 grayscale gradient signs (transparent areas composited on mid-grey so sprites compare well).
std::uint64_t computeDifferenceHash(const QImage& image);
// Dominant colour of the opaque pixels as 0xRRGGBB; std::nullopt for fully transparent images.
std::optional<std::uint32_t> computeDominantColor(const QImage& image);
// Distinct opaque colours, capped at 255 (N7 palette search).
std::uint32_t computePaletteSize(const QImage& image);
// Dominant colour with the palette size in the top byte (see paletteSizeOf).
std::optional<std::uint32_t> computeDominantColorPacked(const QImage& image);
inline int hammingDistance64(std::uint64_t a, std::uint64_t b) noexcept {
    std::uint64_t x = a ^ b;
    int n = 0;
    while (x != 0) {
        x &= x - 1;
        ++n;
    }
    return n;
}

class ThumbnailPipeline : public QObject {
    Q_OBJECT

public:
    static constexpr std::size_t kDefaultMaxCacheBytes = 96ULL * 1024ULL * 1024ULL;  // 96 MB bounded LRU
    static constexpr int kMaxImageDimension = 16384;
    // Peak decode memory across all workers. Large atlases (e.g. 8192x8192 = 256 MB RGBA) used to fail
    // outright against a fixed 128 MB per-image allocation limit; now they decode one-at-a-time while
    // small images keep flowing in parallel.
    static constexpr std::size_t kDecodeMemoryBudgetBytes = 768ULL * 1024ULL * 1024ULL;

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

    // Lowest-priority work that survives viewport changes (e.g. fingerprinting for "Find similar").
    // Returns how many requests were queued (already cached or in flight ones are skipped).
    std::size_t submitBackground(const std::vector<ThumbnailRequest>& reqs);
    std::size_t backgroundPending() const;

    void cancelPending();
    void clearCache();
    // Optional persistent second-level cache (thumbnails survive restarts). Not owned.
    void setPersistentCache(LibraryCache* cache) noexcept { disk_cache_.store(cache, std::memory_order_release); }
    void setHeavyMutationActive(bool active) noexcept;
    void shutdown();

    std::size_t cachedBytes() const;
    std::size_t cachedEntryCount() const;
    unsigned int workerCount() const noexcept { return worker_count_; }

    // Standalone synchronous decode helper (used by workers & benchmarks)
    static ThumbnailDecodedItem decodeThumbnailSafe(const ThumbnailRequest& req);
    static ThumbnailDecodedItem decodeThumbnailUnguarded(const ThumbnailRequest& req);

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
    std::atomic<LibraryCache*> disk_cache_{nullptr};
    std::atomic<std::size_t> background_queued_{0};
    std::vector<std::thread> workers_;

    std::mutex completed_mutex_;
    std::vector<ThumbnailDecodedItem> completed_buffer_;
    std::atomic<bool> flush_scheduled_{false};
};

}  // namespace iao
