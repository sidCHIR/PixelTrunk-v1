#pragma once

#include "core/types.hpp"

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace iao {

struct UserPreferences {
    std::string theme_mode = "dark";   // "dark", "black", "light", "system"
    std::string accent_key = "lime";   // see ui::kAccentPresets
    int thumbnail_size = 156;          // [96, 232]
    bool show_format_badges = true;
    bool show_dimensions_on_card = true;
    bool show_checkerboard_cards = true;
    bool show_checkerboard_inspector = true;
    bool display_relative_paths_in_inspector = false;  // legacy (v1.x); mirrors path_display
    std::string path_display = "both";  // "full", "relative", "both"
    bool show_file_size = true;
    bool show_file_dates = true;
    bool show_file_hash = false;
    bool reduced_motion = false;
    std::optional<std::array<int, 3>> splitter_sizes;

    UserPreferences normalized() const;
};

class PreferencesStore {
public:
    explicit PreferencesStore(std::wstring file_path = {});

    const std::wstring& path() const noexcept { return path_; }
    const UserPreferences& prefs() const noexcept { return prefs_; }

    UserPreferences load();
    bool save(const UserPreferences& prefs, std::string* error_out = nullptr);
    bool save(std::string* error_out = nullptr);

private:
    std::wstring path_;
    UserPreferences prefs_;
};

}  // namespace iao
