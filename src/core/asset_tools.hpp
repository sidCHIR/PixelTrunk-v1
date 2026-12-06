#pragma once

#include "core/asset_index.hpp"

#include <QImage>
#include <QString>

#include <optional>
#include <string>
#include <vector>

namespace iao {

// ---------------------------------------------------------------- B11 contact sheets
struct ContactSheetItem {
    std::wstring path;
    QString label;
};

struct ContactSheetOptions {
    int cell_px = 128;        // thumbnail box
    int columns = 0;          // 0 = automatic (roughly square sheet)
    QString title;            // printed at the top
    bool dark_background = true;
    bool nearest_neighbor = true;  // keep pixel art crisp
};

// Renders a labelled overview PNG of the given files at a consistent scale (models are rendered too).
QImage buildContactSheet(const std::vector<ContactSheetItem>& items, const ContactSheetOptions& opts);

// ---------------------------------------------------------------- H5 atlas builder
struct AtlasInput {
    std::string name;  // key in the JSON (usually the file name without extension)
    QImage image;
};

struct AtlasOptions {
    int padding = 2;          // empty pixels between sprites
    int extrude = 1;          // repeat edge pixels outward (stops bleeding with filtering)
    int max_size = 4096;
    bool power_of_two = true;
    bool trim = false;        // crop fully transparent borders
};

struct AtlasRect {
    std::string name;
    int x = 0, y = 0, w = 0, h = 0;          // placed (trimmed) sprite inside the atlas
    int source_w = 0, source_h = 0;          // original size
    int offset_x = 0, offset_y = 0;          // where the trimmed rect sits inside the original
};

struct AtlasResult {
    bool ok = false;
    std::string error;
    QImage image;
    std::vector<AtlasRect> rects;
};

// Deterministic: the same inputs always produce byte-identical output (stable sort, no timestamps).
AtlasResult packAtlas(std::vector<AtlasInput> inputs, const AtlasOptions& opts);

// JSON in the widely supported "hash" layout (TexturePacker / Phaser / LibGDX importers read it).
std::string atlasToJson(const AtlasResult& atlas, const std::string& image_file_name);

// ---------------------------------------------------------------- H2 Godot SpriteFrames
struct SpriteClip {
    std::string name = "default";
    int first_frame = 0;   // index in reading order
    int frame_count = 1;
    double fps = 8.0;
    bool loop = true;
};

struct SpriteSheetLayout {
    int image_w = 0, image_h = 0;
    int frame_w = 0, frame_h = 0;
    int spacing = 0, margin = 0;
    int columns() const noexcept;
    int rows() const noexcept;
};

// Godot 4 SpriteFrames resource (.tres) built from a sheet: one AtlasTexture per frame, one animation per clip.
std::string godotSpriteFramesTres(const std::string& texture_res_path, const SpriteSheetLayout& layout,
                                  const std::vector<SpriteClip>& clips, std::string* error_out = nullptr);

// ---------------------------------------------------------------- Unity: sliced sprite sheet + AnimationClips
// Unity needs two things to play a sheet: the texture's .meta must slice it into sprites (Sprite Mode: Multiple),
// and each AnimationClip (.anim) points at those sprites by the texture's GUID and the sprite's file id.
struct UnitySheetExport {
    std::string guid;                                       // texture GUID (kept from an existing .meta)
    std::string meta;                                       // full <texture>.meta text
    std::vector<std::pair<std::string, std::string>> clips;  // (file name "walk.anim", YAML text)
};
// `existing_meta` may be empty; when it holds a GUID that GUID is kept, so references from scenes stay valid.
// Unity's sprite rects start at the bottom-left, so rows are flipped. Pixel-art friendly: point filter, no compression.
std::optional<UnitySheetExport> unitySpriteSheetExport(const std::string& texture_stem, const SpriteSheetLayout& layout,
                                                      const std::vector<SpriteClip>& clips, const std::string& existing_meta,
                                                      int pixels_per_unit, std::string* error_out = nullptr);
// GUID inside a Unity .meta ("" if none).
std::string unityMetaGuid(const std::string& meta_text);

// ---------------------------------------------------------------- Unreal: Paper2D sprite sheet
// A .paper2dsprites file (TexturePacker "hash" JSON that Unreal's Paper2D importer reads). Importing it in the
// Content Browser creates one Sprite per frame, named <clip>_<nn>, ready for "Create Flipbook".
std::string paper2dSpriteSheetJson(const std::string& image_file_name, const SpriteSheetLayout& layout,
                                   const std::vector<SpriteClip>& clips, std::string* error_out = nullptr);

// ---------------------------------------------------------------- H14 nine-slice
struct NineSlice {
    int left = 0, top = 0, right = 0, bottom = 0;
};

// Draws `src` stretched to w×h keeping the corners intact (nearest-neighbour for pixel art).
QImage renderNineSlice(const QImage& src, const NineSlice& m, int w, int h, bool tile_center = false);
// Godot NinePatchRect property snippet for the margins.
std::string godotNinePatchSnippet(const std::string& texture_res_path, const NineSlice& m);

// ---------------------------------------------------------------- N15 validation presets
struct ValidationRule {
    std::string name = "New rule";
    std::vector<std::string> formats;  // e.g. {"PNG"}; empty = any
    int exact_w = 0, exact_h = 0;       // 0 = any
    int max_w = 0, max_h = 0;           // 0 = no limit
    bool require_alpha = false;
    bool power_of_two = false;
    std::uint64_t max_bytes = 0;        // 0 = no limit
    std::string name_regex;             // empty = any
};

struct ValidationIssue {
    std::wstring path;
    std::string problem;  // human readable, one per broken rule
};

std::vector<ValidationIssue> validateAssets(const std::vector<const AssetEntry*>& assets, const ValidationRule& rule);
std::string validationRuleToJson(const std::vector<ValidationRule>& rules);
std::vector<ValidationRule> validationRulesFromJson(const std::string& json);

}  // namespace iao
