// Focused regression tests for the v1.0.0 audit remediation
// (PT-AUD-001, -002, -003, -005 and CVE mitigations). All fixtures are disposable temp directories.
#include "test_paths.hpp"
#include <mutex>
#include <initializer_list>
#include "core/filesystem_engine.hpp"
#include "core/metadata_repository.hpp"
#include "core/operation_coordinator.hpp"
#include "core/project_registry.hpp"
#include "core/recovery_journal.hpp"
#include "core/thumbnail_pipeline.hpp"
#include "platform/windows_platform.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QColorSpace>
#include <QFile>
#include <QIcon>
#include <QImage>
#include <QImageReader>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <thread>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "platform/win32_compat.hpp"

using namespace iao;

namespace {

void writeBytes(const std::wstring& path, const QByteArray& data) {
    QFile f(QString::fromStdWString(path));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(data);
}

QByteArray readBytes(const std::wstring& path) {
    QFile f(QString::fromStdWString(path));
    if (!f.open(QIODevice::ReadOnly)) return {};
    return f.readAll();
}

ThumbnailDecodedItem decodeFile(const std::wstring& path) {
    ThumbnailRequest req;
    req.asset_id = 1;
    req.path = path;
    req.path_cf = platform::caseFold(path);
    if (auto id = platform::queryFileIdentity(path)) {
        req.identity = *id;
        req.size_bytes = id->size_bytes;
    }
    req.bucket_px = 256;
    return ThumbnailPipeline::decodeThumbnailSafe(req);
}

const char kSvg[] =
    "<?xml version=\"1.0\"?><svg xmlns=\"http://www.w3.org/2000/svg\" width=\"64\" height=\"64\">"
    "<pattern id=\"p\" width=\"4\" height=\"4\"><rect width=\"4\" height=\"4\" fill=\"red\"/></pattern>"
    "<rect width=\"64\" height=\"64\" fill=\"url(#p)\"/></svg>";

QByteArray makePng(const QColorSpace& cs = {}) {
    QImage img(32, 32, QImage::Format_RGBA8888);
    img.fill(QColor(200, 30, 60, 255));
    if (cs.isValid()) img.setColorSpace(cs);
    QByteArray out;
    QBuffer b(&out);
    b.open(QIODevice::WriteOnly);
    img.save(&b, "PNG");
    return out;
}

QByteArray buildPngChunk(const char* type, const QByteArray& data) {
    QByteArray c;
    const quint32 len = static_cast<quint32>(data.size());
    for (int s = 24; s >= 0; s -= 8) c.append(static_cast<char>((len >> s) & 0xFF));
    c.append(type, 4);
    c.append(data);
    quint32 crc = 0xFFFFFFFFu;
    const QByteArray body = QByteArray(type, 4) + data;
    for (unsigned char byte : body) {
        crc ^= byte;
        for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (~(crc & 1u) + 1u));
    }
    crc ^= 0xFFFFFFFFu;
    for (int s = 24; s >= 0; s -= 8) c.append(static_cast<char>((crc >> s) & 0xFF));
    return c;
}

// Insert extra chunks right after IHDR.
QByteArray injectPngChunks(const QByteArray& png, const QByteArray& chunks) {
    const int ihdr_end = 8 + 12 + 13;
    return png.left(ihdr_end) + chunks + png.mid(ihdr_end);
}

}  // namespace

class TestSecurityHardening : public QObject {
    Q_OBJECT

private slots:
    // ---------------- PT-AUD-002 ----------------
    void svgContentNeverReachesDecoder() {
        // SVG markup saved under a raster extension must never be handed to the SVG renderer.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::wstring base = platform::normalizeSeparators(tmp.path().toStdWString());
        for (const std::wstring& name : std::initializer_list<std::wstring>{IAO_P(L"\\evil_renamed.png"), IAO_P(L"\\evil_renamed.jpg"),
                                                                           IAO_P(L"\\evil_renamed.webp"), IAO_P(L"\\evil_renamed.bmp"),
                                                                           IAO_P(L"\\evil_renamed.gif")}) {
            writeBytes(base + name, QByteArray(kSvg));
            const auto r = decodeFile(base + name);
            QVERIFY2(r.decode_failed, qPrintable(QStringLiteral("SVG content must be rejected under a raster extension: ") + QString::fromStdWString(name)));
            QVERIFY(r.image.isNull());
        }
        // A real .svg is a supported preview format: when the SVG plugin is present it renders, bounded to the
        // thumbnail size; when it is absent it fails cleanly. Either way nothing larger than the bucket is produced.
        writeBytes(base + IAO_P(L"\\real.svg"), QByteArray(kSvg));
        const auto r = decodeFile(base + IAO_P(L"\\real.svg"));
        if (!r.decode_failed) QVERIFY(r.image.width() <= 256 && r.image.height() <= 256);
    }

    void unknownAndMalformedContainersAreRejected() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::wstring base = platform::normalizeSeparators(tmp.path().toStdWString());
        const QByteArray png = makePng();
        struct Case { std::wstring name; QByteArray data; };
        const Case cases[] = {
            {IAO_P(L"\\empty.png"), QByteArray()},
            {IAO_P(L"\\garbage.png"), QByteArray(4096, '\x5A')},
            {IAO_P(L"\\ico_like.png"), QByteArray("\x00\x00\x01\x00\x01\x00\x10\x10", 8) + QByteArray(256, 0)},
            {IAO_P(L"\\html.png"), QByteArray("<html><script>alert(1)</script></html>")},
            {IAO_P(L"\\trunc.png"), png.left(png.size() / 2)},
            {IAO_P(L"\\hugechunk.png"), png.left(33) + QByteArray("\x7F\xFF\xFF\xFFtEXt", 8) + QByteArray(64, 'x')},
            {IAO_P(L"\\trunc.jpg"), QByteArray("\xFF\xD8\xFF\xE2\x00\x20ICC_PROFILE", 14)},
            {IAO_P(L"\\trunc.webp"), QByteArray("RIFF\xFF\xFF\xFF\x7FWEBPVP8X", 16)},
        };
        for (const auto& c : cases) {
            writeBytes(base + c.name, c.data);
            const auto r = decodeFile(base + c.name);
            QVERIFY2(r.decode_failed, qPrintable(QString::fromStdWString(c.name)));
        }
    }

    void supportedFormatsStillDecodeIncludingWrongExtension() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::wstring base = platform::normalizeSeparators(tmp.path().toStdWString());
        QImage img(48, 24, QImage::Format_RGBA8888);
        img.fill(QColor(10, 200, 30, 255));
        for (const char* fmt : {"PNG", "JPG", "BMP", "GIF", "WEBP"}) {
            const QString p = tmp.filePath(QStringLiteral("ok.") + QString::fromLatin1(fmt).toLower());
            if (!img.save(p, fmt)) continue;  // plugin unavailable in this Qt build
            const auto r = decodeFile(platform::normalizeSeparators(p.toStdWString()));
            QVERIFY2(!r.decode_failed, fmt);
            QCOMPARE(int(r.orig_width), 48);
            QCOMPARE(int(r.orig_height), 24);
        }
        // PNG bytes saved under a .jpg name still decode (content-based container detection preserved)
        writeBytes(base + IAO_P(L"\\png_as_jpg.jpg"), makePng());
        QVERIFY(!decodeFile(base + IAO_P(L"\\png_as_jpg.jpg")).decode_failed);
    }

    void iccAndCompressedMetadataAreStrippedBeforeDecode() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::wstring base = platform::normalizeSeparators(tmp.path().toStdWString());
        const QByteArray with_icc = makePng(QColorSpace(QColorSpace::DisplayP3));
        QVERIFY2(with_icc.contains("iCCP"), "fixture must carry an embedded ICC profile");
        writeBytes(base + IAO_P(L"\\icc.png"), with_icc);
        auto r = decodeFile(base + IAO_P(L"\\icc.png"));
        QVERIFY(!r.decode_failed);
        QVERIFY2(!r.image.colorSpace().isValid(), "ICC profile must never be parsed by Qt");

        // Malformed compressed ancillary chunks (CVE-2026-46675 trigger shape) must be dropped, not parsed.
        const QByteArray bad_chunks = buildPngChunk("zTXt", QByteArray("k\0\x01garbage-not-zlib", 18)) +
                                      buildPngChunk("iTXt", QByteArray("k\0\x01\0\0\0\0bad", 11)) +
                                      buildPngChunk("iCCP", QByteArray("n\0\0\x78\x9c\xff\xff", 7));
        writeBytes(base + IAO_P(L"\\badchunks.png"), injectPngChunks(makePng(), bad_chunks));
        r = decodeFile(base + IAO_P(L"\\badchunks.png"));
        QVERIFY(!r.decode_failed);
        QCOMPARE(int(r.orig_width), 32);

        // Out-of-range parametric ICC (CVE-2025-5992 shape): garbage profile bytes inside a syntactically valid iCCP chunk
        QByteArray iccp = QByteArray("p\0\0", 3) + QByteArray(512, '\xFF');
        writeBytes(base + IAO_P(L"\\badicc.png"), injectPngChunks(makePng(), buildPngChunk("iCCP", iccp)));
        r = decodeFile(base + IAO_P(L"\\badicc.png"));
        QVERIFY(!r.decode_failed);
        QVERIFY(!r.image.colorSpace().isValid());
    }

    void svgIconsStillWorkWithoutImageFormatPlugin() {
        // Trusted built-in UI SVGs are rendered by the icon engine (Qt6Svg + iconengines/qsvgicon), never by
        // imageformats/qsvg. When IAO_PLUGIN_ROOT points at the shipped package, the plugin is absent.
        if (qEnvironmentVariableIsSet("IAO_PLUGIN_ROOT")) {
            const auto fmts = QImageReader::supportedImageFormats();
            QVERIFY2(!fmts.contains("svg") && !fmts.contains("svgz"), "qsvg image plugin must not be loadable");
        }
        if (!QFile::exists(QStringLiteral(":/assets/check.svg"))) QSKIP("UI resources not linked");
        const QIcon icon(QStringLiteral(":/assets/check.svg"));
        QVERIFY(!icon.isNull());
        QVERIFY(!icon.pixmap(16, 16).isNull());

        QCheckBox box;
        box.setStyleSheet(QStringLiteral(
            "QCheckBox::indicator{width:16px;height:16px;border:1px solid #000;background:#222;}"
            "QCheckBox::indicator:checked{image:url(:/assets/check.svg);}"));
        box.resize(40, 24);
        box.show();
        QVERIFY(QTest::qWaitForWindowExposed(&box));
        const QImage unchecked = box.grab().toImage();
        box.setChecked(true);
        QCoreApplication::processEvents();
        const QImage checked = box.grab().toImage();
        QVERIFY2(unchecked != checked, "stylesheet SVG indicator must render");
    }

    // ---------------- PT-AUD-003 ----------------
    void coordinatorSubmitStressNoQueueRace() {
        OperationCoordinator coord;
        qRegisterMetaType<iao::OperationProgress>();
        qRegisterMetaType<iao::OperationOutcome>();
        std::atomic<int> executed{0};
        // submit() emits from the producer threads. QSignalSpy only became thread-safe in later Qt 6 releases, so the
        // signals are recorded here under our own lock (the app itself receives them through queued connections).
        std::mutex rec_mutex;
        std::atomic<int> finished_count{0};
        std::vector<iao::OperationProgress> progress;
        QObject::connect(&coord, &OperationCoordinator::operationFinished, &coord, [&]() { finished_count.fetch_add(1); }, Qt::DirectConnection);
        QObject::connect(&coord, &OperationCoordinator::progressChanged, &coord,
                         [&](const iao::OperationProgress& p) {
                             std::lock_guard lk(rec_mutex);
                             progress.push_back(p);
                         },
                         Qt::DirectConnection);
        constexpr int kThreads = 4;
        constexpr int kPer = 60;
        std::vector<std::thread> producers;
        std::atomic<int> accepted{0};
        for (int t = 0; t < kThreads; ++t) {
            producers.emplace_back([&, t]() {
                for (int i = 0; i < kPer; ++i) {
                    OperationCoordinator::TaskSpec spec;
                    spec.operation_type = "stress";
                    spec.project_id = "p" + std::to_string(t);
                    spec.initial_total_files = 7;
                    spec.work_fn = [&](const EngineProgressSink&) {
                        executed.fetch_add(1);
                        OperationOutcome o;
                        o.ok = true;
                        return o;
                    };
                    if (coord.submit(std::move(spec), /*reject_if_busy=*/false)) accepted.fetch_add(1);
                }
            });
        }
        for (auto& th : producers) th.join();
        QCOMPARE(accepted.load(), kThreads * kPer);
        QTRY_COMPARE_WITH_TIMEOUT(finished_count.load(), kThreads * kPer, 20000);
        QCOMPARE(executed.load(), kThreads * kPer);
        // Every submit() produced a well-formed Queued snapshot built from its own spec
        int queued_seen = 0;
        std::lock_guard lk(rec_mutex);
        for (const auto& p : progress) {
            if (p.current_phase == OperationPhase::Queued) {
                ++queued_seen;
                QCOMPARE(p.operation_type, std::string("stress"));
                QCOMPARE(int(p.total_files), 7);
                QVERIFY(!p.operation_id.empty());
            }
        }
        QCOMPARE(queued_seen, kThreads * kPer);
        coord.shutdown();
    }

    // ---------------- PT-AUD-001 ----------------
    void workspaceRenameRelocatesSiblingRecoveryAndRewritesJournal() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::wstring base = platform::normalizeSeparators(tmp.path().toStdWString());
        const std::wstring ws = base + IAO_P(L"\\OldWS");
        std::filesystem::create_directories(ws + IAO_P(L"\\sub"));
        writeBytes(ws + IAO_P(L"\\sub\\a.png"), makePng());
        std::string batch_id;
        {
            auto j = DurableRecoveryJournal::forWorkspace(ws, "proj1");
            JournalEntryRecord e;
            e.idx = 0;
            e.source = ws + IAO_P(L"\\sub\\a.png");
            e.target = j->managedStorageRoot() + IAO_P(L"\\x\\a.png");
            e.temporary = j->managedStorageRoot() + IAO_P(L"\\x\\a.png.tmp");
            e.state = "done";
            std::string err;
            const auto id = j->beginBatch("managed_delete", {e}, &err);
            QVERIFY2(id.has_value(), err.c_str());
            batch_id = *id;
            std::filesystem::create_directories(j->managedStorageRoot() + IAO_P(L"\\x"));
            writeBytes(j->managedStorageRoot() + IAO_P(L"\\x\\a.png"), makePng());
            j->close();
        }
        const std::wstring old_rec = base + IAO_P(L"\\.OldWS.iao-recovery");
        QVERIFY(std::filesystem::exists(old_rec));

        const auto out = FilesystemEngine::renameWorkspaceRoot(ws, L"NewWS");
        QVERIFY2(out.ok, out.message.c_str());
        const std::wstring new_ws = base + IAO_P(L"\\NewWS");
        const std::wstring new_rec = base + IAO_P(L"\\.NewWS.iao-recovery");
        QVERIFY(std::filesystem::exists(new_ws + IAO_P(L"\\sub\\a.png")));
        QVERIFY2(std::filesystem::exists(new_rec + IAO_P(L"\\journal_v2.db")), "recovery storage must follow the Workspace as a SIBLING");
        QVERIFY(std::filesystem::exists(new_rec + IAO_P(L"\\stored\\x\\a.png")));
        QVERIFY(!std::filesystem::exists(old_rec));
        QVERIFY2(!std::filesystem::exists(new_ws + IAO_P(L"\\.OldWS.iao-recovery")), "must not look inside the Workspace");
        QVERIFY(!std::filesystem::exists(new_ws + IAO_P(L"\\.NewWS.iao-recovery")));

        auto j2 = DurableRecoveryJournal::forWorkspace(new_ws, "proj1");
        const auto rec = j2->getBatch(batch_id);
        QVERIFY2(rec.has_value(), "owned batch must remain visible after rename");
        QVERIFY(platform::equalsOrdinalIgnoreCase(rec->workspace, new_ws));
        QVERIFY(platform::equalsOrdinalIgnoreCase(rec->entries.at(0).source, new_ws + IAO_P(L"\\sub\\a.png")));
        QVERIFY(platform::equalsOrdinalIgnoreCase(rec->entries.at(0).target, new_rec + IAO_P(L"\\stored\\x\\a.png")));
    }

    void workspaceRenameWithoutRecoveryStorageStillWorks() {
        QTemporaryDir tmp;
        const std::wstring base = platform::normalizeSeparators(tmp.path().toStdWString());
        std::filesystem::create_directories(base + IAO_P(L"\\W1"));
        const auto out = FilesystemEngine::renameWorkspaceRoot(base + IAO_P(L"\\W1"), L"W2");
        QVERIFY2(out.ok, out.message.c_str());
        QVERIFY(std::filesystem::exists(base + IAO_P(L"\\W2")));
        QVERIFY(!std::filesystem::exists(base + IAO_P(L"\\W1")));
    }

    void workspaceRenameRefusesRecoveryCollisionWithoutMutation() {
        QTemporaryDir tmp;
        const std::wstring base = platform::normalizeSeparators(tmp.path().toStdWString());
        std::filesystem::create_directories(base + IAO_P(L"\\A"));
        std::filesystem::create_directories(base + IAO_P(L"\\.A.iao-recovery"));
        writeBytes(base + IAO_P(L"\\.A.iao-recovery\\keep.txt"), "keep");
        std::filesystem::create_directories(base + IAO_P(L"\\.B.iao-recovery"));  // collision at destination
        writeBytes(base + IAO_P(L"\\.B.iao-recovery\\other.txt"), "other");
        const auto out = FilesystemEngine::renameWorkspaceRoot(base + IAO_P(L"\\A"), L"B");
        QVERIFY(!out.ok);
        QVERIFY(std::filesystem::exists(base + IAO_P(L"\\A")));
        QVERIFY(!std::filesystem::exists(base + IAO_P(L"\\B")));
        QCOMPARE(readBytes(base + IAO_P(L"\\.A.iao-recovery\\keep.txt")), QByteArray("keep"));
        QCOMPARE(readBytes(base + IAO_P(L"\\.B.iao-recovery\\other.txt")), QByteArray("other"));
    }

    void workspaceRenameDestinationCollisionAndPermissionLikeFailure() {
        QTemporaryDir tmp;
        const std::wstring base = platform::normalizeSeparators(tmp.path().toStdWString());
        std::filesystem::create_directories(base + IAO_P(L"\\A"));
        std::filesystem::create_directories(base + IAO_P(L"\\B"));
        QVERIFY(!FilesystemEngine::renameWorkspaceRoot(base + IAO_P(L"\\A"), L"B").ok);
        QVERIFY(std::filesystem::exists(base + IAO_P(L"\\A")));
        // A held handle on the Workspace itself makes the OS refuse the rename -> fail closed, nothing moved
#ifdef _WIN32
        HANDLE h = CreateFileW((base + IAO_P(L"\\A")).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                               FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        QVERIFY(h != INVALID_HANDLE_VALUE);
        const auto out = FilesystemEngine::renameWorkspaceRoot(base + IAO_P(L"\\A"), L"C");
        CloseHandle(h);
#else
        QSKIP("Windows refuses to rename a folder with an open handle; Linux allows it, so there is nothing to test.");
        const OperationOutcome out{};
#endif
        QVERIFY(!out.ok);
        QVERIFY(std::filesystem::exists(base + IAO_P(L"\\A")));
        QVERIFY(!std::filesystem::exists(base + IAO_P(L"\\C")));
    }

    void workspaceRenameRollsBackWhenRecoveryDirIsLocked() {
        QTemporaryDir tmp;
        const std::wstring base = platform::normalizeSeparators(tmp.path().toStdWString());
        std::filesystem::create_directories(base + IAO_P(L"\\A"));
        writeBytes(base + IAO_P(L"\\A\\f.png"), makePng());
        std::filesystem::create_directories(base + IAO_P(L"\\.A.iao-recovery"));
        writeBytes(base + IAO_P(L"\\.A.iao-recovery\\locked.bin"), "x");
#ifdef _WIN32
        HANDLE h = CreateFileW((base + IAO_P(L"\\.A.iao-recovery\\locked.bin")).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        QVERIFY(h != INVALID_HANDLE_VALUE);
        const auto out = FilesystemEngine::renameWorkspaceRoot(base + IAO_P(L"\\A"), L"B");
        CloseHandle(h);
#else
        QSKIP("Windows refuses to rename a folder with an open handle; Linux allows it, so there is nothing to test.");
        const OperationOutcome out{};
#endif
        QVERIFY(!out.ok);
        QVERIFY2(out.message.find("rolled back") != std::string::npos, out.message.c_str());
        QVERIFY(std::filesystem::exists(base + IAO_P(L"\\A\\f.png")));
        QVERIFY(!std::filesystem::exists(base + IAO_P(L"\\B")));
        QCOMPARE(readBytes(base + IAO_P(L"\\.A.iao-recovery\\locked.bin")), QByteArray("x"));
        QVERIFY(!std::filesystem::exists(base + IAO_P(L"\\.B.iao-recovery")));
    }

    void workspaceRenameRollsBackWhenJournalCannotBeRewritten() {
        QTemporaryDir tmp;
        const std::wstring base = platform::normalizeSeparators(tmp.path().toStdWString());
        std::filesystem::create_directories(base + IAO_P(L"\\A"));
        std::filesystem::create_directories(base + IAO_P(L"\\.A.iao-recovery"));
        const QByteArray junk(2048, '\x7B');  // not a SQLite database
        writeBytes(base + IAO_P(L"\\.A.iao-recovery\\journal_v2.db"), junk);
        const auto out = FilesystemEngine::renameWorkspaceRoot(base + IAO_P(L"\\A"), L"B");
        QVERIFY(!out.ok);
        QVERIFY(std::filesystem::exists(base + IAO_P(L"\\A")));
        QVERIFY(!std::filesystem::exists(base + IAO_P(L"\\B")));
        QCOMPARE(readBytes(base + IAO_P(L"\\.A.iao-recovery\\journal_v2.db")), junk);  // recovery record preserved byte-for-byte
        QVERIFY(!std::filesystem::exists(base + IAO_P(L"\\.B.iao-recovery")));
    }

    // ---------------- PT-AUD-005 ----------------
    void metadataFailureIsReportedAndSuccessPreservesUserData() {
        QTemporaryDir tmp;
        const std::wstring base = platform::normalizeSeparators(tmp.path().toStdWString());
        std::filesystem::create_directories(base + IAO_P(L"\\WS\\sub"));
        ProjectRegistry reg(base + IAO_P(L"\\projects.json"));
        auto p = reg.create("P", base + IAO_P(L"\\WS"), {});
        QVERIFY(p.has_value());
        MetadataRepository repo(base + IAO_P(L"\\metadata"));
        const std::wstring asset = base + IAO_P(L"\\WS\\sub\\x.png");
        QVERIFY(repo.setFavorite(p->id, asset, true));
        QVERIFY(repo.addTag(p->id, asset, "t1"));

        // Failure: metadata store that cannot be opened -> explicit false (not silently ignored)
        writeBytes(base + IAO_P(L"\\notadir"), "file");
        MetadataRepository broken(base + IAO_P(L"\\notadir"));
        MetadataPathUpdate upd;
        upd.kind = "workspace_rename";
        upd.old_path = base + IAO_P(L"\\WS");
        upd.new_path = base + IAO_P(L"\\WS2");
        upd.is_dir = true;
        std::string err;
        QVERIFY(!broken.applyPathUpdates(p->id, {upd}, &err));
        QVERIFY(!err.empty());

        // Registry snapshot rollback
        const ProjectEntry snapshot = *reg.get(p->id);
        std::filesystem::rename(base + IAO_P(L"\\WS"), base + IAO_P(L"\\WS2"));
        QVERIFY(reg.reconnectWorkspace(p->id, base + IAO_P(L"\\WS2"), &err).has_value());
        QVERIFY(platform::equalsOrdinalIgnoreCase(reg.get(p->id)->workspace, base + IAO_P(L"\\WS2")));
        QVERIFY(reg.restoreWorkspaceSnapshot(snapshot, &err));
        QVERIFY(platform::equalsOrdinalIgnoreCase(reg.get(p->id)->workspace, base + IAO_P(L"\\WS")));
        QVERIFY(reg.reconnectWorkspace(p->id, base + IAO_P(L"\\WS2"), &err).has_value());

        // Success: user metadata follows the renamed root and stays isolated to its project
        QVERIFY(repo.applyPathUpdates(p->id, {upd}, &err));
        const std::wstring moved = base + IAO_P(L"\\WS2\\sub\\x.png");
        const auto map = repo.getProjectAssetMetadataMap(p->id);
        bool found_new = false;
        for (const auto& [k, v] : map) {
            QVERIFY2(!platform::equalsOrdinalIgnoreCase(k, asset), "no row may remain under the old root");
            if (platform::equalsOrdinalIgnoreCase(k, moved)) {
                found_new = true;
                QVERIFY(v.favorite);
                QVERIFY(std::find(v.tags.begin(), v.tags.end(), std::string("t1")) != v.tags.end());
            }
        }
        QVERIFY2(found_new, "favorite/tag must follow the renamed Workspace");
    }
};

int main(int argc, char** argv) {
    // Optional: restrict Qt plugin lookup to the shipped package folder to prove SVG decoding is unreachable there.
    const QByteArray plugin_root = qgetenv("IAO_PLUGIN_ROOT");
    if (!plugin_root.isEmpty()) {
        QCoreApplication::setLibraryPaths({QString::fromLocal8Bit(plugin_root)});
    }
    QApplication app(argc, argv);
    Q_INIT_RESOURCE(resources);
    TestSecurityHardening t;
    return QTest::qExec(&t, argc, argv);
}

#include "test_security_hardening.moc"
