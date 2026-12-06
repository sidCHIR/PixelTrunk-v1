#pragma once

#include <QByteArray>
#include <QImage>

#include <string>
#include <vector>

namespace iao {

// Game-development image formats Qt doesn't read on its own. All decoders are bounds-checked and refuse
// images over 16384 px or files over the caller's size limit; they never throw.

// Photoshop: the flattened "composite" image stored for compatibility (8/16-bit RGB, RGBA, grayscale; raw or RLE).
QImage decodePsd(const QByteArray& data, std::string* error_out = nullptr);

// Aseprite: every frame composited from its visible layers (RGBA, grayscale and indexed). `durations_ms` per frame.
std::vector<QImage> decodeAseprite(const QByteArray& data, std::vector<int>* durations_ms = nullptr, std::string* error_out = nullptr);

// DirectDraw Surface: BC1/DXT1, BC2/DXT3, BC3/DXT5 (classic and DX10 headers) and uncompressed 24/32-bit. First mip only.
QImage decodeDds(const QByteArray& data, std::string* error_out = nullptr);

// Quite OK Image format.
QImage decodeQoi(const QByteArray& data, std::string* error_out = nullptr);

}  // namespace iao
