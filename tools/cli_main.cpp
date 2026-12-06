// pixeltrunk-cli — the same checks the desktop app runs, for build pipelines (H10).
// Every command prints human-readable text, or JSON with --json, and returns a non-zero exit code on failure,
// so a CI job or a pre-build script can stop the build.
#include "core/asset_tools.hpp"
#include "core/credits.hpp"
#include "core/directory_scanner.hpp"
#include "core/metadata_repository.hpp"
#include "core/project_registry.hpp"
#include "core/release_tools.hpp"
#include "platform/windows_platform.hpp"
#include "pixeltrunk_version.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QRegularExpression>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include <cstdio>
#include <filesystem>
#include <iostream>

using namespace iao;
namespace fs = std::filesystem;

namespace {

void out(const QString& s) {
    const QByteArray b = s.toUtf8();
    std::fwrite(b.constData(), 1, static_cast<size_t>(b.size()), stdout);
    std::fputc('\n', stdout);
}
int fail(const QString& s) {
    const QByteArray b = s.toUtf8();
    std::fwrite(b.constData(), 1, static_cast<size_t>(b.size()), stderr);
    std::fputc('\n', stderr);
    return 2;
}

QString opt(const QStringList& a, const QString& name, const QString& def = {}) {
    const int i = a.indexOf(name);
    return (i >= 0 && i + 1 < a.size()) ? a[i + 1] : def;
}
bool flag(const QStringList& a, const QString& name) { return a.contains(name); }
std::wstring wpath(const QString& s) { return platform::normalizeSeparators(QDir::toNativeSeparators(s).toStdWString()); }

std::vector<AssetEntry> scanFolder(const std::wstring& folder) {
    std::vector<ScannedFolderRaw> f;
    std::vector<ScannedAssetRaw> raw;
    DirectoryScanner::scanRootTree(folder, ScopeKind::Workspace, f, raw, true, nullptr);
    std::vector<AssetEntry> out(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
        auto& a = out[i];
        const auto& r = raw[i];
        a.path = r.path;
        a.path_cf = platform::caseFold(r.path);
        a.name = r.name;
        a.name_utf8 = platform::wideToUtf8(r.name);
        a.name_folded_utf8 = platform::caseFoldUtf8(a.name_utf8);
        a.fmt.store(r.fmt);
        a.width.store(r.width);
        a.height.store(r.height);
        a.has_alpha.store(r.has_alpha);
        a.size_bytes = r.size_bytes;
        a.scope = ScopeKind::Workspace;
    }
    return out;
}

void usage() {
    out(QStringLiteral(
        "pixeltrunk-cli " PIXELTRUNK_VERSION "\n"
        "Usage:\n"
        "  pixeltrunk-cli scan <folder> [--json]\n"
        "  pixeltrunk-cli validate <folder> --rules <rules.json> [--rule <name>] [--json]\n"
        "  pixeltrunk-cli atlas <folder> --out <atlas.png> [--padding 2] [--extrude 1] [--max 4096] [--trim] [--no-pow2]\n"
        "  pixeltrunk-cli credits --project <name or id> --out <CREDITS.md|.txt|.csv> [--data-dir <dir>]\n"
        "  pixeltrunk-cli release record <workspace> --name <name> --out <release.json>\n"
        "  pixeltrunk-cli release verify <release.json> <workspace> [--json]\n"
        "  pixeltrunk-cli godot-usage <godot project folder> [--json]\n"
        "Exit codes: 0 ok, 1 checks failed, 2 usage or I/O error."));
}

}  // namespace

int main(int argc, char* argv[]) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);  // QImage/QPainter for atlases
    QStringList a = app.arguments();
    a.removeFirst();
    if (a.isEmpty() || flag(a, QStringLiteral("--help")) || flag(a, QStringLiteral("-h"))) {
        usage();
        return a.isEmpty() ? 2 : 0;
    }
    const QString cmd = a[0];
    const bool json = flag(a, QStringLiteral("--json"));

    if (cmd == QStringLiteral("scan") && a.size() >= 2) {
        const auto assets = scanFolder(wpath(a[1]));
        QJsonArray arr;
        for (const auto& x : assets) {
            QJsonObject o;
            o.insert(QStringLiteral("path"), QString::fromStdWString(x.path));
            o.insert(QStringLiteral("format"), QString::fromLatin1(imageFormatLabel(x.fmt.load())));
            o.insert(QStringLiteral("width"), static_cast<int>(x.width.load()));
            o.insert(QStringLiteral("height"), static_cast<int>(x.height.load()));
            o.insert(QStringLiteral("bytes"), static_cast<qint64>(x.size_bytes));
            arr.append(o);
            if (!json) out(QStringLiteral("%1\t%2\t%3x%4").arg(QString::fromLatin1(imageFormatLabel(x.fmt.load())), QString::fromStdWString(x.path)).arg(x.width.load()).arg(x.height.load()));
        }
        if (json) out(QString::fromUtf8(QJsonDocument(arr).toJson()));
        else out(QStringLiteral("%1 asset(s)").arg(assets.size()));
        return 0;
    }

    if (cmd == QStringLiteral("validate") && a.size() >= 2) {
        QFile rf(opt(a, QStringLiteral("--rules")));
        if (!rf.open(QIODevice::ReadOnly)) return fail(QStringLiteral("Cannot read --rules file."));
        auto rules = validationRulesFromJson(rf.readAll().toStdString());
        const QString only = opt(a, QStringLiteral("--rule"));
        if (!only.isEmpty()) std::erase_if(rules, [&](const ValidationRule& r) { return QString::fromStdString(r.name) != only; });
        if (rules.empty()) return fail(QStringLiteral("No rules to check."));
        const auto assets = scanFolder(wpath(a[1]));
        std::vector<const AssetEntry*> ptrs;
        for (const auto& x : assets) ptrs.push_back(&x);
        QJsonArray arr;
        int problems = 0;
        for (const auto& r : rules) {
            for (const auto& i : validateAssets(ptrs, r)) {
                ++problems;
                QJsonObject o;
                o.insert(QStringLiteral("rule"), QString::fromStdString(r.name));
                o.insert(QStringLiteral("path"), QString::fromStdWString(i.path));
                o.insert(QStringLiteral("problem"), QString::fromStdString(i.problem));
                arr.append(o);
                if (!json) out(QStringLiteral("FAIL  %1  %2  (%3)").arg(QString::fromStdWString(i.path), QString::fromStdString(i.problem), QString::fromStdString(r.name)));
            }
        }
        if (json) out(QString::fromUtf8(QJsonDocument(QJsonObject{{QStringLiteral("checked"), static_cast<int>(assets.size())}, {QStringLiteral("problems"), arr}}).toJson()));
        else out(QStringLiteral("%1 asset(s) checked, %2 problem(s).").arg(assets.size()).arg(problems));
        return problems ? 1 : 0;
    }

    if (cmd == QStringLiteral("atlas") && a.size() >= 2) {
        const QString outp = opt(a, QStringLiteral("--out"));
        if (outp.isEmpty()) return fail(QStringLiteral("--out is required."));
        std::vector<AtlasInput> in;
        for (const auto& x : scanFolder(wpath(a[1]))) {
            if (isNonImageFormat(x.fmt.load())) continue;
            QImage img(QString::fromStdWString(x.path));
            if (!img.isNull()) in.push_back({platform::wideToUtf8(fs::path(x.path).stem().wstring()), img});
        }
        AtlasOptions o;
        o.padding = opt(a, QStringLiteral("--padding"), QStringLiteral("2")).toInt();
        o.extrude = opt(a, QStringLiteral("--extrude"), QStringLiteral("1")).toInt();
        o.max_size = opt(a, QStringLiteral("--max"), QStringLiteral("4096")).toInt();
        o.trim = flag(a, QStringLiteral("--trim"));
        o.power_of_two = !flag(a, QStringLiteral("--no-pow2"));
        const auto atlas = packAtlas(in, o);
        if (!atlas.ok) return fail(QString::fromStdString(atlas.error));
        if (!atlas.image.save(outp, "PNG")) return fail(QStringLiteral("Cannot write %1").arg(outp));
        QString json_path = outp;
        json_path.replace(QRegularExpression(QStringLiteral("\\.png$"), QRegularExpression::CaseInsensitiveOption), QStringLiteral(".json"));
        std::string err;
        if (!platform::atomicWriteFile(wpath(json_path), atlasToJson(atlas, QFileInfo(outp).fileName().toStdString()), &err))
            return fail(QString::fromStdString(err));
        out(QStringLiteral("Atlas %1x%2 with %3 sprites -> %4").arg(atlas.image.width()).arg(atlas.image.height()).arg(atlas.rects.size()).arg(outp));
        return 0;
    }

    if (cmd == QStringLiteral("credits")) {
        const QString data = opt(a, QStringLiteral("--data-dir"), QString::fromStdWString(platform::defaultNativeDataDirectory()));
        const QString proj = opt(a, QStringLiteral("--project"));
        const QString outp = opt(a, QStringLiteral("--out"));
        if (proj.isEmpty() || outp.isEmpty()) return fail(QStringLiteral("--project and --out are required."));
        ProjectRegistry reg(wpath(data) + platform::nat(L"\\projects.json"));
        reg.load();
        const ProjectEntry* p = nullptr;
        for (const auto& e : reg.projects())
            if (QString::fromStdString(e.id) == proj || QString::fromStdString(e.name).compare(proj, Qt::CaseInsensitive) == 0) p = &e;
        if (!p) return fail(QStringLiteral("No project named %1.").arg(proj));
        MetadataRepository repo(wpath(data) + platform::nat(L"\\metadata"));
        const auto assets = scanFolder(p->workspace);
        std::vector<const AssetEntry*> ptrs;
        for (const auto& x : assets) ptrs.push_back(&x);
        const std::wstring lower = platform::caseFold(wpath(outp));
        const CreditsFormat fmt = lower.ends_with(L".csv") ? CreditsFormat::Csv : lower.ends_with(L".txt") ? CreditsFormat::PlainText : CreditsFormat::Markdown;
        const auto rep = CreditsBuilder::build(ptrs, p->sources, repo.getAssetOriginsMap(p->id), repo.listSourcePacks(p->id), fmt, p->name,
                                               platform::currentUtcIso8601().substr(0, 10), repo.getAssetCreditOverrides(p->id));
        std::string err;
        if (!platform::atomicWriteFile(wpath(outp), rep.text, &err)) return fail(QString::fromStdString(err));
        out(QStringLiteral("Credits for %1 asset(s), %2 attributed, %3 unknown.").arg(rep.asset_count).arg(rep.attributed_count).arg(rep.unknown_origin.size()));
        return rep.unknown_origin.empty() && rep.packs_missing_info.empty() ? 0 : 1;
    }

    if (cmd == QStringLiteral("release") && a.size() >= 3) {
        if (a[1] == QStringLiteral("record")) {
            const QString outp = opt(a, QStringLiteral("--out"));
            if (outp.isEmpty()) return fail(QStringLiteral("--out is required."));
            const auto rec = recordRelease(opt(a, QStringLiteral("--name"), QStringLiteral("release")).toStdString(), wpath(a[2]), {});
            std::string err;
            if (!platform::atomicWriteFile(wpath(outp), releaseToJson(rec), &err)) return fail(QString::fromStdString(err));
            out(QStringLiteral("Recorded %1 file(s) -> %2").arg(rec.entries.size()).arg(outp));
            return 0;
        }
        if (a[1] == QStringLiteral("verify") && a.size() >= 4) {
            QFile f(a[2]);
            if (!f.open(QIODevice::ReadOnly)) return fail(QStringLiteral("Cannot read %1").arg(a[2]));
            const auto rec = releaseFromJson(f.readAll().toStdString());
            if (!rec) return fail(QStringLiteral("Not a PixelTrunk release record."));
            const auto c = verifyRelease(*rec, wpath(a[3]));
            if (json) {
                QJsonObject o;
                auto arr = [](const std::vector<std::string>& v) { QJsonArray x; for (const auto& s : v) x.append(QString::fromStdString(s)); return x; };
                o.insert(QStringLiteral("matching"), c.matching);
                o.insert(QStringLiteral("missing"), arr(c.missing));
                o.insert(QStringLiteral("changed"), arr(c.changed));
                o.insert(QStringLiteral("extra"), arr(c.extra));
                o.insert(QStringLiteral("exact"), c.exact());
                out(QString::fromUtf8(QJsonDocument(o).toJson()));
            } else {
                for (const auto& m : c.missing) out(QStringLiteral("MISSING  %1").arg(QString::fromStdString(m)));
                for (const auto& m : c.changed) out(QStringLiteral("CHANGED  %1").arg(QString::fromStdString(m)));
                out(QStringLiteral("%1 matching, %2 missing, %3 changed, %4 extra.").arg(c.matching).arg(c.missing.size()).arg(c.changed.size()).arg(c.extra.size()));
            }
            return c.exact() ? 0 : 1;
        }
    }

    if (cmd == QStringLiteral("godot-usage") && a.size() >= 2) {
        const auto m = buildGodotUsageMap(wpath(a[1]));
        QJsonObject o;
        for (const auto& [res, refs] : m.by_res_path) {
            QJsonArray arr;
            for (const auto& r : refs) arr.append(QStringLiteral("%1:%2").arg(QString::fromStdWString(r.file)).arg(r.line));
            o.insert(QString::fromStdString(res), arr);
            if (!json) out(QStringLiteral("%1  (%2 reference(s))").arg(QString::fromStdString(res)).arg(refs.size()));
        }
        if (json) out(QString::fromUtf8(QJsonDocument(o).toJson()));
        else out(QStringLiteral("%1 file(s) scanned, %2 script(s) load paths at runtime.").arg(m.files_scanned).arg(m.dynamic_loaders.size()));
        return 0;
    }

    usage();
    return 2;
}
