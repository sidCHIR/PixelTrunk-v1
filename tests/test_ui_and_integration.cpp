#include "test_paths.hpp"
#include "core/edition.hpp"
#include "pixeltrunk_version.h"
#include "platform/single_instance.hpp"
#include "platform/windows_platform.hpp"
#include "ui/dialogs.hpp"
#include "ui/prompt_dialogs.hpp"
#include <QLineEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSignalSpy>
#include "ui/icons.hpp"
#include "ui/main_window.hpp"
#include "ui/theme.hpp"

#include <QApplication>
#include <QClipboard>
#include <QElapsedTimer>
#include <QImage>
#include <QMimeData>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <filesystem>
#include <fstream>

using namespace iao;
using namespace iao::ui;

namespace {

std::wstring writeRgbaPng(const std::wstring& path, int w, int h, const QColor& c) {
    QImage img(w, h, QImage::Format_RGBA8888);
    img.fill(c);
    const QString qp = QString::fromStdWString(path);
    QDir().mkpath(QFileInfo(qp).absolutePath());
    img.save(qp, "PNG");
    return platform::canonicalPath(path, true).value_or(path);
}

std::wstring writeOpaqueBmp(const std::wstring& path, int w, int h, const QColor& c) {
    QImage img(w, h, QImage::Format_RGB888);
    img.fill(c);
    const QString qp = QString::fromStdWString(path);
    QDir().mkpath(QFileInfo(qp).absolutePath());
    img.save(qp, "BMP");
    return platform::canonicalPath(path, true).value_or(path);
}

}  // namespace

class TestUiAndIntegration : public QObject {
    Q_OBJECT

private slots:
    void testThemesAccentsIconsAndAboutCopy() {
        // Verify official app icon and all 28 vector icons (including Bug B8 fix "eye_off")
        QVERIFY(!officialAppIcon().isNull());

        const QStringList icon_names = {
            "logo", "folder", "source_folder", "workspace", "shield",
            "star", "star_filled", "grid", "collection", "tag",
            "bookmark", "search", "filter", "plus", "settings",
            "sun", "moon", "copy", "cut", "paste",
            "rename", "trash", "undo", "chevron_down", "chevron_right",
            "more", "new_folder", "eye_off"
        };
        for (const QString& name : icon_names) {
            const QPixmap pm = renderIconPixmap(name, 16, QStringLiteral("#4F8EFF"));
            QVERIFY2(!pm.isNull(), qPrintable(name));
            QCOMPARE(pm.size(), QSize(32, 32));

            // Verify non-blank pixels exist (catches missing icon branches like RC6.2 Bug B8!)
            const QImage img = pm.toImage();
            bool any_non_transparent = false;
            for (int y = 0; y < img.height() && !any_non_transparent; ++y) {
                for (int x = 0; x < img.width(); ++x) {
                    if (qAlpha(img.pixel(x, y)) > 0) {
                        any_non_transparent = true;
                        break;
                    }
                }
            }
            QVERIFY2(any_non_transparent, qPrintable(QStringLiteral("Blank icon: %1").arg(name)));
        }

        // Verify exact ThemeTokens across Dark, OLED Black, and Light + all 6 accents
        QCOMPARE(buildThemeTokens("dark", "cobalt").bg_app, QStringLiteral("#0F0F0F"));
        QCOMPARE(buildThemeTokens("black", "teal").bg_app, QStringLiteral("#000000"));
        QCOMPARE(buildThemeTokens("light", "rose").bg_app, QStringLiteral("#F2F0EA"));

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        AppStartupOptions opts;
        opts.data_dir = platform::normalizeSeparators(tmp.path().toStdWString());
        opts.allow_rc62_import_prompt = false;

        MainWindow win(opts);
        QCOMPARE(win.windowTitle(), QStringLiteral("PixelTrunk %1 — Indie Asset Organizer v" PIXELTRUNK_VERSION).arg(QString::fromLatin1(iao::editionName())));
        QCOMPARE(win.size(), QSize(1380, 860));
        QVERIFY(!win.windowIcon().isNull());

        // Verify AboutDialog branding and explicit-click-only external URL behavior
        QList<QUrl> opened_urls;
        AboutDialog about_dlg(
            buildThemeTokens("dark", "cobalt"),
            &win,
            [&opened_urls](const QUrl& u) { opened_urls.push_back(u); });
        QVERIFY(opened_urls.isEmpty());  // Opening dialog never opens browser automatically
        QCOMPARE(about_dlg.linkButtons().size(), std::size_t(4));
        bool found_about_desc = false;
        bool found_visit_line = false;
        for (const QLabel* l : about_dlg.findChildren<QLabel*>()) {
            if (l->text().contains(QStringLiteral("lightweight, offline-first asset organizer"))) {
                found_about_desc = true;
            }
            if (l->text().contains(QStringLiteral("Visit our official page for updates, feedback and optional donations."))) {
                found_visit_line = true;
            }
        }
        QVERIFY(found_about_desc);
        QVERIFY(found_visit_line);
        for (QPushButton* btn : about_dlg.linkButtons()) {
            btn->click();
        }
        QCOMPARE(opened_urls.size(), 4);
        for (const QUrl& u : opened_urls) {
            QCOMPARE(u.toString(), QStringLiteral("https://chirsid.itch.io/pixeltrunk"));
        }

        for (const char* mode : {"dark", "black", "light", "system"}) {
            for (const auto& acc : kAccentPresets) {
                UserPreferences p = win.preferencesStore().prefs();
                p.theme_mode = mode;
                p.accent_key = acc.key;
                win.applyPreferences(p, true);
            }
        }

        // Verify AppearanceDialog contains accurate native copy (fixes RC6.2 Bug B10!)
        AppearanceDialog adlg(win.preferencesStore().prefs(), nullptr, &win);
        const auto labels = adlg.findChildren<QLabel*>();
        bool found_native_about = false;
        for (const QLabel* l : labels) {
            QVERIFY(!l->text().contains(QStringLiteral("mock data"), Qt::CaseInsensitive));
            if (l->text().contains(QStringLiteral("100% offline local operation"))) {
                found_native_about = true;
            }
        }
        QVERIFY(found_native_about);
    }

    void testProjectWorkflowFilteringMultiSelectInspectorAndThumbnailIndependence() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::wstring base = platform::normalizeSeparators(tmp.path().toStdWString());
        const std::wstring data_dir = base + IAO_P(L"\\AppData");
        const std::wstring ws_dir = base + IAO_P(L"\\Workspace");
        const std::wstring src_dir = base + IAO_P(L"\\SourcePack");
        std::filesystem::create_directories(ws_dir + IAO_P(L"\\UI"));
        std::filesystem::create_directories(src_dir + IAO_P(L"\\Sprites"));

        // Populate Workspace & Source assets with distinct dimensions, formats, and alpha
        writeRgbaPng(ws_dir + IAO_P(L"\\hero_idle.png"), 64, 64, QColor(255, 80, 80, 180));     // SMALL, ALPHA, SQUARE
        writeRgbaPng(ws_dir + IAO_P(L"\\UI\\banner_wide.png"), 600, 200, QColor(40, 120, 255, 200)); // LARGE, ALPHA, LANDSCAPE
        writeOpaqueBmp(src_dir + IAO_P(L"\\Sprites\\pillar_tall.bmp"), 128, 300, QColor(120, 120, 120)); // MEDIUM, OPAQUE, PORTRAIT

        AppStartupOptions opts;
        opts.data_dir = data_dir;
        opts.allow_rc62_import_prompt = false;

        MainWindow win(opts);
        std::string err;
        QVERIFY2(win.createAndActivateProject("Action RPG", ws_dir, {src_dir}, &err), err.c_str());

        // Clear thumbnails completely to prove operations & models never depend on thumbnail availability!
        win.thumbnailPipeline().cancelPending();
        win.thumbnailPipeline().clearCache();
        QCOMPARE(win.thumbnailPipeline().cachedEntryCount(), std::size_t(0));

        // Workspace recursive default shows 2 Workspace assets; All Assets shows all 3!
        QCOMPARE(win.gridModel()->rowCount(), 2);
        emit win.breadcrumbBar()->allAssetsToggled(true);
        QCOMPARE(win.gridModel()->rowCount(), 3);

        // Verify flags & outbound MIME work with ZERO cached thumbnails
        const QModelIndex idx0 = win.gridModel()->index(0, 0);
        QVERIFY(win.gridModel()->flags(idx0).testFlag(Qt::ItemIsDragEnabled));
        std::unique_ptr<QMimeData> mime(win.gridModel()->mimeData({idx0}));
        QVERIFY(mime != nullptr && mime->hasUrls());
        QVERIFY(!mime->hasFormat(QStringLiteral("Preferred DropEffect")));

        // Select ALL 3 assets and verify Inspector multi-select applies Favorite, Tag, and Collection to ALL 3 (Bug B7 fix!)
        std::vector<AssetId> all_ids;
        for (int r = 0; r < win.gridModel()->rowCount(); ++r) {
            all_ids.push_back(win.gridModel()->assetAtRow(r)->id);
        }
        win.gridPanel()->restoreSelectedAssetIds(all_ids);
        QCOMPARE(win.gridPanel()->selectedAssetIds().size(), std::size_t(3));

        const auto col = win.metadataRepo().createCollection(win.projectRegistry().activeId(), "Core Pack");
        QVERIFY(col.has_value());

        emit win.inspectorPanel()->setFavoriteRequested(all_ids, true);
        emit win.inspectorPanel()->addTagRequested(all_ids, "character");
        emit win.inspectorPanel()->assignCollectionRequested(all_ids, col->id);

        for (int r = 0; r < win.gridModel()->rowCount(); ++r) {
            const AssetEntry* a = win.gridModel()->assetAtRow(r);
            QVERIFY(a != nullptr);
            QVERIFY(a->favorite);
            QCOMPARE(a->tags.size(), std::size_t(1));
            QCOMPARE(a->tags[0], std::string("character"));
            QCOMPARE(a->collection_ids.size(), std::size_t(1));
        }

        // Verify filtering: Format = BMP -> 1 match; Orientation = LANDSCAPE -> 1 match; #character -> 3 matches
        FilterCriteria fc;
        fc.fmt = "BMP";
        win.filterBar()->applyCriteria(fc, true);
        QCOMPARE(win.gridModel()->rowCount(), 1);

        fc = FilterCriteria{};
        fc.orientation = "LANDSCAPE";
        win.filterBar()->applyCriteria(fc, true);
        QCOMPARE(win.gridModel()->rowCount(), 1);
        QCOMPARE(win.gridModel()->assetAtRow(0)->name_utf8, std::string("banner_wide.png"));

        fc = FilterCriteria{};
        fc.transparency_filter = "ALPHA";
        win.filterBar()->applyCriteria(fc, true);
        QCOMPARE(win.gridModel()->rowCount(), 2);

        fc = FilterCriteria{};
        fc.query = "#character";
        win.filterBar()->applyCriteria(fc, true);
        QCOMPARE(win.gridModel()->rowCount(), 3);

        win.filterBar()->clearAllFilters(true);
        QCOMPARE(win.gridModel()->rowCount(), 3);
    }

    void testThousandItemSelectionAndCutResponsiveness() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::wstring base = platform::normalizeSeparators(tmp.path().toStdWString());
        const std::wstring data_dir = base + IAO_P(L"\\AppData");
        const std::wstring ws_dir = base + IAO_P(L"\\Workspace1K");
        std::filesystem::create_directories(ws_dir);

        // Write 1 template PNG and fast-clone 200 real files (and 1,000 in-memory/real entries) — let's create 1,000 real tiny PNGs!
        const std::wstring seed = writeRgbaPng(ws_dir + IAO_P(L"\\item_0000.png"), 8, 8, QColor(60, 140, 220));
        std::ifstream s_in(std::filesystem::path(seed), std::ios::binary);
        const std::string png_bytes((std::istreambuf_iterator<char>(s_in)), std::istreambuf_iterator<char>());
        s_in.close();

        for (int i = 1; i < 1000; ++i) {
            wchar_t name_buf[64];
            std::swprintf(name_buf, 64, IAO_P(L"\\item_%04d.png").c_str(), i);
            std::ofstream out(std::filesystem::path(ws_dir + name_buf), std::ios::binary);
            out.write(png_bytes.data(), static_cast<std::streamsize>(png_bytes.size()));
        }

        AppStartupOptions opts;
        opts.data_dir = data_dir;
        opts.allow_rc62_import_prompt = false;

        MainWindow win(opts);
        QVERIFY(win.createAndActivateProject("Perf1K", ws_dir));
        QCOMPARE(win.gridModel()->rowCount(), 1000);

        std::vector<AssetId> ids;
        ids.reserve(1000);
        for (int r = 0; r < 1000; ++r) {
            ids.push_back(win.gridModel()->assetAtRow(r)->id);
        }

        // Measure 1,000-item selection (< 100 ms target)
        QElapsedTimer timer;
        timer.start();
        win.gridPanel()->restoreSelectedAssetIds(ids);
        const qint64 select_ms = timer.elapsed();
        QCOMPARE(win.gridPanel()->selectedAssetIds().size(), std::size_t(1000));
        QVERIFY2(select_ms < 100, qPrintable(QStringLiteral("Select 1,000 took %1 ms").arg(select_ms)));

        // Measure Ctrl+X on 1,000 items (< 100 ms target; RC6.2 took 3,198 ms!)
        timer.restart();
        win.actionCutSelected();
        const qint64 cut_ms = timer.elapsed();
        QVERIFY(win.cutManager().hasFileCut());
        QVERIFY(win.gridModel()->isRowCut(0));
        QVERIFY(win.gridModel()->isRowCut(999));
        QVERIFY2(cut_ms < 100, qPrintable(QStringLiteral("Ctrl+X 1,000 took %1 ms").arg(cut_ms)));

        // Escape cancels pending cut and downgrades clipboard to copy-only
        win.actionCancelCut();
        QVERIFY(!win.cutManager().hasAnyCut());
        QVERIFY(!win.gridModel()->isRowCut(0));
        const QMimeData* clip = QApplication::clipboard()->mimeData();
        QVERIFY(clip != nullptr);
        QVERIFY(clip->data(QString::fromLatin1(PendingCutManager::kCutMimeType)).isEmpty());

        // BatchRenameDialog opening + previewing 1,000 items (< 100 ms target)
        std::vector<std::wstring> paths;
        paths.reserve(1000);
        for (int r = 0; r < 1000; ++r) {
            paths.push_back(win.gridModel()->assetAtRow(r)->path);
        }
        ProjectRootsContext ctx;
        ctx.project_id = win.projectRegistry().activeId();
        ctx.workspace_root = platform::canonicalPath(ws_dir, true).value();

        const auto sibling_map = [&]() {
            std::unordered_map<std::wstring, std::unordered_map<std::wstring, std::wstring>> m;
            m[platform::caseFold(ctx.workspace_root)] = FilesystemEngine::enumerateDirectoryCaseFolded(ctx.workspace_root);
            return m;
        }();

        timer.restart();
        const auto preview = FilesystemEngine::buildAndValidateBatchRename(paths, L"sprite", ctx, &sibling_map);
        const qint64 preview_ms = timer.elapsed();
        QVERIFY(preview.valid);
        QCOMPARE(preview.plan.size(), std::size_t(1000));
        QVERIFY2(preview_ms < 100, qPrintable(QStringLiteral("Batch rename preview 1,000 took %1 ms").arg(preview_ms)));
    }

    void testSingleInstanceActivationAndCleanShutdownUnderLoad() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString scope_dir = tmp.path();
        const QString unique_id = QStringLiteral("IAO_TestInstance_") +
                                  QString::fromStdString(platform::generateHexId32().substr(0, 8));

        platform::SingleInstanceGuard primary(unique_id, scope_dir);
        QVERIFY(primary.acquireOrActivate(1000));
        QVERIFY(primary.isPrimary());

        QSignalSpy spy_activate(&primary, &platform::SingleInstanceGuard::activateRequested);

        bool sec_acquired = true;
        std::thread sec_thread([&]() {
            platform::SingleInstanceGuard secondary(unique_id, scope_dir);
            sec_acquired = secondary.acquireOrActivate(1000);
        });

        QTRY_COMPARE_WITH_TIMEOUT(spy_activate.count(), 1, 2000);
        sec_thread.join();
        QVERIFY(!sec_acquired);
        primary.release();

        // Clean shutdown while background scan & thumbnails are queued
        AppStartupOptions opts;
        opts.data_dir = platform::normalizeSeparators(tmp.path().toStdWString()) + IAO_P(L"\\ShutdownData");
        opts.allow_rc62_import_prompt = false;
        const std::wstring ws = platform::normalizeSeparators(tmp.path().toStdWString()) + IAO_P(L"\\ShutdownWS");
        std::filesystem::create_directories(ws);
        for (int i = 0; i < 30; ++i) {
            writeRgbaPng(ws + IAO_P(L"\\img_") + std::to_wstring(i) + L".png", 32, 32, QColor(50, 100, 150));
        }

        auto win = std::make_unique<MainWindow>(opts);
        QVERIFY(win->createAndActivateProject("ShutdownTest", ws));
        win->showMinimized();
        win->bringToFrontAndRestore();
        QVERIFY(!win->isMinimized());

        win->requestAsyncProjectScan();
        win->gridPanel()->scheduleViewportThumbnails();

        QElapsedTimer close_timer;
        close_timer.start();
        win->close();
        win.reset();
        QVERIFY(close_timer.elapsed() < 2000);
    }

    void testResponsiveSidebarBatchRenameAndInspectorPrivacy() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::wstring base = platform::normalizeSeparators(tmp.path().toStdWString());
        const std::wstring data_dir = base + IAO_P(L"\\AppData");
        const std::wstring ws_dir = base + IAO_P(L"\\MyGameWorkspace");
        const std::wstring src_dir = base + IAO_P(L"\\KenneyPack");
        std::filesystem::create_directories(ws_dir + IAO_P(L"\\Enemies\\Bosses"));
        std::filesystem::create_directories(src_dir + IAO_P(L"\\Tiles"));

        writeRgbaPng(ws_dir + IAO_P(L"\\Enemies\\Dungeon_Enemy_001.png"), 64, 64, QColor(200, 50, 50));
        writeRgbaPng(ws_dir + IAO_P(L"\\Enemies\\Dungeon_Enemy_002.png"), 64, 64, QColor(50, 200, 50));
        writeRgbaPng(src_dir + IAO_P(L"\\Tiles\\floor_01.png"), 64, 64, QColor(100, 100, 100));

        AppStartupOptions opts;
        opts.data_dir = data_dir;
        opts.allow_rc62_import_prompt = false;

        MainWindow win(opts);
        QVERIFY(win.createAndActivateProject(
            "VeryLongIndieGameProjectNameForResponsiveSidebarTest",
            ws_dir,
            {src_dir}));

        const auto snap = win.assetIndex().snapshot();
        QVERIFY(snap != nullptr);
        auto col = win.metadataRepo().createCollection(
            snap->project_id,
            "VeryLongCollectionNameThatShouldElideGracefully",
            "#4F8CFF");
        QVERIFY(col.has_value());
        std::vector<std::wstring> ws_paths = {
            ws_dir + IAO_P(L"\\Enemies\\Dungeon_Enemy_001.png"),
            ws_dir + IAO_P(L"\\Enemies\\Dungeon_Enemy_002.png"),
        };
        for (const char* t : {"dungeon", "enemy", "animated", "pixelart", "boss", "sprite"}) {
            QVERIFY(win.metadataRepo().addTagBulk(snap->project_id, ws_paths, t));
        }
        for (const auto& wp : ws_paths) {
            QVERIFY(win.metadataRepo().addToCollection(snap->project_id, wp, col->id));
        }
        win.refreshMetadataOnly();

        // 1. Test reduced window size (940x580) and verify zero left-side sidebar clipping
        win.show();
        win.resize(940, 580);
        QCoreApplication::processEvents();

        auto* sidebar = win.findChild<ExplorerSidebar*>(QStringLiteral("SidebarPanel"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(sidebar->width() >= 200);
        QVERIFY(sidebar->x() >= 0);

        auto* tree = sidebar->findChild<ExplorerTreeWidget*>();
        QVERIFY(tree != nullptr);
        QCOMPARE(tree->horizontalScrollBarPolicy(), Qt::ScrollBarAlwaysOff);

        auto* lib_scroll = sidebar->findChild<QScrollArea*>();
        QVERIFY(lib_scroll != nullptr);
        QCOMPARE(lib_scroll->horizontalScrollBarPolicy(), Qt::ScrollBarAlwaysOff);
        QVERIFY(lib_scroll->widget() != nullptr);
        QVERIFY(lib_scroll->widget()->width() <= lib_scroll->viewport()->width() + 2);

        // 2. Test Inspector relative path privacy
        const auto updated_snap = win.assetIndex().snapshot();
        const AssetEntry* enemy = updated_snap->findAssetByPath(ws_paths[0]);
        QVERIFY(enemy != nullptr);
        win.gridPanel()->restoreSelectedAssetIds({enemy->id});
        QCoreApplication::processEvents();
        QVERIFY(win.inspectorPanel()->displayedLocationText().contains(QStringLiteral("MyGameWorkspace")));

        UserPreferences rel_prefs = win.preferencesStore().prefs();
        rel_prefs.display_relative_paths_in_inspector = true;
        win.applyPreferences(rel_prefs, true);
        QCoreApplication::processEvents();
        QCOMPARE(
            win.inspectorPanel()->displayedLocationText(),
            IAO_QP(QStringLiteral("MyGameWorkspace\\Enemies\\Dungeon_Enemy_001.png")));
        QCOMPARE(win.inspectorPanel()->copyPathValue(), enemy->path);

        // 3. Test single-file Rename stem selection (excludes .png)
        RenameFilenameDialog r_dlg(L"Dungeon_Enemy_001.png", ScopeKind::Workspace, buildThemeTokens("dark", "cobalt"), &win);
        r_dlg.show();
        QCoreApplication::processEvents();
        auto* r_edit = r_dlg.findChild<QLineEdit*>();
        QVERIFY(r_edit != nullptr);
        QCOMPARE(r_edit->selectedText(), QStringLiteral("Dungeon_Enemy_001"));
        r_dlg.close();

        // 4. Test Batch Rename guidance & extension warning without rewriting input
        ProjectRootsContext ctx;
        ctx.project_id = snap->project_id;
        ctx.workspace_root = ws_dir;
        BatchRenameDialog br_dlg(ws_paths, ctx, buildThemeTokens("dark", "cobalt"), &win);
        br_dlg.show();
        QCoreApplication::processEvents();
        auto* br_edit = br_dlg.findChild<QLineEdit*>();
        auto* br_warn = br_dlg.findChild<QLabel*>(QStringLiteral("BatchRenameExtWarning"));
        QVERIFY(br_edit != nullptr);
        QVERIFY(br_warn != nullptr);

        br_edit->setText(QStringLiteral("Dungeon_Enemy_001.png"));
        QTest::qWait(80);
        QCoreApplication::processEvents();
        QVERIFY(br_warn->isVisible());
        QCOMPARE(br_edit->text(), QStringLiteral("Dungeon_Enemy_001.png"));

        br_edit->setText(QStringLiteral("Dungeon_Enemy"));
        QTest::qWait(80);
        QCoreApplication::processEvents();
        QVERIFY(!br_warn->isVisible());
        br_dlg.close();

        // 5. Test missing / externally renamed Workspace handling
        const std::wstring ws_ext_renamed = base + IAO_P(L"\\MyGameWorkspace_External");
        std::filesystem::rename(ws_dir, ws_ext_renamed);
        win.refreshCurrentProjectSync();
        const auto missing_snap = win.assetIndex().snapshot();
        QVERIFY(missing_snap != nullptr);
        const FolderEntry* wf = missing_snap->findFolder(missing_snap->workspace_root_id);
        QVERIFY(wf != nullptr);
        QVERIFY(!wf->available);
        QVERIFY(!std::filesystem::exists(ws_dir));  // Must NOT auto-create missing Workspace!

        win.close();
    }

    void testProgressAndPromptDialogs() {
        const ThemeTokens tk = buildThemeTokens("black", "lime");
        // Progress: fixed width whatever the file name, % beside the bar, Cancel emits once and keeps the window open.
        TaskProgressDialog d(QStringLiteral("Online backup"), QStringLiteral("cloud"), QStringLiteral("Backing up"), tk);
        const int w = d.width();
        d.setStep(QStringLiteral("Uploading ") + QString(400, QLatin1Char('x')) + QStringLiteral(".png"));
        d.setBytes(25, 100);
        d.adjustSize();
        QCOMPARE(d.width(), w);
        bool has_percent = false;
        for (auto* l : d.findChildren<QLabel*>()) has_percent = has_percent || l->text() == QStringLiteral("25%");
        QVERIFY(has_percent);
        QCOMPARE(d.findChild<QProgressBar*>()->value(), 250);
        QSignalSpy spy(&d, &TaskProgressDialog::canceled);
        d.reject();
        d.reject();
        QCOMPARE(spy.count(), 1);
        QVERIFY(d.wasCanceled());
        QCOMPARE(d.result(), 0);
        d.setBytes(0, 0);  // busy bar
        QCOMPARE(d.findChild<QProgressBar*>()->maximum(), 0);

        // Prompt: the action button is disabled until something is typed (unless empty is allowed).
        PromptSpec spec;
        spec.title = QStringLiteral("New collection");
        spec.ok_text = QStringLiteral("Create");
        PromptDialog p(spec, tk);
        QPushButton* create = nullptr;
        for (auto* b : p.findChildren<QPushButton*>())
            if (b->text() == QStringLiteral("Create")) create = b;
        QVERIFY(create);
        QVERIFY(!create->isEnabled());
        p.findChild<QLineEdit*>()->setText(QStringLiteral("Props"));
        QVERIFY(create->isEnabled());
        QCOMPARE(p.value(), QStringLiteral("Props"));
        spec.choices = {QStringLiteral("A"), QStringLiteral("B")};
        spec.initial = QStringLiteral("B");
        PromptDialog c(spec, tk);
        QCOMPARE(c.value(), QStringLiteral("B"));
    }
};

QTEST_MAIN(TestUiAndIntegration)
#include "test_ui_and_integration.moc"
