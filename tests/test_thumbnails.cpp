#include <QtTest>
#include <QImage>
#include <QTemporaryDir>

#include "core/thumbnail_pipeline.hpp"
#include "platform/windows_platform.hpp"

#include <filesystem>
#include <fstream>

using namespace iao;

class TestThumbnails : public QObject {
    Q_OBJECT

private slots:
    void testIdentityCacheSurvivesPureRenameAndSameVolumeMove() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::filesystem::path base(tmp.path().toStdWString());
        const auto sub_a = base / L"folderA";
        const auto sub_b = base / L"folderB";
        std::filesystem::create_directories(sub_a);
        std::filesystem::create_directories(sub_b);

        const auto orig_p = sub_a / L"knight_idle.png";
        {
            QImage img(512, 256, QImage::Format_ARGB32);
            img.fill(QColor(80, 180, 255, 200));
            QVERIFY(img.save(QString::fromStdWString(orig_p.wstring()), "PNG"));
        }

        ThumbnailPipeline pipeline(16 * 1024 * 1024, 2);
        std::vector<ThumbnailDecodedItem> delivered;
        connect(&pipeline, &ThumbnailPipeline::batchReady, [&](const std::vector<ThumbnailDecodedItem>& items) {
            delivered.insert(delivered.end(), items.begin(), items.end());
        });

        auto id1 = platform::queryFileIdentity(orig_p.wstring());
        QVERIFY(id1.has_value());

        ThumbnailRequest req;
        req.asset_id = 42;
        req.path = orig_p.wstring();
        req.path_cf = platform::caseFold(req.path);
        req.identity = *id1;
        req.size_bytes = id1->size_bytes;
        req.mtime_100ns = id1->mtime_100ns;
        req.bucket_px = 256;

        pipeline.submitViewportRequests({req}, {});
        QElapsedTimer timer;
        timer.start();
        while (delivered.empty() && timer.elapsed() < 2000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
        }
        QCOMPARE(delivered.size(), std::size_t(1));
        QVERIFY(!delivered[0].decode_failed);
        QCOMPARE(delivered[0].orig_width, 512u);
        QCOMPARE(delivered[0].orig_height, 256u);
        QVERIFY(delivered[0].has_alpha);

        // 1. Pure Rename on disk -> FileIdentity remains unchanged -> instant cache HIT with zero decode!
        const auto renamed_p = sub_a / L"knight_run.png";
        std::string err;
        QVERIFY2(platform::renameNoOverwrite(orig_p.wstring(), renamed_p.wstring(), &err), err.c_str());

        auto id2 = platform::queryFileIdentity(renamed_p.wstring());
        QVERIFY(id2.has_value());
        QVERIFY(id1->matchesRelocated(*id2));

        AssetEntry renamed_entry;
        renamed_entry.id = 42;
        renamed_entry.path = renamed_p.wstring();
        renamed_entry.path_cf = platform::caseFold(renamed_entry.path);
        renamed_entry.identity = *id2;
        renamed_entry.size_bytes = id2->size_bytes;
        renamed_entry.mtime_100ns = id2->mtime_100ns;
        QVERIFY(pipeline.isCached(renamed_entry, 256));

        // 2. Same-Volume Move into folderB -> FileIdentity STILL unchanged -> instant cache HIT!
        const auto moved_p = sub_b / L"knight_run.png";
        QVERIFY2(platform::renameNoOverwrite(renamed_p.wstring(), moved_p.wstring(), &err), err.c_str());
        auto id3 = platform::queryFileIdentity(moved_p.wstring());
        QVERIFY(id3.has_value());

        AssetEntry moved_entry = renamed_entry;
        moved_entry.path = moved_p.wstring();
        moved_entry.path_cf = platform::caseFold(moved_entry.path);
        moved_entry.identity = *id3;
        QVERIFY(pipeline.isCached(moved_entry, 256));

        pipeline.shutdown();
    }

    void testZeroByteMalformedAndByteBoundedLruEviction() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::filesystem::path base(tmp.path().toStdWString());

        const auto zero_p = base / L"empty.png";
        { std::ofstream f(zero_p, std::ios::binary); }

        const auto corrupt_p = base / L"corrupt.png";
        {
            std::ofstream f(corrupt_p, std::ios::binary);
            f << "\x89PNG\r\n\x1a\nGARBAGE_CORRUPTED_STREAM";
        }

        ThumbnailRequest r_zero;
        r_zero.path = zero_p.wstring();
        r_zero.bucket_px = 256;
        const auto d_zero = ThumbnailPipeline::decodeThumbnailSafe(r_zero);
        QVERIFY(d_zero.decode_failed);

        ThumbnailRequest r_bad;
        r_bad.path = corrupt_p.wstring();
        r_bad.size_bytes = 32;
        r_bad.bucket_px = 256;
        const auto d_bad = ThumbnailPipeline::decodeThumbnailSafe(r_bad);
        QVERIFY(d_bad.decode_failed);

        // Verify strict byte-bounded LRU eviction (8 MB minimum cap)
        const std::size_t cap = 8ULL * 1024ULL * 1024ULL;
        ThumbnailPipeline bounded(cap, 2);
        // Generate 15 distinct 512x512 images (each 512*512*4 = 1 MB -> 15 MB > 8 MB cap!)
        std::vector<ThumbnailDecodedItem> out;
        connect(&bounded, &ThumbnailPipeline::batchReady, [&](const std::vector<ThumbnailDecodedItem>& b) {
            out.insert(out.end(), b.begin(), b.end());
        });

        std::vector<ThumbnailRequest> reqs;
        for (int i = 0; i < 15; ++i) {
            const auto p = base / (L"tex_" + std::to_wstring(i) + L".bmp");
            QImage img(512, 512, QImage::Format_RGB32);
            img.fill(QColor((i * 17) % 255, (i * 43) % 255, 100));
            QVERIFY(img.save(QString::fromStdWString(p.wstring()), "BMP"));
            auto fid = platform::queryFileIdentity(p.wstring()).value();
            ThumbnailRequest r;
            r.asset_id = static_cast<AssetId>(i + 1);
            r.path = p.wstring();
            r.path_cf = platform::caseFold(r.path);
            r.identity = fid;
            r.size_bytes = fid.size_bytes;
            r.mtime_100ns = fid.mtime_100ns;
            r.bucket_px = 512;
            reqs.push_back(std::move(r));
        }

        bounded.submitViewportRequests(reqs, {});
        QElapsedTimer timer;
        timer.start();
        while (out.size() < 15 && timer.elapsed() < 4000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        QCOMPARE(out.size(), std::size_t(15));
        QVERIFY2(bounded.cachedBytes() <= cap, "Thumbnail cache exceeded configured byte cap!");
        QVERIFY(bounded.cachedEntryCount() <= 8);
        bounded.shutdown();
    }
};

QTEST_MAIN(TestThumbnails)
#include "test_thumbnails.moc"
