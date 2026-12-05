#include "ui/presentation_models.hpp"
#include "core/search_query.hpp"
#include "core/thumbnail_pipeline.hpp"
#include "platform/windows_platform.hpp"

#include <QUrl>

#include <algorithm>
#include <cstdlib>
#include <optional>

namespace iao::ui {

AssetGridModel::AssetGridModel(QObject* parent)
    : QAbstractListModel(parent) {}

void AssetGridModel::setSnapshotAndQuery(
    std::shared_ptr<const IndexSnapshot> snapshot,
    bool all_assets_mode,
    FolderId current_folder_id,
    bool recursive_subfolders,
    const VirtualViewState& virtual_view,
    const FilterCriteria& filter) {
    beginResetModel();
    snapshot_ = std::move(snapshot);
    all_assets_mode_ = all_assets_mode;
    current_folder_id_ = current_folder_id;
    recursive_subfolders_ = recursive_subfolders;
    virtual_view_ = virtual_view;
    filter_ = filter;
    rebuildVisibleList();
    endResetModel();
}

void AssetGridModel::setPendingCutPathsCaseFolded(std::unordered_set<std::wstring> cut_paths_cf) {
    cut_paths_cf_ = std::move(cut_paths_cf);
    if (!visible_indices_.empty()) {
        emit dataChanged(index(0, 0), index(static_cast<int>(visible_indices_.size()) - 1, 0), {RoleIsCut});
    }
}

void AssetGridModel::notifyAssetsUpdated(const std::vector<AssetId>& asset_ids) {
    if (asset_ids.empty() || visible_indices_.empty()) return;
    int min_row = static_cast<int>(visible_indices_.size());
    int max_row = -1;
    for (AssetId id : asset_ids) {
        const auto it = row_by_id_.find(id);
        if (it != row_by_id_.end()) {
            min_row = std::min(min_row, it->second);
            max_row = std::max(max_row, it->second);
        }
    }
    if (max_row >= min_row) {
        emit dataChanged(index(min_row, 0), index(max_row, 0));
    }
}

int AssetGridModel::rowCount(const QModelIndex& parent) const {
    if (parent.isValid()) return 0;
    return static_cast<int>(visible_indices_.size());
}

QVariant AssetGridModel::data(const QModelIndex& index, int role) const {
    const AssetEntry* a = assetAtRow(index.row());
    if (!a) return {};
    switch (role) {
        case Qt::DisplayRole:
            return QString::fromUtf8(a->name_utf8.data(), static_cast<qsizetype>(a->name_utf8.size()));
        case Qt::ToolTipRole:
            return QString::fromStdWString(a->path);
        case Qt::AccessibleTextRole: {
            // Screen readers announce name, type, size and favourite state for each card.
            QString t = QString::fromUtf8(a->name_utf8.data(), static_cast<qsizetype>(a->name_utf8.size()));
            t += QStringLiteral(", ") + QString::fromLatin1(imageFormatLabel(a->fmt.load()));
            if (a->width.load() && a->height.load()) t += QStringLiteral(", %1 by %2 pixels").arg(a->width.load()).arg(a->height.load());
            if (a->favorite) t += QStringLiteral(", favourite");
            if (!a->tags.empty()) t += QStringLiteral(", %1 tag(s)").arg(a->tags.size());
            return t;
        }
        case Qt::AccessibleDescriptionRole:
            return QString::fromStdWString(a->path);
        case RoleAssetId:
            return QVariant::fromValue<qulonglong>(a->id);
        case RoleIsCut:
            return isRowCut(index.row());
        case RoleIsFavorite:
            return a->favorite;
        default:
            return {};
    }
}

Qt::ItemFlags AssetGridModel::flags(const QModelIndex& index) const {
    if (!index.isValid()) {
        return Qt::NoItemFlags;
    }
    // Zero filesystem stat calls in flags(): eligibility is derived purely from indexed snapshot
    return Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled;
}

QStringList AssetGridModel::mimeTypes() const {
    return {QStringLiteral("text/uri-list")};
}

QMimeData* AssetGridModel::mimeData(const QModelIndexList& indexes) const {
    auto* mime = new QMimeData();
    QList<QUrl> urls;
    urls.reserve(indexes.size());
    std::unordered_set<int> seen_rows;
    for (const QModelIndex& idx : indexes) {
        if (!idx.isValid() || !seen_rows.insert(idx.row()).second) continue;
        if (const AssetEntry* a = assetAtRow(idx.row())) {
            urls.push_back(QUrl::fromLocalFile(QString::fromStdWString(a->path)));
        }
    }
    // Copy-only outbound drag contract: omit Preferred DropEffect = Move so Explorer never moves originals
    mime->setUrls(urls);
    return mime;
}

const AssetEntry* AssetGridModel::assetAtRow(int row) const noexcept {
    if (!snapshot_ || row < 0 || static_cast<std::size_t>(row) >= visible_indices_.size()) {
        return nullptr;
    }
    const std::size_t idx = visible_indices_[static_cast<std::size_t>(row)];
    return (idx < snapshot_->assets.size()) ? &snapshot_->assets[idx] : nullptr;
}

const AssetEntry* AssetGridModel::assetById(AssetId id) const noexcept {
    return snapshot_ ? snapshot_->findAsset(id) : nullptr;
}

bool AssetGridModel::isRowCut(int row) const {
    if (cut_paths_cf_.empty()) return false;
    const AssetEntry* a = assetAtRow(row);
    return a != nullptr && cut_paths_cf_.contains(a->path_cf);
}

int AssetGridModel::rowForAssetId(AssetId id) const noexcept {
    const auto it = row_by_id_.find(id);
    return (it != row_by_id_.end()) ? it->second : -1;
}

std::vector<AssetEntry> AssetGridModel::visibleAssetsCopy() const {
    std::vector<AssetEntry> out;
    if (!snapshot_) return out;
    out.reserve(visible_indices_.size());
    for (std::size_t idx : visible_indices_) {
        out.push_back(snapshot_->assets[idx]);
    }
    return out;
}

QItemSelection AssetGridModel::buildSelectionForAssetIds(const std::vector<AssetId>& ids) const {
    QItemSelection sel;
    if (ids.empty() || visible_indices_.empty()) return sel;

    std::vector<int> rows;
    rows.reserve(ids.size());
    for (AssetId id : ids) {
        const auto it = row_by_id_.find(id);
        if (it != row_by_id_.end()) {
            rows.push_back(it->second);
        }
    }
    if (rows.empty()) return sel;

    std::sort(rows.begin(), rows.end());
    rows.erase(std::unique(rows.begin(), rows.end()), rows.end());

    int range_start = rows[0];
    int range_end = rows[0];
    for (std::size_t i = 1; i < rows.size(); ++i) {
        if (rows[i] == range_end + 1) {
            range_end = rows[i];
        } else {
            sel.select(index(range_start, 0), index(range_end, 0));
            range_start = range_end = rows[i];
        }
    }
    sel.select(index(range_start, 0), index(range_end, 0));
    return sel;
}

QItemSelection AssetGridModel::buildSelectionForPathsCaseFolded(
    const std::unordered_set<std::wstring>& paths_cf) const {
    if (paths_cf.empty() || !snapshot_) return {};
    std::vector<AssetId> ids;
    ids.reserve(paths_cf.size());
    for (std::size_t row = 0; row < visible_indices_.size(); ++row) {
        const auto& a = snapshot_->assets[visible_indices_[row]];
        if (paths_cf.contains(a.path_cf)) {
            ids.push_back(a.id);
        }
    }
    return buildSelectionForAssetIds(ids);
}

void AssetGridModel::rebuildVisibleList() {
    visible_indices_.clear();
    row_by_id_.clear();
    visible_total_bytes_ = 0;

    if (!snapshot_ || snapshot_->assets.empty()) {
        return;
    }

    // 1. Folder scope set
    std::unordered_set<FolderId> allowed_folders;
    const bool use_folder_filter =
        !all_assets_mode_ &&
        virtual_view_.kind == VirtualViewKind::None &&
        current_folder_id_ != kInvalidFolderId;

    if (use_folder_filter) {
        snapshot_->collectDescendantFolderIds(current_folder_id_, recursive_subfolders_, allowed_folders);
    }

    // 2. Parse the search box once (plain words, #tags, and key:value filters — see SearchQuery).
    const SearchQuery search = SearchQuery::parse(filter_.query);
    std::vector<std::string> folder_cf_utf8;
    if (search.usesFolderPath()) {
        folder_cf_utf8.resize(snapshot_->folders.size());
        for (std::size_t i = 1; i < snapshot_->folders.size(); ++i) {
            folder_cf_utf8[i] = platform::wideToUtf8(snapshot_->folders[i].path_cf);
        }
    }

    ImageFormat target_fmt = ImageFormat::Unknown;
    const int kind_filter = filter_.fmt == "KIND_IMAGE" ? 1 : filter_.fmt == "KIND_MODEL" ? 2 : filter_.fmt == "KIND_AUDIO" ? 3
                          : filter_.fmt == "KIND_FONT" ? 4 : 0;
    if (filter_.fmt != "ALL" && !filter_.fmt.empty() && kind_filter == 0) {
        target_fmt = parseImageFormat(platform::utf8ToWide(filter_.fmt));
    }
    const std::string folded_filter_tag = platform::caseFoldUtf8(filter_.tag);
    const std::string folded_virtual_tag =
        (virtual_view_.kind == VirtualViewKind::Tag) ? platform::caseFoldUtf8(virtual_view_.id_or_tag) : std::string{};

    visible_indices_.reserve(snapshot_->assets.size());

    // "Find visually similar": distance of every fingerprinted asset to the reference asset.
    std::optional<std::uint64_t> similar_ref;
    std::vector<int> similar_distance;
    if (virtual_view_.kind == VirtualViewKind::Similar) {
        const AssetId ref_id = static_cast<AssetId>(std::strtoull(virtual_view_.id_or_tag.c_str(), nullptr, 10));
        if (const AssetEntry* ref = snapshot_->findAsset(ref_id); ref != nullptr && ref->has_dhash.load()) {
            similar_ref = ref->dhash.load();
            similar_distance.assign(snapshot_->assets.size(), 65);
        }
    }

    for (std::size_t i = 0; i < snapshot_->assets.size(); ++i) {
        const AssetEntry& a = snapshot_->assets[i];

        if (use_folder_filter && !allowed_folders.contains(a.folder_id)) {
            continue;
        }

        // Virtual view filter
        if (virtual_view_.kind == VirtualViewKind::Favorites && !a.favorite) {
            continue;
        }
        if (virtual_view_.kind == VirtualViewKind::Collection) {
            if (std::find(a.collection_ids.begin(), a.collection_ids.end(), virtual_view_.id_or_tag) ==
                a.collection_ids.end()) {
                continue;
            }
        }
        if (virtual_view_.kind == VirtualViewKind::Tag) {
            if (std::find(a.tags.begin(), a.tags.end(), folded_virtual_tag) == a.tags.end()) {
                continue;
            }
        }
        if (virtual_view_.kind == VirtualViewKind::PathSet) {
            if (!virtual_view_.paths_cf || !virtual_view_.paths_cf->contains(a.path_cf)) continue;
        }
        if (virtual_view_.kind == VirtualViewKind::Similar) {
            if (!similar_ref || !a.has_dhash.load()) continue;
            const int d = hammingDistance64(*similar_ref, a.dhash.load());
            if (d > kSimilarityMaxDistance) continue;
            similar_distance[i] = d;
        }

        // Favorites toggle
        if (filter_.favorites_only && !a.favorite) {
            continue;
        }

        // Format filter
        if (target_fmt == ImageFormat::GLB) {
            if (a.fmt != ImageFormat::GLB && a.fmt != ImageFormat::GLTF) continue;  // "GLB / glTF"
        } else if (target_fmt != ImageFormat::Unknown && a.fmt != target_fmt) {
            continue;
        }
        if (kind_filter == 1 && isNonImageFormat(a.fmt.load())) continue;
        if (kind_filter == 3 && !isAudioFormat(a.fmt.load())) continue;
        if (kind_filter == 4 && !isFontFormat(a.fmt.load())) continue;
        if (kind_filter == 2 && !isModelFormat(a.fmt.load())) continue;

        // Explicit tag dropdown filter
        if (!folded_filter_tag.empty()) {
            if (std::find(a.tags.begin(), a.tags.end(), folded_filter_tag) == a.tags.end()) {
                continue;
            }
        }

        // Dimension filter (evaluated on max(width, height); <= 0 excluded)
        if (filter_.dimension_filter != "ANY" && !filter_.dimension_filter.empty()) {
            const std::uint32_t mx = std::max(a.width.load(), a.height.load());
            if (mx == 0) continue;
            if (filter_.dimension_filter == "SMALL" && mx > 128) continue;
            if (filter_.dimension_filter == "MEDIUM" && (mx < 129 || mx > 512)) continue;
            if (filter_.dimension_filter == "LARGE" && (mx < 513 || mx > 1024)) continue;
            if (filter_.dimension_filter == "HD" && mx <= 1024) continue;
        }

        // Transparency filter
        if (filter_.transparency_filter == "ALPHA" && !a.has_alpha) continue;
        if (filter_.transparency_filter == "OPAQUE" && a.has_alpha) continue;

        // Aspect / Orientation filter
        if (filter_.orientation != "ANY" && !filter_.orientation.empty()) {
            if (a.width == 0 || a.height == 0) continue;
            if (filter_.orientation == "SQUARE" && a.width != a.height) continue;
            if (filter_.orientation == "LANDSCAPE" && a.width <= a.height) continue;
            if (filter_.orientation == "PORTRAIT" && a.height <= a.width) continue;
        }

        // Search query
        if (!search.empty()) {
            const std::string_view fpath =
                (a.folder_id < folder_cf_utf8.size()) ? std::string_view(folder_cf_utf8[a.folder_id]) : std::string_view{};
            if (!search.matches(a, fpath)) continue;
        }

        visible_indices_.push_back(i);
        visible_total_bytes_ += a.size_bytes;
    }

    // 3. Deterministic C++ sort.
    // Decoded fields (dimensions/format) can be refined concurrently by background probes, so they are
    // read exactly once into a local key table: a comparator must never observe a value change mid-sort.
    const auto& assets = snapshot_->assets;
    const std::string& sk = filter_.sort_key;
    std::vector<std::uint64_t> volatile_key;
    if (sk == "dim_desc" || sk == "fmt_asc") {
        volatile_key.assign(assets.size(), 0);
        for (std::size_t idx : visible_indices_) {
            const AssetEntry& a = assets[idx];
            volatile_key[idx] = (sk == "dim_desc")
                                    ? static_cast<std::uint64_t>(a.width.load()) * a.height.load()
                                    : static_cast<std::uint64_t>(a.fmt.load());
        }
    }
    std::sort(visible_indices_.begin(), visible_indices_.end(), [&](std::size_t ia, std::size_t ib) {
        const AssetEntry& a = assets[ia];
        const AssetEntry& b = assets[ib];
        if (!similar_distance.empty() && similar_distance[ia] != similar_distance[ib]) {
            return similar_distance[ia] < similar_distance[ib];  // closest matches first
        }
        // Names use a natural sort key so numbered sequences read in order: frame_2 < frame_10.
        if (sk == "name_desc") {
            if (a.natural_key != b.natural_key) return a.natural_key > b.natural_key;
            return a.path_cf > b.path_cf;
        }
        if (sk == "size_desc") {
            if (a.size_bytes != b.size_bytes) return a.size_bytes > b.size_bytes;
            return a.natural_key < b.natural_key;
        }
        if (sk == "size_asc") {
            if (a.size_bytes != b.size_bytes) return a.size_bytes < b.size_bytes;
            return a.natural_key < b.natural_key;
        }
        if (sk == "dim_desc") {
            const std::uint64_t area_a = volatile_key[ia];
            const std::uint64_t area_b = volatile_key[ib];
            if (area_a != area_b) return area_a > area_b;
            return a.natural_key < b.natural_key;
        }
        if (sk == "fmt_asc") {
            const std::uint64_t fa = volatile_key[ia];
            const std::uint64_t fb = volatile_key[ib];
            if (fa != fb) return fa < fb;
            return a.natural_key < b.natural_key;
        }
        // Default: name_asc
        if (a.natural_key != b.natural_key) return a.natural_key < b.natural_key;
        return a.path_cf < b.path_cf;
    });

    row_by_id_.reserve(visible_indices_.size());
    for (std::size_t r = 0; r < visible_indices_.size(); ++r) {
        row_by_id_[assets[visible_indices_[r]].id] = static_cast<int>(r);
    }
}

}  // namespace iao::ui
