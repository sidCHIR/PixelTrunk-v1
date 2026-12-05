#pragma once

#include "core/model_loader.hpp"

#include <QImage>

namespace iao {

struct ModelRenderOptions {
    int size_px = 256;          // square output
    float yaw_deg = -35.0f;     // turntable angle
    float pitch_deg = 22.0f;    // looking down at the model
    bool wireframe = false;     // draw triangle edges on top of the shading
    int supersample = 2;        // anti-aliasing factor
};

// Small dependency-free software rasteriser: flat-shaded, depth-tested, transparent background.
// Fast enough for thumbnails (≈5–30 ms for 100k triangles at 256 px) and the Inspector turntable.
QImage renderModel(const ModelGeometry& geometry, const ModelRenderOptions& opts);

// Convenience: load + render in one call (used by the thumbnail pipeline).
QImage renderModelThumbnail(const std::wstring& path, int size_px, std::string* error_out = nullptr);

}  // namespace iao
