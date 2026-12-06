#include "core/asset_tools.hpp"
#include <cstdio>
#include <cctype>
#include <set>
#include <QDateTime>
#include <QCryptographicHash>
#include "core/thumbnail_pipeline.hpp"
#include "platform/windows_platform.hpp"

#include <QFont>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <sstream>

namespace iao {

// ---------------------------------------------------------------- contact sheet
QImage buildContactSheet(const std::vector<ContactSheetItem>& items, const ContactSheetOptions& o) {
    const int n = static_cast<int>(items.size());
    if (n == 0) return {};
    const int cell = std::clamp(o.cell_px, 32, 512);
    const int cols = o.columns > 0 ? o.columns : std::max(1, static_cast<int>(std::ceil(std::sqrt(n * 1.3))));
    const int rows = (n + cols - 1) / cols;
    const int pad = 14, label_h = 22, title_h = o.title.isEmpty() ? 0 : 44;
    const int W = pad + cols * (cell + pad);
    const int H = pad + title_h + rows * (cell + label_h + pad);
    QImage sheet(W, H, QImage::Format_ARGB32_Premultiplied);
    const QColor bg = o.dark_background ? QColor(0x14, 0x14, 0x14) : QColor(0xF4, 0xF3, 0xEF);
    const QColor tile = o.dark_background ? QColor(0x1E, 0x1E, 0x1E) : QColor(0xFF, 0xFF, 0xFF);
    const QColor text = o.dark_background ? QColor(0xED, 0xED, 0xED) : QColor(0x14, 0x14, 0x12);
    sheet.fill(bg);
    QPainter p(&sheet);
    p.setRenderHint(QPainter::SmoothPixmapTransform, !o.nearest_neighbor);
    QFont f;
    f.setPixelSize(12);
    if (!o.title.isEmpty()) {
        QFont tf = f;
        tf.setPixelSize(20);
        tf.setBold(true);
        p.setFont(tf);
        p.setPen(text);
        p.drawText(QRect(pad, pad, W - 2 * pad, title_h - 10), Qt::AlignLeft | Qt::AlignVCenter,
                   QStringLiteral("%1  ·  %2 assets").arg(o.title).arg(n));
    }
    p.setFont(f);
    for (int i = 0; i < n; ++i) {
        const int cx = pad + (i % cols) * (cell + pad);
        const int cy = pad + title_h + (i / cols) * (cell + label_h + pad);
        p.fillRect(QRect(cx, cy, cell, cell), tile);
        ThumbnailRequest req;
        req.path = items[static_cast<std::size_t>(i)].path;
        req.bucket_px = static_cast<std::uint16_t>(std::max(cell, 64));
        if (auto id = platform::queryFileIdentity(req.path)) {
            req.identity = *id;
            req.size_bytes = id->size_bytes;
        }
        const auto item = ThumbnailPipeline::decodeThumbnailSafe(req);
        if (!item.decode_failed && !item.image.isNull()) {
            QSize s = item.image.size();
            // Pixel art: integer upscale where possible so pixels stay square.
            if (o.nearest_neighbor && s.width() < cell && s.height() < cell) {
                const int k = std::max(1, std::min(cell / std::max(1, s.width()), cell / std::max(1, s.height())));
                s *= k;
            } else {
                s.scale(cell, cell, Qt::KeepAspectRatio);
            }
            const QRect target(cx + (cell - s.width()) / 2, cy + (cell - s.height()) / 2, s.width(), s.height());
            p.drawImage(target, item.image);
        } else {
            p.setPen(text);
            p.drawText(QRect(cx, cy, cell, cell), Qt::AlignCenter, QStringLiteral("unreadable"));
        }
        p.setPen(text);
        const QString label = p.fontMetrics().elidedText(items[static_cast<std::size_t>(i)].label, Qt::ElideMiddle, cell);
        p.drawText(QRect(cx, cy + cell + 4, cell, label_h - 4), Qt::AlignHCenter | Qt::AlignTop, label);
    }
    return sheet;
}

// ---------------------------------------------------------------- atlas
namespace {

QRect opaqueBounds(const QImage& img) {
    const QImage a = img.convertToFormat(QImage::Format_ARGB32);
    int x0 = a.width(), y0 = a.height(), x1 = -1, y1 = -1;
    for (int y = 0; y < a.height(); ++y) {
        const auto* line = reinterpret_cast<const QRgb*>(a.constScanLine(y));
        for (int x = 0; x < a.width(); ++x) {
            if (qAlpha(line[x]) != 0) {
                x0 = std::min(x0, x);
                x1 = std::max(x1, x);
                y0 = std::min(y0, y);
                y1 = std::max(y1, y);
            }
        }
    }
    if (x1 < 0) return QRect(0, 0, 1, 1);
    return QRect(x0, y0, x1 - x0 + 1, y1 - y0 + 1);
}

int nextPow2(int v) {
    int p = 1;
    while (p < v) p <<= 1;
    return p;
}

// Shelf packing for a fixed width. Returns the height used or -1 if something doesn't fit.
int shelfPack(std::vector<AtlasRect>& rects, int width, int pad, int ext) {
    int x = pad, y = pad, shelf_h = 0;
    for (auto& r : rects) {
        const int w = r.w + 2 * ext, h = r.h + 2 * ext;
        if (w + 2 * pad > width) return -1;
        if (x + w + pad > width) {
            x = pad;
            y += shelf_h + pad;
            shelf_h = 0;
        }
        r.x = x + ext;
        r.y = y + ext;
        x += w + pad;
        shelf_h = std::max(shelf_h, h);
    }
    return y + shelf_h + pad;
}

}  // namespace

AtlasResult packAtlas(std::vector<AtlasInput> inputs, const AtlasOptions& o) {
    AtlasResult res;
    if (inputs.empty()) {
        res.error = "Select some images to pack.";
        return res;
    }
    const int pad = std::clamp(o.padding, 0, 64), ext = std::clamp(o.extrude, 0, 16);
    std::vector<AtlasRect> rects;
    std::vector<QImage> crops;
    long long area = 0;
    int widest = 0;
    for (auto& in : inputs) {
        if (in.image.isNull()) {
            res.error = "Could not read " + in.name + ".";
            return res;
        }
        QImage img = in.image.convertToFormat(QImage::Format_ARGB32);
        AtlasRect r;
        r.name = in.name;
        r.source_w = img.width();
        r.source_h = img.height();
        QRect b(0, 0, img.width(), img.height());
        if (o.trim) b = opaqueBounds(img);
        r.offset_x = b.x();
        r.offset_y = b.y();
        r.w = b.width();
        r.h = b.height();
        rects.push_back(r);
        crops.push_back(img.copy(b));
        area += static_cast<long long>(r.w + 2 * ext + pad) * (r.h + 2 * ext + pad);
        widest = std::max(widest, r.w + 2 * ext + 2 * pad);
    }
    // Stable, deterministic order: tallest first, then widest, then by name.
    std::vector<std::size_t> order(rects.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        if (rects[a].h != rects[b].h) return rects[a].h > rects[b].h;
        if (rects[a].w != rects[b].w) return rects[a].w > rects[b].w;
        return rects[a].name < rects[b].name;
    });
    std::vector<AtlasRect> sorted;
    std::vector<QImage> sorted_img;
    for (std::size_t i : order) {
        sorted.push_back(rects[i]);
        sorted_img.push_back(crops[i]);
    }
    // Try widths from the square root of the area upwards; pick the smallest resulting area.
    int best_w = -1, best_h = -1;
    long long best_area = -1;
    int start = std::max(widest, static_cast<int>(std::sqrt(static_cast<double>(area))));
    if (o.power_of_two) start = nextPow2(start);
    for (int w = start; w <= o.max_size; w = o.power_of_two ? w * 2 : w + std::max(16, w / 8)) {
        auto trial = sorted;
        int h = shelfPack(trial, w, pad, ext);
        if (h < 0) continue;
        if (o.power_of_two) h = nextPow2(h);
        if (h > o.max_size) continue;
        const long long a = static_cast<long long>(w) * h;
        if (best_area < 0 || a < best_area) {
            best_area = a;
            best_w = w;
            best_h = h;
        }
        if (o.power_of_two && w >= h) break;
    }
    if (best_w < 0) {
        res.error = "The sprites don't fit in " + std::to_string(o.max_size) + " px. Raise the maximum size or split the selection.";
        return res;
    }
    shelfPack(sorted, best_w, pad, ext);
    res.image = QImage(best_w, best_h, QImage::Format_ARGB32);
    res.image.fill(Qt::transparent);
    for (std::size_t i = 0; i < sorted.size(); ++i) {
        const AtlasRect& r = sorted[i];
        const QImage& c = sorted_img[i];
        for (int y = -ext; y < r.h + ext; ++y) {
            const int sy = std::clamp(y, 0, r.h - 1);
            for (int x = -ext; x < r.w + ext; ++x) {
                const int sx = std::clamp(x, 0, r.w - 1);
                res.image.setPixel(r.x + x, r.y + y, c.pixel(sx, sy));
            }
        }
    }
    // Report rects in name order so the JSON is stable and diff-friendly.
    std::sort(sorted.begin(), sorted.end(), [](const AtlasRect& a, const AtlasRect& b) { return a.name < b.name; });
    res.rects = std::move(sorted);
    res.ok = true;
    return res;
}

std::string atlasToJson(const AtlasResult& atlas, const std::string& image_file_name) {
    // Hand-written for key order stability (QJsonObject sorts keys, which is fine, but keep frames in name order).
    std::ostringstream o;
    o << "{\n  \"frames\": {\n";
    for (std::size_t i = 0; i < atlas.rects.size(); ++i) {
        const auto& r = atlas.rects[i];
        const bool trimmed = r.w != r.source_w || r.h != r.source_h;
        QString esc = QString::fromStdString(r.name);
        esc.replace(QLatin1Char('\\'), QStringLiteral("\\\\")).replace(QLatin1Char('"'), QStringLiteral("\\\""));
        o << "    \"" << esc.toStdString() << "\": {\"frame\": {\"x\": " << r.x << ", \"y\": " << r.y << ", \"w\": " << r.w
          << ", \"h\": " << r.h << "}, \"rotated\": false, \"trimmed\": " << (trimmed ? "true" : "false")
          << ", \"spriteSourceSize\": {\"x\": " << r.offset_x << ", \"y\": " << r.offset_y << ", \"w\": " << r.w << ", \"h\": " << r.h
          << "}, \"sourceSize\": {\"w\": " << r.source_w << ", \"h\": " << r.source_h << "}}" << (i + 1 < atlas.rects.size() ? "," : "")
          << "\n";
    }
    o << "  },\n  \"meta\": {\"app\": \"PixelTrunk\", \"image\": \"" << image_file_name << "\", \"format\": \"RGBA8888\", \"size\": {\"w\": "
      << atlas.image.width() << ", \"h\": " << atlas.image.height() << "}, \"scale\": \"1\"}\n}\n";
    return o.str();
}

// ---------------------------------------------------------------- Godot SpriteFrames
int SpriteSheetLayout::columns() const noexcept {
    if (frame_w <= 0) return 0;
    return std::max(0, (image_w - 2 * margin + spacing) / (frame_w + spacing));
}
int SpriteSheetLayout::rows() const noexcept {
    if (frame_h <= 0) return 0;
    return std::max(0, (image_h - 2 * margin + spacing) / (frame_h + spacing));
}

namespace {
bool validateClips(const SpriteSheetLayout& L, const std::vector<SpriteClip>& clips, std::string* err) {
    const int total = L.columns() * L.rows();
    if (total <= 0) {
        if (err) *err = "The frame size doesn't fit the image.";
        return false;
    }
    if (clips.empty()) {
        if (err) *err = "Add at least one clip.";
        return false;
    }
    for (const auto& c : clips) {
        if (c.first_frame < 0 || c.frame_count <= 0 || c.first_frame + c.frame_count > total) {
            if (err) *err = "Clip \"" + c.name + "\" uses frames past the end of the sheet (" + std::to_string(total) + " frames).";
            return false;
        }
    }
    return true;
}

// Deterministic 32-hex id (so re-exporting gives the same sprite ids and diffs stay clean).
std::string hexId(const std::string& seed) {
    const QByteArray h = QCryptographicHash::hash(QByteArray::fromStdString(seed), QCryptographicHash::Md5).toHex();
    return h.toStdString();
}

std::string yamlName(std::string n) {
    for (char& c : n)
        if (c == ':' || c == '#' || c == '\'' || c == '"' || c == '\n') c = '_';
    return n;
}
}  // namespace

std::string unityMetaGuid(const std::string& meta) {
    static const QRegularExpression re(QStringLiteral("(?m)^guid:\\s*([0-9a-fA-F]{32})\\s*$"));
    const auto m = re.match(QString::fromStdString(meta));
    return m.hasMatch() ? m.captured(1).toLower().toStdString() : std::string();
}

std::optional<UnitySheetExport> unitySpriteSheetExport(const std::string& stem, const SpriteSheetLayout& L,
                                                      const std::vector<SpriteClip>& clips, const std::string& existing_meta,
                                                      int ppu, std::string* err) {
    if (!validateClips(L, clips, err)) return std::nullopt;
    UnitySheetExport out;
    out.guid = unityMetaGuid(existing_meta);
    if (out.guid.empty()) out.guid = hexId("pixeltrunk-texture:" + stem + ":" + std::to_string(QDateTime::currentMSecsSinceEpoch()));
    const int cols = L.columns(), rows = L.rows(), total = cols * rows;
    auto fileId = [](int frame) { return 21300000LL + 2LL * frame; };  // Unity's classic sprite file ids
    auto spriteName = [&](int f) { return yamlName(stem) + "_" + std::to_string(f); };

    std::ostringstream m;
    m << "fileFormatVersion: 2\nguid: " << out.guid << "\nTextureImporter:\n";
    m << "  internalIDToNameTable:\n";
    for (int f = 0; f < total; ++f) m << "  - first:\n      213: " << fileId(f) << "\n    second: " << spriteName(f) << "\n";
    m << "  externalObjects: {}\n  serializedVersion: 12\n";
    m << "  mipmaps:\n    mipMapMode: 0\n    enableMipMap: 0\n    sRGBTexture: 1\n";
    m << "  isReadable: 0\n  textureFormat: 1\n  maxTextureSize: 2048\n  textureSettings:\n    serializedVersion: 2\n"
         "    filterMode: 0\n    aniso: 1\n    mipBias: 0\n    wrapU: 1\n    wrapV: 1\n    wrapW: 1\n";
    m << "  nPOTScale: 0\n  lightmap: 0\n  compressionQuality: 50\n  spriteMode: 2\n  spriteExtrude: 1\n  spriteMeshType: 0\n"
         "  alignment: 0\n  spritePivot: {x: 0.5, y: 0.5}\n  spritePixelsToUnits: " << ppu << "\n"
         "  spriteBorder: {x: 0, y: 0, z: 0, w: 0}\n  spriteGenerateFallbackPhysicsShape: 1\n  alphaUsage: 1\n"
         "  alphaIsTransparency: 1\n  textureType: 8\n  textureShape: 1\n";
    m << "  platformSettings:\n  - serializedVersion: 3\n    buildTarget: DefaultTexturePlatform\n    maxTextureSize: 2048\n"
         "    resizeAlgorithm: 0\n    textureFormat: -1\n    textureCompression: 0\n    compressionQuality: 50\n"
         "    crunchedCompression: 0\n    allowsAlphaSplitting: 0\n    overridden: 0\n";
    m << "  spriteSheet:\n    serializedVersion: 2\n    sprites:\n";
    for (int f = 0; f < total; ++f) {
        const int cx = f % cols, cy = f / cols;
        const int x = L.margin + cx * (L.frame_w + L.spacing);
        const int y_top = L.margin + cy * (L.frame_h + L.spacing);
        const int y = L.image_h - y_top - L.frame_h;  // bottom-left origin
        m << "    - serializedVersion: 2\n      name: " << spriteName(f) << "\n      rect:\n        serializedVersion: 2\n"
          << "        x: " << x << "\n        y: " << y << "\n        width: " << L.frame_w << "\n        height: " << L.frame_h << "\n"
          << "      alignment: 0\n      pivot: {x: 0.5, y: 0.5}\n      border: {x: 0, y: 0, z: 0, w: 0}\n      outline: []\n"
          << "      physicsShape: []\n      tessellationDetail: 0\n      bones: []\n      spriteID: " << hexId(out.guid + ":" + std::to_string(f))
          << "\n      internalID: " << fileId(f) << "\n      vertices: []\n      indices: \n      edges: []\n      weights: []\n";
    }
    m << "    outline: []\n    physicsShape: []\n    bones: []\n    spriteID: \n    internalID: 0\n    vertices: []\n    indices: \n"
         "    edges: []\n    weights: []\n    secondaryTextures: []\n    nameFileIdTable:\n";
    for (int f = 0; f < total; ++f) m << "      " << spriteName(f) << ": " << fileId(f) << "\n";
    m << "  spritePackingTag: \n  pSDRemoveMatte: 0\n  userData: \n  assetBundleName: \n  assetBundleVariant: \n";
    out.meta = m.str();

    for (const auto& c : clips) {
        const double fps = c.fps > 0 ? c.fps : 12.0;
        std::ostringstream a;
        auto ref = [&](int f) { return "{fileID: " + std::to_string(fileId(f)) + ", guid: " + out.guid + ", type: 3}"; };
        a << "%YAML 1.1\n%TAG !u! tag:unity3d.com,2011:\n--- !u!74 &7400000\nAnimationClip:\n  m_ObjectHideFlags: 0\n"
             "  m_CorrespondingSourceObject: {fileID: 0}\n  m_PrefabInstance: {fileID: 0}\n  m_PrefabAsset: {fileID: 0}\n";
        a << "  m_Name: " << yamlName(c.name) << "\n  serializedVersion: 7\n  m_Legacy: 0\n  m_Compressed: 0\n  m_UseHighQualityCurve: 1\n"
             "  m_RotationCurves: []\n  m_CompressedRotationCurves: []\n  m_EulerCurves: []\n  m_PositionCurves: []\n"
             "  m_ScaleCurves: []\n  m_FloatCurves: []\n  m_PPtrCurves:\n  - curve:\n";
        for (int k = 0; k < c.frame_count; ++k) {
            char t[32];
            std::snprintf(t, sizeof(t), "%.6g", k / fps);
            a << "    - time: " << t << "\n      value: " << ref(c.first_frame + k) << "\n";
        }
        // Hold the last frame for its full duration (Unity samples the last key at the clip's end).
        {
            char t[32];
            std::snprintf(t, sizeof(t), "%.6g", c.frame_count / fps);
            a << "    - time: " << t << "\n      value: " << ref(c.first_frame + c.frame_count - 1) << "\n";
        }
        a << "    attribute: m_Sprite\n    path: \n    classID: 212\n    script: {fileID: 0}\n";
        a << "  m_SampleRate: " << fps << "\n  m_WrapMode: 0\n";
        a << "  m_Bounds:\n    m_Center: {x: 0, y: 0, z: 0}\n    m_Extent: {x: 0, y: 0, z: 0}\n";
        a << "  m_ClipBindingConstant:\n    genericBindings:\n    - serializedVersion: 2\n      path: 0\n      attribute: 0\n"
             "      script: {fileID: 0}\n      typeID: 212\n      customType: 23\n      isPPtrCurve: 1\n      isIntCurve: 0\n"
             "      isSerializeReferenceCurve: 0\n    pptrCurveMapping:\n";
        for (int k = 0; k < c.frame_count; ++k) a << "    - " << ref(c.first_frame + k) << "\n";
        a << "    - " << ref(c.first_frame + c.frame_count - 1) << "\n";
        char stop[32];
        std::snprintf(stop, sizeof(stop), "%.6g", c.frame_count / fps);
        a << "  m_AnimationClipSettings:\n    serializedVersion: 2\n    m_AdditiveReferencePoseClip: {fileID: 0}\n"
             "    m_AdditiveReferencePoseTime: 0\n    m_StartTime: 0\n    m_StopTime: " << stop << "\n    m_OrientationOffsetY: 0\n"
             "    m_Level: 0\n    m_CycleOffset: 0\n    m_HasAdditiveReferencePose: 0\n    m_LoopTime: " << (c.loop ? 1 : 0) << "\n"
             "    m_LoopBlend: 0\n    m_LoopBlendOrientation: 0\n    m_LoopBlendPositionY: 0\n    m_LoopBlendPositionXZ: 0\n"
             "    m_KeepOriginalOrientation: 0\n    m_KeepOriginalPositionY: 1\n    m_KeepOriginalPositionXZ: 0\n    m_HeightFromFeet: 0\n"
             "    m_Mirror: 0\n";
        a << "  m_EditorCurves: []\n  m_EulerEditorCurves: []\n  m_HasGenericRootTransform: 0\n  m_HasMotionFloatCurves: 0\n  m_Events: []\n";
        std::string file = c.name.empty() ? std::string("clip") : c.name;
        for (char& ch : file)
            if (std::string_view("<>:\"/\\|?*").find(ch) != std::string_view::npos) ch = '_';
        out.clips.emplace_back(file + ".anim", a.str());
    }
    return out;
}

std::string paper2dSpriteSheetJson(const std::string& image, const SpriteSheetLayout& L, const std::vector<SpriteClip>& clips, std::string* err) {
    if (!validateClips(L, clips, err)) return {};
    const int cols = L.columns();
    QJsonObject frames;
    std::set<int> done;
    auto add = [&](int f, const std::string& name) {
        const int cx = f % cols, cy = f / cols;
        const int x = L.margin + cx * (L.frame_w + L.spacing), y = L.margin + cy * (L.frame_h + L.spacing);
        QJsonObject fr{{QStringLiteral("x"), x}, {QStringLiteral("y"), y}, {QStringLiteral("w"), L.frame_w}, {QStringLiteral("h"), L.frame_h}};
        QJsonObject src{{QStringLiteral("x"), 0}, {QStringLiteral("y"), 0}, {QStringLiteral("w"), L.frame_w}, {QStringLiteral("h"), L.frame_h}};
        frames.insert(QString::fromStdString(name),
                      QJsonObject{{QStringLiteral("frame"), fr},
                                  {QStringLiteral("rotated"), false},
                                  {QStringLiteral("trimmed"), false},
                                  {QStringLiteral("spriteSourceSize"), src},
                                  {QStringLiteral("sourceSize"), QJsonObject{{QStringLiteral("w"), L.frame_w}, {QStringLiteral("h"), L.frame_h}}},
                                  {QStringLiteral("pivot"), QJsonObject{{QStringLiteral("x"), 0.5}, {QStringLiteral("y"), 0.5}}}});
    };
    for (const auto& c : clips) {
        for (int k = 0; k < c.frame_count; ++k) {
            const int f = c.first_frame + k;
            if (!done.insert(f).second) continue;
            char nn[16];
            std::snprintf(nn, sizeof(nn), "%02d", k);
            add(f, (c.name.empty() ? std::string("frame") : c.name) + "_" + nn);
        }
    }
    const QJsonObject meta{{QStringLiteral("app"), QStringLiteral("PixelTrunk")},
                           {QStringLiteral("version"), QStringLiteral("1.0")},
                           {QStringLiteral("target"), QStringLiteral("paper2d")},
                           {QStringLiteral("image"), QString::fromStdString(image)},
                           {QStringLiteral("format"), QStringLiteral("RGBA8888")},
                           {QStringLiteral("size"), QJsonObject{{QStringLiteral("w"), L.image_w}, {QStringLiteral("h"), L.image_h}}},
                           {QStringLiteral("scale"), QStringLiteral("1")}};
    return QJsonDocument(QJsonObject{{QStringLiteral("frames"), frames}, {QStringLiteral("meta"), meta}}).toJson(QJsonDocument::Indented).toStdString();
}

std::string godotSpriteFramesTres(const std::string& tex, const SpriteSheetLayout& L, const std::vector<SpriteClip>& clips,
                                  std::string* err) {
    const int cols = L.columns(), rows = L.rows();
    const int total = cols * rows;
    if (total <= 0) {
        if (err) *err = "The frame size doesn't fit the image.";
        return {};
    }
    std::vector<int> used;
    for (const auto& c : clips) {
        if (c.first_frame < 0 || c.frame_count <= 0 || c.first_frame + c.frame_count > total) {
            if (err) *err = "Clip \"" + c.name + "\" uses frames past the end of the sheet (" + std::to_string(total) + " frames).";
            return {};
        }
        for (int f = c.first_frame; f < c.first_frame + c.frame_count; ++f) {
            if (std::find(used.begin(), used.end(), f) == used.end()) used.push_back(f);
        }
    }
    std::sort(used.begin(), used.end());
    std::ostringstream o;
    o << "[gd_resource type=\"SpriteFrames\" load_steps=" << (2 + used.size()) << " format=3]\n\n";
    o << "[ext_resource type=\"Texture2D\" path=\"" << tex << "\" id=\"1_sheet\"]\n\n";
    for (int f : used) {
        const int cx = f % cols, cy = f / cols;
        o << "[sub_resource type=\"AtlasTexture\" id=\"AtlasTexture_f" << f << "\"]\n";
        o << "atlas = ExtResource(\"1_sheet\")\n";
        o << "region = Rect2(" << (L.margin + cx * (L.frame_w + L.spacing)) << ", " << (L.margin + cy * (L.frame_h + L.spacing)) << ", "
          << L.frame_w << ", " << L.frame_h << ")\n\n";
    }
    o << "[resource]\nanimations = [";
    for (std::size_t ci = 0; ci < clips.size(); ++ci) {
        const auto& c = clips[ci];
        o << (ci ? ", " : "") << "{\n\"frames\": [";
        for (int f = c.first_frame; f < c.first_frame + c.frame_count; ++f) {
            o << (f > c.first_frame ? ", " : "") << "{\n\"duration\": 1.0,\n\"texture\": SubResource(\"AtlasTexture_f" << f << "\")\n}";
        }
        char fps[32];
        std::snprintf(fps, sizeof(fps), "%.1f", c.fps);
        o << "],\n\"loop\": " << (c.loop ? "true" : "false") << ",\n\"name\": &\"" << c.name << "\",\n\"speed\": " << fps << "\n}";
    }
    o << "]\n";
    return o.str();
}

// ---------------------------------------------------------------- nine-slice
QImage renderNineSlice(const QImage& src, const NineSlice& m, int w, int h, bool tile_center) {
    QImage out(std::max(1, w), std::max(1, h), QImage::Format_ARGB32_Premultiplied);
    out.fill(Qt::transparent);
    if (src.isNull()) return out;
    const int sw = src.width(), sh = src.height();
    const int l = std::clamp(m.left, 0, sw), r = std::clamp(m.right, 0, sw - l), t = std::clamp(m.top, 0, sh), b = std::clamp(m.bottom, 0, sh - t);
    const int dl = std::min(l, w / 2), dr = std::min(r, w - dl), dt = std::min(t, h / 2), db = std::min(b, h - dt);
    const int xs[4] = {0, l, sw - r, sw}, ys[4] = {0, t, sh - b, sh};
    const int xd[4] = {0, dl, w - dr, w}, yd[4] = {0, dt, h - db, h};
    QPainter p(&out);
    p.setRenderHint(QPainter::SmoothPixmapTransform, false);
    for (int iy = 0; iy < 3; ++iy) {
        for (int ix = 0; ix < 3; ++ix) {
            const QRect s(xs[ix], ys[iy], xs[ix + 1] - xs[ix], ys[iy + 1] - ys[iy]);
            const QRect d(xd[ix], yd[iy], xd[ix + 1] - xd[ix], yd[iy + 1] - yd[iy]);
            if (s.width() <= 0 || s.height() <= 0 || d.width() <= 0 || d.height() <= 0) continue;
            if (tile_center && ix == 1 && iy == 1) {
                p.save();
                p.setClipRect(d);
                for (int y = d.top(); y <= d.bottom(); y += s.height())
                    for (int x = d.left(); x <= d.right(); x += s.width()) p.drawImage(QPoint(x, y), src, s);
                p.restore();
            } else {
                p.drawImage(d, src, s);
            }
        }
    }
    return out;
}

std::string godotNinePatchSnippet(const std::string& tex, const NineSlice& m) {
    std::ostringstream o;
    o << "# NinePatchRect (Godot 4)\ntexture = preload(\"" << tex << "\")\n"
      << "patch_margin_left = " << m.left << "\npatch_margin_top = " << m.top << "\npatch_margin_right = " << m.right
      << "\npatch_margin_bottom = " << m.bottom << "\n";
    return o.str();
}

// ---------------------------------------------------------------- validation
std::vector<ValidationIssue> validateAssets(const std::vector<const AssetEntry*>& assets, const ValidationRule& rule) {
    std::vector<ValidationIssue> out;
    const QRegularExpression re(QString::fromStdString(rule.name_regex));
    auto isPow2 = [](std::uint32_t v) { return v > 0 && (v & (v - 1)) == 0; };
    for (const AssetEntry* a : assets) {
        if (!a) continue;
        auto add = [&](const std::string& p) { out.push_back({a->path, p}); };
        const std::string fmt = imageFormatLabel(a->fmt.load());
        const std::uint32_t w = a->width.load(), h = a->height.load();
        if (!rule.formats.empty() && std::find(rule.formats.begin(), rule.formats.end(), fmt) == rule.formats.end()) {
            std::string list;
            for (const auto& f : rule.formats) list += (list.empty() ? "" : "/") + f;
            add("is " + fmt + ", must be " + list);
        }
        if (a->decode_failed) add("can't be read");
        if (rule.exact_w && w != static_cast<std::uint32_t>(rule.exact_w)) add("width is " + std::to_string(w) + " px, must be " + std::to_string(rule.exact_w));
        if (rule.exact_h && h != static_cast<std::uint32_t>(rule.exact_h)) add("height is " + std::to_string(h) + " px, must be " + std::to_string(rule.exact_h));
        if (rule.max_w && w > static_cast<std::uint32_t>(rule.max_w)) add("wider than " + std::to_string(rule.max_w) + " px (" + std::to_string(w) + ")");
        if (rule.max_h && h > static_cast<std::uint32_t>(rule.max_h)) add("taller than " + std::to_string(rule.max_h) + " px (" + std::to_string(h) + ")");
        if (rule.require_alpha && !a->has_alpha.load()) add("has no transparency");
        if (rule.power_of_two && (!isPow2(w) || !isPow2(h))) add("size " + std::to_string(w) + "×" + std::to_string(h) + " is not a power of two");
        if (rule.max_bytes && a->size_bytes > rule.max_bytes) add("file is " + formatByteSize(a->size_bytes) + ", limit " + formatByteSize(rule.max_bytes));
        if (!rule.name_regex.empty() && re.isValid() && !re.match(QString::fromStdString(a->name_utf8)).hasMatch()) {
            add("name doesn't match " + rule.name_regex);
        }
    }
    return out;
}

std::string validationRuleToJson(const std::vector<ValidationRule>& rules) {
    QJsonArray arr;
    for (const auto& r : rules) {
        QJsonObject o;
        o.insert(QStringLiteral("name"), QString::fromStdString(r.name));
        QJsonArray f;
        for (const auto& x : r.formats) f.append(QString::fromStdString(x));
        o.insert(QStringLiteral("formats"), f);
        o.insert(QStringLiteral("exact_w"), r.exact_w);
        o.insert(QStringLiteral("exact_h"), r.exact_h);
        o.insert(QStringLiteral("max_w"), r.max_w);
        o.insert(QStringLiteral("max_h"), r.max_h);
        o.insert(QStringLiteral("require_alpha"), r.require_alpha);
        o.insert(QStringLiteral("power_of_two"), r.power_of_two);
        o.insert(QStringLiteral("max_bytes"), static_cast<qint64>(r.max_bytes));
        o.insert(QStringLiteral("name_regex"), QString::fromStdString(r.name_regex));
        arr.append(o);
    }
    return QJsonDocument(arr).toJson(QJsonDocument::Indented).toStdString();
}

std::vector<ValidationRule> validationRulesFromJson(const std::string& json) {
    std::vector<ValidationRule> out;
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(json));
    for (const QJsonValue& v : doc.array()) {
        const QJsonObject o = v.toObject();
        ValidationRule r;
        r.name = o.value(QStringLiteral("name")).toString().toStdString();
        for (const QJsonValue& f : o.value(QStringLiteral("formats")).toArray()) r.formats.push_back(f.toString().toStdString());
        r.exact_w = o.value(QStringLiteral("exact_w")).toInt();
        r.exact_h = o.value(QStringLiteral("exact_h")).toInt();
        r.max_w = o.value(QStringLiteral("max_w")).toInt();
        r.max_h = o.value(QStringLiteral("max_h")).toInt();
        r.require_alpha = o.value(QStringLiteral("require_alpha")).toBool();
        r.power_of_two = o.value(QStringLiteral("power_of_two")).toBool();
        r.max_bytes = static_cast<std::uint64_t>(o.value(QStringLiteral("max_bytes")).toInteger());
        r.name_regex = o.value(QStringLiteral("name_regex")).toString().toStdString();
        out.push_back(std::move(r));
    }
    return out;
}

}  // namespace iao
