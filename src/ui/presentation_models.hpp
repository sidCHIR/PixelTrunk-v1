#pragma once

#include "core/asset_index.hpp"
#include "core/types.hpp"

#include <QAbstractListModel>
#include <QItemSelection>
#include <QMimeData>
#include <QStringList>

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace iao::ui {

enum class VirtualViewKind : std::uint8_t {
    None = 0,
    Favorites,
    Collection,
    Tag,
    SavedSearch,
    Similar,   // id_or_tag = reference AssetId (decimal); results ordered by visual distance
    PathSet,   // v2.0: an explicit list of files (selection tray, recently used, missing credits)
};

struct VirtualViewState {
    VirtualViewKind kind = VirtualViewKind::None;
    std::string id_or_tag;
    std::string label;
    std::shared_ptr<const std::unordered_set<std::wstring>> paths_cf;  // PathSet: case-folded paths
};

// Maximum dHash Hamming distance (of 64 bits) treated as "visually similar".
inline constexpr int kSimilarityMaxDistance = 12;

struct FilterCriteria {
    std::string query;
    std::string fmt = "ALL";                  // ALL, PNG, JPG, WEBP, BMP, GIF
    std::string sort_key = "name_asc";        // name_asc, name_desc, size_desc, size_asc, dim_desc, fmt_asc
    bool favorites_only = false;
    std::string dimension_filter = "ANY";     // ANY, SMALL, MEDIUM, LARGE, HD
    std::string transparency_filter = "ANY";  // ANY, ALPHA, OPAQUE
    std::string tag;
    std::string orientation = "ANY";          // ANY, SQUARE, LANDSCAPE, PORTRAIT

    int activeAdvancedCount() const noexcept {
        int n = 0;
        if (dimension_filter != "ANY" && !dimension_filter.empty()) ++n;
        if (transparency_filter != "ANY" && !transparency_filter.empty()) ++n;
        if (!tag.empty()) ++n;
        if (orientation != "ANY" && !orientation.empty()) ++n;
        return n;
    }

    int totalActiveCount() const noexcept {
        int n = activeAdvancedCount();
        if (!query.empty()) ++n;
        if (fmt != "ALL" && !fmt.empty()) ++n;
        if (favorites_only) ++n;
        return n;
    }
};

class AssetGridModel : public QAbstractListModel {
    Q_OBJECT

public:
    enum Roles {
        RoleAssetId = Qt::UserRole + 1,
        RoleIsCut,
        RoleIsFavorite,
    };

    explicit AssetGridModel(QObject* parent = nullptr);

    void setSnapshotAndQuery(
        std::shared_ptr<const IndexSnapshot> snapshot,
        bool all_assets_mode,
        FolderId current_folder_id,
        bool recursive_subfolders,
        const VirtualViewState& virtual_view,
        const FilterCriteria& filter);

    void setPendingCutPathsCaseFolded(std::unordered_set<std::wstring> cut_paths_cf);

    // Notify rows whose thumbnails/dimensions updated without resetting scroll or selection
    void notifyAssetsUpdated(const std::vector<AssetId>& asset_ids);

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex& index) const override;
    QStringList mimeTypes() const override;
    QMimeData* mimeData(const QModelIndexList& indexes) const override;

    const AssetEntry* assetAtRow(int row) const noexcept;
    const AssetEntry* assetById(AssetId id) const noexcept;
    bool isRowCut(int row) const;
    int rowForAssetId(AssetId id) const noexcept;

    std::vector<AssetEntry> visibleAssetsCopy() const;
    std::uint64_t visibleTotalBytes() const noexcept { return visible_total_bytes_; }
    std::size_t totalProjectAssets() const noexcept { return snapshot_ ? snapshot_->assets.size() : 0; }
    const std::shared_ptr<const IndexSnapshot>& snapshot() const noexcept { return snapshot_; }

    // Coalesces contiguous row ranges so 1,000+ item selection restoration completes in < 2 ms
    QItemSelection buildSelectionForAssetIds(const std::vector<AssetId>& ids) const;
    QItemSelection buildSelectionForPathsCaseFolded(const std::unordered_set<std::wstring>& paths_cf) const;

private:
    void rebuildVisibleList();

    std::shared_ptr<const IndexSnapshot> snapshot_;
    bool all_assets_mode_ = false;
    FolderId current_folder_id_ = kInvalidFolderId;
    bool recursive_subfolders_ = true;
    VirtualViewState virtual_view_;
    FilterCriteria filter_;

    std::vector<std::size_t> visible_indices_;
    std::unordered_map<AssetId, int> row_by_id_;
    std::unordered_set<std::wstring> cut_paths_cf_;
    std::uint64_t visible_total_bytes_ = 0;
};

}  // namespace iao::ui
