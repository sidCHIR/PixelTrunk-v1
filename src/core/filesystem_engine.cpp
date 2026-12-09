#include <cctype>
#include "core/filesystem_engine.hpp"
#include "core/directory_scanner.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "platform/win32_compat.hpp"

#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace iao {

// ---------------------------------------------------------------------------
// ProjectRootsContext
// ---------------------------------------------------------------------------
ItemScopeClass ProjectRootsContext::classifyExisting(
    std::wstring_view raw_path,
    std::wstring* canonical_out,
    std::wstring* owning_root_out,
    std::string* error_out) const {
    auto canon = platform::canonicalPath(raw_path, true, error_out);
    if (!canon.has_value()) {
        return ItemScopeClass::Unowned;
    }
    if (canonical_out) *canonical_out = *canon;

    if (!workspace_root.empty()) {
        if (platform::equalsOrdinalIgnoreCase(*canon, workspace_root)) {
            if (owning_root_out) *owning_root_out = workspace_root;
            return ItemScopeClass::WorkspaceRoot;
        }
        if (platform::isStrictSubpath(*canon, workspace_root)) {
            if (owning_root_out) *owning_root_out = workspace_root;
            return ItemScopeClass::WorkspaceFileOrSub;
        }
    }
    for (const auto& sroot : source_roots) {
        if (platform::equalsOrdinalIgnoreCase(*canon, sroot)) {
            if (owning_root_out) *owning_root_out = sroot;
            return ItemScopeClass::SourceRoot;
        }
        if (platform::isStrictSubpath(*canon, sroot)) {
            if (owning_root_out) *owning_root_out = sroot;
            return ItemScopeClass::SourceFileOrSub;
        }
    }
    if (error_out) {
        *error_out = "Path does not belong to the active project's Workspace or registered Sources: " +
                     platform::wideToUtf8(*canon);
    }
    return ItemScopeClass::Unowned;
}

ItemScopeClass ProjectRootsContext::classifyTargetDestinationDir(
    std::wstring_view raw_dir,
    std::wstring* canonical_dir_out,
    std::wstring* owning_root_out,
    std::string* error_out) const {
    const auto cls = classifyExisting(raw_dir, canonical_dir_out, owning_root_out, error_out);
    if (cls == ItemScopeClass::Unowned) return cls;
    const std::wstring target = canonical_dir_out ? *canonical_dir_out : platform::normalizeSeparators(raw_dir);
    const DWORD attrs = GetFileAttributesW(platform::toExtendedPath(target).c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        if (error_out) *error_out = "Destination is not an existing directory: " + platform::wideToUtf8(target);
        return ItemScopeClass::Unowned;
    }
    return cls;
}

// ---------------------------------------------------------------------------
// FolderTreeSnapshot JSON Serialization
// ---------------------------------------------------------------------------
std::string FolderTreeSnapshot::toJson() const {
    QJsonObject obj;
    for (const auto& [rel, fid] : entries) {
        QJsonObject eo;
        eo.insert(QStringLiteral("dir"), fid.is_directory);
        eo.insert(QStringLiteral("vol"), static_cast<qint64>(fid.volume_serial));
        eo.insert(QStringLiteral("lo"), static_cast<qint64>(fid.file_id_low));
        eo.insert(QStringLiteral("hi"), static_cast<qint64>(fid.file_id_high));
        eo.insert(QStringLiteral("sz"), static_cast<qint64>(fid.size_bytes));
        eo.insert(QStringLiteral("mt"), static_cast<qint64>(fid.mtime_100ns));
        obj.insert(QString::fromStdWString(rel), eo);
    }
    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    return std::string(bytes.constData(), static_cast<std::size_t>(bytes.size()));
}

std::optional<FolderTreeSnapshot> FolderTreeSnapshot::fromJson(std::string_view json_utf8) {
    QJsonParseError perr{};
    const QJsonDocument doc = QJsonDocument::fromJson(
        QByteArray(json_utf8.data(), static_cast<qsizetype>(json_utf8.size())), &perr);
    if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
        return std::nullopt;
    }
    FolderTreeSnapshot snap;
    const QJsonObject obj = doc.object();
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        if (!it.value().isObject()) continue;
        const QJsonObject eo = it.value().toObject();
        FileIdentity fid{};
        fid.is_directory = eo.value(QStringLiteral("dir")).toBool(false);
        fid.volume_serial = static_cast<std::uint64_t>(eo.value(QStringLiteral("vol")).toInteger());
        fid.file_id_low = static_cast<std::uint64_t>(eo.value(QStringLiteral("lo")).toInteger());
        fid.file_id_high = static_cast<std::uint64_t>(eo.value(QStringLiteral("hi")).toInteger());
        fid.size_bytes = static_cast<std::uint64_t>(eo.value(QStringLiteral("sz")).toInteger());
        fid.mtime_100ns = eo.value(QStringLiteral("mt")).toInteger();
        fid.valid = true;
        const std::wstring rel = it.key().toStdWString();
        if (!fid.is_directory && rel != L".") {
            snap.relative_files.push_back(rel);
        }
        snap.entries.emplace(rel, fid);
    }
    std::sort(snap.relative_files.begin(), snap.relative_files.end());
    return snap;
}

// ---------------------------------------------------------------------------
// PendingCutManager (Zero File-Content Reads on Ctrl+X!)
// ---------------------------------------------------------------------------
void PendingCutManager::clear() noexcept {
    token_.clear();
    files_.clear();
    folder_cut_.reset();
    project_id_.clear();
}

bool PendingCutManager::beginFileCut(
    const std::vector<std::wstring>& paths,
    const ProjectRootsContext& ctx,
    std::string* error_out) {
    clear();
    if (paths.empty()) {
        if (error_out) *error_out = "Select one or more assets to cut.";
        return false;
    }

    struct CachedParentInfo {
        std::wstring canon_dir;
        ItemScopeClass dir_cls = ItemScopeClass::Unowned;
        std::unordered_map<std::wstring, platform::DirEntryIdentity> entries;
    };
    std::unordered_map<std::wstring, CachedParentInfo> parent_cache;

    std::unordered_set<std::wstring> seen_cf;
    std::vector<PendingCutEntry> captured;
    captured.reserve(paths.size());

    for (const auto& raw : paths) {
        const std::wstring norm_raw = platform::normalizeSeparators(raw);
        if (platform::equalsOrdinalIgnoreCase(norm_raw, ctx.workspace_root)) {
            if (error_out) *error_out = "Protected root directories cannot be cut.";
            return false;
        }
        for (const auto& sr : ctx.source_roots) {
            if (platform::equalsOrdinalIgnoreCase(norm_raw, sr)) {
                if (error_out) *error_out = "Protected root directories cannot be cut.";
                return false;
            }
        }

        const std::filesystem::path rp(norm_raw);
        const std::wstring parent_raw = platform::normalizeSeparators(rp.parent_path().wstring());
        const std::wstring parent_key = platform::caseFold(parent_raw);

        auto pit = parent_cache.find(parent_key);
        if (pit == parent_cache.end()) {
            CachedParentInfo info;
            info.dir_cls = ctx.classifyTargetDestinationDir(parent_raw, &info.canon_dir, nullptr, error_out);
            if (info.dir_cls != ItemScopeClass::Unowned) {
                info.entries = platform::enumerateDirectoryIdentities(info.canon_dir);
            }
            pit = parent_cache.emplace(parent_key, std::move(info)).first;
        }

        if (pit->second.dir_cls == ItemScopeClass::Unowned) {
            return false;
        }

        const std::wstring leaf_cf = platform::caseFold(rp.filename().wstring());
        const auto eit = pit->second.entries.find(leaf_cf);
        if (eit == pit->second.entries.end() || eit->second.is_reparse || !eit->second.identity.valid) {
            if (error_out) *error_out = "Cut item does not exist or is a reparse point: " + platform::wideToUtf8(norm_raw);
            return false;
        }
        if (eit->second.identity.is_directory) {
            if (error_out) *error_out = "Use Cut Folder to move a directory.";
            return false;
        }

        const bool in_source = (pit->second.dir_cls == ItemScopeClass::SourceRoot ||
                                pit->second.dir_cls == ItemScopeClass::SourceFileOrSub);
        if (in_source && !isSupportedImageExtension(eit->second.name)) {
            if (error_out) *error_out = "Only verified image files may be cut in Source.";
            return false;
        }

        std::wstring canon = pit->second.canon_dir + platform::kSepStr + eit->second.name;
        std::wstring cf = platform::caseFold(canon);
        if (!seen_cf.insert(cf).second) continue;

        PendingCutEntry entry;
        entry.path = std::move(canon);
        entry.path_cf = std::move(cf);
        entry.scope = in_source ? ScopeKind::Source : ScopeKind::Workspace;
        entry.identity = eit->second.identity;
        captured.push_back(std::move(entry));
    }

    if (captured.empty()) {
        if (error_out) *error_out = "No eligible files selected to cut.";
        return false;
    }

    project_id_ = ctx.project_id;
    token_ = platform::generateHexId32();
    files_ = std::move(captured);
    return true;
}

bool PendingCutManager::beginFolderCut(
    std::wstring_view folder_path,
    const ProjectRootsContext& ctx,
    std::string* error_out) {
    clear();
    std::wstring canon;
    const ItemScopeClass cls = ctx.classifyExisting(folder_path, &canon, nullptr, error_out);
    if (cls == ItemScopeClass::Unowned) return false;
    if (cls == ItemScopeClass::WorkspaceRoot) {
        if (error_out) *error_out = "The Workspace root directory cannot be cut.";
        return false;
    }
    if (cls == ItemScopeClass::SourceRoot) {
        if (error_out) *error_out = "Registered Source root directories cannot be cut.";
        return false;
    }

    auto tree = FilesystemEngine::captureFolderTree(canon, error_out);
    if (!tree.has_value()) return false;

    PendingFolderCut fc;
    fc.path = canon;
    fc.path_cf = platform::caseFold(canon);
    fc.scope = (cls == ItemScopeClass::WorkspaceFileOrSub) ? ScopeKind::Workspace : ScopeKind::Source;
    fc.tree = std::move(*tree);
    fc.token = platform::generateHexId32();

    project_id_ = ctx.project_id;
    token_ = fc.token;
    folder_cut_ = std::move(fc);
    return true;
}

bool PendingCutManager::matchesFileClipboard(
    std::string_view clip_token,
    const std::vector<std::wstring>& clip_paths) const {
    if (!hasFileCut() || clip_token != token_ || clip_paths.size() != files_.size()) {
        return false;
    }
    for (std::size_t i = 0; i < files_.size(); ++i) {
        const std::wstring norm = platform::normalizeSeparators(clip_paths[i]);
        if (!platform::equalsOrdinalIgnoreCase(norm, files_[i].path)) {
            return false;
        }
    }
    return true;
}

bool PendingCutManager::matchesFolderClipboard(
    std::string_view clip_token,
    const std::vector<std::wstring>& clip_paths) const {
    if (!hasFolderCut() || clip_token != folder_cut_->token || clip_paths.size() != 1) {
        return false;
    }
    return platform::equalsOrdinalIgnoreCase(platform::normalizeSeparators(clip_paths[0]), folder_cut_->path);
}

void PendingCutManager::markCompletedSources(const std::vector<std::wstring>& completed_or_unchanged_sources) {
    if (completed_or_unchanged_sources.empty()) return;
    std::unordered_set<std::wstring> done_cf;
    done_cf.reserve(completed_or_unchanged_sources.size());
    for (const auto& s : completed_or_unchanged_sources) {
        done_cf.insert(platform::caseFold(platform::normalizeSeparators(s)));
    }
    std::erase_if(files_, [&](const PendingCutEntry& e) { return done_cf.contains(e.path_cf); });
    if (files_.empty() && !folder_cut_.has_value()) {
        clear();
    }
}

std::unordered_set<std::wstring> PendingCutManager::pendingCutPathsCaseFolded() const {
    std::unordered_set<std::wstring> out;
    for (const auto& f : files_) out.insert(f.path_cf);
    if (folder_cut_.has_value()) out.insert(folder_cut_->path_cf);
    return out;
}

// ---------------------------------------------------------------------------
// FilesystemEngine Helpers
// ---------------------------------------------------------------------------
std::unordered_map<std::wstring, std::wstring> FilesystemEngine::enumerateDirectoryCaseFolded(std::wstring_view dir_path) {
    std::unordered_map<std::wstring, std::wstring> out;
    std::wstring base = platform::normalizeSeparators(dir_path);
    std::wstring pat = base;
    if (!pat.empty() && pat.back() != platform::kSep) pat.push_back(platform::kSep);
    pat.push_back(L'*');

    WIN32_FIND_DATAW wfd{};
    HANDLE h = FindFirstFileExW(
        platform::toExtendedPath(pat).c_str(),
        FindExInfoBasic,
        &wfd,
        FindExSearchNameMatch,
        nullptr,
        FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return out;

    do {
        const std::wstring_view name(wfd.cFileName);
        if (name == L"." || name == L"..") continue;
        std::wstring full = base;
        if (!full.empty() && full.back() != platform::kSep) full.push_back(platform::kSep);
        full.append(name);
        out.emplace(platform::caseFold(name), std::move(full));
    } while (FindNextFileW(h, &wfd));

    FindClose(h);
    return out;
}

std::optional<FolderTreeSnapshot> FilesystemEngine::captureFolderTree(
    std::wstring_view dir_path,
    std::string* error_out) {
    auto c_root = platform::canonicalPath(dir_path, true, error_out);
    if (!c_root.has_value()) return std::nullopt;

    auto root_id = platform::queryFileIdentity(*c_root, error_out);
    if (!root_id.has_value() || !root_id->is_directory) {
        if (error_out && error_out->empty()) *error_out = "Selected item is not a link-free directory.";
        return std::nullopt;
    }

    FolderTreeSnapshot snap;
    snap.entries.emplace(L".", *root_id);

    std::vector<std::wstring> stack{*c_root};
    while (!stack.empty()) {
        const std::wstring cur = std::move(stack.back());
        stack.pop_back();

        std::wstring pat = cur + platform::nat(L"\\*");
        WIN32_FIND_DATAW wfd{};
        HANDLE h = FindFirstFileExW(
            platform::toExtendedPath(pat).c_str(),
            FindExInfoBasic,
            &wfd,
            FindExSearchNameMatch,
            nullptr,
            FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) {
            if (error_out) *error_out = "Cannot enumerate folder tree: " + platform::wideToUtf8(cur);
            return std::nullopt;
        }

        bool failed = false;
        do {
            const std::wstring_view name(wfd.cFileName);
            if (name == L"." || name == L"..") continue;
            const std::wstring child = cur + platform::kSepStr + std::wstring(name);
            if (platform::isLinkReparse(wfd.dwFileAttributes, wfd.dwReserved0)) {
                failed = true;
                if (error_out) *error_out = "Links/reparse points inside folder tree are refused: " + platform::wideToUtf8(child);
                break;
            }
            auto cid = platform::queryFileIdentity(child, error_out);
            if (!cid.has_value()) {
                failed = true;
                break;
            }
            const std::wstring rel = child.substr(c_root->size() + 1);
            if (cid->is_directory) {
                snap.entries.emplace(rel, *cid);
                stack.push_back(child);
            } else {
                snap.entries.emplace(rel, *cid);
                snap.relative_files.push_back(rel);
            }
        } while (FindNextFileW(h, &wfd));

        FindClose(h);
        if (failed) return std::nullopt;
    }

    std::sort(snap.relative_files.begin(), snap.relative_files.end());
    return snap;
}

bool FilesystemEngine::verifyFolderTree(
    std::wstring_view dir_path,
    const FolderTreeSnapshot& expected,
    std::string* error_out) {
    auto current = captureFolderTree(dir_path, error_out);
    if (!current.has_value()) return false;
    if (current->entries.size() != expected.entries.size()) {
        if (error_out) *error_out = "Folder contents changed concurrently (files or subfolders added/removed).";
        return false;
    }
    for (const auto& [rel, exp_id] : expected.entries) {
        const auto it = current->entries.find(rel);
        if (it == current->entries.end()) {
            if (error_out) *error_out = "Missing expected folder tree entry: " + platform::wideToUtf8(rel);
            return false;
        }
        if (exp_id.is_directory) {
            if (!exp_id.sameObject(it->second)) {
                if (error_out) *error_out = "Directory identity changed: " + platform::wideToUtf8(rel);
                return false;
            }
        } else {
            if (!exp_id.matchesRelocated(it->second)) {
                if (error_out) *error_out = "File inside folder was modified or replaced: " + platform::wideToUtf8(rel);
                return false;
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// 1. Copy & Drop Import
// ---------------------------------------------------------------------------
std::optional<CopyPreFlightPlan> FilesystemEngine::planCopyOrImport(
    const std::vector<std::wstring>& input_paths,
    std::wstring_view destination_dir,
    const ProjectRootsContext& ctx,
    std::string* error_out) {
    CopyPreFlightPlan plan;
    const ItemScopeClass dst_cls = ctx.classifyTargetDestinationDir(destination_dir, &plan.destination_dir, nullptr, error_out);
    if (dst_cls == ItemScopeClass::Unowned) {
        return std::nullopt;
    }
    plan.destination_scope = (dst_cls == ItemScopeClass::WorkspaceRoot || dst_cls == ItemScopeClass::WorkspaceFileOrSub)
                                 ? ScopeKind::Workspace
                                 : ScopeKind::Source;

    const auto existing_map = enumerateDirectoryCaseFolded(plan.destination_dir);
    for (const auto& [k, _] : existing_map) {
        plan.existing_dest_names_cf.insert(k);
    }

    std::unordered_set<std::wstring> seen_targets_cf;
    for (const auto& raw : input_paths) {
        std::string item_err;
        auto c_item = platform::canonicalPath(raw, true, &item_err);
        if (!c_item.has_value()) {
            plan.pre_errors.push_back({raw, item_err});
            continue;
        }

        const DWORD attrs = GetFileAttributesW(platform::toExtendedPath(*c_item).c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) {
            plan.pre_errors.push_back({*c_item, "Source path does not exist."});
            continue;
        }

        if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            // Reject importing a folder into itself or one of its descendants!
            if (platform::isSubpathOrEqual(plan.destination_dir, *c_item)) {
                plan.pre_errors.push_back({*c_item, "Cannot import a folder into itself or one of its descendants."});
                continue;
            }
            std::vector<ScannedFolderRaw> f_ignore;
            std::vector<ScannedAssetRaw> f_assets;
            DirectoryScanner::scanRootTree(*c_item, ScopeKind::Source, f_ignore, f_assets, false, nullptr);
            for (const auto& a : f_assets) {
                const std::wstring target_cand = plan.destination_dir + platform::kSepStr + a.name;
                if (platform::equalsOrdinalIgnoreCase(a.path, target_cand)) continue;
                const std::wstring name_cf = platform::caseFold(a.name);
                if (plan.existing_dest_names_cf.contains(name_cf) || seen_targets_cf.contains(name_cf)) {
                    const auto ex_it = existing_map.find(name_cf);
                    plan.collisions.emplace_back(a.path, ex_it != existing_map.end() ? ex_it->second : target_cand);
                }
                seen_targets_cf.insert(name_cf);
                plan.total_bytes += a.size_bytes;
                plan.eligible_sources.push_back(a.path);
            }
        } else {
            if (!isSupportedImageExtension(*c_item)) continue;
            const std::filesystem::path sp(*c_item);
            const std::wstring leaf = sp.filename().wstring();
            const std::wstring target_cand = plan.destination_dir + platform::kSepStr + leaf;
            if (platform::equalsOrdinalIgnoreCase(*c_item, target_cand)) continue;

            if (auto qid = platform::queryFileIdentity(*c_item)) {
                plan.total_bytes += qid->size_bytes;
            }
            const std::wstring name_cf = platform::caseFold(leaf);
            if (plan.existing_dest_names_cf.contains(name_cf) || seen_targets_cf.contains(name_cf)) {
                const auto ex_it = existing_map.find(name_cf);
                plan.collisions.emplace_back(*c_item, ex_it != existing_map.end() ? ex_it->second : target_cand);
            }
            seen_targets_cf.insert(name_cf);
            plan.eligible_sources.push_back(std::move(*c_item));
        }
    }

    return plan;
}


// Turns an operating-system error message into a reason the user can act on. Unknown messages pass through unchanged.
std::string friendlyFileError(const std::string& raw) {
    std::string l = raw;
    for (char& c : l) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    auto has = [&](const char* k) { return l.find(k) != std::string::npos; };
    if (has("no space") || has("not enough space") || has("disk full") || has("disk is full") || has("quota"))
        return "the destination drive is full";
    if (has("read-only") || has("read only"))
        return "the destination is read-only";
    if (has("permission") || has("access is denied") || has("not permitted") || has("access denied"))
        return "you don't have permission to write there";
    if (has("being used by another process") || has("sharing violation") || has("locked"))
        return "the file is open in another program";
    if (has("no such file") || has("cannot find") || has("not found"))
        return "the original file is no longer there";
    if (has("network") || has("unreachable"))
        return "the network drive is not reachable";
    return raw.empty() ? std::string("an unknown error") : raw;
}

OperationOutcome FilesystemEngine::executeCopyPlan(
    const CopyPreFlightPlan& plan,
    CollisionChoice collision_policy,
    std::vector<UndoableCopyItem>* out_undo_items,
    const EngineProgressSink* progress) {
    OperationOutcome out;
    out.failed = plan.pre_errors;

    if (!plan.collisions.empty() && collision_policy == CollisionChoice::Cancel) {
        out.cancelled = true;
        out.message = "Copy cancelled — destination unchanged.";
        return out;
    }

    if (progress && progress->onStartRunning) {
        progress->onStartRunning(static_cast<std::int64_t>(plan.eligible_sources.size()), plan.total_bytes);
    }

    std::unordered_set<std::wstring> occupied_cf = plan.existing_dest_names_cf;

    for (const auto& src : plan.eligible_sources) {
        if (progress && progress->isCancelled && progress->isCancelled()) {
            out.cancelled = true;
            break;
        }
        const std::filesystem::path sp(src);
        const std::wstring leaf = sp.filename().wstring();
        const std::wstring leaf_cf = platform::caseFold(leaf);

        std::wstring final_leaf = leaf;
        if (occupied_cf.contains(leaf_cf) ||
            GetFileAttributesW(platform::toExtendedPath(plan.destination_dir + platform::kSepStr + leaf).c_str()) != INVALID_FILE_ATTRIBUTES) {
            if (collision_policy == CollisionChoice::SkipExisting) {
                out.skipped.push_back(src);
                if (progress && progress->onAdvance) {
                    progress->onAdvance(0, 0, 1, 0, platform::wideToUtf8(leaf));
                }
                continue;
            }
            // Generate collision-free {stem}_{8hex}{ext} matching RC6.2 contract
            const std::wstring stem = sp.stem().wstring();
            const std::wstring ext = sp.extension().wstring();
            do {
                final_leaf = stem + L"_" + platform::utf8ToWide(platform::generateHexId32().substr(0, 8)) + ext;
            } while (occupied_cf.contains(platform::caseFold(final_leaf)) ||
                     GetFileAttributesW(platform::toExtendedPath(plan.destination_dir + platform::kSepStr + final_leaf).c_str()) != INVALID_FILE_ATTRIBUTES);
        }

        const std::wstring dst_path = plan.destination_dir + platform::kSepStr + final_leaf;
        const std::wstring tmp_path = plan.destination_dir + platform::nat(L"\\.import_") + platform::utf8ToWide(platform::generateHexId32().substr(0, 16)) + L".tmp";

        std::string err;
        std::uint64_t file_bytes = 0;
        const bool copied = platform::copyFileNoOverwrite(
            src,
            tmp_path,
            false,
            [&](std::uint64_t delta) {
                file_bytes += delta;
                if (progress && progress->onAdvance) {
                    progress->onAdvance(0, 0, 0, delta, platform::wideToUtf8(final_leaf));
                }
                return !(progress && progress->isCancelled && progress->isCancelled());
            },
            &err);

        if (!copied) {
            DeleteFileW(platform::toExtendedPath(tmp_path).c_str());
            out.failed.push_back({src, err});
            if (progress && progress->onAdvance) {
                progress->onAdvance(0, 1, 0, 0, platform::wideToUtf8(final_leaf));
            }
            continue;
        }

        // Kernel-enforced no-overwrite publication from staging file (writes data ONCE instead of twice!)
        if (!platform::renameNoOverwrite(tmp_path, dst_path, &err)) {
            DeleteFileW(platform::toExtendedPath(tmp_path).c_str());
            out.failed.push_back({src, err});
            if (progress && progress->onAdvance) {
                progress->onAdvance(0, 1, 0, 0, platform::wideToUtf8(final_leaf));
            }
            continue;
        }

        occupied_cf.insert(platform::caseFold(final_leaf));
        out.bytes_transferred += file_bytes;
        out.completed.push_back({src, dst_path, false});

        if (out_undo_items != nullptr) {
            if (auto snap = platform::captureVerifiedSnapshot(dst_path)) {
                out_undo_items->push_back({snap->path, snap->identity, snap->sha256_hex});
            }
        }
        if (progress && progress->onAdvance) {
            progress->onAdvance(1, 0, 0, 0, platform::wideToUtf8(final_leaf));
        }
    }

    if (out.completed.empty() && out.failed.empty() && !out.skipped.empty()) {
        out.ok = true;
        out.message = "Skipped " + std::to_string(out.skipped.size()) + " colliding file(s) — destination unchanged.";
        return out;
    }

    out.ok = out.failed.empty() && !out.cancelled;
    const std::filesystem::path dest_p(plan.destination_dir);
    const std::string dest_name = platform::wideToUtf8(dest_p.filename().wstring());
    if (!out.failed.empty()) {
        // Say what went wrong in words the user can act on, not only "Copied 0 file(s)".
        const auto& first = out.failed.front();
        out.message = (out.completed.empty() ? "Nothing was copied to '" + dest_name + "'"
                                             : "Copied " + std::to_string(out.completed.size()) + " file(s) to '" + dest_name +
                                                   "', but " + std::to_string(out.failed.size()) + " could not be copied") +
                      ": " + friendlyFileError(first.error) + " (" +
                      platform::wideToUtf8(std::filesystem::path(first.path).filename().wstring()) +
                      (out.failed.size() > 1 ? " and " + std::to_string(out.failed.size() - 1) + " more" : std::string()) + ").";
        return out;
    }
    if (out.cancelled) {
        out.message = "Copy cancelled after " + std::to_string(out.completed.size()) + " file(s); the rest were not copied.";
        return out;
    }
    out.message = "Copied " + std::to_string(out.completed.size()) + " file(s) to '" + dest_name + "'.";
    return out;
}

// ---------------------------------------------------------------------------
// 2. Cut/Paste File Move (O(1) Same-Volume MFT Move + Cross-Volume Verified Move)
// ---------------------------------------------------------------------------
// One-line result of a move, with the reason for the first failure in plain words.
static std::string moveSummary(const OperationOutcome& out) {
    std::string m = out.completed.empty() ? std::string("Nothing was moved") : "Moved " + std::to_string(out.completed.size()) + " file(s)";
    if (!out.skipped.empty()) m += "; " + std::to_string(out.skipped.size()) + " left where they were";
    if (!out.failed.empty()) {
        const auto& first = out.failed.front();
        m += "; " + std::to_string(out.failed.size()) + " could not be moved: " + friendlyFileError(first.error) + " (" +
             platform::wideToUtf8(std::filesystem::path(first.path).filename().wstring()) +
             (out.failed.size() > 1 ? " and " + std::to_string(out.failed.size() - 1) + " more" : std::string()) + ")";
    }
    return m + ".";
}

OperationOutcome FilesystemEngine::executeMoveFiles(
    const std::vector<PendingCutEntry>& cut_entries,
    std::wstring_view destination_dir,
    const ProjectRootsContext& ctx,
    DurableRecoveryJournal& journal,
    const CollisionPromptCallback& collision_cb,
    std::vector<UndoableRenameOrMoveItem>* out_undo_items,
    const EngineProgressSink* progress) {
    OperationOutcome out;
    std::wstring dest_canon;
    std::string err;
    const ItemScopeClass dst_cls = ctx.classifyTargetDestinationDir(destination_dir, &dest_canon, nullptr, &err);
    if (dst_cls == ItemScopeClass::Unowned) {
        out.message = err;
        return out;
    }
    const auto dest_dir_id = platform::queryFileIdentity(dest_canon, &err);
    if (!dest_dir_id.has_value()) {
        out.message = err;
        return out;
    }

    const auto existing_map = enumerateDirectoryCaseFolded(dest_canon);
    std::unordered_set<std::wstring> dest_existing_cf;
    for (const auto& [k, _] : existing_map) dest_existing_cf.insert(k);

    struct CandidateMove {
        PendingCutEntry cut;
        std::wstring leaf;
        std::wstring target;
        bool cross_volume = false;
        std::string src_sha256;
    };
    std::vector<CandidateMove> pending;
    std::vector<std::pair<std::wstring, std::wstring>> collisions;

    struct MoveSrcDirCache {
        std::wstring canon_dir;
        ItemScopeClass cls = ItemScopeClass::Unowned;
        std::unordered_map<std::wstring, platform::DirEntryIdentity> entries;
    };
    std::unordered_map<std::wstring, MoveSrcDirCache> src_dir_caches;

    for (const auto& ce : cut_entries) {
        const std::filesystem::path rp(platform::normalizeSeparators(ce.path));
        const std::wstring parent_raw = platform::normalizeSeparators(rp.parent_path().wstring());
        const std::wstring parent_cf = platform::caseFold(parent_raw);

        auto cit = src_dir_caches.find(parent_cf);
        if (cit == src_dir_caches.end()) {
            MoveSrcDirCache dc;
            dc.cls = ctx.classifyTargetDestinationDir(parent_raw, &dc.canon_dir, nullptr, &err);
            if (dc.cls != ItemScopeClass::Unowned) {
                dc.entries = platform::enumerateDirectoryIdentities(dc.canon_dir);
            }
            cit = src_dir_caches.emplace(parent_cf, std::move(dc)).first;
        }
        if (cit->second.cls == ItemScopeClass::Unowned) {
            out.failed.push_back({ce.path, err.empty() ? "Invalid source item." : err});
            continue;
        }

        const auto eit = cit->second.entries.find(platform::caseFold(rp.filename().wstring()));
        if (eit == cit->second.entries.end() || eit->second.is_reparse ||
            !ce.identity.matchesRelocated(eit->second.identity)) {
            out.failed.push_back({ce.path, "Source file was modified or replaced before move."});
            continue;
        }

        const std::wstring src_canon = cit->second.canon_dir + platform::kSepStr + eit->second.name;
        if (platform::equalsOrdinalIgnoreCase(cit->second.canon_dir, dest_canon)) {
            out.skipped.push_back(src_canon);  // Same-folder move is a verified no-op!
            continue;
        }

        const bool cross_vol = (eit->second.identity.volume_serial != dest_dir_id->volume_serial);
        std::string src_hash;
        if (cross_vol) {
            if (!platform::verifyPrimaryStreamOnly(src_canon, &err)) {
                out.failed.push_back({src_canon, err});
                continue;
            }
            auto h = platform::sha256FileHex(src_canon, &err);
            if (!h.has_value()) {
                out.failed.push_back({src_canon, err});
                continue;
            }
            src_hash = std::move(*h);
        }

        const std::wstring leaf = eit->second.name;
        const std::wstring target = dest_canon + platform::kSepStr + leaf;
        if (dest_existing_cf.contains(platform::caseFold(leaf))) {
            collisions.emplace_back(src_canon, target);
        }
        PendingCutEntry verified_ce = ce;
        verified_ce.path = src_canon;
        verified_ce.identity = eit->second.identity;
        pending.push_back(CandidateMove{std::move(verified_ce), leaf, target, cross_vol, std::move(src_hash)});
    }

    if (pending.empty()) {
        out.ok = out.failed.empty();
        out.message = moveSummary(out);
        return out;
    }

    // Gate on unresolved recovery records ONLY when actual mutations will run
    if (journal.hasBlockingBatches(true)) {
        out.requires_recovery_review = true;
        out.message = "Review unresolved recovery records before moving files.";
        return out;
    }

    CollisionChoice col_policy = CollisionChoice::SkipExisting;
    if (!collisions.empty()) {
        col_policy = collision_cb ? collision_cb(dest_canon, collisions) : CollisionChoice::Cancel;
        if (col_policy == CollisionChoice::Cancel) {
            out.cancelled = true;
            out.message = "Move cancelled due to filename collision.";
            return out;
        }
    }

    std::unordered_set<std::wstring> colliding_srcs_cf;
    for (const auto& [cs, _] : collisions) colliding_srcs_cf.insert(platform::caseFold(cs));

    std::unordered_set<std::wstring> reserved_cf = dest_existing_cf;
    std::vector<JournalEntryRecord> j_entries;
    std::vector<CandidateMove> active_moves;
    std::uint64_t total_bytes = 0;

    for (auto& cm : pending) {
        const std::wstring leaf_cf = platform::caseFold(cm.leaf);
        const bool collided = colliding_srcs_cf.contains(cm.cut.path_cf) ||
                              (!colliding_srcs_cf.contains(cm.cut.path_cf) && reserved_cf.contains(leaf_cf) && !dest_existing_cf.contains(leaf_cf));
        if (collided) {
            if (col_policy == CollisionChoice::SkipExisting && colliding_srcs_cf.contains(cm.cut.path_cf)) {
                out.skipped.push_back(cm.cut.path);
                continue;
            }
            // Generate {stem}_{idx}{ext} in O(1) against reserved_cf set!
            const std::filesystem::path lp(cm.leaf);
            const std::wstring stem = lp.stem().wstring();
            const std::wstring ext = lp.extension().wstring();
            int idx = 1;
            while (true) {
                const std::wstring cand_leaf = stem + L"_" + std::to_wstring(idx) + ext;
                if (!reserved_cf.contains(platform::caseFold(cand_leaf))) {
                    cm.leaf = cand_leaf;
                    cm.target = dest_canon + platform::kSepStr + cand_leaf;
                    break;
                }
                ++idx;
            }
        }
        reserved_cf.insert(platform::caseFold(cm.leaf));

        JournalEntryRecord je;
        je.idx = static_cast<int>(j_entries.size());
        je.source = cm.cut.path;
        je.target = cm.target;
        je.temporary = cm.cross_volume
                           ? (dest_canon + platform::nat(L"\\.iao_move_") + platform::utf8ToWide(platform::generateHexId32().substr(0, 16)) + L".tmp")
                           : std::wstring{};
        je.state = "planned";
        je.before_id = cm.cut.identity;
        je.sha256_hex = cm.src_sha256;
        j_entries.push_back(std::move(je));
        if (cm.cross_volume) total_bytes += cm.cut.identity.size_bytes;
        active_moves.push_back(std::move(cm));
    }

    if (j_entries.empty()) {
        out.ok = out.failed.empty();
        out.message = moveSummary(out);
        return out;
    }

    auto batch_id_opt = journal.beginBatch("move", j_entries, &err);
    if (!batch_id_opt.has_value()) {
        out.message = "Cannot create recovery journal batch: " + err;
        return out;
    }
    const std::string batch_id = *batch_id_opt;

    if (progress && progress->onStartRunning) {
        progress->onStartRunning(static_cast<std::int64_t>(active_moves.size()), total_bytes);
    }

    bool any_mutated = false;
    for (std::size_t i = 0; i < active_moves.size(); ++i) {
        const auto& cm = active_moves[i];
        const auto& je = j_entries[i];

        std::string step_err;
        if (!cm.cross_volume) {
            if (!platform::renameNoOverwritePreverifiedParents(cm.cut.path, cm.target, &step_err)) {
                out.failed.push_back({cm.cut.path, step_err});
                journal.updateEntryState(batch_id, static_cast<int>(i), "planned", step_err);
                if (progress && progress->onAdvance) progress->onAdvance(0, 1, 0, 0, platform::wideToUtf8(cm.leaf));
                continue;
            }
            any_mutated = true;
            out.completed.push_back({cm.cut.path, cm.target, false});
            out.metadata_updates.push_back({"file_move", cm.cut.path, cm.target, false, {}, {}});
            if (out_undo_items != nullptr) {
                out_undo_items->push_back({cm.cut.path, cm.target, cm.cut.identity, {}});
            }
            if (progress && progress->onAdvance) progress->onAdvance(1, 0, 0, 0, platform::wideToUtf8(cm.leaf));
        } else {
            auto live_id = platform::queryFileIdentity(cm.cut.path, &step_err);
            if (!live_id.has_value() || !cm.cut.identity.matchesRelocated(*live_id)) {
                step_err = "Source file changed before move: " + platform::wideToUtf8(cm.cut.path);
                out.failed.push_back({cm.cut.path, step_err});
                journal.updateEntryState(batch_id, static_cast<int>(i), "planned", step_err);
                if (progress && progress->onAdvance) progress->onAdvance(0, 1, 0, 0, platform::wideToUtf8(cm.leaf));
                continue;
            }
            journal.updateEntryState(batch_id, static_cast<int>(i), "copying");
            std::uint64_t moved_bytes = 0;
            if (!platform::copyFileNoOverwrite(
                    cm.cut.path,
                    je.temporary,
                    true,
                    [&](std::uint64_t d) {
                        moved_bytes += d;
                        if (progress && progress->onAdvance) progress->onAdvance(0, 0, 0, d, platform::wideToUtf8(cm.leaf));
                        return true;
                    },
                    &step_err)) {
                out.failed.push_back({cm.cut.path, step_err});
                journal.updateEntryState(batch_id, static_cast<int>(i), "copying", step_err);
                if (progress && progress->onAdvance) progress->onAdvance(0, 1, 0, 0, platform::wideToUtf8(cm.leaf));
                continue;
            }
            any_mutated = true;
            auto staged_hash = platform::sha256FileHex(je.temporary, &step_err);
            if (!staged_hash.has_value() || *staged_hash != cm.src_sha256) {
                step_err = "Cross-volume SHA-256 verification failed on staging file.";
                out.failed.push_back({cm.cut.path, step_err});
                journal.updateEntryState(batch_id, static_cast<int>(i), "staged", step_err);
                if (progress && progress->onAdvance) progress->onAdvance(0, 1, 0, 0, platform::wideToUtf8(cm.leaf));
                continue;
            }
            journal.updateEntryState(batch_id, static_cast<int>(i), "staged");

            if (!platform::renameNoOverwrite(je.temporary, cm.target, &step_err)) {
                out.failed.push_back({cm.cut.path, step_err});
                journal.updateEntryState(batch_id, static_cast<int>(i), "staged", step_err);
                if (progress && progress->onAdvance) progress->onAdvance(0, 1, 0, 0, platform::wideToUtf8(cm.leaf));
                continue;
            }
            // Durable published checkpoint BEFORE unlinking source!
            journal.updateEntryState(batch_id, static_cast<int>(i), "published");

            auto recheck_src = platform::queryFileIdentity(cm.cut.path, &step_err);
            if (!recheck_src.has_value() || !cm.cut.identity.matchesRelocated(*recheck_src) ||
                !platform::verifyPrimaryStreamOnly(cm.cut.path, &step_err)) {
                out.failed.push_back({cm.cut.path, "Source changed before unlink; both copies preserved for review."});
                journal.updateEntryState(batch_id, static_cast<int>(i), "published", "Source changed before unlink");
                if (progress && progress->onAdvance) progress->onAdvance(0, 1, 0, 0, platform::wideToUtf8(cm.leaf));
                continue;
            }
            if (!DeleteFileW(platform::toExtendedPath(cm.cut.path).c_str())) {
                out.failed.push_back({cm.cut.path, "Could not unlink source after verified cross-volume copy."});
                journal.updateEntryState(batch_id, static_cast<int>(i), "published", "Unlink failed");
                if (progress && progress->onAdvance) progress->onAdvance(0, 1, 0, 0, platform::wideToUtf8(cm.leaf));
                continue;
            }

            journal.updateEntryState(batch_id, static_cast<int>(i), "done");
            out.bytes_transferred += moved_bytes;
            out.completed.push_back({cm.cut.path, cm.target, false});
            out.metadata_updates.push_back({"file_move", cm.cut.path, cm.target, false, {}, {}});
            if (out_undo_items != nullptr) {
                if (auto dst_id = platform::queryFileIdentity(cm.target)) {
                    out_undo_items->push_back({cm.cut.path, cm.target, *dst_id, cm.src_sha256});
                }
            }
            if (progress && progress->onAdvance) progress->onAdvance(1, 0, 0, 0, platform::wideToUtf8(cm.leaf));
        }
    }

    if (out.failed.empty()) {
        journal.updateAllEntriesState(batch_id, "done");
        journal.finishBatch(batch_id, "completed");
    } else if (!any_mutated) {
        journal.finishBatch(batch_id, "aborted_clean");
    } else {
        journal.finishBatch(batch_id, "needs_review", out.failed.front().error);
    }

    out.ok = out.failed.empty();
    out.message = moveSummary(out);
    return out;
}

// ---------------------------------------------------------------------------
// 3. Single Rename & Two-Phase Cycle-Safe Batch Rename
// ---------------------------------------------------------------------------
BatchRenamePreviewResult FilesystemEngine::buildAndValidateBatchRename(
    const std::vector<std::wstring>& source_paths,
    std::wstring_view prefix,
    const ProjectRootsContext& ctx,
    const std::unordered_map<std::wstring, std::unordered_map<std::wstring, std::wstring>>* cached_dir_entries) {
    BatchRenamePreviewResult res;
    if (prefix.empty()) {
        res.error_message = "Enter a prefix to preview proposed filenames.";
        return res;
    }
    if (!platform::validateBatchPrefix(prefix, &res.error_message)) {
        return res;
    }
    RenamePatternOptions opts;
    opts.pattern = std::wstring(prefix);  // no '{' -> prefix_{n:03}
    return buildAndValidateBatchRenamePattern(source_paths, opts, ctx, cached_dir_entries, nullptr);
}

BatchRenamePreviewResult FilesystemEngine::buildAndValidateBatchRenamePattern(
    const std::vector<std::wstring>& source_paths,
    const RenamePatternOptions& opts,
    const ProjectRootsContext& ctx,
    const std::unordered_map<std::wstring, std::unordered_map<std::wstring, std::wstring>>* cached_dir_entries,
    const std::vector<RenameTokenValues>* file_info) {
    BatchRenamePreviewResult res;
    if (opts.pattern.empty()) {
        res.error_message = "Enter a pattern to preview new names.";
        return res;
    }
    if (source_paths.empty()) {
        res.error_message = "Select one or more assets to rename.";
        return res;
    }

    std::unordered_set<std::wstring> sources_cf;
    std::vector<std::wstring> canon_sources;
    canon_sources.reserve(source_paths.size());

    for (const auto& raw : source_paths) {
        std::wstring norm = platform::normalizeSeparators(raw);
        if (cached_dir_entries == nullptr) {
            const ItemScopeClass cls = ctx.classifyExisting(raw, &norm, nullptr, &res.error_message);
            if (cls == ItemScopeClass::Unowned) return res;
            if (cls == ItemScopeClass::WorkspaceRoot || cls == ItemScopeClass::SourceRoot) {
                res.error_message = "Protected root directories cannot be renamed.";
                return res;
            }
            if (cls == ItemScopeClass::SourceFileOrSub && !isSupportedImageExtension(norm)) {
                res.error_message = "Only verified image files may be renamed in Source.";
                return res;
            }
        }
        const std::wstring cf = platform::caseFold(norm);
        if (!sources_cf.insert(cf).second) {
            res.error_message = "A source file occurs more than once in the rename plan.";
            return res;
        }
        canon_sources.push_back(std::move(norm));
    }

    std::unordered_map<std::wstring, std::unordered_map<std::wstring, std::wstring>> local_dir_cache;
    std::unordered_set<std::wstring> seen_targets_cf;

    for (std::size_t i = 0; i < canon_sources.size(); ++i) {
        const std::filesystem::path sp(canon_sources[i]);
        const std::wstring parent_dir = platform::normalizeSeparators(sp.parent_path().wstring());
        const std::wstring src_name = sp.filename().wstring();
        const std::wstring suffix = sp.extension().wstring();

        RenameTokenValues tv;
        if (file_info != nullptr && i < file_info->size()) tv = (*file_info)[i];
        tv.stem = sp.stem().wstring();
        tv.folder = sp.parent_path().filename().wstring();
        tv.index = i + 1;
        const auto stem = expandRenamePattern(opts, tv, &res.error_message);
        if (!stem) return res;
        const std::wstring new_name = *stem + suffix;
        if (!platform::validateWindowsLeafName(new_name, &res.error_message)) {
            return res;
        }
        if (src_name == new_name) {
            continue;
        }

        const std::wstring target_path = parent_dir + platform::kSepStr + new_name;
        const std::wstring target_cf = platform::caseFold(target_path);
        if (!seen_targets_cf.insert(target_cf).second) {
            res.error_message = "Two files would receive the same name.";
            return res;
        }

        const std::wstring parent_cf = platform::caseFold(parent_dir);
        const std::unordered_map<std::wstring, std::wstring>* dir_map = nullptr;
        if (cached_dir_entries != nullptr) {
            if (auto it = cached_dir_entries->find(parent_cf); it != cached_dir_entries->end()) {
                dir_map = &it->second;
            }
        }
        if (dir_map == nullptr) {
            auto [it, inserted] = local_dir_cache.try_emplace(parent_cf);
            if (inserted) {
                it->second = enumerateDirectoryCaseFolded(parent_dir);
            }
            dir_map = &it->second;
        }

        if (const auto ex = dir_map->find(platform::caseFold(new_name)); ex != dir_map->end()) {
            if (!sources_cf.contains(platform::caseFold(ex->second))) {
                res.error_message = "Filename already exists: " + platform::wideToUtf8(ex->second);
                return res;
            }
        }

        res.plan.emplace_back(canon_sources[i], target_path);
        res.preview_rows.push_back(platform::wideToUtf8(src_name) + "  ->  " + platform::wideToUtf8(new_name));
    }

    if (res.plan.empty()) {
        res.error_message = "All filenames already match.";
        return res;
    }
    res.valid = true;
    return res;
}

OperationOutcome FilesystemEngine::executeSingleFileRename(
    std::wstring_view source_path,
    std::wstring_view new_leaf_name,
    const ProjectRootsContext& ctx,
    DurableRecoveryJournal& journal,
    std::vector<UndoableRenameOrMoveItem>* out_undo_items) {
    OperationOutcome out;
    std::string err;
    std::wstring canon_src;
    const ItemScopeClass cls = ctx.classifyExisting(source_path, &canon_src, nullptr, &err);
    if (cls == ItemScopeClass::Unowned) {
        out.message = err;
        return out;
    }
    if (cls == ItemScopeClass::WorkspaceRoot || cls == ItemScopeClass::SourceRoot) {
        out.message = "Protected root directories cannot be renamed.";
        return out;
    }
    if (!platform::validateWindowsLeafName(new_leaf_name, &err)) {
        out.message = err;
        return out;
    }

    const std::filesystem::path sp(canon_src);
    if (cls == ItemScopeClass::SourceFileOrSub) {
        if (!isSupportedImageExtension(canon_src)) {
            out.message = "Only verified image files may be renamed in Source.";
            return out;
        }
        const std::filesystem::path cand_leaf(new_leaf_name);
        if (cand_leaf.stem().empty() || !isSupportedImageExtension(new_leaf_name)) {
            out.message = "Source asset filenames must retain a supported image extension (.png, .jpg, .jpeg, .webp, .bmp, .gif, .tga).";
            return out;
        }
    }

    const std::wstring cur_leaf = sp.filename().wstring();
    if (cur_leaf == new_leaf_name) {
        out.ok = true;
        out.skipped.push_back(canon_src);
        out.message = "Filename unchanged.";
        return out;
    }

    const std::wstring parent_dir = platform::normalizeSeparators(sp.parent_path().wstring());
    const std::wstring target_path = parent_dir + platform::kSepStr + std::wstring(new_leaf_name);
    const auto siblings = enumerateDirectoryCaseFolded(parent_dir);
    if (const auto hit = siblings.find(platform::caseFold(new_leaf_name)); hit != siblings.end()) {
        if (!platform::equalsOrdinalIgnoreCase(hit->second, canon_src)) {
            out.message = "Destination already exists: " + platform::wideToUtf8(hit->second);
            return out;
        }
    }

    return executeBatchRename({{canon_src, target_path}}, ctx, journal, out_undo_items, nullptr);
}

OperationOutcome FilesystemEngine::executeBatchRename(
    const std::vector<std::pair<std::wstring, std::wstring>>& validated_plan,
    const ProjectRootsContext& ctx,
    DurableRecoveryJournal& journal,
    std::vector<UndoableRenameOrMoveItem>* out_undo_items,
    const EngineProgressSink* progress) {
    OperationOutcome out;
    if (validated_plan.empty()) {
        out.ok = true;
        out.message = "All filenames already match.";
        return out;
    }

    if (journal.hasBlockingBatches(true)) {
        out.requires_recovery_review = true;
        out.message = "Review unresolved recovery records before renaming files.";
        return out;
    }

    // Revalidate containment, identities, and collision-freedom at the mutation boundary
    // using per-parent bulk FileIdExtdDirectoryInfo enumeration (1 handle open per folder instead of 2*N!)
    struct RenameDirCache {
        std::wstring canon_dir;
        ItemScopeClass cls = ItemScopeClass::Unowned;
        std::unordered_map<std::wstring, platform::DirEntryIdentity> entries;
    };
    std::unordered_map<std::wstring, RenameDirCache> dir_caches;

    std::unordered_set<std::wstring> sources_cf;
    for (const auto& [src, _] : validated_plan) {
        sources_cf.insert(platform::caseFold(platform::normalizeSeparators(src)));
    }

    std::vector<JournalEntryRecord> j_entries;
    j_entries.reserve(validated_plan.size());

    std::string err;
    for (std::size_t i = 0; i < validated_plan.size(); ++i) {
        const auto& [raw_src, raw_dst] = validated_plan[i];
        const std::filesystem::path sp(platform::normalizeSeparators(raw_src));
        const std::wstring src_parent_raw = platform::normalizeSeparators(sp.parent_path().wstring());
        const std::wstring src_parent_cf = platform::caseFold(src_parent_raw);

        auto cit = dir_caches.find(src_parent_cf);
        if (cit == dir_caches.end()) {
            RenameDirCache dc;
            dc.cls = ctx.classifyTargetDestinationDir(src_parent_raw, &dc.canon_dir, nullptr, &err);
            if (dc.cls != ItemScopeClass::Unowned) {
                dc.entries = platform::enumerateDirectoryIdentities(dc.canon_dir);
            }
            cit = dir_caches.emplace(src_parent_cf, std::move(dc)).first;
        }
        if (cit->second.cls == ItemScopeClass::Unowned) {
            out.message = err.empty() ? "Invalid rename source." : err;
            return out;
        }

        const std::wstring src_leaf_cf = platform::caseFold(sp.filename().wstring());
        const auto sit = cit->second.entries.find(src_leaf_cf);
        if (sit == cit->second.entries.end() || sit->second.is_reparse ||
            !sit->second.identity.valid || sit->second.identity.is_directory) {
            out.message = "Source file missing or invalid: " + platform::wideToUtf8(raw_src);
            return out;
        }

        const std::wstring c_src = cit->second.canon_dir + platform::kSepStr + sit->second.name;
        const std::filesystem::path dp(platform::normalizeSeparators(raw_dst));
        const std::wstring dst_leaf = dp.filename().wstring();
        if (!platform::validateWindowsLeafName(dst_leaf, &err)) {
            out.message = err;
            return out;
        }

        if (const auto ex = cit->second.entries.find(platform::caseFold(dst_leaf)); ex != cit->second.entries.end()) {
            const std::wstring ex_full = cit->second.canon_dir + platform::kSepStr + ex->second.name;
            if (!sources_cf.contains(platform::caseFold(ex_full))) {
                out.message = "Destination already exists: " + platform::wideToUtf8(ex_full);
                return out;
            }
        }

        JournalEntryRecord je;
        je.idx = static_cast<int>(i);
        je.source = c_src;
        je.target = cit->second.canon_dir + platform::kSepStr + dst_leaf;
        je.temporary = cit->second.canon_dir + platform::nat(L"\\.iao_ren_") + platform::utf8ToWide(platform::generateHexId32().substr(0, 16)) + L".tmp";
        je.state = "planned";
        je.before_id = sit->second.identity;
        j_entries.push_back(std::move(je));
    }

    auto batch_id_opt = journal.beginBatch("rename", j_entries, &err);
    if (!batch_id_opt.has_value()) {
        out.message = "Cannot create rename journal: " + err;
        return out;
    }
    const std::string batch_id = *batch_id_opt;

    if (progress && progress->onStartRunning) {
        progress->onStartRunning(static_cast<std::int64_t>(j_entries.size()), 0);
    }

    // Phase 1: Stage all sources to unique sibling .tmp names (solves swap cycles & case-only NTFS renames)
    std::size_t staged_count = 0;
    bool phase_failed = false;
    std::string fail_reason;

    for (std::size_t i = 0; i < j_entries.size(); ++i) {
        if (!platform::renameNoOverwritePreverifiedParents(j_entries[i].source, j_entries[i].temporary, &fail_reason)) {
            phase_failed = true;
            break;
        }
        j_entries[i].state = "staged";
        ++staged_count;
    }

    if (!phase_failed) {
        journal.updateAllEntriesState(batch_id, "staged");

        // Phase 2: Publish all .tmp names to final target names (kernel no-overwrite enforced!)
        for (std::size_t i = 0; i < j_entries.size(); ++i) {
            if (!platform::renameNoOverwritePreverifiedParents(j_entries[i].temporary, j_entries[i].target, &fail_reason)) {
                phase_failed = true;
                break;
            }
            j_entries[i].state = "done";
            if (progress && progress->onAdvance) {
                const std::filesystem::path tp(j_entries[i].target);
                progress->onAdvance(1, 0, 0, 0, platform::wideToUtf8(tp.filename().wstring()));
            }
        }
    }

    if (phase_failed) {
        // Guarded reverse two-phase rollback (preserves evidence on secondary error)
        bool rollback_clean = true;
        for (std::size_t rev = j_entries.size(); rev-- > 0;) {
            if (j_entries[rev].state == "done") {
                std::string rb_err;
                if (platform::renameNoOverwrite(j_entries[rev].target, j_entries[rev].temporary, &rb_err)) {
                    j_entries[rev].state = "staged";
                } else {
                    rollback_clean = false;
                }
            }
        }
        for (std::size_t rev = staged_count; rev-- > 0;) {
            if (j_entries[rev].state == "staged") {
                std::string rb_err;
                if (platform::renameNoOverwrite(j_entries[rev].temporary, j_entries[rev].source, &rb_err)) {
                    j_entries[rev].state = "restored";
                } else {
                    rollback_clean = false;
                }
            }
        }
        journal.finishBatch(batch_id, rollback_clean ? "rolled_back" : "needs_review", fail_reason);
        out.requires_recovery_review = !rollback_clean;
        out.message = "Rename failed: " + fail_reason;
        return out;
    }

    journal.updateAllEntriesState(batch_id, "done");
    journal.finishBatch(batch_id, "completed");

    out.completed.reserve(j_entries.size());
    out.metadata_updates.reserve(j_entries.size());
    for (const auto& je : j_entries) {
        out.completed.push_back({je.source, je.target, false});
        out.metadata_updates.push_back({"file_rename", je.source, je.target, false, {}, {}});
        if (out_undo_items != nullptr) {
            // Same-volume NTFS rename preserves volume_serial, file_id_low/high, size_bytes, and mtime_100ns!
            out_undo_items->push_back({je.source, je.target, je.before_id, {}});
        }
    }

    out.ok = true;
    if (j_entries.size() == 1) {
        const std::filesystem::path s(j_entries[0].source);
        const std::filesystem::path d(j_entries[0].target);
        out.message = "Renamed '" + platform::wideToUtf8(s.filename().wstring()) + "' -> '" +
                      platform::wideToUtf8(d.filename().wstring()) + "'.";
    } else {
        out.message = "Renamed " + std::to_string(j_entries.size()) + " file(s).";
    }
    return out;
}

// ---------------------------------------------------------------------------
// 4. Folder Operations
// ---------------------------------------------------------------------------
OperationOutcome FilesystemEngine::createNewFolder(
    std::wstring_view parent_dir,
    std::wstring_view folder_name,
    const ProjectRootsContext& ctx,
    FileIdentity* out_created_identity) {
    OperationOutcome out;
    std::string err;
    if (!platform::validateWindowsLeafName(folder_name, &err)) {
        out.message = err;
        return out;
    }

    std::wstring c_parent;
    const ItemScopeClass cls = ctx.classifyTargetDestinationDir(parent_dir, &c_parent, nullptr, &err);
    if (cls == ItemScopeClass::Unowned) {
        out.message = err;
        return out;
    }

    const auto existing = enumerateDirectoryCaseFolded(c_parent);
    if (existing.contains(platform::caseFold(folder_name))) {
        out.message = "A file or folder already has this name: " + platform::wideToUtf8(folder_name);
        return out;
    }

    const std::wstring target = c_parent + platform::kSepStr + std::wstring(folder_name);
    if (!platform::verifyNoReparseAncestors(target, &err)) {
        out.message = err;
        return out;
    }
    if (!CreateDirectoryW(platform::toExtendedPath(target).c_str(), nullptr)) {
        out.message = "Could not create folder: " + platform::wideToUtf8(folder_name);
        return out;
    }

    if (out_created_identity != nullptr) {
        if (auto fid = platform::queryFileIdentity(target)) {
            *out_created_identity = *fid;
        }
    }
    out.ok = true;
    out.completed.push_back({{}, target, true});
    out.message = "Created folder '" + platform::wideToUtf8(folder_name) + "'.";
    return out;
}

OperationOutcome FilesystemEngine::renameSubfolder(
    std::wstring_view folder_path,
    std::wstring_view new_name,
    const ProjectRootsContext& ctx,
    DurableRecoveryJournal& journal,
    FolderTreeSnapshot* out_tree_before,
    std::string* out_batch_id) {
    OperationOutcome out;
    std::string err;
    std::wstring c_src;
    const ItemScopeClass cls = ctx.classifyExisting(folder_path, &c_src, nullptr, &err);
    if (cls == ItemScopeClass::Unowned) {
        out.message = err;
        return out;
    }
    if (cls == ItemScopeClass::WorkspaceRoot) {
        out.message = "The Workspace directory itself cannot be renamed.";
        return out;
    }
    if (cls == ItemScopeClass::SourceRoot) {
        out.message = "Registered Source root directories cannot be renamed.";
        return out;
    }
    if (!platform::validateWindowsLeafName(new_name, &err)) {
        out.message = err;
        return out;
    }

    const std::filesystem::path sp(c_src);
    const std::wstring old_leaf = sp.filename().wstring();
    if (old_leaf == new_name) {
        out.ok = true;
        out.skipped.push_back(c_src);
        out.message = "Folder name unchanged.";
        return out;
    }

    if (journal.hasBlockingBatches(true)) {
        out.requires_recovery_review = true;
        out.message = "Review unresolved recovery records before renaming folders.";
        return out;
    }

    auto tree = captureFolderTree(c_src, &err);
    if (!tree.has_value()) {
        out.message = err;
        return out;
    }

    const std::wstring parent_dir = platform::normalizeSeparators(sp.parent_path().wstring());
    const std::wstring target = parent_dir + platform::kSepStr + std::wstring(new_name);
    const bool case_only = platform::equalsOrdinalIgnoreCase(old_leaf, new_name);

    const auto siblings = enumerateDirectoryCaseFolded(parent_dir);
    if (!case_only && siblings.contains(platform::caseFold(new_name))) {
        out.message = "Destination is occupied: " + platform::wideToUtf8(target);
        return out;
    }

    JournalEntryRecord je;
    je.idx = 0;
    je.source = c_src;
    je.target = target;
    je.temporary = case_only ? (parent_dir + platform::nat(L"\\.iao_dir_ren_") + platform::utf8ToWide(platform::generateHexId32().substr(0, 12)) + L".tmp") : std::wstring{};
    je.state = "planned";
    je.before_id = tree->entries.at(L".");
    je.is_dir = true;
    je.tree_json = tree->toJson();

    auto bid = journal.beginBatch("folder_rename", {je}, &err);
    if (!bid.has_value()) {
        out.message = err;
        return out;
    }

    bool ok_mv = false;
    if (case_only) {
        if (platform::renameNoOverwrite(c_src, je.temporary, &err)) {
            if (platform::renameNoOverwrite(je.temporary, target, &err)) {
                ok_mv = true;
            } else {
                std::string ignore;
                platform::renameNoOverwrite(je.temporary, c_src, &ignore);
            }
        }
    } else {
        ok_mv = platform::renameNoOverwrite(c_src, target, &err);
    }

    if (!ok_mv || !verifyFolderTree(target, *tree, &err)) {
        journal.finishBatch(*bid, "needs_review", err);
        out.requires_recovery_review = true;
        out.message = err;
        return out;
    }

    journal.updateEntryState(*bid, 0, "done");
    journal.finishBatch(*bid, "completed");

    if (out_batch_id) *out_batch_id = *bid;
    MetadataPathUpdate upd;
    upd.kind = "folder_rename";
    upd.old_path = c_src;
    upd.new_path = target;
    upd.is_dir = true;
    for (const auto& rel : tree->relative_files) {
        upd.descendant_mappings.emplace_back(c_src + platform::kSepStr + rel, target + platform::kSepStr + rel);
    }
    if (out_tree_before) *out_tree_before = std::move(*tree);

    out.ok = true;
    out.completed.push_back({c_src, target, true});
    out.metadata_updates.push_back(std::move(upd));
    out.message = "Renamed folder '" + platform::wideToUtf8(old_leaf) + "' -> '" + platform::wideToUtf8(new_name) + "'.";
    return out;
}

OperationOutcome FilesystemEngine::renameWorkspaceRoot(
    std::wstring_view old_workspace,
    std::wstring_view new_leaf_name) {
    OperationOutcome out;
    std::string err;
    if (!platform::validateWindowsLeafName(new_leaf_name, &err)) {
        out.message = err;
        return out;
    }

    auto c_old = platform::canonicalPath(old_workspace, true, &err);
    if (!c_old.has_value()) {
        out.message = err.empty() ? "Workspace folder does not exist or contains a reparse point." : err;
        return out;
    }

    const DWORD old_attrs = GetFileAttributesW(platform::toExtendedPath(*c_old).c_str());
    if (old_attrs == INVALID_FILE_ATTRIBUTES || (old_attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        platform::pathIsLinkReparse(*c_old, old_attrs)) {
        out.message = "Workspace path is not an accessible directory.";
        return out;
    }

    const std::filesystem::path old_fs(*c_old);
    const std::filesystem::path parent_fs = old_fs.parent_path();
    if (parent_fs.empty() || parent_fs == old_fs) {
        out.message = "Cannot rename a filesystem root drive.";
        return out;
    }

    const std::wstring old_leaf = old_fs.filename().wstring();
    const std::wstring clean_leaf(new_leaf_name);
    if (old_leaf == clean_leaf) {
        out.ok = true;
        out.message = "Workspace name unchanged.";
        out.completed.push_back({*c_old, *c_old, false});
        return out;
    }

    const std::wstring new_ws = platform::normalizeSeparators((parent_fs / std::filesystem::path(clean_leaf)).wstring());
    const bool case_only = platform::equalsOrdinalIgnoreCase(*c_old, new_ws);
    if (!case_only) {
        const DWORD dst_attrs = GetFileAttributesW(platform::toExtendedPath(new_ws).c_str());
        if (dst_attrs != INVALID_FILE_ATTRIBUTES) {
            out.message = "A file or folder with that name already exists.";
            return out;
        }
    }

    // PT-AUD-001: the per-Workspace recovery directory is a SIBLING of the Workspace root
    // (<parent>\.<Name>.iao-recovery), never a child of it.
    const std::wstring old_rec = platform::normalizeSeparators((parent_fs / (L"." + old_leaf + L".iao-recovery")).wstring());
    const std::wstring new_rec = platform::normalizeSeparators((parent_fs / (L"." + clean_leaf + L".iao-recovery")).wstring());
    bool relocate_rec = false;
    if (!case_only) {
        const DWORD old_rec_attrs = GetFileAttributesW(platform::toExtendedPath(old_rec).c_str());
        if (old_rec_attrs != INVALID_FILE_ATTRIBUTES) {
            if ((old_rec_attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 || platform::pathIsLinkReparse(old_rec, old_rec_attrs)) {
                out.message = "Existing recovery storage is not a plain directory; Workspace rename refused (nothing changed).";
                return out;
            }
            // Fail closed BEFORE any mutation if the destination recovery name is already occupied.
            if (GetFileAttributesW(platform::toExtendedPath(new_rec).c_str()) != INVALID_FILE_ATTRIBUTES) {
                out.message = "Recovery storage '" + platform::wideToUtf8(L"." + clean_leaf + L".iao-recovery") +
                              "' already exists next to the Workspace; Workspace rename refused (nothing changed).";
                return out;
            }
            relocate_rec = true;
        }
    }

    if (!MoveFileExW(platform::toExtendedPath(*c_old).c_str(), platform::toExtendedPath(new_ws).c_str(), 0)) {
        out.message = "Could not rename Workspace folder (Win32 error " + std::to_string(GetLastError()) + ").";
        return out;
    }

    auto rollbackWorkspace = [&]() -> bool {
        return MoveFileExW(platform::toExtendedPath(new_ws).c_str(), platform::toExtendedPath(*c_old).c_str(), 0) != 0;
    };

    if (relocate_rec) {
        if (!MoveFileExW(platform::toExtendedPath(old_rec).c_str(), platform::toExtendedPath(new_rec).c_str(), 0)) {
            const DWORD werr = GetLastError();
            out.message = "Could not relocate recovery storage (Win32 error " + std::to_string(werr) + "); ";
            out.message += rollbackWorkspace() ? "Workspace rename was rolled back; nothing changed."
                                                : "ROLLBACK FAILED: Workspace folder is now '" + platform::wideToUtf8(new_ws) +
                                                      "'; reconnect it manually.";
            return out;
        }
        std::string jerr;
        if (!DurableRecoveryJournal::rewriteRecordedRoots(new_rec, *c_old, new_ws, old_rec, new_rec, &jerr)) {
            const bool rec_back = MoveFileExW(platform::toExtendedPath(new_rec).c_str(), platform::toExtendedPath(old_rec).c_str(), 0) != 0;
            const bool ws_back = rec_back && rollbackWorkspace();
            out.message = "Could not update recovery journal paths (" + jerr + "); ";
            out.message += ws_back ? "Workspace rename was rolled back; nothing changed."
                                   : "ROLLBACK INCOMPLETE: recovery storage is at '" + platform::wideToUtf8(rec_back ? old_rec : new_rec) +
                                         "' and Workspace at '" + platform::wideToUtf8(ws_back ? *c_old : new_ws) + "'; resolve manually.";
            return out;
        }
    }

    out.ok = true;
    out.message = "Renamed Workspace folder to " + platform::wideToUtf8(clean_leaf) + ".";
    out.completed.push_back({*c_old, new_ws, false});
    return out;
}
OperationOutcome FilesystemEngine::moveSubfolder(
    const PendingFolderCut& folder_cut,
    std::wstring_view destination_parent_dir,
    const ProjectRootsContext& ctx,
    DurableRecoveryJournal& journal,
    std::string* out_batch_id) {
    OperationOutcome out;
    std::string err;
    std::wstring c_src;
    const ItemScopeClass src_cls = ctx.classifyExisting(folder_cut.path, &c_src, nullptr, &err);
    if (src_cls == ItemScopeClass::Unowned || src_cls == ItemScopeClass::WorkspaceRoot || src_cls == ItemScopeClass::SourceRoot) {
        out.message = err.empty() ? "Root directories cannot be moved." : err;
        return out;
    }

    std::wstring c_dest_parent;
    const ItemScopeClass dst_cls = ctx.classifyTargetDestinationDir(destination_parent_dir, &c_dest_parent, nullptr, &err);
    if (dst_cls == ItemScopeClass::Unowned) {
        out.message = err;
        return out;
    }

    const std::filesystem::path sp(c_src);
    const std::wstring leaf = sp.filename().wstring();
    const std::wstring target = c_dest_parent + platform::kSepStr + leaf;
    if (platform::equalsOrdinalIgnoreCase(c_src, target)) {
        out.ok = true;
        out.skipped.push_back(c_src);
        out.message = "Folder already in destination; unchanged.";
        return out;
    }
    if (platform::isSubpathOrEqual(target, c_src)) {
        out.message = "Cannot move a folder into itself or its descendants.";
        return out;
    }

    const auto src_id = platform::queryFileIdentity(c_src, &err);
    const auto dst_id = platform::queryFileIdentity(c_dest_parent, &err);
    if (!src_id.has_value() || !dst_id.has_value()) {
        out.message = err;
        return out;
    }
    if (src_id->volume_serial != dst_id->volume_serial) {
        out.message = "Folder moves require the same volume; no copy/delete fallback is used.";
        return out;
    }

    const auto siblings = enumerateDirectoryCaseFolded(c_dest_parent);
    if (siblings.contains(platform::caseFold(leaf))) {
        out.message = "Destination is occupied: " + platform::wideToUtf8(target);
        return out;
    }
    if (!verifyFolderTree(c_src, folder_cut.tree, &err)) {
        out.message = err;
        return out;
    }
    if (journal.hasBlockingBatches(true)) {
        out.requires_recovery_review = true;
        out.message = "Review unresolved recovery records before moving folders.";
        return out;
    }

    JournalEntryRecord je;
    je.idx = 0;
    je.source = c_src;
    je.target = target;
    je.state = "planned";
    je.before_id = *src_id;
    je.is_dir = true;
    je.tree_json = folder_cut.tree.toJson();

    auto bid = journal.beginBatch("folder_move", {je}, &err);
    if (!bid.has_value()) {
        out.message = err;
        return out;
    }
    if (!platform::renameNoOverwrite(c_src, target, &err) ||
        !verifyFolderTree(target, folder_cut.tree, &err)) {
        journal.finishBatch(*bid, "needs_review", err);
        out.requires_recovery_review = true;
        out.message = err;
        return out;
    }

    journal.updateEntryState(*bid, 0, "done");
    journal.finishBatch(*bid, "completed");
    if (out_batch_id) *out_batch_id = *bid;

    MetadataPathUpdate upd;
    upd.kind = "folder_move";
    upd.old_path = c_src;
    upd.new_path = target;
    upd.is_dir = true;
    for (const auto& rel : folder_cut.tree.relative_files) {
        upd.descendant_mappings.emplace_back(c_src + platform::kSepStr + rel, target + platform::kSepStr + rel);
    }

    out.ok = true;
    out.completed.push_back({c_src, target, true});
    out.metadata_updates.push_back(std::move(upd));
    out.message = "Moved folder '" + platform::wideToUtf8(leaf) + "'.";
    return out;
}

// ---------------------------------------------------------------------------
// 5. Managed Undoable Deletion & Recycle Bin
// ---------------------------------------------------------------------------
OperationOutcome FilesystemEngine::managedDeleteFiles(
    const std::vector<std::wstring>& workspace_files,
    const ProjectRootsContext& ctx,
    DurableRecoveryJournal& journal,
    std::vector<std::string>* out_journal_batch_ids,
    const EngineProgressSink* progress) {
    OperationOutcome out;
    if (workspace_files.empty()) {
        out.message = "Select one or more Workspace files to delete.";
        return out;
    }
    if (journal.hasBlockingBatches(true)) {
        out.requires_recovery_review = true;
        out.message = "Review unresolved recovery records before deleting files.";
        return out;
    }

    struct VerifiedTarget {
        std::wstring path;
        FileIdentity id;
    };
    std::vector<VerifiedTarget> targets;
    std::string err;
    for (const auto& raw : workspace_files) {
        std::wstring c_path;
        if (ctx.classifyExisting(raw, &c_path, nullptr, &err) != ItemScopeClass::WorkspaceFileOrSub) {
            out.message = "Managed undoable deletion is restricted to Workspace files.";
            return out;
        }
        auto fid = platform::queryFileIdentity(c_path, &err);
        if (!fid.has_value() || fid->is_directory) {
            out.message = err.empty() ? "Invalid file for managed deletion." : err;
            return out;
        }
        targets.push_back({std::move(c_path), *fid});
    }

    if (progress && progress->onStartRunning) {
        progress->onStartRunning(static_cast<std::int64_t>(targets.size()), 0);
    }

    for (const auto& t : targets) {
        const std::filesystem::path sp(t.path);
        const std::wstring slot_dir = journal.managedStorageRoot() + platform::kSepStr + platform::utf8ToWide(platform::generateHexId32());
        std::error_code ec;
        std::filesystem::create_directories(slot_dir, ec);
        const std::wstring stored_target = slot_dir + platform::kSepStr + sp.filename().wstring();

        FolderTreeSnapshot single_tree;
        single_tree.entries.emplace(L".", t.id);

        JournalEntryRecord je;
        je.idx = 0;
        je.source = t.path;
        je.target = stored_target;
        je.state = "planned";
        je.before_id = t.id;
        je.is_dir = false;
        je.tree_json = single_tree.toJson();

        auto bid = journal.beginBatch("managed_delete", {je}, &err);
        if (!bid.has_value()) {
            out.failed.push_back({t.path, err});
            break;
        }
        if (!platform::renameNoOverwrite(t.path, stored_target, &err)) {
            journal.finishBatch(*bid, "needs_review", err);
            out.failed.push_back({t.path, err});
            break;
        }
        journal.updateEntryState(*bid, 0, "done");
        journal.finishBatch(*bid, "completed");

        if (out_journal_batch_ids) out_journal_batch_ids->push_back(*bid);
        out.completed.push_back({t.path, stored_target, false});
        if (progress && progress->onAdvance) {
            progress->onAdvance(1, 0, 0, 0, platform::wideToUtf8(sp.filename().wstring()));
        }
    }

    out.ok = out.failed.empty() && !out.completed.empty();
    out.message = "Retained " + std::to_string(out.completed.size()) + " of " +
                  std::to_string(targets.size()) + " file(s) in recovery storage.";
    return out;
}

OperationOutcome FilesystemEngine::managedDeleteFolder(
    std::wstring_view workspace_subfolder,
    const ProjectRootsContext& ctx,
    DurableRecoveryJournal& journal,
    std::string* out_journal_batch_id) {
    OperationOutcome out;
    std::string err;
    std::wstring c_dir;
    if (ctx.classifyExisting(workspace_subfolder, &c_dir, nullptr, &err) != ItemScopeClass::WorkspaceFileOrSub) {
        out.message = "Only non-root Workspace subfolders can be placed in managed recovery storage.";
        return out;
    }
    if (journal.hasBlockingBatches(true)) {
        out.requires_recovery_review = true;
        out.message = "Review unresolved recovery records before deleting folders.";
        return out;
    }
    auto tree = captureFolderTree(c_dir, &err);
    if (!tree.has_value()) {
        out.message = err;
        return out;
    }

    const std::filesystem::path sp(c_dir);
    const std::wstring slot_dir = journal.managedStorageRoot() + platform::kSepStr + platform::utf8ToWide(platform::generateHexId32());
    std::error_code ec;
    std::filesystem::create_directories(slot_dir, ec);
    const std::wstring stored_target = slot_dir + platform::kSepStr + sp.filename().wstring();

    JournalEntryRecord je;
    je.idx = 0;
    je.source = c_dir;
    je.target = stored_target;
    je.state = "planned";
    je.before_id = tree->entries.at(L".");
    je.is_dir = true;
    je.tree_json = tree->toJson();

    auto bid = journal.beginBatch("managed_delete", {je}, &err);
    if (!bid.has_value()) {
        out.message = err;
        return out;
    }
    if (!platform::renameNoOverwrite(c_dir, stored_target, &err) ||
        !verifyFolderTree(stored_target, *tree, &err)) {
        journal.finishBatch(*bid, "needs_review", err);
        out.requires_recovery_review = true;
        out.message = err;
        return out;
    }
    journal.updateEntryState(*bid, 0, "done");
    journal.finishBatch(*bid, "completed");

    if (out_journal_batch_id) *out_journal_batch_id = *bid;
    out.ok = true;
    out.completed.push_back({c_dir, stored_target, true});
    out.message = "Folder retained in recovery storage. Ctrl+Z restores it.";
    return out;
}

OperationOutcome FilesystemEngine::restoreManagedDeleteBatch(
    std::string_view batch_id,
    const ProjectRootsContext& ctx,
    DurableRecoveryJournal& journal) {
    OperationOutcome out;
    auto batch_opt = journal.getBatch(batch_id);
    if (!batch_opt.has_value() || batch_opt->entries.empty()) {
        out.message = "Managed deletion record not found.";
        return out;
    }
    const auto& je = batch_opt->entries[0];
    std::string err;

    auto c_orig = platform::canonicalPath(je.source, false, &err);
    if (!c_orig.has_value() || !platform::isStrictSubpath(*c_orig, ctx.workspace_root)) {
        out.message = "Original destination is outside Workspace.";
        return out;
    }
    auto c_stored = platform::canonicalPath(je.target, false, &err);
    const auto c_storage_root = platform::canonicalPath(journal.managedStorageRoot(), true, &err);
    if (!c_stored.has_value() || !c_storage_root.has_value() || !platform::isStrictSubpath(*c_stored, *c_storage_root)) {
        out.message = "Retained item path is outside the recovery storage area.";
        return out;
    }

    // Verify original location is unoccupied
    const std::filesystem::path orig_p(*c_orig);
    const auto siblings = enumerateDirectoryCaseFolded(orig_p.parent_path().wstring());
    if (siblings.contains(platform::caseFold(orig_p.filename().wstring()))) {
        out.message = "Restore destination is occupied: " + platform::wideToUtf8(*c_orig);
        return out;
    }

    if (je.is_dir) {
        auto exp_tree = FolderTreeSnapshot::fromJson(je.tree_json);
        if (!exp_tree.has_value() || !verifyFolderTree(*c_stored, *exp_tree, &err)) {
            out.message = err.empty() ? "Retained folder failed verification." : err;
            return out;
        }
    } else {
        auto cur_id = platform::queryFileIdentity(*c_stored, &err);
        if (!cur_id.has_value() || !je.before_id.matchesRelocated(*cur_id)) {
            out.message = "Retained file was modified or missing.";
            return out;
        }
    }

    if (!platform::renameNoOverwrite(*c_stored, *c_orig, &err)) {
        out.message = err;
        return out;
    }
    journal.markRestored(batch_id);

    // Best-effort cleanup of the now-empty UUID storage slot folder
    RemoveDirectoryW(platform::toExtendedPath( std::filesystem::path(*c_stored).parent_path().wstring() ).c_str());

    out.ok = true;
    out.completed.push_back({*c_stored, *c_orig, je.is_dir});
    out.message = "Restored '" + platform::wideToUtf8(orig_p.filename().wstring()) + "' from recovery storage.";
    return out;
}

OperationOutcome FilesystemEngine::recycleFiles(
    const std::vector<std::wstring>& paths,
    const ProjectRootsContext& ctx,
    const platform::TrashFunction& custom_trash,
    const EngineProgressSink* progress) {
    OperationOutcome out;
    if (paths.empty()) {
        out.message = "Select one or more files to move to Recycle Bin.";
        return out;
    }

    struct VerifiedRecycleTarget {
        std::wstring path;
        FileIdentity id;
    };
    std::vector<VerifiedRecycleTarget> verified;
    std::string err;
    for (const auto& raw : paths) {
        std::wstring canon;
        const ItemScopeClass cls = ctx.classifyExisting(raw, &canon, nullptr, &err);
        if (cls == ItemScopeClass::Unowned) {
            out.message = err;
            return out;
        }
        if (cls == ItemScopeClass::WorkspaceRoot || cls == ItemScopeClass::SourceRoot) {
            out.message = "Root directories cannot be deleted.";
            return out;
        }
        if (cls == ItemScopeClass::SourceFileOrSub && !isSupportedImageExtension(canon)) {
            out.message = "Only verified image files may be recycled from Source.";
            return out;
        }
        auto fid = platform::queryFileIdentity(canon, &err);
        if (!fid.has_value() || fid->is_directory) {
            out.message = err.empty() ? "Use folder deletion to recycle a folder." : err;
            return out;
        }
        verified.push_back({std::move(canon), *fid});
    }

    const platform::TrashFunction trash_fn = custom_trash ? custom_trash : &platform::recycleSingleItemWithShell;
    if (progress && progress->onStartRunning) {
        progress->onStartRunning(static_cast<std::int64_t>(verified.size()), 0);
    }

    for (const auto& item : verified) {
        std::string step_err;
        auto live_id = platform::queryFileIdentity(item.path, &step_err);
        if (!live_id.has_value() || !item.id.matchesRelocated(*live_id)) {
            out.failed.push_back({item.path, "File changed or vanished before recycling."});
            if (progress && progress->onAdvance) progress->onAdvance(0, 1, 0, 0, {});
            continue;
        }
        if (!trash_fn(item.path, &step_err)) {
            out.failed.push_back({item.path, step_err});
            if (progress && progress->onAdvance) progress->onAdvance(0, 1, 0, 0, {});
            continue;
        }
        out.completed.push_back({item.path, {}, false});
        if (progress && progress->onAdvance) {
            const std::filesystem::path p(item.path);
            progress->onAdvance(1, 0, 0, 0, platform::wideToUtf8(p.filename().wstring()));
        }
    }

    out.ok = out.failed.empty() && !out.completed.empty();
    out.message = "Moved " + std::to_string(out.completed.size()) + " file(s) to Windows Recycle Bin" +
                  (out.failed.empty() ? " (restore from Recycle Bin if needed)." : ("; failed " + std::to_string(out.failed.size()) + "."));
    return out;
}

OperationOutcome FilesystemEngine::recycleSubfolder(
    std::wstring_view folder_path,
    const ProjectRootsContext& ctx,
    const platform::TrashFunction& custom_trash) {
    OperationOutcome out;
    std::string err;
    std::wstring canon;
    const ItemScopeClass cls = ctx.classifyExisting(folder_path, &canon, nullptr, &err);
    if (cls == ItemScopeClass::Unowned) {
        out.message = err;
        return out;
    }
    if (cls == ItemScopeClass::WorkspaceRoot) {
        out.message = "The Workspace directory itself cannot be deleted.";
        return out;
    }
    if (cls == ItemScopeClass::SourceRoot) {
        out.message = "Registered Source root directories cannot be deleted.";
        return out;
    }

    auto fid = platform::queryFileIdentity(canon, &err);
    if (!fid.has_value() || !fid->is_directory) {
        out.message = "Folder is missing or invalid.";
        return out;
    }

    const platform::TrashFunction trash_fn = custom_trash ? custom_trash : &platform::recycleSingleItemWithShell;
    if (!trash_fn(canon, &err)) {
        out.failed.push_back({canon, err});
        out.message = "Failed to move folder to Recycle Bin: " + err;
        return out;
    }

    const std::filesystem::path sp(canon);
    out.ok = true;
    out.completed.push_back({canon, {}, true});
    out.message = "Moved '" + platform::wideToUtf8(sp.filename().wstring()) + "' to Windows Recycle Bin (restore from Recycle Bin if needed).";
    return out;
}

// ---------------------------------------------------------------------------
// 6. Workspace Duplicate Detection & Safe Group Recycling
// ---------------------------------------------------------------------------
DuplicateScanResult FilesystemEngine::scanWorkspaceDuplicates(
    const std::vector<std::wstring>& workspace_asset_paths,
    const EngineProgressSink* progress) {
    DuplicateScanResult res;

    // Optimization: group by exact byte size FIRST! Unique file sizes CANNOT have identical SHA-256!
    // This eliminates >95% of disk reads on real game libraries while remaining 100% exact!
    std::unordered_set<std::wstring> seen_cf;
    std::unordered_map<std::uint64_t, std::vector<std::pair<std::wstring, FileIdentity>>> by_size;

    for (const auto& raw : workspace_asset_paths) {
        const std::wstring norm = platform::normalizeSeparators(raw);
        const std::wstring cf = platform::caseFold(norm);
        if (!seen_cf.insert(cf).second) continue;

        std::string err;
        auto fid = platform::queryFileIdentity(norm, &err);
        if (!fid.has_value() || fid->is_directory) {
            res.errors.push_back({norm, err.empty() ? "Missing or inaccessible file" : err});
            continue;
        }
        by_size[fid->size_bytes].emplace_back(norm, *fid);
    }

    std::vector<std::pair<std::wstring, FileIdentity>> hash_candidates;
    std::uint64_t total_bytes = 0;
    for (auto& [sz, vec] : by_size) {
        if (vec.size() >= 2) {
            for (auto& item : vec) {
                total_bytes += sz;
                hash_candidates.push_back(std::move(item));
            }
        }
    }

    if (progress && progress->onStartRunning) {
        progress->onStartRunning(static_cast<std::int64_t>(hash_candidates.size()), total_bytes);
    }

    std::unordered_map<std::string, std::vector<DuplicateItemRecord>> by_hash;
    std::vector<std::string> hash_order;

    for (const auto& [path, fid] : hash_candidates) {
        std::string err;
        auto snap = platform::captureVerifiedSnapshot(path, &err);
        if (!snap.has_value()) {
            res.errors.push_back({path, err});
            continue;
        }
        auto [it, inserted] = by_hash.try_emplace(snap->sha256_hex);
        if (inserted) hash_order.push_back(snap->sha256_hex);
        it->second.push_back({snap->path, snap->identity, snap->sha256_hex});
        if (progress && progress->onAdvance) {
            progress->onAdvance(1, 0, 0, snap->identity.size_bytes, {});
        }
    }

    for (const auto& h : hash_order) {
        auto& grp = by_hash[h];
        if (grp.size() >= 2) {
            std::sort(grp.begin(), grp.end(), [](const auto& a, const auto& b) {
                return platform::caseFold(a.path) < platform::caseFold(b.path);
            });
            res.groups.emplace_back(h, std::move(grp));
        }
    }
    return res;
}

std::vector<std::wstring> FilesystemEngine::suggestedDuplicateSelection(const DuplicateScanResult& scan) {
    std::vector<std::wstring> selected;
    for (const auto& [_, grp] : scan.groups) {
        for (std::size_t i = 1; i < grp.size(); ++i) {
            selected.push_back(grp[i].path);
        }
    }
    return selected;
}

OperationOutcome FilesystemEngine::recycleDuplicateSelection(
    const DuplicateScanResult& scan,
    const std::vector<std::wstring>& selected_paths,
    const ProjectRootsContext& ctx,
    const platform::TrashFunction& custom_trash) {
    OperationOutcome out;
    const platform::TrashFunction trash_fn = custom_trash ? custom_trash : &platform::recycleSingleItemWithShell;

    std::unordered_set<std::wstring> sel_cf;
    for (const auto& s : selected_paths) {
        sel_cf.insert(platform::caseFold(platform::normalizeSeparators(s)));
    }

    // Build path_cf -> (group_index, item_index)
    std::unordered_map<std::wstring, std::pair<std::size_t, std::size_t>> lookup;
    for (std::size_t gi = 0; gi < scan.groups.size(); ++gi) {
        const auto& grp = scan.groups[gi].second;
        for (std::size_t ii = 0; ii < grp.size(); ++ii) {
            lookup[platform::caseFold(grp[ii].path)] = {gi, ii};
        }
    }

    for (const auto& raw_sel : selected_paths) {
        const std::wstring norm_sel = platform::normalizeSeparators(raw_sel);
        const std::wstring cf = platform::caseFold(norm_sel);
        const auto it = lookup.find(cf);
        if (it == lookup.end()) {
            out.failed.push_back({norm_sel, "Selected path is not in any duplicate group."});
            continue;
        }

        const auto& grp = scan.groups[it->second.first].second;
        const auto& target_rec = grp[it->second.second];

        // Find at least one unselected keeper in the same group
        const DuplicateItemRecord* keeper = nullptr;
        for (const auto& member : grp) {
            if (!sel_cf.contains(platform::caseFold(member.path))) {
                keeper = &member;
                break;
            }
        }
        if (keeper == nullptr) {
            out.failed.push_back({norm_sel, "At least one copy in each duplicate group must be retained."});
            continue;
        }

        // Verify Workspace containment
        std::string err;
        std::wstring c_target;
        if (ctx.classifyExisting(target_rec.path, &c_target, nullptr, &err) != ItemScopeClass::WorkspaceFileOrSub) {
            out.failed.push_back({norm_sel, "Only Workspace duplicates can be recycled."});
            continue;
        }

        // Re-verify retained keeper BEFORE every single removal!
        auto keeper_snap = platform::captureVerifiedSnapshot(keeper->path, &err);
        if (!keeper_snap.has_value() ||
            !keeper->identity.matchesExact(keeper_snap->identity) ||
            keeper_snap->sha256_hex != keeper->sha256_hex) {
            out.failed.push_back({norm_sel, "Retained duplicate copy was modified or deleted; aborting group removal."});
            continue;
        }

        // Re-verify target exact identity & SHA-256
        auto target_snap = platform::captureVerifiedSnapshot(c_target, &err);
        if (!target_snap.has_value() ||
            !target_rec.identity.matchesExact(target_snap->identity) ||
            target_snap->sha256_hex != target_rec.sha256_hex) {
            out.failed.push_back({norm_sel, "Target duplicate was modified or replaced since scan."});
            continue;
        }

        if (!trash_fn(c_target, &err)) {
            out.failed.push_back({norm_sel, err});
            continue;
        }
        out.completed.push_back({c_target, {}, false});
    }

    out.ok = out.failed.empty() && !out.completed.empty();
    out.message = "Recycled " + std::to_string(out.completed.size()) + " duplicate(s); " +
                  std::to_string(out.failed.size()) + " failed.";
    return out;
}

// ---------------------------------------------------------------------------
// 7. UTF-8-BOM CSV Export
// ---------------------------------------------------------------------------
bool FilesystemEngine::exportAssetsCsv(
    const std::vector<AssetEntry>& assets,
    std::wstring_view output_csv_path,
    std::string* error_out) {
    auto csvEscape = [](std::string_view raw) -> std::string {
        // CSV/formula injection hardening (OWASP): a filename such as "=HYPERLINK(...)" or "+cmd|..." would
        // be evaluated by Excel/LibreOffice when the export is opened. Prefix such cells with an apostrophe.
        std::string s(raw);
        if (!s.empty() && (s.front() == '=' || s.front() == '+' || s.front() == '-' || s.front() == '@' ||
                           s.front() == '\t' || s.front() == '\r')) {
            s.insert(s.begin(), '\'');
        }
        bool need_quotes = false;
        for (char c : s) {
            if (c == ',' || c == '"' || c == '\r' || c == '\n') {
                need_quotes = true;
                break;
            }
        }
        if (!need_quotes) return s;
        std::string out = "\"";
        for (char c : s) {
            if (c == '"') out += "\"\"";
            else out.push_back(c);
        }
        out.push_back('"');
        return out;
    };

    std::string buf;
    buf.reserve(assets.size() * 96 + 64);
    // UTF-8 BOM matching RC6.2 encoding='utf-8-sig'
    buf.append("\xEF\xBB\xBF");
    buf.append("Filename,Path,Width,Height,Bytes\r\n");

    for (const auto& a : assets) {
        std::uint32_t w = a.width;
        std::uint32_t h = a.height;
        if ((w == 0 || h == 0) && !a.online_only) {
            const auto probe = DirectoryScanner::probeImageHeaderFast(a.path);
            if (probe.ok) {
                w = probe.width;
                h = probe.height;
            }
        }
        buf += csvEscape(a.name_utf8);
        buf.push_back(',');
        buf += csvEscape(platform::wideToUtf8(a.path));
        buf.push_back(',');
        buf += std::to_string(w);
        buf.push_back(',');
        buf += std::to_string(h);
        buf.push_back(',');
        buf += std::to_string(a.size_bytes);
        buf.append("\r\n");
    }

    return platform::atomicWriteFile(output_csv_path, buf, error_out);
}

}  // namespace iao
