#include "core/library_ops.hpp"
#include "platform/windows_platform.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

#include <filesystem>
#include <unordered_map>

namespace iao {

namespace fs = std::filesystem;

// ---------------------------------------------------------------- rules
bool orgRuleMatches(const OrgRule& r, const AssetEntry& a) {
    if (!r.enabled || r.value.empty()) return false;
    const std::string v = platform::caseFoldUtf8(r.value);
    switch (r.condition) {
        case OrgRule::Condition::FolderContains: {
            const std::string folder = platform::caseFoldUtf8(platform::wideToUtf8(fs::path(a.path).parent_path().wstring()));
            return folder.find(v) != std::string::npos;
        }
        case OrgRule::Condition::ExtensionIs: {
            std::string ext = platform::caseFoldUtf8(platform::wideToUtf8(fs::path(a.path).extension().wstring()));
            if (!ext.empty() && ext.front() == '.') ext.erase(ext.begin());
            std::string want = v;
            if (!want.empty() && want.front() == '.') want.erase(want.begin());
            return ext == want;
        }
        case OrgRule::Condition::NameContains:
            return a.name_folded_utf8.find(v) != std::string::npos;
        case OrgRule::Condition::TypeIs: {
            const ImageFormat f = a.fmt.load();
            if (v == "audio") return isAudioFormat(f);
            if (v == "model" || v == "3d") return isModelFormat(f);
            if (v == "font") return isFontFormat(f);
            if (v == "image") return !isNonImageFormat(f);
            return false;
        }
    }
    return false;
}

std::vector<const AssetEntry*> orgRuleMatches(const OrgRule& rule, const std::vector<AssetEntry>& assets) {
    std::vector<const AssetEntry*> out;
    for (const auto& a : assets) {
        if (orgRuleMatches(rule, a)) out.push_back(&a);
    }
    return out;
}

std::string describeOrgRule(const OrgRule& r) {
    std::string c;
    switch (r.condition) {
        case OrgRule::Condition::FolderContains: c = "folder contains \"" + r.value + "\""; break;
        case OrgRule::Condition::ExtensionIs: c = "extension is ." + r.value; break;
        case OrgRule::Condition::NameContains: c = "name contains \"" + r.value + "\""; break;
        case OrgRule::Condition::TypeIs: c = "type is " + r.value; break;
    }
    return "If " + c + (r.action == OrgRule::Action::AddTag ? ", tag #" + r.target : ", add to collection \"" + r.target + "\"");
}

std::string orgRulesToJson(const std::vector<OrgRule>& rules) {
    QJsonArray arr;
    for (const auto& r : rules) {
        QJsonObject o;
        o.insert(QStringLiteral("condition"), static_cast<int>(r.condition));
        o.insert(QStringLiteral("value"), QString::fromStdString(r.value));
        o.insert(QStringLiteral("action"), static_cast<int>(r.action));
        o.insert(QStringLiteral("target"), QString::fromStdString(r.target));
        o.insert(QStringLiteral("enabled"), r.enabled);
        arr.append(o);
    }
    return QJsonDocument(arr).toJson(QJsonDocument::Compact).toStdString();
}

std::vector<OrgRule> orgRulesFromJson(const std::string& json) {
    std::vector<OrgRule> out;
    for (const QJsonValue& v : QJsonDocument::fromJson(QByteArray::fromStdString(json)).array()) {
        const QJsonObject o = v.toObject();
        OrgRule r;
        r.condition = static_cast<OrgRule::Condition>(std::clamp(o.value(QStringLiteral("condition")).toInt(), 0, 3));
        r.value = o.value(QStringLiteral("value")).toString().toStdString();
        r.action = static_cast<OrgRule::Action>(std::clamp(o.value(QStringLiteral("action")).toInt(), 0, 1));
        r.target = o.value(QStringLiteral("target")).toString().toStdString();
        r.enabled = o.value(QStringLiteral("enabled")).toBool(true);
        out.push_back(std::move(r));
    }
    return out;
}

// ---------------------------------------------------------------- restore
BackupManifest readBackupManifest(const std::wstring& manifest_or_dir) {
    BackupManifest m;
    fs::path p(manifest_or_dir);
    std::error_code ec;
    if (fs::is_directory(p, ec)) p /= L"manifest.json";
    QFile f(QString::fromStdWString(p.wstring()));
    if (!f.open(QIODevice::ReadOnly)) {
        m.error = "No manifest.json found. Pick the folder of a PixelTrunk backup.";
        return m;
    }
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    if (o.value(QStringLiteral("format")).toString() != QStringLiteral("pixeltrunk-backup")) {
        m.error = "That isn't a PixelTrunk backup manifest.";
        return m;
    }
    m.project_name = o.value(QStringLiteral("project_name")).toString().toStdString();
    m.app_version = o.value(QStringLiteral("app_version")).toString().toStdString();
    m.created = o.value(QStringLiteral("created")).toString().toStdString();
    m.workspace_root = o.value(QStringLiteral("workspace_root")).toString().toStdWString();
    m.includes_workspace_files = o.value(QStringLiteral("includes_workspace_files")).toBool();
    for (const QJsonValue& v : o.value(QStringLiteral("linked_sources")).toArray()) m.linked_sources.push_back(v.toString().toStdWString());
    m.backup_dir = p.parent_path().wstring();
    m.ok = true;
    return m;
}

OperationOutcome restoreWorkspaceFiles(const BackupManifest& m, const std::wstring& target, const EngineProgressSink* progress) {
    OperationOutcome out;
    const fs::path src = fs::path(m.backup_dir) / L"Workspace";
    std::error_code ec;
    fs::create_directories(target, ec);
    if (!m.includes_workspace_files || !fs::is_directory(src, ec)) {
        out.ok = true;
        out.message = "This backup holds metadata only; no files to restore.";
        return out;
    }
    std::vector<fs::path> files;
    for (auto it = fs::recursive_directory_iterator(src, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        std::error_code e2;
        if (it->is_regular_file(e2)) files.push_back(it->path());
    }
    if (progress && progress->onStartRunning) progress->onStartRunning(static_cast<std::int64_t>(files.size()), 0);
    std::size_t copied = 0;
    for (const auto& f : files) {
        if (progress && progress->isCancelled && progress->isCancelled()) {
            out.cancelled = true;
            break;
        }
        const fs::path dst = fs::path(target) / fs::relative(f, src, ec);
        std::error_code e3;
        if (fs::exists(dst, e3)) {
            out.skipped.push_back(dst.wstring());
            if (progress && progress->onAdvance) progress->onAdvance(0, 0, 1, 0, "");
            continue;
        }
        fs::create_directories(dst.parent_path(), e3);
        fs::copy_file(f, dst, fs::copy_options::none, e3);
        if (e3) {
            out.failed.push_back({f.wstring(), e3.message()});
            if (progress && progress->onAdvance) progress->onAdvance(0, 1, 0, 0, "");
        } else {
            ++copied;
            out.completed.push_back({f.wstring(), dst.wstring()});
            if (progress && progress->onAdvance) progress->onAdvance(1, 0, 0, 0, platform::wideToUtf8(dst.filename().wstring()));
        }
    }
    out.ok = out.failed.empty() && !out.cancelled;
    out.message = "Restored " + std::to_string(copied) + " file(s)" +
                  (out.skipped.empty() ? "." : ", kept " + std::to_string(out.skipped.size()) + " existing file(s).");
    return out;
}

// ---------------------------------------------------------------- cross-project search
std::vector<CrossProjectHit> searchAcrossProjects(const std::vector<CrossProjectRoot>& roots, const std::string& query,
                                                  MetadataRepository& repo, std::size_t limit, const std::atomic<bool>* cancel) {
    std::vector<CrossProjectHit> hits;
    std::vector<std::string> words;
    {
        std::string q = platform::caseFoldUtf8(query), w;
        for (char c : q + " ") {
            if (c == ' ') {
                if (!w.empty()) words.push_back(w);
                w.clear();
            } else {
                w.push_back(c);
            }
        }
    }
    if (words.empty()) return hits;
    std::unordered_map<std::string, std::unordered_map<std::wstring, AssetMetadataBundle>> meta_by_project;
    for (const auto& r : roots) {
        if (cancel && cancel->load()) break;
        auto mit = meta_by_project.find(r.project_id);
        if (mit == meta_by_project.end()) mit = meta_by_project.emplace(r.project_id, repo.getProjectAssetMetadataMap(r.project_id)).first;
        const auto& meta = mit->second;
        std::error_code ec;
        for (auto it = fs::recursive_directory_iterator(r.root, fs::directory_options::skip_permission_denied, ec);
             !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (cancel && cancel->load()) break;
            std::error_code e2;
            if (it->is_symlink(e2)) {
                if (it->is_directory(e2)) it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file(e2)) continue;
            const std::wstring name = it->path().filename().wstring();
            if (!isSupportedImageExtension(name)) continue;
            const std::string folded = platform::caseFoldUtf8(platform::wideToUtf8(name));
            const std::wstring path = platform::normalizeSeparators(it->path().wstring());
            const AssetMetadataBundle* b = nullptr;
            if (auto m = meta.find(platform::caseFold(path)); m != meta.end()) b = &m->second;
            std::string matched;
            bool all = true;
            for (const auto& w : words) {
                const bool tag_word = w.size() > 1 && w.front() == '#';
                const std::string needle = tag_word ? w.substr(1) : w;
                bool hit = false;
                if (!tag_word && folded.find(needle) != std::string::npos) {
                    hit = true;
                    if (matched.empty()) matched = "name";
                }
                if (!hit && b) {
                    for (const auto& t : b->tags) {
                        if (t.find(needle) != std::string::npos) {
                            hit = true;
                            if (matched.empty() || matched == "name") matched = "tag #" + t;
                            break;
                        }
                    }
                    if (!hit && !tag_word && platform::caseFoldUtf8(b->note).find(needle) != std::string::npos) {
                        hit = true;
                        if (matched.empty()) matched = "note";
                    }
                }
                if (!hit) {
                    all = false;
                    break;
                }
            }
            if (!all) continue;
            hits.push_back({r.project_id, r.project_name, path, r.is_source, matched});
            if (hits.size() >= limit) return hits;
        }
    }
    return hits;
}

}  // namespace iao
