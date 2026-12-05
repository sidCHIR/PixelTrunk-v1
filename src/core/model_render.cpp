#include "core/model_render.hpp"

#include <QPainter>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace iao {

QImage renderModel(const ModelGeometry& g, const ModelRenderOptions& o) {
    const int ss = std::clamp(o.supersample, 1, 4);
    const int W = std::clamp(o.size_px, 16, 2048) * ss;
    QImage img(W, W, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    const std::size_t nv = g.positions.size() / 3;
    if (nv == 0 || g.indices.size() < 3) return o.supersample > 1 ? img.scaled(W / ss, W / ss) : img;

    // 1. Centre and fit: bounding sphere around the bbox centre.
    float mn[3] = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
    float mx[3] = {-mn[0], -mn[1], -mn[2]};
    for (std::size_t i = 0; i < nv; ++i)
        for (int k = 0; k < 3; ++k) {
            mn[k] = std::min(mn[k], g.positions[i * 3 + static_cast<std::size_t>(k)]);
            mx[k] = std::max(mx[k], g.positions[i * 3 + static_cast<std::size_t>(k)]);
        }
    const float c[3] = {(mn[0] + mx[0]) * 0.5f, (mn[1] + mx[1]) * 0.5f, (mn[2] + mx[2]) * 0.5f};
    float radius = 0.0f;
    for (std::size_t i = 0; i < nv; ++i) {
        const float dx = g.positions[i * 3] - c[0], dy = g.positions[i * 3 + 1] - c[1], dz = g.positions[i * 3 + 2] - c[2];
        radius = std::max(radius, dx * dx + dy * dy + dz * dz);
    }
    radius = std::sqrt(radius);
    if (!(radius > 0.0f) || !std::isfinite(radius)) radius = 1.0f;

    // 2. View rotation (yaw around Y, then pitch around X), orthographic projection.
    const float yaw = o.yaw_deg * 3.14159265f / 180.0f, pitch = o.pitch_deg * 3.14159265f / 180.0f;
    const float cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
    const float scale = (W * 0.5f * 0.88f) / radius;
    std::vector<float> sx(nv), sy2(nv), sz(nv);
    for (std::size_t i = 0; i < nv; ++i) {
        const float x = g.positions[i * 3] - c[0], y = g.positions[i * 3 + 1] - c[1], z = g.positions[i * 3 + 2] - c[2];
        const float x1 = cy * x + sy * z, z1 = -sy * x + cy * z;
        const float y2 = cp * y - sp * z1, z2 = sp * y + cp * z1;
        sx[i] = W * 0.5f + x1 * scale;
        sy2[i] = W * 0.5f - y2 * scale;
        sz[i] = z2;  // larger = closer to the camera
    }

    // 3. Rasterise with a depth buffer. Light from the upper left, two-sided lambert + ambient.
    std::vector<float> depth(static_cast<std::size_t>(W) * W, -std::numeric_limits<float>::max());
    const float L[3] = {-0.45f, 0.75f, 0.48f};
    const float Ln = std::sqrt(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]);
    auto* bits = reinterpret_cast<QRgb*>(img.bits());
    const int stride = static_cast<int>(img.bytesPerLine() / 4);
    const std::size_t nt = g.indices.size() / 3;
    for (std::size_t t = 0; t < nt; ++t) {
        const std::uint32_t a = g.indices[t * 3], b = g.indices[t * 3 + 1], d = g.indices[t * 3 + 2];
        if (a >= nv || b >= nv || d >= nv) continue;
        const float ax = sx[a], ay = sy2[a], az = sz[a];
        const float bx = sx[b], by = sy2[b], bz = sz[b];
        const float dx = sx[d], dy = sy2[d], dz = sz[d];
        const float area = (bx - ax) * (dy - ay) - (by - ay) * (dx - ax);
        if (std::fabs(area) < 1e-6f) continue;
        // Normal in view space from the projected triangle (screen y points down, so flip).
        const float ux = bx - ax, uy = -(by - ay), uz = bz - az;
        const float vx = dx - ax, vy = -(dy - ay), vz = dz - az;
        float nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
        const float nl = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (nl > 0) { nx /= nl; ny /= nl; nz /= nl; }
        if (nz < 0) { nx = -nx; ny = -ny; nz = -nz; }
        const float lambert = std::max(0.0f, (nx * L[0] + ny * L[1] + nz * L[2]) / Ln);
        const float shade = 0.38f + 0.62f * lambert;
        const std::uint32_t rgb = t < g.tri_rgb.size() ? g.tri_rgb[t] : 0xC9C2B8u;
        const int r = std::min(255, static_cast<int>(((rgb >> 16) & 0xFF) * shade));
        const int gg = std::min(255, static_cast<int>(((rgb >> 8) & 0xFF) * shade));
        const int bb = std::min(255, static_cast<int>((rgb & 0xFF) * shade));
        const QRgb px = qRgba(r, gg, bb, 255);

        const int x0 = std::max(0, static_cast<int>(std::floor(std::min({ax, bx, dx}))));
        const int x1 = std::min(W - 1, static_cast<int>(std::ceil(std::max({ax, bx, dx}))));
        const int y0 = std::max(0, static_cast<int>(std::floor(std::min({ay, by, dy}))));
        const int y1 = std::min(W - 1, static_cast<int>(std::ceil(std::max({ay, by, dy}))));
        if (x0 > x1 || y0 > y1) continue;
        const float inv = 1.0f / area;
        for (int y = y0; y <= y1; ++y) {
            const float py = y + 0.5f;
            for (int x = x0; x <= x1; ++x) {
                const float px_ = x + 0.5f;
                const float w0 = ((bx - px_) * (dy - py) - (by - py) * (dx - px_)) * inv;
                const float w1 = ((dx - px_) * (ay - py) - (dy - py) * (ax - px_)) * inv;
                const float w2 = 1.0f - w0 - w1;
                if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                const float z = w0 * az + w1 * bz + w2 * dz;
                float& zb = depth[static_cast<std::size_t>(y) * W + x];
                if (z <= zb) continue;
                zb = z;
                bits[y * stride + x] = px;
            }
        }
    }

    if (o.wireframe) {
        QPainter p(&img);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(QColor(16, 16, 16, 110), 0.8 * ss));
        const std::size_t step = std::max<std::size_t>(1, nt / 20000);  // keep busy meshes readable
        for (std::size_t t = 0; t < nt; t += step) {
            const std::uint32_t a = g.indices[t * 3], b = g.indices[t * 3 + 1], d = g.indices[t * 3 + 2];
            if (a >= nv || b >= nv || d >= nv) continue;
            const QPointF pa(sx[a], sy2[a]), pb(sx[b], sy2[b]), pd(sx[d], sy2[d]);
            p.drawLine(pa, pb);
            p.drawLine(pb, pd);
            p.drawLine(pd, pa);
        }
    }
    if (ss > 1) return img.scaled(W / ss, W / ss, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    return img;
}

QImage renderUvLayout(const ModelGeometry& g, int size_px, QColor line) {
    if (g.tri_uv.empty()) return {};
    const int S = std::clamp(size_px, 64, 2048);
    QImage img(S, S, QImage::Format_ARGB32_Premultiplied);
    img.fill(QColor(0x14, 0x14, 0x14));
    QPainter p(&img);
    p.setPen(QColor(255, 255, 255, 40));
    for (int i = 0; i <= 8; ++i) {
        p.drawLine(i * S / 8, 0, i * S / 8, S);
        p.drawLine(0, i * S / 8, S, i * S / 8);
    }
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(line, 1.0));
    auto pt = [&](std::size_t i) {
        // wrap repeating UVs into the square so tiling textures still show their layout
        float u = g.tri_uv[i], v = g.tri_uv[i + 1];
        u -= std::floor(u);
        v -= std::floor(v);
        return QPointF(u * S, v * S);
    };
    for (std::size_t i = 0; i + 5 < g.tri_uv.size(); i += 6) {
        const QPointF a = pt(i), b = pt(i + 2), c = pt(i + 4);
        p.drawLine(a, b);
        p.drawLine(b, c);
        p.drawLine(c, a);
    }
    return img;
}

QImage renderModelThumbnail(const std::wstring& path, int size_px, std::string* error_out) {
    ModelGeometry g;
    if (!loadModel(path, nullptr, &g, error_out, 150000)) return {};
    if (g.indices.empty()) {
        if (error_out) *error_out = "The model has no triangles to draw.";
        return {};
    }
    ModelRenderOptions o;
    o.size_px = size_px;
    return renderModel(g, o);
}

}  // namespace iao
