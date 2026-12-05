#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace iao {

// Values a rename pattern can refer to for one file.
struct RenameTokenValues {
    std::wstring stem;        // file name without extension
    std::wstring folder;      // name of the containing folder
    std::size_t index = 1;    // 1-based position in the batch (after `start` offset)
    std::uint32_t width = 0;  // 0 = unknown
    std::uint32_t height = 0;
    std::int64_t mtime_100ns = 0;  // FILETIME; 0 = unknown
};

enum class RenameCase : std::uint8_t { Keep, Lower, Upper, Snake, Kebab };

// A batch-rename pattern such as  enemy_{name}_{n:02}.
// Tokens: {name} {n} {n:0K} {w} {h} {folder} {date}.  The extension is always kept.
// A pattern with no '{' is treated as the v1 prefix form:  prefix_{n:03}.
struct RenamePatternOptions {
    std::wstring pattern;
    std::wstring find;       // optional find & replace applied to {name}
    std::wstring replace;
    bool find_case_sensitive = false;
    RenameCase letter_case = RenameCase::Keep;
    std::size_t start = 1;   // first number for {n}
};

// Expands the pattern into a new file stem (no extension). Returns nullopt and sets error on a bad pattern.
std::optional<std::wstring> expandRenamePattern(
    const RenamePatternOptions& opts,
    const RenameTokenValues& values,
    std::string* error_out = nullptr);

// True when the pattern refers to {w} or {h} (so callers know to supply dimensions).
bool renamePatternUsesDimensions(const std::wstring& pattern);

}  // namespace iao
