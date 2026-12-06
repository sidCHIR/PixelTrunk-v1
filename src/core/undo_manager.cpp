#include "core/undo_manager.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "platform/win32_compat.hpp"

#include <algorithm>
#include <filesystem>

namespace iao {

namespace {

bool isDirectoryCompletelyEmpty(std::wstring_view dir_path, std::string* error_out) {
    const std::wstring pattern = platform::toExtendedPath(dir_path) + platform::nat(L"\\*");
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(
        pattern.c_str(),
        FindExInfoBasic,
        &fd,
        FindExSearchNameMatch,
        nullptr,
        FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) {
        if (error_out) *error_out = "Unable to inspect folder before undo.";
        return false;
    }
    bool empty = true;
    do {
        const std::wstring_view name(fd.cFileName);
        if (name == L"." || name == L"..") {
            continue;
        }
        empty = false;
        break;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (!empty && error_out) {
        *error_out = "Cannot undo New Folder because the folder is no longer empty.";
    }
    return empty;
}

void collectRestoredIdentitiesRecursive(
    std::wstring_view path,
    std::vector<std::pair<std::wstring, FileIdentity>>& out) {
    auto fid = platform::queryFileIdentity(path);
    if (!fid.has_value()) {
        return;
    }
    const std::wstring norm = platform::stripExtendedPrefix(platform::normalizeSeparators(path));
    out.emplace_back(norm, *fid);
    if (!fid->is_directory) {
        return;
    }

    const std::wstring pattern = platform::toExtendedPath(norm) + platform::nat(L"\\*");
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(
        pattern.c_str(),
        FindExInfoBasic,
        &fd,
        FindExSearchNameMatch,
        nullptr,
        FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        const std::wstring_view name(fd.cFileName);
        if (name == L"." || name == L"..") continue;
        if (platform::isLinkReparse(fd.dwFileAttributes, fd.dwReserved0)) continue;
        collectRestoredIdentitiesRecursive(norm + platform::kSepStr + std::wstring(name), out);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

}  // namespace

void UndoManager::recordCopy(std::string_view project_id, std::vector<UndoableCopyItem> items) {
    if (project_id.empty() || items.empty()) return;
    UndoOperation op;
    op.kind = UndoOpKind::Copy;
    op.label = "Copy (" + std::to_string(items.size()) + " file(s))";
    op.copy_items = std::move(items);

    std::lock_guard lock(mutex_);
    stacks_[std::string(project_id)].push_back(std::move(op));
}

void UndoManager::recordNewFolder(
    std::string_view project_id,
    std::wstring folder_path,
    const FileIdentity& identity) {
    if (project_id.empty() || folder_path.empty() || !identity.valid) return;
    UndoOperation op;
    op.kind = UndoOpKind::NewFolder;
    const std::filesystem::path fp(folder_path);
    op.label = "New Folder '" + platform::wideToUtf8(fp.filename().wstring()) + "'";
    op.folder_path = std::move(folder_path);
    op.folder_identity = identity;

    std::lock_guard lock(mutex_);
    stacks_[std::string(project_id)].push_back(std::move(op));
}

void UndoManager::recordRename(std::string_view project_id, std::vector<UndoableRenameOrMoveItem> items) {
    if (project_id.empty() || items.empty()) return;
    UndoOperation op;
    op.kind = UndoOpKind::Rename;
    op.label = (items.size() == 1)
                   ? "Rename '" + platform::wideToUtf8(std::filesystem::path(items[0].current_path).filename().wstring()) + "'"
                   : "Batch Rename (" + std::to_string(items.size()) + " file(s))";
    op.relocate_items = std::move(items);

    std::lock_guard lock(mutex_);
    stacks_[std::string(project_id)].push_back(std::move(op));
}

void UndoManager::recordMove(std::string_view project_id, std::vector<UndoableRenameOrMoveItem> items) {
    if (project_id.empty() || items.empty()) return;
    UndoOperation op;
    op.kind = UndoOpKind::Move;
    op.label = "Move (" + std::to_string(items.size()) + " file(s))";
    op.relocate_items = std::move(items);

    std::lock_guard lock(mutex_);
    stacks_[std::string(project_id)].push_back(std::move(op));
}

void UndoManager::recordFolderRename(
    std::string_view project_id,
    std::wstring original_dir,
    std::wstring current_dir,
    FolderTreeSnapshot tree) {
    if (project_id.empty() || original_dir.empty() || current_dir.empty()) return;
    UndoOperation op;
    op.kind = UndoOpKind::FolderRename;
    op.label = "Rename Folder '" + platform::wideToUtf8(std::filesystem::path(current_dir).filename().wstring()) + "'";
    op.original_dir = std::move(original_dir);
    op.current_dir = std::move(current_dir);
    op.folder_tree = std::move(tree);

    std::lock_guard lock(mutex_);
    // Single entry per folder rename (fixes RC6.2 Bug B3 double-undo defect!)
    stacks_[std::string(project_id)].push_back(std::move(op));
}

void UndoManager::recordFolderMove(
    std::string_view project_id,
    std::wstring original_dir,
    std::wstring current_dir,
    FolderTreeSnapshot tree) {
    if (project_id.empty() || original_dir.empty() || current_dir.empty()) return;
    UndoOperation op;
    op.kind = UndoOpKind::FolderMove;
    op.label = "Move Folder '" + platform::wideToUtf8(std::filesystem::path(current_dir).filename().wstring()) + "'";
    op.original_dir = std::move(original_dir);
    op.current_dir = std::move(current_dir);
    op.folder_tree = std::move(tree);

    std::lock_guard lock(mutex_);
    stacks_[std::string(project_id)].push_back(std::move(op));
}

void UndoManager::recordManagedDelete(std::string_view project_id, std::vector<std::string> batch_ids) {
    if (project_id.empty() || batch_ids.empty()) return;
    UndoOperation op;
    op.kind = UndoOpKind::ManagedDelete;
    op.label = "Managed Delete (" + std::to_string(batch_ids.size()) + " item(s))";
    op.journal_batch_ids = std::move(batch_ids);

    std::lock_guard lock(mutex_);
    stacks_[std::string(project_id)].push_back(std::move(op));
}

void UndoManager::recordHideLibrary(std::string_view project_id, std::vector<std::wstring> hidden_paths) {
    if (project_id.empty() || hidden_paths.empty()) return;
    UndoOperation op;
    op.kind = UndoOpKind::HideLibrary;
    op.label = "Hide from Library (" + std::to_string(hidden_paths.size()) + " item(s))";
    op.hidden_paths = std::move(hidden_paths);

    std::lock_guard lock(mutex_);
    stacks_[std::string(project_id)].push_back(std::move(op));
}

bool UndoManager::canUndo(std::string_view project_id) const {
    std::lock_guard lock(mutex_);
    const auto it = stacks_.find(std::string(project_id));
    return it != stacks_.end() && !it->second.empty();
}

std::size_t UndoManager::undoCount(std::string_view project_id) const {
    std::lock_guard lock(mutex_);
    const auto it = stacks_.find(std::string(project_id));
    return (it != stacks_.end()) ? it->second.size() : 0;
}

std::string UndoManager::peekUndoLabel(std::string_view project_id) const {
    std::lock_guard lock(mutex_);
    const auto it = stacks_.find(std::string(project_id));
    if (it == stacks_.end() || it->second.empty()) {
        return {};
    }
    return it->second.back().label;
}

void UndoManager::clearProject(std::string_view project_id) {
    std::lock_guard lock(mutex_);
    stacks_.erase(std::string(project_id));
}

void UndoManager::clearAll() {
    std::lock_guard lock(mutex_);
    stacks_.clear();
}

OperationOutcome UndoManager::undoLast(
    const ProjectRootsContext& ctx,
    DurableRecoveryJournal& journal,
    const EngineProgressSink* progress) {
    OperationOutcome out;
    if (ctx.project_id.empty()) {
        out.message = "No active project.";
        return out;
    }

    UndoOperation top_op;
    {
        std::lock_guard lock(mutex_);
        auto it = stacks_.find(ctx.project_id);
        if (it == stacks_.end() || it->second.empty()) {
            out.message = "Nothing to undo.";
            return out;
        }
        top_op = it->second.back();
    }

    // HideLibrary has zero filesystem mutation and zero journal gate
    if (top_op.kind == UndoOpKind::HideLibrary) {
        {
            std::lock_guard lock(mutex_);
            auto it = stacks_.find(ctx.project_id);
            if (it != stacks_.end() && !it->second.empty()) {
                it->second.pop_back();
            }
        }
        MetadataPathUpdate upd;
        upd.kind = "unhide_items";
        upd.paths = top_op.hidden_paths;
        out.ok = true;
        for (const auto& p : top_op.hidden_paths) {
            out.completed.push_back({p, p, false});
        }
        out.metadata_updates.push_back(std::move(upd));
        out.message = "Restored " + std::to_string(top_op.hidden_paths.size()) + " hidden library item(s).";
        return out;
    }

    // Journaled undo operations check recovery gate first
    const bool requires_journal_gate =
        (top_op.kind == UndoOpKind::Rename ||
         top_op.kind == UndoOpKind::Move ||
         top_op.kind == UndoOpKind::FolderRename ||
         top_op.kind == UndoOpKind::FolderMove ||
         top_op.kind == UndoOpKind::ManagedDelete);

    if (requires_journal_gate && journal.hasBlockingBatches(true)) {
        out.requires_recovery_review = true;
        out.message = "Review unresolved recovery records before undoing filesystem operations.";
        return out;
    }

    std::vector<std::pair<std::wstring, FileIdentity>> restored_identities;
    switch (top_op.kind) {
        case UndoOpKind::Copy:
            out = executeUndoCopy(top_op, ctx);
            break;
        case UndoOpKind::NewFolder:
            out = executeUndoNewFolder(top_op, ctx);
            break;
        case UndoOpKind::Rename:
            out = executeUndoRename(top_op, ctx, journal, progress, &restored_identities);
            break;
        case UndoOpKind::Move:
            out = executeUndoMove(top_op, ctx, journal, progress, &restored_identities);
            break;
        case UndoOpKind::FolderRename:
        case UndoOpKind::FolderMove:
            out = executeUndoFolderRelocate(top_op, ctx, journal, &restored_identities);
            break;
        case UndoOpKind::ManagedDelete:
            out = executeUndoManagedDelete(top_op, ctx, journal, &restored_identities);
            break;
        case UndoOpKind::HideLibrary:
            break;
    }

    {
        std::lock_guard lock(mutex_);
        auto it = stacks_.find(ctx.project_id);
        if (it != stacks_.end() && !it->second.empty()) {
            if (out.ok && out.failed.empty()) {
                it->second.pop_back();
            } else if (!out.completed.empty()) {
                // Partial completion: update top_op in place with remaining items
                it->second.back() = top_op;
            }
            if (!restored_identities.empty()) {
                refreshPriorIdentitiesLocked(ctx.project_id, restored_identities);
            }
        }
    }

    return out;
}

OperationOutcome UndoManager::executeUndoCopy(UndoOperation& op, const ProjectRootsContext& ctx) {
    OperationOutcome out;
    std::vector<std::wstring> verified_paths;
    verified_paths.reserve(op.copy_items.size());

    // Pre-validate ALL copied items before deleting any file
    for (const auto& item : op.copy_items) {
        std::string err;
        std::wstring c_path;
        const ItemScopeClass cls = ctx.classifyExisting(item.created_path, &c_path, nullptr, &err);
        if (cls != ItemScopeClass::WorkspaceFileOrSub && cls != ItemScopeClass::SourceFileOrSub) {
            out.message = err.empty() ? "Copied file is no longer at its expected project path." : err;
            out.failed.push_back({item.created_path, out.message});
            return out;
        }
        auto cur_id = platform::queryFileIdentity(c_path, &err);
        // matchesRelocated ignores NTFS ctime advances caused by intermediate renames that were undone (fixes Bug B4!)
        if (!cur_id.has_value() || !cur_id->matchesRelocated(item.identity)) {
            out.message = "Refusing to undo Copy because '" +
                          platform::wideToUtf8(std::filesystem::path(c_path).filename().wstring()) +
                          "' was modified or replaced after paste.";
            out.failed.push_back({c_path, out.message});
            return out;
        }
        if (!platform::verifyPrimaryStreamOnly(c_path, &err)) {
            out.message = err;
            out.failed.push_back({c_path, err});
            return out;
        }
        if (!item.sha256_hex.empty()) {
            auto cur_sha = platform::sha256FileHex(c_path, &err);
            if (!cur_sha.has_value() || *cur_sha != item.sha256_hex) {
                out.message = "Refusing to undo Copy because file content digest changed after paste.";
                out.failed.push_back({c_path, out.message});
                return out;
            }
        }
        verified_paths.push_back(std::move(c_path));
    }

    std::vector<UndoableCopyItem> remaining;
    for (std::size_t i = 0; i < verified_paths.size(); ++i) {
        const auto& c_path = verified_paths[i];
        if (DeleteFileW(platform::toExtendedPath(c_path).c_str())) {
            out.completed.push_back({c_path, {}, false});
        } else {
            out.failed.push_back({c_path, "Could not delete verified copy during undo."});
            remaining.push_back(op.copy_items[i]);
        }
    }
    op.copy_items = std::move(remaining);
    out.ok = out.failed.empty() && !out.completed.empty();
    out.message = out.ok
                      ? "Undid Copy (" + std::to_string(out.completed.size()) + " file(s) removed)."
                      : "Undo Copy completed with " + std::to_string(out.failed.size()) + " failure(s).";
    return out;
}

OperationOutcome UndoManager::executeUndoNewFolder(UndoOperation& op, const ProjectRootsContext& ctx) {
    OperationOutcome out;
    std::string err;
    std::wstring c_dir;
    const ItemScopeClass cls = ctx.classifyExisting(op.folder_path, &c_dir, nullptr, &err);
    if (cls != ItemScopeClass::WorkspaceFileOrSub && cls != ItemScopeClass::SourceFileOrSub) {
        out.message = err.empty() ? "Created folder is missing or protected." : err;
        out.failed.push_back({op.folder_path, out.message});
        return out;
    }
    auto cur_id = platform::queryFileIdentity(c_dir, &err);
    if (!cur_id.has_value() || !cur_id->is_directory || !cur_id->sameObject(op.folder_identity)) {
        out.message = "Refusing to undo New Folder because directory identity changed.";
        out.failed.push_back({c_dir, out.message});
        return out;
    }
    if (!isDirectoryCompletelyEmpty(c_dir, &err)) {
        out.message = err;
        out.failed.push_back({c_dir, err});
        return out;
    }
    if (!RemoveDirectoryW(platform::toExtendedPath(c_dir).c_str())) {
        out.message = "Could not remove empty folder during undo.";
        out.failed.push_back({c_dir, out.message});
        return out;
    }

    out.ok = true;
    out.completed.push_back({c_dir, {}, true});
    out.message = "Undid New Folder '" +
                  platform::wideToUtf8(std::filesystem::path(c_dir).filename().wstring()) + "'.";
    return out;
}

OperationOutcome UndoManager::executeUndoRename(
    UndoOperation& op,
    const ProjectRootsContext& ctx,
    DurableRecoveryJournal& journal,
    const EngineProgressSink* progress,
    std::vector<std::pair<std::wstring, FileIdentity>>* restored_identities) {
    OperationOutcome out;
    std::vector<std::pair<std::wstring, std::wstring>> reverse_plan;
    reverse_plan.reserve(op.relocate_items.size());

    struct UndoDirCache {
        std::wstring canon_dir;
        ItemScopeClass cls = ItemScopeClass::Unowned;
        std::unordered_map<std::wstring, platform::DirEntryIdentity> entries;
    };
    std::unordered_map<std::wstring, UndoDirCache> dir_caches;

    for (const auto& item : op.relocate_items) {
        std::string err;
        const std::filesystem::path cp(platform::normalizeSeparators(item.current_path));
        const std::wstring parent_raw = platform::normalizeSeparators(cp.parent_path().wstring());
        const std::wstring parent_cf = platform::caseFold(parent_raw);

        auto cit = dir_caches.find(parent_cf);
        if (cit == dir_caches.end()) {
            UndoDirCache dc;
            dc.cls = ctx.classifyTargetDestinationDir(parent_raw, &dc.canon_dir, nullptr, &err);
            if (dc.cls != ItemScopeClass::Unowned) {
                dc.entries = platform::enumerateDirectoryIdentities(dc.canon_dir);
            }
            cit = dir_caches.emplace(parent_cf, std::move(dc)).first;
        }
        if (cit->second.cls == ItemScopeClass::Unowned) {
            out.message = err.empty() ? "Renamed file is missing or outside project." : err;
            out.failed.push_back({item.current_path, out.message});
            return out;
        }
        const auto eit = cit->second.entries.find(platform::caseFold(cp.filename().wstring()));
        if (eit == cit->second.entries.end() || eit->second.is_reparse ||
            !eit->second.identity.matchesRelocated(item.current_identity)) {
            out.message = "Refusing to undo Rename because '" +
                          platform::wideToUtf8(cp.filename().wstring()) +
                          "' was modified after rename.";
            out.failed.push_back({item.current_path, out.message});
            return out;
        }
        const std::filesystem::path orig_p(item.original_path);
        if (!platform::validateWindowsLeafName(orig_p.filename().wstring(), &err)) {
            out.message = err;
            out.failed.push_back({item.current_path, err});
            return out;
        }
        reverse_plan.emplace_back(cit->second.canon_dir + platform::kSepStr + eit->second.name, item.original_path);
    }

    out = FilesystemEngine::executeBatchRename(reverse_plan, ctx, journal, nullptr, progress);
    if (out.ok) {
        out.message = "Undid Rename (" + std::to_string(out.completed.size()) + " file(s) restored).";
        if (restored_identities != nullptr) {
            for (std::size_t i = 0; i < out.completed.size() && i < op.relocate_items.size(); ++i) {
                restored_identities->emplace_back(out.completed[i].target, op.relocate_items[i].current_identity);
            }
        }
    }
    return out;
}

OperationOutcome UndoManager::executeUndoMove(
    UndoOperation& op,
    const ProjectRootsContext& ctx,
    DurableRecoveryJournal& journal,
    const EngineProgressSink* progress,
    std::vector<std::pair<std::wstring, FileIdentity>>* restored_identities) {
    OperationOutcome out;
    if (op.relocate_items.empty()) {
        out.message = "No moved items to undo.";
        return out;
    }

    struct PlannedRestore {
        std::size_t orig_idx = 0;
        std::wstring src;
        std::wstring dst;
        FileIdentity src_id;
        std::string sha256_hex;
        bool same_volume = false;
    };

    struct DirCacheEntry {
        std::wstring canon_dir;
        ItemScopeClass cls = ItemScopeClass::Unowned;
        FileIdentity dir_id;
        std::unordered_map<std::wstring, platform::DirEntryIdentity> entries;
    };
    std::unordered_map<std::wstring, DirCacheEntry> dir_caches;

    auto getOrLoadDir = [&](const std::wstring& raw_dir, std::string* err) -> const DirCacheEntry& {
        const std::wstring norm = platform::normalizeSeparators(raw_dir);
        const std::wstring key = platform::caseFold(norm);
        auto it = dir_caches.find(key);
        if (it == dir_caches.end()) {
            DirCacheEntry dc;
            dc.cls = ctx.classifyTargetDestinationDir(norm, &dc.canon_dir, nullptr, err);
            if (dc.cls != ItemScopeClass::Unowned) {
                if (auto did = platform::queryFileIdentity(dc.canon_dir, err)) {
                    dc.dir_id = *did;
                }
                dc.entries = platform::enumerateDirectoryIdentities(dc.canon_dir);
            }
            it = dir_caches.emplace(key, std::move(dc)).first;
        }
        return it->second;
    };

    std::vector<PlannedRestore> plan;
    plan.reserve(op.relocate_items.size());
    std::unordered_set<std::wstring> planned_targets_cf;
    std::uint64_t total_bytes = 0;

    for (std::size_t i = 0; i < op.relocate_items.size(); ++i) {
        const auto& item = op.relocate_items[i];
        std::string err;
        const std::filesystem::path cur_p(platform::normalizeSeparators(item.current_path));
        const auto& src_dc = getOrLoadDir(cur_p.parent_path().wstring(), &err);
        if (src_dc.cls == ItemScopeClass::Unowned) {
            out.failed.push_back({item.current_path, err.empty() ? "Moved file no longer exists." : err});
            continue;
        }
        const auto sit = src_dc.entries.find(platform::caseFold(cur_p.filename().wstring()));
        if (sit == src_dc.entries.end() || sit->second.is_reparse ||
            !sit->second.identity.matchesRelocated(item.current_identity)) {
            out.failed.push_back({item.current_path, "Refusing to undo Move because file was modified after move."});
            continue;
        }
        const std::wstring c_cur = src_dc.canon_dir + platform::kSepStr + sit->second.name;

        const std::filesystem::path orig_p(platform::normalizeSeparators(item.original_path));
        const auto& dst_dc = getOrLoadDir(orig_p.parent_path().wstring(), &err);
        if (dst_dc.cls == ItemScopeClass::Unowned || !dst_dc.dir_id.valid) {
            out.failed.push_back({c_cur, err.empty() ? "Original parent folder is unavailable." : err});
            continue;
        }
        const std::wstring orig_leaf = orig_p.filename().wstring();
        const std::wstring target = dst_dc.canon_dir + platform::kSepStr + orig_leaf;
        const std::wstring target_cf = platform::caseFold(target);
        if (!planned_targets_cf.insert(target_cf).second) {
            out.failed.push_back({c_cur, "Duplicate undo target path."});
            continue;
        }
        if (dst_dc.entries.contains(platform::caseFold(orig_leaf))) {
            out.failed.push_back({c_cur, "Original path is already occupied: " + platform::wideToUtf8(target)});
            continue;
        }

        const bool same_vol = (sit->second.identity.volume_serial == dst_dc.dir_id.volume_serial);
        std::string sha = item.sha256_hex;
        if (!same_vol && sha.empty()) {
            auto computed = platform::sha256FileHex(c_cur, &err);
            if (!computed.has_value()) {
                out.failed.push_back({c_cur, err});
                continue;
            }
            sha = *computed;
        }
        if (!same_vol && !platform::verifyPrimaryStreamOnly(c_cur, &err)) {
            out.failed.push_back({c_cur, err});
            continue;
        }

        total_bytes += sit->second.identity.size_bytes;
        plan.push_back({i, c_cur, target, sit->second.identity, std::move(sha), same_vol});
    }

    if (plan.empty()) {
        out.ok = false;
        out.message = out.failed.empty() ? "Nothing eligible to undo." : out.failed.front().error;
        return out;
    }

    std::vector<JournalEntryRecord> j_entries;
    j_entries.reserve(plan.size());
    for (std::size_t k = 0; k < plan.size(); ++k) {
        JournalEntryRecord je;
        je.idx = static_cast<int>(k);
        je.source = plan[k].src;
        je.target = plan[k].dst;
        if (!plan[k].same_volume) {
            const std::filesystem::path dp(plan[k].dst);
            je.temporary = platform::normalizeSeparators(dp.parent_path().wstring()) +
                           platform::nat(L"\\.iao_umv_") + platform::utf8ToWide(platform::generateHexId32().substr(0, 16)) + L".tmp";
        }
        je.state = "planned";
        je.before_id = plan[k].src_id;
        je.sha256_hex = plan[k].sha256_hex;
        j_entries.push_back(std::move(je));
    }

    std::string j_err;
    auto bid = journal.beginBatch("move", j_entries, &j_err);
    if (!bid.has_value()) {
        out.message = j_err;
        return out;
    }

    if (progress && progress->onStartRunning) {
        progress->onStartRunning(static_cast<std::int64_t>(plan.size()), total_bytes);
    }

    std::unordered_set<std::size_t> succeeded_orig_indices;
    bool ambiguous_failure = false;

    for (std::size_t k = 0; k < plan.size(); ++k) {
        const auto& pr = plan[k];
        std::string step_err;
        if (pr.same_volume) {
            if (!platform::renameNoOverwritePreverifiedParents(pr.src, pr.dst, &step_err)) {
                journal.updateEntryState(*bid, static_cast<int>(k), "planned", step_err);
                out.failed.push_back({pr.src, step_err});
                if (progress && progress->onAdvance) progress->onAdvance(0, 1, 0, 0, {});
                continue;
            }
        } else {
            const std::wstring& tmp = j_entries[k].temporary;
            journal.updateEntryState(*bid, static_cast<int>(k), "copying");
            if (!platform::copyFileNoOverwrite(pr.src, tmp, true, nullptr, &step_err)) {
                DeleteFileW(platform::toExtendedPath(tmp).c_str());
                journal.updateEntryState(*bid, static_cast<int>(k), "planned", step_err);
                out.failed.push_back({pr.src, step_err});
                if (progress && progress->onAdvance) progress->onAdvance(0, 1, 0, 0, {});
                continue;
            }
            auto tmp_sha = platform::sha256FileHex(tmp, &step_err);
            if (!tmp_sha.has_value() || *tmp_sha != pr.sha256_hex) {
                DeleteFileW(platform::toExtendedPath(tmp).c_str());
                step_err = "SHA-256 verification failed during cross-volume undo.";
                journal.updateEntryState(*bid, static_cast<int>(k), "planned", step_err);
                out.failed.push_back({pr.src, step_err});
                if (progress && progress->onAdvance) progress->onAdvance(0, 1, 0, 0, {});
                continue;
            }
            journal.updateEntryState(*bid, static_cast<int>(k), "staged");
            if (!platform::renameNoOverwrite(tmp, pr.dst, &step_err)) {
                DeleteFileW(platform::toExtendedPath(tmp).c_str());
                journal.updateEntryState(*bid, static_cast<int>(k), "planned", step_err);
                out.failed.push_back({pr.src, step_err});
                if (progress && progress->onAdvance) progress->onAdvance(0, 1, 0, 0, {});
                continue;
            }
            journal.updateEntryState(*bid, static_cast<int>(k), "published");
            auto check_src = platform::queryFileIdentity(pr.src, &step_err);
            if (!check_src.has_value() || !check_src->matchesRelocated(pr.src_id) ||
                !DeleteFileW(platform::toExtendedPath(pr.src).c_str())) {
                ambiguous_failure = true;
                step_err = "Target restored, but moved copy could not be removed cleanly.";
                journal.updateEntryState(*bid, static_cast<int>(k), "published", step_err);
                out.failed.push_back({pr.src, step_err});
                continue;
            }
            journal.updateEntryState(*bid, static_cast<int>(k), "done");
        }

        succeeded_orig_indices.insert(pr.orig_idx);
        out.completed.push_back({pr.src, pr.dst, false});
        out.bytes_transferred += pr.src_id.size_bytes;
        out.metadata_updates.push_back({"file_move", pr.src, pr.dst, false, {}, {}});
        if (restored_identities != nullptr) {
            if (pr.same_volume) {
                restored_identities->emplace_back(pr.dst, pr.src_id);
            } else if (auto fid = platform::queryFileIdentity(pr.dst)) {
                restored_identities->emplace_back(pr.dst, *fid);
            }
        }
        if (progress && progress->onAdvance) {
            const std::filesystem::path dp(pr.dst);
            progress->onAdvance(1, 0, 0, pr.src_id.size_bytes, platform::wideToUtf8(dp.filename().wstring()));
        }
    }

    if (out.failed.empty() && !out.completed.empty()) {
        journal.updateAllEntriesState(*bid, "done");
    }

    if (ambiguous_failure || (!out.completed.empty() && !out.failed.empty())) {
        journal.finishBatch(*bid, ambiguous_failure ? "needs_review" : "completed");
        out.requires_recovery_review = ambiguous_failure;
    } else if (out.completed.empty()) {
        journal.finishBatch(*bid, "aborted_clean");
    } else {
        journal.finishBatch(*bid, "completed");
    }

    if (!succeeded_orig_indices.empty() && !out.failed.empty()) {
        std::vector<UndoableRenameOrMoveItem> kept;
        for (std::size_t i = 0; i < op.relocate_items.size(); ++i) {
            if (!succeeded_orig_indices.contains(i)) {
                kept.push_back(op.relocate_items[i]);
            }
        }
        op.relocate_items = std::move(kept);
    }

    out.ok = out.failed.empty() && !out.completed.empty();
    out.message = out.ok
                      ? "Undid Move (" + std::to_string(out.completed.size()) + " file(s) restored)."
                      : "Undo Move finished with " + std::to_string(out.failed.size()) + " failure(s).";
    return out;
}

OperationOutcome UndoManager::executeUndoFolderRelocate(
    UndoOperation& op,
    const ProjectRootsContext& ctx,
    DurableRecoveryJournal& journal,
    std::vector<std::pair<std::wstring, FileIdentity>>* restored_identities) {
    OperationOutcome out;
    std::string err;
    std::wstring c_cur;
    const ItemScopeClass cur_cls = ctx.classifyExisting(op.current_dir, &c_cur, nullptr, &err);
    if (cur_cls != ItemScopeClass::WorkspaceFileOrSub && cur_cls != ItemScopeClass::SourceFileOrSub) {
        out.message = err.empty() ? "Folder to restore is missing or protected." : err;
        out.failed.push_back({op.current_dir, out.message});
        return out;
    }

    const std::filesystem::path orig_p(op.original_dir);
    std::wstring c_orig_parent;
    if (ctx.classifyTargetDestinationDir(orig_p.parent_path().wstring(), &c_orig_parent, nullptr, &err) ==
        ItemScopeClass::Unowned) {
        out.message = err;
        out.failed.push_back({c_cur, err});
        return out;
    }

    const std::wstring orig_leaf = orig_p.filename().wstring();
    const std::wstring target = c_orig_parent + platform::kSepStr + orig_leaf;
    const bool case_only = platform::equalsOrdinalIgnoreCase(c_cur, target);

    const auto cur_id = platform::queryFileIdentity(c_cur, &err);
    const auto parent_id = platform::queryFileIdentity(c_orig_parent, &err);
    if (!cur_id.has_value() || !parent_id.has_value() || cur_id->volume_serial != parent_id->volume_serial) {
        out.message = "Folder undo requires same volume.";
        out.failed.push_back({c_cur, out.message});
        return out;
    }

    const auto siblings = FilesystemEngine::enumerateDirectoryCaseFolded(c_orig_parent);
    if (!case_only && siblings.contains(platform::caseFold(orig_leaf))) {
        out.message = "Original folder path is already occupied: " + platform::wideToUtf8(target);
        out.failed.push_back({c_cur, out.message});
        return out;
    }

    if (!FilesystemEngine::verifyFolderTree(c_cur, op.folder_tree, &err)) {
        out.message = err;
        out.failed.push_back({c_cur, err});
        return out;
    }

    JournalEntryRecord je;
    je.idx = 0;
    je.source = c_cur;
    je.target = target;
    je.temporary = case_only
                       ? (c_orig_parent + platform::nat(L"\\.iao_udir_") + platform::utf8ToWide(platform::generateHexId32().substr(0, 12)) + L".tmp")
                       : std::wstring{};
    je.state = "planned";
    je.before_id = *cur_id;
    je.is_dir = true;
    je.tree_json = op.folder_tree.toJson();

    const char* j_kind = (op.kind == UndoOpKind::FolderRename) ? "folder_rename" : "folder_move";
    auto bid = journal.beginBatch(j_kind, {je}, &err);
    if (!bid.has_value()) {
        out.message = err;
        return out;
    }

    bool mv_ok = false;
    if (case_only) {
        if (platform::renameNoOverwrite(c_cur, je.temporary, &err)) {
            if (platform::renameNoOverwrite(je.temporary, target, &err)) {
                mv_ok = true;
            } else {
                std::string ignore;
                platform::renameNoOverwrite(je.temporary, c_cur, &ignore);
            }
        }
    } else {
        mv_ok = platform::renameNoOverwrite(c_cur, target, &err);
    }

    if (!mv_ok || !FilesystemEngine::verifyFolderTree(target, op.folder_tree, &err)) {
        journal.finishBatch(*bid, "needs_review", err);
        out.requires_recovery_review = true;
        out.message = err;
        out.failed.push_back({c_cur, err});
        return out;
    }

    journal.updateEntryState(*bid, 0, "done");
    journal.finishBatch(*bid, "completed");

    MetadataPathUpdate upd;
    upd.kind = j_kind;
    upd.old_path = c_cur;
    upd.new_path = target;
    upd.is_dir = true;
    for (const auto& rel : op.folder_tree.relative_files) {
        upd.descendant_mappings.emplace_back(c_cur + platform::kSepStr + rel, target + platform::kSepStr + rel);
    }

    if (restored_identities != nullptr) {
        collectRestoredIdentitiesRecursive(target, *restored_identities);
    }

    out.ok = true;
    out.completed.push_back({c_cur, target, true});
    out.metadata_updates.push_back(std::move(upd));
    out.message = "Undid folder operation -> '" + platform::wideToUtf8(orig_leaf) + "'.";
    return out;
}

OperationOutcome UndoManager::executeUndoManagedDelete(
    UndoOperation& op,
    const ProjectRootsContext& ctx,
    DurableRecoveryJournal& journal,
    std::vector<std::pair<std::wstring, FileIdentity>>* restored_identities) {
    OperationOutcome out;
    std::vector<std::string> un_restored;

    // Restore in LIFO reverse order of batch IDs
    for (std::size_t rev = op.journal_batch_ids.size(); rev-- > 0;) {
        const std::string& bid = op.journal_batch_ids[rev];
        OperationOutcome sub = FilesystemEngine::restoreManagedDeleteBatch(bid, ctx, journal);
        if (sub.requires_recovery_review) {
            out.requires_recovery_review = true;
        }
        for (const auto& c : sub.completed) {
            out.completed.push_back(c);
            if (restored_identities != nullptr && !c.target.empty()) {
                collectRestoredIdentitiesRecursive(c.target, *restored_identities);
            }
        }
        if (!sub.ok) {
            for (const auto& f : sub.failed) out.failed.push_back(f);
            if (sub.failed.empty()) out.failed.push_back({{}, sub.message});
            un_restored.push_back(bid);
        }
    }
    std::reverse(un_restored.begin(), un_restored.end());
    op.journal_batch_ids = std::move(un_restored);

    out.ok = out.failed.empty() && !out.completed.empty();
    out.message = out.ok
                      ? "Restored " + std::to_string(out.completed.size()) + " deleted item(s)."
                      : (out.failed.empty() ? "Nothing restored." : out.failed.front().error);
    return out;
}

void UndoManager::refreshPriorIdentitiesLocked(
    const std::string& project_id,
    const std::vector<std::pair<std::wstring, FileIdentity>>& restored_identities) {
    auto sit = stacks_.find(project_id);
    if (sit == stacks_.end() || sit->second.empty()) {
        return;
    }

    std::unordered_map<std::wstring, FileIdentity> by_path_cf;
    by_path_cf.reserve(restored_identities.size());
    for (const auto& [p, fid] : restored_identities) {
        by_path_cf[platform::caseFold(p)] = fid;
    }

    for (auto& prior : sit->second) {
        for (auto& ci : prior.copy_items) {
            auto it = by_path_cf.find(platform::caseFold(ci.created_path));
            if (it != by_path_cf.end() &&
                it->second.size_bytes == ci.identity.size_bytes &&
                it->second.mtime_100ns == ci.identity.mtime_100ns &&
                !it->second.is_directory) {
                ci.identity = it->second;
            }
        }
        if (prior.kind == UndoOpKind::NewFolder && !prior.folder_path.empty()) {
            auto it = by_path_cf.find(platform::caseFold(prior.folder_path));
            if (it != by_path_cf.end() && it->second.is_directory) {
                prior.folder_identity = it->second;
            }
        }
        for (auto& ri : prior.relocate_items) {
            auto it = by_path_cf.find(platform::caseFold(ri.current_path));
            if (it != by_path_cf.end() &&
                it->second.size_bytes == ri.current_identity.size_bytes &&
                it->second.mtime_100ns == ri.current_identity.mtime_100ns) {
                ri.current_identity = it->second;
            }
        }
        if ((prior.kind == UndoOpKind::FolderRename || prior.kind == UndoOpKind::FolderMove) &&
            !prior.current_dir.empty()) {
            for (auto& [rel, fid] : prior.folder_tree.entries) {
                const std::wstring full = (rel == L".") ? prior.current_dir : (prior.current_dir + platform::kSepStr + rel);
                auto it = by_path_cf.find(platform::caseFold(full));
                if (it != by_path_cf.end() && it->second.is_directory == fid.is_directory) {
                    fid = it->second;
                }
            }
        }
    }
}

}  // namespace iao
