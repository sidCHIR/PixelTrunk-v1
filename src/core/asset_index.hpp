#pragma once

#include "core/metadata_repository.hpp"
#include "core/types.hpp"

#include <atomic>
#include <memory>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace iao {

// The top byte of a stored dominant colour carries the number of distinct opaque colours (N7):
// 1..254 exact, 255 = "255 or more", 0 = not measured (caches written before 2.2).
inline constexpr std::uint32_t paletteSizeOf(std::uint32_t packed_rgb) noexcept { return packed_rgb >> 24; }
inline constexpr std::uint32_t dominantRgbOf(std::uint32_t packed_rgb) noexcept { return packed_rgb & 0xFFFFFFu; }


// Relaxed atomic value with value semantics.
//
// Decoded image metadata (dimensions, alpha, probe/decode state) is discovered asynchronously long after a
// snapshot is published. Instead of deep-copying the entire IndexSnapshot for every thumbnail batch (which
// was O(N) allocations on the GUI thread per batch), these fields are refined in place on the published
// snapshot. Each field is individually atomic, so concurrent readers never observe torn values; at worst a
// reader sees the pre-refinement value for one frame, exactly as if the patch had arrived a moment later.
template <typename T>
class Relaxed {
public:
    Relaxed() noexcept : v_(T{}) {}
    Relaxed(T v) noexcept : v_(v) {}  // NOLINT(google-explicit-constructor)
    Relaxed(const Relaxed& o) noexcept : v_(o.load()) {}
    Relaxed& operator=(const Relaxed& o) noexcept {
        store(o.load());
        return *this;
    }
    Relaxed& operator=(T v) noexcept {
        store(v);
        return *this;
    }
    operator T() const noexcept { return load(); }  // NOLINT(google-explicit-constructor)
    T load() const noexcept { return v_.load(std::memory_order_relaxed); }
    // const: refining cached metadata is allowed on an otherwise immutable published snapshot.
    void store(T v) const noexcept { v_.store(v, std::memory_order_relaxed); }

private:
    mutable std::atomic<T> v_;
};

// Natural ("human") sort key over a case-folded UTF-8 name: each run of digits is encoded as
// '0' + <length byte> + <digits without leading zeros>, so "frame_2" sorts before "frame_10".
std::string makeNaturalSortKey(std::string_view folded_utf8);

struct FolderEntry {
    FolderId id = kInvalidFolderId;
    FolderId parent_id = kInvalidFolderId;
    ScopeKind scope = ScopeKind::Workspace;
    bool is_root = false;
    bool available = true;
    std::wstring path;       // Canonical normalized path
    std::wstring path_cf;    // Case-folded canonical path
    std::wstring name;       // Display folder name
    std::vector<FolderId> children;
    std::uint32_t direct_asset_count = 0;
    std::uint32_t recursive_asset_count = 0;
};

struct AssetEntry {
    AssetId id = kInvalidAssetId;
    FolderId folder_id = kInvalidFolderId;
    ScopeKind scope = ScopeKind::Workspace;
    // --- Decoded metadata: refined in place after publication (see Relaxed) ---
    Relaxed<ImageFormat> fmt{ImageFormat::PNG};
    Relaxed<std::uint32_t> width{0};
    Relaxed<std::uint32_t> height{0};
    Relaxed<bool> has_alpha{false};
    Relaxed<bool> header_probed{false};   // header probe attempted (successfully or not)
    Relaxed<bool> decode_failed{false};
    Relaxed<bool> has_dhash{false};
    Relaxed<std::uint64_t> dhash{0};          // perceptual difference hash (visual similarity)
    Relaxed<bool> has_color{false};
    Relaxed<std::uint32_t> dominant_rgb{0};   // 0xNNRRGGBB: dominant opaque colour + palette size NN (see paletteSizeOf)
    // ---------------------------------------------------------------------------
    std::uint64_t size_bytes = 0;
    std::int64_t mtime_100ns = 0;
    FileIdentity identity;
    bool online_only = false;  // cloud placeholder: content is not on this machine yet
    bool favorite = false;

    std::wstring path;            // Canonical normalized path
    std::wstring path_cf;         // Case-folded canonical path
    std::wstring name;            // Leaf filename
    std::string name_utf8;        // Cached UTF-8 leaf filename for zero-alloc Qt display
    std::string name_folded_utf8; // Pre-folded UTF-8 filename for fast substring search
    std::string natural_key;      // makeNaturalSortKey(name_folded_utf8)
    std::vector<std::string> tags;
    std::vector<std::string> collection_ids;
    std::string note;             // v2.0 asset note (searchable)
    std::string note_folded;      // case-folded note for search
};

struct ScannedFolderRaw {
    std::wstring path;
    std::wstring parent_path;
    std::wstring name;
    ScopeKind scope = ScopeKind::Workspace;
    bool is_root = false;
    bool available = true;
};

struct ScannedAssetRaw {
    std::wstring path;
    std::wstring folder_path;
    std::wstring name;
    ScopeKind scope = ScopeKind::Workspace;
    ImageFormat fmt = ImageFormat::PNG;
    std::uint64_t size_bytes = 0;
    std::int64_t mtime_100ns = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    bool has_alpha = false;
    bool header_probed = false;
    bool online_only = false;
    bool decode_failed = false;   // known-bad from the persistent cache
    bool has_dhash = false;
    std::uint64_t dhash = 0;
    bool has_color = false;
    std::uint32_t dominant_rgb = 0;
    FileIdentity identity;
};

// Immutable, lock-free snapshot consumed safely by Qt presentation models on the GUI thread
struct IndexSnapshot {
    std::uint64_t generation = 0;
    std::string project_id;
    std::string project_name;
    FolderId workspace_root_id = kInvalidFolderId;
    std::vector<FolderId> source_root_ids;
    std::vector<std::wstring> unavailable_sources;

    std::vector<FolderEntry> folders;  // 1-based: folders[0] is dummy invalid entry, FolderId == index
    std::vector<AssetEntry> assets;    // Contiguous vector

    std::unordered_map<std::wstring, FolderId> folder_by_path_cf;
    std::unordered_map<std::wstring, std::size_t> asset_idx_by_path_cf;
    std::unordered_map<AssetId, std::size_t> asset_idx_by_id;

    std::vector<CollectionItem> collections;
    std::vector<SavedSearchItem> saved_searches;
    std::vector<std::pair<std::string, int>> tag_counts;

    const FolderEntry* findFolder(FolderId id) const noexcept {
        return (id > 0 && id < folders.size()) ? &folders[id] : nullptr;
    }

    const FolderEntry* findFolderByPath(std::wstring_view path) const;
    const AssetEntry* findAsset(AssetId id) const noexcept;
    const AssetEntry* findAssetByPath(std::wstring_view path) const;
    void collectDescendantFolderIds(FolderId root_id, bool recursive, std::unordered_set<FolderId>& out) const;
    std::vector<FolderId> breadcrumbChain(FolderId folder_id) const;
};

class AssetIndex {
public:
    AssetIndex();

    std::shared_ptr<const IndexSnapshot> snapshot() const;
    void clear();

    // Commit a full or incremental scan along with SQLite organizational metadata & hidden rules
    std::shared_ptr<const IndexSnapshot> rebuildFromScan(
        std::string project_id,
        std::string project_name,
        const std::vector<ScannedFolderRaw>& raw_folders,
        const std::vector<ScannedAssetRaw>& raw_assets,
        const std::vector<HiddenItemRecord>& hidden_items,
        const std::unordered_map<std::wstring, AssetMetadataBundle>& metadata_map,
        std::vector<CollectionItem> collections,
        std::vector<SavedSearchItem> saved_searches);

    // Refresh only SQLite organizational metadata (Favorites, Tags, Collections, Saved Searches) in O(N) without disk scan
    std::shared_ptr<const IndexSnapshot> updateMetadataOnly(
        const std::unordered_map<std::wstring, AssetMetadataBundle>& metadata_map,
        std::vector<CollectionItem> collections,
        std::vector<SavedSearchItem> saved_searches);

    // Update decoded image dimensions / alpha / failure / FileIdentity in-place without resetting layout
    struct DecodedMetaPatch {
        AssetId asset_id = kInvalidAssetId;
        std::wstring path_cf;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        ImageFormat fmt = ImageFormat::Unknown;
        bool has_alpha = false;
        bool decode_failed = false;
        FileIdentity identity;
        bool has_dhash = false;
        std::uint64_t dhash = 0;
        bool has_color = false;
        std::uint32_t dominant_rgb = 0;
    };
    // Refines decoded metadata in place on the current snapshot (no copy). Identity changes, which are
    // structural for lookups and caches, are rare and still go through a copy-on-write snapshot.
    std::vector<AssetId> applyDecodedMetadataPatches(const std::vector<DecodedMetaPatch>& patches);

    // Header probe results (dimensions/alpha) that are known to be stale-free for the given file state.
    // Marks header_probed even on failure so a failing probe is never retried for the same file state.
    struct HeaderPatch {
        AssetId asset_id = kInvalidAssetId;
        std::uint64_t expected_size = 0;        // file state the probe was taken from
        std::int64_t expected_mtime_100ns = 0;
        bool ok = false;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        ImageFormat fmt = ImageFormat::Unknown;
        bool has_alpha = false;
        // Optional extras restored from the persistent cache.
        bool decode_failed = false;
        bool has_dhash = false;
        std::uint64_t dhash = 0;
        bool has_color = false;
        std::uint32_t dominant_rgb = 0;
    };
    std::vector<AssetId> applyHeaderPatches(const std::vector<HeaderPatch>& patches);

private:
    static void recomputeCountsAndIndexes(IndexSnapshot& snap);

    mutable std::shared_mutex mutex_;
    std::shared_ptr<const IndexSnapshot> current_;
    std::atomic<AssetId> next_asset_id_{1};
    std::atomic<std::uint64_t> next_generation_{1};
};

}  // namespace iao
