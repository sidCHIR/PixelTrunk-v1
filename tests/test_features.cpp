// Tests for the v1.1 feature set (Phase 2 architecture + Phase 3 features).
#include "test_paths.hpp"
#include "core/asset_index.hpp"
#include "core/credits.hpp"
#include "core/directory_scanner.hpp"
#include "core/incremental_scan.hpp"
#include "core/library_cache.hpp"
#include "core/metadata_repository.hpp"
#include "core/search_query.hpp"
#include "core/thumbnail_pipeline.hpp"
#include "core/tga_decoder.hpp"
#include "platform/windows_platform.hpp"
#include "ui/feature_dialogs.hpp"
#include "ui/main_window.hpp"
#include "ui/quick_look.hpp"

#include <QApplication>
#include <QBuffer>
#include <QClipboard>
#include <QImage>
#include <QImageWriter>
#include <QPainter>
#include <QTemporaryDir>
#include <QtTest>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <random>
#include <set>

using namespace iao;
using namespace iao::ui;

namespace {

std::wstring base(const QTemporaryDir& tmp) {
    return platform::normalizeSeparators(tmp.path().toStdWString());
}

void savePng(const std::wstring& path, const QImage& img) {
    std::filesystem::create_directories(std::filesystem::path(path).parent_path());
    QVERIFY(img.save(QString::fromStdWString(path), "PNG"));
}

QImage solid(int w, int h, QColor c) {
    QImage img(w, h, QImage::Format_ARGB32);
    img.fill(c);
    return img;
}

// A small "sprite": coloured shape on a transparent background with some structure for hashing.
QImage sprite(int size, QColor fg, int variant = 0) {
    QImage img(size, size, QImage::Format_ARGB32);
    img.fill(Qt::transparent);
    QPainter p(&img);
    p.setPen(Qt::NoPen);
    p.setBrush(fg);
    if (variant == 0) {
        p.drawEllipse(QRectF(size * 0.15, size * 0.1, size * 0.7, size * 0.8));
        p.setBrush(fg.darker(180));
        p.drawRect(QRectF(size * 0.3, size * 0.55, size * 0.4, size * 0.3));
    } else {
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x)
                if ((x + y) % 2 == 0) p.drawRect(QRectF(x * size / 4.0, y * size / 4.0, size / 4.0, size / 4.0));
    }
    return img;
}

AssetEntry entry(const std::wstring& name, std::uint32_t w = 0, std::uint32_t h = 0) {
    AssetEntry a;
    a.name = name;
    a.name_utf8 = platform::wideToUtf8(name);
    a.name_folded_utf8 = platform::caseFoldUtf8(a.name_utf8);
    a.width = w;
    a.height = h;
    return a;
}

std::set<std::wstring> pathsOf(const std::vector<ScannedAssetRaw>& v) {
    std::set<std::wstring> s;
    for (const auto& a : v) s.insert(platform::caseFold(platform::normalizeSeparators(a.path)));
    return s;
}
std::set<std::wstring> pathsOf(const std::vector<ScannedFolderRaw>& v) {
    std::set<std::wstring> s;
    for (const auto& f : v) s.insert(platform::caseFold(platform::normalizeSeparators(f.path)));
    return s;
}

AppStartupOptions optionsFor(const std::wstring& data_dir) {
    AppStartupOptions o;
    o.data_dir = data_dir;
    o.allow_rc62_import_prompt = false;
    return o;
}

}  // namespace

class TestFeatures : public QObject {
    Q_OBJECT

private slots:
    // ---------------------------------------------------------------- search query language
    void searchQueryLanguage() {
        AssetEntry hero = entry(L"Hero_Idle_01.png", 32, 32);
        hero.fmt = ImageFormat::PNG;
        hero.has_alpha = true;
        hero.size_bytes = 4096;
        hero.tags = {"character", "player"};
        hero.favorite = true;
        hero.has_color = true;
        hero.dominant_rgb = 0xD03030;  // red
        AssetEntry bg = entry(L"forest_background.jpg", 1920, 1080);
        bg.fmt = ImageFormat::JPG;
        bg.has_alpha = false;
        bg.size_bytes = 900 * 1024;
        bg.has_color = true;
        bg.dominant_rgb = 0x2E7D32;  // green

        auto m = [](const char* q, const AssetEntry& a) { return SearchQuery::parse(q).matches(a); };
        QVERIFY(m("hero", hero) && !m("hero", bg));
        QVERIFY(m("HERO idle", hero));                 // words AND, case-insensitive
        QVERIFY(!m("hero walk", hero));
        QVERIFY(m("\"idle_01\"", hero));
        QVERIFY(m("player", hero));                    // plain word matches tags too (v1.0 behaviour)
        QVERIFY(m("#char", hero) && !m("#char", bg));  // legacy #tag
        QVERIFY(m("tag:player", hero));
        QVERIFY(m("-background", hero) && !m("-background", bg));
        QVERIFY(m("ext:png", hero) && !m("ext:png", bg));
        QVERIFY(m("fmt:jpg,webp", bg));
        QVERIFY(m("w>=32 h<=32", hero) && !m("w>32", hero));
        QVERIFY(m("width:32", hero));
        QVERIFY(m("dim:32x32", hero));
        QVERIFY(m("w>1000 is:landscape", bg) && !m("is:landscape", hero) && m("is:square", hero));
        QVERIFY(m("size>500kb", bg) && !m("size>500kb", hero) && m("size<1mb", bg));
        QVERIFY(m("is:alpha", hero) && m("is:opaque", bg));
        QVERIFY(m("is:fav", hero) && !m("is:fav", bg));
        QVERIFY(m("color:red", hero) && m("color:green", bg) && !m("color:red", bg));
        QVERIFY(m("color:#cc3333", hero) && !m("color:#0000ff", hero));
        QVERIFY(SearchQuery::parse("w>10").usesDecodedMetadata());
        QVERIFY(!SearchQuery::parse("hero #ui ext:png").usesDecodedMetadata());
        // Unknown dimensions never satisfy a dimension filter.
        QVERIFY(!m("w>0", entry(L"unknown.png")));
        // Unknown keys are plain words.
        QVERIFY(m("foo:bar", entry(L"foo:bar.png")));
        QCOMPARE(std::string(SearchQuery::colorName(0x101010)), std::string("black"));
        QCOMPARE(std::string(SearchQuery::colorName(0xF5F5F5)), std::string("white"));
        QCOMPARE(std::string(SearchQuery::colorName(0x3366FF)), std::string("blue"));
    }

    // ---------------------------------------------------------------- fingerprints
    void perceptualHashAndDominantColor() {
        const QImage a = sprite(64, QColor(200, 40, 40));
        const QImage a_small = a.scaled(32, 32, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        const QImage a_shifted_color = sprite(64, QColor(190, 50, 45));
        const QImage b = sprite(64, QColor(40, 40, 220), 1);
        const auto ha = computeDifferenceHash(a);
        QCOMPARE(hammingDistance64(ha, computeDifferenceHash(a)), 0);
        QVERIFY(hammingDistance64(ha, computeDifferenceHash(a_small)) <= 8);
        QVERIFY(hammingDistance64(ha, computeDifferenceHash(a_shifted_color)) <= 8);
        QVERIFY(hammingDistance64(ha, computeDifferenceHash(b)) > 12);
        const auto ca = computeDominantColor(a);
        QVERIFY(ca.has_value());
        QCOMPARE(std::string(SearchQuery::colorName(*ca)), std::string("red"));
        QVERIFY(!computeDominantColor(solid(8, 8, Qt::transparent)).has_value());
    }

    // ---------------------------------------------------------------- persistent cache
    void libraryCacheRoundTripMergeAndEviction() {
        QTemporaryDir tmp;
        const std::wstring db = base(tmp) + IAO_P(L"\\cache\\library_cache.db");
        {
            LibraryCache cache(db, 16ULL * 1024 * 1024);
            QVERIFY(cache.open());
            const QImage thumb = sprite(128, QColor(10, 200, 10));
            FileIdentity id;
            id.valid = true;
            id.volume_serial = 7;
            id.file_id_low = 42;
            id.size_bytes = 1000;
            id.mtime_100ns = 55;
            const std::string key = LibraryCache::thumbKey(id, IAO_P(L"c:\\x\\a.png"), 1000, 55, 160);
            CachedImageMeta m;
            m.width = 512;
            m.height = 256;
            m.fmt = ImageFormat::PNG;
            m.has_alpha = true;
            cache.putThumbnail(key, thumb, m);
            cache.putMeta(IAO_P(L"c:\\x\\a.png"), 1000, 55, m);
            cache.flush();
            const auto got = cache.getThumbnail(key);
            QVERIFY(got.has_value());
            QCOMPARE(got->image.size(), thumb.size());
            QCOMPARE(got->image.convertToFormat(QImage::Format_ARGB32_Premultiplied).pixel(64, 64),
                     thumb.convertToFormat(QImage::Format_ARGB32_Premultiplied).pixel(64, 64));
            QCOMPARE(got->meta.width, 512u);

            // A later fingerprint update merges into (does not wipe) the probed dimensions.
            CachedImageMeta fp;
            fp.has_dhash = true;
            fp.dhash = 0xABCDEF;
            cache.putMeta(IAO_P(L"c:\\x\\a.png"), 1000, 55, fp);
            cache.flush();
            auto merged = cache.lookupMeta(IAO_P(L"c:\\x\\a.png"), 1000, 55);
            QVERIFY(merged.has_value());
            QCOMPARE(merged->width, 512u);
            QVERIFY(merged->has_dhash);
            QCOMPARE(merged->dhash, std::uint64_t(0xABCDEF));
            // Changed file -> miss.
            QVERIFY(!cache.lookupMeta(IAO_P(L"c:\\x\\a.png"), 1001, 55).has_value());

            // Scan prefill.
            std::vector<ScannedAssetRaw> raws(2);
            raws[0].path = IAO_P(L"C:\\X\\A.png");
            raws[0].size_bytes = 1000;
            raws[0].mtime_100ns = 55;
            raws[1].path = IAO_P(L"c:\\x\\other.png");
            QCOMPARE(cache.prefillScannedAssets(raws), std::size_t(1));
            QCOMPARE(raws[0].width, 512u);
            QVERIFY(raws[0].has_dhash);

            // Eviction keeps the store under its cap (16 MB): write ~24 MB of incompressible thumbnails.
            std::mt19937 rng(1);
            for (int i = 0; i < 100; ++i) {
                QImage noise(256, 256, QImage::Format_ARGB32);
                for (int y = 0; y < 256; ++y) {
                    auto* row = reinterpret_cast<quint32*>(noise.scanLine(y));
                    for (int x = 0; x < 256; ++x) row[x] = rng();
                }
                cache.putThumbnail("k" + std::to_string(i), noise, m);
            }
            cache.flush();
            QVERIFY(cache.stats().thumb_bytes <= 16ULL * 1024 * 1024);
            QVERIFY(cache.stats().thumb_count > 0);
        }
        // Corrupt cache files are discarded and rebuilt instead of failing.
        {
            std::ofstream(std::filesystem::path(db), std::ios::binary | std::ios::trunc) << "definitely not sqlite";
            LibraryCache cache(db);
            QVERIFY(cache.open());
            QCOMPARE(cache.stats().thumb_count, std::uint64_t(0));
        }
    }

    // ---------------------------------------------------------------- incremental reconcile
    void incrementalReconcileMatchesFullScan() {
        QTemporaryDir tmp;
        const std::wstring ws = base(tmp) + IAO_P(L"\\WS");
        for (int d = 0; d < 6; ++d)
            for (int f = 0; f < 5; ++f) savePng(ws + IAO_P(L"\\dir") + std::to_wstring(d) + IAO_P(L"\\f") + std::to_wstring(f) + L".png", solid(4, 4, Qt::red));
        ProjectEntry pe;
        pe.id = "inc";
        pe.name = "Inc";
        pe.workspace = ws;
        auto full = DirectoryScanner::scanProjectRoots(pe);
        AssetIndex index;
        auto snap = index.rebuildFromScan(pe.id, pe.name, full.folders, full.assets, {}, {}, {}, {});

        // Changes: add file, delete file, add nested folder tree, delete folder, rename folder.
        savePng(ws + IAO_P(L"\\dir0\\added.png"), solid(4, 4, Qt::blue));
        std::filesystem::remove(ws + IAO_P(L"\\dir1\\f0.png"));
        savePng(ws + IAO_P(L"\\dir2\\new_branch\\deep\\x.png"), solid(4, 4, Qt::green));
        std::filesystem::remove_all(ws + IAO_P(L"\\dir3"));
        std::filesystem::rename(ws + IAO_P(L"\\dir4"), ws + IAO_P(L"\\dir4_renamed"));
        const auto canon = platform::canonicalPath(ws, true).value();
        const std::vector<std::wstring> changed = {
            canon + IAO_P(L"\\dir0\\added.png"), canon + IAO_P(L"\\dir1\\f0.png"), canon + IAO_P(L"\\dir2\\new_branch"),
            canon + IAO_P(L"\\dir3"), canon + IAO_P(L"\\dir4"), canon + IAO_P(L"\\dir4_renamed")};
        auto inc = IncrementalScanner::reconcile(*snap, changed);
        QVERIFY(inc.has_value());
        QVERIFY(inc->directories_listed < 12);  // touched only what changed
        auto fresh = DirectoryScanner::scanProjectRoots(pe);
        QCOMPARE(pathsOf(inc->assets), pathsOf(fresh.assets));
        QCOMPARE(pathsOf(inc->folders), pathsOf(fresh.folders));

        // The root itself changing forces a full scan.
        QVERIFY(!IncrementalScanner::reconcile(*snap, {canon}).has_value());
        // Unrelated paths keep everything.
        auto same = IncrementalScanner::reconcile(*snap, {IAO_P(L"Z:\\elsewhere\\x.png")});
        QVERIFY(same.has_value());
        QCOMPARE(same->assets.size(), snap->assets.size());
    }

    // ---------------------------------------------------------------- provenance + packs (schema v3)
    void provenanceFollowsRenamesMovesAndReconnects() {
        QTemporaryDir tmp;
        MetadataRepository repo(base(tmp) + IAO_P(L"\\meta"));
        const std::string pid = "prov";
        QCOMPARE(repo.schemaVersion(pid), MetadataRepository::kCurrentSchemaVersion);
        const std::wstring ws = base(tmp) + IAO_P(L"\\WS");
        const std::wstring src = base(tmp) + IAO_P(L"\\Pack");
        std::filesystem::create_directories(ws + IAO_P(L"\\Chars"));
        std::filesystem::create_directories(src + IAO_P(L"\\Sprites"));

        SourcePackInfo pack;
        pack.root = src;
        pack.pack_name = "Tiny Heroes";
        pack.creator = "Ana";
        pack.license = "CC BY 4.0";
        pack.credit_line = "Tiny Heroes by Ana (CC BY 4.0)";
        QVERIFY(repo.upsertSourcePack(pid, pack));
        QVERIFY(repo.recordAssetOrigins(pid, {{ws + IAO_P(L"\\Chars\\hero.png"), src + IAO_P(L"\\Sprites\\hero.png"), src, {}}}));
        QVERIFY(repo.getAssetOrigin(pid, ws + IAO_P(L"\\Chars\\hero.png")).has_value());

        // Rename in Workspace.
        MetadataPathUpdate r1;
        r1.kind = "file_rename";
        r1.old_path = ws + IAO_P(L"\\Chars\\hero.png");
        r1.new_path = ws + IAO_P(L"\\Chars\\hero_idle.png");
        QVERIFY(repo.applyPathUpdates(pid, {r1}));
        QVERIFY(!repo.getAssetOrigin(pid, ws + IAO_P(L"\\Chars\\hero.png")).has_value());
        QVERIFY(repo.getAssetOrigin(pid, ws + IAO_P(L"\\Chars\\hero_idle.png")).has_value());

        // Folder move in Workspace.
        MetadataPathUpdate r2;
        r2.kind = "folder_move";
        r2.old_path = ws + IAO_P(L"\\Chars");
        r2.new_path = ws + IAO_P(L"\\Characters");
        QVERIFY(repo.applyPathUpdates(pid, {r2}));
        const auto moved = repo.getAssetOrigin(pid, ws + IAO_P(L"\\Characters\\hero_idle.png"));
        QVERIFY(moved.has_value());

        // Source reconnected to a new location: pack record and origin follow.
        MetadataPathUpdate r3;
        r3.kind = "source_reconnect";
        r3.old_path = src;
        r3.new_path = base(tmp) + IAO_P(L"\\PackMoved");
        QVERIFY(repo.applyPathUpdates(pid, {r3}));
        QVERIFY(repo.getSourcePack(pid, base(tmp) + IAO_P(L"\\PackMoved")).has_value());
        const auto after = repo.getAssetOrigin(pid, ws + IAO_P(L"\\Characters\\hero_idle.png"));
        QVERIFY(after.has_value());
        QVERIFY(platform::equalsOrdinalIgnoreCase(after->source_path, platform::normalizeSeparators(base(tmp) + IAO_P(L"\\PackMoved\\Sprites\\hero.png"))));
        QVERIFY(platform::equalsOrdinalIgnoreCase(after->source_root, platform::normalizeSeparators(base(tmp) + IAO_P(L"\\PackMoved"))));

        // Backup/restore round trip keeps v3 data.
        const std::wstring bak = base(tmp) + IAO_P(L"\\backup.db");
        QVERIFY(repo.backupProjectDb(pid, bak));
        QVERIFY(repo.restoreProjectDb(pid, bak));
        QVERIFY(repo.getSourcePack(pid, base(tmp) + IAO_P(L"\\PackMoved")).has_value());
    }

    void creditsGroupByPackAndFlagGaps() {
        const std::wstring src_a = IAO_P(L"C:\\Packs\\Dungeon");
        const std::wstring src_b = IAO_P(L"C:\\Packs\\Unlabelled");
        AssetEntry s1 = entry(L"wall.png");
        s1.scope = ScopeKind::Source;
        s1.path = src_a + IAO_P(L"\\tiles\\wall.png");
        AssetEntry w1 = entry(L"=evil.png");
        w1.scope = ScopeKind::Workspace;
        w1.path = IAO_P(L"C:\\Game\\art\\=evil.png");
        w1.path_cf = platform::caseFold(w1.path);
        AssetEntry w2 = entry(L"mystery.png");
        w2.scope = ScopeKind::Workspace;
        w2.path = IAO_P(L"C:\\Game\\art\\mystery.png");
        w2.path_cf = platform::caseFold(w2.path);
        AssetEntry s2 = entry(L"tree.png");
        s2.scope = ScopeKind::Source;
        s2.path = src_b + IAO_P(L"\\tree.png");

        std::unordered_map<std::wstring, AssetOrigin> origins;
        origins[w1.path_cf] = AssetOrigin{w1.path, src_a + IAO_P(L"\\fx\\evil.png"), src_a, "2026-01-01"};
        SourcePackInfo pack;
        pack.root = src_a;
        pack.pack_name = "Dungeon Kit";
        pack.creator = "Kay";
        pack.license = "CC BY 4.0";
        pack.credit_line = "Dungeon Kit by Kay, CC BY 4.0";
        const std::vector<const AssetEntry*> assets = {&s1, &w1, &w2, &s2};

        auto md = CreditsBuilder::build(assets, {src_a, src_b}, origins, {pack}, CreditsFormat::Markdown, "My Game", "2026-12-05");
        QCOMPARE(md.asset_count, std::size_t(4));
        QCOMPARE(md.attributed_count, std::size_t(2));
        QCOMPARE(md.unknown_origin.size(), std::size_t(1));
        QCOMPARE(md.packs_missing_info.size(), std::size_t(1));
        QVERIFY(md.text.find("## Dungeon Kit — Kay") != std::string::npos);
        QVERIFY(md.text.find("> Dungeon Kit by Kay, CC BY 4.0") != std::string::npos);
        QVERIFY(md.text.find("mystery.png") != std::string::npos);
        auto csv = CreditsBuilder::build(assets, {src_a, src_b}, origins, {pack}, CreditsFormat::Csv, "My Game", "2026-12-05");
        QVERIFY(csv.text.find("'=evil.png") != std::string::npos);  // formula-injection safe
        QCOMPARE(CreditsBuilder::creditLineFor(w1, {src_a, src_b}, origins, {pack}), std::string("Dungeon Kit by Kay, CC BY 4.0"));
        QVERIFY(CreditsBuilder::creditLineFor(w2, {src_a, src_b}, origins, {pack}).empty());
    }

    // ---------------------------------------------------------------- TGA support
    void tgaFilesAreIndexedProbedAndDecoded() {
        QTemporaryDir tmp;
        const std::wstring dir = base(tmp) + IAO_P(L"\\Textures");
        std::filesystem::create_directories(dir);
        // 3x2, uncompressed true-colour, 32 bpp with 8 alpha bits, top-left origin.
        std::string tga(18, '\0');
        tga[2] = 2;
        tga[12] = 3;
        tga[14] = 2;
        tga[16] = 32;
        tga[17] = 0x28;
        for (int i = 0; i < 6; ++i) tga += std::string("\x10\x20\xF0\xFF", 4);  // BGRA (red-ish, opaque)
        {
            std::ofstream out(std::filesystem::path(dir + IAO_P(L"\\brick.tga")), std::ios::binary);
            out.write(tga.data(), static_cast<std::streamsize>(tga.size()));
            std::ofstream bad(std::filesystem::path(dir + IAO_P(L"\\not_really.tga")), std::ios::binary);
            bad << "this is plain text pretending to be a TGA file";
        }
        std::vector<ScannedFolderRaw> f;
        std::vector<ScannedAssetRaw> a;
        DirectoryScanner::scanRootTree(dir, ScopeKind::Workspace, f, a, true, nullptr);
        QCOMPARE(a.size(), std::size_t(2));
        const auto& brick = (a[0].name == L"brick.tga") ? a[0] : a[1];
        QCOMPARE(brick.fmt, ImageFormat::TGA);
        QCOMPARE(brick.width, 3u);
        QCOMPARE(brick.height, 2u);
        QVERIFY(brick.has_alpha);

        ThumbnailRequest req;
        req.path = brick.path;
        req.size_bytes = brick.size_bytes;
        req.bucket_px = 160;
        const auto ok = ThumbnailPipeline::decodeThumbnailSafe(req);
        QVERIFY2(!ok.decode_failed, ok.error_text.c_str());
        QCOMPARE(ok.orig_width, 3u);
        req.path = dir + IAO_P(L"\\not_really.tga");
        QVERIFY(ThumbnailPipeline::decodeThumbnailSafe(req).decode_failed);  // rejected before reaching Qt
        QVERIFY(SearchQuery::parse("ext:tga").matches([&]() {
            AssetEntry e = entry(L"brick.tga");
            e.fmt = ImageFormat::TGA;
            return e;
        }()));
    }

    // TGA variants used by real game textures, plus a mutation fuzz pass (no crash, no hang, bounded output).
    void tgaDecoderHandlesRleColourMappedAndHostileInput() {
        // RLE true-colour (type 10), 24 bpp, bottom-left origin: 4x1 = run of 3 red + 1 raw blue.
        std::string rle(18, '\0');
        rle[2] = 10;
        rle[12] = 4;
        rle[14] = 1;
        rle[16] = 24;
        rle += std::string("\x82\x00\x00\xFF", 4);         // run x3, BGR red
        rle += std::string("\x00\xFF\x00\x00", 4);         // raw x1, BGR blue
        std::string err;
        QImage a = decodeTga(QByteArray(rle.data(), static_cast<qsizetype>(rle.size())), 4096, &err);
        QVERIFY2(!a.isNull(), err.c_str());
        QCOMPARE(a.size(), QSize(4, 1));
        QCOMPARE(QColor(a.pixel(0, 0)), QColor(255, 0, 0));
        QCOMPARE(QColor(a.pixel(3, 0)), QColor(0, 0, 255));

        // Colour-mapped (type 1), 8-bit indices, 24-bit palette of 2 entries, top-left origin.
        std::string cm(18, '\0');
        cm[1] = 1;
        cm[2] = 1;
        cm[5] = 2;   // cmap length
        cm[7] = 24;  // cmap entry bits
        cm[12] = 2;
        cm[14] = 1;
        cm[16] = 8;
        cm[17] = 0x20;
        cm += std::string("\x00\xFF\x00" "\xFF\x00\x00", 6);  // green, blue (BGR)
        cm += std::string("\x01\x00", 2);
        QImage b = decodeTga(QByteArray(cm.data(), static_cast<qsizetype>(cm.size())), 4096, &err);
        QVERIFY2(!b.isNull(), err.c_str());
        QCOMPARE(QColor(b.pixel(0, 0)), QColor(0, 0, 255));
        QCOMPARE(QColor(b.pixel(1, 0)), QColor(0, 255, 0));

        // Hostile inputs: truncations and random mutations must fail cleanly or decode within bounds.
        QVERIFY(decodeTga(QByteArray(rle.data(), 20), 4096).isNull());
        std::mt19937 rng(1234);
        const QByteArray seed(rle.data(), static_cast<qsizetype>(rle.size()));
        for (int iter = 0; iter < 3000; ++iter) {
            QByteArray m = seed;
            const int flips = 1 + static_cast<int>(rng() % 6);
            for (int f = 0; f < flips; ++f) m[static_cast<qsizetype>(rng() % static_cast<unsigned>(m.size()))] = static_cast<char>(rng() & 0xFF);
            if (rng() % 4 == 0) m.truncate(static_cast<qsizetype>(rng() % static_cast<unsigned>(m.size())));
            const QImage out = decodeTga(m, 64);
            QVERIFY(out.isNull() || (out.width() <= 64 && out.height() <= 64));
        }
    }

    // ---------------------------------------------------------------- quick look helpers
    void spriteSheetSlicingAndFrameGuess() {
        QImage strip(32 * 6, 32, QImage::Format_ARGB32);
        strip.fill(Qt::transparent);
        {
            QPainter p(&strip);
            for (int i = 0; i < 4; ++i) p.fillRect(i * 32 + 4, 4, 24, 24, QColor(255, 0, 0, 255));
        }
        QCOMPARE(guessFrameSize(strip), QSize(32, 32));
        const auto frames = sliceSpriteSheet(strip, 32, 32);
        QCOMPARE(frames.size(), std::size_t(4));  // 2 trailing empty cells dropped
        QCOMPARE(sliceSpriteSheet(strip, 0, 32).size(), std::size_t(0));
        QImage grid(64 * 3, 64 * 2, QImage::Format_RGB32);
        QCOMPARE(guessFrameSize(grid), QSize(64, 64));
    }

    void quickLookDecodesStillsAndAnimatedGifs() {
        QTemporaryDir tmp;
        const std::wstring png = base(tmp) + IAO_P(L"\\still.png");
        savePng(png, sprite(48, Qt::red));
        auto still = decodeForQuickLook(png);
        QCOMPARE(still.frames.size(), std::size_t(1));
        QCOMPARE(still.orig_width, 48u);

        // Animated GIF written by hand (Qt has no GIF writer): 2 frames, 2x2, global palette.
        const unsigned char gif[] = {
            'G','I','F','8','9','a', 2,0, 2,0, 0x80, 0, 0,  0xFF,0,0, 0,0,0xFF,
            0x21,0xFF,0x0B,'N','E','T','S','C','A','P','E','2','.','0',3,1,0,0,0,
            0x21,0xF9,4,0,10,0,0,0,  0x2C,0,0,0,0,2,0,2,0,0, 2,2,0x44,0x01,0,
            0x21,0xF9,4,0,10,0,0,0,  0x2C,0,0,0,0,2,0,2,0,0, 2,2,0x84,0x51,0,
            0x3B};
        const std::wstring gif_path = base(tmp) + IAO_P(L"\\anim.gif");
        {
            std::ofstream out(std::filesystem::path(gif_path), std::ios::binary);
            out.write(reinterpret_cast<const char*>(gif), sizeof(gif));
        }
        auto anim = decodeForQuickLook(gif_path);
        QVERIFY2(anim.frames.size() >= 2, anim.error.c_str());
        QCOMPARE(anim.delays_ms.size(), anim.frames.size());

        auto broken = decodeForQuickLook(base(tmp) + IAO_P(L"\\missing.png"));
        QVERIFY(broken.frames.empty());
        QVERIFY(!broken.error.empty());
    }

    // ---------------------------------------------------------------- end-to-end in the main window
    void endToEndQuickLookSimilarReferencesProvenanceAndHealth() {
        QTemporaryDir tmp;
        const std::wstring ws = base(tmp) + IAO_P(L"\\Game");
        const std::wstring src = base(tmp) + IAO_P(L"\\TinyPack");
        savePng(ws + IAO_P(L"\\art\\red_slime.png"), sprite(64, QColor(210, 40, 40)));
        savePng(ws + IAO_P(L"\\art\\red_slime_small.png"), sprite(64, QColor(210, 40, 40)).scaled(32, 32));
        savePng(ws + IAO_P(L"\\art\\blue_checker.png"), sprite(64, QColor(30, 60, 220), 1));
        {
            std::ofstream(std::filesystem::path(ws + IAO_P(L"\\art\\broken.png")), std::ios::binary) << "nope";
            std::ofstream(std::filesystem::path(ws + IAO_P(L"\\project.godot"))) << "; godot";
        }
        savePng(src + IAO_P(L"\\Sprites\\coin.png"), sprite(32, QColor(240, 200, 30)));

        MainWindow win(optionsFor(base(tmp) + IAO_P(L"\\Data")));
        std::string err;
        QVERIFY2(win.createAndActivateProject("E2E", ws, {src}, &err), err.c_str());
        auto snap = win.assetIndex().snapshot();
        const AssetEntry* red = snap->findAssetByPath(platform::canonicalPath(ws + IAO_P(L"\\art\\red_slime.png"), true).value());
        QVERIFY(red != nullptr);

        // Copy references.
        QCOMPARE(win.referenceTextFor(*red, 1), QStringLiteral("art/red_slime.png"));
        QCOMPARE(win.referenceTextFor(*red, 2), QStringLiteral("res://art/red_slime.png"));

        // Quick Look opens on the selection and loads the image.
        win.gridPanel()->restoreSelectedAssetIds({red->id});
        win.actionQuickLook();
        QVERIFY(win.quickLookDialog() != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(!win.quickLookDialog()->isLoading(), 5000);
        QCOMPARE(win.quickLookDialog()->canvas()->frameCount(), 1);
        win.quickLookDialog()->close();

        // Find visually similar: the scaled red slime matches, the blue checker does not.
        win.actionFindSimilar(red->id);
        QTRY_VERIFY_WITH_TIMEOUT(win.thumbnailPipeline().backgroundPending() == 0, 15000);
        QTest::qWait(1500);  // let the throttled re-filter run
        std::set<std::wstring> names;
        for (int r = 0; r < win.gridModel()->rowCount(); ++r) names.insert(win.gridModel()->assetAtRow(r)->name);
        QVERIFY(names.contains(L"red_slime.png"));
        QVERIFY(names.contains(L"red_slime_small.png"));
        QVERIFY(!names.contains(L"blue_checker.png"));
        QCOMPARE(win.gridModel()->assetAtRow(0)->name, std::wstring(L"red_slime.png"));  // closest first

        // Import a Source file into the Workspace: provenance is recorded and credits resolve through it.
        SourcePackInfo pack;
        pack.root = platform::canonicalPath(src, true).value();
        pack.pack_name = "Tiny Pack";
        pack.creator = "Mo";
        pack.license = "CC0 1.0";
        pack.credit_line = "Tiny Pack by Mo (CC0)";
        QVERIFY(win.metadataRepo().upsertSourcePack(win.projectRegistry().activeId(), pack));
        const FolderEntry* art = snap->findFolderByPath(platform::canonicalPath(ws + IAO_P(L"\\art"), true).value());
        win.actionDropExternalFiles(art->id, {platform::canonicalPath(src + IAO_P(L"\\Sprites\\coin.png"), true).value()});
        QTRY_VERIFY_WITH_TIMEOUT(!win.coordinator().isBusy(), 10000);
        const std::wstring imported = platform::canonicalPath(ws + IAO_P(L"\\art\\coin.png"), true).value_or(L"");
        QVERIFY(!imported.empty());
        // Provenance is written when the import finishes on the GUI side, which can be just after the coordinator idles.
        QTRY_VERIFY_WITH_TIMEOUT(win.metadataRepo().getAssetOrigin(win.projectRegistry().activeId(), imported).has_value(), 10000);
        const auto origin = win.metadataRepo().getAssetOrigin(win.projectRegistry().activeId(), imported);
        QVERIFY(origin.has_value());
        QVERIFY(platform::equalsOrdinalIgnoreCase(origin->source_root, pack.root));

        // The import's rescan adds coin.png to the library asynchronously; credits are built from the library.
        QTRY_VERIFY_WITH_TIMEOUT(win.assetIndex().snapshot() && win.assetIndex().snapshot()->findAssetByPath(imported) != nullptr, 10000);
        const std::wstring credits_path = base(tmp) + IAO_P(L"\\CREDITS.md");
        win.gridPanel()->restoreSelectedAssetIds({});
        win.actionExportCredits(credits_path);
        std::ifstream cin{std::filesystem::path(credits_path)};
        const std::string credits((std::istreambuf_iterator<char>(cin)), std::istreambuf_iterator<char>());
        QVERIFY(credits.find("Tiny Pack by Mo (CC0)") != std::string::npos);
        QVERIFY(credits.find("Needs review") != std::string::npos);  // the other Workspace art has no origin

        // Library health reports the broken file and the cache.
        QTRY_VERIFY_WITH_TIMEOUT(win.collectLibraryHealth().decode_failures >= 1 || win.headerProbeService().isIdle(), 5000);
        win.thumbnailPipeline().submitSingle([&]() {
            ThumbnailRequest r;
            const AssetEntry* b = win.assetIndex().snapshot()->findAssetByPath(
                platform::canonicalPath(ws + IAO_P(L"\\art\\broken.png"), true).value());
            r.asset_id = b->id;
            r.path = b->path;
            r.path_cf = b->path_cf;
            r.size_bytes = b->size_bytes;
            r.bucket_px = 160;
            return r;
        }());
        QTRY_VERIFY_WITH_TIMEOUT(win.collectLibraryHealth().decode_failures >= 1, 5000);
        const QString report = LibraryHealthDialog::reportText(win.collectLibraryHealth());
        QVERIFY(report.contains(QStringLiteral("Unreadable or unsupported images")));
        QVERIFY(report.contains(QStringLiteral("Cache:")));
    }

    // Thumbnails and metadata survive restarts (second session decodes nothing it already knows).
    void persistentCacheWarmsSecondSession() {
        QTemporaryDir tmp;
        const std::wstring ws = base(tmp) + IAO_P(L"\\WS");
        for (int i = 0; i < 12; ++i) savePng(ws + IAO_P(L"\\s") + std::to_wstring(i) + L".png", sprite(96, QColor(20 * i, 120, 200)));
        const std::wstring data = base(tmp) + IAO_P(L"\\Data");
        {
            MainWindow win(optionsFor(data));
            QVERIFY(win.createAndActivateProject("Warm", ws));
            win.resize(1200, 900);
            win.show();
            win.gridPanel()->scheduleViewportThumbnails();
            QTRY_VERIFY_WITH_TIMEOUT(win.thumbnailPipeline().cachedEntryCount() >= 12, 10000);
            win.libraryCache().flush();
            QVERIFY(win.libraryCache().stats().thumb_count >= 12);
            win.close();
        }
        {
            MainWindow win(optionsFor(data));
            QVERIFY(win.libraryCache().stats().thumb_count >= 12);
            win.requestAsyncProjectScan();
            QTRY_VERIFY_WITH_TIMEOUT(win.assetIndex().snapshot()->assets.size() == 12, 10000);
            QTRY_VERIFY_WITH_TIMEOUT(win.headerProbeService().isIdle(), 10000);
            // Restored from the cache: dimensions known without reading the files again.
            // (The index is published from the scan thread before the GUI queues the header probes, so wait for them.)
            QTRY_VERIFY_WITH_TIMEOUT(std::all_of(win.assetIndex().snapshot()->assets.begin(), win.assetIndex().snapshot()->assets.end(),
                                                 [](const AssetEntry& a) { return a.width.load() == 96u; }),
                                     10000);
            // And the visible thumbnails come from the disk cache, not from decoding the PNGs again.
            int from_disk = 0;
            int decoded = 0;
            connect(&win.thumbnailPipeline(), &ThumbnailPipeline::batchReady, [&](const std::vector<ThumbnailDecodedItem>& items) {
                for (const auto& it : items) (it.from_disk_cache ? from_disk : decoded)++;
            });
            win.resize(1200, 900);
            win.show();
            win.syncAllPresentationsForTest();
            win.gridPanel()->scheduleViewportThumbnails();
            QTRY_VERIFY_WITH_TIMEOUT(from_disk + decoded >= 12, 10000);
            QCOMPARE(decoded, 0);
            QVERIFY(from_disk >= 12);
            win.close();
        }
    }
};

QTEST_MAIN(TestFeatures)
#include "test_features.moc"
