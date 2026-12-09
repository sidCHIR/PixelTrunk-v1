#include "core/project_registry.hpp"
#include "platform/windows_platform.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "platform/win32_compat.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <unordered_set>

namespace iao {

namespace {

std::string trimAsciiAndUnicodeWhitespace(std::string_view s) {
    return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size())).trimmed().toStdString();
}

bool isDirectoryAccessible(const std::wstring& canonical_dir, std::string* error_out) {
    const std::wstring pattern = platform::toExtendedPath(canonical_dir + platform::nat(L"\\*"));
    WIN32_FIND_DATAW wfd{};
    HANDLE h = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &wfd, FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        if (error_out) {
            *error_out = "Directory is not accessible: " + platform::wideToUtf8(canonical_dir) +
                         " (WinError " + std::to_string(err) + ")";
        }
        return false;
    }
    FindClose(h);
    return true;
}

bool isExistingDirectory(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(platform::toExtendedPath(path).c_str());
    return attrs != INVALID_FILE_ATTRIBUTES &&
           !platform::pathIsLinkReparse(path, attrs) &&
           (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

}  // namespace

ProjectRegistry::ProjectRegistry(std::wstring registry_path) {
    if (registry_path.empty()) {
        path_ = platform::defaultNativeDataDirectory() + platform::nat(L"\\projects.json");
    } else {
        path_ = platform::normalizeSeparators(registry_path);
    }
    std::string err;
    if (!load(&err)) {
        load_error_ = err;
    }
}

std::wstring ProjectRegistry::dataDirectory() const {
    return std::filesystem::path(path_).parent_path().wstring();
}

bool ProjectRegistry::load(std::string* error_out) {
    load_error_.clear();
    projects_.clear();
    active_id_.clear();

    QFile f(QString::fromStdWString(path_));
    if (!f.exists()) {
        return true;
    }
    if (!f.open(QIODevice::ReadOnly)) {
        const std::string msg = "Cannot open project registry: " + platform::wideToUtf8(path_);
        load_error_ = msg;
        if (error_out) *error_out = msg;
        return false;
    }

    QJsonParseError perr{};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &perr);
    f.close();
    if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
        const std::string msg = "Invalid project registry JSON format.";
        load_error_ = msg;
        if (error_out) *error_out = msg;
        return false;
    }

    const QJsonObject root = doc.object();
    const QJsonValue proj_val = root.value(QStringLiteral("projects"));
    if (!proj_val.isArray()) {
        const std::string msg = "Invalid project registry format: missing 'projects' list.";
        load_error_ = msg;
        if (error_out) *error_out = msg;
        return false;
    }

    std::vector<ProjectEntry> loaded;
    std::unordered_set<std::string> seen_ids;
    const QJsonArray arr = proj_val.toArray();
    loaded.reserve(static_cast<std::size_t>(arr.size()));

    for (const QJsonValue& item_val : arr) {
        if (!item_val.isObject()) {
            const std::string msg = "Invalid project entry.";
            load_error_ = msg;
            if (error_out) *error_out = msg;
            return false;
        }
        const QJsonObject o = item_val.toObject();
        if (!o.contains(QStringLiteral("id")) || !o.contains(QStringLiteral("name")) ||
            !o.contains(QStringLiteral("workspace")) || !o.contains(QStringLiteral("sources")) ||
            !o.value(QStringLiteral("sources")).isArray()) {
            const std::string msg = "Invalid project entry: missing required fields.";
            load_error_ = msg;
            if (error_out) *error_out = msg;
            return false;
        }
        ProjectEntry e;
        e.id = o.value(QStringLiteral("id")).toString().toStdString();
        e.name = o.value(QStringLiteral("name")).toString().toStdString();
        e.workspace = platform::normalizeSeparators(o.value(QStringLiteral("workspace")).toString().toStdWString());
        if (e.id.empty() || seen_ids.contains(e.id)) {
            const std::string msg = "Duplicate or empty project ID in registry.";
            load_error_ = msg;
            if (error_out) *error_out = msg;
            return false;
        }
        seen_ids.insert(e.id);

        for (const QJsonValue& sv : o.value(QStringLiteral("sources")).toArray()) {
            if (!sv.isString()) {
                const std::string msg = "Invalid source entry in registry.";
                load_error_ = msg;
                if (error_out) *error_out = msg;
                return false;
            }
            e.sources.push_back(platform::normalizeSeparators(sv.toString().toStdWString()));
        }
        e.last_folder = platform::normalizeSeparators(
            o.value(QStringLiteral("last_folder")).toString(QString::fromStdWString(e.workspace)).toStdWString());
        e.last_mode = o.value(QStringLiteral("last_mode")).toString(QStringLiteral("workspace")).toStdString();
        if (o.contains(QStringLiteral("last_source")) && o.value(QStringLiteral("last_source")).isString()) {
            const std::wstring ls = platform::normalizeSeparators(
                o.value(QStringLiteral("last_source")).toString().toStdWString());
            if (!ls.empty()) e.last_source = ls;
        }
        e.created_at = o.value(QStringLiteral("created_at")).toString().toStdString();
        e.last_opened = o.value(QStringLiteral("last_opened")).toString().toStdString();
        if (o.contains(QStringLiteral("workspace_identity")) && o.value(QStringLiteral("workspace_identity")).isObject()) {
            const QJsonObject id_obj = o.value(QStringLiteral("workspace_identity")).toObject();
            bool ok1 = false, ok2 = false, ok3 = false;
            const std::uint64_t vol = id_obj.value(QStringLiteral("vol")).toString().toULongLong(&ok1);
            const std::uint64_t lo = id_obj.value(QStringLiteral("lo")).toString().toULongLong(&ok2);
            const std::uint64_t hi = id_obj.value(QStringLiteral("hi")).toString().toULongLong(&ok3);
            if (ok1 && ok2 && ok3) {
                FileIdentity fid;
                fid.valid = true;
                fid.volume_serial = vol;
                fid.file_id_low = lo;
                fid.file_id_high = hi;
                e.workspace_identity = fid;
            }
        }
        loaded.push_back(std::move(e));
    }

    // Verify Workspace disjointness and non-overlap with Sources
    for (std::size_t i = 0; i < loaded.size(); ++i) {
        const auto ws_i = platform::canonicalPath(loaded[i].workspace, false).value_or(loaded[i].workspace);
        for (std::size_t j = i + 1; j < loaded.size(); ++j) {
            const auto ws_j = platform::canonicalPath(loaded[j].workspace, false).value_or(loaded[j].workspace);
            if (platform::pathsOverlap(ws_i, ws_j)) {
                const std::string msg = "Conflicting Workspace ownership in registry.";
                load_error_ = msg;
                if (error_out) *error_out = msg;
                return false;
            }
        }
        for (const auto& owner : loaded) {
            for (const auto& src : owner.sources) {
                const auto c_src = platform::canonicalPath(src, false).value_or(src);
                if (platform::pathsOverlap(ws_i, c_src)) {
                    const std::string msg = "Registered Source overlaps a Workspace.";
                    load_error_ = msg;
                    if (error_out) *error_out = msg;
                    return false;
                }
            }
        }
    }

    projects_ = std::move(loaded);
    const std::string req_active = root.value(QStringLiteral("active_id")).toString().toStdString();
    if (!req_active.empty() && seen_ids.contains(req_active)) {
        active_id_ = req_active;
    }
    return true;
}

bool ProjectRegistry::save(std::string* error_out) {
    QJsonArray arr;
    for (const auto& p : projects_) {
        QJsonObject o;
        o.insert(QStringLiteral("id"), QString::fromStdString(p.id));
        o.insert(QStringLiteral("name"), QString::fromStdString(p.name));
        o.insert(QStringLiteral("workspace"), QString::fromStdWString(p.workspace));
        QJsonArray srcs;
        for (const auto& s : p.sources) {
            srcs.append(QString::fromStdWString(s));
        }
        o.insert(QStringLiteral("sources"), srcs);
        o.insert(QStringLiteral("last_folder"), QString::fromStdWString(p.last_folder));
        o.insert(QStringLiteral("last_mode"), QString::fromStdString(p.last_mode));
        if (p.last_source.has_value() && !p.last_source->empty()) {
            o.insert(QStringLiteral("last_source"), QString::fromStdWString(*p.last_source));
        } else {
            o.insert(QStringLiteral("last_source"), QJsonValue::Null);
        }
        o.insert(QStringLiteral("created_at"), QString::fromStdString(p.created_at));
        o.insert(QStringLiteral("last_opened"), QString::fromStdString(p.last_opened));
        if (p.workspace_identity.has_value() && p.workspace_identity->valid) {
            QJsonObject id_obj;
            id_obj.insert(QStringLiteral("vol"), QString::number(p.workspace_identity->volume_serial));
            id_obj.insert(QStringLiteral("lo"), QString::number(p.workspace_identity->file_id_low));
            id_obj.insert(QStringLiteral("hi"), QString::number(p.workspace_identity->file_id_high));
            o.insert(QStringLiteral("workspace_identity"), id_obj);
        }
        arr.append(o);
    }

    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    if (!active_id_.empty()) {
        root.insert(QStringLiteral("active_id"), QString::fromStdString(active_id_));
    } else {
        root.insert(QStringLiteral("active_id"), QJsonValue::Null);
    }
    root.insert(QStringLiteral("projects"), arr);

    const QByteArray payload = QJsonDocument(root).toJson(QJsonDocument::Indented);
    const bool ok = platform::atomicWriteFile(
        path_,
        std::string_view(payload.constData(), static_cast<std::size_t>(payload.size())),
        error_out);
    if (ok) view_dirty_ = false;
    return ok;
}

const ProjectEntry* ProjectRegistry::get(std::string_view project_id) const noexcept {
    for (const auto& p : projects_) {
        if (p.id == project_id) return &p;
    }
    return nullptr;
}

ProjectEntry* ProjectRegistry::getMutable(std::string_view project_id) noexcept {
    for (auto& p : projects_) {
        if (p.id == project_id) return &p;
    }
    return nullptr;
}

const ProjectEntry* ProjectRegistry::active() const noexcept {
    return active_id_.empty() ? nullptr : get(active_id_);
}

std::optional<std::wstring> ProjectRegistry::validateSourceCandidate(
    std::wstring_view source_dir,
    std::wstring_view project_workspace,
    const std::vector<std::wstring>& existing_sources,
    std::string* error_out) const {
    if (source_dir.empty()) {
        if (error_out) *error_out = "Select an existing Source folder.";
        return std::nullopt;
    }
    auto resolved = platform::canonicalPath(source_dir, true, error_out);
    if (!resolved.has_value()) {
        return std::nullopt;
    }
    if (!isExistingDirectory(*resolved)) {
        if (error_out) *error_out = "Source folder does not exist or is not a directory: " + platform::wideToUtf8(*resolved);
        return std::nullopt;
    }
    if (!isDirectoryAccessible(*resolved, error_out)) {
        return std::nullopt;
    }

    const auto ws_resolved = platform::canonicalPath(project_workspace, false).value_or(std::wstring(project_workspace));
    if (platform::pathsOverlap(*resolved, ws_resolved)) {
        if (error_out) *error_out = "Source overlaps the project Workspace.";
        return std::nullopt;
    }
    for (const auto& other : projects_) {
        const auto other_ws = platform::canonicalPath(other.workspace, false).value_or(other.workspace);
        if (platform::pathsOverlap(*resolved, other_ws)) {
            if (error_out) *error_out = "Source overlaps a registered Workspace.";
            return std::nullopt;
        }
    }
    for (const auto& existing : existing_sources) {
        const auto c_ex = platform::canonicalPath(existing, false).value_or(existing);
        if (platform::equalsOrdinalIgnoreCase(*resolved, c_ex)) {
            if (error_out) *error_out = "Source is already registered.";
            return std::nullopt;
        }
    }
    return resolved;
}

std::optional<ProjectEntry> ProjectRegistry::create(
    std::string_view name,
    std::wstring_view workspace,
    const std::vector<std::wstring>& sources,
    std::string* error_out) {
    const std::string clean_name = trimAsciiAndUnicodeWhitespace(name);
    const auto utf32_len = QString::fromStdString(clean_name).size();
    if (clean_name.empty() || utf32_len > 100) {
        if (error_out) *error_out = "Project name must contain 1-100 characters.";
        return std::nullopt;
    }

    auto c_ws = platform::canonicalPath(workspace, true, error_out);
    if (!c_ws.has_value() || !isExistingDirectory(*c_ws)) {
        if (error_out && error_out->empty()) *error_out = "Workspace directory must already exist.";
        return std::nullopt;
    }

    for (const auto& p : projects_) {
        const auto other_ws = platform::canonicalPath(p.workspace, false).value_or(p.workspace);
        if (platform::pathsOverlap(*c_ws, other_ws)) {
            if (error_out) *error_out = "Workspace overlaps another registered workspace.";
            return std::nullopt;
        }
        for (const auto& src : p.sources) {
            const auto c_src = platform::canonicalPath(src, false).value_or(src);
            if (platform::pathsOverlap(*c_ws, c_src)) {
                if (error_out) *error_out = "Workspace overlaps a registered Source.";
                return std::nullopt;
            }
        }
    }

    std::vector<std::wstring> norm_sources;
    for (const auto& s : sources) {
        auto valid_s = validateSourceCandidate(s, *c_ws, norm_sources, error_out);
        if (!valid_s.has_value()) {
            return std::nullopt;
        }
        norm_sources.push_back(std::move(*valid_s));
    }

    const std::string now = platform::currentUtcIso8601();
    ProjectEntry entry;
    entry.id = platform::generateUuidV4();
    entry.name = clean_name;
    entry.workspace = *c_ws;
    entry.sources = std::move(norm_sources);
    entry.last_folder = *c_ws;
    entry.last_mode = "workspace";
    entry.created_at = now;
    entry.last_opened = now;
    entry.workspace_identity = platform::queryFileIdentity(*c_ws);

    projects_.push_back(entry);
    active_id_ = entry.id;
    if (!save(error_out)) {
        projects_.pop_back();
        return std::nullopt;
    }
    return entry;
}

std::optional<std::wstring> ProjectRegistry::addSource(
    std::string_view project_id,
    std::wstring_view source_dir,
    std::string* error_out) {
    ProjectEntry* proj = getMutable(project_id);
    if (proj == nullptr) {
        if (error_out) *error_out = "Project not found.";
        return std::nullopt;
    }
    auto resolved = validateSourceCandidate(source_dir, proj->workspace, proj->sources, error_out);
    if (!resolved.has_value()) {
        return std::nullopt;
    }
    proj->sources.push_back(*resolved);
    if (!save(error_out)) {
        proj->sources.pop_back();
        return std::nullopt;
    }
    return resolved;
}

std::optional<std::wstring> ProjectRegistry::reconnectSource(
    std::string_view project_id,
    std::wstring_view old_source,
    std::wstring_view new_source,
    std::string* error_out) {
    ProjectEntry* proj = getMutable(project_id);
    if (proj == nullptr) {
        if (error_out) *error_out = "Project not found.";
        return std::nullopt;
    }
    const auto old_resolved = platform::canonicalPath(old_source, false).value_or(platform::normalizeSeparators(old_source));
    std::optional<std::size_t> match_idx;
    std::vector<std::wstring> other_sources;
    for (std::size_t i = 0; i < proj->sources.size(); ++i) {
        const auto s_res = platform::canonicalPath(proj->sources[i], false).value_or(proj->sources[i]);
        if (!match_idx.has_value() && platform::equalsOrdinalIgnoreCase(s_res, old_resolved)) {
            match_idx = i;
        } else {
            other_sources.push_back(proj->sources[i]);
        }
    }
    if (!match_idx.has_value()) {
        if (error_out) *error_out = "Source is not registered.";
        return std::nullopt;
    }

    auto resolved = validateSourceCandidate(new_source, proj->workspace, other_sources, error_out);
    if (!resolved.has_value()) {
        return std::nullopt;
    }

    const std::wstring prev_val = proj->sources[*match_idx];
    proj->sources[*match_idx] = *resolved;
    if (proj->last_source.has_value()) {
        const auto ls_res = platform::canonicalPath(*proj->last_source, false).value_or(*proj->last_source);
        if (platform::equalsOrdinalIgnoreCase(ls_res, old_resolved)) {
            proj->last_source = *resolved;
        }
    }
    if (!save(error_out)) {
        proj->sources[*match_idx] = prev_val;
        return std::nullopt;
    }
    return resolved;
}

std::optional<std::wstring> ProjectRegistry::validateWorkspaceCandidate(
    std::wstring_view workspace_dir,
    std::string_view exclude_project_id,
    bool require_exists,
    std::string* error_out) const {
    if (workspace_dir.empty()) {
        if (error_out) *error_out = "Select an existing Workspace folder.";
        return std::nullopt;
    }
    auto resolved = platform::canonicalPath(workspace_dir, require_exists, error_out);
    if (!resolved.has_value()) {
        return std::nullopt;
    }
    if (require_exists) {
        if (!isExistingDirectory(*resolved)) {
            if (error_out) *error_out = "Workspace folder does not exist or is not a directory: " + platform::wideToUtf8(*resolved);
            return std::nullopt;
        }
        if (!isDirectoryAccessible(*resolved, error_out)) {
            return std::nullopt;
        }
    }

    for (const auto& p : projects_) {
        if (p.id != exclude_project_id) {
            const auto other_ws = platform::canonicalPath(p.workspace, false).value_or(p.workspace);
            if (platform::pathsOverlap(*resolved, other_ws)) {
                if (error_out) *error_out = "Workspace overlaps another registered workspace.";
                return std::nullopt;
            }
        }
        for (const auto& src : p.sources) {
            const auto c_src = platform::canonicalPath(src, false).value_or(src);
            if (platform::pathsOverlap(*resolved, c_src)) {
                if (error_out) *error_out = "Workspace overlaps a registered Source.";
                return std::nullopt;
            }
        }
    }
    return resolved;
}

std::optional<std::wstring> ProjectRegistry::reconnectWorkspace(
    std::string_view project_id,
    std::wstring_view new_workspace,
    std::string* error_out) {
    ProjectEntry* proj = getMutable(project_id);
    if (proj == nullptr) {
        if (error_out) *error_out = "Project not found.";
        return std::nullopt;
    }

    auto resolved = validateWorkspaceCandidate(new_workspace, project_id, true, error_out);
    if (!resolved.has_value()) {
        return std::nullopt;
    }

    const std::wstring prev_ws = proj->workspace;
    const std::wstring prev_last_folder = proj->last_folder;
    const auto prev_id = proj->workspace_identity;

    const std::wstring old_canon = platform::canonicalPath(prev_ws, false).value_or(platform::normalizeSeparators(prev_ws));
    proj->workspace = *resolved;
    proj->workspace_identity = platform::queryFileIdentity(*resolved);

    // Rebase last_folder if it was inside the old workspace
    if (!prev_last_folder.empty() && platform::isSubpathOrEqual(prev_last_folder, old_canon)) {
        const std::wstring rel = prev_last_folder.size() > old_canon.size()
                                     ? prev_last_folder.substr(old_canon.size())
                                     : std::wstring();
        const std::wstring candidate_lf = *resolved + rel;
        if (isExistingDirectory(candidate_lf)) {
            proj->last_folder = candidate_lf;
        } else {
            proj->last_folder = *resolved;
        }
    } else if (proj->last_mode == "workspace") {
        proj->last_folder = *resolved;
    }

    if (!save(error_out)) {
        proj->workspace = prev_ws;
        proj->last_folder = prev_last_folder;
        proj->workspace_identity = prev_id;
        return std::nullopt;
    }
    return resolved;
}

bool ProjectRegistry::restoreWorkspaceSnapshot(const ProjectEntry& snapshot, std::string* error_out) {
    ProjectEntry* proj = getMutable(snapshot.id);
    if (proj == nullptr) {
        if (error_out) *error_out = "Project not found.";
        return false;
    }
    const ProjectEntry backup = *proj;
    proj->workspace = snapshot.workspace;
    proj->last_folder = snapshot.last_folder;
    proj->last_mode = snapshot.last_mode;
    proj->workspace_identity = snapshot.workspace_identity;
    if (!save(error_out)) {
        proj->workspace = backup.workspace;
        proj->last_folder = backup.last_folder;
        proj->last_mode = backup.last_mode;
        proj->workspace_identity = backup.workspace_identity;
        return false;
    }
    return true;
}

bool ProjectRegistry::updateWorkspaceIdentity(
    std::string_view project_id,
    const FileIdentity& identity,
    std::string* error_out) {
    if (!identity.valid) return false;
    ProjectEntry* proj = getMutable(project_id);
    if (proj == nullptr) return false;
    if (proj->workspace_identity.has_value() && proj->workspace_identity->sameObject(identity)) {
        return true;
    }
    proj->workspace_identity = identity;
    return save(error_out);
}

std::optional<std::wstring> ProjectRegistry::findSuggestedWorkspaceByIdentity(
    std::wstring_view old_workspace,
    const FileIdentity& expected_identity) {
    if (!expected_identity.valid || old_workspace.empty()) return std::nullopt;
    std::error_code ec;
    const std::filesystem::path old_p(old_workspace);
    const std::filesystem::path parent_p = old_p.parent_path();
    if (parent_p.empty() || !std::filesystem::exists(parent_p, ec)) return std::nullopt;

    // Explicit increment(ec): a range-for's operator++ throws on an I/O error.
    for (auto it = std::filesystem::directory_iterator(parent_p, std::filesystem::directory_options::skip_permission_denied, ec);
         !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
        const auto& entry = *it;
        std::error_code fe;
        if (!entry.is_directory(fe) || entry.is_symlink(fe)) continue;
        const std::wstring cand = platform::normalizeSeparators(entry.path().wstring());
        const auto canon = platform::canonicalPath(cand, true);
        if (!canon.has_value()) continue;
        const auto fid = platform::queryFileIdentity(*canon);
        if (fid.has_value() && fid->sameObject(expected_identity)) {
            return *canon;
        }
    }
    return std::nullopt;
}

bool ProjectRegistry::removeSource(
    std::string_view project_id,
    std::wstring_view source_dir,
    std::string* error_out) {
    ProjectEntry* proj = getMutable(project_id);
    if (proj == nullptr) {
        if (error_out) *error_out = "Project not found.";
        return false;
    }
    const auto target = platform::canonicalPath(source_dir, false).value_or(platform::normalizeSeparators(source_dir));
    const auto before_sz = proj->sources.size();
    std::erase_if(proj->sources, [&](const std::wstring& s) {
        const auto c_s = platform::canonicalPath(s, false).value_or(s);
        return platform::equalsOrdinalIgnoreCase(c_s, target);
    });
    if (proj->sources.size() == before_sz) {
        if (error_out) *error_out = "Source is not registered.";
        return false;
    }
    return save(error_out);
}

bool ProjectRegistry::renameProject(
    std::string_view project_id,
    std::string_view new_name,
    std::string* error_out) {
    ProjectEntry* proj = getMutable(project_id);
    if (proj == nullptr) {
        if (error_out) *error_out = "Project not found.";
        return false;
    }
    const std::string clean = trimAsciiAndUnicodeWhitespace(new_name);
    const auto len = QString::fromStdString(clean).size();
    if (clean.empty() || len > 100) {
        if (error_out) *error_out = "Invalid project name (must contain 1-100 characters).";
        return false;
    }
    const std::string prev = proj->name;
    proj->name = clean;
    if (!save(error_out)) {
        proj->name = prev;
        return false;
    }
    return true;
}

const ProjectEntry* ProjectRegistry::activate(
    std::string_view project_id,
    std::string* error_out) {
    ProjectEntry* proj = getMutable(project_id);
    if (proj == nullptr) {
        if (error_out) *error_out = "Project not found.";
        return nullptr;
    }
    active_id_ = proj->id;
    proj->last_opened = platform::currentUtcIso8601();
    if (!save(error_out)) {
        return nullptr;
    }
    return proj;
}

bool ProjectRegistry::removeProject(
    std::string_view project_id,
    bool reviewed_unresolved,
    const UnresolvedRecoveryCheck& has_pending_recovery,
    std::string* error_out) {
    const ProjectEntry* proj = get(project_id);
    if (proj == nullptr) {
        if (error_out) *error_out = "Project not found.";
        return false;
    }
    if (!reviewed_unresolved && has_pending_recovery && has_pending_recovery(proj->workspace, proj->id)) {
        if (error_out) {
            *error_out = "Explicit review of unresolved recovery records is required before removal.";
        }
        return false;
    }

    const std::string target_id(project_id);
    std::erase_if(projects_, [&](const ProjectEntry& p) { return p.id == target_id; });
    if (active_id_ == target_id) {
        active_id_ = projects_.empty() ? std::string{} : projects_.front().id;
    }
    return save(error_out);
}

bool ProjectRegistry::updateView(
    std::string_view project_id,
    std::string_view mode,
    std::wstring_view folder,
    const std::optional<std::wstring>& source,
    std::string* error_out) {
    ProjectEntry* proj = getMutable(project_id);
    if (proj == nullptr) return true;
    proj->last_mode = (mode == "source") ? "source" : "workspace";
    proj->last_folder = platform::normalizeSeparators(folder);
    proj->last_source = source.has_value()
                            ? std::optional<std::wstring>(platform::normalizeSeparators(*source))
                            : std::nullopt;
    return save(error_out);
}

void ProjectRegistry::updateViewDeferred(
    std::string_view project_id,
    std::string_view mode,
    std::wstring_view folder,
    const std::optional<std::wstring>& source) {
    ProjectEntry* proj = getMutable(project_id);
    if (proj == nullptr) return;
    const std::string new_mode = (mode == "source") ? "source" : "workspace";
    const std::wstring new_folder = platform::normalizeSeparators(folder);
    std::optional<std::wstring> new_source;
    if (source.has_value()) new_source = platform::normalizeSeparators(*source);
    if (proj->last_mode == new_mode && proj->last_folder == new_folder && proj->last_source == new_source) {
        return;
    }
    proj->last_mode = new_mode;
    proj->last_folder = new_folder;
    proj->last_source = std::move(new_source);
    view_dirty_ = true;
}

bool ProjectRegistry::flushPendingView(std::string* error_out) {
    if (!view_dirty_) return true;
    return save(error_out);
}

}  // namespace iao
