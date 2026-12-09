// Mutation fuzzer for every parser that reads files from asset packs (images, models, .blend, audio, fonts, ZIP).
// Not shipped: build with -DPIXELTRUNK_BUILD_FUZZ=ON (ideally with -fsanitize=address,undefined) and run
//
//   pt_fuzz <seconds> <rng-seed> <workdir> <seed files...>
//
// Each iteration picks a seed file, mutates it, writes it to <workdir>/cur.<ext> and runs the matching parsers.
// A crash, sanitizer report, uncaught exception or a hang (SIGALRM after 8 s) ends the process; the input that
// caused it is still in <workdir>/cur.<ext> for the driver script to keep.
#include "core/audio.hpp"
#include "core/blend_loader.hpp"
#include "core/directory_scanner.hpp"
#include "core/extra_formats.hpp"
#include "core/font_preview.hpp"
#include "core/model_loader.hpp"
#include "core/model_render.hpp"
#include "core/tga_decoder.hpp"
#include "core/thumbnail_pipeline.hpp"
#include "core/zip_pack.hpp"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>

#include <csignal>
#include <cstdio>
#include <random>
#include <unistd.h>

using namespace iao;

namespace {

std::mt19937_64 rng;
std::size_t rnd(std::size_t n) { return n ? static_cast<std::size_t>(rng() % n) : 0; }

QByteArray mutate(QByteArray d) {
    static const std::int64_t interesting[] = {0, 1, -1, 0x7F, 0x80, 0xFF, 0x7FFF, 0x8000, 0xFFFF, 0x7FFFFFFF,
                                               static_cast<std::int64_t>(0x80000000u), static_cast<std::int64_t>(0xFFFFFFFFu), 64, 4096, 65536};
    const int rounds = 1 + static_cast<int>(rnd(8));
    for (int r = 0; r < rounds && !d.isEmpty(); ++r) {
        const std::size_t n = static_cast<std::size_t>(d.size());
        // Bias towards headers, where lengths and counts live.
        const std::size_t pos = rnd(3) == 0 ? rnd(std::min<std::size_t>(n, 256)) : rnd(n);
        switch (rnd(9)) {
        case 0: d[static_cast<int>(pos)] = static_cast<char>(d[static_cast<int>(pos)] ^ (1 << rnd(8))); break;
        case 1: d[static_cast<int>(pos)] = static_cast<char>(rnd(256)); break;
        case 2: {  // interesting integer, 1/2/4 bytes, either endianness
            const std::int64_t v = interesting[rnd(std::size(interesting))];
            const int width = 1 << rnd(3);
            const bool be = rnd(2);
            for (int i = 0; i < width && pos + static_cast<std::size_t>(i) < n; ++i)
                d[static_cast<int>(pos) + i] = static_cast<char>((v >> (8 * (be ? width - 1 - i : i))) & 0xFF);
            break;
        }
        case 3: d.truncate(static_cast<int>(pos)); break;
        case 4: {  // duplicate a chunk
            const std::size_t len = 1 + rnd(std::min<std::size_t>(64, n - pos));
            d.insert(static_cast<int>(rnd(n)), d.mid(static_cast<int>(pos), static_cast<int>(len)));
            break;
        }
        case 5: d.remove(static_cast<int>(pos), static_cast<int>(1 + rnd(std::min<std::size_t>(32, n - pos)))); break;
        case 6: d.insert(static_cast<int>(pos), QByteArray(static_cast<int>(1 + rnd(16)), static_cast<char>(rnd(256)))); break;
        case 7: {  // swap two bytes
            const std::size_t b = rnd(n);
            std::swap(d[static_cast<int>(pos)], d[static_cast<int>(b)]);
            break;
        }
        default: if (rnd(4) == 0) d.append(QByteArray(static_cast<int>(rnd(512)), '\0')); break;
        }
    }
    return d;
}

ImageFormat formatOf(const QString& ext) {
    static const QMap<QString, ImageFormat> m = {
        {"png", ImageFormat::PNG}, {"jpg", ImageFormat::JPG}, {"gif", ImageFormat::GIF}, {"bmp", ImageFormat::BMP},
        {"webp", ImageFormat::WEBP}, {"tga", ImageFormat::TGA}, {"psd", ImageFormat::PSD}, {"aseprite", ImageFormat::ASE},
        {"dds", ImageFormat::DDS}, {"qoi", ImageFormat::QOI}, {"svg", ImageFormat::SVG}, {"tiff", ImageFormat::TIFF},
        {"ico", ImageFormat::ICO}};
    return m.value(ext, ImageFormat::Unknown);
}

void runOne(const QString& path, const QString& ext, const QByteArray& bytes, const QString& workdir) {
    const std::wstring p = path.toStdWString();
    std::string err;
    if (ext == "blend") {
        ModelInfo info;
        ModelGeometry geo;
        if (loadBlend(p, &info, &geo, &err)) {
            ModelRenderOptions o;
            o.size_px = 96;
            (void)renderModel(geo, o);
            (void)renderUvLayout(geo, 64);
        }
        return;
    }
    if (ext == "glb" || ext == "gltf" || ext == "fbx" || ext == "obj") {
        ModelInfo info;
        ModelGeometry geo;
        if (loadModel(p, &info, &geo, &err)) {
            ModelRenderOptions o;
            o.size_px = 96;
            (void)renderModel(geo, o);
            (void)renderUvLayout(geo, 64);
        }
        return;
    }
    if (ext == "wav" || ext == "ogg" || ext == "mp3" || ext == "flac") {
        AudioClip clip;
        (void)decodeAudio(p, &clip, &err, 3.0);
        return;
    }
    if (ext == "ttf" || ext == "otf") {
        FontInfo fi;
        (void)readFontInfo(p, &fi, &err);
        (void)renderFontThumbnail(p, 64, Qt::white, &err);
        return;
    }
    if (ext == "zip") {
        ZipPack z;
        if (!z.open(p, &err)) return;
        std::vector<std::string> names;
        for (const auto& e : z.entries()) {
            names.push_back(e.name);
            (void)z.read(e.name, 4u << 20, &err);
        }
        const QString out = workdir + "/zout";
        QDir(out).removeRecursively();
        QDir().mkpath(out);
        (void)z.extract(names, out.toStdWString(), true);
        // Nothing may land outside the extraction folder (zip slip).
        QDirIterator it(workdir, QDir::Files | QDir::NoDotAndDotDot | QDir::Hidden, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString f = it.next();
            if (!f.startsWith(out + "/") && !QFileInfo(f).fileName().startsWith("cur.")) {
                std::fprintf(stderr, "ZIP SLIP: wrote %s\n", qPrintable(f));
                std::abort();
            }
        }
        return;
    }
    const ImageFormat fmt = formatOf(ext);
    if (fmt == ImageFormat::Unknown) return;
    (void)DirectoryScanner::probeImageHeaderFast(p);
    if (fmt == ImageFormat::TGA) (void)decodeTga(bytes, 256, &err);
    if (fmt == ImageFormat::PSD) (void)decodePsd(bytes, &err);
    if (fmt == ImageFormat::DDS) (void)decodeDds(bytes, &err);
    if (fmt == ImageFormat::QOI) (void)decodeQoi(bytes, &err);
    if (fmt == ImageFormat::ASE) (void)decodeAseprite(bytes, nullptr, &err);
    (void)decodeExtraImage(p, fmt, 256, &err);
}

void onAlarm(int) {
    static const char msg[] = "HANG: one input took longer than 8 s\n";
    (void)!write(2, msg, sizeof msg - 1);
    std::abort();
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 5) {
        std::fprintf(stderr, "usage: pt_fuzz <seconds> <rng-seed> <workdir> <seed files...>\n");
        return 2;
    }
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    const int seconds = std::atoi(argv[1]);
    rng.seed(std::strtoull(argv[2], nullptr, 10));
    const QString workdir = QString::fromLocal8Bit(argv[3]);
    QDir().mkpath(workdir);
    struct Seed {
        QString ext;
        QByteArray bytes;
    };
    std::vector<Seed> seeds;
    for (int i = 4; i < argc; ++i) {
        QFile f(QString::fromLocal8Bit(argv[i]));
        if (f.open(QIODevice::ReadOnly)) seeds.push_back({QFileInfo(f.fileName()).suffix().toLower(), f.readAll()});
    }
    if (seeds.empty()) return 2;
    std::signal(SIGALRM, onAlarm);
    if (seconds == 0) {  // replay: run each given file once, unmutated (for checking saved crash inputs)
        for (const Seed& s : seeds) {
            const QString path = workdir + "/cur." + s.ext;
            QFile f(path);
            if (!f.open(QIODevice::WriteOnly) || f.write(s.bytes) != s.bytes.size()) return 3;
            f.close();
            alarm(8);
            runOne(path, s.ext, s.bytes, workdir);
            alarm(0);
        }
        std::printf("replayed %zu\n", seeds.size());
        return 0;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    long iterations = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        const Seed& s = seeds[rnd(seeds.size())];
        const QByteArray data = rnd(10) == 0 ? s.bytes : mutate(s.bytes);
        const QString path = workdir + "/cur." + s.ext;
        {
            QFile f(path);
            if (!f.open(QIODevice::WriteOnly) || f.write(data) != data.size()) return 3;
        }
        alarm(8);
        runOne(path, s.ext, data, workdir);
        alarm(0);
        ++iterations;
    }
    std::printf("ok %ld iterations\n", iterations);
    return 0;
}
