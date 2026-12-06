#include "core/header_probe_service.hpp"
#include "core/directory_scanner.hpp"
#include "core/library_cache.hpp"

#include <QMetaObject>
#include <QTimer>

#include <algorithm>

namespace iao {

namespace {
constexpr std::size_t kPatchBatch = 64;
constexpr int kGuiFlushIntervalMs = 120;
}  // namespace

HeaderProbeService::HeaderProbeService(AssetIndex& index, unsigned int worker_count, QObject* parent)
    : QObject(parent), index_(index) {
    qRegisterMetaType<std::vector<iao::AssetId>>("std::vector<iao::AssetId>");
    const unsigned int hw = std::thread::hardware_concurrency();
    const unsigned int n = worker_count > 0 ? worker_count : std::clamp(hw == 0 ? 2u : hw / 2, 1u, 3u);
    workers_.reserve(n);
    for (unsigned int i = 0; i < n; ++i) {
        workers_.emplace_back(&HeaderProbeService::workerLoop, this);
    }
}

HeaderProbeService::~HeaderProbeService() {
    shutdown();
}

bool HeaderProbeService::needsProbe(const AssetEntry& a, bool have_cache) {
    if (a.header_probed.load() || a.decode_failed.load() || a.size_bytes == 0) return false;
    if (a.width.load() != 0 && a.height.load() != 0 && a.has_dhash.load()) return false;
    return !(a.online_only && !have_cache);
}

std::size_t HeaderProbeService::countMissing(const IndexSnapshot& snapshot) const {
    const bool have_cache = cache_.load() != nullptr;
    return static_cast<std::size_t>(std::count_if(snapshot.assets.begin(), snapshot.assets.end(),
                                                  [&](const AssetEntry& a) { return needsProbe(a, have_cache); }));
}

void HeaderProbeService::probeMissing(const IndexSnapshot& snapshot) {
    std::deque<Job> jobs;
    const bool have_cache = cache_.load() != nullptr;
    for (const auto& a : snapshot.assets) {
        if (!needsProbe(a, have_cache)) continue;
        jobs.push_back(Job{a.id, a.path, a.path_cf, a.size_bytes, a.mtime_100ns, a.online_only});
    }
    {
        std::lock_guard lk(mutex_);
        ++epoch_;
        queue_.swap(jobs);
    }
    cv_.notify_all();
}

void HeaderProbeService::cancel() {
    std::lock_guard lk(mutex_);
    ++epoch_;
    queue_.clear();
}

void HeaderProbeService::shutdown() {
    {
        std::lock_guard lk(mutex_);
        if (stopping_ && workers_.empty()) return;
        stopping_ = true;
        queue_.clear();
    }
    cv_.notify_all();
    for (auto& t : workers_) {
        if (t.joinable()) t.join();
    }
    workers_.clear();
}

std::size_t HeaderProbeService::pendingCount() const {
    std::lock_guard lk(mutex_);
    return queue_.size() + active_;
}

void HeaderProbeService::setPaused(bool paused) {
    {
        std::lock_guard lk(mutex_);
        paused_ = paused;
    }
    cv_.notify_all();
}

bool HeaderProbeService::isPaused() const {
    std::lock_guard lk(mutex_);
    return paused_;
}

bool HeaderProbeService::isIdle() const {
    return pendingCount() == 0;
}

void HeaderProbeService::workerLoop() {
    std::vector<AssetIndex::HeaderPatch> patches;
    patches.reserve(kPatchBatch);
    auto commit = [&]() {
        if (patches.empty()) return;
        auto ids = index_.applyHeaderPatches(patches);
        patches.clear();
        bool need_flush = false;
        {
            std::lock_guard lk(done_mutex_);
            done_ids_.insert(done_ids_.end(), ids.begin(), ids.end());
            need_flush = !flush_scheduled_.exchange(true);
        }
        if (need_flush) {
            QMetaObject::invokeMethod(
                this, [this]() { QTimer::singleShot(kGuiFlushIntervalMs, this, &HeaderProbeService::flushToGui); },
                Qt::QueuedConnection);
        }
    };

    while (true) {
        Job job;
        std::uint64_t job_epoch = 0;
        {
            std::unique_lock lk(mutex_);
            if (queue_.empty() || paused_) {
                lk.unlock();
                commit();  // publish the tail of a run before sleeping
                lk.lock();
            }
            cv_.wait(lk, [&] { return stopping_ || (!paused_ && !queue_.empty()); });
            if (stopping_) return;
            job = std::move(queue_.front());
            queue_.pop_front();
            job_epoch = epoch_;
            ++active_;
        }

        AssetIndex::HeaderPatch p;
        p.asset_id = job.asset_id;
        p.expected_size = job.size_bytes;
        p.expected_mtime_100ns = job.mtime_100ns;
        bool from_cache = false;
        LibraryCache* cache = cache_.load();
        if (cache != nullptr) {
            if (auto m = cache->lookupMeta(job.path_cf, job.size_bytes, job.mtime_100ns);
                m.has_value() && (m->header_probed || m->width > 0 || m->decode_failed)) {
                p.ok = m->width > 0 && m->height > 0;
                p.width = m->width;
                p.height = m->height;
                p.fmt = m->fmt;
                p.has_alpha = m->has_alpha;
                p.decode_failed = m->decode_failed;
                p.has_dhash = m->has_dhash;
                p.dhash = m->dhash;
                p.has_color = m->has_color;
                p.dominant_rgb = m->dominant_rgb;
                from_cache = true;
            }
        }
        if (!from_cache && !job.cache_only) {
            const auto r = DirectoryScanner::probeImageHeaderFast(job.path);
            p.ok = r.ok;
            p.width = r.width;
            p.height = r.height;
            p.fmt = r.fmt;
            p.has_alpha = r.has_alpha;
            if (cache != nullptr) {
                CachedImageMeta m;
                m.width = r.width;
                m.height = r.height;
                m.fmt = r.fmt;
                m.has_alpha = r.has_alpha;
                m.header_probed = true;
                cache->putMeta(job.path_cf, job.size_bytes, job.mtime_100ns, m);
            }
        }
        {
            std::lock_guard lk(mutex_);
            --active_;
            if (job_epoch != epoch_) continue;  // superseded by a newer scan; drop silently
        }
        if (!from_cache && job.cache_only) continue;  // nothing known, and the file must not be read
        patches.push_back(p);
        if (patches.size() >= kPatchBatch) commit();
    }
}

void HeaderProbeService::flushToGui() {
    std::vector<AssetId> ids;
    {
        std::lock_guard lk(done_mutex_);
        ids.swap(done_ids_);
        flush_scheduled_.store(false);
    }
    if (ids.empty()) return;
    emit headersUpdated(ids, static_cast<int>(pendingCount()));
}

}  // namespace iao
