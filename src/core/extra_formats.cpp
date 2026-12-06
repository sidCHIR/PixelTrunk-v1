#include "core/extra_formats.hpp"

#include <QPainter>

#include <algorithm>
#include <cstring>

#include "miniz.h"

namespace iao {

namespace {

constexpr int kMaxSide = 16384;

struct Reader {
    const unsigned char* p;
    std::size_t n;
    std::size_t pos = 0;
    bool ok = true;
    bool need(std::size_t k) {
        if (pos + k > n) ok = false;
        return ok;
    }
    std::uint8_t u8() { return need(1) ? p[pos++] : 0; }
    std::uint16_t be16() { if (!need(2)) return 0; const std::uint16_t v = static_cast<std::uint16_t>((p[pos] << 8) | p[pos + 1]); pos += 2; return v; }
    std::uint32_t be32() { if (!need(4)) return 0; const std::uint32_t v = (std::uint32_t(p[pos]) << 24) | (std::uint32_t(p[pos + 1]) << 16) | (std::uint32_t(p[pos + 2]) << 8) | p[pos + 3]; pos += 4; return v; }
    std::uint16_t le16() { if (!need(2)) return 0; const std::uint16_t v = static_cast<std::uint16_t>(p[pos] | (p[pos + 1] << 8)); pos += 2; return v; }
    std::uint32_t le32() { if (!need(4)) return 0; const std::uint32_t v = p[pos] | (std::uint32_t(p[pos + 1]) << 8) | (std::uint32_t(p[pos + 2]) << 16) | (std::uint32_t(p[pos + 3]) << 24); pos += 4; return v; }
    void skip(std::size_t k) { if (need(k)) pos += k; }
};

bool fail(std::string* err, const char* msg) {
    if (err) *err = msg;
    return false;
}

}  // namespace

// ---------------------------------------------------------------- PSD
QImage decodePsd(const QByteArray& data, std::string* err) {
    Reader r{reinterpret_cast<const unsigned char*>(data.constData()), static_cast<std::size_t>(data.size())};
    if (data.size() < 26 || std::memcmp(r.p, "8BPS", 4) != 0) return fail(err, "Not a Photoshop file."), QImage();
    r.skip(4);
    const int version = r.be16();
    if (version != 1) return fail(err, "Large-document PSB files aren't supported."), QImage();
    r.skip(6);
    const int channels = r.be16();
    const int h = static_cast<int>(r.be32());
    const int w = static_cast<int>(r.be32());
    const int depth = r.be16();
    const int mode = r.be16();
    if (w <= 0 || h <= 0 || w > kMaxSide || h > kMaxSide || channels < 1 || channels > 56) return fail(err, "Invalid PSD size."), QImage();
    if (depth != 8 && depth != 16) return fail(err, "Only 8- and 16-bit PSD files are supported."), QImage();
    if (mode != 3 && mode != 1) return fail(err, "Only RGB and grayscale PSD files are supported."), QImage();
    for (int section = 0; section < 3; ++section) r.skip(r.be32());  // colour mode data, image resources, layers
    const int compression = r.be16();
    if (!r.ok) return fail(err, "Truncated PSD."), QImage();
    const int bpc = depth / 8;
    const std::size_t plane = static_cast<std::size_t>(w) * h;
    const int used = std::min(channels, mode == 3 ? 4 : 2);
    std::vector<std::uint8_t> planes(plane * static_cast<std::size_t>(used), 255);
    if (compression == 0) {
        for (int c = 0; c < channels; ++c) {
            for (std::size_t i = 0; i < plane; ++i) {
                const std::uint8_t v = r.u8();
                if (bpc == 2) r.u8();
                if (c < used) planes[static_cast<std::size_t>(c) * plane + i] = v;
            }
        }
    } else if (compression == 1) {
        std::vector<std::uint16_t> counts(static_cast<std::size_t>(channels) * h);
        for (auto& c : counts) c = r.be16();
        std::vector<std::uint8_t> row(static_cast<std::size_t>(w) * bpc);
        for (int c = 0; c < channels; ++c) {
            for (int y = 0; y < h; ++y) {
                const std::size_t end = r.pos + counts[static_cast<std::size_t>(c) * h + y];
                std::size_t o = 0;
                while (r.pos < end && o < row.size() && r.ok) {
                    const int len = static_cast<std::int8_t>(r.u8());
                    if (len >= 0) {
                        for (int k = 0; k <= len && o < row.size(); ++k) row[o++] = r.u8();
                    } else if (len != -128) {
                        const std::uint8_t v = r.u8();
                        for (int k = 0; k < 1 - len && o < row.size(); ++k) row[o++] = v;
                    }
                }
                r.pos = end;
                if (c < used)
                    for (int x = 0; x < w; ++x) planes[static_cast<std::size_t>(c) * plane + static_cast<std::size_t>(y) * w + x] = row[static_cast<std::size_t>(x) * bpc];
            }
        }
    } else {
        return fail(err, "Unsupported PSD compression (ZIP)."), QImage();
    }
    if (!r.ok) return fail(err, "Truncated PSD image data."), QImage();
    const bool alpha = (mode == 3 && used == 4) || (mode == 1 && used == 2);
    QImage img(w, h, QImage::Format_ARGB32);
    for (int y = 0; y < h; ++y) {
        auto* line = reinterpret_cast<QRgb*>(img.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const std::size_t i = static_cast<std::size_t>(y) * w + x;
            if (mode == 3) {
                line[x] = qRgba(planes[i], planes[plane + i], planes[2 * plane + i], alpha ? planes[3 * plane + i] : 255);
            } else {
                line[x] = qRgba(planes[i], planes[i], planes[i], alpha ? planes[plane + i] : 255);
            }
        }
    }
    return img;
}

// ---------------------------------------------------------------- Aseprite
std::vector<QImage> decodeAseprite(const QByteArray& data, std::vector<int>* durations, std::string* err) {
    std::vector<QImage> frames;
    Reader r{reinterpret_cast<const unsigned char*>(data.constData()), static_cast<std::size_t>(data.size())};
    if (data.size() < 128) return fail(err, "Not an Aseprite file."), frames;
    r.le32();
    if (r.le16() != 0xA5E0) return fail(err, "Not an Aseprite file."), frames;
    const int nframes = r.le16();
    const int w = r.le16(), h = r.le16(), bpp = r.le16();
    r.le32();
    r.le16();
    r.skip(8);
    const int transparent_index = r.u8();
    r.pos = 128;
    if (w <= 0 || h <= 0 || w > kMaxSide || h > kMaxSide || (bpp != 32 && bpp != 16 && bpp != 8) || nframes <= 0 || nframes > 4096)
        return fail(err, "Unsupported Aseprite file."), frames;

    struct Layer { bool visible = true; int opacity = 255; int type = 0; };
    std::vector<Layer> layers;
    std::vector<QRgb> palette(256, qRgba(0, 0, 0, 0));
    std::vector<std::vector<QImage>> cel_cache;  // per frame per layer (for linked cels)
    cel_cache.resize(static_cast<std::size_t>(nframes));

    struct Cel { int layer; int x, y; int opacity; int z; QImage img; };
    auto decodeCelPixels = [&](const unsigned char* px, std::size_t n, int cw, int ch) -> QImage {
        const int bytes = bpp / 8;
        if (cw <= 0 || ch <= 0 || cw > kMaxSide || ch > kMaxSide || n < static_cast<std::size_t>(cw) * ch * bytes) return {};
        QImage img(cw, ch, QImage::Format_ARGB32);
        for (int y = 0; y < ch; ++y) {
            auto* line = reinterpret_cast<QRgb*>(img.scanLine(y));
            for (int x = 0; x < cw; ++x) {
                const unsigned char* q = px + (static_cast<std::size_t>(y) * cw + x) * bytes;
                if (bpp == 32) line[x] = qRgba(q[0], q[1], q[2], q[3]);
                else if (bpp == 16) line[x] = qRgba(q[0], q[0], q[0], q[1]);
                else line[x] = (q[0] == transparent_index) ? qRgba(0, 0, 0, 0) : palette[q[0]];
            }
        }
        return img;
    };

    for (int f = 0; f < nframes && r.ok; ++f) {
        const std::size_t frame_start = r.pos;
        const std::uint32_t frame_bytes = r.le32();
        if (r.le16() != 0xF1FA) return fail(err, "Damaged Aseprite frame."), frames;
        const int old_chunks = r.le16();
        const int duration = r.le16();
        r.skip(2);
        const std::uint32_t new_chunks = r.le32();
        const std::uint32_t chunks = new_chunks ? new_chunks : static_cast<std::uint32_t>(old_chunks);
        std::vector<Cel> cels;
        cel_cache[static_cast<std::size_t>(f)].assign(layers.size() + 64, QImage());
        for (std::uint32_t c = 0; c < chunks && r.ok; ++c) {
            const std::size_t cstart = r.pos;
            const std::uint32_t csize = r.le32();
            const int type = r.le16();
            if (csize < 6 || cstart + csize > r.n) return fail(err, "Damaged Aseprite chunk."), frames;
            if (type == 0x2004) {  // layer
                Layer L;
                const int flags = r.le16();
                L.type = r.le16();
                r.le16();
                r.skip(4);
                r.le16();
                L.opacity = r.u8();
                L.visible = flags & 1;
                layers.push_back(L);
            } else if (type == 0x2019) {  // palette
                const std::uint32_t size = r.le32(), first = r.le32(), last = r.le32();
                r.skip(8);
                if (size > 256 * 256) return fail(err, "Bad palette."), frames;
                if (palette.size() < size) palette.resize(size);
                for (std::uint32_t i = first; i <= last && i < palette.size() && r.ok; ++i) {
                    const int pflags = r.le16();
                    const int rr = r.u8(), gg = r.u8(), bb = r.u8(), aa = r.u8();
                    palette[i] = qRgba(rr, gg, bb, aa);
                    if (pflags & 1) r.skip(r.le16());
                }
            } else if (type == 0x2005) {  // cel
                Cel cel;
                cel.layer = r.le16();
                cel.x = static_cast<std::int16_t>(r.le16());
                cel.y = static_cast<std::int16_t>(r.le16());
                cel.opacity = r.u8();
                const int cel_type = r.le16();
                cel.z = static_cast<std::int16_t>(r.le16());
                r.skip(5);
                const std::size_t end = cstart + csize;
                if (cel_type == 0) {
                    const int cw = r.le16(), ch = r.le16();
                    cel.img = decodeCelPixels(r.p + r.pos, end - std::min(end, r.pos), cw, ch);
                } else if (cel_type == 1) {
                    const int link = r.le16();
                    if (link >= 0 && link < f && static_cast<std::size_t>(cel.layer) < cel_cache[static_cast<std::size_t>(link)].size())
                        cel.img = cel_cache[static_cast<std::size_t>(link)][static_cast<std::size_t>(cel.layer)];
                } else if (cel_type == 2) {
                    const int cw = r.le16(), ch = r.le16();
                    const std::size_t want = static_cast<std::size_t>(std::max(0, cw)) * std::max(0, ch) * (bpp / 8);
                    if (want > 0 && want <= 256u * 1024 * 1024 && r.pos < end) {
                        std::vector<unsigned char> buf(want);
                        mz_ulong out_len = static_cast<mz_ulong>(want);
                        if (mz_uncompress(buf.data(), &out_len, r.p + r.pos, static_cast<mz_ulong>(end - r.pos)) == MZ_OK)
                            cel.img = decodeCelPixels(buf.data(), out_len, cw, ch);
                    }
                }
                if (!cel.img.isNull() && static_cast<std::size_t>(cel.layer) < cel_cache[static_cast<std::size_t>(f)].size())
                    cel_cache[static_cast<std::size_t>(f)][static_cast<std::size_t>(cel.layer)] = cel.img;
                if (!cel.img.isNull()) cels.push_back(std::move(cel));
            }
            r.pos = cstart + csize;
        }
        r.pos = frame_start + frame_bytes;
        std::stable_sort(cels.begin(), cels.end(), [](const Cel& a, const Cel& b) { return a.layer + a.z < b.layer + b.z; });
        QImage canvas(w, h, QImage::Format_ARGB32_Premultiplied);
        canvas.fill(Qt::transparent);
        QPainter p(&canvas);
        for (const auto& cel : cels) {
            if (static_cast<std::size_t>(cel.layer) < layers.size()) {
                const Layer& L = layers[static_cast<std::size_t>(cel.layer)];
                if (!L.visible || L.type != 0) continue;
                p.setOpacity((cel.opacity / 255.0) * (L.opacity / 255.0));
            } else {
                p.setOpacity(cel.opacity / 255.0);
            }
            p.drawImage(cel.x, cel.y, cel.img);
        }
        p.end();
        frames.push_back(canvas);
        if (durations) durations->push_back(duration > 0 ? duration : 100);
    }
    if (frames.empty()) fail(err, "The Aseprite file has no frames.");
    return frames;
}

// ---------------------------------------------------------------- DDS
namespace {

QRgb rgb565(std::uint16_t c) {
    const int r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    return qRgb((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2));
}

void decodeColorBlock(const unsigned char* b, QRgb out[16], bool dxt1) {
    const std::uint16_t c0 = static_cast<std::uint16_t>(b[0] | (b[1] << 8)), c1 = static_cast<std::uint16_t>(b[2] | (b[3] << 8));
    QRgb pal[4];
    pal[0] = rgb565(c0);
    pal[1] = rgb565(c1);
    auto mix = [](QRgb a, QRgb c, int wa, int wc, int d) {
        return qRgb((qRed(a) * wa + qRed(c) * wc) / d, (qGreen(a) * wa + qGreen(c) * wc) / d, (qBlue(a) * wa + qBlue(c) * wc) / d);
    };
    if (c0 > c1 || !dxt1) {
        pal[2] = mix(pal[0], pal[1], 2, 1, 3);
        pal[3] = mix(pal[0], pal[1], 1, 2, 3);
    } else {
        pal[2] = mix(pal[0], pal[1], 1, 1, 2);
        pal[3] = qRgba(0, 0, 0, 0);
    }
    const std::uint32_t bits = b[4] | (b[5] << 8) | (b[6] << 16) | (std::uint32_t(b[7]) << 24);
    for (int i = 0; i < 16; ++i) out[i] = pal[(bits >> (2 * i)) & 3];
}

}  // namespace

QImage decodeDds(const QByteArray& data, std::string* err) {
    Reader r{reinterpret_cast<const unsigned char*>(data.constData()), static_cast<std::size_t>(data.size())};
    if (data.size() < 128 || std::memcmp(r.p, "DDS ", 4) != 0) return fail(err, "Not a DDS file."), QImage();
    r.pos = 12;
    const int h = static_cast<int>(r.le32());
    const int w = static_cast<int>(r.le32());
    r.pos = 80;
    const std::uint32_t pf_flags = r.le32();
    char four[5] = {0};
    std::memcpy(four, r.p + 84, 4);
    r.pos = 88;
    const std::uint32_t bits = r.le32(), rm = r.le32(), gm = r.le32(), bm = r.le32(), am = r.le32();
    std::size_t off = 128;
    if (w <= 0 || h <= 0 || w > kMaxSide || h > kMaxSide) return fail(err, "Invalid DDS size."), QImage();
    int bc = 0;  // 1, 2, 3 = BC1..BC3
    bool rgba8 = false, bgra8 = false;
    if (pf_flags & 0x4) {
        const std::string fc(four);
        if (fc == "DXT1") bc = 1;
        else if (fc == "DXT2" || fc == "DXT3") bc = 2;
        else if (fc == "DXT4" || fc == "DXT5") bc = 3;
        else if (fc == "DX10") {
            if (data.size() < 148) return fail(err, "Truncated DDS."), QImage();
            r.pos = 128;
            const std::uint32_t dxgi = r.le32();
            off = 148;
            if (dxgi == 71 || dxgi == 72) bc = 1;
            else if (dxgi == 74 || dxgi == 75) bc = 2;
            else if (dxgi == 77 || dxgi == 78) bc = 3;
            else if (dxgi == 28 || dxgi == 29) rgba8 = true;
            else if (dxgi == 87 || dxgi == 91) bgra8 = true;
            else return fail(err, "This DDS compression (BC4–BC7 / HDR) isn't supported yet."), QImage();
        } else {
            return fail(err, "Unsupported DDS compression."), QImage();
        }
    }
    QImage img(w, h, QImage::Format_ARGB32);
    const unsigned char* src = r.p + off;
    const std::size_t avail = r.n - off;
    if (bc) {
        const int bw = (w + 3) / 4, bh = (h + 3) / 4;
        const std::size_t block = bc == 1 ? 8 : 16;
        if (avail < static_cast<std::size_t>(bw) * bh * block) return fail(err, "Truncated DDS image data."), QImage();
        for (int by = 0; by < bh; ++by)
            for (int bx = 0; bx < bw; ++bx) {
                const unsigned char* blk = src + (static_cast<std::size_t>(by) * bw + bx) * block;
                QRgb col[16];
                int alpha[16];
                std::fill(alpha, alpha + 16, 255);
                if (bc == 1) {
                    decodeColorBlock(blk, col, true);
                    for (int i = 0; i < 16; ++i) alpha[i] = qAlpha(col[i]);
                } else if (bc == 2) {
                    for (int i = 0; i < 16; ++i) alpha[i] = ((blk[i / 2] >> ((i % 2) * 4)) & 15) * 17;
                    decodeColorBlock(blk + 8, col, false);
                } else {
                    const int a0 = blk[0], a1 = blk[1];
                    int ap[8] = {a0, a1};
                    if (a0 > a1) for (int i = 1; i < 7; ++i) ap[i + 1] = ((7 - i) * a0 + i * a1) / 7;
                    else { for (int i = 1; i < 5; ++i) ap[i + 1] = ((5 - i) * a0 + i * a1) / 5; ap[6] = 0; ap[7] = 255; }
                    std::uint64_t abits = 0;
                    for (int i = 0; i < 6; ++i) abits |= std::uint64_t(blk[2 + i]) << (8 * i);
                    for (int i = 0; i < 16; ++i) alpha[i] = ap[(abits >> (3 * i)) & 7];
                    decodeColorBlock(blk + 8, col, false);
                }
                for (int i = 0; i < 16; ++i) {
                    const int x = bx * 4 + i % 4, y = by * 4 + i / 4;
                    if (x < w && y < h) img.setPixel(x, y, qRgba(qRed(col[i]), qGreen(col[i]), qBlue(col[i]), alpha[i]));
                }
            }
        return img;
    }
    const int bytes = rgba8 || bgra8 ? 4 : static_cast<int>(bits / 8);
    if (bytes != 3 && bytes != 4) return fail(err, "Unsupported uncompressed DDS layout."), QImage();
    if (avail < static_cast<std::size_t>(w) * h * bytes) return fail(err, "Truncated DDS image data."), QImage();
    auto chan = [](std::uint32_t v, std::uint32_t mask) -> int {
        if (!mask) return 255;
        int shift = 0;
        while (!((mask >> shift) & 1)) ++shift;
        const std::uint32_t m = mask >> shift;
        return static_cast<int>(((v >> shift) & m) * 255 / m);
    };
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const unsigned char* q = src + (static_cast<std::size_t>(y) * w + x) * bytes;
            if (rgba8) { img.setPixel(x, y, qRgba(q[0], q[1], q[2], q[3])); continue; }
            if (bgra8) { img.setPixel(x, y, qRgba(q[2], q[1], q[0], q[3])); continue; }
            std::uint32_t v = q[0] | (q[1] << 8) | (q[2] << 16) | (bytes == 4 ? std::uint32_t(q[3]) << 24 : 0);
            img.setPixel(x, y, qRgba(chan(v, rm), chan(v, gm), chan(v, bm), (pf_flags & 0x1) ? chan(v, am) : 255));
        }
    return img;
}

// ---------------------------------------------------------------- QOI
QImage decodeQoi(const QByteArray& data, std::string* err) {
    Reader r{reinterpret_cast<const unsigned char*>(data.constData()), static_cast<std::size_t>(data.size())};
    if (data.size() < 22 || std::memcmp(r.p, "qoif", 4) != 0) return fail(err, "Not a QOI file."), QImage();
    r.skip(4);
    const int w = static_cast<int>(r.be32()), h = static_cast<int>(r.be32());
    r.u8();
    r.u8();
    if (w <= 0 || h <= 0 || w > kMaxSide || h > kMaxSide) return fail(err, "Invalid QOI size."), QImage();
    QImage img(w, h, QImage::Format_ARGB32);
    QRgb index[64] = {};
    int pr = 0, pg = 0, pb = 0, pa = 255, run = 0;
    const std::size_t total = static_cast<std::size_t>(w) * h;
    auto* out = reinterpret_cast<QRgb*>(img.bits());
    for (std::size_t i = 0; i < total; ++i) {
        if (run > 0) {
            --run;
        } else if (r.pos < r.n - 8) {
            const int b1 = r.u8();
            if (b1 == 0xFE) { pr = r.u8(); pg = r.u8(); pb = r.u8(); }
            else if (b1 == 0xFF) { pr = r.u8(); pg = r.u8(); pb = r.u8(); pa = r.u8(); }
            else if ((b1 & 0xC0) == 0x00) { const QRgb c = index[b1]; pr = qRed(c); pg = qGreen(c); pb = qBlue(c); pa = qAlpha(c); }
            else if ((b1 & 0xC0) == 0x40) { pr = (pr + ((b1 >> 4) & 3) - 2) & 255; pg = (pg + ((b1 >> 2) & 3) - 2) & 255; pb = (pb + (b1 & 3) - 2) & 255; }
            else if ((b1 & 0xC0) == 0x80) {
                const int b2 = r.u8();
                const int vg = (b1 & 0x3F) - 32;
                pr = (pr + vg - 8 + ((b2 >> 4) & 15)) & 255;
                pg = (pg + vg) & 255;
                pb = (pb + vg - 8 + (b2 & 15)) & 255;
            } else { run = b1 & 0x3F; }
            index[(pr * 3 + pg * 5 + pb * 7 + pa * 11) % 64] = qRgba(pr, pg, pb, pa);
        }
        out[i] = qRgba(pr, pg, pb, pa);
    }
    if (!r.ok) return fail(err, "Truncated QOI."), QImage();
    return img;
}

}  // namespace iao
