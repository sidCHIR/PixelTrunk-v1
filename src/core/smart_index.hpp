#pragma once

#include "core/smart_search.hpp"

#include <QObject>

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace iao {

// Background indexing for smart search: renders each image / 3D model the way the grid does, encodes it with
// CLIP and keeps the vector in the project's EmbeddingStore. Only new or edited files are encoded; it can be
// paused, and it saves as it goes so a restart continues where it stopped.
class SmartIndexer {
public:
    struct Item {
        std::wstring path;
        std::wstring path_cf;
        std::uint64_t size = 0;
        std::int64_t mtime = 0;
    };
    struct Progress {
        std::size_t done = 0, total = 0, failed = 0;
        bool running = false;
    };

    SmartIndexer(std::shared_ptr<ClipEncoder> encoder, std::shared_ptr<EmbeddingStore> store);
    ~SmartIndexer();

    // Replaces pending work. Items already indexed with the same size/mtime are skipped.
    void start(std::vector<Item> items);
    void stop();
    void setPaused(bool paused) { paused_.store(paused); }
    bool paused() const { return paused_.load(); }
    Progress progress() const;

    // Whether a file type is worth indexing (images and 3D models; not audio or fonts).
    static bool indexable(const std::wstring& path);

private:
    void run(std::vector<Item> items);
    std::shared_ptr<ClipEncoder> encoder_;
    std::shared_ptr<EmbeddingStore> store_;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> paused_{false};
    std::atomic<std::size_t> done_{0}, total_{0}, failed_{0};
    std::atomic<bool> running_{false};
};

// A relevance check on the user's own library: every tag with enough assets becomes a text query, and the share of
// the top results that really carry that tag is measured (precision@k). Gives a number for "does smart search work
// on my pixel art" before relying on it.
struct RelevanceRow {
    std::string tag;
    std::size_t tagged = 0;
    double precision_at_k = 0;
};
struct RelevanceReport {
    std::vector<RelevanceRow> rows;
    double mean_precision = 0;
    double random_baseline = 0;  // what picking k assets at random would score
    int k = 10;
};
// `tags_by_path_cf`: tags of each indexed asset.
RelevanceReport measureRelevance(ClipEncoder& encoder, const EmbeddingStore& store,
                                 const std::unordered_map<std::wstring, std::vector<std::string>>& tags_by_path_cf, int k = 10,
                                 std::size_t min_assets_per_tag = 3, std::size_t max_tags = 25);

}  // namespace iao
