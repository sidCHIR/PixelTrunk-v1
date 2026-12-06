#include "core/asset_index.hpp"
#include "platform/windows_platform.hpp"

#include <algorithm>
#include <unordered_map>

namespace iao {

std::string makeNaturalSortKey(std::string_view folded_utf8) {
    std::string key;
    key.reserve(folded_utf8.size() + 8);
    std::size_t i = 0;
    while (i < folded_utf8.size()) {
        const char c = folded_utf8[i];
        if (c >= '0' && c <= '9') {
            std::size_t j = i;
            while (j < folded_utf8.size() && folded_utf8[j] >= '0' && folded_utf8[j] <= '9') ++j;
            std::size_t k = i;
            while (k + 1 < j && folded_utf8[k] == '0') ++k;  // strip leading zeros, keep a single "0"
            const std::size_t len = std::min<std::size_t>(j - k, 255);
            key.push_back('0');
            key.push_back(static_cast<char>(len));
            key.append(folded_utf8.substr(k, len));
            i = j;
        } else {
            key.push_back(c);
            ++i;
        }
    }
    return key;
}

const FolderEntry* IndexSnapshot::findFolderByPath(std::wstring_view path) const {
    const std::wstring cf = platform::caseFold(platform::normalizeSeparators(path));
    const auto it = folder_by_path_cf.find(cf);
    return (it != folder_by_path_cf.end()) ? findFolder(it->second) : nullptr;
}

const AssetEntry* IndexSnapshot::findAsset(AssetId id) const noexcept {
    const auto it = asset_idx_by_id.find(id);
    return (it != asset_idx_by_id.end() && it->second < assets.size()) ? &assets[it->second] : nullptr;
}

const AssetEntry* IndexSnapshot::findAssetByPath(std::wstring_view path) const {
    const std::wstring cf = platform::caseFold(platform::normalizeSeparators(path));
    const auto it = asset_idx_by_path_cf.find(cf);
    return (it != asset_idx_by_path_cf.end() && it->second < assets.size()) ? &assets[it->second] : nullptr;
}

void IndexSnapshot::collectDescendantFolderIds(
    FolderId root_id,
    bool recursive,
    std::unordered_set<FolderId>& out) const {
    const FolderEntry* root = findFolder(root_id);
    if (root == nullptr) return;
    out.insert(root_id);
    if (!recursive) return;
    std::vector<FolderId> stack = root->children;
    while (!stack.empty()) {
        const FolderId fid = stack.back();
        stack.pop_back();
        if (!out.insert(fid).second) continue;
        if (const FolderEntry* node = findFolder(fid)) {
            stack.insert(stack.end(), node->children.begin(), node->children.end());
        }
    }
}

std::vector<FolderId> IndexSnapshot::breadcrumbChain(FolderId folder_id) const {
    std::vector<FolderId> chain;
    FolderId cur = folder_id;
    std::size_t guard = 0;
    while (cur != kInvalidFolderId && guard++ < 256) {
        const FolderEntry* node = findFolder(cur);
        if (node == nullptr) break;
        chain.push_back(cur);
        cur = node->parent_id;
    }
    std::reverse(chain.begin(), chain.end());
    return chain;
}

AssetIndex::AssetIndex() {
    auto empty = std::make_shared<IndexSnapshot>();
    empty->folders.push_back(FolderEntry{});  // Slot 0 reserved as invalid
    current_ = std::move(empty);
}

std::shared_ptr<const IndexSnapshot> AssetIndex::snapshot() const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    return current_;
}

void AssetIndex::clear() {
    auto empty = std::make_shared<IndexSnapshot>();
    empty->generation = next_generation_.fetch_add(1, std::memory_order_relaxed);
    empty->folders.push_back(FolderEntry{});
    std::unique_lock<std::shared_mutex> lock(mutex_);
    current_ = std::move(empty);
}

void AssetIndex::recomputeCountsAndIndexes(IndexSnapshot& snap) {
    snap.asset_idx_by_id.clear();
    snap.asset_idx_by_path_cf.clear();
    snap.asset_idx_by_id.reserve(snap.assets.size());
    snap.asset_idx_by_path_cf.reserve(snap.assets.size());

    for (auto& f : snap.folders) {
        f.direct_asset_count = 0;
        f.recursive_asset_count = 0;
    }

    std::unordered_map<std::string, int> tag_hist;
    for (std::size_t i = 0; i < snap.assets.size(); ++i) {
        const auto& a = snap.assets[i];
        snap.asset_idx_by_id[a.id] = i;
        snap.asset_idx_by_path_cf[a.path_cf] = i;
        if (a.folder_id > 0 && a.folder_id < snap.folders.size()) {
            ++snap.folders[a.folder_id].direct_asset_count;
        }
        for (const auto& t : a.tags) {
            ++tag_hist[t];
        }
    }

    // O(F) bottom-up recursive count accumulation using BFS topological order
    std::vector<FolderId> order;
    order.reserve(snap.folders.size());
    for (std::size_t i = 1; i < snap.folders.size(); ++i) {
        if (snap.folders[i].parent_id == kInvalidFolderId) {
            order.push_back(static_cast<FolderId>(i));
        }
    }
    for (std::size_t idx = 0; idx < order.size(); ++idx) {
        const FolderId fid = order[idx];
        for (FolderId child_id : snap.folders[fid].children) {
            if (child_id > 0 && child_id < snap.folders.size()) {
                order.push_back(child_id);
            }
        }
    }
    for (std::size_t i = 1; i < snap.folders.size(); ++i) {
        snap.folders[i].recursive_asset_count = snap.folders[i].direct_asset_count;
    }
    for (auto it = order.rbegin(); it != order.rend(); ++it) {
        const FolderId fid = *it;
        const FolderId pid = snap.folders[fid].parent_id;
        if (pid > 0 && pid < snap.folders.size()) {
            snap.folders[pid].recursive_asset_count += snap.folders[fid].recursive_asset_count;
        }
    }

    snap.tag_counts.assign(tag_hist.begin(), tag_hist.end());
    std::sort(snap.tag_counts.begin(), snap.tag_counts.end(), [](const auto& a, const auto& b) {
        if (a.second != b.second) return a.second > b.second;
        return a.first < b.first;
    });
}

std::shared_ptr<const IndexSnapshot> AssetIndex::rebuildFromScan(
    std::string project_id,
    std::string project_name,
    const std::vector<ScannedFolderRaw>& raw_folders,
    const std::vector<ScannedAssetRaw>& raw_assets,
    const std::vector<HiddenItemRecord>& hidden_items,
    const std::unordered_map<std::wstring, AssetMetadataBundle>& metadata_map,
    std::vector<CollectionItem> collections,
    std::vector<SavedSearchItem> saved_searches) {
    auto prev = snapshot();

    std::unordered_set<std::wstring> hidden_files_cf;
    std::vector<std::wstring> hidden_dirs;
    for (const auto& h : hidden_items) {
        if (h.is_dir) {
            hidden_dirs.push_back(platform::normalizeSeparators(h.path));
        } else {
            hidden_files_cf.insert(h.path_cf);
        }
    }
    auto isHiddenSourceDir = [&](std::wstring_view p) -> bool {
        for (const auto& hd : hidden_dirs) {
            if (platform::isSubpathOrEqual(p, hd)) return true;
        }
        return false;
    };

    auto next = std::make_shared<IndexSnapshot>();
    next->generation = next_generation_.fetch_add(1, std::memory_order_relaxed);
    next->project_id = std::move(project_id);
    next->project_name = std::move(project_name);
    next->collections = std::move(collections);
    next->saved_searches = std::move(saved_searches);
    next->folders.push_back(FolderEntry{});  // Index 0 dummy

    // 1. Insert folders (excluding hidden non-root Source folders)
    for (const auto& rf : raw_folders) {
        const std::wstring norm = platform::normalizeSeparators(rf.path);
        if (rf.scope == ScopeKind::Source && !rf.is_root && isHiddenSourceDir(norm)) {
            continue;
        }
        const std::wstring cf = platform::caseFold(norm);
        if (next->folder_by_path_cf.contains(cf)) {
            continue;
        }
        const FolderId fid = static_cast<FolderId>(next->folders.size());
        FolderEntry fe;
        fe.id = fid;
        fe.scope = rf.scope;
        fe.is_root = rf.is_root;
        fe.available = rf.available;
        fe.path = norm;
        fe.path_cf = cf;
        fe.name = rf.name.empty() ? norm : rf.name;
        next->folders.push_back(std::move(fe));
        next->folder_by_path_cf[cf] = fid;

        if (rf.is_root) {
            if (rf.scope == ScopeKind::Workspace) {
                next->workspace_root_id = fid;
            } else {
                next->source_root_ids.push_back(fid);
                if (!rf.available) {
                    next->unavailable_sources.push_back(norm);
                }
            }
        }
    }

    // Wire folder parent/child links and sort sibling folders case-insensitively
    for (std::size_t i = 1; i < next->folders.size(); ++i) {
        auto& fe = next->folders[i];
        if (fe.is_root) continue;
        const std::size_t sep = fe.path.find_last_of(platform::kSep);
        if (sep != std::wstring::npos) {
            std::wstring parent_p = fe.path.substr(0, sep);
            if (parent_p.size() == 2 && parent_p[1] == L':') parent_p.push_back(platform::kSep);
            const auto pit = next->folder_by_path_cf.find(platform::caseFold(parent_p));
            if (pit != next->folder_by_path_cf.end()) {
                fe.parent_id = pit->second;
                next->folders[pit->second].children.push_back(fe.id);
            }
        }
    }
    for (std::size_t i = 1; i < next->folders.size(); ++i) {
        auto& ch = next->folders[i].children;
        std::sort(ch.begin(), ch.end(), [&](FolderId a, FolderId b) {
            return platform::caseFold(next->folders[a].name) < platform::caseFold(next->folders[b].name);
        });
    }

    // 2. Insert assets (preserving stable AssetId and cached dimensions when unchanged!)
    next->assets.reserve(raw_assets.size());
    for (const auto& ra : raw_assets) {
        const std::wstring norm = platform::normalizeSeparators(ra.path);
        const std::wstring cf = platform::caseFold(norm);
        if (ra.scope == ScopeKind::Source && (hidden_files_cf.contains(cf) || isHiddenSourceDir(norm))) {
            continue;
        }
        const std::wstring folder_cf = platform::caseFold(platform::normalizeSeparators(ra.folder_path));
        const auto fit = next->folder_by_path_cf.find(folder_cf);
        if (fit == next->folder_by_path_cf.end()) {
            continue;
        }

        AssetEntry ae;
        ae.folder_id = fit->second;
        ae.scope = ra.scope;
        ae.fmt = ra.fmt;
        ae.size_bytes = ra.size_bytes;
        ae.mtime_100ns = ra.mtime_100ns;
        ae.width = ra.width;
        ae.height = ra.height;
        ae.has_alpha = ra.has_alpha;
        ae.header_probed = ra.header_probed;
        ae.identity = ra.identity;
        ae.online_only = ra.online_only;
        ae.decode_failed = ra.decode_failed;
        ae.has_dhash = ra.has_dhash;
        ae.dhash = ra.dhash;
        ae.has_color = ra.has_color;
        ae.dominant_rgb = ra.dominant_rgb;
        ae.path = norm;
        ae.path_cf = cf;
        ae.name = ra.name;
        ae.name_utf8 = platform::wideToUtf8(ra.name);
        ae.name_folded_utf8 = platform::wideToUtf8(platform::caseFold(ra.name));
        ae.natural_key = makeNaturalSortKey(ae.name_folded_utf8);

        // Reuse stable AssetId & decoded header metadata from previous snapshot if unchanged
        if (prev && prev->project_id == next->project_id) {
            if (const AssetEntry* old = prev->findAssetByPath(norm)) {
                ae.id = old->id;
                if (old->size_bytes == ae.size_bytes && old->mtime_100ns == ae.mtime_100ns) {
                    if (!ae.header_probed && old->header_probed) {
                        ae.width = old->width;
                        ae.height = old->height;
                        ae.has_alpha = old->has_alpha;
                        ae.fmt = old->fmt;
                        ae.header_probed = true;
                    }
                    // A file that failed to decode keeps that state until its bytes change.
                    ae.decode_failed = old->decode_failed.load() || ae.decode_failed.load();
                    if (!ae.has_dhash && old->has_dhash) {
                        ae.dhash = old->dhash;
                        ae.has_dhash = true;
                    }
                    if (!ae.has_color && old->has_color) {
                        ae.dominant_rgb = old->dominant_rgb;
                        ae.has_color = true;
                    }
                    if (!ae.identity.valid && old->identity.valid) {
                        ae.identity = old->identity;
                    }
                }
            }
        }
        if (ae.id == kInvalidAssetId) {
            ae.id = next_asset_id_.fetch_add(1, std::memory_order_relaxed);
        }

        if (const auto mit = metadata_map.find(cf); mit != metadata_map.end()) {
            ae.favorite = mit->second.favorite;
            ae.tags = mit->second.tags;
            ae.collection_ids = mit->second.collection_ids;
            ae.note = mit->second.note;
            ae.note_folded = platform::caseFoldUtf8(ae.note);
        }

        next->assets.push_back(std::move(ae));
    }

    recomputeCountsAndIndexes(*next);

    {
        std::unique_lock<std::shared_mutex> lock(mutex_);
        current_ = next;
    }
    return next;
}

std::shared_ptr<const IndexSnapshot> AssetIndex::updateMetadataOnly(
    const std::unordered_map<std::wstring, AssetMetadataBundle>& metadata_map,
    std::vector<CollectionItem> collections,
    std::vector<SavedSearchItem> saved_searches) {
    std::unique_lock<std::shared_mutex> lock(mutex_);
    auto next = std::make_shared<IndexSnapshot>(*current_);
    next->generation = next_generation_.fetch_add(1, std::memory_order_relaxed);
    next->collections = std::move(collections);
    next->saved_searches = std::move(saved_searches);

    for (auto& ae : next->assets) {
        if (const auto mit = metadata_map.find(ae.path_cf); mit != metadata_map.end()) {
            ae.favorite = mit->second.favorite;
            ae.tags = mit->second.tags;
            ae.collection_ids = mit->second.collection_ids;
            ae.note = mit->second.note;
            ae.note_folded = platform::caseFoldUtf8(ae.note);
        } else {
            ae.favorite = false;
            ae.note.clear();
            ae.note_folded.clear();
            ae.tags.clear();
            ae.collection_ids.clear();
        }
    }
    recomputeCountsAndIndexes(*next);
    current_ = next;
    return next;
}

std::vector<AssetId> AssetIndex::applyDecodedMetadataPatches(const std::vector<DecodedMetaPatch>& patches) {
    std::vector<AssetId> updated;
    if (patches.empty()) return updated;

    // Readers hold the shared lock only to copy the shared_ptr; in-place refinement uses relaxed atomics.
    std::shared_ptr<const IndexSnapshot> cur;
    {
        std::shared_lock<std::shared_mutex> lock(mutex_);
        cur = current_;
    }
    if (!cur) return updated;

    std::vector<std::pair<std::size_t, FileIdentity>> identity_updates;
    for (const auto& p : patches) {
        std::size_t idx = cur->assets.size();
        if (p.asset_id != kInvalidAssetId) {
            if (auto it = cur->asset_idx_by_id.find(p.asset_id); it != cur->asset_idx_by_id.end()) {
                idx = it->second;
            }
        }
        if (idx >= cur->assets.size() && !p.path_cf.empty()) {
            if (auto it = cur->asset_idx_by_path_cf.find(p.path_cf); it != cur->asset_idx_by_path_cf.end()) {
                idx = it->second;
            }
        }
        if (idx >= cur->assets.size()) continue;

        const AssetEntry& ae = cur->assets[idx];
        // Ignore results decoded for an older version of the file (it changed while the job was queued).
        if (p.identity.valid && ae.identity.valid && !p.identity.sameObject(ae.identity)) continue;

        if (!p.decode_failed) {
            if (p.fmt != ImageFormat::Unknown) ae.fmt.store(p.fmt);
            ae.has_alpha.store(p.has_alpha);
            if (p.height > 0) ae.height.store(p.height);
            if (p.width > 0) ae.width.store(p.width);
            if (p.has_dhash) {
                ae.dhash.store(p.dhash);
                ae.has_dhash.store(true);
            }
            if (p.has_color) {
                ae.dominant_rgb.store(p.dominant_rgb);
                ae.has_color.store(true);
            }
        }
        ae.decode_failed.store(p.decode_failed);
        ae.header_probed.store(true);
        if (p.identity.valid && !ae.identity.valid) {
            identity_updates.emplace_back(idx, p.identity);
        }
        updated.push_back(ae.id);
    }

    if (!identity_updates.empty()) {
        // Identity feeds cache keys and undo verification: publish it through a new snapshot generation.
        std::unique_lock<std::shared_mutex> lock(mutex_);
        if (current_ == cur) {
            auto next = std::make_shared<IndexSnapshot>(*current_);
            for (const auto& [idx, id] : identity_updates) {
                if (idx < next->assets.size()) next->assets[idx].identity = id;
            }
            next->generation = next_generation_.fetch_add(1, std::memory_order_relaxed);
            current_ = std::move(next);
        }
    }
    return updated;
}

std::vector<AssetId> AssetIndex::applyHeaderPatches(const std::vector<HeaderPatch>& patches) {
    std::vector<AssetId> updated;
    if (patches.empty()) return updated;
    std::shared_ptr<const IndexSnapshot> cur;
    {
        std::shared_lock<std::shared_mutex> lock(mutex_);
        cur = current_;
    }
    if (!cur) return updated;
    updated.reserve(patches.size());
    for (const auto& p : patches) {
        const AssetEntry* ae = cur->findAsset(p.asset_id);
        if (ae == nullptr) continue;
        if (ae->size_bytes != p.expected_size || ae->mtime_100ns != p.expected_mtime_100ns) continue;  // stale
        if (p.ok) {
            if (p.fmt != ImageFormat::Unknown) ae->fmt.store(p.fmt);
            ae->has_alpha.store(p.has_alpha);
            ae->height.store(p.height);
            ae->width.store(p.width);
        }
        if (p.decode_failed) ae->decode_failed.store(true);
        if (p.has_dhash) {
            ae->dhash.store(p.dhash);
            ae->has_dhash.store(true);
        }
        if (p.has_color) {
            ae->dominant_rgb.store(p.dominant_rgb);
            ae->has_color.store(true);
        }
        ae->header_probed.store(true);
        updated.push_back(ae->id);
    }
    return updated;
}

}  // namespace iao
