#include "core/smart_index.hpp"

#include "core/thumbnail_pipeline.hpp"
#include "core/types.hpp"
#include "platform/windows_platform.hpp"

#include <algorithm>
#include <chrono>
#include <map>
#include <unordered_set>

namespace iao {

SmartIndexer::SmartIndexer(std::shared_ptr<ClipEncoder> encoder, std::shared_ptr<EmbeddingStore> store)
    : encoder_(std::move(encoder)), store_(std::move(store)) {}

SmartIndexer::~SmartIndexer() { stop(); }

bool SmartIndexer::indexable(const std::wstring& path) {
    const auto dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    const ImageFormat f = parseImageFormat(std::wstring_view(path).substr(dot + 1));
    return f != ImageFormat::Unknown && !isAudioFormat(f) && !isFontFormat(f);
}

void SmartIndexer::start(std::vector<Item> items) {
    stop();
    stop_.store(false);
    std::vector<Item> todo;
    for (auto& it : items)
        if (indexable(it.path) && !store_->has(it.path_cf, it.size, it.mtime)) todo.push_back(std::move(it));
    done_.store(0);
    failed_.store(0);
    total_.store(todo.size());
    if (todo.empty()) return;
    running_.store(true);
    thread_ = std::thread(&SmartIndexer::run, this, std::move(todo));
}

void SmartIndexer::stop() {
    stop_.store(true);
    if (thread_.joinable()) thread_.join();
    running_.store(false);
}

SmartIndexer::Progress SmartIndexer::progress() const { return {done_.load(), total_.load(), failed_.load(), running_.load()}; }

void SmartIndexer::run(std::vector<Item> items) {
    auto last_save = std::chrono::steady_clock::now();
    for (const auto& it : items) {
        while (paused_.load() && !stop_.load()) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (stop_.load()) break;
        ThumbnailRequest req;
        req.path = it.path;
        req.path_cf = it.path_cf;
        req.bucket_px = 256;
        req.size_bytes = it.size;
        req.mtime_100ns = it.mtime;
        if (auto id = platform::queryFileIdentity(it.path)) req.identity = *id;
        const auto thumb = ThumbnailPipeline::decodeThumbnailSafe(req);
        std::vector<float> v;
        if (!thumb.decode_failed && !thumb.image.isNull()) v = encoder_->encodeImage(thumb.image);
        if (v.empty()) failed_.fetch_add(1);
        else store_->put(it.path, it.size, it.mtime, v);
        done_.fetch_add(1);
        if (std::chrono::steady_clock::now() - last_save > std::chrono::seconds(20)) {
            store_->save();
            last_save = std::chrono::steady_clock::now();
        }
    }
    store_->save();
    running_.store(false);
}

RelevanceReport measureRelevance(ClipEncoder& encoder, const EmbeddingStore& store,
                                 const std::unordered_map<std::wstring, std::vector<std::string>>& tags_by_path, int k,
                                 std::size_t min_assets, std::size_t max_tags) {
    RelevanceReport rep;
    rep.k = k;
    std::map<std::string, std::unordered_set<std::wstring>> by_tag;
    std::size_t indexed = 0;
    for (const auto& [path, tags] : tags_by_path) {
        if (!store.vectorOf(path)) continue;
        ++indexed;
        for (const auto& t : tags) by_tag[t].insert(path);
    }
    std::vector<std::pair<std::string, std::unordered_set<std::wstring>>> tags(by_tag.begin(), by_tag.end());
    std::erase_if(tags, [&](const auto& t) { return t.second.size() < min_assets; });
    std::sort(tags.begin(), tags.end(), [](const auto& a, const auto& b) { return a.second.size() > b.second.size(); });
    if (tags.size() > max_tags) tags.resize(max_tags);
    double sum = 0, base = 0;
    for (const auto& [tag, members] : tags) {
        QString q = QString::fromStdString(tag);
        q.replace(QLatin1Char('_'), QLatin1Char(' ')).replace(QLatin1Char('-'), QLatin1Char(' '));
        const auto v = encoder.encodeText(q);
        if (v.empty()) continue;
        const auto top = store.rank(v, static_cast<std::size_t>(k));
        std::size_t hit = 0;
        for (const auto& [p, s] : top) hit += members.contains(platform::caseFold(p)) ? 1 : 0;
        RelevanceRow r;
        r.tag = tag;
        r.tagged = members.size();
        r.precision_at_k = top.empty() ? 0 : static_cast<double>(hit) / static_cast<double>(top.size());
        sum += r.precision_at_k;
        base += indexed ? std::min(1.0, static_cast<double>(members.size()) / static_cast<double>(indexed)) : 0;
        rep.rows.push_back(r);
    }
    if (!rep.rows.empty()) {
        rep.mean_precision = sum / static_cast<double>(rep.rows.size());
        rep.random_baseline = base / static_cast<double>(rep.rows.size());
    }
    return rep;
}

}  // namespace iao
