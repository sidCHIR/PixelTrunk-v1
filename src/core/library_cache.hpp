#pragma once

#include "core/asset_index.hpp"
#include "core/types.hpp"

#include <QImage>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

struct sqlite3;

namespace iao {

// Everything PixelTrunk learns about an image file that is expensive to recompute.
struct CachedImageMeta {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    ImageFormat fmt = ImageFormat::Unknown;
    bool has_alpha = false;
    bool decode_failed = false;
    bool header_probed = false;
    bool has_dhash = false;
    std::uint64_t dhash = 0;          // 64-bit perceptual difference hash (visual similarity)
    bool has_color = false;
    std::uint32_t dominant_rgb = 0;   // 0xRRGGBB of the dominant opaque colour
};

struct CachedThumbnail {
    QImage image;
    CachedImageMeta meta;
};

// Persistent, disposable cache of thumbnails and image metadata (cache/library_cache.db).
//
// Before this existed every launch re-decoded every visible thumbnail and re-probed every header, which
// made large libraries feel slow on each start. The cache is keyed so that it is self-invalidating:
//  * thumbnails by 128-bit file identity (or path when no id is available) + size + mtime + bucket;
//  * metadata by case-folded path + size + mtime.
// Deleting the file at any time is safe. Reads are synchronous and cheap; writes are queued and committed
// by a background writer in small transactions. Thumbnail bytes are bounded by an LRU size cap.
class LibraryCache {
public:
    static constexpr std::uint64_t kDefaultMaxThumbBytes = 512ULL * 1024ULL * 1024ULL;
    static constexpr int kSchemaVersion = 2;  // 2: palette size packed into dominant_rgb

    explicit LibraryCache(std::wstring db_path, std::uint64_t max_thumb_bytes = kDefaultMaxThumbBytes);
    ~LibraryCache();

    LibraryCache(const LibraryCache&) = delete;
    LibraryCache& operator=(const LibraryCache&) = delete;

    bool open(std::string* error_out = nullptr);
    bool isOpen() const noexcept { return db_ != nullptr; }
    void close();  // flushes pending writes
    const std::wstring& path() const noexcept { return db_path_; }

    // --- Image metadata ---------------------------------------------------------------------------
    // Fills width/height/alpha/format/header_probed on scanned assets whose size+mtime still match.
    // Returns the number of assets that were filled from the cache.
    std::size_t prefillScannedAssets(std::vector<ScannedAssetRaw>& assets);
    std::optional<CachedImageMeta> lookupMeta(std::wstring_view path_cf, std::uint64_t size, std::int64_t mtime_100ns);
    void putMeta(std::wstring path_cf, std::uint64_t size, std::int64_t mtime_100ns, const CachedImageMeta& meta);

    // --- Thumbnails -------------------------------------------------------------------------------
    static std::string thumbKey(const FileIdentity& identity, std::wstring_view path_cf, std::uint64_t size,
                                std::int64_t mtime_100ns, std::uint16_t bucket_px);
    std::optional<CachedThumbnail> getThumbnail(const std::string& key);
    void putThumbnail(std::string key, const QImage& image, const CachedImageMeta& meta);

    // --- Maintenance ------------------------------------------------------------------------------
    void flush();
    bool clear(std::string* error_out = nullptr);
    struct Stats {
        std::uint64_t thumb_count = 0;
        std::uint64_t thumb_bytes = 0;
        std::uint64_t meta_count = 0;
    };
    Stats stats();

    // Serialization helpers (exposed for tests).
    static QByteArray encodeThumb(const QImage& image);
    static QImage decodeThumb(const QByteArray& blob);

private:
    struct PendingThumb {
        std::string key;
        QByteArray blob;
        CachedImageMeta meta;
    };
    struct PendingMeta {
        std::wstring path_cf;
        std::uint64_t size = 0;
        std::int64_t mtime = 0;
        CachedImageMeta meta;
    };

    void writerLoop();
    void flushLocked(std::vector<PendingThumb>& thumbs, std::vector<PendingMeta>& metas,
                     std::vector<std::string>& touched);
    void evictIfNeededLocked();

    std::wstring db_path_;
    std::uint64_t max_thumb_bytes_;

    std::mutex db_mutex_;  // guards db_ (SQLITE_THREADSAFE=2: one connection, serialized use)
    sqlite3* db_ = nullptr;
    std::uint64_t thumb_bytes_ = 0;

    std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::vector<PendingThumb> pending_thumbs_;
    std::vector<PendingMeta> pending_metas_;
    std::vector<std::string> touched_keys_;
    bool stopping_ = false;
    std::thread writer_;
};

}  // namespace iao
