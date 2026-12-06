#pragma once

#include "core/model_loader.hpp"

#include <QByteArray>
#include <QImage>

#include <string>

namespace iao {

// Blender .blend files, read directly (no Blender needed).
//
// A .blend is a memory dump described by its own "SDNA" schema, so the reader looks fields up by name and copes with
// the mesh layouts Blender has used: MVert/MPoly/MLoop arrays (2.63 to 3.4), named attribute layers in CustomData
// (3.5 to 4.x: "position", ".corner_vert", poly_offset_indices) and AttributeStorage (5.x). Objects are placed with
// their location, rotation, scale and parent; faces get their material's viewport colour. Plain, gzip (Blender
// 2.x / 3.x "Compress") and zstd (Blender 3.0+ "Compress") files are supported, and both the classic header
// ("BLENDER-v404") and the large-file header of Blender 5 ("BLENDER17-01v0500").
//
// Modifiers (subdivision, mirror, booleans …), curves, metaballs and geometry nodes are not evaluated: the preview
// shows the base meshes. When a file has no readable mesh, the thumbnail Blender saved inside it is used instead.
bool loadBlend(const std::wstring& path, ModelInfo* info, ModelGeometry* geometry, std::string* error_out = nullptr);

// The preview image Blender stores in the file when saving ("TEST" block), or a null image.
QImage blendEmbeddedThumbnail(const std::wstring& path);

// gzip (RFC 1952) inflate; empty on failure. Also used for the bundled CLIP vocabulary.
QByteArray gunzipBytes(const QByteArray& gz);

// Exposed for tests: decompress (if needed) and validate the header. Returns the raw .blend bytes or empty.
QByteArray readBlendBytes(const std::wstring& path, std::string* error_out = nullptr);

}  // namespace iao
