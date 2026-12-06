#include "core/search_query.hpp"
#include "platform/windows_platform.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>

namespace iao {

namespace {

std::vector<std::string> tokenize(std::string_view s) {
    std::vector<std::string> out;
    std::string cur;
    bool in_quotes = false;
    for (char c : s) {
        if (c == '"') {
            in_quotes = !in_quotes;
            continue;
        }
        if (!in_quotes && (c == ' ' || c == '\t' || c == '\n' || c == '\r')) {
            if (!cur.empty()) out.push_back(std::move(cur));
            cur.clear();
            continue;
        }
        cur.push_back(c);
    }
    if (!cur.empty()) out.push_back(std::move(cur));
    return out;
}

std::optional<std::uint64_t> parseSize(std::string_view v) {
    std::size_t i = 0;
    while (i < v.size() && (std::isdigit(static_cast<unsigned char>(v[i])) || v[i] == '.')) ++i;
    if (i == 0) return std::nullopt;
    const double num = std::strtod(std::string(v.substr(0, i)).c_str(), nullptr);
    std::string unit(v.substr(i));
    std::uint64_t mul = 1;
    if (unit.empty() || unit == "b") mul = 1;
    else if (unit == "k" || unit == "kb") mul = 1024ULL;
    else if (unit == "m" || unit == "mb") mul = 1024ULL * 1024ULL;
    else if (unit == "g" || unit == "gb") mul = 1024ULL * 1024ULL * 1024ULL;
    else return std::nullopt;
    if (num < 0 || num > 1e15) return std::nullopt;
    return static_cast<std::uint64_t>(num * static_cast<double>(mul));
}

std::optional<std::uint64_t> parseUint(std::string_view v) {
    if (v.empty() || v.size() > 12) return std::nullopt;
    std::uint64_t r = 0;
    for (char c : v) {
        if (c < '0' || c > '9') return std::nullopt;
        r = r * 10 + static_cast<std::uint64_t>(c - '0');
    }
    return r;
}

// Splits "w>=64" / "width:64" into key, comparator, value.
bool splitComparison(std::string_view tok, std::string& key, SearchQuery::Cmp& op, std::string& value) {
    const std::size_t pos = tok.find_first_of("<>:=");
    if (pos == std::string_view::npos || pos == 0) return false;
    key = std::string(tok.substr(0, pos));
    std::string_view rest = tok.substr(pos);
    if (rest.starts_with(">=")) { op = SearchQuery::Cmp::Ge; rest.remove_prefix(2); }
    else if (rest.starts_with("<=")) { op = SearchQuery::Cmp::Le; rest.remove_prefix(2); }
    else if (rest.starts_with(">")) { op = SearchQuery::Cmp::Gt; rest.remove_prefix(1); }
    else if (rest.starts_with("<")) { op = SearchQuery::Cmp::Lt; rest.remove_prefix(1); }
    else { op = SearchQuery::Cmp::Eq; rest.remove_prefix(1); }
    // allow "w:>=64"
    if (op == SearchQuery::Cmp::Eq) {
        if (rest.starts_with(">=")) { op = SearchQuery::Cmp::Ge; rest.remove_prefix(2); }
        else if (rest.starts_with("<=")) { op = SearchQuery::Cmp::Le; rest.remove_prefix(2); }
        else if (rest.starts_with(">")) { op = SearchQuery::Cmp::Gt; rest.remove_prefix(1); }
        else if (rest.starts_with("<")) { op = SearchQuery::Cmp::Lt; rest.remove_prefix(1); }
    }
    value = std::string(rest);
    return !value.empty();
}

void rgbToHsv(std::uint32_t rgb, double& h, double& s, double& v) {
    const double r = ((rgb >> 16) & 0xFF) / 255.0;
    const double g = ((rgb >> 8) & 0xFF) / 255.0;
    const double b = (rgb & 0xFF) / 255.0;
    const double mx = std::max({r, g, b});
    const double mn = std::min({r, g, b});
    const double d = mx - mn;
    v = mx;
    s = mx <= 0.0 ? 0.0 : d / mx;
    if (d <= 1e-9) {
        h = 0.0;
    } else if (mx == r) {
        h = 60.0 * std::fmod((g - b) / d, 6.0);
    } else if (mx == g) {
        h = 60.0 * ((b - r) / d + 2.0);
    } else {
        h = 60.0 * ((r - g) / d + 4.0);
    }
    if (h < 0) h += 360.0;
}

}  // namespace

bool SearchQuery::NumTerm::test(std::uint64_t v) const noexcept {
    switch (op) {
        case Cmp::Lt: return v < value;
        case Cmp::Le: return v <= value;
        case Cmp::Gt: return v > value;
        case Cmp::Ge: return v >= value;
        case Cmp::Eq: return v == value;
    }
    return false;
}

std::string_view SearchQuery::colorName(std::uint32_t rgb) noexcept {
    rgb &= 0xFFFFFFu;
    double h = 0, s = 0, v = 0;
    rgbToHsv(rgb, h, s, v);
    if (v < 0.18) return "black";
    if (s < 0.15) return v > 0.85 ? "white" : "gray";
    if ((h < 40 || h >= 345) && v < 0.55 && s > 0.35 && h >= 10 && h < 40) return "brown";
    if (h < 15 || h >= 345) return "red";
    if (h < 40) return (v < 0.6 ? "brown" : "orange");
    if (h < 70) return "yellow";
    if (h < 165) return "green";
    if (h < 195) return "cyan";
    if (h < 255) return "blue";
    if (h < 290) return "purple";
    return "pink";
}

SearchQuery SearchQuery::parse(std::string_view utf8) {
    SearchQuery q;
    for (const std::string& raw : tokenize(utf8)) {
        std::string tok = platform::caseFoldUtf8(raw);
        if (tok.empty()) continue;
        if (tok.size() > 1 && tok.front() == '-') {
            q.excluded_.push_back(tok.substr(1));
            continue;
        }
        if (tok.size() > 1 && tok.front() == '#') {
            q.tags_.push_back(tok.substr(1));
            continue;
        }
        const std::size_t colon = tok.find(':');
        if (colon != std::string::npos && colon > 0 && colon + 1 < tok.size()) {
            const std::string key = tok.substr(0, colon);
            const std::string val = tok.substr(colon + 1);
            if (key == "tag") { q.tags_.push_back(val); continue; }
            if (key == "in" || key == "path" || key == "folder") {
                std::string p = val;
                std::replace(p.begin(), p.end(), '/', platform::kSepA);
                std::replace(p.begin(), p.end(), '\\', platform::kSepA);
                q.path_terms_.push_back(p);
                continue;
            }
            if (key == "ext" || key == "fmt" || key == "type") {
                std::size_t start = 0;
                bool any = false;
                while (start <= val.size()) {
                    const std::size_t comma = val.find(',', start);
                    const std::string one = val.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
                    const ImageFormat f = parseImageFormat(platform::utf8ToWide(one));
                    if (f != ImageFormat::Unknown) {
                        q.formats_.push_back(f);
                        any = true;
                    }
                    if (comma == std::string::npos) break;
                    start = comma + 1;
                }
                if (any) continue;
            }
            if (key == "is") {
                if (val == "fav" || val == "favorite" || val == "favourite") { q.favorite_ = true; continue; }
                if (val == "alpha" || val == "transparent") { q.alpha_ = true; continue; }
                if (val == "opaque") { q.alpha_ = false; continue; }
                if (val == "cloud") { q.cloud_ = true; continue; }
                if (val == "broken" || val == "unreadable") { q.broken_ = true; continue; }
                if (val == "model" || val == "3d" || val == "mesh") { q.model_ = true; continue; }
                if (val == "image" || val == "2d" || val == "sprite") { q.kind_ = 1; continue; }
                if (val == "audio" || val == "sound" || val == "sfx") { q.kind_ = 3; continue; }
                if (val == "font") { q.kind_ = 4; continue; }
                if (val == "square") { q.orientation_ = Orientation::Square; continue; }
                if (val == "landscape" || val == "wide") { q.orientation_ = Orientation::Landscape; continue; }
                if (val == "portrait" || val == "tall") { q.orientation_ = Orientation::Portrait; continue; }
            }
            if (key == "color" || key == "colour") {
                if (val.size() == 7 && val[0] == '#') {
                    char* end = nullptr;
                    const unsigned long v = std::strtoul(val.c_str() + 1, &end, 16);
                    if (end != nullptr && *end == '\0') { q.color_rgb_ = static_cast<std::uint32_t>(v); continue; }
                }
                static constexpr std::string_view kNames[] = {"red", "orange", "yellow", "green", "cyan", "blue",
                                                              "purple", "pink", "brown", "black", "white", "gray"};
                std::string name = (val == "grey") ? std::string("gray") : val;
                if (std::find(std::begin(kNames), std::end(kNames), name) != std::end(kNames)) {
                    q.color_name_ = name;
                    continue;
                }
            }
            if (key == "dim") {
                const std::size_t x = val.find('x');
                if (x != std::string::npos) {
                    const auto w = parseUint(std::string_view(val).substr(0, x));
                    const auto h = parseUint(std::string_view(val).substr(x + 1));
                    if (w && h) {
                        q.width_.push_back({Cmp::Eq, *w});
                        q.height_.push_back({Cmp::Eq, *h});
                        continue;
                    }
                }
            }
        }
        // Numeric comparisons: w>64, height<=32, size>1mb, width:16
        {
            std::string key;
            std::string value;
            Cmp op = Cmp::Eq;
            if (splitComparison(tok, key, op, value)) {
                if (key == "w" || key == "width") {
                    if (auto v = parseUint(value)) { q.width_.push_back({op, *v}); continue; }
                } else if (key == "h" || key == "height") {
                    if (auto v = parseUint(value)) { q.height_.push_back({op, *v}); continue; }
                } else if (key == "size" || key == "bytes") {
                    if (auto v = parseSize(value)) { q.size_.push_back({op, *v}); continue; }
                } else if (key == "colors" || key == "colours" || key == "palette") {
                    if (auto v = parseUint(value)) { q.palette_.push_back({op, *v}); continue; }
                }
            }
        }
        q.words_.push_back(std::move(tok));
    }
    return q;
}

bool SearchQuery::empty() const noexcept {
    return words_.empty() && excluded_.empty() && tags_.empty() && path_terms_.empty() && formats_.empty() &&
           width_.empty() && height_.empty() && size_.empty() && palette_.empty() && !favorite_ && !alpha_ && !cloud_ && !broken_ && !model_ && kind_ == 0 &&
           orientation_ == Orientation::Any && !color_name_ && !color_rgb_;
}

bool SearchQuery::usesDecodedMetadata() const noexcept {
    return !width_.empty() || !height_.empty() || !palette_.empty() || alpha_.has_value() || orientation_ != Orientation::Any ||
           color_name_.has_value() || color_rgb_.has_value();
}

bool SearchQuery::matches(const AssetEntry& a, std::string_view folder_path_cf_utf8) const {
    auto textHit = [&](const std::string& needle) {
        if (a.name_folded_utf8.find(needle) != std::string::npos) return true;
        if (!a.note_folded.empty() && a.note_folded.find(needle) != std::string::npos) return true;
        return std::any_of(a.tags.begin(), a.tags.end(), [&](const std::string& t) { return t.find(needle) != std::string::npos; });
    };
    for (const auto& w : words_) {
        if (!textHit(w)) return false;
    }
    for (const auto& x : excluded_) {
        if (textHit(x)) return false;
    }
    for (const auto& t : tags_) {
        if (std::none_of(a.tags.begin(), a.tags.end(), [&](const std::string& at) { return at.find(t) != std::string::npos; })) {
            return false;
        }
    }
    for (const auto& p : path_terms_) {
        if (folder_path_cf_utf8.find(p) == std::string_view::npos) return false;
    }
    if (!formats_.empty() && std::find(formats_.begin(), formats_.end(), a.fmt.load()) == formats_.end()) return false;
    if (favorite_ && a.favorite != *favorite_) return false;
    if (cloud_ && a.online_only != *cloud_) return false;
    if (broken_ && a.decode_failed.load() != *broken_) return false;
    if (model_ && isModelFormat(a.fmt.load()) != *model_) return false;
    if (kind_ == 1 && isNonImageFormat(a.fmt.load())) return false;
    if (kind_ == 3 && !isAudioFormat(a.fmt.load())) return false;
    if (kind_ == 4 && !isFontFormat(a.fmt.load())) return false;
    if (!size_.empty()) {
        for (const auto& t : size_) {
            if (!t.test(a.size_bytes)) return false;
        }
    }
    const std::uint32_t w = a.width.load();
    const std::uint32_t h = a.height.load();
    if (!width_.empty() || !height_.empty() || orientation_ != Orientation::Any) {
        if (w == 0 || h == 0) return false;  // unknown dimensions never satisfy a dimension filter
        for (const auto& t : width_) {
            if (!t.test(w)) return false;
        }
        for (const auto& t : height_) {
            if (!t.test(h)) return false;
        }
        if (orientation_ == Orientation::Square && w != h) return false;
        if (orientation_ == Orientation::Landscape && w <= h) return false;
        if (orientation_ == Orientation::Portrait && h <= w) return false;
    }
    if (alpha_ && a.has_alpha.load() != *alpha_) return false;
    if (!palette_.empty()) {
        const std::uint32_t n = paletteSizeOf(a.dominant_rgb.load());
        if (!a.has_color.load() || n == 0) return false;  // not measured yet
        for (const auto& t : palette_) {
            if (!t.test(n)) return false;
        }
    }
    if (color_name_ || color_rgb_) {
        if (!a.has_color.load()) return false;
        const std::uint32_t c = a.dominant_rgb.load() & 0xFFFFFFu;
        if (color_name_ && colorName(c) != *color_name_) return false;
        if (color_rgb_) {
            const int dr = static_cast<int>((c >> 16) & 0xFF) - static_cast<int>((*color_rgb_ >> 16) & 0xFF);
            const int dg = static_cast<int>((c >> 8) & 0xFF) - static_cast<int>((*color_rgb_ >> 8) & 0xFF);
            const int db = static_cast<int>(c & 0xFF) - static_cast<int>(*color_rgb_ & 0xFF);
            // Weighted ("redmean"-like) distance, tolerant enough for palette variations.
            if (2 * dr * dr + 4 * dg * dg + 3 * db * db > 3 * 70 * 70 * 3) return false;
        }
    }
    return true;
}

}  // namespace iao
