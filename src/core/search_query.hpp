#pragma once

#include "core/asset_index.hpp"
#include "core/types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace iao {

// Search-box query language. Plain text keeps working exactly as before; power users can add filters:
//
//   hero idle            every word must appear in the file name or a tag
//   "big tree"           quoted phrase
//   -shadow              exclude files whose name/tags contain "shadow"
//   #ui  tag:ui          tag contains "ui"
//   ext:png  fmt:jpg,webp  file format(s)
//   w>64  h<=32  width:16  height>=100  dim:32x32
//   size>100kb  size<2mb
//   is:fav  is:alpha  is:opaque  is:square  is:landscape  is:portrait  is:cloud  is:broken
//   color:red  color:#3a7bd5   dominant colour (named hue or hex, tolerant match)
//   in:characters  path:ui/buttons   folder path contains text
//
// Matching is case-insensitive. Unknown "key:value" tokens are treated as plain words.
class SearchQuery {
public:
    enum class Cmp : std::uint8_t { Lt, Le, Gt, Ge, Eq };
    struct NumTerm {
        Cmp op = Cmp::Eq;
        std::uint64_t value = 0;
        bool test(std::uint64_t v) const noexcept;
    };

    static SearchQuery parse(std::string_view utf8);

    bool empty() const noexcept;
    // True when the query reads dimensions/alpha/colour (results refine as background probing completes).
    bool usesDecodedMetadata() const noexcept;
    // `folder_path_cf_utf8` is the case-folded UTF-8 path of the asset's folder (only needed for in:/path:).
    bool matches(const AssetEntry& a, std::string_view folder_path_cf_utf8 = {}) const;
    bool usesFolderPath() const noexcept { return !path_terms_.empty(); }

    // Classifies an RGB colour into one of the names accepted by color:<name>.
    static std::string_view colorName(std::uint32_t rgb) noexcept;

    const std::vector<std::string>& words() const noexcept { return words_; }

private:
    std::vector<std::string> words_;
    std::vector<std::string> excluded_;
    std::vector<std::string> tags_;
    std::vector<std::string> path_terms_;
    std::vector<ImageFormat> formats_;
    std::vector<NumTerm> width_;
    std::vector<NumTerm> height_;
    std::vector<NumTerm> size_;
    std::vector<NumTerm> palette_;  // N7: colors<=16 — distinct opaque colours (255 means "255 or more")
    std::optional<bool> favorite_;
    std::optional<bool> alpha_;
    std::optional<bool> cloud_;
    std::optional<bool> broken_;
    std::optional<bool> model_;  // is:model / is:3d
    int kind_ = 0;               // 1 image (is:2d), 3 audio (is:audio), 4 font (is:font)
    enum class Orientation : std::uint8_t { Any, Square, Landscape, Portrait };
    Orientation orientation_ = Orientation::Any;
    std::optional<std::string> color_name_;
    std::optional<std::uint32_t> color_rgb_;
};

}  // namespace iao
