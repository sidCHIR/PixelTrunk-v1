#pragma once

#include <QByteArray>
#include <QImage>

#include <string>

namespace iao {

// Self-contained, bounds-checked Truevision TGA decoder.
//
// Qt's optional TGA plugin only reads uncompressed true-colour files that carry the TGA 2.0 footer, which
// rejects most real game textures (RLE-compressed, colour-mapped, greyscale, or footer-less TGA 1.0 files).
// This decoder supports all six standard image types (1, 2, 3 and their RLE variants 9, 10, 11), 8/15/16/24/32
// bits per pixel, 15/16/24/32-bit colour maps, both origins and attribute-bit alpha. Every read is bounds
// checked; dimensions are capped by `max_side`; malformed input yields a null image with `error` set.
QImage decodeTga(const QByteArray& data, int max_side, std::string* error = nullptr);

}  // namespace iao
