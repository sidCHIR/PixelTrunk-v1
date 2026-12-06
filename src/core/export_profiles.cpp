#include "core/export_profiles.hpp"

#include "core/rename_pattern.hpp"
#include "core/search_query.hpp"
#include "platform/windows_platform.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <set>

namespace iao {

namespace fs = std::filesystem;

std::string ProfileRunReport::summary() const {
    std::string s = std::to_string(written) + " file(s) written";
    if (skipped) s += ", " + std::to_string(skipped) + " skipped (already there)";
    if (failed) s += ", " + std::to_string(failed) + " failed";
    if (!unmatched.empty()) s += ", " + std::to_string(unmatched.size()) + " matched no rule";
    return s + ".";
}

ProfileRunReport runExportProfile(const ExportProfile& profile, const std::vector<const AssetEntry*>& assets,
                                  const std::function<std::wstring(const AssetEntry&)>& relative_folder, bool dry_run) {
    ProfileRunReport rep;
    rep.per_rule.assign(profile.rules.size(), 0);
    std::vector<SearchQuery> queries;
    for (const auto& r : profile.rules) queries.push_back(SearchQuery::parse(r.match));
    std::vector<std::size_t> counters(profile.rules.size(), 0);
    std::set<std::wstring> planned;  // targets already claimed in this run (dry runs can't look at the disk for them)

    for (const AssetEntry* a : assets) {
        if (a == nullptr) continue;
        const std::wstring rel_folder = relative_folder ? relative_folder(*a) : std::wstring();
        std::string folder_cf = platform::wideToUtf8(platform::caseFold(rel_folder));
        std::replace(folder_cf.begin(), folder_cf.end(), '\\', '/');
        int rule = -1;
        for (std::size_t i = 0; i < queries.size(); ++i) {
            if (profile.rules[i].destination.empty()) continue;
            if (queries[i].matches(*a, folder_cf)) {
                rule = static_cast<int>(i);
                break;
            }
        }
        if (rule < 0) {
            rep.unmatched.push_back(a->path);
            continue;
        }
        const ExportProfileRule& r = profile.rules[static_cast<std::size_t>(rule)];
        ++rep.per_rule[static_cast<std::size_t>(rule)];
        const fs::path src(a->path);
        std::wstring stem = src.stem().wstring();
        if (!r.rename_pattern.empty()) {
            RenamePatternOptions ro;
            ro.pattern = r.rename_pattern;
            RenameTokenValues v;
            v.stem = stem;
            v.folder = src.parent_path().filename().wstring();
            v.index = ++counters[static_cast<std::size_t>(rule)];
            v.width = a->width.load();
            v.height = a->height.load();
            v.mtime_100ns = a->mtime_100ns;
            if (auto e = expandRenamePattern(ro, v)) stem = *e;
        }
        const std::wstring leaf = stem + src.extension().wstring();
        fs::path dst = fs::path(r.destination);
        if (r.keep_folders && !rel_folder.empty()) dst /= rel_folder;
        dst /= leaf;

        ProfileWrite w;
        w.source = a->path;
        w.rule = rule;
        std::error_code ec;
        auto taken = [&](const fs::path& p) { return planned.contains(platform::caseFold(p.wstring())) || fs::exists(p, ec); };
        if (taken(dst)) {
            if (r.on_conflict == ProfileConflict::Skip) {
                w.status = ProfileWrite::Status::Skipped;
            } else if (r.on_conflict == ProfileConflict::Replace && !planned.contains(platform::caseFold(dst.wstring()))) {
                w.status = ProfileWrite::Status::Replaced;
            } else {
                const fs::path base = dst;
                for (int n = 2; taken(dst) && n < 10000; ++n)
                    dst = base.parent_path() / (base.stem().wstring() + L" (" + std::to_wstring(n) + L")" + base.extension().wstring());
                w.status = ProfileWrite::Status::Renamed;
            }
        }
        w.target = dst.wstring();
        if (w.status == ProfileWrite::Status::Skipped) {
            ++rep.skipped;
            rep.writes.push_back(std::move(w));
            continue;
        }
        planned.insert(platform::caseFold(dst.wstring()));
        if (!dry_run) {
            fs::create_directories(dst.parent_path(), ec);
            // Copy next to the target, then swap, so an engine watching the folder never sees half a file.
            const fs::path tmp = dst.parent_path() / (L"." + dst.filename().wstring() + L".pt-tmp");
            fs::copy_file(src, tmp, fs::copy_options::overwrite_existing, ec);
            if (!ec && !MoveFileExW(platform::toExtendedPath(tmp.wstring()).c_str(), platform::toExtendedPath(dst.wstring()).c_str(),
                                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                w.error = "could not replace " + platform::wideToUtf8(dst.filename().wstring());
                fs::remove(tmp, ec);
                w.status = ProfileWrite::Status::Failed;
            } else if (ec) {
                w.error = ec.message();
                w.status = ProfileWrite::Status::Failed;
            }
        }
        if (w.status == ProfileWrite::Status::Failed) ++rep.failed;
        else ++rep.written;
        rep.writes.push_back(std::move(w));
    }
    return rep;
}

namespace {
const char* conflictName(ProfileConflict c) {
    return c == ProfileConflict::Replace ? "replace" : c == ProfileConflict::Skip ? "skip" : "keep_both";
}
ProfileConflict conflictFrom(const QString& s) {
    return s == QLatin1String("replace") ? ProfileConflict::Replace : s == QLatin1String("skip") ? ProfileConflict::Skip : ProfileConflict::KeepBoth;
}
}  // namespace

void ExportProfileStore::load() {
    std::lock_guard lk(mutex_);
    by_project_.clear();
    QFile f(QString::fromStdWString(file_));
    if (!f.open(QIODevice::ReadOnly)) return;
    const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
    for (auto it = root.begin(); it != root.end(); ++it) {
        std::vector<ExportProfile> list;
        for (const auto& pv : it.value().toArray()) {
            const QJsonObject po = pv.toObject();
            ExportProfile p;
            p.name = po.value(QStringLiteral("name")).toString().toStdString();
            for (const auto& rv : po.value(QStringLiteral("rules")).toArray()) {
                const QJsonObject ro = rv.toObject();
                ExportProfileRule r;
                r.match = ro.value(QStringLiteral("match")).toString().toStdString();
                r.destination = ro.value(QStringLiteral("destination")).toString().toStdWString();
                r.keep_folders = ro.value(QStringLiteral("keep_folders")).toBool();
                r.rename_pattern = ro.value(QStringLiteral("rename_pattern")).toString().toStdWString();
                r.on_conflict = conflictFrom(ro.value(QStringLiteral("on_conflict")).toString());
                p.rules.push_back(std::move(r));
            }
            if (!p.name.empty()) list.push_back(std::move(p));
        }
        by_project_[it.key().toStdString()] = std::move(list);
    }
}

std::vector<ExportProfile> ExportProfileStore::profilesFor(const std::string& project_id) const {
    std::lock_guard lk(mutex_);
    const auto it = by_project_.find(project_id);
    return it == by_project_.end() ? std::vector<ExportProfile>{} : it->second;
}

void ExportProfileStore::setProfiles(const std::string& project_id, std::vector<ExportProfile> profiles) {
    std::lock_guard lk(mutex_);
    by_project_[project_id] = std::move(profiles);
}

bool ExportProfileStore::save(std::string* error_out) const {
    QJsonObject root;
    {
        std::lock_guard lk(mutex_);
        for (const auto& [pid, list] : by_project_) {
            QJsonArray arr;
            for (const auto& p : list) {
                QJsonArray rules;
                for (const auto& r : p.rules) {
                    rules.append(QJsonObject{{QStringLiteral("match"), QString::fromStdString(r.match)},
                                             {QStringLiteral("destination"), QString::fromStdWString(r.destination)},
                                             {QStringLiteral("keep_folders"), r.keep_folders},
                                             {QStringLiteral("rename_pattern"), QString::fromStdWString(r.rename_pattern)},
                                             {QStringLiteral("on_conflict"), QString::fromLatin1(conflictName(r.on_conflict))}});
                }
                arr.append(QJsonObject{{QStringLiteral("name"), QString::fromStdString(p.name)}, {QStringLiteral("rules"), rules}});
            }
            root.insert(QString::fromStdString(pid), arr);
        }
    }
    const QByteArray bytes = QJsonDocument(root).toJson();
    return platform::atomicWriteFile(file_, std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())), error_out);
}

}  // namespace iao
