#include "test_paths.hpp"
#include <QtTest>
#include <QImage>
#include <QProcess>
#include <QTemporaryDir>

#include "core/asset_index.hpp"
#include "core/directory_scanner.hpp"
#include "core/filesystem_watcher.hpp"
#include "core/project_registry.hpp"
#include "platform/windows_platform.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "platform/win32_compat.hpp"

#include <filesystem>
#include <fstream>

using namespace iao;

namespace {

void saveTestImage(const std::filesystem::path& p, int w, int h, bool alpha, const char* fmt) {
    std::filesystem::create_directories(p.parent_path());
    QImage img(w, h, alpha ? QImage::Format_ARGB32 : QImage::Format_RGB32);
    img.fill(alpha ? QColor(40, 120, 220, 140) : QColor(220, 80, 40));
    img.save(QString::fromStdWString(p.wstring()), fmt);
}

}  // namespace

class TestScannerIndex : public QObject {
    Q_OBJECT

private slots:
    void testFastHeaderProbeAcrossFormats() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::filesystem::path base(tmp.path().toStdWString());

        const auto png_p = base / L"rgba.png";
        const auto jpg_p = base / L"photo.jpg";
        const auto bmp_p = base / L"tile.bmp";
        const auto webp_p = base / L"sprite.webp";
        const auto gif_p = base / L"anim.gif";

        saveTestImage(png_p, 128, 64, true, "PNG");
        saveTestImage(jpg_p, 320, 240, false, "JPG");
        saveTestImage(bmp_p, 48, 48, false, "BMP");
        saveTestImage(webp_p, 96, 160, true, "WEBP");
        // Write valid GIF89a 32x32 header + GCE transparency flag (Qt QImageWriter does not encode GIF)
        {
            const unsigned char gif_bytes[] = {
                'G', 'I', 'F', '8', '9', 'a',
                0x20, 0x00, 0x20, 0x00, 0x80, 0x00, 0x00,
                0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF,
                0x21, 0xF9, 0x04, 0x01, 0x00, 0x00, 0x00, 0x00,
                0x2C, 0x00, 0x00, 0x00, 0x00, 0x20, 0x00, 0x20, 0x00, 0x00,
                0x02, 0x02, 0x44, 0x01, 0x00, 0x3B
            };
            std::ofstream gf(gif_p, std::ios::binary);
            gf.write(reinterpret_cast<const char*>(gif_bytes), sizeof(gif_bytes));
        }

        const auto r_png = DirectoryScanner::probeImageHeaderFast(png_p.wstring());
        QVERIFY(r_png.ok);
        QCOMPARE(r_png.width, 128u);
        QCOMPARE(r_png.height, 64u);
        QVERIFY(r_png.has_alpha);

        const auto r_jpg = DirectoryScanner::probeImageHeaderFast(jpg_p.wstring());
        QVERIFY(r_jpg.ok);
        QCOMPARE(r_jpg.width, 320u);
        QCOMPARE(r_jpg.height, 240u);
        QVERIFY(!r_jpg.has_alpha);

        const auto r_bmp = DirectoryScanner::probeImageHeaderFast(bmp_p.wstring());
        QVERIFY(r_bmp.ok);
        QCOMPARE(r_bmp.width, 48u);
        QCOMPARE(r_bmp.height, 48u);

        if (std::filesystem::exists(webp_p)) {
            const auto r_webp = DirectoryScanner::probeImageHeaderFast(webp_p.wstring());
            QVERIFY(r_webp.ok);
            QCOMPARE(r_webp.width, 96u);
            QCOMPARE(r_webp.height, 160u);
        }

        const auto r_gif = DirectoryScanner::probeImageHeaderFast(gif_p.wstring());
        QVERIFY(r_gif.ok);
        QCOMPARE(r_gif.width, 32u);
        QCOMPARE(r_gif.height, 32u);
    }

    void testScannerJunctionExclusionUnicodeLongPathsAndCounts() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::filesystem::path base(tmp.path().toStdWString());
        const auto ws = base / L"Workspace";
        const auto src = base / L"Source_日本語";
        const auto outside_secret = base / L"OutsideSecret";
        std::filesystem::create_directories(ws / L"Characters" / L"Bosses");
        std::filesystem::create_directories(ws / L".git");
        std::filesystem::create_directories(ws / L".Workspace.iao-recovery");
        std::filesystem::create_directories(src / L"UI");
        std::filesystem::create_directories(outside_secret);

        saveTestImage(ws / L"root_bg.png", 64, 64, false, "PNG");
        saveTestImage(ws / L"Characters" / L"hero.png", 32, 48, true, "PNG");
        saveTestImage(ws / L"Characters" / L"Bosses" / L"dragon.jpg", 256, 256, false, "JPG");
        saveTestImage(ws / L".git" / L"ignored.png", 16, 16, false, "PNG");
        saveTestImage(ws / L".Workspace.iao-recovery" / L"staged.png", 16, 16, false, "PNG");
        saveTestImage(src / L"UI" / L"button_決定.png", 80, 24, true, "PNG");
        saveTestImage(src / L"UI" / L"hidden_icon.png", 24, 24, true, "PNG");
        saveTestImage(outside_secret / L"escaped.png", 64, 64, false, "PNG");

        // Create a non-image file (must be ignored)
        {
            std::ofstream txt(ws / L"readme.txt");
            txt << "ignore non-images";
        }

        // Create an NTFS junction inside Workspace pointing to OutsideSecret (requires zero admin!)
        const auto junction_path = ws / L"LinkedTrap";
        QProcess mklink;
        mklink.start(QStringLiteral("cmd.exe"),
                     {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
                      QString::fromStdWString(junction_path.wstring()),
                      QString::fromStdWString(outside_secret.wstring())});
        mklink.waitForFinished(5000);

        // Also create a >260-char deep path using \\?\ extended Win32 APIs
        std::wstring deep_dir = ws.wstring();
        for (int i = 0; i < 6; ++i) {
            deep_dir += IAO_P(L"\\very_long_subdirectory_segment_name_for_win32_extended_path_test_") + std::to_wstring(i);
            CreateDirectoryW(platform::toExtendedPath(deep_dir).c_str(), nullptr);
        }
        const std::wstring deep_file = deep_dir + IAO_P(L"\\deep_sprite.png");
        {
            // Copy root_bg.png to deep_file via CopyFile2 extended path
            std::string cp_err;
            QVERIFY2(platform::copyFileNoOverwrite((ws / L"root_bg.png").wstring(), deep_file, false, nullptr, &cp_err), cp_err.c_str());
        }
        QVERIFY(deep_file.size() > 270);

        ProjectEntry pe;
        pe.id = "p-scan";
        pe.name = "Scan Test";
        pe.workspace = ws.wstring();
        pe.sources = {src.wstring(), (base / L"MissingSource").wstring()};

        const auto scan_out = DirectoryScanner::scanProjectRoots(pe, true, nullptr);
        QVERIFY(!scan_out.cancelled);

        // Hide src/UI/hidden_icon.png via HiddenItemRecord
        HiddenItemRecord hid;
        hid.path = platform::canonicalPath((src / L"UI" / L"hidden_icon.png").wstring(), true).value();
        hid.path_cf = platform::caseFold(hid.path);
        hid.is_dir = false;

        AssetIndex index;
        auto snap = index.rebuildFromScan(pe.id, pe.name, scan_out.folders, scan_out.assets, {hid}, {}, {}, {});
        QVERIFY(snap != nullptr);

        // Verify exact count:
        // Workspace: root_bg.png + hero.png + dragon.jpg + deep_sprite.png = 4 (junction, .git, .iao-recovery, readme.txt excluded!)
        // Source: button_決定.png = 1 (hidden_icon.png hidden!)
        QCOMPARE(snap->assets.size(), std::size_t(5));
        QCOMPARE(snap->unavailable_sources.size(), std::size_t(1));

        // Verify junction was strictly rejected by platform::verifyNoReparseAncestors too
        if (std::filesystem::exists(junction_path)) {
            std::string rep_err;
            QVERIFY(!platform::verifyNoReparseAncestors((junction_path / L"escaped.png").wstring(), &rep_err));
        }

        // Verify O(F) bottom-up recursive vs direct folder counts (Fixes RC6.2 Bug B9!)
        const FolderEntry* ws_root = snap->findFolder(snap->workspace_root_id);
        QVERIFY(ws_root != nullptr);
        QCOMPARE(ws_root->direct_asset_count, 1u);
        QCOMPARE(ws_root->recursive_asset_count, 4u);

        // Clean up deep directory tree & junction so QTemporaryDir removes cleanly
        if (std::filesystem::exists(junction_path)) {
            RemoveDirectoryW(junction_path.wstring().c_str());
        }
        DeleteFileW(platform::toExtendedPath(deep_file).c_str());
        std::wstring cur_rm = deep_dir;
        for (int i = 0; i < 6; ++i) {
            RemoveDirectoryW(platform::toExtendedPath(cur_rm).c_str());
            cur_rm = cur_rm.substr(0, cur_rm.find_last_of(L'\\'));
        }
    }

    void testFilesystemWatcherLiveAndSuppressed() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::filesystem::path ws(tmp.path().toStdWString());

        FilesystemWatcher watcher(nullptr, 80);
        int change_signals = 0;
        QStringList last_paths;
        connect(&watcher, &FilesystemWatcher::changed, [&]() { ++change_signals; });
        connect(&watcher, &FilesystemWatcher::changedPaths, [&](const QStringList& p, bool) { last_paths = p; });

        watcher.setWatchRoots({ws.wstring()});
        QTest::qWait(80);

        // 1. Suppressed write should NOT emit
        watcher.suppress();
        saveTestImage(ws / L"suppressed.png", 16, 16, false, "PNG");
        QTest::qWait(150);
        watcher.resume(false);
        QCOMPARE(change_signals, 0);

        // 2. Unsuppressed external write SHOULD emit promptly
        saveTestImage(ws / L"live_added.png", 16, 16, false, "PNG");
        QElapsedTimer timer;
        timer.start();
        while (change_signals == 0 && timer.elapsed() < 2000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        QVERIFY(change_signals >= 1);
        watcher.stop();
    }
};

QTEST_MAIN(TestScannerIndex)
#include "test_scanner_index.moc"
