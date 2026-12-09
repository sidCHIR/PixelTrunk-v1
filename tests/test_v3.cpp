// Tests for the v2.1 work: extra game formats (PSD / Aseprite / DDS / QOI), export to folder or ZIP,
// engine sync, the Free / Pro editions, the floating browser and online backup (PKCE, tokens, DPAPI, uploads
// against a local mock server).
#include "test_paths.hpp"
#include "core/edition.hpp"
#include "core/engine_sync.hpp"
#include "core/extra_formats.hpp"
#include "core/library_ops.hpp"
#include "core/online_drive.hpp"
#include "core/thumbnail_pipeline.hpp"
#include "core/types.hpp"
#include "platform/windows_platform.hpp"
#include "ui/floating_browser.hpp"
#include "core/asset_index.hpp"
#include "core/directory_scanner.hpp"
#include <QListWidget>

#include <QApplication>
#include <QDateTime>
#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkProxy>
#include <QSslSocket>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QUrlQuery>
#include <QtTest>

#include <filesystem>
#include <fstream>
#include <thread>

#include "miniz.h"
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

struct Bytes {
    QByteArray b;
    Bytes& u8(int v) { b.append(static_cast<char>(v & 0xFF)); return *this; }
    Bytes& le16(int v) { return u8(v).u8(v >> 8); }
    Bytes& le32(std::uint32_t v) { return le16(static_cast<int>(v & 0xFFFF)).le16(static_cast<int>(v >> 16)); }
    Bytes& be16(int v) { return u8(v >> 8).u8(v); }
    Bytes& be32(std::uint32_t v) { return be16(static_cast<int>(v >> 16)).be16(static_cast<int>(v & 0xFFFF)); }
    Bytes& raw(const QByteArray& r) { b.append(r); return *this; }
    Bytes& zeros(int n) { b.append(QByteArray(n, '\0')); return *this; }
};

// 2x2 QOI using only QOI_OP_RGBA chunks: red, green / blue, white(alpha 128).
QByteArray makeQoi() {
    Bytes q;
    q.raw("qoif").be32(2).be32(2).u8(4).u8(0);
    const int px[4][4] = {{255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 255, 128}};
    for (const auto& p : px) q.u8(0xFF).u8(p[0]).u8(p[1]).u8(p[2]).u8(p[3]);
    q.zeros(7).u8(1);
    return q.b;
}

// 3x2 RGB PSD, raw planar data.
QByteArray makePsd() {
    Bytes p;
    p.raw("8BPS").be16(1).zeros(6).be16(3).be32(2).be32(3).be16(8).be16(3);
    p.be32(0).be32(0).be32(0);  // colour mode data, resources, layers
    p.be16(0);                  // raw
    const int r[6] = {255, 0, 0, 10, 20, 30}, g[6] = {0, 255, 0, 40, 50, 60}, b[6] = {0, 0, 255, 70, 80, 90};
    for (int v : r) p.u8(v);
    for (int v : g) p.u8(v);
    for (int v : b) p.u8(v);
    return p.b;
}

QByteArray ddsHeader(int w, int h, std::uint32_t pf_flags, const char* fourcc, std::uint32_t bits, std::uint32_t rm, std::uint32_t gm,
                     std::uint32_t bm, std::uint32_t am) {
    Bytes d;
    d.raw("DDS ").le32(124).le32(0x1007).le32(static_cast<std::uint32_t>(h)).le32(static_cast<std::uint32_t>(w)).le32(0).le32(0).le32(1);
    d.zeros(44);
    d.le32(32).le32(pf_flags);
    d.raw(QByteArray(fourcc, 4));
    d.le32(bits).le32(rm).le32(gm).le32(bm).le32(am);
    d.le32(0x1000).zeros(16);
    return d.b;
}

// 4x4 BC1 block that is a single colour (pure red: 565 0xF800 for both endpoints, all indices 0).
QByteArray makeDdsBc1() {
    Bytes d;
    d.raw(ddsHeader(4, 4, 0x4, "DXT1", 0, 0, 0, 0, 0));
    d.le16(0xF800).le16(0xF800).le32(0);
    return d.b;
}

// 2x1 uncompressed BGRA.
QByteArray makeDdsBgra() {
    Bytes d;
    d.raw(ddsHeader(2, 1, 0x41, "\0\0\0\0", 32, 0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000));
    d.u8(0).u8(0).u8(255).u8(255);    // red
    d.u8(255).u8(0).u8(0).u8(128);    // blue, half alpha
    return d.b;
}

// Two-frame 2x2 RGBA Aseprite file with one visible layer; frame 1 raw red, frame 2 zlib-compressed blue.
QByteArray makeAseprite() {
    auto chunk = [](int type, const QByteArray& body) {
        Bytes c;
        c.le32(static_cast<std::uint32_t>(6 + body.size())).le16(type).raw(body);
        return c.b;
    };
    Bytes layer;
    layer.le16(1).le16(0).le16(0).le16(0).le16(0).le16(0).u8(255).zeros(3).le16(4).raw("Base");
    auto celBody = [](int cel_type, const QByteArray& px) {
        Bytes c;
        c.le16(0).le16(0).le16(0).u8(255).le16(cel_type).le16(0).zeros(5).le16(2).le16(2).raw(px);
        return c.b;
    };
    QByteArray red, blue;
    for (int i = 0; i < 4; ++i) red.append(QByteArray("\xFF\x00\x00\xFF", 4)), blue.append(QByteArray("\x00\x00\xFF\xFF", 4));
    std::vector<unsigned char> comp(256);
    mz_ulong comp_len = static_cast<mz_ulong>(comp.size());
    mz_compress(comp.data(), &comp_len, reinterpret_cast<const unsigned char*>(blue.constData()), static_cast<mz_ulong>(blue.size()));
    const QByteArray blue_z(reinterpret_cast<const char*>(comp.data()), static_cast<int>(comp_len));

    auto frame = [](const std::vector<QByteArray>& chunks, int duration) {
        QByteArray body;
        for (const auto& c : chunks) body += c;
        Bytes f;
        f.le32(static_cast<std::uint32_t>(16 + body.size())).le16(0xF1FA).le16(static_cast<int>(chunks.size())).le16(duration).zeros(2)
            .le32(static_cast<std::uint32_t>(chunks.size())).raw(body);
        return f.b;
    };
    const QByteArray f1 = frame({chunk(0x2004, layer.b), chunk(0x2005, celBody(0, red))}, 120);
    const QByteArray f2 = frame({chunk(0x2005, celBody(2, blue_z))}, 80);
    Bytes h;
    h.le32(static_cast<std::uint32_t>(128 + f1.size() + f2.size())).le16(0xA5E0).le16(2).le16(2).le16(2).le16(32).le32(1).le16(100)
        .le32(0).le32(0).u8(0).zeros(3).le16(0).u8(1).u8(1).le16(0).le16(0).le16(16).le16(16).zeros(84);
    return h.b + f1 + f2;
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

}  // namespace

namespace {
const char* const kRaw0 = "{\"access_token\":\"A\",\"refresh_token\":\"R\",\"expires_in\":3600,\"token_type\":\"Bearer\"}";
const char* const kRaw1 = "{\"error\":\"invalid_grant\",\"error_description\":\"Code expired\"}";
const char* const kRawShipped = "{\"google\":{\"client_id\":\"shipped.apps.googleusercontent.com\",\"client_secret\":\"gs\"},\"dropbox\":{\"client_id\":\"shipped-dbx\"}}";
const char* const kRawMine = "{\"dropbox\":{\"client_id\":\"mine\"}}";
const char* const kRaw2 = "{\"dropbox\":{\"client_id\":\"dbx-key\",\"api_base\":\"http://127.0.0.1:1\"},\"google\":{\"client_id\":\"g\",\"client_secret\":\"s\"}}";
const char* const kRaw3 = "{\"access_token\":\"fresh\",\"expires_in\":3600,\"refresh_token\":\"rotated\"}";
const char* const kRaw4 = "{\"session_id\":\"S1\"}";
const char* const kRaw5 = "{\"uploadUrl\":\"";
const char* const kRaw6 = "/session/xyz\"}";
const char* const kRaw7 = "{\"files\":[]}";
const char* const kRaw8 = "{\"id\":\"F";
const char* const kRaw9 = "{\"id\":\"file1\"}";
const char* const kRaw10 = "{\"error_summary\":\"path/insufficient_space/\"}";
}  // namespace

class TestV3 : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy); }

    // ------------------------------------------------------------------ formats
    void formatDetectionCoversNewExtensions() {
        QCOMPARE(parseImageFormat(L"psd"), ImageFormat::PSD);
        QCOMPARE(parseImageFormat(L"ASEPRITE"), ImageFormat::ASE);
        QCOMPARE(parseImageFormat(L"ase"), ImageFormat::ASE);
        QCOMPARE(parseImageFormat(L"dds"), ImageFormat::DDS);
        QCOMPARE(parseImageFormat(L"qoi"), ImageFormat::QOI);
        QCOMPARE(parseImageFormat(L"svg"), ImageFormat::SVG);
        QCOMPARE(parseImageFormat(L"tiff"), ImageFormat::TIFF);
        QVERIFY(isExtraImageFormat(ImageFormat::PSD));
        QVERIFY(!isExtraImageFormat(ImageFormat::PNG));
    }

    void qoiDecodes() {
        std::string err;
        const QImage img = decodeQoi(makeQoi(), &err);
        QVERIFY2(!img.isNull(), err.c_str());
        QCOMPARE(img.size(), QSize(2, 2));
        QCOMPARE(img.pixel(0, 0), qRgba(255, 0, 0, 255));
        QCOMPARE(img.pixel(1, 0), qRgba(0, 255, 0, 255));
        QCOMPARE(img.pixel(0, 1), qRgba(0, 0, 255, 255));
        QCOMPARE(qAlpha(img.pixel(1, 1)), 128);
    }

    void psdCompositeDecodes() {
        std::string err;
        const QImage img = decodePsd(makePsd(), &err);
        QVERIFY2(!img.isNull(), err.c_str());
        QCOMPARE(img.size(), QSize(3, 2));
        QCOMPARE(QColor(img.pixel(0, 0)).rgb() & 0xFFFFFF, 0xFF0000u);
        QCOMPARE(QColor(img.pixel(2, 0)).rgb() & 0xFFFFFF, 0x0000FFu);
        QCOMPARE(qRed(img.pixel(1, 1)), 20);
        QCOMPARE(qGreen(img.pixel(1, 1)), 50);
        QCOMPARE(qBlue(img.pixel(1, 1)), 80);
    }

    void ddsBc1AndUncompressedDecode() {
        std::string err;
        QImage bc1 = decodeDds(makeDdsBc1(), &err);
        QVERIFY2(!bc1.isNull(), err.c_str());
        QCOMPARE(bc1.size(), QSize(4, 4));
        QVERIFY(qRed(bc1.pixel(3, 3)) > 240 && qGreen(bc1.pixel(3, 3)) < 10);
        QImage raw = decodeDds(makeDdsBgra(), &err);
        QVERIFY2(!raw.isNull(), err.c_str());
        QCOMPARE(qRed(raw.pixel(0, 0)), 255);
        QCOMPARE(qBlue(raw.pixel(1, 0)), 255);
        QCOMPARE(qAlpha(raw.pixel(1, 0)), 128);
    }

    void asepriteFramesAndDurations() {
        std::vector<int> durations;
        std::string err;
        const auto frames = decodeAseprite(makeAseprite(), &durations, &err);
        QCOMPARE(int(frames.size()), 2);
        QCOMPARE(durations, (std::vector<int>{120, 80}));
        QCOMPARE(frames[0].pixel(1, 1), qRgba(255, 0, 0, 255));
        QCOMPARE(frames[1].pixel(0, 0), qRgba(0, 0, 255, 255));
    }

    void damagedFilesFailCleanly() {
        QByteArray psd = makePsd();
        psd.truncate(40);
        QVERIFY(decodePsd(psd).isNull());
        QVERIFY(decodeDds(QByteArray("DDS ") + QByteArray(200, '\xFF')).isNull());
        QVERIFY(decodeQoi(QByteArray("qoif") + QByteArray(10, '\xFF')).isNull());
        QByteArray ase = makeAseprite();
        ase.truncate(150);
        QVERIFY(decodeAseprite(ase).empty() || decodeAseprite(ase).size() < 2);
        // Random garbage must never crash.
        for (int i = 0; i < 200; ++i) {
            QByteArray junk = makeAseprite();
            for (int k = 0; k < 6; ++k) junk[QRandomGenerator::global()->bounded(junk.size())] = static_cast<char>(QRandomGenerator::global()->bounded(256));
            (void)decodeAseprite(junk);
            QByteArray p = makePsd();
            p[QRandomGenerator::global()->bounded(p.size())] = static_cast<char>(QRandomGenerator::global()->bounded(256));
            (void)decodePsd(p);
        }
    }

    void thumbnailPipelineReadsExtraFormats() {
        QTemporaryDir tmp;
        const std::wstring qoi = base(tmp) + IAO_P(L"\\tile.qoi");
        writeBytes(qoi, makeQoi());
        std::string err;
        const QImage img = decodeExtraImage(qoi, ImageFormat::QOI, 64, &err);
        QVERIFY2(!img.isNull(), err.c_str());
        QCOMPARE(img.size(), QSize(2, 2));
    }

    // ------------------------------------------------------------------ export
    void exportToFolderKeepsFoldersAndNeverOverwrites() {
        QTemporaryDir src, dst;
        writeBytes(base(src) + IAO_P(L"\\chars\\hero.png"), "PNGDATA");
        writeBytes(base(src) + IAO_P(L"\\sfx\\jump.wav"), "RIFFDATA");
        std::vector<ExportItem> items = {{base(src) + IAO_P(L"\\chars\\hero.png"), L"chars"}, {base(src) + IAO_P(L"\\sfx\\jump.wav"), L"sfx"}};
        ExportOptions o;
        o.destination = base(dst) + IAO_P(L"\\out");
        o.credits_markdown = "# Credits\nKenney";
        auto r = exportAssets(items, o);
        QVERIFY2(r.ok, r.message.c_str());
        QCOMPARE(readBytes(o.destination + IAO_P(L"\\chars\\hero.png")), QByteArray("PNGDATA"));
        QCOMPARE(readBytes(o.destination + IAO_P(L"\\sfx\\jump.wav")), QByteArray("RIFFDATA"));
        QVERIFY(readBytes(o.destination + IAO_P(L"\\CREDITS.md")).contains("Kenney"));

        writeBytes(o.destination + IAO_P(L"\\chars\\hero.png"), "EDITED");
        r = exportAssets(items, o);
        QCOMPARE(readBytes(o.destination + IAO_P(L"\\chars\\hero.png")), QByteArray("EDITED"));  // untouched
        QVERIFY(fs::exists(fs::path(o.destination + IAO_P(L"\\chars\\hero (2).png"))) || !r.skipped.empty());
    }

    void exportFlatConvertsToPng() {
        QTemporaryDir src, dst;
        writeBytes(base(src) + IAO_P(L"\\a\\tile.qoi"), makeQoi());
        ExportOptions o;
        o.destination = base(dst);
        o.keep_folders = false;
        o.convert_to_png = true;
        auto r = exportAssets({{base(src) + IAO_P(L"\\a\\tile.qoi"), L"a"}}, o);
        QVERIFY2(r.ok, r.message.c_str());
        QImage png(QString::fromStdWString(base(dst) + IAO_P(L"\\tile.png")));
        QVERIFY(!png.isNull());
        QCOMPARE(png.size(), QSize(2, 2));
    }

    void exportZipIncludesObjDependencies() {
        QTemporaryDir src, dst;
        writeBytes(base(src) + IAO_P(L"\\m\\crate.obj"), "mtllib crate.mtl\nv 0 0 0\n");
        writeBytes(base(src) + IAO_P(L"\\m\\crate.mtl"), "newmtl wood\nmap_Kd wood.png\n");
        writeBytes(base(src) + IAO_P(L"\\m\\wood.png"), "PNG");
        ExportOptions o;
        o.destination = base(dst) + IAO_P(L"\\pack.zip");
        o.as_zip = true;
        o.credits_markdown = "thanks";
        auto r = exportAssets({{base(src) + IAO_P(L"\\m\\crate.obj"), L"models"}}, o);
        QVERIFY2(r.ok, r.message.c_str());
        mz_zip_archive zip{};
        const QByteArray zpath = QString::fromStdWString(o.destination).toLocal8Bit();
        QVERIFY(mz_zip_reader_init_file(&zip, zpath.constData(), 0));
        QStringList names;
        for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&zip); ++i) {
            char name[512];
            mz_zip_reader_get_filename(&zip, i, name, sizeof name);
            names << QString::fromUtf8(name);
        }
        mz_zip_reader_end(&zip);
        QVERIFY2(names.contains(QStringLiteral("models/crate.obj")), qPrintable(names.join(',')));
        QVERIFY2(names.contains(QStringLiteral("models/crate.mtl")), qPrintable(names.join(',')));
        QVERIFY2(names.contains(QStringLiteral("models/wood.png")), qPrintable(names.join(',')));
        QVERIFY(names.contains(QStringLiteral("CREDITS.md")));
    }

    // ------------------------------------------------------------------ engine sync
    void engineSyncTracksBothSides() {
        QTemporaryDir ws, eng, data;
        const std::wstring src = base(ws) + IAO_P(L"\\hero.png"), dst = base(eng) + IAO_P(L"\\assets\\hero.png");
        writeBytes(src, "v1");
        writeBytes(dst, "v1");
        const std::wstring store_file = base(data) + IAO_P(L"\\sync.json");
        {
            EngineSyncStore store(store_file);
            store.remember(base(eng), {{src, dst}});
            QVERIFY(store.save());
            auto st = store.status(false);
            QCOMPARE(int(st.size()), 1);
            QCOMPARE(st[0].state, SyncState::InSync);
        }
        EngineSyncStore store(store_file);  // reload from disk
        QCOMPARE(int(store.records().size()), 1);
        writeBytes(src, "version two");
        QCOMPARE(store.status(false)[0].state, SyncState::SourceChanged);
        std::vector<std::wstring> updated;
        QCOMPARE(store.pushChanges(false, &updated), 1);
        QCOMPARE(readBytes(dst), QByteArray("version two"));
        QCOMPARE(store.status(false)[0].state, SyncState::InSync);

        writeBytes(dst, "edited in Godot");
        QCOMPARE(store.status(false)[0].state, SyncState::EngineChanged);
        QCOMPARE(store.pushChanges(false), 0);
        QCOMPARE(readBytes(dst), QByteArray("edited in Godot"));  // never overwritten automatically

        writeBytes(src, "both edited!!");
        QCOMPARE(store.status(false)[0].state, SyncState::BothChanged);
        QVERIFY(store.pullFromEngine(src));
        QCOMPARE(readBytes(src), QByteArray("edited in Godot"));
        QCOMPARE(store.status(false)[0].state, SyncState::InSync);

        fs::remove(fs::path(dst));
        QCOMPARE(store.status(false)[0].state, SyncState::EngineMissing);
        QCOMPARE(store.pushChanges(true), 1);
        QVERIFY(fs::exists(fs::path(dst)));
        fs::remove(fs::path(src));
        QCOMPARE(store.status(false)[0].state, SyncState::SourceMissing);
        store.forget(base(eng));
        QVERIFY(store.records().empty());
    }

    // ------------------------------------------------------------------ editions
    void editionGating() {
#if defined(PIXELTRUNK_EDITION_FREE)
        QVERIFY(!isPro());
        forceFreeEditionForTesting(false);
        QVERIFY(!isPro());  // a Free build can't be raised
#else
        QVERIFY(isPro());
        QCOMPARE(QByteArray(editionName()), QByteArray("Pro"));
        forceFreeEditionForTesting(true);
        QVERIFY(!isPro());
        for (auto f : {ProFeature::EngineIntegration, ProFeature::SendToEngine, ProFeature::FloatingBrowser, ProFeature::AdvancedDragDrop,
                       ProFeature::EngineSync, ProFeature::OnlineBackup}) {
            QVERIFY(!featureAvailable(f));
            QVERIFY(QByteArray(proFeatureName(f)).size() > 5);
        }
        forceFreeEditionForTesting(false);
        QVERIFY(isPro());
#endif
    }

    // ------------------------------------------------------------------ floating browser
    void floatingBrowserIsToolWindowOnTop() {
        ui::FloatingBrowser fb;
        QVERIFY(fb.windowFlags() & Qt::WindowStaysOnTopHint);
        QVERIFY(fb.windowFlags() & Qt::FramelessWindowHint);
        fb.setEngineLabel(QStringLiteral("Slime Quest · Godot"));
        fb.toggle();
        QVERIFY(fb.isVisible());
        fb.toggle();
        QVERIFY(!fb.isVisible());
    }

    void floatingBrowserLoadsRealThumbnails() {
        // Regression: items start with a transparent placeholder icon, which once made the loader think every
        // thumbnail was already there, so the mini browser showed blank tiles.
        QTemporaryDir tmp;
        const std::wstring ws = base(tmp) + IAO_P(L"\\WS");
        for (int i = 0; i < 6; ++i) {
            QImage img(16, 16, QImage::Format_ARGB32);
            img.fill(QColor(40 * i, 200, 80));
            std::filesystem::create_directories(std::filesystem::path(ws));
            QVERIFY(img.save(QString::fromStdWString(ws + IAO_P(L"\\s") + std::to_wstring(i) + L".png"), "PNG"));
        }
        ProjectEntry pe;
        pe.id = "mini";
        pe.name = "Mini";
        pe.workspace = ws;
        auto scan = DirectoryScanner::scanProjectRoots(pe);
        AssetIndex index;
        auto snap = index.rebuildFromScan(pe.id, pe.name, scan.folders, scan.assets, {}, {}, {}, {});
        ui::FloatingBrowser fb;
        fb.setSnapshot(snap);
        fb.toggle();
        auto* list = fb.findChild<QListWidget*>();
        QVERIFY(list);
        QTRY_COMPARE_WITH_TIMEOUT(list->count(), 6, 5000);
        auto allReal = [list]() {
            for (int i = 0; i < list->count(); ++i)
                if (!list->item(i)->data(Qt::UserRole + 1).toBool()) return false;
            return true;
        };
        QTRY_VERIFY_WITH_TIMEOUT(allReal(), 10000);
        // The tile really shows the sprite's colour, not a transparent placeholder.
        const QImage shown = list->item(5)->icon().pixmap(72, 72).toImage();
        QVERIFY(qAlpha(shown.pixel(shown.width() / 2, shown.height() / 2)) > 0);
        fb.toggle();
    }

    // ------------------------------------------------------------------ online backup: sign-in pieces
    void tlsBackendIsAvailable() {
        // HTTPS to Google / Dropbox / Microsoft needs a TLS backend; the package ships Qt's Schannel plugin.
        if (!QSslSocket::availableBackends().contains(QStringLiteral("schannel")))
            QSKIP("Schannel TLS plugin not deployed next to the test executable");
        preferPlatformTls();  // as main() does: Windows' own TLS even when OpenSSL DLLs are on PATH
        QVERIFY(QSslSocket::supportsSsl());
        QCOMPARE(QSslSocket::activeBackend(), QStringLiteral("schannel"));
    }

    void pkceMatchesRfc7636Vector() {
        QCOMPARE(pkceChallenge("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk"), QByteArray("E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM"));
        const QByteArray v1 = pkceVerifier(), v2 = pkceVerifier();
        QCOMPARE(v1.size(), 64);
        QVERIFY(v1 != v2);
        QVERIFY(QRegularExpression(QStringLiteral("^[A-Za-z0-9._~-]+$")).match(QString::fromLatin1(v1)).hasMatch());
    }

    void authUrlCarriesPkceAndState() {
        for (DriveProvider p : {DriveProvider::GoogleDrive, DriveProvider::Dropbox, DriveProvider::OneDrive}) {
            DriveAppConfig c;
            c.provider = p;
            c.client_id = QStringLiteral("abc id");
            c.endpoints = defaultEndpoints(p);
            QVERIFY(c.endpoints.auth_url.startsWith(QStringLiteral("https://")));
            QVERIFY(c.endpoints.token_url.startsWith(QStringLiteral("https://")));
            const QUrl u(buildAuthUrl(c, QStringLiteral("http://127.0.0.1:5000/"), "CHAL", QStringLiteral("st8")));
            const QUrlQuery q(u);
            QCOMPARE(q.queryItemValue(QStringLiteral("client_id"), QUrl::FullyDecoded), QStringLiteral("abc id"));
            QCOMPARE(q.queryItemValue(QStringLiteral("code_challenge")), QStringLiteral("CHAL"));
            QCOMPARE(q.queryItemValue(QStringLiteral("code_challenge_method")), QStringLiteral("S256"));
            QCOMPARE(q.queryItemValue(QStringLiteral("state")), QStringLiteral("st8"));
            QCOMPARE(q.queryItemValue(QStringLiteral("response_type")), QStringLiteral("code"));
            QCOMPARE(q.queryItemValue(QStringLiteral("redirect_uri"), QUrl::FullyDecoded), QStringLiteral("http://127.0.0.1:5000/"));
        }
    }

    void tokenResponseParsing() {
        auto t = parseTokenResponse(kRaw0, 1000);
        QVERIFY(t);
        QCOMPARE(t->access_token, QStringLiteral("A"));
        QCOMPARE(t->refresh_token, QStringLiteral("R"));
        QCOMPARE(t->expires_at, qint64(4600));
        std::string err;
        QVERIFY(!parseTokenResponse(kRaw1, 0, &err));
        QVERIFY(QString::fromStdString(err).contains(QStringLiteral("Code expired")));
        QVERIFY(!parseTokenResponse("not json", 0));
    }

    void configsReadFileAndOverrides() {
        QTemporaryDir data;
        writeBytes(base(data) + IAO_P(L"\\cloud_apps.json"),
                   kRaw2);
        auto cfgs = loadDriveAppConfigs(base(data));
        QCOMPARE(cfgs[DriveProvider::Dropbox].client_id, QStringLiteral("dbx-key"));
        QCOMPARE(cfgs[DriveProvider::Dropbox].endpoints.api_base, QStringLiteral("http://127.0.0.1:1"));
        QVERIFY(cfgs[DriveProvider::Dropbox].configured());
        QCOMPARE(cfgs[DriveProvider::GoogleDrive].client_secret, QStringLiteral("s"));
        QVERIFY(cfgs[DriveProvider::OneDrive].endpoints.api_base.startsWith(QStringLiteral("https://graph.microsoft.com")));
    }

    void googleUsesOnlyNonSensitiveScopes() {
        // drive.readonly / drive are restricted scopes (paid security assessment for public apps); 2.4 uses drive.file only.
        const QString scope = defaultEndpoints(DriveProvider::GoogleDrive).scope;
        QVERIFY(scope.contains(QStringLiteral("auth/drive.file")));
        QVERIFY(!scope.contains(QStringLiteral("drive.readonly")));
        QVERIFY(!scope.split(QLatin1Char(' ')).contains(QStringLiteral("https://www.googleapis.com/auth/drive")));
    }

    void releaseShippedAppIdsAreUsedAndUserFileOverrides() {
        // A cloud_apps.json next to the program (shipped with the release) configures sign-in for every user.
        const QString shipped = QCoreApplication::applicationDirPath() + QStringLiteral("/cloud_apps.json");
        QFile::remove(shipped);
        {
            QFile f(shipped);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(kRawShipped);
        }
        QTemporaryDir data;
        auto cfgs = loadDriveAppConfigs(base(data));
        QCOMPARE(cfgs[DriveProvider::GoogleDrive].client_id, QStringLiteral("shipped.apps.googleusercontent.com"));
        QVERIFY(cfgs[DriveProvider::Dropbox].configured());
        writeBytes(base(data) + IAO_P(L"\\cloud_apps.json"), kRawMine);
        cfgs = loadDriveAppConfigs(base(data));
        QCOMPARE(cfgs[DriveProvider::Dropbox].client_id, QStringLiteral("mine"));
        QCOMPARE(cfgs[DriveProvider::GoogleDrive].client_secret, QStringLiteral("gs"));
        QFile::remove(shipped);
    }

    void tokensAreEncryptedAtRest() {
        const QByteArray secret = "refresh-token-123";
        const QByteArray cipher = protectForUser(secret);
        QVERIFY(!cipher.isEmpty());
        QVERIFY(!cipher.contains(secret));
        QCOMPARE(unprotectForUser(cipher), secret);
        QVERIFY(unprotectForUser("garbage").isEmpty());

        QTemporaryDir data;
        const std::wstring file = base(data) + IAO_P(L"\\drive_tokens.bin");
        DriveToken t = liveToken();
        t.account = QStringLiteral("dev@example.com");
        QVERIFY(saveDriveTokens(file, {{DriveProvider::Dropbox, t}}));
        QVERIFY(!readBytes(file).contains("ref"));
        auto back = loadDriveTokens(file);
        QCOMPARE(back[DriveProvider::Dropbox].refresh_token, QStringLiteral("ref"));
        QCOMPARE(back[DriveProvider::Dropbox].account, QStringLiteral("dev@example.com"));
        writeBytes(file, "tampered");
        QVERIFY(loadDriveTokens(file).empty());
    }

    // ------------------------------------------------------------------ online backup: uploads against a mock server
    void expiredTokenIsRefreshed() {
        MockServer srv;
        srv.handler = [](const MockRequest& r, int*, QByteArray*) -> QByteArray {
            if (r.path == "/token") return kRaw3;
            return "{}";
        };
        auto cfg = mockConfig(DriveProvider::Dropbox, srv.base());
        DriveToken t = liveToken();
        t.expires_at = 0;
        std::string err;
        QVERIFY2(ensureFreshToken(cfg, t, &err), err.c_str());
        QCOMPARE(t.access_token, QStringLiteral("fresh"));
        QCOMPARE(t.refresh_token, QStringLiteral("rotated"));
        QCOMPARE(int(srv.requests.size()), 1);
        const QUrlQuery form(QString::fromUtf8(srv.requests[0].body));
        QCOMPARE(form.queryItemValue(QStringLiteral("grant_type")), QStringLiteral("refresh_token"));
        QCOMPARE(form.queryItemValue(QStringLiteral("refresh_token")), QStringLiteral("ref"));
    }

    void dropboxUploadSmallAndChunked() {
        MockServer srv;
        srv.handler = [](const MockRequest& r, int*, QByteArray*) -> QByteArray {
            if (r.path.endsWith("/upload_session/start")) return kRaw4;
            return "{}";
        };
        QTemporaryDir tmp;
        const std::wstring dir = base(tmp) + IAO_P(L"\\Slime Quest");
        writeBytes(dir + IAO_P(L"\\a.txt"), "hello");
        QByteArray big(9'000'000, 'x');
        for (int i = 0; i < big.size(); i += 4096) big[i] = static_cast<char>(i / 4096);
        writeBytes(dir + IAO_P(L"\\sub\\big.bin"), big);

        auto cfg = mockConfig(DriveProvider::Dropbox, srv.base());
        DriveToken t = liveToken();
        std::uint64_t last_done = 0, last_total = 0;
        DriveProgress pr;
        pr.onProgress = [&](std::uint64_t d, std::uint64_t tot, const QString&) { last_done = d, last_total = tot; };
        std::string err;
        QVERIFY2(uploadFolder(cfg, t, dir, QStringLiteral("PixelTrunk Backups"), pr, &err), err.c_str());
        QCOMPARE(last_total, std::uint64_t(5 + big.size()));
        QCOMPARE(last_done, last_total);

        QByteArray small_arg, assembled, finish_arg;
        for (const auto& r : srv.requests) {
            QCOMPARE(r.headers.value("authorization"), QByteArray("Bearer tok"));
            if (r.path == "/2/files/upload") {
                small_arg = r.headers.value("dropbox-api-arg");
                QCOMPARE(r.body, QByteArray("hello"));
            }
            if (r.path.contains("upload_session/start") || r.path.contains("append_v2")) assembled += r.body;
            if (r.path.contains("upload_session/finish")) finish_arg = r.headers.value("dropbox-api-arg"), assembled += r.body;
        }
        QCOMPARE(QJsonDocument::fromJson(small_arg).object().value(QStringLiteral("path")).toString(),
                 QStringLiteral("/PixelTrunk Backups/Slime Quest/a.txt"));
        QVERIFY(assembled == big);
        const QJsonObject fin = QJsonDocument::fromJson(finish_arg).object();
        QCOMPARE(fin.value(QStringLiteral("cursor")).toObject().value(QStringLiteral("session_id")).toString(), QStringLiteral("S1"));
        QCOMPARE(fin.value(QStringLiteral("cursor")).toObject().value(QStringLiteral("offset")).toInteger(), qint64(big.size()));
        QCOMPARE(fin.value(QStringLiteral("commit")).toObject().value(QStringLiteral("path")).toString(),
                 QStringLiteral("/PixelTrunk Backups/Slime Quest/sub/big.bin"));
    }

    void oneDriveUploadSession() {
        MockServer srv;
        QByteArray base_url = srv.base();
        srv.handler = [base_url](const MockRequest& r, int*, QByteArray*) -> QByteArray {
            if (r.path.endsWith(":/createUploadSession")) return kRaw5 + base_url + kRaw6;
            return "{}";
        };
        QTemporaryDir tmp;
        const std::wstring dir = base(tmp) + IAO_P(L"\\Proj");
        writeBytes(dir + IAO_P(L"\\small one.png"), "png!");
        QByteArray big(5 * 1024 * 1024, 'q');
        writeBytes(dir + IAO_P(L"\\big.psd"), big);
        auto cfg = mockConfig(DriveProvider::OneDrive, srv.base());
        DriveToken t = liveToken();
        std::string err;
        QVERIFY2(uploadFolder(cfg, t, dir, QStringLiteral("PixelTrunk Backups"), {}, &err), err.c_str());
        bool saw_small = false, saw_session_put = false;
        for (const auto& r : srv.requests) {
            if (r.method == "PUT" && r.path.contains("small%20one.png:/content")) saw_small = r.body == "png!";
            if (r.method == "PUT" && r.path == "/session/xyz") {
                saw_session_put = true;
                QVERIFY(!r.headers.contains("authorization"));  // pre-authorised URL
                QCOMPARE(r.headers.value("content-range"), QByteArray("bytes 0-5242879/5242880"));
            }
        }
        QVERIFY(saw_small);
        QVERIFY(saw_session_put);
    }

    void googleDriveCreatesFoldersThenResumableUpload() {
        MockServer srv;
        QByteArray base_url = srv.base();
        int folder_id = 0;
        srv.handler = [&](const MockRequest& r, int*, QByteArray* extra) -> QByteArray {
            if (r.method == "GET" && r.path.startsWith("/drive/v3/files")) return kRaw7;
            if (r.method == "POST" && r.path.startsWith("/drive/v3/files")) return kRaw8 + QByteArray::number(++folder_id) + "\"}";
            if (r.path.startsWith("/upload/drive/v3/files")) {
                *extra = "Location: " + base_url + "/resumable/1\r\n";
                return "{}";
            }
            return kRaw9;
        };
        QTemporaryDir tmp;
        const std::wstring dir = base(tmp) + IAO_P(L"\\Game");
        writeBytes(dir + IAO_P(L"\\art\\hero.png"), "HERO");
        auto cfg = mockConfig(DriveProvider::GoogleDrive, srv.base());
        DriveToken t = liveToken();
        std::string err;
        QVERIFY2(uploadFolder(cfg, t, dir, QStringLiteral("PixelTrunk Backups"), {}, &err), err.c_str());
        QCOMPARE(folder_id, 3);  // PixelTrunk Backups / Game / art
        bool uploaded = false;
        for (const auto& r : srv.requests)
            if (r.path == "/resumable/1") uploaded = r.body == "HERO";
        QVERIFY(uploaded);
    }

    void uploadErrorsAreReported() {
        MockServer srv;
        srv.handler = [](const MockRequest&, int* status, QByteArray*) -> QByteArray {
            *status = 409;
            return kRaw10;
        };
        QTemporaryDir tmp;
        writeBytes(base(tmp) + IAO_P(L"\\P\\a.txt"), "x");
        auto cfg = mockConfig(DriveProvider::Dropbox, srv.base());
        DriveToken t = liveToken();
        std::string err;
        QVERIFY(!uploadFolder(cfg, t, base(tmp) + IAO_P(L"\\P"), QStringLiteral("B"), {}, &err));
        QVERIFY2(QString::fromStdString(err).contains(QStringLiteral("insufficient_space")), err.c_str());
        // A null error pointer must not crash.
        QVERIFY(!uploadFolder(cfg, t, base(tmp) + IAO_P(L"\\P"), QStringLiteral("B"), {}, nullptr));
    }

    void cancelStopsBackup() {
        MockServer srv;
        QTemporaryDir tmp;
        writeBytes(base(tmp) + IAO_P(L"\\P\\a.txt"), "x");
        std::atomic<bool> cancel{true};
        DriveProgress pr;
        pr.cancel = &cancel;
        auto cfg = mockConfig(DriveProvider::Dropbox, srv.base());
        DriveToken t = liveToken();
        std::string err;
        QVERIFY(!uploadFolder(cfg, t, base(tmp) + IAO_P(L"\\P"), QStringLiteral("B"), pr, &err));
        QVERIFY(srv.requests.empty());
    }
};

QTEST_MAIN(TestV3)
#include "test_v3.moc"
