#include "core/tga_decoder.hpp"

#include <cstdint>
#include <cstring>
#include <vector>

namespace iao {

namespace {

struct Reader {
    const unsigned char* p;
    std::size_t n;
    std::size_t pos = 0;
    bool take(std::size_t k, const unsigned char*& out) {
        if (k > n - pos || pos > n) return false;
        out = p + pos;
        pos += k;
        return true;
    }
    bool byte(unsigned& out) {
        const unsigned char* b = nullptr;
        if (!take(1, b)) return false;
        out = *b;
        return true;
    }
};

inline QRgb fromBits(const unsigned char* px, unsigned bpp, bool attr_alpha) {
    switch (bpp) {
        case 8: return qRgb(px[0], px[0], px[0]);
        case 15:
        case 16: {
            const unsigned v = static_cast<unsigned>(px[0]) | (static_cast<unsigned>(px[1]) << 8);
            const unsigned r = (v >> 10) & 0x1F, g = (v >> 5) & 0x1F, b = v & 0x1F;
            const unsigned a = (bpp == 16 && attr_alpha) ? ((v & 0x8000) ? 255 : 0) : 255;
            return qRgba(static_cast<int>((r << 3) | (r >> 2)), static_cast<int>((g << 3) | (g >> 2)),
                         static_cast<int>((b << 3) | (b >> 2)), static_cast<int>(a));
        }
        case 24: return qRgb(px[2], px[1], px[0]);
        case 32: return qRgba(px[2], px[1], px[0], attr_alpha ? px[3] : 255);
        default: return 0;
    }
}

bool fail(std::string* error, const char* msg) {
    if (error) *error = msg;
    return false;
}

}  // namespace

QImage decodeTga(const QByteArray& data, int max_side, std::string* error) {
    const auto* d = reinterpret_cast<const unsigned char*>(data.constData());
    const std::size_t n = static_cast<std::size_t>(data.size());
    if (n < 18) {
        fail(error, "TGA header truncated");
        return {};
    }
    const unsigned id_len = d[0];
    const unsigned cmap_type = d[1];
    const unsigned type = d[2];
    const unsigned cmap_first = d[3] | (d[4] << 8);
    const unsigned cmap_len = d[5] | (d[6] << 8);
    const unsigned cmap_bits = d[7];
    const int w = d[12] | (d[13] << 8);
    const int h = d[14] | (d[15] << 8);
    const unsigned bpp = d[16];
    const unsigned desc = d[17];
    const bool attr_alpha = (desc & 0x0F) != 0;
    const bool top_origin = (desc & 0x20) != 0;
    const bool right_origin = (desc & 0x10) != 0;

    const bool rle = type >= 9;
    const unsigned base_type = rle ? type - 8 : type;
    if (base_type < 1 || base_type > 3 || cmap_type > 1) {
        fail(error, "Unsupported TGA image type");
        return {};
    }
    if (w <= 0 || h <= 0 || w > max_side || h > max_side) {
        fail(error, "TGA dimensions out of range");
        return {};
    }
    if ((base_type == 1 && (bpp != 8 && bpp != 16)) || (base_type == 2 && bpp != 15 && bpp != 16 && bpp != 24 && bpp != 32) ||
        (base_type == 3 && bpp != 8 && bpp != 16)) {
        fail(error, "Unsupported TGA pixel depth");
        return {};
    }

    Reader r{d, n, 18};
    const unsigned char* skip = nullptr;
    if (!r.take(id_len, skip)) {
        fail(error, "TGA image id truncated");
        return {};
    }

    // Colour map (present for type 1; may also be present-but-unused in others: skip it then).
    std::vector<QRgb> palette;
    if (cmap_type == 1) {
        if (cmap_bits != 15 && cmap_bits != 16 && cmap_bits != 24 && cmap_bits != 32) {
            fail(error, "Unsupported TGA colour map depth");
            return {};
        }
        const std::size_t entry = (cmap_bits + 7) / 8;
        const unsigned char* cm = nullptr;
        if (cmap_len > 4096 || !r.take(entry * cmap_len, cm)) {
            fail(error, "TGA colour map truncated");
            return {};
        }
        if (base_type == 1) {
            palette.assign(static_cast<std::size_t>(cmap_first) + cmap_len, qRgba(0, 0, 0, 255));
            for (unsigned i = 0; i < cmap_len; ++i) {
                palette[cmap_first + i] = fromBits(cm + i * entry, cmap_bits == 15 ? 15 : cmap_bits, attr_alpha || cmap_bits == 32);
            }
        }
    } else if (base_type == 1) {
        fail(error, "Colour-mapped TGA without a colour map");
        return {};
    }

    QImage img(w, h, QImage::Format_ARGB32);
    if (img.isNull()) {
        fail(error, "Cannot allocate TGA image");
        return {};
    }
    const std::size_t px_bytes = (bpp + 7) / 8;
    const std::size_t total = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    bool has_alpha = false;

    auto toRgb = [&](const unsigned char* px) -> QRgb {
        if (base_type == 1) {
            const unsigned idx = (bpp == 8) ? px[0] : (px[0] | (px[1] << 8));
            return idx < palette.size() ? palette[idx] : qRgba(0, 0, 0, 255);
        }
        if (base_type == 3) {
            if (bpp == 16) return qRgba(px[0], px[0], px[0], attr_alpha ? px[1] : 255);
            return qRgb(px[0], px[0], px[0]);
        }
        return fromBits(px, bpp, attr_alpha);
    };
    auto put = [&](std::size_t i, QRgb c) {
        const int x0 = static_cast<int>(i % static_cast<std::size_t>(w));
        const int y0 = static_cast<int>(i / static_cast<std::size_t>(w));
        const int x = right_origin ? (w - 1 - x0) : x0;
        const int y = top_origin ? y0 : (h - 1 - y0);
        reinterpret_cast<QRgb*>(img.scanLine(y))[x] = c;
        if (qAlpha(c) != 255) has_alpha = true;
    };

    std::size_t i = 0;
    if (!rle) {
        const unsigned char* pix = nullptr;
        if (!r.take(total * px_bytes, pix)) {
            fail(error, "TGA pixel data truncated");
            return {};
        }
        for (; i < total; ++i) put(i, toRgb(pix + i * px_bytes));
    } else {
        while (i < total) {
            unsigned hdr = 0;
            if (!r.byte(hdr)) {
                fail(error, "TGA RLE data truncated");
                return {};
            }
            const std::size_t count = (hdr & 0x7F) + 1;
            if (count > total - i) {
                fail(error, "TGA RLE packet overruns image");
                return {};
            }
            const unsigned char* px = nullptr;
            if (hdr & 0x80) {
                if (!r.take(px_bytes, px)) {
                    fail(error, "TGA RLE data truncated");
                    return {};
                }
                const QRgb c = toRgb(px);
                for (std::size_t k = 0; k < count; ++k) put(i++, c);
            } else {
                if (!r.take(px_bytes * count, px)) {
                    fail(error, "TGA RLE data truncated");
                    return {};
                }
                for (std::size_t k = 0; k < count; ++k) put(i++, toRgb(px + k * px_bytes));
            }
        }
    }
    return has_alpha ? img.convertToFormat(QImage::Format_ARGB32_Premultiplied) : img.convertToFormat(QImage::Format_RGB32);
}

}  // namespace iao
