// End-to-end "golden project": one journey through the real main window, checking at every step that files, origins,
// credits and the protected Sources stay correct.
//
//   two Source packs that both contain hero.png (different images) · a sprite sheet · an audio clip · a ZIP pack
//   → import into the Workspace → identity of each copy → rename + undo → credit override → export credits
//   → backup (checksums) → damaged-backup detection → restore to a different folder → reopen the app
//   → restored files, credits and origins match; the Sources were never touched.
#include "test_paths.hpp"

#include "core/library_ops.hpp"
#include "core/metadata_repository.hpp"
#include "core/zip_pack.hpp"
#include "platform/windows_platform.hpp"
#include "ui/main_window.hpp"
#include "ui/prompt_dialogs.hpp"
#include "ui/sidebar.hpp"

#include <QApplication>
#include <QBuffer>
#include <QProcess>
#include <QDirIterator>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

#include <filesystem>
#include <fstream>
#include <map>

using namespace iao;
using namespace iao::ui;
namespace fs = std::filesystem;

namespace {

std::wstring base(const QTemporaryDir& t) { return platform::normalizeSeparators(QDir::toNativeSeparators(t.path()).toStdWString()); }

void writeBytes(const std::wstring& path, const QByteArray& data) {
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream f(fs::path(path), std::ios::binary);
    f.write(data.constData(), data.size());
}

QByteArray png(int w, int h, QColor c) {
    QImage img(w, h, QImage::Format_ARGB32);
    img.fill(c);
    QByteArray out;
    QBuffer b(&out);
    b.open(QIODevice::WriteOnly);
    img.save(&b, "PNG");
    return out;
}

QByteArray wav() {
    QByteArray pcm(4000, '\0');
    for (int i = 0; i < pcm.size(); ++i) pcm[i] = static_cast<char>((i * 7) & 0x7F);
    QByteArray h("RIFF");
    auto le32 = [&h](quint32 v) { for (int i = 0; i < 4; ++i) h.append(static_cast<char>((v >> (8 * i)) & 0xFF)); };
    auto le16 = [&h](quint16 v) { h.append(static_cast<char>(v & 0xFF)); h.append(static_cast<char>(v >> 8)); };
    le32(36 + pcm.size());
    h.append("WAVEfmt ");
    le32(16); le16(1); le16(1); le32(8000); le32(16000); le16(2); le16(16);
    h.append("data");
    le32(static_cast<quint32>(pcm.size()));
    return h + pcm;
}

std::string sha(const std::wstring& p) { return platform::sha256FileHex(p).value_or("?"); }

// Hash of every file under a root, by path relative to it.
std::map<std::wstring, std::string> hashTree(const std::wstring& root) {
    std::map<std::wstring, std::string> out;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        if (it->is_regular_file()) out[fs::relative(it->path(), root).generic_wstring()] = sha(it->path().wstring());
    return out;
}

// Answers the next dialog that asks for a name (PromptDialog, RenameFilenameDialog) with `text`.
void answerNextPrompt(const QString& text) {
    auto tries = std::make_shared<int>(0);
    auto poll = std::make_shared<std::function<void()>>();
    *poll = [text, tries, poll]() {
        auto* d = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (d && d->findChild<QLineEdit*>()) {
            if (auto* e = d->findChild<QLineEdit*>()) e->setText(text);
            d->accept();
            return;
        }
        if (++*tries < 200) QTimer::singleShot(25, *poll);
    };
    QTimer::singleShot(0, *poll);
}

AppStartupOptions optionsFor(const std::wstring& data) {
    AppStartupOptions o;
    o.data_dir = data;
    o.allow_rc62_import_prompt = false;
    return o;
}

const AssetEntry* assetAt(MainWindow& win, const std::wstring& path) {
    const auto snap = win.assetIndex().snapshot();
    if (!snap) return nullptr;
    const auto canon = platform::canonicalPath(path, true).value_or(path);
    for (const auto& a : snap->assets)
        if (platform::caseFold(a.path) == platform::caseFold(canon)) return &a;
    return nullptr;
}

FolderId folderAt(MainWindow& win, const std::wstring& path) {
    const auto snap = win.assetIndex().snapshot();
    const FolderEntry* f = snap ? snap->findFolderByPath(platform::canonicalPath(path, true).value_or(path)) : nullptr;
    return f ? f->id : kInvalidFolderId;
}

// Shows `folder` in the grid and selects the asset at `path` (as a click would).
bool selectAsset(MainWindow& win, const std::wstring& folder, const std::wstring& path) {
    const FolderId fid = folderAt(win, folder);
    if (fid == kInvalidFolderId) return false;
    emit win.sidebar()->folderSelected(fid);
    const AssetEntry* a = assetAt(win, path);
    if (!a) return false;
    win.gridPanel()->restoreSelectedAssetIds({a->id});
    return win.gridPanel()->selectedAssetIds().size() == 1;
}

}  // namespace

class TestGolden : public QObject {
    Q_OBJECT

    QTimer watchdog_;
    QStringList unexpected_;

private slots:
    void init() {
        // Any modal dialog the journey doesn't answer itself would block the test forever: record its text and close it.
        watchdog_.setInterval(1500);
        disconnect(&watchdog_, &QTimer::timeout, this, nullptr);
        unexpected_.clear();
        connect(&watchdog_, &QTimer::timeout, this, [this]() {
            QWidget* w = QApplication::activeModalWidget();
            if (!w || w->findChild<QLineEdit*>()) return;  // name prompts are answered by answerNextPrompt
            QStringList text{w->windowTitle()};
            for (auto* l : w->findChildren<QLabel*>())
                if (!l->text().isEmpty()) text << l->text();
            unexpected_ << text.join(QStringLiteral(" | "));
            qWarning("Unexpected dialog: %s", qPrintable(unexpected_.last()));
            w->close();
        });
        watchdog_.start();
    }

    void goldenProjectJourney() {
        QTemporaryDir tmp;
        const std::wstring b = base(tmp);
        const std::wstring data = b + IAO_P(L"\\Data");
        const std::wstring packA = b + IAO_P(L"\\Packs\\Dungeon"), packB = b + IAO_P(L"\\Packs\\Forest");
        const std::wstring ws = b + IAO_P(L"\\Game\\Workspace");

        // --- fixtures: same file name, different content, in two Sources
        writeBytes(packA + IAO_P(L"\\hero.png"), png(16, 16, Qt::red));
        writeBytes(packB + IAO_P(L"\\hero.png"), png(24, 24, Qt::blue));
        writeBytes(packA + IAO_P(L"\\hero_walk_sheet.png"), png(64, 16, Qt::green));
        writeBytes(packA + IAO_P(L"\\sfx\\jump.wav"), wav());
        fs::create_directories(ws + IAO_P(L"\\A"));
        fs::create_directories(ws + IAO_P(L"\\B"));
        fs::create_directories(ws + IAO_P(L"\\Z"));
        const auto sources_before_a = hashTree(packA), sources_before_b = hashTree(packB);
        QVERIFY(sha(packA + IAO_P(L"\\hero.png")) != sha(packB + IAO_P(L"\\hero.png")));

        std::string pid;
        std::map<std::wstring, std::string> ws_hashes;
        const std::wstring backups = b + IAO_P(L"\\Backups"), restored = b + IAO_P(L"\\Restored\\Workspace");
        {
            MainWindow win(optionsFor(data));
            QVERIFY(win.createAndActivateProject("Golden", ws, {packA, packB}));
            pid = win.projectRegistry().activeId();
            win.refreshCurrentProjectSync();

            // --- import: Dungeon's hero + sheet + jump into A, Forest's hero into B (same name, other folder)
            for (const auto& [src_folder, src, dst] : std::vector<std::tuple<std::wstring, std::wstring, std::wstring>>{
                     {packA, packA + IAO_P(L"\\hero.png"), ws + IAO_P(L"\\A")},
                     {packA, packA + IAO_P(L"\\hero_walk_sheet.png"), ws + IAO_P(L"\\A")},
                     {packA + IAO_P(L"\\sfx"), packA + IAO_P(L"\\sfx\\jump.wav"), ws + IAO_P(L"\\A")},
                     {packB, packB + IAO_P(L"\\hero.png"), ws + IAO_P(L"\\B")}}) {
                QVERIFY2(selectAsset(win, src_folder, src), qPrintable(QString::fromStdWString(src)));
                win.actionCopySelected();
                win.actionPaste(folderAt(win, dst));
                QTRY_VERIFY_WITH_TIMEOUT(fs::exists(fs::path(dst) / fs::path(src).filename()), 10000);
                win.refreshCurrentProjectSync();
            }
            // ZIP pack: the browser dialog extracts with ZipPack into the chosen folder
            {
                const std::wstring zip = b + IAO_P(L"\\Downloads\\tiles.zip");
                QTemporaryDir ztmp;
                writeBytes(base(ztmp) + IAO_P(L"\\tiles\\grass.png"), png(8, 8, Qt::darkGreen));
                writeBytes(base(ztmp) + IAO_P(L"\\tiles\\water.png"), png(8, 8, Qt::cyan));
                QProcess zipper;
                zipper.setWorkingDirectory(ztmp.path());
                zipper.start(QStringLiteral("python3"), {QStringLiteral("-c"),
                    QStringLiteral("import zipfile,sys;z=zipfile.ZipFile(sys.argv[1],'w');[z.write(p) for p in ('tiles/grass.png','tiles/water.png')]"),
                    QString::fromStdWString(zip)});
                fs::create_directories(fs::path(zip).parent_path());
                zipper.waitForFinished(20000);
                if (fs::exists(zip)) {
                    ZipPack z;
                    QVERIFY(z.open(zip));
                    const auto written = z.extract({"tiles/grass.png"}, ws + IAO_P(L"\\Z"), false);  // selected file only
                    QCOMPARE(written.size(), std::size_t(1));
                    QVERIFY(!fs::exists(ws + IAO_P(L"\\Z\\water.png")));
                }
                win.refreshCurrentProjectSync();
            }

            // --- identity: each copy remembers its own Source and is byte-identical to it
            auto& repo = win.metadataRepo();
            auto originOf = [&](const std::wstring& p) { return repo.getAssetOrigin(pid, platform::canonicalPath(p, true).value_or(p)); };
            // Origins are recorded when the paste finishes on the GUI side, just after the files appear.
            QTRY_VERIFY_WITH_TIMEOUT(originOf(ws + IAO_P(L"\\A\\hero.png")) && originOf(ws + IAO_P(L"\\B\\hero.png")), 10000);
            const auto oa = originOf(ws + IAO_P(L"\\A\\hero.png")), ob = originOf(ws + IAO_P(L"\\B\\hero.png"));
            QVERIFY(platform::caseFold(oa->source_path).find(L"dungeon") != std::wstring::npos);
            QVERIFY(platform::caseFold(ob->source_path).find(L"forest") != std::wstring::npos);
            QCOMPARE(sha(ws + IAO_P(L"\\A\\hero.png")), sha(packA + IAO_P(L"\\hero.png")));
            QCOMPARE(sha(ws + IAO_P(L"\\B\\hero.png")), sha(packB + IAO_P(L"\\hero.png")));

            // --- rename the Dungeon copy, check the origin follows, undo, check again
            QVERIFY(selectAsset(win, ws + IAO_P(L"\\A"), ws + IAO_P(L"\\A\\hero.png")));
            answerNextPrompt(QStringLiteral("hero_red.png"));
            win.actionRenameSelectedAsset();
            QTRY_VERIFY_WITH_TIMEOUT(fs::exists(ws + IAO_P(L"\\A\\hero_red.png")), 10000);
            QVERIFY(!fs::exists(ws + IAO_P(L"\\A\\hero.png")));
            win.refreshCurrentProjectSync();
            QTRY_VERIFY_WITH_TIMEOUT(repo.getAssetOrigin(pid, platform::canonicalPath(ws + IAO_P(L"\\A\\hero_red.png"), true).value()).has_value(), 5000);
            win.actionUndo();
            QTRY_VERIFY_WITH_TIMEOUT(fs::exists(ws + IAO_P(L"\\A\\hero.png")), 10000);
            QVERIFY(!fs::exists(ws + IAO_P(L"\\A\\hero_red.png")));
            win.refreshCurrentProjectSync();
            QTRY_VERIFY_WITH_TIMEOUT(repo.getAssetOrigin(pid, platform::canonicalPath(ws + IAO_P(L"\\A\\hero.png"), true).value()).has_value(), 5000);
            // and rename again, to carry a renamed file through backup and restore
            QVERIFY(selectAsset(win, ws + IAO_P(L"\\A"), ws + IAO_P(L"\\A\\hero.png")));
            answerNextPrompt(QStringLiteral("hero_red.png"));
            win.actionRenameSelectedAsset();
            QTRY_VERIFY_WITH_TIMEOUT(fs::exists(ws + IAO_P(L"\\A\\hero_red.png")), 10000);
            win.refreshCurrentProjectSync();

            // --- credits: pack credit for Forest, an individual override on the Forest hero
            SourcePackInfo pack;
            pack.root = platform::canonicalPath(packB, true).value();
            pack.pack_name = "Forest Pack";
            pack.creator = "Pack Author";
            pack.license = "CC-BY 4.0";
            QVERIFY(repo.upsertSourcePack(pid, pack));
            AssetCreditOverride ov;
            ov.asset_path = platform::canonicalPath(ws + IAO_P(L"\\B\\hero.png"), true).value();
            ov.creator = "Guest Artist Ünïcode";
            ov.license = "CC0";
            QVERIFY(repo.setAssetCreditOverride(pid, ov));
            const std::wstring credits = b + IAO_P(L"\\Out\\CREDITS.md");
            fs::create_directories(fs::path(credits).parent_path());
            win.actionExportCredits(credits);
            QTRY_VERIFY_WITH_TIMEOUT(fs::exists(credits), 5000);
            {
                QFile f(QString::fromStdWString(credits));
                QVERIFY(f.open(QIODevice::ReadOnly));
                const QString md = QString::fromUtf8(f.readAll());
                QVERIFY2(md.contains(QStringLiteral("Guest Artist Ünïcode")), qPrintable(md));
            }

            // --- backup with checksums
            ws_hashes = hashTree(ws);
            fs::create_directories(backups);
            win.backupProjectToFolder(backups, true);
            QTRY_VERIFY_WITH_TIMEOUT(!win.coordinator().isBusy() && !QDirIterator(QString::fromStdWString(backups), {QStringLiteral("manifest.json")},
                                                                                     QDir::Files, QDirIterator::Subdirectories).next().isEmpty(), 20000);
        }

        // Find the backup folder and check its manifest.
        QDirIterator mi(QString::fromStdWString(backups), {QStringLiteral("manifest.json")}, QDir::Files, QDirIterator::Subdirectories);
        QVERIFY(mi.hasNext());
        const QString backup_dir = QFileInfo(mi.next()).absolutePath();
        {
            const BackupManifest m = readBackupManifest(backup_dir.toStdWString());
            QVERIFY2(m.ok, m.error.c_str());
            QVERIFY(m.complete);
            QCOMPARE(m.checksums.size(), ws_hashes.size());
            for (const auto& [rel, h] : ws_hashes) QCOMPARE(m.checksums.at(rel).sha256, h);
        }

        // A damaged backup is caught: restore into a scratch folder reports the bad file, never "all good".
        {
            const std::wstring victim = (fs::path(backup_dir.toStdWString()) / L"Workspace" / L"B" / L"hero.png").wstring();
            const QByteArray original = [&] { QFile f(QString::fromStdWString(victim)); f.open(QIODevice::ReadOnly); return f.readAll(); }();
            QByteArray damaged = original;
            damaged[damaged.size() / 2] = static_cast<char>(damaged[damaged.size() / 2] ^ 0x55);
            writeBytes(victim, damaged);
            const auto out = restoreWorkspaceFiles(readBackupManifest(backup_dir.toStdWString()), b + IAO_P(L"\\Scratch"));
            QVERIFY(!out.ok);
            QCOMPARE(out.failed.size(), std::size_t(1));
            QVERIFY(QString::fromStdString(out.message).contains(QStringLiteral("could not be restored")));
            writeBytes(victim, original);  // repair for the real restore
        }

        // --- restore to a different folder, then reopen the app and verify everything
        {
            MainWindow win(optionsFor(data));
            win.actionRestoreFromBackup(backup_dir, QString::fromStdWString(restored));
            QTRY_VERIFY_WITH_TIMEOUT(win.projectRegistry().active() && win.projectRegistry().active()->name == "Golden (restored)", 30000);
            // The clean-restore notice is the one dialog this step should show.
            QTRY_VERIFY_WITH_TIMEOUT(!unexpected_.isEmpty(), 10000);
            QVERIFY2(unexpected_.takeFirst().startsWith(QStringLiteral("Project restored | ")), "expected the clean 'Project restored' notice");
        }
        {
            MainWindow win(optionsFor(data));  // reopen
            const ProjectEntry* p = nullptr;
            for (const auto& e : win.projectRegistry().projects())
                if (e.name == "Golden (restored)") p = &e;
            QVERIFY(p);
            const std::string rpid = p->id;
            // Files: identical to the Workspace that was backed up.
            QCOMPARE(hashTree(restored), ws_hashes);
            // Credits: the override moved with the file.
            const auto ov = win.metadataRepo().getAssetCreditOverride(rpid, platform::canonicalPath(restored + IAO_P(L"\\B\\hero.png"), true).value());
            QVERIFY(ov.has_value());
            QCOMPARE(QString::fromStdString(ov->creator), QStringLiteral("Guest Artist Ünïcode"));
            // Origins: the renamed Dungeon hero still points at the Dungeon pack, the Forest hero at Forest.
            const auto oa = win.metadataRepo().getAssetOrigin(rpid, platform::canonicalPath(restored + IAO_P(L"\\A\\hero_red.png"), true).value());
            const auto ob = win.metadataRepo().getAssetOrigin(rpid, platform::canonicalPath(restored + IAO_P(L"\\B\\hero.png"), true).value());
            QVERIFY(oa && ob);
            QVERIFY(platform::caseFold(oa->source_path).find(L"dungeon") != std::wstring::npos);
            QVERIFY(platform::caseFold(ob->source_path).find(L"forest") != std::wstring::npos);
            // The original project is still there and intact.
            QCOMPARE(hashTree(ws), ws_hashes);
        }
        // The protected Sources were never modified.
        QCOMPARE(hashTree(packA), sources_before_a);
        QCOMPARE(hashTree(packB), sources_before_b);
        // And nothing along the way needed an unexpected dialog (an error, a warning, a stuck confirmation).
        QVERIFY2(unexpected_.isEmpty(), qPrintable(unexpected_.join(QStringLiteral("\n"))));
    }

    // ---------------------------------------------------------------------------------------------------------------
    // Failure paths. None of these may crash, hang, leave half-written files behind, or claim success.

    static bool leftovers(const std::wstring& root) {
        std::error_code ec;
        for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
            const auto n = it->path().filename().wstring();
            if (n.find(L".ptpart") != std::wstring::npos || n.find(L".iao_dir_ren_") != std::wstring::npos || n.ends_with(L".tmp")) return true;
        }
        return false;
    }

    void waitIdle(MainWindow& win) {
        QTRY_VERIFY_WITH_TIMEOUT(!win.coordinator().isBusy(), 30000);
        QTest::qWait(100);
    }

    // Pastes `src` (in `src_folder`) into `dst`; returns the dialogs that appeared meanwhile.
    QStringList pasteAndCollect(MainWindow& win, const std::wstring& src_folder, const std::wstring& src, const std::wstring& dst) {
        if (!selectAsset(win, src_folder, src)) return {QStringLiteral("could not select source")};
        win.actionCopySelected();
        win.actionPaste(folderAt(win, dst));
        QTest::qWait(300);
        while (win.coordinator().isBusy()) QTest::qWait(50);
        QTest::qWait(1800);  // let the watchdog collect the result notice
        QStringList got = unexpected_;
        unexpected_.clear();
        return got;
    }

    void switchProjectsWhileIndexing() {
        QTemporaryDir tmp;
        const std::wstring b = base(tmp);
        const QByteArray tile = png(8, 8, Qt::magenta);
        for (int f = 0; f < 30; ++f)
            for (int i = 0; i < 100; ++i)
                writeBytes(b + IAO_P(L"\\BigPack\\f") + std::to_wstring(f) + IAO_P(L"\\t") + std::to_wstring(i) + L".png", tile);
        writeBytes(b + IAO_P(L"\\Small\\one.png"), tile);
        fs::create_directories(b + IAO_P(L"\\WsA"));
        fs::create_directories(b + IAO_P(L"\\WsB"));
        MainWindow win(optionsFor(b + IAO_P(L"\\Data")));
        QVERIFY(win.createAndActivateProject("Big", b + IAO_P(L"\\WsA"), {b + IAO_P(L"\\BigPack")}));
        const std::string big = win.projectRegistry().activeId();
        QVERIFY(win.createAndActivateProject("Small", b + IAO_P(L"\\WsB"), {b + IAO_P(L"\\Small")}));
        const std::string small = win.projectRegistry().activeId();
        for (int i = 0; i < 12; ++i) {  // flip while the big scan is still running
            win.activateProjectById(i % 2 ? small : big);
            QTest::qWait(i * 7 % 40);
        }
        win.activateProjectById(big);
        QTRY_VERIFY_WITH_TIMEOUT(win.assetIndex().snapshot() && win.assetIndex().snapshot()->assets.size() == 3000, 30000);
        QCOMPARE(win.projectRegistry().activeId(), big);
        win.activateProjectById(small);
        QTRY_VERIFY_WITH_TIMEOUT(win.assetIndex().snapshot() && win.assetIndex().snapshot()->assets.size() == 1, 30000);
        QVERIFY2(unexpected_.isEmpty(), qPrintable(unexpected_.join(QStringLiteral("\n"))));
    }

    void sourceDisappearsAndReturns() {
        QTemporaryDir tmp;
        const std::wstring b = base(tmp), pack = b + IAO_P(L"\\USB\\Pack"), ws = b + IAO_P(L"\\Ws");
        writeBytes(pack + IAO_P(L"\\a.png"), png(8, 8, Qt::red));
        writeBytes(pack + IAO_P(L"\\b.png"), png(8, 8, Qt::blue));
        fs::create_directories(ws);
        MainWindow win(optionsFor(b + IAO_P(L"\\Data")));
        QVERIFY(win.createAndActivateProject("Unplug", ws, {pack}));
        win.refreshCurrentProjectSync();
        QVERIFY(assetAt(win, pack + IAO_P(L"\\a.png")));
        std::error_code ren;
        fs::rename(b + IAO_P(L"\\USB"), b + IAO_P(L"\\USB_gone"), ren);  // drive unplugged
        if (ren) QSKIP("Windows refuses to rename a folder while PixelTrunk is watching inside it");
        win.refreshCurrentProjectSync();
        QTest::qWait(300);
        QVERIFY(!assetAt(win, pack + IAO_P(L"\\a.png")));
        // Copying from the vanished Source must fail cleanly, not crash.
        win.actionCopySelected();
        fs::rename(b + IAO_P(L"\\USB_gone"), b + IAO_P(L"\\USB"), ren);  // plugged back in
        QVERIFY(!ren);
        win.refreshCurrentProjectSync();
        QTRY_VERIFY_WITH_TIMEOUT(assetAt(win, pack + IAO_P(L"\\b.png")) != nullptr, 10000);
        unexpected_.clear();  // an "unavailable" notice is acceptable here
    }

    void doublePasteStaysConsistent() {
        QTemporaryDir tmp;
        const std::wstring b = base(tmp), pack = b + IAO_P(L"\\Pack"), ws = b + IAO_P(L"\\Ws");
        writeBytes(pack + IAO_P(L"\\hero.png"), png(32, 32, Qt::red));
        fs::create_directories(ws + IAO_P(L"\\Dst"));
        MainWindow win(optionsFor(b + IAO_P(L"\\Data")));
        QVERIFY(win.createAndActivateProject("Twice", ws, {pack}));
        win.refreshCurrentProjectSync();
        QVERIFY(selectAsset(win, pack, pack + IAO_P(L"\\hero.png")));
        win.actionCopySelected();
        const FolderId dst = folderAt(win, ws + IAO_P(L"\\Dst"));
        win.actionPaste(dst);
        win.actionPaste(dst);  // impatient double click
        waitIdle(win);
        QTest::qWait(1800);
        const std::string want = sha(pack + IAO_P(L"\\hero.png"));
        int copies = 0;
        for (const auto& e : fs::directory_iterator(ws + IAO_P(L"\\Dst"))) {
            ++copies;
            QCOMPARE(sha(e.path().wstring()), want);
        }
        QVERIFY(copies >= 1 && copies <= 2);
        QVERIFY(!leftovers(ws));
        unexpected_.clear();  // a "name already exists" prompt or notice is a fine outcome
    }

    // Needs a tiny filesystem: PT_SMALL_FS=<dir on a ~2 MB tmpfs>.
    void pasteIntoFullDisk() {
        const QByteArray small = qgetenv("PT_SMALL_FS");
        if (small.isEmpty()) QSKIP("set PT_SMALL_FS to a directory on a ~2 MB filesystem");
        QTemporaryDir tmp;
        const std::wstring b = base(tmp), pack = b + IAO_P(L"\\Pack");
        const std::wstring ws = QString::fromLocal8Bit(small).toStdWString() + L"/ws_full";
        std::error_code ec;
        fs::remove_all(ws, ec);
        fs::create_directories(ws + L"/Dst");
        QByteArray noise(3 * 1024 * 1024, '\0');
        for (int i = 0; i < noise.size(); ++i) noise[i] = static_cast<char>((i * 2654435761u) >> 13);
        writeBytes(pack + IAO_P(L"\\huge.wav"), wav() + noise);
        MainWindow win(optionsFor(b + IAO_P(L"\\Data")));
        QVERIFY(win.createAndActivateProject("Full", ws, {pack}));
        win.refreshCurrentProjectSync();
        const QStringList seen = pasteAndCollect(win, pack, pack + IAO_P(L"\\huge.wav"), ws + L"/Dst");
        QVERIFY2(!fs::exists(ws + L"/Dst/huge.wav") || sha(ws + L"/Dst/huge.wav") == sha(pack + IAO_P(L"\\huge.wav")),
                 "a truncated copy was left behind");
        QVERIFY2(!leftovers(ws), "temporary files were left behind");
        QVERIFY2(seen.join(' ').contains(QStringLiteral("Not enough space")) && seen.join(' ').contains(QStringLiteral("Nothing was copied")),
                 qPrintable(QStringLiteral("disk full was not explained: ") + seen.join(QStringLiteral(" || "))));
        fs::remove_all(ws, ec);
    }

    // Needs a read-only mount: PT_RO_DIR=<dir mounted read-only> (root ignores file permissions).
    void pasteIntoReadOnlyFolder() {
        const QByteArray ro = qgetenv("PT_RO_DIR");
        if (ro.isEmpty()) QSKIP("set PT_RO_DIR to a read-only mounted directory");
        QTemporaryDir tmp;
        const std::wstring b = base(tmp), pack = b + IAO_P(L"\\Pack");
        const std::wstring ws = QString::fromLocal8Bit(ro).toStdWString();
        writeBytes(pack + IAO_P(L"\\hero.png"), png(16, 16, Qt::red));
        const auto before = hashTree(ws);
        MainWindow win(optionsFor(b + IAO_P(L"\\Data")));
        QVERIFY(win.createAndActivateProject("ReadOnly", ws, {pack}));
        win.refreshCurrentProjectSync();
        const QStringList seen = pasteAndCollect(win, pack, pack + IAO_P(L"\\hero.png"), ws);
        QVERIFY(hashTree(ws) == before);
        QVERIFY2(seen.join(' ').contains(QStringLiteral("Nothing was copied")) && seen.join(' ').contains(QStringLiteral("read-only")),
                 qPrintable(QStringLiteral("read-only was not explained: ") + seen.join(QStringLiteral(" || "))));
    }
};

QTEST_MAIN(TestGolden)
#include "test_golden.moc"
