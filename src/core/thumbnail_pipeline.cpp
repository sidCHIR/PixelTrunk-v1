#include "core/thumbnail_pipeline.hpp"
#include "platform/windows_platform.hpp"

#include <QBuffer>
#include <QFile>
#include <QImageReader>
#include <QMetaObject>
#include <QSize>

#include <algorithm>
#include <cstring>

namespace iao {

ThumbCacheKey ThumbCacheKey::fromIdentity(
    const FileIdentity& id,
    std::wstring_view fallback_path_cf,
    std::uint64_t size_bytes,
    std::int64_t mtime_100ns,
    std::uint16_t bucket_px) {
    ThumbCacheKey k;
    k.bucket_px = bucket_px;
    if (id.valid && (id.volume_serial != 0 || id.file_id_low != 0 || id.file_id_high != 0)) {
        k.volume_serial = id.volume_serial;
        k.file_id_low = id.file_id_low;
        k.file_id_high = id.file_id_high;
        k.size_bytes = id.size_bytes;
        k.mtime_100ns = id.mtime_100ns;
    } else {
        k.size_bytes = size_bytes;
        k.mtime_100ns = mtime_100ns;
        k.fallback_path_cf = std::wstring(fallback_path_cf);
    }
    return k;
}

ThumbCacheKey ThumbCacheKey::fromAsset(const AssetEntry& asset, std::uint16_t bucket_px) {
    return fromIdentity(asset.identity, asset.path_cf, asset.size_bytes, asset.mtime_100ns, bucket_px);
}

unsigned int ThumbnailPipeline::chooseOptimalWorkerCount() noexcept {
    const unsigned int hw = std::thread::hardware_concurrency();
    if (hw == 0) return 4;
    return std::clamp(hw / 2, 2u, 6u);
}

std::uint16_t ThumbnailPipeline::quantizeBucket(int ui_thumb_px) noexcept {
    if (ui_thumb_px <= 144) return 160;
    if (ui_thumb_px <= 256) return 256;
    return 512;
}

ThumbnailPipeline::ThumbnailPipeline(
    std::size_t max_cache_bytes,
    unsigned int worker_count,
    QObject* parent)
    : QObject(parent),
      max_cache_bytes_(std::max<std::size_t>(8ULL * 1024ULL * 1024ULL, max_cache_bytes)),
      worker_count_(worker_count > 0 ? worker_count : chooseOptimalWorkerCount()) {
    // Enforce global Qt image allocation safety cap (128 MB) against decompression bombs
    QImageReader::setAllocationLimit(128);

    workers_.reserve(worker_count_);
    for (unsigned int i = 0; i < worker_count_; ++i) {
        workers_.emplace_back(&ThumbnailPipeline::workerLoop, this, i);
    }
}

ThumbnailPipeline::~ThumbnailPipeline() {
    shutdown();
}

QImage ThumbnailPipeline::lookupCached(const AssetEntry& asset, std::uint16_t bucket_px) const {
    const ThumbCacheKey key = ThumbCacheKey::fromAsset(asset, bucket_px);
    std::lock_guard<std::mutex> lock(cache_mutex_);
    const auto it = cache_map_.find(key);
    if (it != cache_map_.end()) {
        lru_list_.splice(lru_list_.begin(), lru_list_, it->second);
        return it->second->image;
    }
    // If asset also has a fallback path key from before identity was resolved, check that once
    if (asset.identity.valid) {
        ThumbCacheKey path_key;
        path_key.size_bytes = asset.size_bytes;
        path_key.mtime_100ns = asset.mtime_100ns;
        path_key.bucket_px = bucket_px;
        path_key.fallback_path_cf = asset.path_cf;
        const auto pit = cache_map_.find(path_key);
        if (pit != cache_map_.end()) {
            QImage img = pit->second->image;
            // Promote under stable FileIdentity key so future renames/moves hit O(1)!
            CacheNode promoted{key, img, pit->second->byte_cost};
            current_cache_bytes_ -= pit->second->byte_cost;
            lru_list_.erase(pit->second);
            cache_map_.erase(pit);
            lru_list_.push_front(std::move(promoted));
            cache_map_[key] = lru_list_.begin();
            current_cache_bytes_ += lru_list_.front().byte_cost;
            return img;
        }
    }
    return {};
}

bool ThumbnailPipeline::isCached(const AssetEntry& asset, std::uint16_t bucket_px) const {
    return !lookupCached(asset, bucket_px).isNull();
}

void ThumbnailPipeline::putCacheInternal(const ThumbCacheKey& key, const QImage& img) {
    if (img.isNull()) return;
    const std::size_t cost = std::max<std::size_t>(256, static_cast<std::size_t>(img.sizeInBytes()));
    if (cost > max_cache_bytes_) return;

    std::lock_guard<std::mutex> lock(cache_mutex_);
    if (const auto existing = cache_map_.find(key); existing != cache_map_.end()) {
        current_cache_bytes_ -= existing->second->byte_cost;
        existing->second->image = img;
        existing->second->byte_cost = cost;
        current_cache_bytes_ += cost;
        lru_list_.splice(lru_list_.begin(), lru_list_, existing->second);
    } else {
        lru_list_.push_front(CacheNode{key, img, cost});
        cache_map_[key] = lru_list_.begin();
        current_cache_bytes_ += cost;
    }

    while (current_cache_bytes_ > max_cache_bytes_ && !lru_list_.empty()) {
        const auto& tail = lru_list_.back();
        current_cache_bytes_ -= tail.byte_cost;
        cache_map_.erase(tail.key);
        lru_list_.pop_back();
    }
}

void ThumbnailPipeline::submitViewportRequests(
    const std::vector<ThumbnailRequest>& visible,
    const std::vector<ThumbnailRequest>& prefetch) {
    if (stopping_.load(std::memory_order_acquire)) return;

    const std::uint64_t epoch = viewport_epoch_.fetch_add(1, std::memory_order_acq_rel) + 1;
    std::lock_guard<std::mutex> lock(queue_mutex_);

    // Prune stale queued jobs from older viewport epochs (keeps queue bounded & snappy on fast scroll)
    {
        std::priority_queue<QueuedJob> kept;
        while (!job_queue_.empty()) {
            QueuedJob j = job_queue_.top();
            job_queue_.pop();
            if (j.req.priority == ThumbnailPriority::InspectorPreview) {
                kept.push(std::move(j));
            } else {
                in_flight_.erase(j.dedup_key);
            }
        }
        job_queue_.swap(kept);
    }

    auto enqueueOne = [&](const ThumbnailRequest& r, ThumbnailPriority prio) {
        const ThumbCacheKey dkey = ThumbCacheKey::fromIdentity(
            r.identity, r.path_cf, r.size_bytes, r.mtime_100ns, r.bucket_px);
        {
            std::lock_guard<std::mutex> c_lock(cache_mutex_);
            if (cache_map_.contains(dkey)) return;
        }
        if (!in_flight_.insert(dkey).second) {
            return;  // Deduplicated!
        }
        ThumbnailRequest copy = r;
        copy.priority = prio;
        job_queue_.push(QueuedJob{std::move(copy), dkey, epoch, next_seq_++});
    };

    for (const auto& v : visible) {
        enqueueOne(v, ThumbnailPriority::VisibleViewport);
    }
    for (const auto& p : prefetch) {
        enqueueOne(p, ThumbnailPriority::PrefetchNearby);
    }

    if (!job_queue_.empty()) {
        queue_cv_.notify_all();
    }
}

void ThumbnailPipeline::submitSingle(const ThumbnailRequest& req) {
    if (stopping_.load(std::memory_order_acquire)) return;
    const ThumbCacheKey dkey = ThumbCacheKey::fromIdentity(
        req.identity, req.path_cf, req.size_bytes, req.mtime_100ns, req.bucket_px);
    {
        std::lock_guard<std::mutex> c_lock(cache_mutex_);
        if (cache_map_.contains(dkey)) return;
    }
    std::lock_guard<std::mutex> lock(queue_mutex_);
    if (!in_flight_.insert(dkey).second) return;
    const std::uint64_t epoch = viewport_epoch_.load(std::memory_order_acquire);
    job_queue_.push(QueuedJob{req, dkey, epoch, next_seq_++});
    queue_cv_.notify_one();
}

void ThumbnailPipeline::cancelPending() {
    viewport_epoch_.fetch_add(1, std::memory_order_acq_rel);
    std::lock_guard<std::mutex> lock(queue_mutex_);
    while (!job_queue_.empty()) job_queue_.pop();
    in_flight_.clear();
}

void ThumbnailPipeline::clearCache() {
    std::lock_guard<std::mutex> lock(cache_mutex_);
    lru_list_.clear();
    cache_map_.clear();
    current_cache_bytes_ = 0;
}

void ThumbnailPipeline::setHeavyMutationActive(bool active) noexcept {
    heavy_mutation_active_.store(active, std::memory_order_release);
    if (!active) {
        queue_cv_.notify_all();
    }
}

void ThumbnailPipeline::shutdown() {
    const bool already = stopping_.exchange(true, std::memory_order_acq_rel);
    if (already && workers_.empty()) return;
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        while (!job_queue_.empty()) job_queue_.pop();
        in_flight_.clear();
    }
    queue_cv_.notify_all();
    for (auto& t : workers_) {
        if (t.joinable()) t.join();
    }
    workers_.clear();
}

std::size_t ThumbnailPipeline::cachedBytes() const {
    std::lock_guard<std::mutex> lock(cache_mutex_);
    return current_cache_bytes_;
}

std::size_t ThumbnailPipeline::cachedEntryCount() const {
    std::lock_guard<std::mutex> lock(cache_mutex_);
    return cache_map_.size();
}

namespace {

// PT-AUD-002 / CVE mitigation: untrusted asset bytes are NEVER handed to Qt format auto-detection.
// The container is identified from magic bytes against a closed allow-list (PNG/JPEG/GIF/WebP/BMP) and the
// matching Qt handler is requested explicitly, so SVG (or any other plugin) can not be reached through renamed
// extensions or content sniffing. Compressed/ICC ancillary metadata (PNG iCCP/zTXt/iTXt, JPEG APP2 ICC_PROFILE,
// WebP ICCP) is stripped before decoding: it is irrelevant for thumbnails and is the trigger surface of
// CVE-2025-5992 (QColorSpace::fromIccProfile) and CVE-2026-46675 (libpng compressed ancillary chunks).
constexpr qint64 kMaxDecodeFileBytes = 256LL * 1024 * 1024;

enum class Container { Unknown, Png, Jpeg, Gif, Webp, Bmp };

Container sniffContainer(const QByteArray& h) {
    static const char kPng[8] = {'\x89', 'P', 'N', 'G', '\r', '\n', '\x1a', '\n'};
    if (h.size() >= 8 && std::memcmp(h.constData(), kPng, 8) == 0) return Container::Png;
    if (h.size() >= 3 && static_cast<unsigned char>(h[0]) == 0xFF && static_cast<unsigned char>(h[1]) == 0xD8 &&
        static_cast<unsigned char>(h[2]) == 0xFF) return Container::Jpeg;
    if (h.size() >= 6 && (h.startsWith("GIF87a") || h.startsWith("GIF89a"))) return Container::Gif;
    if (h.size() >= 12 && h.startsWith("RIFF") && std::memcmp(h.constData() + 8, "WEBP", 4) == 0) return Container::Webp;
    if (h.size() >= 2 && h.startsWith("BM")) return Container::Bmp;
    return Container::Unknown;
}

const char* qtFormatName(Container c) {
    switch (c) {
        case Container::Png: return "png";
        case Container::Jpeg: return "jpeg";
        case Container::Gif: return "gif";
        case Container::Webp: return "webp";
        case Container::Bmp: return "bmp";
        default: return nullptr;
    }
}

quint32 be32(const char* p) {
    return (quint32(quint8(p[0])) << 24) | (quint32(quint8(p[1])) << 16) | (quint32(quint8(p[2])) << 8) | quint32(quint8(p[3]));
}
quint32 le32(const char* p) {
    return (quint32(quint8(p[3])) << 24) | (quint32(quint8(p[2])) << 16) | (quint32(quint8(p[1])) << 8) | quint32(quint8(p[0]));
}

// Returns false on malformed structure (fail closed). 'changed' reports whether anything was stripped.
bool stripPng(const QByteArray& in, QByteArray& out, bool& changed) {
    out.reserve(in.size());
    out.append(in.constData(), 8);
    qint64 pos = 8;
    bool saw_end = false;
    while (pos + 12 <= in.size()) {
        const quint32 len = be32(in.constData() + pos);
        if (len > 0x7FFFFFFFu || pos + 12 + qint64(len) > in.size()) return false;
        const char* type = in.constData() + pos + 4;
        const bool drop = std::memcmp(type, "iCCP", 4) == 0 || std::memcmp(type, "zTXt", 4) == 0 ||
                          std::memcmp(type, "iTXt", 4) == 0;
        if (drop) changed = true;
        else out.append(in.constData() + pos, int(12 + len));
        pos += 12 + qint64(len);
        if (std::memcmp(type, "IEND", 4) == 0) { saw_end = true; break; }
    }
    return saw_end;
}

bool stripJpeg(const QByteArray& in, QByteArray& out, bool& changed) {
    out.reserve(in.size());
    out.append(in.constData(), 2);  // SOI
    qint64 pos = 2;
    while (pos + 2 <= in.size()) {
        if (quint8(in[pos]) != 0xFF) return false;
        const quint8 marker = quint8(in[pos + 1]);
        if (marker == 0xFF) { ++pos; continue; }  // fill byte
        if (marker == 0xDA) {  // SOS: entropy-coded data follows, copy verbatim
            out.append(in.constData() + pos, int(in.size() - pos));
            return true;
        }
        if (marker == 0xD8 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) {
            out.append(in.constData() + pos, 2);
            pos += 2;
            continue;
        }
        if (marker == 0xD9) { out.append(in.constData() + pos, 2); return true; }
        if (pos + 4 > in.size()) return false;
        const qint64 seg = (qint64(quint8(in[pos + 2])) << 8) | quint8(in[pos + 3]);
        if (seg < 2 || pos + 2 + seg > in.size()) return false;
        const bool icc = marker == 0xE2 && seg >= 14 && std::memcmp(in.constData() + pos + 4, "ICC_PROFILE", 11) == 0;
        if (icc) changed = true;
        else out.append(in.constData() + pos, int(2 + seg));
        pos += 2 + seg;
    }
    return false;
}

bool stripWebp(const QByteArray& in, QByteArray& out, bool& changed) {
    if (in.size() < 12) return false;
    const quint32 riff = le32(in.constData() + 4);
    if (qint64(riff) + 8 > in.size() || riff < 4) return false;
    const qint64 end = qint64(riff) + 8;
    out.reserve(in.size());
    out.append(in.constData(), 12);
    qint64 pos = 12;
    while (pos + 8 <= end) {
        const quint32 len = le32(in.constData() + pos + 4);
        const qint64 padded = qint64(len) + (len & 1u);
        if (pos + 8 + padded > end) return false;
        const char* type = in.constData() + pos;
        if (std::memcmp(type, "ICCP", 4) == 0) {
            changed = true;
        } else {
            const qint64 at = out.size();
            out.append(in.constData() + pos, int(8 + padded));
            if (std::memcmp(type, "VP8X", 4) == 0 && len >= 1) out[int(at + 8)] = char(quint8(out[int(at + 8)]) & ~0x20);
        }
        pos += 8 + padded;
    }
    if (pos != end) return false;
    const quint32 new_riff = quint32(out.size() - 8);
    out[4] = char(new_riff & 0xFF); out[5] = char((new_riff >> 8) & 0xFF);
    out[6] = char((new_riff >> 16) & 0xFF); out[7] = char((new_riff >> 24) & 0xFF);
    return true;
}

}  // namespace

ThumbnailDecodedItem ThumbnailPipeline::decodeThumbnailSafe(const ThumbnailRequest& req) {
    ThumbnailDecodedItem out;
    out.asset_id = req.asset_id;
    out.path_cf = req.path_cf.empty() ? platform::caseFold(platform::normalizeSeparators(req.path)) : req.path_cf;
    out.bucket_px = req.bucket_px;
    out.identity = req.identity;

    if (!out.identity.valid) {
        if (auto qid = platform::queryFileIdentity(req.path); qid.has_value()) {
            out.identity = *qid;
        }
    }

    const std::uint64_t effective_size = out.identity.valid ? out.identity.size_bytes : req.size_bytes;
    if (effective_size == 0) {
        out.decode_failed = true;
        out.error_text = "Zero-byte image file";
        return out;
    }

    const std::wstring ext_path = platform::toExtendedPath(req.path);
    QFile file(QString::fromStdWString(ext_path));
    if (!file.open(QIODevice::ReadOnly)) {
        out.decode_failed = true;
        out.error_text = "Cannot open image file";
        return out;
    }
    const Container container = sniffContainer(file.peek(16));
    if (container == Container::Unknown) {
        out.decode_failed = true;
        out.error_text = "Unsupported or unrecognized image content";
        return out;
    }
    if (file.size() > kMaxDecodeFileBytes) {
        out.decode_failed = true;
        out.error_text = "Image file exceeds safe decoding size";
        return out;
    }
    // Whole-file read is bounded above; required to sanitize metadata before the codec sees it.
    const QByteArray raw = file.readAll();
    file.close();
    QByteArray clean;
    bool stripped = false;
    bool structure_ok = true;
    switch (container) {
        case Container::Png: structure_ok = stripPng(raw, clean, stripped); break;
        case Container::Jpeg: structure_ok = stripJpeg(raw, clean, stripped); break;
        case Container::Webp: structure_ok = stripWebp(raw, clean, stripped); break;
        default: break;
    }
    if (!structure_ok) {
        out.decode_failed = true;
        out.error_text = "Malformed image container";
        return out;
    }
    QBuffer buffer;
    buffer.setData(stripped ? clean : raw);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer, QByteArray(qtFormatName(container)));
    reader.setDecideFormatFromContent(false);
    reader.setAutoTransform(true);

    const QByteArray fmt_raw = reader.format();
    if (!fmt_raw.isEmpty()) {
        out.fmt = parseImageFormat(platform::utf8ToWide(std::string_view(fmt_raw.constData(), static_cast<std::size_t>(fmt_raw.size()))));
    }

    const QSize orig = reader.size();
    if (orig.isValid()) {
        if (orig.width() <= 0 || orig.height() <= 0 ||
            orig.width() > kMaxImageDimension || orig.height() > kMaxImageDimension) {
            out.decode_failed = true;
            out.error_text = "Image dimensions exceed safe decoding limits";
            return out;
        }
        out.orig_width = static_cast<std::uint32_t>(orig.width());
        out.orig_height = static_cast<std::uint32_t>(orig.height());

        const int target_px = std::max<int>(32, req.bucket_px);
        if (orig.width() > target_px || orig.height() > target_px) {
            QSize scaled = orig;
            scaled.scale(QSize(target_px, target_px), Qt::KeepAspectRatio);
            reader.setScaledSize(scaled);
        }
    }

    QImage decoded = reader.read();
    if (decoded.isNull()) {
        out.decode_failed = true;
        out.error_text = reader.errorString().toStdString();
        return out;
    }

    if (out.orig_width == 0 || out.orig_height == 0) {
        if (decoded.width() > kMaxImageDimension || decoded.height() > kMaxImageDimension) {
            out.decode_failed = true;
            out.error_text = "Image dimensions exceed safe decoding limits";
            return out;
        }
        out.orig_width = static_cast<std::uint32_t>(decoded.width());
        out.orig_height = static_cast<std::uint32_t>(decoded.height());
    }

    out.has_alpha = decoded.hasAlphaChannel();
    const QImage::Format fast_fmt = out.has_alpha
                                        ? QImage::Format_ARGB32_Premultiplied
                                        : QImage::Format_RGB32;
    if (decoded.format() != fast_fmt) {
        decoded = decoded.convertToFormat(fast_fmt);
    }
    out.image = std::move(decoded);
    return out;
}

void ThumbnailPipeline::workerLoop(unsigned int worker_index) {
    while (!stopping_.load(std::memory_order_acquire)) {
        QueuedJob job;
        {
            std::unique_lock<std::mutex> lock(queue_mutex_);
            queue_cv_.wait(lock, [&]() {
                if (stopping_.load(std::memory_order_acquire)) return true;
                if (job_queue_.empty()) return false;
                // Throttle non-zero workers during heavy filesystem mutations to prevent I/O contention
                if (worker_index > 0 && heavy_mutation_active_.load(std::memory_order_acquire)) {
                    return false;
                }
                return true;
            });
            if (stopping_.load(std::memory_order_acquire)) break;
            if (job_queue_.empty()) continue;
            job = job_queue_.top();
            job_queue_.pop();
        }

        // Check if identity-keyed cache was already populated while queued
        bool already_cached = false;
        if (!job.req.identity.valid) {
            if (auto qid = platform::queryFileIdentity(job.req.path); qid.has_value()) {
                job.req.identity = *qid;
            }
        }
        const ThumbCacheKey final_key = ThumbCacheKey::fromIdentity(
            job.req.identity, job.req.path_cf, job.req.size_bytes, job.req.mtime_100ns, job.req.bucket_px);
        {
            std::lock_guard<std::mutex> c_lock(cache_mutex_);
            if (auto it = cache_map_.find(final_key); it != cache_map_.end()) {
                already_cached = true;
            }
        }

        ThumbnailDecodedItem item;
        if (!already_cached) {
            item = decodeThumbnailSafe(job.req);
            if (!item.decode_failed && !item.image.isNull()) {
                const ThumbCacheKey store_key = ThumbCacheKey::fromIdentity(
                    item.identity, item.path_cf, job.req.size_bytes, job.req.mtime_100ns, item.bucket_px);
                putCacheInternal(store_key, item.image);
            }
        }

        {
            std::lock_guard<std::mutex> q_lock(queue_mutex_);
            in_flight_.erase(job.dedup_key);
            in_flight_.erase(final_key);
        }

        if (!already_cached && !stopping_.load(std::memory_order_acquire)) {
            bool need_invoke = false;
            {
                std::lock_guard<std::mutex> b_lock(completed_mutex_);
                completed_buffer_.push_back(std::move(item));
                if (!flush_scheduled_.exchange(true, std::memory_order_acq_rel)) {
                    need_invoke = true;
                }
            }
            if (need_invoke) {
                QMetaObject::invokeMethod(this, &ThumbnailPipeline::flushCompletedBatch, Qt::QueuedConnection);
            }
        }
    }
}

void ThumbnailPipeline::flushCompletedBatch() {
    flush_scheduled_.store(false, std::memory_order_release);
    if (stopping_.load(std::memory_order_acquire)) return;

    std::vector<ThumbnailDecodedItem> batch;
    {
        std::lock_guard<std::mutex> lock(completed_mutex_);
        if (completed_buffer_.empty()) return;
        batch.swap(completed_buffer_);
    }
    emit batchReady(batch);
}

}  // namespace iao
