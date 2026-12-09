#include "core/library_ops.hpp"
#include "core/project_backup.hpp"
#include "platform/windows_platform.hpp"
#include "core/release_tools.hpp"
#include "core/thumbnail_pipeline.hpp"

#include <QBuffer>
#include <QImage>
#include <set>

#include "miniz.h"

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
    m.complete = o.value(QStringLiteral("complete")).toBool(true);
    for (const QJsonValue& v : o.value(QStringLiteral("failed_files")).toArray()) m.failed_files.push_back(v.toString().toStdWString());
    for (const QJsonValue& v : o.value(QStringLiteral("files")).toArray()) {
        const QJsonObject fo = v.toObject();
        const QString rel = fo.value(QStringLiteral("path")).toString();
        if (rel.isEmpty()) continue;
        m.checksums[rel.toStdWString()] = {static_cast<std::uint64_t>(fo.value(QStringLiteral("size")).toDouble()),
                                           fo.value(QStringLiteral("sha256")).toString().toStdString()};
    }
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
        if (it->is_regular_file(e2) && it->path().extension() != L".ptpart") files.push_back(it->path());
    }
    if (progress && progress->onStartRunning) progress->onStartRunning(static_cast<std::int64_t>(files.size()), 0);
    std::size_t copied = 0, verified = 0;
    std::set<std::wstring> seen;
    for (const auto& f : files) {
        if (progress && progress->isCancelled && progress->isCancelled()) {
            out.cancelled = true;
            break;
        }
        const fs::path rel = fs::relative(f, src, ec);
        const std::wstring rel_key = rel.generic_wstring();
        seen.insert(rel_key);
        const fs::path dst = fs::path(target) / rel;
        std::error_code e3;
        if (fs::exists(dst, e3)) {
            out.skipped.push_back(dst.wstring());
            if (progress && progress->onAdvance) progress->onAdvance(0, 0, 1, 0, "");
            continue;
        }
        fs::create_directories(dst.parent_path(), e3);
        std::string sha, why;
        std::uint64_t size = 0;
        if (!copyFileHashed(f.wstring(), dst.wstring(), &sha, &size, &why)) {
            out.failed.push_back({f.wstring(), why});
            if (progress && progress->onAdvance) progress->onAdvance(0, 1, 0, 0, "");
            continue;
        }
        if (const auto c = m.checksums.find(rel_key); c != m.checksums.end()) {
            if (c->second.size != size || (!c->second.sha256.empty() && c->second.sha256 != sha)) {
                // Kept (a damaged copy can still be partly useful) but never counted as restored.
                out.failed.push_back({dst.wstring(), "differs from the file that was backed up (the backup copy is damaged)"});
                if (progress && progress->onAdvance) progress->onAdvance(0, 1, 0, 0, "");
                continue;
            }
            ++verified;
        }
        ++copied;
        out.completed.push_back({f.wstring(), dst.wstring()});
        out.bytes_transferred += size;
        if (progress && progress->onAdvance) progress->onAdvance(1, 0, 0, size, platform::wideToUtf8(dst.filename().wstring()));
    }
    std::size_t missing = 0;
    if (!out.cancelled)
        for (const auto& [rel, c] : m.checksums)
            if (!seen.contains(rel)) {
                ++missing;
                out.failed.push_back({(fs::path(target) / rel).wstring(), "is missing from the backup folder"});
            }
    out.ok = out.failed.empty() && !out.cancelled;
    std::string msg = "Restored " + std::to_string(copied) + " file(s)";
    if (!m.checksums.empty()) msg += verified == copied ? ", each checked against the backup" : "";
    msg += ".";
    if (!out.skipped.empty()) msg += " Kept " + std::to_string(out.skipped.size()) + " file(s) that already existed in the target.";
    if (!out.failed.empty()) {
        msg += " " + std::to_string(out.failed.size()) + " file(s) could not be restored";
        if (missing) msg += " (" + std::to_string(missing) + " missing from the backup)";
        msg += ":";
        const std::size_t show = std::min<std::size_t>(out.failed.size(), 5);
        for (std::size_t i = 0; i < show; ++i)
            msg += "\n  " + platform::wideToUtf8(fs::path(out.failed[i].path).filename().wstring()) + ": " + out.failed[i].error;
        if (out.failed.size() > show) msg += "\n  … and " + std::to_string(out.failed.size() - show) + " more.";
    }
    if (out.cancelled) msg += " Restore was cancelled; files restored so far were kept.";
    if (!m.complete)
        msg += " This backup was incomplete when it was made: " + std::to_string(m.failed_files.size()) + " file(s) were never in it.";
    out.message = msg;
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

// ---------------------------------------------------------------- export
ExportPlan planExport(const std::vector<ExportItem>& items0, const ExportOptions& o) {
    ExportPlan plan;
    struct Item {
        ExportItem item;
        bool dependency = false;
    };
    std::vector<Item> items;
    for (const auto& i : items0) items.push_back({i, false});
    if (o.include_dependencies) {
        std::set<std::wstring> have;
        for (const auto& i : items) have.insert(platform::caseFold(i.item.source));
        const std::size_t n = items.size();
        for (std::size_t k = 0; k < n; ++k) {
            const auto deps = findDependencies(items[k].item.source);
            for (const auto& m : deps.missing) plan.missing.push_back(m);
            const fs::path base = fs::path(items[k].item.source).parent_path();
            for (const auto& d : deps.found) {
                if (!have.insert(platform::caseFold(d)).second) continue;
                std::error_code ec;
                const auto rel = fs::relative(fs::path(d).parent_path(), base, ec);
                ExportItem e{d, items[k].item.relative_folder};
                if (!ec && !rel.empty() && rel != L".") e.relative_folder = (fs::path(e.relative_folder) / rel).lexically_normal().wstring();
                items.push_back({e, true});
            }
        }
    }
    std::set<std::wstring> used_names;
    for (const auto& [it, dependency] : items) {
        ExportPlanEntry e;
        e.source = it.source;
        e.dependency = dependency;
        const fs::path src(it.source);
        std::wstring leaf = src.filename().wstring();
        const ImageFormat fmt = parseImageFormat(src.extension().wstring().substr(src.extension().empty() ? 0 : 1));
        if (o.convert_to_png && fmt != ImageFormat::Unknown && fmt != ImageFormat::PNG && !isNonImageFormat(fmt)) {
            e.converts = true;
            leaf = src.stem().wstring() + L".png";
        }
        fs::path rel = o.keep_folders && !it.relative_folder.empty() ? fs::path(it.relative_folder) / leaf : fs::path(leaf);
        std::wstring key = platform::caseFold(rel.wstring());
        auto bump = [&](int n) {
            return rel.parent_path() / (fs::path(leaf).stem().wstring() + L" (" + std::to_wstring(n) + L")" + fs::path(leaf).extension().wstring());
        };
        const fs::path wanted = rel;
        std::error_code ec;
        for (int n = 2; n < 10000; ++n) {
            const bool clash_inside = used_names.contains(key);
            const bool clash_on_disk = !o.as_zip && fs::exists(fs::path(o.destination) / rel, ec);
            if (!clash_inside && !clash_on_disk) break;
            rel = bump(n);
            key = platform::caseFold(rel.wstring());
        }
        e.renamed = rel != wanted;
        used_names.insert(key);
        e.relative_target = rel.wstring();
        std::error_code sec;
        const auto sz = fs::file_size(src, sec);
        if (!sec) plan.bytes += sz;
        plan.entries.push_back(std::move(e));
    }
    return plan;
}

OperationOutcome exportAssets(const std::vector<ExportItem>& items0, const ExportOptions& o, const EngineProgressSink* progress) {
    OperationOutcome out;
    const ExportPlan plan = planExport(items0, o);
    if (progress && progress->onStartRunning) progress->onStartRunning(static_cast<std::int64_t>(plan.entries.size()), 0);

    mz_zip_archive zip{};
    if (o.as_zip && !mz_zip_writer_init_heap(&zip, 0, 0)) {
        out.message = "Could not start the ZIP file.";
        return out;
    }
    std::size_t done = 0;
    for (const auto& e : plan.entries) {
        if (progress && progress->isCancelled && progress->isCancelled()) {
            out.cancelled = true;
            break;
        }
        const fs::path src(e.source);
        QByteArray converted;
        if (e.converts) {
            const ImageFormat fmt = parseImageFormat(src.extension().wstring().substr(src.extension().empty() ? 0 : 1));
            QImage img = isExtraImageFormat(fmt) ? decodeExtraImage(e.source, fmt, 4096) : QImage(QString::fromStdWString(e.source));
            if (img.isNull()) {
                out.failed.push_back({e.source, "could not be converted to PNG"});
                continue;
            }
            QBuffer b(&converted);
            b.open(QIODevice::WriteOnly);
            img.save(&b, "PNG");
        }
        std::error_code ec;
        if (o.as_zip) {
            QByteArray bytes = converted;
            if (bytes.isEmpty()) {
                QFile f(QString::fromStdWString(platform::toExtendedPath(e.source)));
                if (!f.open(QIODevice::ReadOnly)) {
                    out.failed.push_back({e.source, "cannot read"});
                    continue;
                }
                bytes = f.readAll();
            }
            std::wstring zname = e.relative_target;
            std::replace(zname.begin(), zname.end(), platform::kSep, L'/');
            const std::string zn = platform::wideToUtf8(zname);
            if (!mz_zip_writer_add_mem(&zip, zn.c_str(), bytes.constData(), static_cast<size_t>(bytes.size()), MZ_DEFAULT_COMPRESSION)) {
                out.failed.push_back({e.source, "could not add to the ZIP"});
                continue;
            }
            out.bytes_transferred += static_cast<std::uint64_t>(bytes.size());
        } else {
            fs::path dst = fs::path(o.destination) / e.relative_target;
            // The plan already avoided existing files; something may have appeared since, so check again.
            const fs::path leaf = dst.filename();
            for (int n = 2; fs::exists(dst, ec) && n < 10000; ++n)
                dst = dst.parent_path() / (leaf.stem().wstring() + L" (" + std::to_wstring(n) + L")" + leaf.extension().wstring());
            fs::create_directories(dst.parent_path(), ec);
            std::string err;
            if (!converted.isEmpty()) {
                if (!platform::atomicWriteFile(dst.wstring(), std::string_view(converted.constData(), static_cast<std::size_t>(converted.size())), &err)) {
                    out.failed.push_back({e.source, err});
                    continue;
                }
            } else {
                fs::copy_file(src, dst, fs::copy_options::none, ec);
                if (ec) {
                    out.failed.push_back({e.source, ec.message()});
                    continue;
                }
            }
            out.completed.push_back({e.source, dst.wstring()});
        }
        ++done;
        if (progress && progress->onAdvance) progress->onAdvance(1, 0, 0, 0, platform::wideToUtf8(fs::path(e.relative_target).filename().wstring()));
    }
    if (!o.credits_markdown.empty()) {
        if (o.as_zip) {
            mz_zip_writer_add_mem(&zip, "CREDITS.md", o.credits_markdown.data(), o.credits_markdown.size(), MZ_DEFAULT_COMPRESSION);
        } else {
            platform::atomicWriteFile((fs::path(o.destination) / L"CREDITS.md").wstring(), o.credits_markdown, nullptr);
        }
    }
    if (o.as_zip) {
        void* mem = nullptr;
        size_t size = 0;
        std::string err;
        const bool ok = mz_zip_writer_finalize_heap_archive(&zip, &mem, &size) &&
                        platform::atomicWriteFile(o.destination, std::string_view(static_cast<const char*>(mem), size), &err);
        mz_zip_writer_end(&zip);
        if (!ok) {
            out.message = "Could not write the ZIP file. " + err;
            return out;
        }
    }
    out.ok = out.failed.empty() && !out.cancelled;
    out.message = "Exported " + std::to_string(done) + " file(s)" + (o.as_zip ? " into the ZIP." : ".");
    if (!plan.missing.empty()) out.message += " " + std::to_string(plan.missing.size()) + " referenced file(s) were missing.";
    if (!out.failed.empty()) out.message += " " + std::to_string(out.failed.size()) + " failed.";
    return out;
}

}  // namespace iao

