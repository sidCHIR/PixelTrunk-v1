#include "core/incremental_scan.hpp"
#include "platform/windows_platform.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "platform/win32_compat.hpp"

#include <algorithm>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace iao {

namespace {

struct RootInfo {
    std::wstring path;
    std::wstring path_cf;
    ScopeKind scope = ScopeKind::Workspace;
};

std::wstring parentOf(const std::wstring& p) {
    const auto sep = p.find_last_of(platform::kSep);
    if (sep == std::wstring::npos) return {};
    std::wstring parent = p.substr(0, sep);
    if (parent.size() == 2 && parent[1] == L':') parent.push_back(platform::kSep);
    return parent;
}

std::wstring leafOf(const std::wstring& p) {
    const auto sep = p.find_last_of(platform::kSep);
    return sep == std::wstring::npos ? p : p.substr(sep + 1);
}

// Depth of `dir_cf` below `root_cf` (both case-folded, normalized).
int depthBelow(const std::wstring& dir_cf, const std::wstring& root_cf) {
    if (dir_cf.size() <= root_cf.size()) return 0;
    return static_cast<int>(std::count(dir_cf.begin() + static_cast<std::ptrdiff_t>(root_cf.size()), dir_cf.end(), platform::kSep));
}

bool isUnder(const std::wstring& candidate_cf, const std::wstring& dir_cf) {
    // strict descendant
    return candidate_cf.size() > dir_cf.size() && candidate_cf.compare(0, dir_cf.size(), dir_cf) == 0 &&
           (dir_cf.back() == platform::kSep || candidate_cf[dir_cf.size()] == platform::kSep);
}

}  // namespace

void IncrementalScanner::snapshotToRaw(
    const IndexSnapshot& snapshot,
    std::vector<ScannedFolderRaw>& out_folders,
    std::vector<ScannedAssetRaw>& out_assets) {
    out_folders.reserve(out_folders.size() + snapshot.folders.size());
    for (std::size_t i = 1; i < snapshot.folders.size(); ++i) {
        const FolderEntry& f = snapshot.folders[i];
        ScannedFolderRaw r;
        r.path = f.path;
        if (const FolderEntry* parent = snapshot.findFolder(f.parent_id)) r.parent_path = parent->path;
        r.name = f.name;
        r.scope = f.scope;
        r.is_root = f.is_root;
        r.available = f.available;
        out_folders.push_back(std::move(r));
    }
    out_assets.reserve(out_assets.size() + snapshot.assets.size());
    for (const AssetEntry& a : snapshot.assets) {
        ScannedAssetRaw r;
        r.path = a.path;
        if (const FolderEntry* f = snapshot.findFolder(a.folder_id)) r.folder_path = f->path;
        r.name = a.name;
        r.scope = a.scope;
        r.fmt = a.fmt;
        r.size_bytes = a.size_bytes;
        r.mtime_100ns = a.mtime_100ns;
        r.width = a.width;
        r.height = a.height;
        r.has_alpha = a.has_alpha;
        r.header_probed = a.header_probed;
        r.online_only = a.online_only;
        r.decode_failed = a.decode_failed;
        r.has_dhash = a.has_dhash;
        r.dhash = a.dhash;
        r.has_color = a.has_color;
        r.dominant_rgb = a.dominant_rgb;
        r.identity = a.identity;
        out_assets.push_back(std::move(r));
    }
}

std::optional<IncrementalScanResult> IncrementalScanner::reconcile(
    const IndexSnapshot& previous,
    const std::vector<std::wstring>& changed_paths,
    const std::atomic<bool>* cancel_flag) {
    if (changed_paths.empty() || changed_paths.size() > kMaxChangedPaths || previous.project_id.empty()) {
        return std::nullopt;
    }

    // 1. Roots of the previous snapshot. Any unavailable root -> full scan (availability may have changed).
    std::vector<RootInfo> roots;
    auto addRoot = [&](FolderId id) -> bool {
        const FolderEntry* f = previous.findFolder(id);
        if (f == nullptr || !f->available) return false;
        roots.push_back({f->path, f->path_cf, f->scope});
        return true;
    };
    if (!addRoot(previous.workspace_root_id)) return std::nullopt;
    for (FolderId sid : previous.source_root_ids) {
        if (!addRoot(sid)) return std::nullopt;
    }

    auto rootFor = [&](const std::wstring& path_cf) -> const RootInfo* {
        const RootInfo* best = nullptr;
        for (const auto& r : roots) {
            if (path_cf == r.path_cf || isUnder(path_cf, r.path_cf)) {
                if (best == nullptr || r.path_cf.size() > best->path_cf.size()) best = &r;
            }
        }
        return best;
    };

    // 2. Classify changes: the parent of every changed entry is re-listed (adds, removals, renames);
    //    a changed entry that is an existing directory gets its whole subtree re-walked.
    std::map<std::wstring, std::pair<std::wstring, const RootInfo*>> shallow;  // cf -> (path, root)
    std::map<std::wstring, std::pair<std::wstring, const RootInfo*>> deep;
    for (const auto& raw : changed_paths) {
        const std::wstring p = platform::normalizeSeparators(raw);
        const std::wstring p_cf = platform::caseFold(p);
        const RootInfo* root = rootFor(p_cf);
        if (root == nullptr) continue;            // outside the project
        if (p_cf == root->path_cf) return std::nullopt;  // the root itself changed
        const std::wstring parent = parentOf(p);
        shallow.emplace(platform::caseFold(parent), std::make_pair(parent, root));
        const DWORD attrs = GetFileAttributesW(platform::toExtendedPath(p).c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
            !platform::pathIsLinkReparse(p, attrs) && !DirectoryScanner::isExcludedInfrastructureDir(leafOf(p))) {
            deep.emplace(p_cf, std::make_pair(p, root));
        }
    }
    if (shallow.empty() && deep.empty()) {
        // Nothing inside the project changed (e.g. only ignored temp files): reuse everything.
        IncrementalScanResult same;
        snapshotToRaw(previous, same.folders, same.assets);
        return same;
    }

    // Collapse nested work: a deep dir inside another deep dir, or a shallow dir inside a deep dir, is covered.
    auto coveredByDeep = [&](const std::wstring& cf, bool strict) {
        for (const auto& [dcf, _] : deep) {
            if ((strict ? false : cf == dcf) || isUnder(cf, dcf)) return true;
        }
        return false;
    };
    for (auto it = deep.begin(); it != deep.end();) {
        it = coveredByDeep(it->first, true) ? deep.erase(it) : std::next(it);
    }
    for (auto it = shallow.begin(); it != shallow.end();) {
        it = coveredByDeep(it->first, false) ? shallow.erase(it) : std::next(it);
    }

    // 3. Start from the previous snapshot.
    IncrementalScanResult out;
    std::vector<ScannedFolderRaw> folders;
    std::vector<ScannedAssetRaw> assets;
    snapshotToRaw(previous, folders, assets);

    std::unordered_set<std::wstring> drop_subtrees_cf;    // remove these folders and everything under them
    std::unordered_set<std::wstring> drop_direct_assets_cf;  // remove assets directly in these folders
    std::vector<ScannedFolderRaw> add_folders;
    std::vector<ScannedAssetRaw> add_assets;
    std::unordered_set<std::wstring> known_folders_cf;
    std::unordered_map<std::wstring, std::vector<std::wstring>> children_by_parent_cf;
    for (const auto& f : folders) {
        std::wstring fcf = platform::caseFold(f.path);
        if (!f.is_root) children_by_parent_cf[platform::caseFold(f.parent_path)].push_back(fcf);
        known_folders_cf.insert(std::move(fcf));
    }

    // Deep dirs: replace the whole subtree.
    for (const auto& [dcf, entry] : deep) {
        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) return std::nullopt;
        const auto& [dpath, root] = entry;
        const int depth = depthBelow(dcf, root->path_cf);
        if (depth > DirectoryScanner::kMaxDirectoryDepth) continue;
        drop_subtrees_cf.insert(dcf);
        drop_direct_assets_cf.insert(dcf);
        ScannedFolderRaw self;
        self.path = dpath;
        self.parent_path = parentOf(dpath);
        self.name = leafOf(dpath);
        self.scope = root->scope;
        add_folders.push_back(std::move(self));
        DirectoryScanner::walkSubtree(dpath, root->scope, depth, add_folders, add_assets, false, cancel_flag,
                                      &out.diagnostics);
        ++out.directories_listed;
    }

    // Shallow dirs: re-list direct children; new child dirs are walked, vanished ones dropped.
    for (const auto& [scf, entry] : shallow) {
        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) return std::nullopt;
        const auto& [spath, root] = entry;
        if (!known_folders_cf.contains(scf)) {
            // The parent itself is new (its own creation event also arrived): find the nearest known
            // ancestor and walk from its child so the whole new branch is captured.
            std::wstring cur = spath;
            std::wstring cur_cf = scf;
            while (!cur.empty() && !known_folders_cf.contains(platform::caseFold(parentOf(cur)))) {
                cur = parentOf(cur);
                if (cur.size() <= root->path.size()) break;
            }
            cur_cf = platform::caseFold(cur);
            if (cur_cf == root->path_cf || !isUnder(cur_cf, root->path_cf)) return std::nullopt;
            const DWORD attrs = GetFileAttributesW(platform::toExtendedPath(cur).c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES) continue;  // created and deleted again
            if (drop_subtrees_cf.contains(cur_cf)) continue;
            drop_subtrees_cf.insert(cur_cf);
            drop_direct_assets_cf.insert(cur_cf);
            ScannedFolderRaw self;
            self.path = cur;
            self.parent_path = parentOf(cur);
            self.name = leafOf(cur);
            self.scope = root->scope;
            add_folders.push_back(std::move(self));
            DirectoryScanner::walkSubtree(cur, root->scope, depthBelow(cur_cf, root->path_cf), add_folders, add_assets,
                                          false, cancel_flag, &out.diagnostics);
            ++out.directories_listed;
            continue;
        }
        const DWORD attrs = GetFileAttributesW(platform::toExtendedPath(spath).c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) {
            // The folder disappeared; its parent's listing (also queued, or a later event) drops it.
            drop_subtrees_cf.insert(scf);
            drop_direct_assets_cf.insert(scf);
            continue;
        }
        const int depth = depthBelow(scf, root->path_cf);
        std::vector<ScannedFolderRaw> child_dirs;
        std::vector<ScannedAssetRaw> direct_assets;
        if (!DirectoryScanner::listDirectory(spath, root->scope, depth, child_dirs, direct_assets, &out.diagnostics)) {
            return std::nullopt;  // could not list a changed folder: let the full scan report it properly
        }
        ++out.directories_listed;
        drop_direct_assets_cf.insert(scf);
        add_assets.insert(add_assets.end(), std::make_move_iterator(direct_assets.begin()),
                          std::make_move_iterator(direct_assets.end()));

        std::unordered_set<std::wstring> now_children_cf;
        for (auto& cd : child_dirs) {
            const std::wstring ccf = platform::caseFold(cd.path);
            now_children_cf.insert(ccf);
            if (!known_folders_cf.contains(ccf) && !deep.contains(ccf)) {
                const std::wstring cpath = cd.path;
                add_folders.push_back(std::move(cd));
                DirectoryScanner::walkSubtree(cpath, root->scope, depth + 1, add_folders, add_assets, false,
                                              cancel_flag, &out.diagnostics);
                ++out.directories_listed;
            }
        }
        // Previously known children that no longer exist are dropped with their subtree.
        if (const auto it = children_by_parent_cf.find(scf); it != children_by_parent_cf.end()) {
            for (const auto& fcf : it->second) {
                if (!now_children_cf.contains(fcf)) {
                    drop_subtrees_cf.insert(fcf);
                    drop_direct_assets_cf.insert(fcf);
                }
            }
        }
    }

    // 4. Apply removals, then additions.
    auto droppedFolder = [&](const std::wstring& path_cf) {
        if (drop_subtrees_cf.empty()) return false;
        if (drop_subtrees_cf.contains(path_cf)) return true;
        for (const auto& d : drop_subtrees_cf) {
            if (isUnder(path_cf, d)) return true;
        }
        return false;
    };
    for (auto& f : folders) {
        if (!f.is_root && droppedFolder(platform::caseFold(f.path))) continue;
        out.folders.push_back(std::move(f));
    }
    for (auto& a : assets) {
        const std::wstring folder_cf = platform::caseFold(a.folder_path);
        if (drop_direct_assets_cf.contains(folder_cf) || droppedFolder(folder_cf)) continue;
        out.assets.push_back(std::move(a));
    }
    out.folders.insert(out.folders.end(), std::make_move_iterator(add_folders.begin()),
                       std::make_move_iterator(add_folders.end()));
    out.assets.insert(out.assets.end(), std::make_move_iterator(add_assets.begin()),
                      std::make_move_iterator(add_assets.end()));

    // Freshly listed assets inherit decoded metadata from the previous snapshot when the file is unchanged
    // (rebuildFromScan does that by path + size + mtime), so nothing is re-probed or re-decoded needlessly.
    return out;
}

}  // namespace iao
