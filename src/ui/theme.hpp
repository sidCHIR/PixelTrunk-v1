#pragma once

#include "core/preferences_store.hpp"

#include <QColor>
#include <QPalette>
#include <QString>

#include <array>
#include <string>
#include <string_view>

namespace iao::ui {

struct AccentPreset {
    const char* key;
    const char* display_name;
    const char* dark_hex;
    const char* light_hex;
};

inline constexpr std::array<AccentPreset, 10> kAccentPresets = {{
    {"lime",    "Workbench Lime", "#C6F432", "#4D7A00"},
    {"signal",  "Signal Orange",  "#FF6B35", "#C2410C"},
    {"sky",     "Arcade Sky",     "#5BC8FF", "#0369A1"},
    {"pink",    "Bubblegum",      "#FF7AC6", "#BE185D"},
    {"cobalt",  "Cobalt Blue",    "#4F8EFF", "#2563EB"},
    {"teal",    "Studio Teal",    "#22C4B5", "#0D9488"},
    {"violet",  "Arcane Violet",  "#9076FF", "#7C3AED"},
    {"emerald", "Verdant Mint",   "#24C483", "#059669"},
    {"amber",   "Ember Gold",     "#F5A524", "#D97706"},
    {"rose",    "Crimson Rose",   "#F25A76", "#E11D48"},
}};

// Loads the bundled Geist / Geist Mono faces from resources. Safe to call more than once.
void registerBundledFonts();
// The pixel display face used for the PIXELTRUNK wordmark (falls back to the mono face).
QString pixelFontFamily();
// Family names to use in code that sets fonts directly.
QString uiFontFamily();
QString monoFontFamily();

struct ThemeTokens {
    std::string mode = "dark";  // Resolved concrete mode: "dark", "black", or "light"
    std::string accent_key = "cobalt";

    QString accent;
    QString accent_hover;
    QString accent_pressed;
    QString accent_soft;
    QString accent_border;
    QString accent_text;

    QString bg_app;
    QString bg_header;
    QString bg_panel;
    QString bg_surface;
    QString bg_surface_alt;
    QString bg_card;
    QString bg_card_hover;
    QString bg_card_selected;
    QString bg_input;
    QString bg_button;
    QString bg_button_hover;
    QString bg_button_pressed;
    QString bg_menu;
    QString bg_chip;
    QString bg_chip_hover;

    QString border;
    QString border_subtle;
    QString border_strong;

    QString text_primary;
    QString text_secondary;
    QString text_muted;
    QString text_disabled;

    QString icon_primary;
    QString icon_secondary;
    QString icon_muted;

    QString source_bg;
    QString source_fg;
    QString source_border;

    QString workspace_bg;
    QString workspace_fg;
    QString workspace_border;

    QString danger;
    QString danger_soft;
    QString warning;
    QString star_active;
    QString star_inactive;
    QString checker_a;
    QString checker_b;
    QString scrollbar_thumb;
    QString scrollbar_hover;
};

std::string resolveConcreteThemeMode(std::string_view theme_mode);
const AccentPreset& findAccentPreset(std::string_view key) noexcept;
ThemeTokens buildThemeTokens(std::string_view theme_mode, std::string_view accent_key);
ThemeTokens buildThemeTokens(const UserPreferences& prefs);
QPalette buildPalette(const ThemeTokens& t);
QString buildStylesheet(const ThemeTokens& t);
bool isReducedMotionActive(const UserPreferences& prefs) noexcept;

}  // namespace iao::ui
