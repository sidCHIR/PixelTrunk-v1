// H11 smart search: CLIP tokenizer (checked against OpenAI's reference implementation), the ONNX Runtime bridge,
// image preparation for pixel art, the vector store, background indexing and the relevance check.
// The ONNX models used here are tiny stand-ins with CLIP's inputs and outputs (tests/data/clip/make_test_models.py):
// they make colour words match colours, which is enough to test the whole pipeline end to end.
#include "test_paths.hpp"
#include "core/blend_loader.hpp"
#include "core/smart_index.hpp"
#include "core/smart_search.hpp"
#include "platform/windows_platform.hpp"
#include "ui/smart_search_ui.hpp"

#include <QListWidget>
#include <QLineEdit>

#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include <filesystem>
#include <fstream>

using namespace iao;

namespace {

QString dataDir(const char* sub) {
    QString dir = QStringLiteral(PT_TEST_DATA_ROOT) + QLatin1Char('/') + QString::fromLatin1(sub);
#ifdef _WIN32
#ifdef _WIN32
    if (dir.startsWith(QLatin1Char('/'))) dir.prepend(QStringLiteral("Z:"));  // Linux path seen through Wine
#endif
#endif
    return QDir::toNativeSeparators(dir);
}

ClipModelFiles testModels() {
    return {QDir(dataDir("clip")).filePath(QStringLiteral("vision_model_quantized.onnx")).toStdWString(),
            QDir(dataDir("clip")).filePath(QStringLiteral("text_model_quantized.onnx")).toStdWString()};
}

QImage solid(int w, int h, QColor c) {
    QImage img(w, h, QImage::Format_ARGB32);
    img.fill(c);
    return img;
}

std::wstring savePng(const QString& dir, const QString& name, const QImage& img) {
    const QString p = QDir(dir).filePath(name);
    img.save(p, "PNG");
    return QDir::toNativeSeparators(p).toStdWString();
}

}  // namespace

class TestSmart : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { Q_INIT_RESOURCE(resources); }

    // ------------------------------------------------------------------ tokenizer
    void tokenizerMatchesOpenAIReference() {
        std::string err;
        const ClipTokenizer* tok = ClipTokenizer::instance(&err);
        QVERIFY2(tok, err.c_str());
        // Expected ids from OpenAI CLIP's simple_tokenizer.py with the same vocabulary.
        QCOMPARE(tok->encode(QStringLiteral("blue potion bottle with a cork")), (std::vector<std::int32_t>{1746, 46055, 5392, 593, 320, 10376}));
        QCOMPARE(tok->encode(QStringLiteral("Knight's 2nd sword!!")), (std::vector<std::int32_t>{7355, 568, 273, 1764, 11356, 748}));
        QCOMPARE(tok->encode(QStringLiteral("héros épée 32x32")),
                 (std::vector<std::int32_t>{71, 3459, 6930, 3459, 79, 13489, 274, 273, 343, 274, 273}));
        QCOMPARE(tok->encode(QStringLiteral("  RED  ")), (std::vector<std::int32_t>{736}));
        std::vector<std::int64_t> mask;
        const auto ids = tok->encodeForModel(QStringLiteral("a game sprite of red"), 77, &mask);
        QCOMPARE(int(ids.size()), 77);
        QCOMPARE(ids[0], std::int64_t(ClipTokenizer::kStart));
        QCOMPARE(ids[1], std::int64_t(320));
        QCOMPARE(ids[5], std::int64_t(736));
        QCOMPARE(ids[6], std::int64_t(ClipTokenizer::kEnd));
        QCOMPARE(mask[6], std::int64_t(1));
        QCOMPARE(mask[7], std::int64_t(0));
        // Very long text is cut so the end token always fits.
        const auto longIds = tok->encodeForModel(QString(QStringLiteral("dragon ")).repeated(200), 77);
        QCOMPARE(int(longIds.size()), 77);
        QCOMPARE(longIds[76], std::int64_t(ClipTokenizer::kEnd));
    }

    // ------------------------------------------------------------------ image preparation
    void pixelArtIsEnlargedCrispAndPadded() {
        QImage sprite(16, 8, QImage::Format_ARGB32);
        sprite.fill(Qt::transparent);
        sprite.setPixel(0, 0, qRgba(255, 0, 0, 255));
        sprite.setPixel(15, 7, qRgba(0, 0, 255, 255));
        const QImage p = ClipEncoder::prepareImage(sprite);
        QCOMPARE(p.size(), QSize(224, 224));
        // 16 px wide -> ×14 = 224 wide, 112 tall, centred vertically: rows 56..167.
        QCOMPARE(p.pixel(0, 56), qRgb(255, 0, 0));
        QCOMPARE(p.pixel(13, 69), qRgb(255, 0, 0));  // a whole 14×14 block, no blur
        QCOMPARE(p.pixel(14, 56), qRgb(0xF2, 0xF2, 0xF2));  // transparent -> light background
        QCOMPARE(p.pixel(223, 167), qRgb(0, 0, 255));
        QCOMPARE(p.pixel(100, 10), qRgb(0xF2, 0xF2, 0xF2));  // padding, not cropping
        const QImage big = ClipEncoder::prepareImage(solid(1000, 500, Qt::green));
        QCOMPARE(big.pixel(112, 112), qRgb(0, 255, 0));
        QCOMPARE(big.pixel(112, 5), qRgb(0xF2, 0xF2, 0xF2));
    }

    // ------------------------------------------------------------------ runtime + encoder
    void encoderRunsTheModels() {
        std::string err;
        OnnxRuntime* rt = OnnxRuntime::instance(&err);
        QVERIFY2(rt, err.c_str());
        QVERIFY(!rt->version().empty());
        auto enc = ClipEncoder::open(testModels(), 2, &err);
        QVERIFY2(enc, err.c_str());
        QCOMPARE(enc->dimension(), 4);
        const auto red = enc->encodeImage(solid(32, 32, Qt::red));
        const auto green = enc->encodeImage(solid(32, 32, Qt::green));
        const auto q = enc->encodeText(QStringLiteral("red"));
        QCOMPARE(int(red.size()), 4);
        QCOMPARE(int(q.size()), 4);
        auto dot = [](const std::vector<float>& a, const std::vector<float>& b) {
            float s = 0;
            for (std::size_t i = 0; i < a.size(); ++i) s += a[i] * b[i];
            return s;
        };
        QVERIFY(std::abs(dot(red, red) - 1.0f) < 1e-4f);  // unit length
        QVERIFY(dot(q, red) > dot(q, green) + 0.3f);
        QVERIFY(enc->encodeText(QStringLiteral("   ")).empty());
        // Missing model files fail with a reason instead of crashing.
        ClipModelFiles bad{IAO_P(L"Z:\\nope\\vision.onnx"), IAO_P(L"Z:\\nope\\text.onnx")};
        QVERIFY(!ClipEncoder::open(bad, 1, &err));
        QVERIFY(err.find("Image model") != std::string::npos);
    }

    // ------------------------------------------------------------------ store
    void storeQuantisesSavesAndRanks() {
        QTemporaryDir tmp;
        const std::wstring file = QDir::toNativeSeparators(tmp.filePath(QStringLiteral("p.ptemb"))).toStdWString();
        {
            EmbeddingStore st(file);
            st.put(IAO_P(L"C:\\WS\\Red.png"), 10, 1, {1, 0, 0, 0});
            st.put(IAO_P(L"C:\\WS\\Mixed.png"), 11, 2, {0.6f, 0.8f, 0, 0});
            st.put(IAO_P(L"C:\\WS\\Blue.png"), 12, 3, {0, 0, 1, 0});
            QVERIFY(st.has(IAO_P(L"c:\\ws\\red.png"), 10, 1));
            QVERIFY(!st.has(IAO_P(L"c:\\ws\\red.png"), 10, 2));  // edited since
            QVERIFY(st.save());
        }
        EmbeddingStore st(file);
        QCOMPARE(st.count(), std::size_t(3));
        QCOMPARE(st.dimension(), 4);
        auto r = st.rank({1, 0, 0, 0}, 10);
        QCOMPARE(int(r.size()), 3);
        QCOMPARE(QString::fromStdWString(r[0].first), IAO_QP(QStringLiteral("C:\\WS\\Red.png")));  // real spelling kept
        QVERIFY(std::abs(r[0].second - 1.0f) < 0.02f);
        QVERIFY(std::abs(r[1].second - 0.6f) < 0.02f);
        QVERIFY(std::abs((*st.vectorOf(IAO_P(L"c:\\ws\\mixed.png")))[1] - 0.8f) < 0.02f);
        st.prune({IAO_P(L"c:\\ws\\red.png")});
        QCOMPARE(st.count(), std::size_t(1));
        // A different model dimension starts the store over.
        st.put(IAO_P(L"C:\\WS\\x.png"), 1, 1, {1, 0, 0, 0, 0, 0, 0, 0});
        QCOMPARE(st.dimension(), 8);
        QCOMPARE(st.count(), std::size_t(1));
        // Relative filtering keeps a minimum and drops the long tail.
        std::vector<std::pair<std::wstring, float>> ranked = {{L"a", 0.31f}, {L"b", 0.30f}, {L"c", 0.20f}, {L"d", 0.10f}};
        QCOMPARE(keepRelevant(ranked, 0.05f, 1, 10).size(), std::size_t(2));
        QCOMPARE(keepRelevant(ranked, 0.05f, 3, 10).size(), std::size_t(3));
        QCOMPARE(keepRelevant(ranked, 0.5f, 1, 2).size(), std::size_t(2));
        // A damaged file is ignored rather than trusted.
        QFile f(QString::fromStdWString(file));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("PTEMB001garbage");
        f.close();
        QCOMPARE(EmbeddingStore(file).count(), std::size_t(0));
    }

    // ------------------------------------------------------------------ indexer + relevance
    void indexerEncodesNewAndEditedFilesThenSearchFindsThem() {
        std::string err;
        std::shared_ptr<ClipEncoder> enc(ClipEncoder::open(testModels(), 2, &err));
        QVERIFY2(enc, err.c_str());
        QTemporaryDir tmp;
        const QString ws = tmp.filePath(QStringLiteral("WS"));
        QDir().mkpath(ws);
        std::vector<SmartIndexer::Item> items;
        auto add = [&](const QString& name, const QImage& img) {
            const std::wstring p = savePng(ws, name, img);
            const auto id = platform::queryFileIdentity(p);
            items.push_back({p, platform::caseFold(p), id ? id->size_bytes : 0, 1});
        };
        add(QStringLiteral("apple.png"), solid(16, 16, QColor(220, 20, 20)));
        add(QStringLiteral("cherry.png"), solid(16, 16, QColor(200, 0, 40)));
        add(QStringLiteral("leaf.png"), solid(16, 16, QColor(20, 200, 30)));
        add(QStringLiteral("water.png"), solid(16, 16, QColor(10, 40, 230)));
        {
            std::ofstream(std::filesystem::path(QDir(ws).filePath(QStringLiteral("jump.wav")).toStdWString())) << "RIFF";
        }
        items.push_back({QDir::toNativeSeparators(QDir(ws).filePath(QStringLiteral("jump.wav"))).toStdWString(), L"jump.wav", 4, 1});
        QVERIFY(!SmartIndexer::indexable(items.back().path));

        auto store = std::make_shared<EmbeddingStore>(QDir::toNativeSeparators(tmp.filePath(QStringLiteral("s.ptemb"))).toStdWString());
        SmartIndexer ix(enc, store);
        ix.setPaused(true);
        ix.start(items);
        QCOMPARE(ix.progress().total, std::size_t(4));  // the wav is skipped
        QTest::qWait(300);
        QCOMPARE(ix.progress().done, std::size_t(0));  // paused
        ix.setPaused(false);
        QTRY_VERIFY_WITH_TIMEOUT(!ix.progress().running, 20000);
        QCOMPARE(store->count(), std::size_t(4));

        const auto top = store->rank(enc->encodeText(QStringLiteral("something red")), 2);
        QStringList names;
        for (const auto& [p, s] : top) names << QFileInfo(QString::fromStdWString(p)).fileName();
        names.sort();
        QCOMPARE(names, (QStringList{QStringLiteral("apple.png"), QStringLiteral("cherry.png")}));
        const auto blue = store->rank(enc->encodeImage(solid(8, 8, Qt::blue)), 1);
        QVERIFY(QString::fromStdWString(blue[0].first).endsWith(QStringLiteral("water.png")));

        // Restart: nothing to do; then one edit is picked up.
        SmartIndexer again(enc, store);
        again.start(items);
        QCOMPARE(again.progress().total, std::size_t(0));
        items[2].mtime = 2;
        again.start(items);
        QCOMPARE(again.progress().total, std::size_t(1));
        QTRY_VERIFY_WITH_TIMEOUT(!again.progress().running, 20000);

        // Relevance check: tags as ground truth.
        std::unordered_map<std::wstring, std::vector<std::string>> tags = {
            {items[0].path_cf, {"red", "fruit"}}, {items[1].path_cf, {"red", "fruit"}}, {items[2].path_cf, {"green"}}, {items[3].path_cf, {"blue"}}};
        const auto rep = measureRelevance(*enc, *store, tags, 2, 2);
        QCOMPARE(int(rep.rows.size()), 2);  // "red" and "fruit" have 2+ assets
        for (const auto& row : rep.rows)
            if (row.tag == "red") QCOMPARE(row.precision_at_k, 1.0);
        QVERIFY(rep.random_baseline > 0.4 && rep.random_baseline < 0.6);
    }

    // ------------------------------------------------------------------ controller + dialog
    void dialogFindsAssetsByDescription() {
        QTemporaryDir tmp;
        const std::wstring data = QDir::toNativeSeparators(tmp.filePath(QStringLiteral("data"))).toStdWString();
        const auto files = clipModelFiles(data);
        QDir().mkpath(QFileInfo(QString::fromStdWString(files.vision)).absolutePath());
        QVERIFY(QFile::copy(QString::fromStdWString(testModels().vision), QString::fromStdWString(files.vision)));
        QVERIFY(QFile::copy(QString::fromStdWString(testModels().text), QString::fromStdWString(files.text)));
        QVERIFY(clipModelInstalled(data));
        const QString ws = tmp.filePath(QStringLiteral("WS"));
        QDir().mkpath(ws);
        std::vector<SmartIndexer::Item> items;
        for (const auto& [n, c] : {std::pair{QStringLiteral("ruby.png"), QColor(230, 10, 10)}, std::pair{QStringLiteral("moss.png"), QColor(10, 200, 20)},
                                   std::pair{QStringLiteral("sea.png"), QColor(0, 30, 220)}}) {
            const std::wstring p = savePng(ws, n, solid(24, 24, c));
            items.push_back({p, platform::caseFold(p), 100, 1});
        }
        ui::SmartSearchController ctl(data);
        QTRY_VERIFY_WITH_TIMEOUT(ctl.ready(), 10000);
        ctl.setProject("p", items);
        QTRY_VERIFY_WITH_TIMEOUT(!ctl.progress().running && ctl.statusText().contains(QStringLiteral("3 assets")), 20000);
        std::string err;
        const auto r = ctl.searchText(QStringLiteral("green"), &err);
        QVERIFY(!r.empty());
        QVERIFY(QString::fromStdWString(r.front().first).endsWith(QStringLiteral("moss.png")));
        const auto sim = ctl.searchSimilar(items[2].path_cf, &err);
        QVERIFY(std::none_of(sim.begin(), sim.end(), [&](const auto& e) { return platform::caseFold(e.first) == items[2].path_cf; }));

        ui::ThemeTokens tokens;
        ui::SmartSearchDialog dlg(&ctl, tokens);
        dlg.resize(760, 520);
        dlg.show();
        auto* q = dlg.findChild<QLineEdit*>();
        QVERIFY(q && q->isEnabled());
        q->setText(QStringLiteral("something red"));
        QTest::keyClick(q, Qt::Key_Return);
        auto* list = dlg.findChild<QListWidget*>();
        QVERIFY(list && list->count() >= 1);
        QCOMPARE(list->item(0)->text(), QStringLiteral("ruby.png"));
        QTRY_VERIFY_WITH_TIMEOUT(!list->item(0)->icon().isNull(), 5000);
        QTest::qWait(300);
        if (qEnvironmentVariableIsSet("PT_SHOT")) dlg.grab().save(QStringLiteral("smart_search_dialog.png"));
    }
};

QTEST_MAIN(TestSmart)
#include "test_smart.moc"
