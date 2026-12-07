// Regression tests for the v1.1 bug-fix pass (Phase 1). Each test names the defect it locks down.
#include "test_paths.hpp"
#include "core/asset_index.hpp"
#include "core/directory_scanner.hpp"
#include "core/filesystem_engine.hpp"
#include "core/filesystem_watcher.hpp"
#include "core/header_probe_service.hpp"
#include "core/project_registry.hpp"
#include "core/thumbnail_pipeline.hpp"
#include "platform/windows_platform.hpp"
#include "ui/main_window.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "platform/win32_compat.hpp"

#include <QApplication>
#include <QBuffer>
#include <QElapsedTimer>
#include <QImage>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <QtTest>

#include <algorithm>
#include <filesystem>
#include <fstream>

using namespace iao;
using namespace iao::ui;

namespace {

std::wstring base(const QTemporaryDir& tmp) {
    return platform::normalizeSeparators(tmp.path().toStdWString());
}

void writePng(const std::wstring& path, int w, int h, bool alpha = true) {
    std::filesystem::create_directories(std::filesystem::path(path).parent_path());
    QImage img(w, h, alpha ? QImage::Format_ARGB32 : QImage::Format_RGB32);
    img.fill(alpha ? QColor(10, 200, 90, 128) : QColor(200, 10, 90));
    QVERIFY(img.save(QString::fromStdWString(path), "PNG"));
}

std::string readAll(const std::wstring& path) {
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void writeBytes(const std::wstring& path, const std::string& bytes) {
    std::filesystem::create_directories(std::filesystem::path(path).parent_path());
    std::ofstream out(std::filesystem::path(path), std::ios::binary);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

AppStartupOptions optionsFor(const std::wstring& data_dir) {
    AppStartupOptions o;
    o.data_dir = data_dir;
    o.allow_rc62_import_prompt = false;
    return o;
}

}  // namespace

class TestRegressions : public QObject {
    Q_OBJECT

private slots:
    // BUG: name sort was plain lexicographic, so frame_10 sorted before frame_2.
    void naturalSortOrdersNumberedSequences() {
        std::vector<std::string> names = {"frame_10.png", "frame_2.png", "frame_1.png", "frame_002.png",
                                          "frame_100.png", "a.png", "b10.png", "b9.png"};
        std::sort(names.begin(), names.end(), [](const std::string& a, const std::string& b) {
            return makeNaturalSortKey(a) < makeNaturalSortKey(b);
        });
        const auto pos = [&](const char* n) {
            return std::find(names.begin(), names.end(), std::string(n)) - names.begin();
        };
        QVERIFY(pos("frame_1.png") < pos("frame_2.png"));
        QVERIFY(pos("frame_2.png") < pos("frame_10.png"));
        QVERIFY(pos("frame_10.png") < pos("frame_100.png"));
        QVERIFY(pos("b9.png") < pos("b10.png"));
        QCOMPARE(makeNaturalSortKey("frame_002"), makeNaturalSortKey("frame_2"));
        QCOMPARE(std::string(imageFormatLabel(ImageFormat::Unknown)), std::string("IMG"));
    }

    // BUG: the scanner only kept results from a single-threaded walk and had no record of what it skipped.
    // Now: parallel walk, deterministic order, every folder captured.
    void parallelScanIsCompleteAndDeterministic() {
        QTemporaryDir tmp;
        const std::wstring root = base(tmp) + IAO_P(L"\\WS");
        int expected_assets = 0;
        for (int a = 0; a < 6; ++a) {
            for (int b = 0; b < 5; ++b) {
                const std::wstring dir = root + IAO_P(L"\\pack_") + std::to_wstring(a) + IAO_P(L"\\sub_") + std::to_wstring(b) + IAO_P(L"\\deep");
                writePng(dir + IAO_P(L"\\tile.png"), 4, 4);
                ++expected_assets;
            }
        }
        std::filesystem::create_directories(root + IAO_P(L"\\empty_folder\\nested_empty"));

        std::vector<ScannedFolderRaw> f1, f2;
        std::vector<ScannedAssetRaw> a1, a2;
        ScanDiagnostics d1;
        DirectoryScanner::scanRootTree(root, ScopeKind::Workspace, f1, a1, false, nullptr, &d1);
        DirectoryScanner::scanRootTree(root, ScopeKind::Workspace, f2, a2, false, nullptr, nullptr);
        QCOMPARE(static_cast<int>(a1.size()), expected_assets);
        // root + 6 packs + 30 subs + 30 deep + empty_folder + nested_empty
        QCOMPARE(f1.size(), std::size_t(1 + 6 + 30 + 30 + 2));
        QVERIFY(d1.empty());
        QCOMPARE(f1.size(), f2.size());
        for (std::size_t i = 0; i < f1.size(); ++i) QCOMPARE(f1[i].path, f2[i].path);
        for (std::size_t i = 0; i < a1.size(); ++i) QCOMPARE(a1[i].path, a2[i].path);
    }

    // BUG: an unreadable folder made its whole subtree vanish silently. It must now be reported.
    void unreadableFolderIsReportedNotHidden() {
        QTemporaryDir tmp;
        const std::wstring root = base(tmp) + IAO_P(L"\\WS");
        writePng(root + IAO_P(L"\\ok\\a.png"), 4, 4);
        writePng(root + IAO_P(L"\\locked\\b.png"), 4, 4);
        const std::wstring locked = root + IAO_P(L"\\locked");

        // Deny listing to everyone (works on NTFS; under Wine it maps to unix permissions).
        bool denied = false;
        {
            QProcess icacls;
            icacls.start(QStringLiteral("icacls.exe"),
                         {QString::fromStdWString(locked), QStringLiteral("/deny"), QStringLiteral("*S-1-1-0:(RD)")});
            denied = icacls.waitForFinished(5000) && icacls.exitCode() == 0;
        }
        if (!denied || platform::enumerateDirectoryEntries(locked).has_value()) {
            QProcess::execute(QStringLiteral("icacls.exe"),
                              {QString::fromStdWString(locked), QStringLiteral("/remove:d"), QStringLiteral("*S-1-1-0")});
            QSKIP("Cannot create an unreadable folder in this environment.");
        }
        std::vector<ScannedFolderRaw> f;
        std::vector<ScannedAssetRaw> a;
        ScanDiagnostics d;
        DirectoryScanner::scanRootTree(root, ScopeKind::Workspace, f, a, false, nullptr, &d);
        QProcess::execute(QStringLiteral("icacls.exe"),
                          {QString::fromStdWString(locked), QStringLiteral("/remove:d"), QStringLiteral("*S-1-1-0")});
        QCOMPARE(d.unreadable_dirs.size(), std::size_t(1));
        QVERIFY(platform::equalsOrdinalIgnoreCase(d.unreadable_dirs[0], platform::canonicalPath(locked, true).value()));
        QCOMPARE(a.size(), std::size_t(1));
    }

    // BUG: all reparse points were treated as links. OneDrive/Cloud Files placeholders, deduplicated and
    // WOF-compressed files carry FILE_ATTRIBUTE_REPARSE_POINT too, so whole OneDrive trees disappeared.
    void onlyNameSurrogateReparseTagsAreLinks() {
        QVERIFY(platform::isLinkReparseTag(IO_REPARSE_TAG_SYMLINK));
        QVERIFY(platform::isLinkReparseTag(IO_REPARSE_TAG_MOUNT_POINT));  // junctions
        QVERIFY(platform::isLinkReparseTag(0x8000001BU));                // AppExecLink
        QVERIFY(!platform::isLinkReparseTag(0x9000001AU));               // IO_REPARSE_TAG_CLOUD (OneDrive)
        QVERIFY(!platform::isLinkReparseTag(0x9000601AU));               // IO_REPARSE_TAG_CLOUD_6
        QVERIFY(!platform::isLinkReparseTag(0x80000013U));               // IO_REPARSE_TAG_DEDUP
        QVERIFY(!platform::isLinkReparseTag(0x80000017U));               // IO_REPARSE_TAG_WOF
        QVERIFY(!platform::isLinkReparse(FILE_ATTRIBUTE_DIRECTORY, IO_REPARSE_TAG_SYMLINK));  // no reparse bit
        QVERIFY(platform::isOnlineOnlyPlaceholder(0x00400000U));  // FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS
        QVERIFY(platform::isOnlineOnlyPlaceholder(FILE_ATTRIBUTE_OFFLINE));
        QVERIFY(!platform::isOnlineOnlyPlaceholder(FILE_ATTRIBUTE_ARCHIVE | FILE_ATTRIBUTE_REPARSE_POINT));
    }

    // Links are still never followed, but they are now reported in the scan diagnostics.
    void linkedFoldersAreSkippedAndReported() {
        QTemporaryDir tmp;
        const std::wstring root = base(tmp) + IAO_P(L"\\WS");
        const std::wstring outside = base(tmp) + IAO_P(L"\\Outside");
        writePng(root + IAO_P(L"\\inside.png"), 4, 4);
        writePng(outside + IAO_P(L"\\escaped.png"), 4, 4);
        const std::wstring link = root + IAO_P(L"\\LinkedFolder");
#ifdef _WIN32
        const bool made = CreateSymbolicLinkW(link.c_str(), outside.c_str(),
                                              SYMBOLIC_LINK_FLAG_DIRECTORY | 0x2 /*ALLOW_UNPRIVILEGED_CREATE*/) != 0;
        if (!made) {
            QProcess mk;
            mk.start(QStringLiteral("cmd.exe"), {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
                                                 QString::fromStdWString(link), QString::fromStdWString(outside)});
            mk.waitForFinished(5000);
        }
#else
        std::error_code ec;
        std::filesystem::create_directory_symlink(outside, link, ec);
#endif
        if (!platform::pathIsLink(link)) QSKIP("Cannot create a directory link in this environment.");

        std::vector<ScannedFolderRaw> f;
        std::vector<ScannedAssetRaw> a;
        ScanDiagnostics d;
        DirectoryScanner::scanRootTree(root, ScopeKind::Workspace, f, a, false, nullptr, &d);
        QCOMPARE(a.size(), std::size_t(1));
        QCOMPARE(d.skipped_links.size(), std::size_t(1));
        RemoveDirectoryW(link.c_str());
    }

    // BUG: JPEG dimensions were only found when the frame header was within the first 4 KB. Exports with
    // EXIF/XMP/ICC blocks (common from cameras, Photoshop, Krita) showed no dimensions and failed filters.
    void jpegProbeWalksPastLargeMetadataSegments() {
        QTemporaryDir tmp;
        QImage img(321, 123, QImage::Format_RGB32);
        img.fill(QColor(30, 60, 90));
        QByteArray jpg;
        {
            QBuffer b(&jpg);
            b.open(QIODevice::WriteOnly);
            QVERIFY(img.save(&b, "JPG"));
        }
        // Insert a 40 KB APP1 segment right after SOI.
        QByteArray app1;
        app1.append(char(0xFF)).append(char(0xE1));
        const int payload = 40000;
        app1.append(char(((payload + 2) >> 8) & 0xFF)).append(char((payload + 2) & 0xFF));
        app1.append(QByteArray("Exif\0\0", 6));
        app1.append(QByteArray(payload - 6, 'x'));
        jpg.insert(2, app1);
        const std::wstring path = base(tmp) + IAO_P(L"\\photo_with_exif.jpg");
        writeBytes(path, std::string(jpg.constData(), static_cast<std::size_t>(jpg.size())));

        const auto r = DirectoryScanner::probeImageHeaderFast(path);
        QVERIFY(r.ok);
        QCOMPARE(r.width, 321u);
        QCOMPARE(r.height, 123u);
    }

    // BUG: every thumbnail batch deep-copied the whole IndexSnapshot on the GUI thread.
    void decodedPatchesRefineSnapshotInPlace() {
        QTemporaryDir tmp;
        const std::wstring root = base(tmp) + IAO_P(L"\\WS");
        writePng(root + IAO_P(L"\\a.png"), 40, 20);
        std::vector<ScannedFolderRaw> f;
        std::vector<ScannedAssetRaw> a;
        DirectoryScanner::scanRootTree(root, ScopeKind::Workspace, f, a, false, nullptr);
        AssetIndex index;
        auto snap = index.rebuildFromScan("p", "P", f, a, {}, {}, {}, {});
        QCOMPARE(snap->assets.size(), std::size_t(1));
        const AssetEntry& e = snap->assets[0];
        QCOMPARE(e.width.load(), 0u);
        const auto gen = snap->generation;

        AssetIndex::DecodedMetaPatch p;
        p.asset_id = e.id;
        p.path_cf = e.path_cf;
        p.width = 40;
        p.height = 20;
        p.fmt = ImageFormat::PNG;
        p.has_alpha = true;
        p.identity = e.identity;
        const auto ids = index.applyDecodedMetadataPatches({p});
        QCOMPARE(ids.size(), std::size_t(1));
        QVERIFY(index.snapshot().get() == snap.get());  // no copy
        QCOMPARE(index.snapshot()->generation, gen);
        QCOMPARE(e.width.load(), 40u);
        QCOMPARE(e.height.load(), 20u);
        QVERIFY(e.has_alpha.load());

        // A result decoded from a different file object (file replaced meanwhile) is ignored.
        AssetIndex::DecodedMetaPatch stale = p;
        stale.width = 999;
        stale.identity.file_id_low ^= 0xFFFF;
        QVERIFY(index.applyDecodedMetadataPatches({stale}).empty());
        QCOMPARE(e.width.load(), 40u);
    }

    // BUG: only the first 256 files were header-probed; the rest were probed synchronously on the GUI
    // thread whenever a dimension/alpha filter was active, and failing files were re-probed forever.
    void headerProbeServiceCoversWholeLibraryAndMarksFailures() {
        QTemporaryDir tmp;
        const std::wstring root = base(tmp) + IAO_P(L"\\WS");
        writePng(root + IAO_P(L"\\seed.png"), 12, 34);
        const std::string bytes = readAll(root + IAO_P(L"\\seed.png"));
        for (int i = 0; i < 600; ++i) writeBytes(root + IAO_P(L"\\bulk\\img_") + std::to_wstring(i) + L".png", bytes);
        writeBytes(root + IAO_P(L"\\broken.png"), "not really a png at all");

        std::vector<ScannedFolderRaw> f;
        std::vector<ScannedAssetRaw> a;
        DirectoryScanner::scanRootTree(root, ScopeKind::Workspace, f, a, false, nullptr);
        AssetIndex index;
        auto snap = index.rebuildFromScan("p", "P", f, a, {}, {}, {}, {});
        QCOMPARE(snap->assets.size(), std::size_t(602));

        HeaderProbeService svc(index, 2);
        QSignalSpy spy(&svc, &HeaderProbeService::headersUpdated);
        svc.probeMissing(*snap);
        QTRY_VERIFY_WITH_TIMEOUT(svc.isIdle(), 20000);
        QTRY_VERIFY_WITH_TIMEOUT(spy.count() > 0, 2000);

        int probed = 0;
        for (const auto& e : snap->assets) {
            QVERIFY(e.header_probed.load());
            if (e.name == L"broken.png") {
                QCOMPARE(e.width.load(), 0u);
            } else {
                QCOMPARE(e.width.load(), 12u);
                QCOMPARE(e.height.load(), 34u);
                ++probed;
            }
        }
        QCOMPARE(probed, 601);
        // Nothing left to do: a second request queues no work (failures are not retried).
        svc.probeMissing(*snap);
        QCOMPARE(svc.pendingCount(), std::size_t(0));
    }

    // BUG: QImageReader's 128 MB allocation limit made large atlases (e.g. 6000x6000) "Unsupported".
    void largeAtlasDecodesWithinBudget() {
        QTemporaryDir tmp;
        const std::wstring path = base(tmp) + IAO_P(L"\\atlas_6000.png");
        {
            QImage big(6000, 6000, QImage::Format_ARGB32);
            big.fill(QColor(20, 40, 60, 200));
            QVERIFY(big.save(QString::fromStdWString(path), "PNG"));
        }
        ThumbnailRequest req;
        req.path = path;
        req.bucket_px = 256;
        req.size_bytes = std::filesystem::file_size(path);
        const auto item = ThumbnailPipeline::decodeThumbnailSafe(req);
        QVERIFY2(!item.decode_failed, item.error_text.c_str());
        QCOMPARE(item.orig_width, 6000u);
        QVERIFY(std::max(item.image.width(), item.image.height()) <= 256);
    }

    // BUG: projects.json (with FlushFileBuffers) was rewritten on every folder click.
    void viewStateIsPersistedLazily() {
        QTemporaryDir tmp;
        const std::wstring data = base(tmp) + IAO_P(L"\\Data");
        std::filesystem::create_directories(data);
        std::filesystem::create_directories(base(tmp) + IAO_P(L"\\WS\\Sub"));
        ProjectRegistry reg(data + IAO_P(L"\\projects.json"));
        auto created = reg.create("P", base(tmp) + IAO_P(L"\\WS"));
        QVERIFY(created.has_value());
        const std::string before = readAll(data + IAO_P(L"\\projects.json"));

        reg.updateViewDeferred(created->id, "workspace", base(tmp) + IAO_P(L"\\WS\\Sub"));
        QVERIFY(reg.hasPendingView());
        QCOMPARE(readAll(data + IAO_P(L"\\projects.json")), before);  // nothing written yet

        QVERIFY(reg.flushPendingView());
        QVERIFY(!reg.hasPendingView());
        ProjectRegistry reread(data + IAO_P(L"\\projects.json"));
        QVERIFY(reread.load());
        QVERIFY(platform::equalsOrdinalIgnoreCase(reread.get(created->id)->last_folder,
                                                  platform::normalizeSeparators(base(tmp) + IAO_P(L"\\WS\\Sub"))));
    }

    // BUG: exported CSV cells starting with = + - @ were evaluated as formulas by spreadsheet apps.
    void csvExportNeutralizesFormulaCells() {
        QTemporaryDir tmp;
        AssetEntry e;
        e.name = L"=HYPERLINK(\"x\").png";
        e.name_utf8 = platform::wideToUtf8(e.name);
        e.path = base(tmp) + IAO_P(L"\\") + e.name;
        e.width = 1;
        e.height = 1;
        const std::wstring out = base(tmp) + IAO_P(L"\\export.csv");
        QVERIFY(FilesystemEngine::exportAssetsCsv({e}, out));
        const std::string csv = readAll(out);
        QVERIFY(csv.find("\"'=HYPERLINK(") != std::string::npos);
    }

    // BUG: changes made while an operation was running were discarded when the watcher resumed.
    void watcherResumeKeepsChangesFromSuppressedWindow() {
        QTemporaryDir tmp;
        const std::wstring ws = base(tmp);
        FilesystemWatcher watcher(nullptr, 60);
        int changes = 0;
        connect(&watcher, &FilesystemWatcher::changed, [&]() { ++changes; });
        watcher.setWatchRoots({ws});
        QTest::qWait(100);
        watcher.suppress();
        writePng(ws + IAO_P(L"\\during_operation.png"), 4, 4);
        QTest::qWait(200);
        QCOMPARE(changes, 0);
        watcher.resume(true);
        QTRY_VERIFY_WITH_TIMEOUT(changes >= 1, 3000);
        watcher.stop();
    }

    // BUG: a root whose watch failed (folder deleted, drive unplugged) was never watched again, and roots
    // that were missing when the project opened (external drive not plugged in) were never watched at all.
    void watcherRecoversWhenRootComesBack() {
        QTemporaryDir tmp;
        const std::wstring ws = base(tmp) + IAO_P(L"\\Removable");
        FilesystemWatcher watcher(nullptr, 60);
        QStringList seen;
        connect(&watcher, &FilesystemWatcher::changedPaths, [&](const QStringList& p, bool) { seen << p; });

        // 1. Root absent when watching starts ("drive not plugged in").
        watcher.setWatchRoots({ws});
        QTest::qWait(300);
        QVERIFY(seen.isEmpty());

        // 2. It appears: reported within the retry interval and armed.
        std::filesystem::create_directories(ws);
        QTRY_VERIFY_WITH_TIMEOUT(!seen.isEmpty(), 12000);
        seen.clear();
        writePng(ws + IAO_P(L"\\after_reconnect.png"), 4, 4);
        QTRY_VERIFY_WITH_TIMEOUT(!seen.isEmpty(), 4000);
        seen.clear();

        // 3. It vanishes while watched. Real Windows reports this through the failed watch or the health check;
        //    environments that keep a delete-pending folder visible until the handle closes cannot express it.
        std::error_code ec;
        std::filesystem::remove_all(ws, ec);
        if (GetFileAttributesW(ws.c_str()) != INVALID_FILE_ATTRIBUTES) {
            watcher.stop();
            QSKIP("Platform keeps delete-pending folders visible; vanish-while-watched not observable here.");
        }
        QTRY_VERIFY_WITH_TIMEOUT(!seen.isEmpty(), 12000);
        watcher.stop();
    }

    // BUG: after a rescan FolderIds are renumbered; the window kept the old numeric id and could jump to a
    // different folder when a sibling was added. Navigation must follow the folder by path.
    void navigationFollowsFolderPathAcrossRescans() {
        QTemporaryDir tmp;
        const std::wstring ws = base(tmp) + IAO_P(L"\\WS");
        writePng(ws + IAO_P(L"\\Monsters\\slime.png"), 8, 8);
        writePng(ws + IAO_P(L"\\Zombies\\z.png"), 8, 8);
        MainWindow win(optionsFor(base(tmp) + IAO_P(L"\\Data")));
        QVERIFY(win.createAndActivateProject("Nav", ws));

        const auto snap = win.assetIndex().snapshot();
        const FolderEntry* zombies = snap->findFolderByPath(platform::canonicalPath(ws + IAO_P(L"\\Zombies"), true).value());
        QVERIFY(zombies != nullptr);
        emit win.sidebar()->folderSelected(zombies->id);
        QCOMPARE(win.gridModel()->rowCount(), 1);
        QCOMPARE(win.gridModel()->assetAtRow(0)->name, std::wstring(L"z.png"));

        // A new folder sorts before "Zombies" and shifts every later FolderId.
        writePng(ws + IAO_P(L"\\Animals\\cat.png"), 8, 8);
        win.refreshCurrentProjectSync();
        QCOMPARE(win.gridModel()->rowCount(), 1);
        QCOMPARE(win.gridModel()->assetAtRow(0)->name, std::wstring(L"z.png"));

        // Deleting the current folder falls back to the nearest surviving ancestor.
        std::filesystem::remove_all(ws + IAO_P(L"\\Zombies"));
        win.refreshCurrentProjectSync();
        QVERIFY(win.gridModel()->rowCount() >= 2);  // Workspace root, recursive
    }

    // BUG: the folder tree was destroyed and rebuilt on every click (slow, and it lost expand state).
    void folderTreeUpdatesInPlaceAndKeepsExpansion() {
        QTemporaryDir tmp;
        const std::wstring ws = base(tmp) + IAO_P(L"\\WS");
        writePng(ws + IAO_P(L"\\Chars\\Heroes\\h.png"), 8, 8);
        writePng(ws + IAO_P(L"\\Tiles\\t.png"), 8, 8);
        MainWindow win(optionsFor(base(tmp) + IAO_P(L"\\Data")));
        QVERIFY(win.createAndActivateProject("Tree", ws));
        QTreeWidget* tree = win.sidebar()->folderTree();
        QVERIFY(tree->topLevelItemCount() == 1);
        QTreeWidgetItem* root = tree->topLevelItem(0);
        QTreeWidgetItem* chars = nullptr;
        for (int i = 0; i < root->childCount(); ++i) {
            if (root->child(i)->text(0).startsWith(QStringLiteral("Chars"))) chars = root->child(i);
        }
        QVERIFY(chars != nullptr);
        chars->setExpanded(false);

        // Navigation and filter changes must not rebuild the tree.
        const auto snap = win.assetIndex().snapshot();
        const FolderEntry* tiles = snap->findFolderByPath(platform::canonicalPath(ws + IAO_P(L"\\Tiles"), true).value());
        emit win.sidebar()->folderSelected(tiles->id);
        QCOMPARE(tree->topLevelItem(0), root);
        QVERIFY(!chars->isExpanded());

        // A structural change rebuilds, but the user's collapsed folder stays collapsed.
        writePng(ws + IAO_P(L"\\Audio\\a.png"), 8, 8);
        win.refreshCurrentProjectSync();
        QTreeWidgetItem* root2 = tree->topLevelItem(0);
        QTreeWidgetItem* chars2 = nullptr;
        for (int i = 0; i < root2->childCount(); ++i) {
            if (root2->child(i)->text(0).startsWith(QStringLiteral("Chars"))) chars2 = root2->child(i);
        }
        QVERIFY(chars2 != nullptr);
        QVERIFY(!chars2->isExpanded());
        QCOMPARE(root2->childCount(), 3);
    }

    // BUG: watcher-triggered scans cancelled the in-flight scan, so a steady stream of external changes
    // (e.g. Explorer copying a big pack) restarted the scanner forever and the view never updated.
    void watcherScansCoalesceInsteadOfStarving() {
        QTemporaryDir tmp;
        const std::wstring ws = base(tmp) + IAO_P(L"\\WS");
        for (int i = 0; i < 200; ++i) writePng(ws + IAO_P(L"\\d") + std::to_wstring(i % 20) + IAO_P(L"\\f") + std::to_wstring(i) + L".png", 4, 4);
        MainWindow win(optionsFor(base(tmp) + IAO_P(L"\\Data")));
        QVERIFY(win.createAndActivateProject("Storm", ws));
        win.requestAsyncProjectScan({}, MainWindow::ScanTrigger::Explicit);
        for (int i = 0; i < 50; ++i) {
            win.requestAsyncProjectScan({}, MainWindow::ScanTrigger::Watcher);  // must not cancel/restart
        }
        QTRY_VERIFY_WITH_TIMEOUT(!win.isScanInFlight(), 15000);
        QCOMPARE(win.assetIndex().snapshot()->assets.size(), std::size_t(200));
    }
};

QTEST_MAIN(TestRegressions)
#include "test_regressions.moc"
