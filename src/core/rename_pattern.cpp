#include "core/rename_pattern.hpp"

#include <algorithm>
#include <cwctype>
#include <ctime>

namespace iao {

namespace {

std::wstring replaceAll(std::wstring text, const std::wstring& find, const std::wstring& repl, bool case_sensitive) {
    if (find.empty()) return text;
    std::wstring out;
    std::wstring hay = text;
    std::wstring needle = find;
    if (!case_sensitive) {
        std::transform(hay.begin(), hay.end(), hay.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
        std::transform(needle.begin(), needle.end(), needle.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    }
    std::size_t pos = 0;
    while (true) {
        const std::size_t hit = hay.find(needle, pos);
        if (hit == std::wstring::npos) {
            out.append(text, pos, std::wstring::npos);
            break;
        }
        out.append(text, pos, hit - pos);
        out += repl;
        pos = hit + needle.size();
    }
    return out;
}

std::wstring applyCase(const std::wstring& in, RenameCase rc) {
    std::wstring s = in;
    switch (rc) {
        case RenameCase::Keep:
            return s;
        case RenameCase::Lower:
            std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
            return s;
        case RenameCase::Upper:
            std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towupper(c)); });
            return s;
        case RenameCase::Snake:
        case RenameCase::Kebab: {
            const wchar_t sep = rc == RenameCase::Snake ? L'_' : L'-';
            std::wstring out;
            wchar_t prev = 0;
            for (wchar_t c : s) {
                const bool is_sep = c == L' ' || c == L'_' || c == L'-' || c == L'.';
                if (is_sep) {
                    if (!out.empty() && out.back() != sep) out.push_back(sep);
                } else {
                    // split camelCase: "walkCycle" -> "walk_cycle"
                    if (std::iswupper(c) && prev != 0 && std::iswlower(prev) && !out.empty() && out.back() != sep) {
                        out.push_back(sep);
                    }
                    out.push_back(static_cast<wchar_t>(std::towlower(c)));
                }
                prev = c;
            }
            while (!out.empty() && out.back() == sep) out.pop_back();
            return out;
        }
    }
    return s;
}

std::wstring padNumber(std::size_t n, int width) {
    std::wstring digits = std::to_wstring(n);
    if (static_cast<int>(digits.size()) < width) {
        digits.insert(0, static_cast<std::size_t>(width) - digits.size(), L'0');
    }
    return digits;
}

std::wstring dateFromFiletime(std::int64_t ft) {
    if (ft <= 0) return L"undated";
    const std::int64_t unix_s = (ft - 116444736000000000LL) / 10000000LL;
    const std::time_t t = static_cast<std::time_t>(unix_s);
    std::tm tmv{};
#if defined(_WIN32)
    gmtime_s(&tmv, &t);
#else
    gmtime_r(&t, &tmv);
#endif
    wchar_t buf[16];
    std::wcsftime(buf, 16, L"%Y-%m-%d", &tmv);
    return buf;
}

}  // namespace

bool renamePatternUsesDimensions(const std::wstring& pattern) {
    return pattern.find(L"{w}") != std::wstring::npos || pattern.find(L"{h}") != std::wstring::npos;
}

std::optional<std::wstring> expandRenamePattern(
    const RenamePatternOptions& opts,
    const RenameTokenValues& v,
    std::string* error_out) {
    std::wstring pattern = opts.pattern;
    if (pattern.empty()) {
        if (error_out) *error_out = "Enter a pattern to preview new names.";
        return std::nullopt;
    }
    if (pattern.find(L'{') == std::wstring::npos) {
        pattern += L"_{n:03}";  // v1 prefix form
    }
    const std::size_t number = v.index + (opts.start > 0 ? opts.start - 1 : 0);
    const std::wstring name_value = replaceAll(v.stem, opts.find, opts.replace, opts.find_case_sensitive);

    std::wstring out;
    out.reserve(pattern.size() + v.stem.size());
    for (std::size_t i = 0; i < pattern.size();) {
        const wchar_t c = pattern[i];
        if (c != L'{') {
            if (c == L'}') {
                if (error_out) *error_out = "Unmatched } in pattern.";
                return std::nullopt;
            }
            out.push_back(c);
            ++i;
            continue;
        }
        const std::size_t close = pattern.find(L'}', i);
        if (close == std::wstring::npos) {
            if (error_out) *error_out = "Unclosed { in pattern.";
            return std::nullopt;
        }
        const std::wstring tok = pattern.substr(i + 1, close - i - 1);
        if (tok == L"name") {
            out += name_value;
        } else if (tok == L"n") {
            out += std::to_wstring(number);
        } else if (tok.size() >= 3 && tok.rfind(L"n:", 0) == 0) {
            const std::wstring spec = tok.substr(2);
            if (spec.empty() || spec.size() > 2 || !std::all_of(spec.begin(), spec.end(), [](wchar_t d) { return d >= L'0' && d <= L'9'; })) {
                if (error_out) *error_out = "Number padding must look like {n:03}.";
                return std::nullopt;
            }
            const int width = std::stoi(spec);
            out += padNumber(number, std::clamp(width, 1, 9));
        } else if (tok == L"w") {
            out += v.width ? std::to_wstring(v.width) : std::wstring(L"0");
        } else if (tok == L"h") {
            out += v.height ? std::to_wstring(v.height) : std::wstring(L"0");
        } else if (tok == L"folder") {
            out += v.folder;
        } else if (tok == L"date") {
            out += dateFromFiletime(v.mtime_100ns);
        } else {
            if (error_out) {
                std::string t;
                for (wchar_t ch : tok) t.push_back(ch < 128 ? static_cast<char>(ch) : '?');
                *error_out = "Unknown token {" + t + "}. Use {name}, {n}, {n:03}, {w}, {h}, {folder} or {date}.";
            }
            return std::nullopt;
        }
        i = close + 1;
    }
    out = applyCase(out, opts.letter_case);
    if (out.empty()) {
        if (error_out) *error_out = "The pattern produces an empty name.";
        return std::nullopt;
    }
    return out;
}

}  // namespace iao
