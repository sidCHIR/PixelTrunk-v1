// Tests for 2.2: per-asset credits and licence files (B1), sprite-sheet scrubbing (N1), palette search (N7),
// export profiles (N9), pausable indexing (N14), export preview (H4), browsing and downloading from online drives,
// and the Unity / Unreal animation exports.
#include "test_paths.hpp"
#include "core/asset_index.hpp"
#include "core/asset_tools.hpp"
#include "core/credits.hpp"
#include "core/directory_scanner.hpp"
#include "core/export_profiles.hpp"
#include "core/header_probe_service.hpp"
#include "core/library_ops.hpp"
#include "core/metadata_repository.hpp"
#include "core/online_drive.hpp"
#include "core/search_query.hpp"
#include "core/thumbnail_pipeline.hpp"
#include "platform/windows_platform.hpp"
#include "ui/feature_dialogs.hpp"
#include "ui/quick_look.hpp"

#include <QApplication>
#include <QDateTime>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkProxy>
#include <QTemporaryDir>
#include <QUrlQuery>
#include <QtTest>

#include <filesystem>
#include <fstream>

#include "mock_http.hpp"

using namespace iao;
namespace fs = std::filesystem;

namespace {

std::wstring base(const QTemporaryDir& tmp) { return platform::normalizeSeparators(tmp.path().toStdWString()); }

void writeBytes(const std::wstring& path, const QByteArray& b) {
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream f(fs::path(path), std::ios::binary);
    f.write(b.constData(), b.size());
}
QByteArray readBytes(const std::wstring& path) {
    QFile f(QString::fromStdWString(path));
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}
void savePng(const std::wstring& path, const QImage& img) {
    fs::create_directories(fs::path(path).parent_path());
    QVERIFY(img.save(QString::fromStdWString(path), "PNG"));
}
QImage palette(int w, int h, int colours) {
    QImage img(w, h, QImage::Format_ARGB32);
    img.fill(Qt::transparent);  // transparent pixels never count
    for (int i = 0; i < colours; ++i) img.setPixel(i % w, i / w, qRgba(10 + i * 3, 200 - i, (i * 37) % 256, 255));
    return img;
}

AssetEntry entry(const std::wstring& path, ScopeKind scope = ScopeKind::Workspace) {
    AssetEntry a;
    a.path = path;
    a.path_cf = platform::caseFold(path);
    a.name = fs::path(path).filename().wstring();
    a.name_utf8 = platform::wideToUtf8(a.name);
    a.name_folded_utf8 = platform::caseFoldUtf8(a.name_utf8);
    a.scope = scope;
    a.fmt = parseImageFormat(fs::path(path).extension().wstring().substr(1));
    return a;
}

DriveAppConfig mockConfig(DriveProvider p, const QByteArray& base_url) {
    DriveAppConfig c;
    c.provider = p;
    c.client_id = QStringLiteral("test-client");
    c.endpoints = defaultEndpoints(p);
    c.endpoints.token_url = QString::fromLatin1(base_url + "/token");
    c.endpoints.api_base = QString::fromLatin1(base_url);
    c.endpoints.content_base = QString::fromLatin1(base_url);
    return c;
}
DriveToken liveToken() {
    DriveToken t;
    t.access_token = QStringLiteral("tok");
    t.refresh_token = QStringLiteral("ref");
    t.expires_at = QDateTime::currentSecsSinceEpoch() + 3600;
    return t;
}
QByteArray json(const QJsonObject& o) { return QJsonDocument(o).toJson(QJsonDocument::Compact); }

}  // namespace

class TestV4 : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy); }

    // ------------------------------------------------------------------ B1
    void packLicenceFileAndAssetOverridesPersistAndFollowRenames() {
        QTemporaryDir tmp;
        MetadataRepository repo(base(tmp) + IAO_P(L"\\meta"));
        const std::string pid = "b1";
        QCOMPARE(repo.schemaVersion(pid), 5);
        SourcePackInfo pack;
        pack.root = base(tmp) + IAO_P(L"\\Pack");
        pack.pack_name = "Tiny Dungeon";
        pack.creator = "Kenney";
        pack.license = "CC0 1.0";
        pack.license_file = base(tmp) + IAO_P(L"\\Pack\\License.txt");
        QVERIFY(repo.upsertSourcePack(pid, pack));
        QCOMPARE(repo.getSourcePack(pid, pack.root)->license_file, pack.license_file);

        const std::wstring hero = base(tmp) + IAO_P(L"\\WS\\hero.png");
        AssetCreditOverride ov;
        ov.asset_path = hero;
        ov.creator = "Ana (commissioned)";
        ov.license = "Exclusive licence";
        QVERIFY(repo.setAssetCreditOverride(pid, ov));
        QCOMPARE(repo.getAssetCreditOverride(pid, hero)->creator, std::string("Ana (commissioned)"));

        MetadataPathUpdate u;
        u.kind = "file_rename";
        u.old_path = hero;
        u.new_path = base(tmp) + IAO_P(L"\\WS\\hero_main.png");
        QVERIFY(repo.applyPathUpdates(pid, {u}));
        QVERIFY(!repo.getAssetCreditOverride(pid, hero));
        QCOMPARE(repo.getAssetCreditOverride(pid, u.new_path)->license, std::string("Exclusive licence"));

        MetadataPathUpdate f;
        f.kind = "folder_rename";
        f.old_path = base(tmp) + IAO_P(L"\\WS");
        f.new_path = base(tmp) + IAO_P(L"\\Game");
        QVERIFY(repo.applyPathUpdates(pid, {f}));
        QVERIFY(repo.getAssetCreditOverride(pid, base(tmp) + IAO_P(L"\\Game\\hero_main.png")));

        AssetCreditOverride clear;
        clear.asset_path = base(tmp) + IAO_P(L"\\Game\\hero_main.png");
        QVERIFY(repo.setAssetCreditOverride(pid, clear));  // empty = back to the pack
        QVERIFY(repo.getAssetCreditOverrides(pid).empty());
    }

    void creditsUseOverridesFieldByField() {
        const std::wstring root = IAO_P(L"C:\\Packs\\Tiny");
        SourcePackInfo pack;
        pack.root = root;
        pack.pack_name = "Tiny Dungeon";
        pack.creator = "Kenney";
        pack.license = "CC0 1.0";
        AssetEntry a = entry(root + IAO_P(L"\\a.png"), ScopeKind::Source);
        AssetEntry b = entry(root + IAO_P(L"\\b.png"), ScopeKind::Source);
        AssetEntry c = entry(IAO_P(L"C:\\WS\\mine.png"));  // no origin at all
        CreditOverrideMap ov;
        ov[b.path_cf] = AssetCreditOverride{b.path, "", "CC BY 4.0", "Boss sprite by Lee (CC BY 4.0)", ""};
        ov[c.path_cf] = AssetCreditOverride{c.path, "Me", "Proprietary", "", ""};

        const auto ra = CreditsBuilder::resolve(a, {root}, {}, {pack}, ov);
        QCOMPARE(ra.creator, std::string("Kenney"));
        QVERIFY(!ra.from_override);
        const auto rb = CreditsBuilder::resolve(b, {root}, {}, {pack}, ov);
        QCOMPARE(rb.creator, std::string("Kenney"));  // inherited
        QCOMPARE(rb.license, std::string("CC BY 4.0"));
        QVERIFY(rb.from_override);
        QCOMPARE(CreditsBuilder::creditLineFor(b, {root}, {}, {pack}, ov), std::string("Boss sprite by Lee (CC BY 4.0)"));
        QCOMPARE(CreditsBuilder::creditLineFor(c, {root}, {}, {pack}, ov), std::string("mine.png by Me (Proprietary)"));
        QVERIFY(CreditsBuilder::creditLineFor(c, {root}, {}, {pack}, {}).empty());

        const auto rep = CreditsBuilder::build({&a, &b, &c}, {root}, {}, {pack}, CreditsFormat::Markdown, "Game", "2026-12-06", ov);
        QCOMPARE(rep.attributed_count, std::size_t(3));
        QVERIFY(rep.unknown_origin.empty());
        QVERIFY(rep.text.find("Boss sprite by Lee") != std::string::npos);
        QVERIFY(rep.text.find("CC0 1.0") != std::string::npos);
        QVERIFY(rep.text.find("Individual credits") != std::string::npos);
    }

    void licenceFileIsFound() {
        QTemporaryDir tmp;
        writeBytes(base(tmp) + IAO_P(L"\\Pack\\readme.txt"), "x");
        writeBytes(base(tmp) + IAO_P(L"\\Pack\\docs\\License.txt"), "CC0");
        QCOMPARE(QString::fromStdWString(ui::findLicenseFile(base(tmp) + IAO_P(L"\\Pack"))).toLower(),
                 QString::fromStdWString(base(tmp) + IAO_P(L"\\Pack\\docs\\License.txt")).toLower());
        writeBytes(base(tmp) + IAO_P(L"\\Pack\\LICENSE"), "MIT");
        QVERIFY(QString::fromStdWString(ui::findLicenseFile(base(tmp) + IAO_P(L"\\Pack"))).endsWith(IAO_QP(QStringLiteral("\\LICENSE"))));
        QVERIFY(ui::findLicenseFile(base(tmp) + IAO_P(L"\\Nope")).empty());
    }

    // ------------------------------------------------------------------ N7
    void paletteSizeIsMeasuredAndSearchable() {
        QCOMPARE(computePaletteSize(palette(8, 8, 16)), 16u);
        QCOMPARE(computePaletteSize(palette(32, 32, 300)), 255u);  // capped
        QImage opaque(4, 4, QImage::Format_RGB32);
        opaque.fill(Qt::red);
        QCOMPARE(computePaletteSize(opaque), 1u);
        const auto packed = computeDominantColorPacked(palette(8, 8, 16));
        QVERIFY(packed);
        QCOMPARE(paletteSizeOf(*packed), 16u);

        AssetEntry a = entry(IAO_P(L"C:\\WS\\a.png"));
        a.has_color = true;
        a.dominant_rgb = 0xD03030u | (16u << 24);
        AssetEntry many = entry(IAO_P(L"C:\\WS\\b.png"));
        many.has_color = true;
        many.dominant_rgb = 0xD03030u | (255u << 24);
        AssetEntry unknown = entry(IAO_P(L"C:\\WS\\c.png"));
        unknown.has_color = true;
        unknown.dominant_rgb = 0xD03030u;  // measured before 2.2
        const auto q = SearchQuery::parse("colors<=16");
        QVERIFY(q.matches(a, ""));
        QVERIFY(!q.matches(many, ""));
        QVERIFY(!q.matches(unknown, ""));
        QVERIFY(SearchQuery::parse("palette>32").matches(many, ""));
        QVERIFY(SearchQuery::parse("colours:16").matches(a, ""));
        QVERIFY(SearchQuery::parse("color:red").matches(a, ""));  // the palette byte never leaks into colour names
        QVERIFY(SearchQuery::parse("color:red").matches(many, ""));
    }

    // ------------------------------------------------------------------ N1
    void quickLookCanvasScrubsAndPlaysOnce() {
        ui::QuickLookCanvas c;
        std::vector<QImage> frames;
        for (int i = 0; i < 4; ++i) frames.push_back(palette(4, 4, i + 1));
        QImage solid(10, 6, QImage::Format_ARGB32);
        solid.fill(Qt::red);
        c.setFrames(frames, {});
        QSignalSpy spy(&c, &ui::QuickLookCanvas::frameChanged);
        c.setFrame(2);
        QCOMPARE(c.currentFrame(), 2);
        QCOMPARE(spy.last().at(0).toInt(), 2);
        c.setFrame(99);
        QCOMPARE(c.currentFrame(), 3);
        c.setFrame(0);
        c.setLoop(false);
        c.setFps(60);
        c.setPlaying(true);
        QTRY_VERIFY_WITH_TIMEOUT(!c.isPlaying(), 3000);  // stops at the end instead of wrapping
        QCOMPARE(c.currentFrame(), 3);
        QCOMPARE(ui::sliceSpriteSheet(solid.copy(0, 0, 10, 4), 4, 4, 1, 0).size(), std::size_t(2));  // 4 + 1 gap + 4
        QCOMPARE(ui::sliceSpriteSheet(solid, 4, 4, 0, 1).size(), std::size_t(2));                    // margin 1
    }

    // ------------------------------------------------------------------ H4
    void exportPlanShowsLayoutDependenciesRenamesAndMissing() {
        QTemporaryDir src, dst;
        writeBytes(base(src) + IAO_P(L"\\m\\crate.obj"), "mtllib crate.mtl\nv 0 0 0\n");
        writeBytes(base(src) + IAO_P(L"\\m\\crate.mtl"), "newmtl a\nmap_Kd wood.png\nmap_Bump gone.png\n");
        writeBytes(base(src) + IAO_P(L"\\m\\wood.png"), "PNG");
        writeBytes(base(src) + IAO_P(L"\\t\\tile.tga"), "TGA");
        writeBytes(base(dst) + IAO_P(L"\\models\\crate.obj"), "already there");
        ExportOptions o;
        o.destination = base(dst);
        o.convert_to_png = true;
        const auto plan = planExport({{base(src) + IAO_P(L"\\m\\crate.obj"), L"models"}, {base(src) + IAO_P(L"\\t\\tile.tga"), L"tiles"}}, o);
        QCOMPARE(int(plan.entries.size()), 4);
        auto find = [&](const std::wstring& leaf) -> const ExportPlanEntry* {
            for (const auto& e : plan.entries)
                if (fs::path(e.source).filename() == leaf) return &e;
            return nullptr;
        };
        QVERIFY(find(L"crate.obj")->renamed);
        QCOMPARE(QString::fromStdWString(find(L"crate.obj")->relative_target), IAO_QP(QStringLiteral("models\\crate (2).obj")));
        QVERIFY(find(L"crate.mtl")->dependency);
        QVERIFY(find(L"wood.png")->dependency);
        QVERIFY(find(L"tile.tga")->converts);
        QCOMPARE(QString::fromStdWString(find(L"tile.tga")->relative_target), IAO_QP(QStringLiteral("tiles\\tile.png")));
        QCOMPARE(int(plan.missing.size()), 1);
        QVERIFY(!fs::exists(fs::path(base(dst) + IAO_P(L"\\tiles"))));  // planning writes nothing
    }

    // ------------------------------------------------------------------ N9
    void exportProfilesRouteRenameAndHandleConflicts() {
        QTemporaryDir tmp;
        const std::wstring ws = base(tmp) + IAO_P(L"\\WS");
        savePng(ws + IAO_P(L"\\ui\\button.png"), palette(4, 4, 2));
        savePng(ws + IAO_P(L"\\ui\\panel.png"), palette(4, 4, 2));
        savePng(ws + IAO_P(L"\\chars\\hero.png"), palette(4, 4, 2));
        writeBytes(ws + IAO_P(L"\\sfx\\jump.wav"), "RIFF");
        std::vector<AssetEntry> owned = {entry(ws + IAO_P(L"\\ui\\button.png")), entry(ws + IAO_P(L"\\ui\\panel.png")), entry(ws + IAO_P(L"\\chars\\hero.png")),
                                         entry(ws + IAO_P(L"\\sfx\\jump.wav"))};
        std::vector<const AssetEntry*> assets;
        for (auto& a : owned) assets.push_back(&a);
        auto rel = [&](const AssetEntry& a) { return fs::path(a.path).parent_path().filename().wstring(); };

        ExportProfile prof;
        prof.name = "Build";
        prof.rules.push_back({"in:ui", base(tmp) + IAO_P(L"\\Game\\ui"), false, L"ico_{name}", ProfileConflict::KeepBoth});
        prof.rules.push_back({"ext:png", base(tmp) + IAO_P(L"\\Game\\art"), true, L"", ProfileConflict::Skip});
        auto dry = runExportProfile(prof, assets, rel, true);
        QCOMPARE(dry.written, std::size_t(3));
        QCOMPARE(dry.per_rule, (std::vector<int>{2, 1}));
        QCOMPARE(int(dry.unmatched.size()), 1);  // the wav
        QVERIFY(!fs::exists(fs::path(base(tmp) + IAO_P(L"\\Game"))));
        QVERIFY(QString::fromStdWString(dry.writes[0].target).endsWith(IAO_QP(QStringLiteral("\\Game\\ui\\ico_button.png"))));

        auto run = runExportProfile(prof, assets, rel, false);
        QCOMPARE(run.written, std::size_t(3));
        QVERIFY(fs::exists(fs::path(base(tmp) + IAO_P(L"\\Game\\ui\\ico_panel.png"))));
        QVERIFY(fs::exists(fs::path(base(tmp) + IAO_P(L"\\Game\\art\\chars\\hero.png"))));  // keep_folders

        auto again = runExportProfile(prof, assets, rel, false);
        QCOMPARE(again.skipped, std::size_t(1));  // art rule: skip
        QVERIFY(fs::exists(fs::path(base(tmp) + IAO_P(L"\\Game\\ui\\ico_button (2).png"))));  // ui rule: keep both

        prof.rules[0].on_conflict = ProfileConflict::Replace;
        savePng(ws + IAO_P(L"\\ui\\button.png"), palette(4, 4, 9));
        auto rep = runExportProfile(prof, assets, rel, false);
        QCOMPARE(rep.writes[0].status, ProfileWrite::Status::Replaced);
        QCOMPARE(readBytes(base(tmp) + IAO_P(L"\\Game\\ui\\ico_button.png")), readBytes(ws + IAO_P(L"\\ui\\button.png")));
        QVERIFY(!QString::fromStdString(rep.summary()).isEmpty());

        ExportProfileStore store(base(tmp) + IAO_P(L"\\profiles.json"));
        store.setProfiles("p1", {prof});
        QVERIFY(store.save());
        ExportProfileStore back(base(tmp) + IAO_P(L"\\profiles.json"));
        const auto list = back.profilesFor("p1");
        QCOMPARE(int(list.size()), 1);
        QCOMPARE(list[0].rules[0].rename_pattern, std::wstring(L"ico_{name}"));
        QCOMPARE(list[0].rules[0].on_conflict, ProfileConflict::Replace);
        QVERIFY(list[0].rules[1].keep_folders);
        QVERIFY(back.profilesFor("other").empty());
    }

    // ------------------------------------------------------------------ N14
    void indexingPausesAndResumes() {
        QTemporaryDir tmp;
        const std::wstring ws = base(tmp) + IAO_P(L"\\WS");
        for (int i = 0; i < 40; ++i) savePng(ws + IAO_P(L"\\f") + std::to_wstring(i) + L".png", palette(6, 6, 3));
        ProjectEntry pe;
        pe.id = "n14";
        pe.name = "N14";
        pe.workspace = ws;
        auto scan = DirectoryScanner::scanProjectRoots(pe);
        AssetIndex index;
        auto snap = index.rebuildFromScan(pe.id, pe.name, scan.folders, scan.assets, {}, {}, {}, {});
        HeaderProbeService svc(index, 2);
        QCOMPARE(svc.countMissing(*snap), std::size_t(40));
        svc.setPaused(true);
        QVERIFY(svc.isPaused());
        svc.probeMissing(*snap);
        QTest::qWait(300);
        QVERIFY(svc.pendingCount() >= 38);  // at most the files already in hand when pausing
        QVERIFY(!svc.isIdle());
        svc.setPaused(false);
        QTRY_VERIFY_WITH_TIMEOUT(svc.isIdle(), 10000);
        // Results land in the index just after the workers go idle; wait for them, don't race them.
        QTRY_COMPARE_WITH_TIMEOUT(svc.countMissing(*index.snapshot()), std::size_t(0), 10000);
        QCOMPARE(index.snapshot()->assets.front().width.load(), 6u);

        // A folder that disappears is reported as an unavailable root (the offline banner), not as empty.
        ProjectEntry gone = pe;
        gone.sources = {base(tmp) + IAO_P(L"\\UnpluggedDrive")};
        auto s2 = DirectoryScanner::scanProjectRoots(gone);
        bool offline = false;
        for (const auto& f : s2.folders) offline = offline || (f.is_root && !f.available);
        QVERIFY(offline);
    }

    // ------------------------------------------------------------------ engines
    void unitySheetSlicesAndClipsReferenceSprites() {
        SpriteSheetLayout L{96, 64, 32, 32, 0, 0};  // 3 x 2
        std::vector<SpriteClip> clips = {{"idle", 0, 3, 6.0, true}, {"jump", 3, 2, 12.0, false}};
        const std::string old_meta = "fileFormatVersion: 2\nguid: 0123456789abcdef0123456789ABCDEF\nTextureImporter:\n  spriteMode: 1\n";
        std::string err;
        auto ex = unitySpriteSheetExport("hero", L, clips, old_meta, 16, &err);
        QVERIFY2(ex, err.c_str());
        QCOMPARE(ex->guid, std::string("0123456789abcdef0123456789abcdef"));  // GUID kept
        QCOMPARE(unityMetaGuid(ex->meta), ex->guid);
        QVERIFY(ex->meta.find("spriteMode: 2") != std::string::npos);
        QVERIFY(ex->meta.find("filterMode: 0") != std::string::npos);
        QVERIFY(ex->meta.find("spritePixelsToUnits: 16") != std::string::npos);
        QVERIFY(ex->meta.find("name: hero_5") != std::string::npos);
        // Frame 0 is top-left in the image: Unity's rect starts at the bottom, so y = 64 - 0 - 32 = 32.
        const auto f0 = ex->meta.find("name: hero_0");
        QVERIFY(ex->meta.find("y: 32", f0) < ex->meta.find("name: hero_1"));
        QCOMPARE(int(ex->clips.size()), 2);
        QCOMPARE(ex->clips[0].first, std::string("idle.anim"));
        const std::string& idle = ex->clips[0].second;
        QVERIFY(idle.find("m_Name: idle") != std::string::npos);
        QVERIFY(idle.find("{fileID: 21300004, guid: 0123456789abcdef0123456789abcdef, type: 3}") != std::string::npos);  // frame 2
        QVERIFY(idle.find("m_SampleRate: 6") != std::string::npos);
        QVERIFY(idle.find("m_LoopTime: 1") != std::string::npos);
        QVERIFY(ex->clips[1].second.find("m_LoopTime: 0") != std::string::npos);
        QVERIFY(ex->clips[1].second.find("fileID: 21300008") != std::string::npos);  // frame 4
        // A fresh texture gets a valid 32-hex GUID; frames past the end are refused.
        auto fresh = unitySpriteSheetExport("x", L, clips, "", 100);
        QCOMPARE(int(fresh->guid.size()), 32);
        QVERIFY(!unitySpriteSheetExport("x", L, {{"bad", 4, 5, 8, true}}, "", 100, &err));
    }

    void unrealPaper2dSheetListsFramesByClip() {
        SpriteSheetLayout L{70, 34, 32, 32, 2, 1};  // margin 1, gap 2 -> 2 columns, 1 row
        std::string err;
        const std::string js = paper2dSpriteSheetJson("hero.png", L, {{"walk", 0, 2, 8, true}}, &err);
        QVERIFY2(!js.empty(), err.c_str());
        const QJsonObject o = QJsonDocument::fromJson(QByteArray::fromStdString(js)).object();
        QCOMPARE(o.value(QStringLiteral("meta")).toObject().value(QStringLiteral("image")).toString(), QStringLiteral("hero.png"));
        const QJsonObject frames = o.value(QStringLiteral("frames")).toObject();
        QCOMPARE(frames.size(), 2);
        const QJsonObject f1 = frames.value(QStringLiteral("walk_01")).toObject().value(QStringLiteral("frame")).toObject();
        QCOMPARE(f1.value(QStringLiteral("x")).toInt(), 35);  // 1 + 32 + 2
        QCOMPARE(f1.value(QStringLiteral("y")).toInt(), 1);
        QCOMPARE(f1.value(QStringLiteral("w")).toInt(), 32);
    }

    // ------------------------------------------------------------------ online drives: browse + download
    void dropboxListsAllPagesAndDownloadsFolders() {
        MockServer srv;
        srv.handler = [](const MockRequest& r, int* status, QByteArray*) -> QByteArray {
            const QJsonObject arg = QJsonDocument::fromJson(r.body).object();
            if (r.path == "/2/files/list_folder") {
                const QString path = arg.value(QStringLiteral("path")).toString();
                if (path.isEmpty())
                    return json({{"entries", QJsonArray{QJsonObject{{".tag", "folder"}, {"name", "Packs"}, {"path_display", "/Packs"}}}},
                                 {"has_more", true}, {"cursor", "c1"}});
                if (path == QLatin1String("/Packs"))
                    return json({{"entries", QJsonArray{QJsonObject{{".tag", "file"}, {"name", "a.png"}, {"path_display", "/Packs/a.png"}, {"size", 3}},
                                                        QJsonObject{{".tag", "file"}, {"name", "..\\evil:.png"}, {"path_display", "/Packs/evil"}, {"size", 4}},
                                                        QJsonObject{{".tag", "folder"}, {"name", "sub"}, {"path_display", "/Packs/sub"}}}},
                                 {"has_more", false}});
                if (path == QLatin1String("/Packs/sub"))
                    return json({{"entries", QJsonArray{QJsonObject{{".tag", "file"}, {"name", "b.wav"}, {"path_display", "/Packs/sub/b.wav"}, {"size", 5}}}},
                                 {"has_more", false}});
            }
            if (r.path == "/2/files/list_folder/continue")
                return json({{"entries", QJsonArray{QJsonObject{{".tag", "file"}, {"name", "Readme.txt"}, {"path_display", "/Readme.txt"}, {"size", 2}},
                                                    QJsonObject{{".tag", "deleted"}, {"name", "x"}}}},
                             {"has_more", false}});
            if (r.path == "/2/files/download") {
                const QString p = QJsonDocument::fromJson(r.headers.value("dropbox-api-arg")).object().value(QStringLiteral("path")).toString();
                if (p == QLatin1String("/Packs/a.png")) return "PNG";
                if (p == QLatin1String("/Packs/evil")) return "EVIL";
                if (p == QLatin1String("/Packs/sub/b.wav")) return "RIFFx";
                *status = 409;
                return "{\"error_summary\":\"path/not_found/\"}";
            }
            *status = 400;
            return "{}";
        };
        auto cfg = mockConfig(DriveProvider::Dropbox, srv.base());
        DriveToken t = liveToken();
        std::string err;
        auto root = listDriveFolder(cfg, t, QString(), &err);
        QVERIFY2(root, err.c_str());
        QCOMPARE(int(root->size()), 2);  // folder + file from page 2; "deleted" ignored
        QVERIFY((*root)[0].is_folder);   // folders first
        QCOMPARE((*root)[1].name, QStringLiteral("Readme.txt"));

        QTemporaryDir tmp;
        writeBytes(base(tmp) + IAO_P(L"\\In\\Packs\\a.png"), "OLD");  // never overwritten
        std::vector<std::wstring> written;
        std::uint64_t last = 0, total = 0;
        DriveProgress pr;
        pr.onProgress = [&](std::uint64_t d, std::uint64_t tt, const QString&) { last = d, total = tt; };
        QVERIFY2(downloadDriveEntries(cfg, t, {(*root)[0]}, base(tmp) + IAO_P(L"\\In"), pr, &written, &err), err.c_str());
        QCOMPARE(int(written.size()), 3);
        QCOMPARE(readBytes(base(tmp) + IAO_P(L"\\In\\Packs\\a.png")), QByteArray("OLD"));
        QCOMPARE(readBytes(base(tmp) + IAO_P(L"\\In\\Packs\\a (2).png")), QByteArray("PNG"));
        QCOMPARE(readBytes(base(tmp) + IAO_P(L"\\In\\Packs\\sub\\b.wav")), QByteArray("RIFFx"));
        for (const auto& w : written) QVERIFY2(platform::isSubpathOrEqual(w, base(tmp) + IAO_P(L"\\In\\Packs")), platform::wideToUtf8(w).c_str());
        QCOMPARE(total, std::uint64_t(12));
        QCOMPARE(last, std::uint64_t(12));

        DriveEntry missing{QStringLiteral("/nope"), QStringLiteral("nope.png"), false, 1, {}};
        QVERIFY(!downloadDriveFile(cfg, t, missing, base(tmp) + IAO_P(L"\\nope.png"), {}, &err));
        QVERIFY(QString::fromStdString(err).contains(QStringLiteral("not_found")));
        QVERIFY(!fs::exists(fs::path(base(tmp) + IAO_P(L"\\nope.png"))));
        QVERIFY(!fs::exists(fs::path(base(tmp) + IAO_P(L"\\nope.png.pt-download"))));
    }

    void googleListsSkipsDocsAndPages() {
        MockServer srv;
        srv.handler = [](const MockRequest& r, int* status, QByteArray*) -> QByteArray {
            const QUrlQuery q(QUrl(QString::fromLatin1("http://x" + r.path)));
            if (r.path.startsWith("/drive/v3/files?")) {
                if (!q.queryItemValue(QStringLiteral("q"), QUrl::FullyDecoded).contains(QStringLiteral("'root' in parents"))) {
                    *status = 400;
                    return "{}";
                }
                if (q.queryItemValue(QStringLiteral("pageToken")).isEmpty())
                    return json({{"files", QJsonArray{QJsonObject{{"id", "1"}, {"name", "Art"}, {"mimeType", "application/vnd.google-apps.folder"}},
                                                      QJsonObject{{"id", "2"}, {"name", "Notes"}, {"mimeType", "application/vnd.google-apps.document"}}}},
                                 {"nextPageToken", "p2"}});
                return json({{"files", QJsonArray{QJsonObject{{"id", "3"}, {"name", "hero.png"}, {"mimeType", "image/png"}, {"size", "4"}}}}});
            }
            if (r.path == "/drive/v3/files/3?alt=media") return "HERO";
            *status = 404;
            return "{}";
        };
        auto cfg = mockConfig(DriveProvider::GoogleDrive, srv.base());
        DriveToken t = liveToken();
        std::string err;
        auto list = listDriveFolder(cfg, t, QString(), &err);
        QVERIFY2(list, err.c_str());
        QCOMPARE(int(list->size()), 2);  // the Google Doc is left out
        QCOMPARE((*list)[1].size, std::uint64_t(4));
        QTemporaryDir tmp;
        QVERIFY2(downloadDriveFile(cfg, t, (*list)[1], base(tmp) + IAO_P(L"\\hero.png"), {}, &err), err.c_str());
        QCOMPARE(readBytes(base(tmp) + IAO_P(L"\\hero.png")), QByteArray("HERO"));
    }

    void oneDriveFollowsNextLinkAndDownloadRedirect() {
        MockServer srv;
        const QByteArray b = srv.base();
        srv.handler = [b](const MockRequest& r, int* status, QByteArray* extra) -> QByteArray {
            if (r.path.startsWith("/me/drive/root/children"))
                return json({{"value", QJsonArray{QJsonObject{{"id", "A"}, {"name", "a.png"}, {"size", 3}, {"file", QJsonObject{}}}}},
                             {"@odata.nextLink", QString::fromLatin1(b + "/page2")}});
            if (r.path == "/page2")
                return json({{"value", QJsonArray{QJsonObject{{"id", "F"}, {"name", "Folder"}, {"folder", QJsonObject{{"childCount", 0}}}},
                                                  QJsonObject{{"id", "N"}, {"name", "Notebook"}, {"package", QJsonObject{}}}}}});
            if (r.path == "/me/drive/items/A/content") {
                *status = 302;
                *extra = "Location: " + b + "/blob/A\r\n";
                return {};
            }
            if (r.path == "/blob/A") {
                if (r.headers.contains("authorization")) {  // a pre-signed URL must not get our token
                    *status = 400;
                    return "leaked";
                }
                return "AAA";
            }
            *status = 404;
            return "{}";
        };
        auto cfg = mockConfig(DriveProvider::OneDrive, srv.base());
        DriveToken t = liveToken();
        std::string err;
        auto list = listDriveFolder(cfg, t, QString(), &err);
        QVERIFY2(list, err.c_str());
        QCOMPARE(int(list->size()), 2);
        QVERIFY((*list)[0].is_folder);
        QTemporaryDir tmp;
        const bool ok = downloadDriveFile(cfg, t, (*list)[1], base(tmp) + IAO_P(L"\\a.png"), {}, &err);
        QVERIFY2(ok, err.c_str());
        QCOMPARE(readBytes(base(tmp) + IAO_P(L"\\a.png")), QByteArray("AAA"));
    }

    void downloadCanBeCancelled() {
        MockServer srv;
        srv.handler = [](const MockRequest&, int*, QByteArray*) -> QByteArray { return QByteArray(200000, 'z'); };
        auto cfg = mockConfig(DriveProvider::GoogleDrive, srv.base());
        DriveToken t = liveToken();
        std::atomic<bool> cancel{true};
        DriveProgress pr;
        pr.cancel = &cancel;
        QTemporaryDir tmp;
        std::string err;
        QVERIFY(!downloadDriveEntries(cfg, t, {DriveEntry{QStringLiteral("9"), QStringLiteral("big.bin"), false, 200000, {}}}, base(tmp), pr, nullptr, &err));
        QVERIFY(!fs::exists(fs::path(base(tmp) + IAO_P(L"\\big.bin"))));
    }
};

QTEST_MAIN(TestV4)
#include "test_v4.moc"
