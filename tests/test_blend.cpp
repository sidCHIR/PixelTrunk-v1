// .blend support: Blender 4.2 (CustomData attribute layers, gzip) and Blender 5.3 (AttributeStorage, zstd,
// large-file header), object transforms and parents, material colours, the embedded thumbnail fallback and
// damaged files. Fixtures are made with the official `bpy` module (see tests/data/blend/README.md).
#include "core/blend_loader.hpp"
#include "core/blender_bridge.hpp"
#include "core/model_loader.hpp"
#include "core/model_render.hpp"
#include "core/thumbnail_pipeline.hpp"
#include "core/types.hpp"

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QtTest>

#include <algorithm>
#include <limits>

using namespace iao;

namespace {

std::wstring fixture(const char* name) {
    QString dir = QStringLiteral(PT_TEST_DATA_DIR);
#ifdef _WIN32
#ifdef _WIN32
    if (dir.startsWith(QLatin1Char('/'))) dir.prepend(QStringLiteral("Z:"));  // Linux path seen through Wine
#endif
#endif  // Linux path seen through Wine
    dir.replace(QLatin1Char('/'), QLatin1Char('\\'));
    return QString(dir + QLatin1Char(0x5C) + QString::fromLatin1(name)).toStdWString();
}

struct Box {
    float mn[3]{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
    float mx[3]{-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};
};
Box bounds(const ModelGeometry& g) {
    Box b;
    for (std::size_t i = 0; i + 2 < g.positions.size(); i += 3)
        for (int k = 0; k < 3; ++k) {
            b.mn[k] = std::min(b.mn[k], g.positions[i + static_cast<std::size_t>(k)]);
            b.mx[k] = std::max(b.mx[k], g.positions[i + static_cast<std::size_t>(k)]);
        }
    return b;
}

void checkScene(const std::wstring& path, const char* version_prefix) {
    ModelInfo info;
    ModelGeometry g;
    std::string err;
    QVERIFY2(loadModel(path, &info, &g, &err), err.c_str());
    QVERIFY2(QString::fromStdString(info.format).startsWith(QLatin1String(version_prefix)), info.format.c_str());
    // Suzanne (500 faces -> 968 triangles, 507 vertices) + a cube (12 triangles, 8 vertices).
    QCOMPARE(info.triangles, 980u);
    QCOMPARE(info.vertices, 515u);
    QCOMPARE(info.meshes, 2u);
    QCOMPARE(info.materials, 2u);
    QCOMPARE(g.indices.size(), std::size_t(980 * 3));
    QCOMPARE(g.tri_rgb.size(), std::size_t(980));
    // Material slots by face: red on one side, blue on the other, untextured grey cube.
    const auto red = std::count(g.tri_rgb.begin(), g.tri_rgb.end(), 0xFF0000u);
    const auto blue = std::count(g.tri_rgb.begin(), g.tri_rgb.end(), 0x0000FFu);
    QVERIFY2(red > 300 && blue > 300, qPrintable(QStringLiteral("red %1 blue %2").arg(red).arg(blue)));
    QCOMPARE(red + blue, 968);
    // The cube's parent sits at z = 10 (Blender, Z up) -> y = 10 here (Y up); it is turned 45 degrees about Z.
    const Box b = bounds(g);
    QVERIFY2(std::abs(b.mx[1] - 11.0f) < 0.01f, qPrintable(QString::number(b.mx[1])));
    QVERIFY2(std::abs(b.mx[0] - (4.0f + std::sqrt(2.0f))) < 0.01f, qPrintable(QString::number(b.mx[0])));
    QVERIFY(std::abs(info.size[1] - (11.0f - b.mn[1])) < 0.01f);
    for (std::uint32_t i : g.indices) QVERIFY(i < g.positions.size() / 3);
}

}  // namespace

class TestBlend : public QObject {
    Q_OBJECT

private slots:
    void extensionIsAModel() {
        QCOMPARE(parseImageFormat(L"blend"), ImageFormat::BLEND);
        QCOMPARE(parseImageFormat(L"BLEND"), ImageFormat::BLEND);
        QVERIFY(isModelFormat(ImageFormat::BLEND));
        QVERIFY(isNonImageFormat(ImageFormat::BLEND));
        QVERIFY(isModelExtension(L".Blend"));
        QVERIFY(isSupportedImageExtension(L"blender well 2.blend"));
        QVERIFY(!isSupportedImageExtension(L"blender well 2.blend1"));  // Blender's own backup copies
    }

    void blender42GzipCustomDataLayers() { checkScene(fixture("b42_gz.blend"), "Blender 4.2"); }

    void blender42Uncompressed() {
        // Same file without compression: the plain path.
        const QByteArray raw = readBlendBytes(fixture("b42_gz.blend"));
        QVERIFY(raw.startsWith("BLENDER-v402"));
        QTemporaryDir tmp;
        const QString p = tmp.filePath(QStringLiteral("plain.blend"));
        QFile f(p);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(raw);
        f.close();
        checkScene(QDir::toNativeSeparators(p).toStdWString(), "Blender 4.2");
    }

    void blender53ZstdAttributeStorage() {
        QVERIFY(readBlendBytes(fixture("b53z.blend")).startsWith("BLENDER17-01v0503"));
        checkScene(fixture("b53z.blend"), "Blender 5.3");
    }

    void rendersAThumbnail() {
        std::string err;
        const QImage img = renderModelThumbnail(fixture("b53z.blend"), 128, &err);
        QVERIFY2(!img.isNull(), err.c_str());
        QCOMPARE(img.size(), QSize(128, 128));
        int coloured = 0;
        for (int y = 0; y < 128; ++y)
            for (int x = 0; x < 128; ++x) {
                const QRgb c = img.pixel(x, y);
                if (qAlpha(c) > 0 && (qRed(c) > qGreen(c) + 60 || qBlue(c) > qGreen(c) + 60)) ++coloured;
            }
        QVERIFY2(coloured > 100, qPrintable(QString::number(coloured)));  // red and blue halves of the monkey are visible
    }

    void curveOnlyFileFallsBackToBlendersOwnPreview() {
        ModelInfo info;
        ModelGeometry g;
        std::string err;
        QVERIFY(!loadModel(fixture("curve_thumb42_gz.blend"), &info, &g, &err));
        QVERIFY(QString::fromStdString(err).contains(QStringLiteral("No mesh")));
        const QImage thumb = blendEmbeddedThumbnail(fixture("curve_thumb42_gz.blend"));
        QCOMPARE(thumb.size(), QSize(8, 4));
        QCOMPARE(QColor(thumb.pixel(3, 0)).rgb() & 0xFFFFFF, 0xFF0000u);  // stored bottom-up: top row is red
        QCOMPARE(QColor(thumb.pixel(3, 3)).rgb() & 0xFFFFFF, 0x00FF00u);
        const QImage own = blendEmbeddedThumbnail(fixture("b53z.blend"));  // Blender 5 stores one even from bpy
        if (!own.isNull()) QVERIFY(own.width() > 16 && own.height() > 16);
    }

    void damagedFilesFailCleanly() {
        QTemporaryDir tmp;
        const QByteArray raw = readBlendBytes(fixture("b53z.blend"));
        auto write = [&](const QString& name, const QByteArray& bytes) {
            QFile f(tmp.filePath(name));
            f.open(QIODevice::WriteOnly);
            f.write(bytes);
            f.close();
            return QDir::toNativeSeparators(tmp.filePath(name)).toStdWString();
        };
        std::string err;
        ModelGeometry g;
        QVERIFY(!loadBlend(write(QStringLiteral("cut.blend"), raw.left(raw.size() / 3)), nullptr, &g, &err));
        QVERIFY(!loadBlend(write(QStringLiteral("junk.blend"), QByteArray("BLENDER-v402") + QByteArray(64, '\xFF')), nullptr, &g, &err));
        QVERIFY(!loadBlend(write(QStringLiteral("notblend.blend"), QByteArray("hello")), nullptr, &g, &err));
        QVERIFY(!loadBlend(write(QStringLiteral("badzstd.blend"), QByteArray("\x28\xB5\x2F\xFD") + QByteArray(100, '\x11')), nullptr, &g, &err));
        // Random corruption anywhere must never crash or hang.
        for (int i = 0; i < 60; ++i) {
            QByteArray bad = raw;
            for (int k = 0; k < 40; ++k) bad[QRandomGenerator::global()->bounded(bad.size())] = static_cast<char>(QRandomGenerator::global()->bounded(256));
            ModelGeometry gg;
            ModelInfo ii;
            (void)loadBlend(write(QStringLiteral("fuzz.blend"), bad), &ii, &gg, &err);
            for (std::uint32_t idx : gg.indices) QVERIFY(idx < gg.positions.size() / 3);
        }
    }

    void unrealExportScriptCarriesUnrealSettings() {
        const QString py = QString::fromStdString(unrealExportScript());
        QVERIFY(py.startsWith(QStringLiteral("# PixelTrunk: export a .blend for Unreal Engine")));
        for (const char* must : {"FBX_SCALE_UNITS", "mesh_smooth_type=\"FACE\"", "add_leaf_bones=False", "primary_bone_axis=\"Y\"",
                                 "embed_textures", "UCX_", "\"Armature\"", "get_rna_type().properties"})
            QVERIFY2(py.contains(QLatin1String(must)), must);
        QVERIFY(blenderVersionSupported("4.2.3"));
        QVERIFY(blenderVersionSupported("2.80"));
        QVERIFY(!blenderVersionSupported("2.79"));
        QVERIFY(blenderVersionSupported(""));
    }

    void convertDrivesBlenderSafely() {
#ifdef _WIN32
        QSKIP("Uses a stand-in Blender written as a POSIX script");
#else
        QTemporaryDir tmp;
        // A stand-in "blender": checks how it was started, then behaves like the export script would.
        const QString fake = tmp.filePath(QStringLiteral("blender"));
        {
            QFile f(fake);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(R"PY(#!/usr/bin/env python3
import json, os, sys, time
a = sys.argv[1:]
if a[:2] == ["--factory-startup", "--version"]:
    print("Blender 4.2.3 LTS"); sys.exit(0)
assert a[:3] == ["--background", "--factory-startup", "--disable-autoexec"], a
blend = a[3]
assert a[4:6] == ["--python-exit-code", "3"] and a[6] == "--python" and a[8] == "--", a
assert "FBX_SCALE_UNITS" in open(a[7]).read()
assert "PYTHONPATH" not in os.environ
job = json.load(open(a[9]))
name = os.path.basename(blend)
if "slow" in name: time.sleep(30)
if "crash" in name: sys.exit(3)
rep = {"ok": True, "blender": "4.2.3", "warnings": ["unit note"], "outputs": []}
for n, skel in (("SM_Crate", False), ("SK_Hero", True)):
    if n.lower() in [t.lower() for t in job["taken"]]: n += "_2"
    path = os.path.join(job["out_dir"], n + ".fbx")
    open(path, "wb").write(b"Kaydara FBX Binary  \0")
    rep["outputs"].append({"path": path, "name": n, "skeletal": skel, "triangles": 12, "objects": ["Crate"],
                           "collision": ["UCX_Crate_01"], "actions": ["Walk"] if skel else [],
                           "warnings": [] if job["triangulate"] and job["per_object"] else ["opts"]})
json.dump(rep, open(job["report"], "w"))
)PY");
            f.close();
            f.setPermissions(f.permissions() | QFileDevice::ExeOwner);
        }
        QCOMPARE(probeBlenderVersion(fake.toStdWString()).value_or(""), std::string("4.2.3"));
        QVERIFY(!probeBlenderVersion(tmp.filePath(QStringLiteral("nope")).toStdWString()));

        auto touch = [&](const QString& n) {
            QFile f(tmp.filePath(n));
            f.open(QIODevice::WriteOnly);
            f.write("BLENDER-v402");
            return tmp.filePath(n).toStdWString();
        };
        const std::wstring out = tmp.filePath(QStringLiteral("out")).toStdWString();
        const std::wstring work = tmp.filePath(QStringLiteral("work")).toStdWString();
        qputenv("PYTHONPATH", "/nowhere");
        BlendConversion r = convertBlendForUnreal(fake.toStdWString(), touch(QStringLiteral("props kit.blend")), out, work, {}, {"SM_Crate"});
        qunsetenv("PYTHONPATH");
        QVERIFY2(r.ok, r.error.c_str());
        QCOMPARE(r.outputs.size(), std::size_t(2));
        QCOMPARE(r.outputs[0].name, std::string("SM_Crate_2"));  // name already used in this batch
        QVERIFY(!r.outputs[0].skeletal);
        QVERIFY(r.outputs[1].skeletal);
        QCOMPARE(r.outputs[1].actions, std::vector<std::string>{"Walk"});
        QCOMPARE(r.outputs[0].collision, std::vector<std::string>{"UCX_Crate_01"});
        QCOMPARE(r.outputs[0].triangles, std::uint64_t(12));
        QCOMPARE(r.warnings, std::vector<std::string>{"unit note"});
        QVERIFY(r.outputs[0].warnings.empty());
        QVERIFY(QFile::exists(QString::fromStdWString(r.outputs[1].path)));
        QVERIFY(QDir(QString::fromStdWString(work)).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty());  // scratch removed

        UnrealFbxOptions whole;
        whole.per_object = false;
        r = convertBlendForUnreal(fake.toStdWString(), touch(QStringLiteral("a.blend")), out, work, whole);
        QVERIFY(r.ok);
        QCOMPARE(r.outputs[0].warnings, std::vector<std::string>{"opts"});  // options reached the script

        r = convertBlendForUnreal(fake.toStdWString(), touch(QStringLiteral("crash.blend")), out, work, {});
        QVERIFY(!r.ok);
        QVERIFY(!r.error.empty());

        QElapsedTimer t;
        t.start();
        r = convertBlendForUnreal(fake.toStdWString(), touch(QStringLiteral("slow.blend")), out, work, {}, {},
                                  [&t]() { return t.elapsed() > 600; });
        QVERIFY(r.cancelled);
        QVERIFY(t.elapsed() < 10000);

        r = convertBlendForUnreal(tmp.filePath(QStringLiteral("missing-blender")).toStdWString(), touch(QStringLiteral("b.blend")), out, work, {});
        QVERIFY(!r.ok);
        QVERIFY(QString::fromStdString(r.error).contains(QStringLiteral("Blender wasn't found")));
#endif
    }
};

QTEST_MAIN(TestBlend)
#include "test_blend.moc"
