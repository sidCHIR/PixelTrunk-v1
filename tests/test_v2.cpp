// Tests for the v2.0 features: rename patterns, engine links (Godot / Unity / Unreal),
// 3D models (GLB / FBX / OBJ), cloud folders + project backup, and the new preferences.
#include "test_paths.hpp"
#include "core/asset_tools.hpp"
#include "core/audio.hpp"
#include "core/font_preview.hpp"
#include "core/library_ops.hpp"
#include "core/release_tools.hpp"
#include "core/zip_pack.hpp"
#include "core/directory_scanner.hpp"
#include "core/metadata_repository.hpp"
#include "core/engine_link.hpp"
#include "core/filesystem_engine.hpp"
#include "core/model_loader.hpp"
#include "core/model_render.hpp"
#include "core/preferences_store.hpp"
#include "core/project_backup.hpp"
#include "core/rename_pattern.hpp"
#include "core/search_query.hpp"
#include "core/thumbnail_pipeline.hpp"
#include "platform/cloud_folders.hpp"
#include "platform/windows_platform.hpp"
#include "ui/main_window.hpp"
#include "ui/quick_look.hpp"
#include "ui/selection_bar.hpp"
#include "ui/theme.hpp"

#include <QApplication>
#include <QBuffer>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>
#include <filesystem>
#include <fstream>

#include "model_fixtures.inc"
#include "font_fixture.inc"
#include "miniz.h"

using namespace iao;
using namespace iao::ui;
namespace fs = std::filesystem;

namespace {

std::wstring base(const QTemporaryDir& tmp) { return platform::normalizeSeparators(tmp.path().toStdWString()); }

void writeBytes(const std::wstring& path, const void* data, std::size_t n) {
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream f(fs::path(path), std::ios::binary);
    f.write(static_cast<const char*>(data), static_cast<std::streamsize>(n));
}

void writeText(const std::wstring& path, const std::string& text) { writeBytes(path, text.data(), text.size()); }

const char* kObjPyramid =
    "# square pyramid\n"
    "v 0 0 0\nv 1 0 0\nv 1 0 1\nv 0 0 1\nv 0.5 1 0.5\n"
    "f 1 2 3 4\nf 1 2 5\nf 2 3 5\nf 3 4 5\nf 4 1 5\n";

int opaquePixels(const QImage& img) {
    int n = 0;
    for (int y = 0; y < img.height(); ++y)
        for (int x = 0; x < img.width(); ++x)
            if (qAlpha(img.pixel(x, y)) > 0) ++n;
    return n;
}

}  // namespace

class TestV2 : public QObject {
    Q_OBJECT

private slots:
    // ---------------------------------------------------------------- rename patterns
    void renamePatternTokens() {
        RenamePatternOptions o;
        o.pattern = L"enemy_{name}_{n:02}";
        RenameTokenValues v;
        v.stem = L"slime";
        v.index = 3;
        QCOMPARE(QString::fromStdWString(*expandRenamePattern(o, v)), QStringLiteral("enemy_slime_03"));

        o.pattern = L"{folder}-{w}x{h}-{n}";
        v.folder = L"tiles";
        v.width = 32;
        v.height = 16;
        QCOMPARE(QString::fromStdWString(*expandRenamePattern(o, v)), QStringLiteral("tiles-32x16-3"));

        o.pattern = L"{date}";
        v.mtime_100ns = 133000000000000000LL;  // 2022-06-16
        QCOMPARE(QString::fromStdWString(*expandRenamePattern(o, v)).left(4), QStringLiteral("2022"));

        // v1 prefix form: no braces -> prefix_{n:03}
        o.pattern = L"Dungeon_Enemy";
        v.index = 1;
        QCOMPARE(QString::fromStdWString(*expandRenamePattern(o, v)), QStringLiteral("Dungeon_Enemy_001"));

        // start number
        o.pattern = L"{n:03}";
        o.start = 10;
        v.index = 1;
        QCOMPARE(QString::fromStdWString(*expandRenamePattern(o, v)), QStringLiteral("010"));
    }

    void renamePatternFindReplaceAndCase() {
        RenamePatternOptions o;
        o.pattern = L"{name}";
        o.find = L"OLD";
        o.replace = L"new";
        RenameTokenValues v;
        v.stem = L"Hero_old_Walk";
        QCOMPARE(QString::fromStdWString(*expandRenamePattern(o, v)), QStringLiteral("Hero_new_Walk"));
        o.find_case_sensitive = true;
        QCOMPARE(QString::fromStdWString(*expandRenamePattern(o, v)), QStringLiteral("Hero_old_Walk"));
        o.find.clear();
        o.letter_case = RenameCase::Snake;
        v.stem = L"heroWalk Cycle";
        QCOMPARE(QString::fromStdWString(*expandRenamePattern(o, v)), QStringLiteral("hero_walk_cycle"));
        o.letter_case = RenameCase::Kebab;
        QCOMPARE(QString::fromStdWString(*expandRenamePattern(o, v)), QStringLiteral("hero-walk-cycle"));
        o.letter_case = RenameCase::Upper;
        QCOMPARE(QString::fromStdWString(*expandRenamePattern(o, v)), QStringLiteral("HEROWALK CYCLE"));
    }

    void renamePatternErrors() {
        RenamePatternOptions o;
        RenameTokenValues v;
        v.stem = L"a";
        std::string err;
        o.pattern = L"{nope}";
        QVERIFY(!expandRenamePattern(o, v, &err));
        QVERIFY(err.find("Unknown token") != std::string::npos);
        o.pattern = L"{name";
        QVERIFY(!expandRenamePattern(o, v, &err));
        o.pattern = L"{n:abc}";
        QVERIFY(!expandRenamePattern(o, v, &err));
        o.pattern = L"x}";
        QVERIFY(!expandRenamePattern(o, v, &err));
    }

    void batchRenamePatternPlanAndCollisions() {
        QTemporaryDir tmp;
        const std::wstring ws = base(tmp) + IAO_P(L"\\ws");
        fs::create_directories(ws);
        for (const wchar_t* n : {L"a.png", L"b.png", L"c.png", L"taken_01.png"}) writeText(ws + IAO_P(L"\\") + n, "x");
        ProjectRootsContext ctx;
        ctx.project_id = "p";
        ctx.workspace_root = platform::canonicalPath(ws, true).value();
        const std::vector<std::wstring> paths = {ctx.workspace_root + IAO_P(L"\\a.png"), ctx.workspace_root + IAO_P(L"\\b.png"), ctx.workspace_root + IAO_P(L"\\c.png")};
        RenamePatternOptions o;
        o.pattern = L"hero_{name}_{n:02}";
        auto plan = FilesystemEngine::buildAndValidateBatchRenamePattern(paths, o, ctx);
        QVERIFY2(plan.valid, plan.error_message.c_str());
        QCOMPARE(plan.plan.size(), std::size_t(3));
        QVERIFY(plan.plan[1].second.ends_with(L"hero_b_02.png"));
        // A target that already exists on disk is flagged before anything changes.
        o.pattern = L"taken_{n:02}";
        plan = FilesystemEngine::buildAndValidateBatchRenamePattern(paths, o, ctx);
        QVERIFY(!plan.valid);
        QVERIFY(plan.error_message.find("already exists") != std::string::npos);
        // Two files mapping to the same name are rejected.
        o.pattern = L"same";
        o.letter_case = RenameCase::Keep;
        o.pattern = L"{folder}";
        plan = FilesystemEngine::buildAndValidateBatchRenamePattern(paths, o, ctx);
        QVERIFY(!plan.valid);
        // The v1 prefix API still produces prefix_001 …
        auto legacy = FilesystemEngine::buildAndValidateBatchRename(paths, L"sprite", ctx);
        QVERIFY(legacy.valid);
        QVERIFY(legacy.plan[0].second.ends_with(L"sprite_001.png"));
    }

    // ---------------------------------------------------------------- engines
    void detectsGodotUnityUnreal() {
        QTemporaryDir tmp;
        const std::wstring b = base(tmp);
        writeText(b + IAO_P(L"\\godot\\project.godot"),
                  "config_version=5\n[application]\nconfig/name=\"Slime Quest\"\nconfig/features=PackedStringArray(\"4.3\", \"Forward Plus\")\n");
        fs::create_directories(b + IAO_P(L"\\godot\\scenes\\deep"));
        writeText(b + IAO_P(L"\\unity\\ProjectSettings\\ProjectVersion.txt"), "m_EditorVersion: 6000.0.23f1\n");
        writeText(b + IAO_P(L"\\unity\\ProjectSettings\\ProjectSettings.asset"), "PlayerSettings:\n  productName: Neon Drift\n");
        fs::create_directories(b + IAO_P(L"\\unity\\Assets"));
        writeText(b + IAO_P(L"\\unreal\\Tiny.uproject"), "{\"FileVersion\": 3, \"EngineAssociation\": \"5.4\"}");

        auto g = detectEngineProject(b + IAO_P(L"\\godot\\scenes\\deep"));  // found by walking up
        QVERIFY(g.has_value());
        QCOMPARE(int(g->kind), int(EngineKind::Godot));
        QCOMPARE(QString::fromStdString(g->name), QStringLiteral("Slime Quest"));
        QCOMPARE(QString::fromStdString(g->engine_version), QStringLiteral("4.3"));

        auto u = detectEngineProject(b + IAO_P(L"\\unity"));
        QVERIFY(u.has_value());
        QCOMPARE(int(u->kind), int(EngineKind::Unity));
        QCOMPARE(QString::fromStdString(u->name), QStringLiteral("Neon Drift"));
        QCOMPARE(QString::fromStdString(u->engine_version), QStringLiteral("6000.0.23f1"));

        auto ue = detectEngineProject(b + IAO_P(L"\\unreal"));
        QVERIFY(ue.has_value());
        QCOMPARE(int(ue->kind), int(EngineKind::Unreal));
        QCOMPARE(QString::fromStdString(ue->name), QStringLiteral("Tiny"));
        QCOMPARE(QString::fromStdString(ue->engine_version), QStringLiteral("5.4"));

        fs::create_directories(b + IAO_P(L"\\plain"));
        QVERIFY(!detectEngineProject(b + IAO_P(L"\\plain")).has_value());
    }

    void engineReferencePaths() {
        EngineLink l;
        l.project_root = IAO_P(L"D:\\games\\sq");
        l.kind = EngineKind::Godot;
        QCOMPARE(QString::fromStdString(engineReferencePath(l, IAO_P(L"D:\\games\\sq\\assets\\hero.png"))), QStringLiteral("res://assets/hero.png"));
        l.kind = EngineKind::Unity;
        QCOMPARE(QString::fromStdString(engineReferencePath(l, IAO_P(L"D:\\games\\sq\\Assets\\PixelTrunk\\hero.png"))),
                 QStringLiteral("Assets/PixelTrunk/hero.png"));
        l.kind = EngineKind::Unreal;
        QCOMPARE(QString::fromStdString(engineReferencePath(l, IAO_P(L"D:\\games\\sq\\Content\\PixelTrunk\\chars\\hero idle.v2.png"))),
                 QStringLiteral("/Game/PixelTrunk/chars/hero_idle_v2"));
        QVERIFY(engineSupportsExtension(EngineKind::Godot, L".glb"));
        QVERIFY(!engineSupportsExtension(EngineKind::Unity, L".glb"));  // needs the glTFast package
        QVERIFY(engineSupportsExtension(EngineKind::Unreal, L".fbx"));
        QVERIFY(!engineSupportsExtension(EngineKind::Unreal, L".webp"));
    }

    void sendToEngineCopiesAndRespectsPolicies() {
        QTemporaryDir tmp;
        const std::wstring b = base(tmp);
        writeText(b + IAO_P(L"\\godot\\project.godot"), "config/name=\"G\"\n");
        writeText(b + IAO_P(L"\\ws\\chars\\hero.png"), "v1");
        writeText(b + IAO_P(L"\\ws\\notes.psd"), "psd");
        auto link = detectEngineProject(b + IAO_P(L"\\godot"));
        QVERIFY(link.has_value());
        std::vector<EngineSendItem> items = {{b + IAO_P(L"\\ws\\chars\\hero.png"), L"chars"}, {b + IAO_P(L"\\ws\\notes.psd"), L""}};

        auto r = sendToEngine(*link, items);
        QVERIFY2(r.outcome.ok, r.outcome.message.c_str());
        QCOMPARE(r.written.size(), std::size_t(1));
        QCOMPARE(r.unsupported.size(), std::size_t(1));  // Godot can't import .psd
        QVERIFY(fs::exists(b + IAO_P(L"\\godot\\assets\\chars\\hero.png")));
        QCOMPARE(QString::fromStdString(r.references[0]), QStringLiteral("res://assets/chars/hero.png"));

        // Replace: updated file overwrites in place (engine references stay valid)
        writeText(b + IAO_P(L"\\ws\\chars\\hero.png"), "v2-longer");
        r = sendToEngine(*link, {items[0]});
        QCOMPARE(fs::file_size(b + IAO_P(L"\\godot\\assets\\chars\\hero.png")), std::uintmax_t(9));
        // Keep both
        link->collision = EngineCollision::KeepBoth;
        r = sendToEngine(*link, {items[0]});
        QVERIFY(fs::exists(b + IAO_P(L"\\godot\\assets\\chars\\hero (2).png")));
        // Skip
        link->collision = EngineCollision::Skip;
        r = sendToEngine(*link, {items[0]});
        QCOMPARE(r.written.size(), std::size_t(0));
        QCOMPARE(r.outcome.skipped.size(), std::size_t(1));
        // Flat layout
        link->collision = EngineCollision::Replace;
        link->layout = EngineFolderLayout::Flat;
        r = sendToEngine(*link, {items[0]});
        QVERIFY(fs::exists(b + IAO_P(L"\\godot\\assets\\hero.png")));
        // Missing engine folder gives a clear message, no crash
        link->project_root = b + IAO_P(L"\\gone");
        r = sendToEngine(*link, {items[0]});
        QVERIFY(!r.outcome.ok);
        QVERIFY(r.outcome.message.find("missing") != std::string::npos);
    }

    void engineLinkStorePersists() {
        QTemporaryDir tmp;
        const std::wstring file = base(tmp) + IAO_P(L"\\engine_links.json");
        {
            EngineLinkStore st(file);
            EngineLink a;
            a.kind = EngineKind::Godot;
            a.project_root = IAO_P(L"C:\\g");
            a.name = "G";
            EngineLink c;
            c.kind = EngineKind::Unreal;
            c.project_root = IAO_P(L"C:\\u");
            c.name = "U";
            c.layout = EngineFolderLayout::Flat;
            c.collision = EngineCollision::Skip;
            QVERIFY(st.addOrUpdate("p1", a));
            QVERIFY(st.addOrUpdate("p1", c));
            c.is_default = true;
            QVERIFY(st.addOrUpdate("p1", c));  // update, not duplicate
        }
        EngineLinkStore st(file);
        const auto links = st.linksFor("p1");
        QCOMPARE(links.size(), std::size_t(2));
        QCOMPARE(QString::fromStdString(st.defaultFor("p1")->name), QStringLiteral("U"));
        QCOMPARE(int(links[1].layout), int(EngineFolderLayout::Flat));
        QCOMPARE(int(links[1].collision), int(EngineCollision::Skip));
        QVERIFY(st.remove("p1", IAO_P(L"c:\\U")));  // case-insensitive
        QCOMPARE(st.linksFor("p1").size(), std::size_t(1));
        QVERIFY(st.defaultFor("p1")->is_default);
        QVERIFY(st.linksFor("other").empty());
    }

    // ---------------------------------------------------------------- 3D models
    void loadsGlbFbxObj() {
        QTemporaryDir tmp;
        const std::wstring b = base(tmp);
        writeBytes(b + IAO_P(L"\\m\\box.glb"), box_glb, box_glb_len);
        writeBytes(b + IAO_P(L"\\m\\cube.fbx"), cube_fbx, cube_fbx_len);
        writeText(b + IAO_P(L"\\m\\pyramid.obj"), kObjPyramid);

        ModelInfo gi;
        ModelGeometry gg;
        std::string err;
        QVERIFY2(loadModel(b + IAO_P(L"\\m\\box.glb"), &gi, &gg, &err), err.c_str());
        QCOMPARE(gi.triangles, 12u);
        QCOMPARE(gi.meshes, 1u);
        QVERIFY(gi.format.find("GLB") != std::string::npos);
        QCOMPARE(gg.indices.size(), std::size_t(36));
        QVERIFY(gi.size[0] > 0.5f);

        ModelInfo fi;
        ModelGeometry fg;
        QVERIFY2(loadModel(b + IAO_P(L"\\m\\cube.fbx"), &fi, &fg, &err), err.c_str());
        QCOMPARE(fi.triangles, 12u);
        QVERIFY(fi.format.find("FBX 7.5") != std::string::npos);
        QVERIFY(!fg.indices.empty());

        ModelInfo oi;
        ModelGeometry og;
        QVERIFY2(loadModel(b + IAO_P(L"\\m\\pyramid.obj"), &oi, &og, &err), err.c_str());
        QCOMPARE(oi.triangles, 6u);  // quad base -> 2 + 4 sides
        QCOMPARE(oi.format, std::string("Wavefront OBJ"));

        // Garbage is rejected without crashing
        writeText(b + IAO_P(L"\\m\\bad.glb"), "not a model");
        QVERIFY(!loadModel(b + IAO_P(L"\\m\\bad.glb"), &gi, &gg, &err));
        writeText(b + IAO_P(L"\\m\\bad.fbx"), std::string(200, '\0'));
        QVERIFY(!loadModel(b + IAO_P(L"\\m\\bad.fbx"), &fi, &fg, &err));
    }

    void rendersModelThumbnails() {
        QTemporaryDir tmp;
        const std::wstring b = base(tmp);
        writeBytes(b + IAO_P(L"\\box.glb"), box_glb, box_glb_len);
        QElapsedTimer t;
        t.start();
        const QImage img = renderModelThumbnail(b + IAO_P(L"\\box.glb"), 128);
        QVERIFY(!img.isNull());
        QCOMPARE(img.width(), 128);
        const int filled = opaquePixels(img);
        QVERIFY2(filled > 128 * 128 / 8, qPrintable(QStringLiteral("only %1 px drawn").arg(filled)));
        QVERIFY(filled < 128 * 128);  // background stays transparent
        QVERIFY(t.elapsed() < 2000);

        // Thumbnail pipeline routes models to the renderer and fingerprints them.
        ThumbnailRequest req;
        req.path = b + IAO_P(L"\\box.glb");
        req.bucket_px = 192;
        if (auto id = platform::queryFileIdentity(req.path)) {
            req.identity = *id;
            req.size_bytes = id->size_bytes;
        }
        auto item = ThumbnailPipeline::decodeThumbnailSafe(req);
        QVERIFY2(!item.decode_failed, item.error_text.c_str());
        QCOMPARE(int(item.fmt), int(ImageFormat::GLB));
        QVERIFY(item.has_dhash);
        QVERIFY(!item.image.isNull());

        // Quick Look plays a turntable
        const auto ql = decodeForQuickLook(b + IAO_P(L"\\box.glb"));
        QCOMPARE(ql.frames.size(), std::size_t(24));
        QVERIFY(ql.model_summary.contains(QStringLiteral("12 triangles")));
    }

    void scannerIndexesModelsAndSearchFilters() {
        QTemporaryDir tmp;
        const std::wstring ws = base(tmp) + IAO_P(L"\\ws");
        writeBytes(ws + IAO_P(L"\\models\\box.glb"), box_glb, box_glb_len);
        writeBytes(ws + IAO_P(L"\\models\\cube.fbx"), cube_fbx, cube_fbx_len);
        writeText(ws + IAO_P(L"\\models\\pyramid.obj"), kObjPyramid);
        QImage img(8, 8, QImage::Format_ARGB32);
        img.fill(Qt::red);
        fs::create_directories(ws + IAO_P(L"\\sprites"));
        QVERIFY(img.save(QString::fromStdWString(ws + IAO_P(L"\\sprites\\r.png"))));

        std::vector<ScannedFolderRaw> folders;
        std::vector<ScannedAssetRaw> assets;
        DirectoryScanner::scanRootTree(platform::canonicalPath(ws, true).value(), ScopeKind::Workspace, folders, assets, true, nullptr);
        int models = 0, images = 0;
        for (const auto& a : assets) (isModelFormat(a.fmt) ? models : images)++;
        QCOMPARE(models, 3);
        QCOMPARE(images, 1);
        QVERIFY(isSupportedImageExtension(L"hero.FBX"));
        QCOMPARE(int(parseImageFormat(L"gltf")), int(ImageFormat::GLTF));

        auto q = SearchQuery::parse("is:3d");
        AssetEntry m;
        m.fmt.store(ImageFormat::FBX);
        AssetEntry s;
        s.fmt.store(ImageFormat::PNG);
        QVERIFY(q.matches(m, ""));
        QVERIFY(!q.matches(s, ""));
        auto q2 = SearchQuery::parse("is:2d");
        QVERIFY(!q2.matches(m, ""));
        QVERIFY(q2.matches(s, ""));
    }


    // ---------------------------------------------------------------- Wave 1: notes, tags, recent
    void notesTagsAndRecentPersist() {
        QTemporaryDir tmp;
        MetadataRepository repo(base(tmp) + IAO_P(L"\\meta"));
        const std::string pid = "p1";
        QCOMPARE(repo.schemaVersion(pid), MetadataRepository::kCurrentSchemaVersion);
        const std::wstring a = IAO_P(L"C:\\ws\\hero.png"), b = IAO_P(L"C:\\ws\\slime.png");
        QVERIFY(repo.setNote(pid, a, "Outline disappears on SNOW"));
        auto meta = repo.getProjectAssetMetadataMap(pid);
        QCOMPARE(QString::fromStdString(meta[platform::caseFold(a)].note), QStringLiteral("Outline disappears on SNOW"));
        QVERIFY(repo.setNote(pid, a, "  "));  // empty note deletes
        meta = repo.getProjectAssetMetadataMap(pid);
        QVERIFY(meta[platform::caseFold(a)].note.empty());

        // Notes are searchable
        AssetEntry e;
        e.name_folded_utf8 = "hero.png";
        e.note_folded = "outline disappears on snow";
        QVERIFY(SearchQuery::parse("snow").matches(e));
        QVERIFY(!SearchQuery::parse("desert").matches(e));

        // Tag rename + merge; saved search follows
        QVERIFY(repo.addTagBulk(pid, {a, b}, "sound-fx"));
        QVERIFY(repo.addTag(pid, a, "sfx"));
        SavedSearchItem ss;
        ss.name = "fx";
        ss.query = "#sound-fx boom";
        ss.tag = "sound-fx";
        QVERIFY(repo.saveSearch(pid, ss).has_value());
        QCOMPARE(repo.renameOrMergeTag(pid, "sound-fx", "sfx"), 2);
        const auto usage = repo.listTagUsage(pid);
        QCOMPARE(usage.size(), std::size_t(1));
        QCOMPARE(QString::fromStdString(usage[0].name), QStringLiteral("sfx"));
        QCOMPARE(usage[0].count, 2);
        const auto searches = repo.listSavedSearches(pid);
        QCOMPARE(QString::fromStdString(searches[0].tag), QStringLiteral("sfx"));
        QVERIFY(QString::fromStdString(searches[0].query).contains(QStringLiteral("#sfx")));
        QCOMPARE(repo.renameOrMergeTag(pid, "sfx", "Audio"), 2);  // plain rename, normalised to lower case

        // Recently used, newest first, deduplicated per kind
        QVERIFY(repo.recordRecent(pid, RecentKind::Viewed, {a}));
        QTest::qWait(1100);  // ISO timestamps have one-second resolution
        QVERIFY(repo.recordRecent(pid, RecentKind::Viewed, {b}));
        QVERIFY(repo.recordRecent(pid, RecentKind::Exported, {a}));
        auto viewed = repo.listRecent(pid, RecentKind::Viewed);
        QCOMPARE(viewed.size(), std::size_t(2));
        QVERIFY(viewed[0].path.ends_with(L"slime.png"));
        QCOMPARE(repo.listRecent(pid, RecentKind::Exported).size(), std::size_t(1));
        QCOMPARE(repo.listRecent(pid, RecentKind::Imported).size(), std::size_t(0));
        // Notes and recents follow a rename
        QVERIFY(repo.setNote(pid, b, "keep"));
        MetadataPathUpdate up;
        up.kind = "file_rename";
        up.old_path = b;
        up.new_path = IAO_P(L"C:\\ws\\slime_blue.png");
        QVERIFY(repo.applyPathUpdates(pid, {up}));
        meta = repo.getProjectAssetMetadataMap(pid);
        QCOMPARE(QString::fromStdString(meta[platform::caseFold(std::wstring(IAO_P(L"C:\\ws\\slime_blue.png")))].note), QStringLiteral("keep"));
    }

    // ---------------------------------------------------------------- Wave 1: atlas, SpriteFrames, nine-slice, validation
    void atlasIsDeterministicAndNonOverlapping() {
        std::vector<AtlasInput> in;
        for (int i = 0; i < 9; ++i) {
            QImage img(8 + i * 3, 10 + (i % 3) * 7, QImage::Format_ARGB32);
            img.fill(QColor(20 * i, 200, 255 - 20 * i));
            in.push_back({"sprite_" + std::to_string(i), img});
        }
        AtlasOptions o;
        auto a1 = packAtlas(in, o);
        std::reverse(in.begin(), in.end());  // input order must not matter
        auto a2 = packAtlas(in, o);
        QVERIFY(a1.ok && a2.ok);
        QCOMPARE(a1.image, a2.image);
        QCOMPARE(atlasToJson(a1, "atlas.png"), atlasToJson(a2, "atlas.png"));
        QVERIFY((a1.image.width() & (a1.image.width() - 1)) == 0);
        for (std::size_t i = 0; i < a1.rects.size(); ++i) {
            const QRect ri(a1.rects[i].x, a1.rects[i].y, a1.rects[i].w, a1.rects[i].h);
            QVERIFY(QRect(0, 0, a1.image.width(), a1.image.height()).contains(ri));
            for (std::size_t j = i + 1; j < a1.rects.size(); ++j) {
                const QRect rj(a1.rects[j].x, a1.rects[j].y, a1.rects[j].w, a1.rects[j].h);
                QVERIFY(!ri.adjusted(-1, -1, 1, 1).intersects(rj));
            }
        }
        const auto doc = QJsonDocument::fromJson(QByteArray::fromStdString(atlasToJson(a1, "atlas.png")));
        QCOMPARE(doc.object().value(QStringLiteral("frames")).toObject().size(), 9);
        // Too small a limit gives an error, not a crash
        o.max_size = 16;
        QVERIFY(!packAtlas(in, o).ok);
        // Trim
        QImage pad(16, 16, QImage::Format_ARGB32);
        pad.fill(Qt::transparent);
        pad.setPixel(5, 6, qRgba(255, 0, 0, 255));
        pad.setPixel(8, 9, qRgba(255, 0, 0, 255));
        AtlasOptions t;
        t.trim = true;
        auto ta = packAtlas({{"dot", pad}}, t);
        QCOMPARE(ta.rects[0].w, 4);
        QCOMPARE(ta.rects[0].offset_x, 5);
        QCOMPARE(ta.rects[0].source_w, 16);
    }

    void godotSpriteFramesResource() {
        SpriteSheetLayout L{128, 64, 32, 32, 0, 0};
        QCOMPARE(L.columns(), 4);
        QCOMPARE(L.rows(), 2);
        std::string err;
        const std::string tres = godotSpriteFramesTres("res://assets/hero.png", L, {{"idle", 0, 4, 8, true}, {"run", 4, 4, 12, true}}, &err);
        QVERIFY2(!tres.empty(), err.c_str());
        QVERIFY(tres.rfind("[gd_resource type=\"SpriteFrames\" load_steps=10 format=3]", 0) == 0);
        QVERIFY(tres.find("path=\"res://assets/hero.png\"") != std::string::npos);
        QVERIFY(tres.find("region = Rect2(96, 32, 32, 32)") != std::string::npos);  // frame 7
        QVERIFY(tres.find("\"name\": &\"run\"") != std::string::npos);
        QVERIFY(tres.find("\"speed\": 12.0") != std::string::npos);
        QVERIFY(godotSpriteFramesTres("res://x.png", L, {{"bad", 6, 4, 8, true}}, &err).empty());
        // spacing + margin
        SpriteSheetLayout M{70, 36, 16, 16, 2, 1};
        QCOMPARE(M.columns(), 3);
        QCOMPARE(M.rows(), 2);
    }

    void nineSliceKeepsCorners() {
        QImage src(9, 9, QImage::Format_ARGB32);
        src.fill(qRgba(0, 0, 255, 255));
        for (int y = 0; y < 3; ++y)
            for (int x = 0; x < 3; ++x) src.setPixel(x, y, qRgba(255, 0, 0, 255));  // red top-left corner
        const QImage out = renderNineSlice(src, {3, 3, 3, 3}, 40, 20);
        QCOMPARE(out.size(), QSize(40, 20));
        QCOMPARE(QColor(out.pixel(2, 2)), QColor(255, 0, 0));    // corner unchanged
        QCOMPARE(QColor(out.pixel(5, 2)), QColor(0, 0, 255));    // corner did not stretch
        QVERIFY(godotNinePatchSnippet("res://ui/panel.png", {4, 5, 6, 7}).find("patch_margin_bottom = 7") != std::string::npos);
    }

    void validationRules() {
        AssetEntry ok, big, opaque;
        ok.path = L"a.png";
        ok.name_utf8 = "icon_sword.png";
        ok.fmt.store(ImageFormat::PNG);
        ok.width.store(32);
        ok.height.store(32);
        ok.has_alpha.store(true);
        big = ok;
        big.path = L"b.png";
        big.width.store(48);
        opaque = ok;
        opaque.path = L"c.jpg";
        opaque.name_utf8 = "Sword.jpg";
        opaque.fmt.store(ImageFormat::JPG);
        opaque.has_alpha.store(false);
        ValidationRule r;
        r.formats = {"PNG"};
        r.exact_w = r.exact_h = 32;
        r.require_alpha = true;
        r.name_regex = "^icon_";
        const auto issues = validateAssets({&ok, &big, &opaque}, r);
        int a = 0, b = 0, c = 0;
        for (const auto& i : issues) (i.path == L"a.png" ? a : i.path == L"b.png" ? b : c)++;
        QCOMPARE(a, 0);
        QCOMPARE(b, 1);
        QCOMPARE(c, 3);  // format, alpha, name
        r.power_of_two = true;
        r.exact_w = r.exact_h = 0;
        QCOMPARE(validateAssets({&big}, r).size(), std::size_t(1));
        const auto round = validationRulesFromJson(validationRuleToJson({r}));
        QCOMPARE(round.size(), std::size_t(1));
        QVERIFY(round[0].power_of_two);
        QCOMPARE(QString::fromStdString(round[0].name_regex), QStringLiteral("^icon_"));
    }

    void contactSheetRendersEveryItem() {
        QTemporaryDir tmp;
        const std::wstring b = base(tmp);
        std::vector<ContactSheetItem> items;
        for (int i = 0; i < 5; ++i) {
            QImage img(16, 16, QImage::Format_ARGB32);
            img.fill(QColor(40 * i, 120, 200));
            const std::wstring pth = b + IAO_P(L"\\s") + std::to_wstring(i) + L".png";
            QVERIFY(img.save(QString::fromStdWString(pth)));
            items.push_back({pth, QStringLiteral("s%1.png").arg(i)});
        }
        writeBytes(b + IAO_P(L"\\box.glb"), box_glb, box_glb_len);
        items.push_back({b + IAO_P(L"\\box.glb"), QStringLiteral("box.glb")});
        ContactSheetOptions o;
        o.cell_px = 64;
        o.title = QStringLiteral("Test");
        const QImage sheet = buildContactSheet(items, o);
        QVERIFY(!sheet.isNull());
        QVERIFY(sheet.width() >= 3 * 64);
        // First tile is integer-scaled pixel art (16 -> 64): its centre has the sprite colour.
        const int tile_y = 14 + 44;
        QCOMPARE(QColor(sheet.pixel(14 + 32, tile_y + 32)), QColor(0, 120, 200));
    }


    // ---------------------------------------------------------------- Wave 2
    void audioDecodeAndWaveform() {
        QTemporaryDir tmp;
        const std::wstring b = base(tmp);
        // 0.5 s, 22050 Hz, mono, 16-bit sine
        const int rate = 22050, n = rate / 2;
        std::string wav = "RIFF";
        auto u32 = [&](std::uint32_t v) { for (int i = 0; i < 4; ++i) wav.push_back(static_cast<char>((v >> (8 * i)) & 0xFF)); };
        auto u16 = [&](std::uint16_t v) { wav.push_back(static_cast<char>(v & 0xFF)); wav.push_back(static_cast<char>(v >> 8)); };
        u32(36 + n * 2);
        wav += "WAVEfmt ";
        u32(16); u16(1); u16(1); u32(rate); u32(rate * 2); u16(2); u16(16);
        wav += "data";
        u32(n * 2);
        for (int i = 0; i < n; ++i) u16(static_cast<std::uint16_t>(static_cast<std::int16_t>(12000 * std::sin(i * 2 * 3.14159 * 440 / rate))));
        writeText(b + IAO_P(L"\\beep.wav"), wav);
        AudioClip clip;
        std::string err;
        QVERIFY2(decodeAudio(b + IAO_P(L"\\beep.wav"), &clip, &err), err.c_str());
        QCOMPARE(clip.sample_rate, rate);
        QCOMPARE(clip.channels, 1);
        QVERIFY(std::abs(clip.seconds() - 0.5) < 0.01);
        QVERIFY(clip.format.find("16-bit") != std::string::npos);
        const QImage w = renderWaveform(clip, 200, 60, Qt::cyan);
        QCOMPARE(w.size(), QSize(200, 60));
        QVERIFY(qAlpha(w.pixel(100, 30)) > 0);   // centre line drawn
        QCOMPARE(qAlpha(w.pixel(100, 1)), 0);     // 12000/32768 never reaches the top
        writeText(b + IAO_P(L"\\bad.ogg"), "OggS but not really");
        QVERIFY(!decodeAudio(b + IAO_P(L"\\bad.ogg"), &clip, &err));
        writeText(b + IAO_P(L"\\bad.mp3"), std::string(64, 'x'));
        QVERIFY(!decodeAudio(b + IAO_P(L"\\bad.mp3"), &clip, &err));
        // Thumbnail pipeline and search filters treat audio as audio
        ThumbnailRequest req;
        req.path = b + IAO_P(L"\\beep.wav");
        req.bucket_px = 128;
        if (auto id = platform::queryFileIdentity(req.path)) { req.identity = *id; req.size_bytes = id->size_bytes; }
        const auto item = ThumbnailPipeline::decodeThumbnailSafe(req);
        QVERIFY2(!item.decode_failed, item.error_text.c_str());
        QCOMPARE(int(item.fmt), int(ImageFormat::WAV));
        AssetEntry snd;
        snd.fmt.store(ImageFormat::OGG);
        QVERIFY(SearchQuery::parse("is:audio").matches(snd));
        QVERIFY(!SearchQuery::parse("is:2d").matches(snd));
    }

    void fontPreviewAndMissingGlyphs() {
        QTemporaryDir tmp;
        const std::wstring f = base(tmp) + IAO_P(L"\\geist.ttf");
        writeBytes(f, geist_ttf, geist_ttf_len);
        FontInfo fi;
        std::string err;
        QVERIFY2(readFontInfo(f, &fi, &err), err.c_str());
        QCOMPARE(fi.family, QStringLiteral("Geist"));
        QVERIFY(fi.glyph_count > 200);
        QString missing;
        const QImage img = renderFontSample(f, QStringLiteral("HP 100 ✈ 漢"), 24, Qt::white, &missing);
        QVERIFY(!img.isNull());
        QVERIFY(missing.contains(QChar(0x6F22)));  // no CJK in Geist
        QVERIFY(!missing.contains(QLatin1Char('H')));
        QVERIFY(!renderFontThumbnail(f, 128, Qt::white).isNull());
        writeText(base(tmp) + IAO_P(L"\\bad.ttf"), "nope");
        QVERIFY(!readFontInfo(base(tmp) + IAO_P(L"\\bad.ttf"), &fi, &err));
    }

    void zipBrowseAndSafeExtract() {
        QTemporaryDir tmp;
        const std::wstring b = base(tmp);
        mz_zip_archive zw{};
        const std::string zip_path = QString::fromStdWString(b + IAO_P(L"\\pack.zip")).toUtf8().toStdString();
        QVERIFY(mz_zip_writer_init_heap(&zw, 0, 0));
        QImage img(4, 4, QImage::Format_ARGB32);
        img.fill(Qt::red);
        QByteArray png;
        QBuffer buf(&png);
        buf.open(QIODevice::WriteOnly);
        img.save(&buf, "PNG");
        QVERIFY(mz_zip_writer_add_mem(&zw, "tiles/grass.png", png.constData(), static_cast<size_t>(png.size()), MZ_BEST_SPEED));
        QVERIFY(mz_zip_writer_add_mem(&zw, "readme.txt", "hi", 2, MZ_BEST_SPEED));
        QVERIFY(mz_zip_writer_add_mem(&zw, "../evil.png", png.constData(), static_cast<size_t>(png.size()), MZ_BEST_SPEED));
        void* mem = nullptr;
        size_t mem_size = 0;
        QVERIFY(mz_zip_writer_finalize_heap_archive(&zw, &mem, &mem_size));
        writeBytes(b + IAO_P(L"\\pack.zip"), mem, mem_size);
        mz_zip_writer_end(&zw);

        ZipPack z;
        std::string err;
        QVERIFY2(z.open(b + IAO_P(L"\\pack.zip"), &err), err.c_str());
        QCOMPARE(z.entries().size(), std::size_t(3));
        auto bytes = z.read("tiles/grass.png");
        QVERIFY(bytes.has_value());
        QCOMPARE(QImage::fromData(*bytes).size(), QSize(4, 4));
        std::vector<std::string> errors;
        auto written = z.extract({"tiles/grass.png", "../evil.png"}, b + IAO_P(L"\\ws"), true, &errors);
        QCOMPARE(written.size(), std::size_t(1));
        QCOMPARE(errors.size(), std::size_t(1));  // zip slip refused
        QVERIFY(fs::exists(b + IAO_P(L"\\ws\\tiles\\grass.png")));
        QVERIFY(!fs::exists(b + IAO_P(L"\\evil.png")));
        written = z.extract({"tiles/grass.png"}, b + IAO_P(L"\\ws"), true);  // never overwrites
        QVERIFY(written[0].ends_with(L"grass (2).png"));
        QVERIFY(!ZipPack::safeRelativePath("C:/x.png"));
        QVERIFY(!ZipPack::safeRelativePath("/abs.png"));
        QVERIFY(!ZipPack::safeRelativePath("a/../../b.png"));
        QVERIFY(!ZipPack::safeRelativePath("file.png:ads"));
        QCOMPARE(QString::fromStdWString(*ZipPack::safeRelativePath("a/./b/c.png")), IAO_QP(QStringLiteral("a\\b\\c.png")));
        writeText(b + IAO_P(L"\\bad.zip"), "PK but broken");
        QVERIFY(!z.open(b + IAO_P(L"\\bad.zip"), &err));
    }

    void orgRulesMatchAndSerialise() {
        AssetEntry a;
        a.path = IAO_P(L"C:\\ws\\Audio\\Footsteps\\step_01.wav");
        a.name_folded_utf8 = "step_01.wav";
        a.fmt.store(ImageFormat::WAV);
        AssetEntry ui;
        ui.path = IAO_P(L"C:\\ws\\UI\\button.png");
        ui.name_folded_utf8 = "button.png";
        ui.fmt.store(ImageFormat::PNG);
        OrgRule r;
        r.value = "footsteps";
        QVERIFY(orgRuleMatches(r, a));
        QVERIFY(!orgRuleMatches(r, ui));
        r.condition = OrgRule::Condition::ExtensionIs;
        r.value = ".png";
        QVERIFY(orgRuleMatches(r, ui));
        r.condition = OrgRule::Condition::TypeIs;
        r.value = "audio";
        QVERIFY(orgRuleMatches(r, a));
        r.enabled = false;
        QVERIFY(!orgRuleMatches(r, a));
        r.enabled = true;
        r.action = OrgRule::Action::AddToCollection;
        r.target = "SFX";
        const auto round = orgRulesFromJson(orgRulesToJson({r}));
        QCOMPARE(round.size(), std::size_t(1));
        QCOMPARE(int(round[0].condition), int(OrgRule::Condition::TypeIs));
        QCOMPARE(int(round[0].action), int(OrgRule::Action::AddToCollection));
        QVERIFY(describeOrgRule(r).find("collection") != std::string::npos);
    }

    void backupRestoreRoundTrip() {
        QTemporaryDir tmp;
        const std::wstring b = base(tmp);
        writeText(b + IAO_P(L"\\ws\\a.png"), "A");
        writeText(b + IAO_P(L"\\ws\\sub\\b.png"), "B");
        fs::create_directories(b + IAO_P(L"\\dest"));
        ProjectBackupOptions o;
        o.destination_root = b + IAO_P(L"\\dest");
        o.project_name = "Quest";
        o.workspace_root = b + IAO_P(L"\\ws");
        o.source_roots = {b + IAO_P(L"\\packs_missing")};
        o.timestamp = "t1";
        std::wstring dir;
        QVERIFY(writeProjectBackup(o, [](const std::wstring& db, std::string*) { std::ofstream(fs::path(db)) << "x"; return true; }, nullptr, &dir).ok);
        const auto m = readBackupManifest(dir);
        QVERIFY2(m.ok, m.error.c_str());
        QCOMPARE(QString::fromStdString(m.project_name), QStringLiteral("Quest"));
        QCOMPARE(m.linked_sources.size(), std::size_t(1));
        writeText(b + IAO_P(L"\\restored\\a.png"), "already here");
        const auto out = restoreWorkspaceFiles(m, b + IAO_P(L"\\restored"));
        QVERIFY2(out.ok, out.message.c_str());
        QCOMPARE(out.completed.size(), std::size_t(1));
        QCOMPARE(out.skipped.size(), std::size_t(1));  // existing file kept
        QVERIFY(fs::exists(b + IAO_P(L"\\restored\\sub\\b.png")));
        QVERIFY(!readBackupManifest(b + IAO_P(L"\\ws")).ok);
    }

    void crossProjectSearchFindsNamesTagsNotes() {
        QTemporaryDir tmp;
        const std::wstring b = base(tmp);
        writeText(b + IAO_P(L"\\p1\\fx\\explosion_big.png"), "x");
        writeText(b + IAO_P(L"\\p1\\fx\\smoke.png"), "x");
        writeText(b + IAO_P(L"\\p2\\chars\\slime.png"), "x");
        writeText(b + IAO_P(L"\\p2\\notes.txt"), "x");
        MetadataRepository repo(b + IAO_P(L"\\meta"));
        QVERIFY(repo.addTag("p2", b + IAO_P(L"\\p2\\chars\\slime.png"), "enemy"));
        QVERIFY(repo.setNote("p1", b + IAO_P(L"\\p1\\fx\\smoke.png"), "use for the boss explosion"));
        std::vector<CrossProjectRoot> roots = {{"p1", "One", b + IAO_P(L"\\p1"), false}, {"p2", "Two", b + IAO_P(L"\\p2"), true}};
        auto hits = searchAcrossProjects(roots, "explosion", repo);
        QCOMPARE(hits.size(), std::size_t(2));  // by name and by note
        hits = searchAcrossProjects(roots, "#enemy", repo);
        QCOMPARE(hits.size(), std::size_t(1));
        QCOMPARE(QString::fromStdString(hits[0].project_name), QStringLiteral("Two"));
        QVERIFY(hits[0].is_source);
        QVERIFY(searchAcrossProjects(roots, "notes", repo).empty());  // .txt isn't an asset
    }

    void engineRenameOnSend() {
        QTemporaryDir tmp;
        const std::wstring b = base(tmp);
        writeText(b + IAO_P(L"\\godot\\project.godot"), "config/name=\"G\"\n");
        writeText(b + IAO_P(L"\\ws\\Hero Walk.png"), "x");
        auto link = detectEngineProject(b + IAO_P(L"\\godot"));
        QVERIFY(link.has_value());
        link->rename_pattern = L"spr_{name}";
        auto r = sendToEngine(*link, {{b + IAO_P(L"\\ws\\Hero Walk.png"), L""}});
        QCOMPARE(r.written.size(), std::size_t(1));
        QVERIFY(r.written[0].ends_with(L"spr_Hero Walk.png"));
    }


    // ---------------------------------------------------------------- Wave 3
    void versionHistoryAndDiff() {
        QTemporaryDir tmp;
        const std::wstring b = base(tmp);
        const std::wstring asset = b + IAO_P(L"\\ws\\hero.png");
        QImage img(8, 8, QImage::Format_ARGB32);
        img.fill(Qt::red);
        fs::create_directories(b + IAO_P(L"\\ws"));
        QVERIFY(img.save(QString::fromStdWString(asset)));
        VersionStore vs(b + IAO_P(L"\\versions"));
        QVERIFY(vs.save(asset, "first").has_value());
        std::string err;
        QVERIFY(!vs.save(asset, "same again", &err).has_value());  // identical content isn't stored twice
        img.setPixel(3, 3, qRgba(0, 0, 255, 255));
        img.setPixel(4, 4, qRgba(0, 0, 255, 255));
        QVERIFY(img.save(QString::fromStdWString(asset)));
        QTest::qWait(1100);
        QVERIFY(vs.save(asset, "outline pass").has_value());
        const auto list = vs.list(asset);
        QCOMPARE(list.size(), std::size_t(2));
        QCOMPARE(QString::fromStdString(list[0].label), QStringLiteral("outline pass"));
        int changed = 0;
        pixelDiff(QImage(QString::fromStdWString(list[1].file)), QImage(QString::fromStdWString(asset)), Qt::magenta, &changed);
        QCOMPARE(changed, 2);
        const auto restored = vs.restoreAsNew(asset, list[1]);
        QVERIFY(restored.has_value());
        QVERIFY(fs::exists(*restored));
        QVERIFY(fs::exists(asset));  // the later work is kept
        QCOMPARE(QColor(QImage(QString::fromStdWString(*restored)).pixel(3, 3)), QColor(Qt::red));
        vs.rekey(asset, b + IAO_P(L"\\ws\\hero_renamed.png"));
        QCOMPARE(vs.list(b + IAO_P(L"\\ws\\hero_renamed.png")).size(), std::size_t(2));
    }

    void variantsRebuildWhenSourceChanges() {
        QTemporaryDir tmp;
        const std::wstring b = base(tmp);
        QImage img(4, 4, QImage::Format_ARGB32);
        img.fill(Qt::transparent);
        img.setPixel(1, 1, qRgba(255, 255, 255, 255));
        img.setPixel(2, 1, qRgba(255, 255, 255, 255));
        const std::wstring src = b + IAO_P(L"\\gem.png");
        QVERIFY(img.save(QString::fromStdWString(src)));
        VariantRecipe r;
        r.scale = 2;
        r.trim = true;
        r.outline_px = 1;
        r.palette_swap = {{QColor(255, 255, 255), QColor(255, 0, 0)}};
        r.suffix = "@2x_red";
        const QImage out = applyRecipe(img, r);
        QCOMPARE(out.size(), QSize(8, 6));  // trimmed 2x1, outline -> 4x3, scale 2 -> 8x6
        QCOMPARE(QColor(out.pixel(3, 3)), QColor(255, 0, 0));
        QCOMPARE(QColor(out.pixel(0, 2)), QColor(0, 0, 0));
        VariantStore store(b + IAO_P(L"\\variants.json"));
        auto rec = store.build(src, r);
        QVERIFY(rec.has_value());
        QVERIFY(rec->output.ends_with(L"gem@2x_red.png"));
        QVERIFY(store.stale().empty());
        img.setPixel(0, 0, qRgba(255, 255, 255, 255));
        QVERIFY(img.save(QString::fromStdWString(src)));
        VariantStore reloaded(b + IAO_P(L"\\variants.json"));
        QCOMPARE(reloaded.stale().size(), std::size_t(1));
        QCOMPARE(reloaded.rebuildStale(), 1);
        QVERIFY(reloaded.stale().empty());
        VariantRecipe bad;
        bad.suffix = "";
        bad.scale = 1;
        QVERIFY(store.build(src, bad).has_value());  // empty suffix falls back to _variant, never overwrites the source
    }

    void alignmentFlagsJitter() {
        std::vector<QImage> frames;
        for (int i = 0; i < 4; ++i) {
            QImage f(16, 16, QImage::Format_ARGB32);
            f.fill(Qt::transparent);
            const int shift = (i == 2) ? 3 : 0;  // frame 2 slides right
            for (int y = 4; y <= 12; ++y)
                for (int x = 6; x <= 9; ++x) f.setPixel(x + shift, y, qRgba(255, 255, 255, 255));
            frames.push_back(f);
        }
        const auto rep = analyseAlignment(frames, 1);
        QCOMPARE(rep.flagged, 1);
        QVERIFY(rep.frames[2].flagged);
        QCOMPARE(rep.frames[2].dx, 3);
        QCOMPARE(rep.median_foot.y(), 12);
        QVERIFY(!onionSkin(frames, 2, rep).isNull());
    }

    void godotUsageAndDependencies() {
        QTemporaryDir tmp;
        const std::wstring g = base(tmp) + IAO_P(L"\\game");
        writeText(g + IAO_P(L"\\project.godot"), "config/name=\"G\"\n");
        writeText(g + IAO_P(L"\\assets\\hero.png"), "x");
        writeText(g + IAO_P(L"\\assets\\hero.png.import"), "[remap]\nuid=\"uid://abc123\"\n");
        writeText(g + IAO_P(L"\\scenes\\player.tscn"),
                  "[gd_scene format=3]\n[ext_resource type=\"Texture2D\" uid=\"uid://abc123\" path=\"res://assets/hero.png\" id=\"1\"]\n");
        writeText(g + IAO_P(L"\\scenes\\enemy.tscn"), "[node]\ntexture = ExtResource(\"uid://abc123\")\n");
        writeText(g + IAO_P(L"\\scripts\\loader.gd"), "var t = load(\"res://assets/sword.png\")\nvar d = load(path + name)\n");
        const auto map = buildGodotUsageMap(g);
        QCOMPARE(map.by_res_path.at("res://assets/hero.png").size(), std::size_t(2));  // path + uid reference
        QCOMPARE(map.by_res_path.at("res://assets/sword.png").size(), std::size_t(1));
        QCOMPARE(map.dynamic_loaders.size(), std::size_t(1));

        // glTF buffers + images, OBJ -> MTL -> texture, Godot .tres
        writeText(base(tmp) + IAO_P(L"\\m\\ship.gltf"),
                  R"({"asset":{"version":"2.0"},"buffers":[{"uri":"ship.bin","byteLength":4}],"images":[{"uri":"tex/hull.png"},{"uri":"gone.png"}]})");
        writeText(base(tmp) + IAO_P(L"\\m\\ship.bin"), "abcd");
        writeText(base(tmp) + IAO_P(L"\\m\\tex\\hull.png"), "x");
        auto deps = findDependencies(base(tmp) + IAO_P(L"\\m\\ship.gltf"));
        QCOMPARE(deps.found.size(), std::size_t(2));
        QCOMPARE(deps.missing.size(), std::size_t(1));
        writeText(base(tmp) + IAO_P(L"\\o\\rock.obj"), "mtllib rock.mtl\nv 0 0 0\n");
        writeText(base(tmp) + IAO_P(L"\\o\\rock.mtl"), "newmtl a\nmap_Kd -s 1 1 1 rock_diffuse.png\nmap_Bump missing_n.png\n");
        writeText(base(tmp) + IAO_P(L"\\o\\rock_diffuse.png"), "x");
        deps = findDependencies(base(tmp) + IAO_P(L"\\o\\rock.obj"));
        QCOMPARE(deps.found.size(), std::size_t(2));  // mtl + diffuse
        QCOMPARE(deps.missing.size(), std::size_t(1));
        deps = findDependencies(g + IAO_P(L"\\scenes\\player.tscn"), g);
        QCOMPARE(deps.found.size(), std::size_t(1));
    }

    void releaseRecordAndVerify() {
        QTemporaryDir tmp;
        const std::wstring ws = base(tmp) + IAO_P(L"\\ws");
        writeText(ws + IAO_P(L"\\a.png"), "A");
        writeText(ws + IAO_P(L"\\sub\\b.png"), "B");
        writeText(ws + IAO_P(L"\\.pixeltrunk\\x.bin"), "internal");
        auto rec = recordRelease("v1", ws, {{platform::caseFold(ws + IAO_P(L"\\a.png")), IAO_P(L"E:\\packs\\a.png")}});
        QCOMPARE(rec.entries.size(), std::size_t(2));
        const auto json = releaseToJson(rec);
        const auto back = releaseFromJson(json);
        QVERIFY(back.has_value());
        QCOMPARE(QString::fromStdString(back->entries[0].origin), IAO_QP(QStringLiteral("E:\\packs\\a.png")));
        auto c = verifyRelease(*back, ws);
        QVERIFY(c.exact());
        QCOMPARE(c.matching, 2);
        writeText(ws + IAO_P(L"\\a.png"), "A2");
        fs::remove(ws + IAO_P(L"\\sub\\b.png"));
        writeText(ws + IAO_P(L"\\new.png"), "N");
        c = verifyRelease(*back, ws);
        QVERIFY(!c.exact());
        QCOMPARE(c.changed.size(), std::size_t(1));
        QCOMPARE(c.missing.size(), std::size_t(1));
        QCOMPARE(c.extra.size(), std::size_t(1));
        QVERIFY(!releaseFromJson("{}").has_value());
    }

    void packUpdateReview() {
        QTemporaryDir tmp;
        const std::wstring b = base(tmp);
        writeText(b + IAO_P(L"\\v1\\a.png"), "a1");
        writeText(b + IAO_P(L"\\v1\\b.png"), "b1");
        writeText(b + IAO_P(L"\\v1\\c.png"), "c1");
        writeText(b + IAO_P(L"\\v1\\gone.png"), "g");
        writeText(b + IAO_P(L"\\v2\\a.png"), "a2");   // changed, Workspace copy untouched -> safe
        writeText(b + IAO_P(L"\\v2\\b.png"), "b2");   // changed, Workspace copy edited -> conflict
        writeText(b + IAO_P(L"\\v2\\c.png"), "c1");   // same
        writeText(b + IAO_P(L"\\v2\\new.png"), "n"); // added
        writeText(b + IAO_P(L"\\ws\\a.png"), "a1");
        writeText(b + IAO_P(L"\\ws\\b.png"), "b1-edited");
        std::map<std::wstring, std::wstring> ws_by_src = {{platform::caseFold(b + IAO_P(L"\\v1\\a.png")), b + IAO_P(L"\\ws\\a.png")},
                                                          {platform::caseFold(b + IAO_P(L"\\v1\\b.png")), b + IAO_P(L"\\ws\\b.png")}};
        const auto items = reviewPackUpdate(b + IAO_P(L"\\v1"), b + IAO_P(L"\\v2"), ws_by_src);
        std::map<std::string, PackUpdateKind> kinds;
        for (const auto& it : items) kinds[it.relative] = it.kind;
        QCOMPARE(int(kinds["a.png"]), int(PackUpdateKind::SafeUpdate));
        QCOMPARE(int(kinds["b.png"]), int(PackUpdateKind::Conflict));
        QCOMPARE(int(kinds["c.png"]), int(PackUpdateKind::Unchanged));
        QCOMPARE(int(kinds["gone.png"]), int(PackUpdateKind::RemovedInNew));
        QCOMPARE(int(kinds["new.png"]), int(PackUpdateKind::NewInPack));
    }

    void reviewPackageRoundTrip() {
        QTemporaryDir tmp;
        const std::wstring b = base(tmp);
        QImage img(8, 8, QImage::Format_ARGB32);
        img.fill(Qt::green);
        QVERIFY(img.save(QString::fromStdWString(b + IAO_P(L"\\slime.png"))));
        std::string err;
        QVERIFY2(exportReviewPackage({{b + IAO_P(L"\\slime.png"), img}}, "Slimes", b + IAO_P(L"\\r.ptreview"), &err), err.c_str());
        auto pkg = openReviewPackage(b + IAO_P(L"\\r.ptreview"), &err);
        QVERIFY2(pkg.has_value(), err.c_str());
        QCOMPARE(pkg->items.size(), std::size_t(1));
        QCOMPARE(pkg->previews[0].size(), QSize(8, 8));
        QCOMPARE(QString::fromStdString(pkg->items[0].id), QString::fromStdString(*platform::sha256FileHex(b + IAO_P(L"\\slime.png"), &err)));
        pkg->items[0].favourite = true;
        pkg->items[0].comment = "love the eyes";
        std::string reviewer;
        const auto fb = parseReviewFeedback(reviewFeedbackJson(*pkg, "Asha"), &reviewer);
        QVERIFY(fb.has_value());
        QCOMPARE(QString::fromStdString(reviewer), QStringLiteral("Asha"));
        QVERIFY((*fb)[0].favourite);
        QCOMPARE(QString::fromStdString((*fb)[0].comment), QStringLiteral("love the eyes"));
        QVERIFY(!parseReviewFeedback("{}").has_value());
    }

    void modelWireframeAndUvLayout() {
        QTemporaryDir tmp;
        writeBytes(base(tmp) + IAO_P(L"\\box.glb"), box_glb, box_glb_len);
        ModelGeometry g;
        std::string err;
        QVERIFY(loadModel(base(tmp) + IAO_P(L"\\box.glb"), nullptr, &g, &err));
        ModelRenderOptions o;
        o.size_px = 96;
        o.wireframe = true;
        QVERIFY(!renderModel(g, o).isNull());
        // The Box sample has no texture coordinates; a UV layout is only drawn when they exist.
        if (g.tri_uv.empty()) {
            QVERIFY(renderUvLayout(g, 128).isNull());
        } else {
            QCOMPARE(renderUvLayout(g, 128).size(), QSize(128, 128));
        }
        ModelGeometry tri;
        tri.positions = {0, 0, 0, 1, 0, 0, 0, 1, 0};
        tri.indices = {0, 1, 2};
        tri.tri_rgb = {0xFFFFFF};
        tri.tri_uv = {0, 0, 1, 0, 0, 1};
        const QImage uv = renderUvLayout(tri, 128);
        QCOMPARE(uv.size(), QSize(128, 128));
    }

    // ---------------------------------------------------------------- cloud + backup
    void parsesDropboxInfo() {
        const auto f = platform::parseDropboxInfoJson(
            R"J({"personal":{"path":"C:\\Users\\me\\Dropbox","host":1},"business":{"path":"D:\\Dropbox (Studio)"}})J");
        QCOMPARE(f.size(), std::size_t(2));
        QCOMPARE(QString::fromStdWString(f[0].path), QStringLiteral("C:\\Users\\me\\Dropbox"));
        QCOMPARE(int(f[1].provider), int(platform::CloudProvider::Dropbox));
        QVERIFY(platform::parseDropboxInfoJson("garbage").empty());
        // detection never throws, whatever is installed
        (void)platform::detectCloudFolders();
        std::vector<platform::CloudFolder> folders = {{platform::CloudProvider::OneDrive, L"OneDrive", IAO_P(L"C:\\Users\\me\\OneDrive")}};
        platform::CloudFolder hit;
        QVERIFY(platform::isInsideCloudFolder(IAO_P(L"C:\\Users\\me\\OneDrive\\packs\\a"), folders, &hit));
        QVERIFY(!platform::isInsideCloudFolder(IAO_P(L"C:\\Users\\me\\Other"), folders));
    }

    void projectBackupWritesManifestDbAndFiles() {
        QTemporaryDir tmp;
        const std::wstring b = base(tmp);
        writeText(b + IAO_P(L"\\ws\\a.png"), "aaa");
        writeText(b + IAO_P(L"\\ws\\sub\\b.png"), "bbbb");
        writeText(b + IAO_P(L"\\ws\\.pixeltrunk\\journal.bin"), "internal");
        fs::create_directories(b + IAO_P(L"\\cloud"));
        ProjectBackupOptions o;
        o.destination_root = b + IAO_P(L"\\cloud");
        o.project_name = "Slime: Quest?";
        o.project_id = "pid";
        o.workspace_root = b + IAO_P(L"\\ws");
        o.source_roots = {IAO_P(L"E:\\packs\\kenney")};
        o.timestamp = "2026-12-05_120000";
        std::wstring dir;
        auto out = writeProjectBackup(o, [](const std::wstring& db, std::string*) {
            std::ofstream(fs::path(db)) << "sqlite";
            return true;
        }, nullptr, &dir);
        QVERIFY2(out.ok, out.message.c_str());
        QVERIFY(dir.find(L"Slime_ Quest_") != std::wstring::npos);  // folder-safe name
        QVERIFY(fs::exists(dir + IAO_P(L"\\metadata.db")));
        QVERIFY(fs::exists(dir + IAO_P(L"\\Workspace\\sub\\b.png")));
        QVERIFY(!fs::exists(dir + IAO_P(L"\\Workspace\\.pixeltrunk")));
        QFile mf(QString::fromStdWString(dir + IAO_P(L"\\manifest.json")));
        QVERIFY(mf.open(QIODevice::ReadOnly));
        const QJsonObject m = QJsonDocument::fromJson(mf.readAll()).object();
        QCOMPARE(m.value(QStringLiteral("workspace_file_count")).toInt(), 2);
        QCOMPARE(m.value(QStringLiteral("linked_sources")).toArray().size(), 1);

        // metadata-only backup
        o.include_workspace_files = false;
        o.timestamp = "2026-12-05_120001";
        out = writeProjectBackup(o, [](const std::wstring& db, std::string*) {
            std::ofstream(fs::path(db)) << "sqlite";
            return true;
        }, nullptr, &dir);
        QVERIFY(out.ok);
        QVERIFY(!fs::exists(dir + IAO_P(L"\\Workspace")));
        // missing destination
        o.destination_root = b + IAO_P(L"\\nope");
        QVERIFY(!writeProjectBackup(o, nullptr).ok);
    }

    // ---------------------------------------------------------------- preferences + theme
    void preferencesPathDisplayAndMigration() {
        QTemporaryDir tmp;
        const std::wstring file = base(tmp) + IAO_P(L"\\prefs.json");
        {
            PreferencesStore st(file);
            QCOMPARE(QString::fromStdString(st.prefs().path_display), QStringLiteral("both"));
            QCOMPARE(QString::fromStdString(st.prefs().accent_key), QStringLiteral("lime"));
            UserPreferences p = st.prefs();
            p.path_display = "relative";
            p.show_file_hash = true;
            p.show_file_dates = false;
            QVERIFY(st.save(p));
        }
        PreferencesStore st(file);
        QCOMPARE(QString::fromStdString(st.prefs().path_display), QStringLiteral("relative"));
        QVERIFY(st.prefs().display_relative_paths_in_inspector);
        QVERIFY(st.prefs().show_file_hash);
        QVERIFY(!st.prefs().show_file_dates);

        // A v1.x preferences file (no path_display) migrates from the old switch.
        writeText(file, R"({"version":1,"theme_mode":"black","accent_key":"teal","display_relative_paths_in_inspector":false})");
        PreferencesStore old(file);
        QCOMPARE(QString::fromStdString(old.prefs().path_display), QStringLiteral("full"));
        QCOMPARE(QString::fromStdString(old.prefs().accent_key), QStringLiteral("teal"));
    }

    void themeAccentTextContrast() {
        // Bright accents get dark text, dark accents white text (readability on buttons).
        QCOMPARE(buildThemeTokens("dark", "lime").accent_text, QStringLiteral("#101010"));
        QCOMPARE(buildThemeTokens("dark", "sky").accent_text, QStringLiteral("#101010"));
        QCOMPARE(buildThemeTokens("light", "violet").accent_text, QStringLiteral("#FFFFFF"));
        QCOMPARE(buildThemeTokens("black", "lime").bg_app, QStringLiteral("#000000"));
        registerBundledFonts();
        QCOMPARE(uiFontFamily(), QStringLiteral("Geist"));
        QCOMPARE(monoFontFamily(), QStringLiteral("Geist Mono"));
    }

    void selectionBarShowsForMultiSelect() {
        QWidget host;
        host.resize(800, 600);
        host.show();
        SelectionBar bar(&host);
        bar.setThemeTokens(buildThemeTokens("dark", "lime"));
        bar.setSelectionCount(1);
        QVERIFY(!bar.isVisible());
        bar.setSelectionCount(3);
        QVERIFY(bar.isVisible());
        QVERIFY(bar.y() > 400);  // floats near the bottom of the grid
        bar.setEngineTarget(QStringLiteral("Godot"));
        QSignalSpy spy(&bar, &SelectionBar::sendToEngineClicked);
        auto* btn = bar.findChildren<QPushButton*>().at(3);
        QCOMPARE(btn->text(), QStringLiteral("Send to Godot"));
        btn->click();
        QCOMPARE(spy.count(), 1);
    }
};

QTEST_MAIN(TestV2)
#include "test_v2.moc"
