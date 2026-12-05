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
    ImageFormat fmt = ImageFormat::PNG;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint64_t size_bytes = 0;
    std::int64_t mtime_100ns = 0;
    FileIdentity identity;
    bool has_alpha = false;
    bool header_probed = false;
    bool decode_failed = false;
    bool favorite = false;

    std::wstring path;            // Canonical normalized path
    std::wstring path_cf;         // Case-folded canonical path
    std::wstring name;            // Leaf filename
    std::string name_utf8;        // Cached UTF-8 leaf filename for zero-alloc Qt display
    std::string name_folded_utf8; // Pre-folded UTF-8 filename for fast substring search
    std::vector<std::string> tags;
    std::vector<std::string> collection_ids;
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
    };
    std::vector<AssetId> applyDecodedMetadataPatches(const std::vector<DecodedMetaPatch>& patches);

private:
    static void recomputeCountsAndIndexes(IndexSnapshot& snap);

    mutable std::shared_mutex mutex_;
    std::shared_ptr<const IndexSnapshot> current_;
    std::atomic<AssetId> next_asset_id_{1};
    std::atomic<std::uint64_t> next_generation_{1};
};

}  // namespace iao
