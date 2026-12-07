#include "test_paths.hpp"
#include <QtTest>
#include <QTemporaryDir>

#include "core/data_migrator.hpp"
#include "core/metadata_repository.hpp"
#include "core/preferences_store.hpp"
#include "core/project_registry.hpp"
#include "platform/single_instance.hpp"
#include "platform/windows_platform.hpp"

#include <sqlite3.h>
#include <filesystem>
#include <fstream>

using namespace iao;

class TestDataLayer : public QObject {
    Q_OBJECT

private slots:
    void testWindowsLeafAndPrefixValidation() {
        std::string err;
        QVERIFY(platform::validateWindowsLeafName(L"hero_idle_01.png", &err));
        QVERIFY(platform::validateWindowsLeafName(L"日本語_スプライト.webp", &err));
        QVERIFY(!platform::validateWindowsLeafName(L"", &err));
        QVERIFY(!platform::validateWindowsLeafName(L".", &err));
        QVERIFY(!platform::validateWindowsLeafName(L"..", &err));
        QVERIFY(!platform::validateWindowsLeafName(L"trailing_space ", &err));
        QVERIFY(!platform::validateWindowsLeafName(L"trailing_dot.", &err));
        QVERIFY(!platform::validateWindowsLeafName(L"CON", &err));
        QVERIFY(!platform::validateWindowsLeafName(L"con.png", &err));
        QVERIFY(!platform::validateWindowsLeafName(L"LPT1", &err));
        QVERIFY(!platform::validateWindowsLeafName(L"COM\u00B9.png", &err));  // Superscript 1!
        QVERIFY(!platform::validateWindowsLeafName(L"bad:stream.png", &err));
        QVERIFY(!platform::validateWindowsLeafName(IAO_P(L"sub\\path.png"), &err));
        std::wstring long_name(256, L'a');
        QVERIFY(!platform::validateWindowsLeafName(long_name, &err));
        QVERIFY(platform::validateBatchPrefix(L"sprite_sheet", &err));
        QVERIFY(!platform::validateBatchPrefix(L"AUX", &err));
    }

    void testPreferencesNormalizationAndPersistence() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::wstring prefs_path = (std::filesystem::path(tmp.path().toStdWString()) / L"prefs.json").wstring();

        PreferencesStore store(prefs_path);
        QCOMPARE(store.prefs().theme_mode, std::string("dark"));
        QCOMPARE(store.prefs().accent_key, std::string("lime"));
        QCOMPARE(store.prefs().thumbnail_size, 156);

        UserPreferences custom;
        custom.theme_mode = "black";
        custom.accent_key = "INVALID_ACCENT";
        custom.thumbnail_size = 999;  // Clamped to 232
        custom.show_format_badges = false;
        custom.splitter_sizes = std::array<int, 3>{260, 800, 320};

        std::string err;
        QVERIFY2(store.save(custom, &err), err.c_str());

        PreferencesStore reloaded(prefs_path);
        QCOMPARE(reloaded.prefs().theme_mode, std::string("black"));
        QCOMPARE(reloaded.prefs().accent_key, std::string("lime"));
        QCOMPARE(reloaded.prefs().thumbnail_size, 232);
        QCOMPARE(reloaded.prefs().show_format_badges, false);
        QVERIFY(reloaded.prefs().splitter_sizes.has_value());
        QCOMPARE((*reloaded.prefs().splitter_sizes)[1], 800);
    }

    void testProjectRegistryIsolationAndGuards() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::filesystem::path base(tmp.path().toStdWString());
        const auto ws1 = base / L"ws1";
        const auto ws1_nested = ws1 / L"child";
        const auto ws2 = base / L"ws2";
        const auto src1 = base / L"src1";
        const auto src2 = base / L"src2";
        std::filesystem::create_directories(ws1_nested);
        std::filesystem::create_directories(ws2);
        std::filesystem::create_directories(src1);
        std::filesystem::create_directories(src2);

        const std::wstring reg_path = (base / L"projects.json").wstring();
        ProjectRegistry reg(reg_path);

        std::string err;
        auto p1 = reg.create("Pixel RPG", ws1.wstring(), {src1.wstring()}, &err);
        QVERIFY2(p1.has_value(), err.c_str());
        QCOMPARE(reg.projects().size(), std::size_t(1));

        // Overlapping Workspace rejected
        auto bad_overlap = reg.create("Nested Conflict", ws1_nested.wstring(), {}, &err);
        QVERIFY(!bad_overlap.has_value());

        // Workspace overlapping an existing Source rejected
        auto bad_src_ws = reg.create("Source Conflict", src1.wstring(), {}, &err);
        QVERIFY(!bad_src_ws.has_value());

        // Second clean project succeeds
        auto p2 = reg.create("SciFi Shooter", ws2.wstring(), {}, &err);
        QVERIFY2(p2.has_value(), err.c_str());

        // Duplicate source rejected
        QVERIFY(!reg.addSource(p1->id, src1.wstring(), &err).has_value());
        // Source overlapping another project's workspace rejected
        QVERIFY(!reg.addSource(p1->id, ws2.wstring(), &err).has_value());

        // Reconnect source
        auto recon = reg.reconnectSource(p1->id, src1.wstring(), src2.wstring(), &err);
        QVERIFY2(recon.has_value(), err.c_str());

        // Rename project (verifies RC6.2 Bug B1 fix!)
        QVERIFY2(reg.renameProject(p1->id, "Pixel RPG Remastered", &err), err.c_str());
        QCOMPARE(reg.get(p1->id)->name, std::string("Pixel RPG Remastered"));

        // Remove project blocked when unresolved recovery exists (verifies RC6.2 Bug B2 fix!)
        QVERIFY(!reg.removeProject(p1->id, false, [](const auto&, const auto&) { return true; }, &err));
        QVERIFY(err.find("unresolved recovery") != std::string::npos);

        // Allowed once reviewed_unresolved == true
        QVERIFY2(reg.removeProject(p1->id, true, [](const auto&, const auto&) { return true; }, &err), err.c_str());
        QCOMPARE(reg.projects().size(), std::size_t(1));
    }

    void testSqliteMetadataCrudRekeyAndV1BackupRestore() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::filesystem::path base(tmp.path().toStdWString());
        MetadataRepository repo((base / L"meta").wstring());

        const std::string pid = "proj-123";
        std::string err;
        QCOMPARE(repo.schemaVersion(pid, &err), MetadataRepository::kCurrentSchemaVersion);

        const std::wstring a1 = (base / L"ws" / L"hero.png").wstring();
        const std::wstring a2 = (base / L"ws" / L"boss.png").wstring();

        QVERIFY2(repo.setFavoritesBulk(pid, {a1, a2}, true, &err), err.c_str());
        QVERIFY2(repo.addTagBulk(pid, {a1, a2}, "  ##PixelArt ", &err), err.c_str());
        auto col = repo.createCollection(pid, "Characters", "#22C4B5", &err);
        QVERIFY2(col.has_value(), err.c_str());
        QVERIFY2(repo.addToCollectionBulk(pid, {a1}, col->id, &err), err.c_str());

        SavedSearchItem s;
        s.name = "Alpha Heroes";
        s.query = "hero";
        s.transparency_filter = "ALPHA";
        s.favorites_only = true;
        auto saved_s = repo.saveSearch(pid, s, &err);
        QVERIFY2(saved_s.has_value(), err.c_str());

        auto hidden = repo.hideItems(pid, {{(base / L"src" / L"unused.png").wstring(), false}}, &err);
        QCOMPARE(hidden.size(), std::size_t(1));

        auto map1 = repo.getProjectAssetMetadataMap(pid, &err);
        const std::wstring a1_cf = platform::caseFold(platform::normalizeSeparators(a1));
        QVERIFY(map1[a1_cf].favorite);
        QCOMPARE(map1[a1_cf].tags, std::vector<std::string>{"pixelart"});
        QCOMPARE(map1[a1_cf].collection_ids, std::vector<std::string>{col->id});

        // Case-only rename rekeying without primary-key collision!
        const std::wstring a1_upper = (base / L"ws" / L"HERO.PNG").wstring();
        MetadataPathUpdate upd;
        upd.kind = "file_rename";
        upd.old_path = a1;
        upd.new_path = a1_upper;
        QVERIFY2(repo.applyPathUpdates(pid, {upd}, &err), err.c_str());

        // Tag removal + orphan tag cleanup
        QVERIFY2(repo.removeTag(pid, a1_upper, "pixelart", &err), err.c_str());
        QVERIFY2(repo.removeTag(pid, a2, "pixelart", &err), err.c_str());
        auto map2 = repo.getProjectAssetMetadataMap(pid, &err);
        QVERIFY(map2[a1_cf].tags.empty());

        // Online backup & restore
        const std::wstring bak_path = (base / L"backup_v2.db").wstring();
        QVERIFY2(repo.backupProjectDb(pid, bak_path, &err), err.c_str());

        // Synthesize a genuine Schema v1 SQLite backup (no hidden_items table!) to verify Bug B5 fix
        const std::wstring v1_bak = (base / L"legacy_v1.db").wstring();
        {
            sqlite3* v1 = nullptr;
            QCOMPARE(sqlite3_open(platform::wideToUtf8(v1_bak).c_str(), &v1), SQLITE_OK);
            const char* ddl = R"SQL(
                CREATE TABLE schema_migrations (version INTEGER PRIMARY KEY, applied_at TEXT NOT NULL);
                CREATE TABLE assets_meta (path TEXT PRIMARY KEY, path_cf TEXT NOT NULL, favorite INTEGER NOT NULL DEFAULT 0, updated_at TEXT NOT NULL);
                CREATE TABLE tags (id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL UNIQUE);
                CREATE TABLE asset_tags (asset_path TEXT NOT NULL, tag_id INTEGER NOT NULL, PRIMARY KEY (asset_path, tag_id));
                CREATE TABLE collections (id TEXT PRIMARY KEY, name TEXT NOT NULL, color_hex TEXT NOT NULL DEFAULT '#4F8CFF', sort_order INTEGER NOT NULL DEFAULT 0, created_at TEXT NOT NULL);
                CREATE TABLE collection_assets (collection_id TEXT NOT NULL, asset_path TEXT NOT NULL, PRIMARY KEY (collection_id, asset_path));
                CREATE TABLE saved_searches (id TEXT PRIMARY KEY, name TEXT NOT NULL, query TEXT NOT NULL DEFAULT '', fmt TEXT NOT NULL DEFAULT 'ALL', dimension_filter TEXT NOT NULL DEFAULT 'ANY', transparency_filter TEXT NOT NULL DEFAULT 'ANY', favorites_only INTEGER NOT NULL DEFAULT 0, tag TEXT NOT NULL DEFAULT '', orientation TEXT NOT NULL DEFAULT 'ANY', created_at TEXT NOT NULL);
                INSERT INTO schema_migrations VALUES (1, '2026-01-01T00:00:00Z');
                INSERT INTO collections VALUES ('c1', 'Legacy Col', '#4F8CFF', 1, '2026-01-01T00:00:00Z');
                PRAGMA user_version = 1;
            )SQL";
            QCOMPARE(sqlite3_exec(v1, ddl, nullptr, nullptr, nullptr), SQLITE_OK);
            sqlite3_close(v1);
        }

        QVERIFY2(repo.restoreProjectDb(pid, v1_bak, &err), err.c_str());
        QCOMPARE(repo.schemaVersion(pid, &err), MetadataRepository::kCurrentSchemaVersion);  // v1 backup auto-upgraded to current
        QCOMPARE(repo.listCollections(pid, &err).size(), std::size_t(1));
    }

    void testNonDestructiveRc62Migration() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::filesystem::path base(tmp.path().toStdWString());
        const auto rc62_dir = base / L"rc62_data";
        const auto nat_dir = base / L"native_data";
        const auto ws_dir = base / L"game_ws";
        std::filesystem::create_directories(ws_dir);

        // Populate simulated RC6.2 directory
        std::string err;
        std::optional<ProjectEntry> created;
        {
            ProjectRegistry py_reg((rc62_dir / L"projects.json").wstring());
            created = py_reg.create("Indie Metroidvania", ws_dir.wstring(), {}, &err);
            QVERIFY(created.has_value());

            PreferencesStore py_prefs((rc62_dir / L"preferences_v09.json").wstring());
            UserPreferences up;
            up.theme_mode = "light";
            up.accent_key = "teal";
            QVERIFY(py_prefs.save(up, &err));

            MetadataRepository py_meta((rc62_dir / L"metadata").wstring());
            QVERIFY(py_meta.setFavorite(created->id, (ws_dir / L"player.png").wstring(), true, &err));
        }

        const auto summary = DataMigrator::importFromRc62Directory(rc62_dir.wstring(), nat_dir.wstring(), false);
        QVERIFY2(summary.ok, summary.message.c_str());
        QCOMPARE(summary.imported_projects, 1);
        QCOMPARE(summary.imported_databases, 1);
        QVERIFY(summary.imported_preferences);

        // Verify imported Native data AND verify RC6.2 files remain untouched
        ProjectRegistry nat_reg((nat_dir / L"projects.json").wstring());
        QCOMPARE(nat_reg.projects().size(), std::size_t(1));
        QCOMPARE(nat_reg.projects()[0].name, std::string("Indie Metroidvania"));

        PreferencesStore nat_prefs((nat_dir / L"preferences_v09.json").wstring());
        QCOMPARE(nat_prefs.prefs().theme_mode, std::string("light"));
        QCOMPARE(nat_prefs.prefs().accent_key, std::string("teal"));

        MetadataRepository nat_meta((nat_dir / L"metadata").wstring());
        const auto meta_map = nat_meta.getProjectAssetMetadataMap(created->id, &err);
        QCOMPARE(meta_map.size(), std::size_t(1));
        QVERIFY(std::filesystem::exists(rc62_dir / L"projects.json"));
    }

    void testSingleInstanceGuardActivation() {
        const QString unique_id = QStringLiteral("iao_test_guard_") + QString::fromStdString(platform::generateHexId32().substr(0, 8));
        platform::SingleInstanceGuard primary(unique_id);
        QVERIFY(primary.acquireOrActivate(500));
        QVERIFY(primary.isPrimary());

        int activations = 0;
        connect(&primary, &platform::SingleInstanceGuard::activateRequested, [&]() { ++activations; });

        // Launch secondary instance in a worker thread so primary's event loop services QLocalServer
        bool secondary_acquired = true;
        std::thread client_thread([&]() {
            platform::SingleInstanceGuard secondary(unique_id);
            secondary_acquired = secondary.acquireOrActivate(1000);
        });

        QElapsedTimer timer;
        timer.start();
        while (activations == 0 && timer.elapsed() < 1500) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        client_thread.join();

        QVERIFY(!secondary_acquired);
        QCOMPARE(activations, 1);
        primary.release();
    }

    void testWorkspaceIdentityReconnectionAndMetadataPreservation() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::wstring base = platform::normalizeSeparators(tmp.path().toStdWString());
        const std::wstring ws1 = base + IAO_P(L"\\WS_Alpha");
        const std::wstring ws1_sub = ws1 + IAO_P(L"\\Enemies");
        const std::wstring ws2 = base + IAO_P(L"\\WS_Beta");
        const std::wstring src1 = base + IAO_P(L"\\Source_Pack");
        std::filesystem::create_directories(ws1_sub);
        std::filesystem::create_directories(ws2);
        std::filesystem::create_directories(src1);

        ProjectRegistry reg(base + IAO_P(L"\\projects.json"));
        auto p1 = reg.create("Alpha", ws1, {src1});
        QVERIFY(p1.has_value());
        QVERIFY(p1->workspace_identity.has_value());
        QVERIFY(p1->workspace_identity->valid);

        auto p2 = reg.create("Beta", ws2, {});
        QVERIFY(p2.has_value());

        // Populate metadata for Alpha before Workspace rename/reconnection
        MetadataRepository repo(base + IAO_P(L"\\metadata"));
        const std::wstring asset_path = ws1_sub + IAO_P(L"\\slime.png");
        QVERIFY(repo.setFavorite(p1->id, asset_path, true));
        QVERIFY(repo.addTag(p1->id, asset_path, "enemy"));
        QVERIFY(repo.addTag(p1->id, asset_path, "slime"));
        auto col = repo.createCollection(p1->id, "Monsters", "#FF5500");
        QVERIFY(col.has_value());
        QVERIFY(repo.addToCollection(p1->id, asset_path, col->id));
        QVERIFY(!repo.hideItems(p1->id, {{ws1 + IAO_P(L"\\hidden_note.png"), false}}).empty());

        // Simulate external rename in Windows Explorer: WS_Alpha -> WS_Alpha_Moved
        const std::wstring ws1_moved = base + IAO_P(L"\\WS_Alpha_Moved");
        std::filesystem::rename(ws1, ws1_moved);

        // Verified identity suggestion must locate WS_Alpha_Moved
        const auto suggested = ProjectRegistry::findSuggestedWorkspaceByIdentity(ws1, *p1->workspace_identity);
        QVERIFY(suggested.has_value());
        QCOMPARE(*suggested, ws1_moved);

        // Failed / invalid reconnection must preserve previous workspace registration
        std::string err;
        QVERIFY(!reg.reconnectWorkspace(p1->id, ws2, &err).has_value());   // overlaps Beta
        QVERIFY(!reg.reconnectWorkspace(p1->id, src1, &err).has_value());  // overlaps Source
        QVERIFY(!reg.reconnectWorkspace(p1->id, base + IAO_P(L"\\Missing"), &err).has_value());
        QCOMPARE(reg.get(p1->id)->workspace, ws1);

        // Valid reconnection updates workspace and preserves metadata
        const auto reconnected = reg.reconnectWorkspace(p1->id, ws1_moved, &err);
        QVERIFY2(reconnected.has_value(), err.c_str());
        QCOMPARE(reg.get(p1->id)->workspace, ws1_moved);

        MetadataPathUpdate upd;
        upd.kind = "workspace_reconnect";
        upd.old_path = ws1;
        upd.new_path = *reconnected;
        upd.is_dir = true;
        QVERIFY(repo.applyPathUpdates(p1->id, {upd}));

        const auto meta = repo.getProjectAssetMetadataMap(p1->id);
        const std::wstring new_asset_cf = platform::caseFold(ws1_moved + IAO_P(L"\\Enemies\\slime.png"));
        QVERIFY(meta.contains(new_asset_cf));
        QVERIFY(meta.at(new_asset_cf).favorite);
        QVERIFY(meta.at(new_asset_cf).tags.size() == 2);
        QVERIFY(meta.at(new_asset_cf).collection_ids.size() == 1);

        // PreferencesStore persistence for relative Inspector paths
        PreferencesStore pstore(base + IAO_P(L"\\prefs.json"));
        UserPreferences prefs = pstore.load();
        QVERIFY(!prefs.display_relative_paths_in_inspector);
        prefs.display_relative_paths_in_inspector = true;
        QVERIFY(pstore.save(prefs));
        QVERIFY(pstore.load().display_relative_paths_in_inspector);
    }
};

QTEST_MAIN(TestDataLayer)
#include "test_data_layer.moc"
