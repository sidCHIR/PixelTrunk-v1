#include "ui/theme.hpp"
#include "platform/windows_platform.hpp"

#include <QFontDatabase>
#include <QGuiApplication>
#include <QStyleHints>

#include <cmath>

namespace iao::ui {

namespace {

QString mixHex(const QString& hex_a, const QString& hex_b, double w) {
    const QColor ca(hex_a);
    const QColor cb(hex_b);
    const auto blend = [w](int a, int b) -> int {
        const int v = static_cast<int>(std::lround(a * w + b * (1.0 - w)));
        return std::clamp(v, 0, 255);
    };
    return QColor(blend(ca.red(), cb.red()),
                  blend(ca.green(), cb.green()),
                  blend(ca.blue(), cb.blue()))
        .name(QColor::HexRgb);
}

QString rgbaCss(const QString& hex_color, double alpha) {
    const QColor c(hex_color);
    const int a = std::clamp(static_cast<int>(std::lround(alpha * 255.0)), 0, 255);
    return QStringLiteral("rgba(%1, %2, %3, %4)")
        .arg(c.red())
        .arg(c.green())
        .arg(c.blue())
        .arg(a);
}

}  // namespace

namespace {
bool g_geist_loaded = false;
bool g_geist_mono_loaded = false;
bool g_pixel_loaded = false;
}

void registerBundledFonts() {
    static bool done = false;
    if (done) return;
    done = true;
    const char* sans[] = {":/fonts/Geist-Regular.ttf", ":/fonts/Geist-Medium.ttf", ":/fonts/Geist-SemiBold.ttf"};
    for (const char* f : sans) {
        if (QFontDatabase::addApplicationFont(QString::fromLatin1(f)) >= 0) g_geist_loaded = true;
    }
    const char* mono[] = {":/fonts/GeistMono-Regular.ttf", ":/fonts/GeistMono-Medium.ttf"};
    for (const char* f : mono) {
        if (QFontDatabase::addApplicationFont(QString::fromLatin1(f)) >= 0) g_geist_mono_loaded = true;
    }
    // Silkscreen (SIL OFL): the pixel face of the PIXELTRUNK wordmark.
    if (QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/Silkscreen-Regular.ttf")) >= 0) g_pixel_loaded = true;
}

QString pixelFontFamily() { return g_pixel_loaded ? QStringLiteral("Silkscreen") : monoFontFamily(); }

QString uiFontFamily() { return g_geist_loaded ? QStringLiteral("Geist") : QStringLiteral("Segoe UI"); }
QString monoFontFamily() { return g_geist_mono_loaded ? QStringLiteral("Geist Mono") : QStringLiteral("Consolas"); }

std::string resolveConcreteThemeMode(std::string_view theme_mode) {
    if (theme_mode == "black") return "black";
    if (theme_mode == "light") return "light";
    if (theme_mode == "system") {
        if (platform::detectWindowsAppsUseLightTheme()) {
            return "light";
        }
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
        if (const auto* hints = QGuiApplication::styleHints()) {
            if (hints->colorScheme() == Qt::ColorScheme::Light) {
                return "light";
            }
        }
#else
        // Qt 6.4 (Linux builds): judge the desktop's light/dark choice by its window colour.
        if (QGuiApplication::palette().color(QPalette::Window).lightness() > 128) return "light";
#endif
        return "dark";
    }
    return "dark";
}

const AccentPreset& findAccentPreset(std::string_view key) noexcept {
    for (const auto& p : kAccentPresets) {
        if (key == p.key) return p;
    }
    return kAccentPresets[0];
}

ThemeTokens buildThemeTokens(std::string_view theme_mode, std::string_view accent_key) {
    ThemeTokens t;
    t.mode = resolveConcreteThemeMode(theme_mode);
    const auto& preset = findAccentPreset(accent_key);
    t.accent_key = preset.key;

    if (t.mode == "light") {
        t.accent = QString::fromLatin1(preset.light_hex);
        t.accent_hover = mixHex(t.accent, QStringLiteral("#000000"), 0.88);
        t.accent_pressed = mixHex(t.accent, QStringLiteral("#000000"), 0.76);
        t.accent_soft = rgbaCss(t.accent, 0.11);
        t.accent_border = rgbaCss(t.accent, 0.44);
        t.accent_text = QStringLiteral("#FFFFFF");

        t.bg_app = QStringLiteral("#F2F0EA");
        t.bg_header = QStringLiteral("#F2F0EA");
        t.bg_panel = QStringLiteral("#F2F0EA");
        t.bg_surface = QStringLiteral("#FBFAF6");
        t.bg_surface_alt = QStringLiteral("#ECE9E1");
        t.bg_card = QStringLiteral("#FBFAF6");
        t.bg_card_hover = QStringLiteral("#F6F4EE");
        t.bg_card_selected = mixHex(t.accent, QStringLiteral("#FFFFFF"), 0.10);
        t.bg_input = QStringLiteral("#FBFAF6");
        t.bg_button = QStringLiteral("#FBFAF6");
        t.bg_button_hover = QStringLiteral("#E9E6DD");
        t.bg_button_pressed = QStringLiteral("#E0DCD1");
        t.bg_menu = QStringLiteral("#FBFAF6");
        t.bg_chip = QStringLiteral("#E4E1D7");
        t.bg_chip_hover = QStringLiteral("#DAD6CB");

        t.border = QStringLiteral("#DAD6CB");
        t.border_subtle = QStringLiteral("#E2DED4");
        t.border_strong = QStringLiteral("#C4BFB2");

        t.text_primary = QStringLiteral("#141412");
        t.text_secondary = QStringLiteral("#2C2A26");
        t.text_muted = QStringLiteral("#5F5B52");
        t.text_disabled = QStringLiteral("#9C978B");

        t.icon_primary = QStringLiteral("#1C1B18");
        t.icon_secondary = QStringLiteral("#3A3833");
        t.icon_muted = QStringLiteral("#6B665C");

        t.source_bg = QStringLiteral("#FDF6E8");
        t.source_fg = QStringLiteral("#8E5408");
        t.source_border = QStringLiteral("#E9CFA0");

        t.workspace_bg = QStringLiteral("#EAF7F2");
        t.workspace_fg = QStringLiteral("#0B6B50");
        t.workspace_border = QStringLiteral("#B0E0CE");

        t.danger = QStringLiteral("#D62839");
        t.danger_soft = rgbaCss(t.danger, 0.10);
        t.warning = QStringLiteral("#B45309");
        t.star_active = QStringLiteral("#DF8D08");
        t.star_inactive = QStringLiteral("#787878");
        t.checker_a = QStringLiteral("#F4F2EC");
        t.checker_b = QStringLiteral("#E7E4DB");
        t.scrollbar_thumb = QStringLiteral("#CFCABE");
        t.scrollbar_hover = QStringLiteral("#A9A396");
    } else if (t.mode == "black") {
        t.accent = QString::fromLatin1(preset.dark_hex);
        t.accent_hover = mixHex(t.accent, QStringLiteral("#ffffff"), 0.86);
        t.accent_pressed = mixHex(t.accent, QStringLiteral("#000000"), 0.80);
        t.accent_soft = rgbaCss(t.accent, 0.17);
        t.accent_border = rgbaCss(t.accent, 0.56);
        t.accent_text = QStringLiteral("#FFFFFF");

        t.bg_app = QStringLiteral("#000000");
        t.bg_header = QStringLiteral("#000000");
        t.bg_panel = QStringLiteral("#000000");
        t.bg_surface = QStringLiteral("#0A0A0A");
        t.bg_surface_alt = QStringLiteral("#0F0F0F");
        t.bg_card = QStringLiteral("#0A0A0A");
        t.bg_card_hover = QStringLiteral("#121212");
        t.bg_card_selected = mixHex(t.accent, QStringLiteral("#0E0E0E"), 0.17);
        t.bg_input = QStringLiteral("#0A0A0A");
        t.bg_button = QStringLiteral("#0A0A0A");
        t.bg_button_hover = QStringLiteral("#161616");
        t.bg_button_pressed = QStringLiteral("#050505");
        t.bg_menu = QStringLiteral("#0A0A0A");
        t.bg_chip = QStringLiteral("#1A1A1A");
        t.bg_chip_hover = QStringLiteral("#222222");

        t.border = QStringLiteral("#1C1C1C");
        t.border_subtle = QStringLiteral("#151515");
        t.border_strong = QStringLiteral("#2E2E2E");

        t.text_primary = QStringLiteral("#F2F2F2");
        t.text_secondary = QStringLiteral("#D8D8D8");
        t.text_muted = QStringLiteral("#9A9A9A");
        t.text_disabled = QStringLiteral("#5E5E5E");

        t.icon_primary = QStringLiteral("#F0F0F0");
        t.icon_secondary = QStringLiteral("#CECECE");
        t.icon_muted = QStringLiteral("#9A9A9A");

        t.source_bg = QStringLiteral("#1D160B");
        t.source_fg = QStringLiteral("#F6C674");
        t.source_border = QStringLiteral("#4B381A");

        t.workspace_bg = QStringLiteral("#0A1D17");
        t.workspace_fg = QStringLiteral("#5EE2CE");
        t.workspace_border = QStringLiteral("#194437");

        t.danger = QStringLiteral("#F25C6D");
        t.danger_soft = rgbaCss(t.danger, 0.16);
        t.warning = QStringLiteral("#F5B84E");
        t.star_active = QStringLiteral("#FBBF24");
        t.star_inactive = QStringLiteral("#787878");
        t.checker_a = QStringLiteral("#131313");
        t.checker_b = QStringLiteral("#1E1E1E");
        t.scrollbar_thumb = QStringLiteral("#323232");
        t.scrollbar_hover = QStringLiteral("#525252");
    } else {
        t.accent = QString::fromLatin1(preset.dark_hex);
        t.accent_hover = mixHex(t.accent, QStringLiteral("#ffffff"), 0.86);
        t.accent_pressed = mixHex(t.accent, QStringLiteral("#000000"), 0.82);
        t.accent_soft = rgbaCss(t.accent, 0.16);
        t.accent_border = rgbaCss(t.accent, 0.50);
        t.accent_text = QStringLiteral("#FFFFFF");

        t.bg_app = QStringLiteral("#0F0F0F");
        t.bg_header = QStringLiteral("#0F0F0F");
        t.bg_panel = QStringLiteral("#0F0F0F");
        t.bg_surface = QStringLiteral("#171717");
        t.bg_surface_alt = QStringLiteral("#1B1B1B");
        t.bg_card = QStringLiteral("#171717");
        t.bg_card_hover = QStringLiteral("#1D1D1D");
        t.bg_card_selected = mixHex(t.accent, QStringLiteral("#171717"), 0.14);
        t.bg_input = QStringLiteral("#171717");
        t.bg_button = QStringLiteral("#171717");
        t.bg_button_hover = QStringLiteral("#222222");
        t.bg_button_pressed = QStringLiteral("#121212");
        t.bg_menu = QStringLiteral("#171717");
        t.bg_chip = QStringLiteral("#242424");
        t.bg_chip_hover = QStringLiteral("#2C2C2C");

        t.border = QStringLiteral("#272727");
        t.border_subtle = QStringLiteral("#1F1F1F");
        t.border_strong = QStringLiteral("#363636");

        t.text_primary = QStringLiteral("#EDEDED");
        t.text_secondary = QStringLiteral("#D4D4D8");
        t.text_muted = QStringLiteral("#9A9A9A");
        t.text_disabled = QStringLiteral("#5E5E66");

        t.icon_primary = QStringLiteral("#ECECEF");
        t.icon_secondary = QStringLiteral("#C6C6CE");
        t.icon_muted = QStringLiteral("#94949E");

        t.source_bg = QStringLiteral("#282014");
        t.source_fg = QStringLiteral("#F4C16B");
        t.source_border = QStringLiteral("#544225");

        t.workspace_bg = QStringLiteral("#142721");
        t.workspace_fg = QStringLiteral("#5CE3CE");
        t.workspace_border = QStringLiteral("#224C40");

        t.danger = QStringLiteral("#F05A6B");
        t.danger_soft = rgbaCss(t.danger, 0.16);
        t.warning = QStringLiteral("#F4B34C");
        t.star_active = QStringLiteral("#FBBF24");
        t.star_inactive = QStringLiteral("#787882");
        t.checker_a = QStringLiteral("#181818");
        t.checker_b = QStringLiteral("#212121");
        t.scrollbar_thumb = QStringLiteral("#3E414A");
        t.scrollbar_hover = QStringLiteral("#585C68");
    }
    // Bright accents (lime, sky, pink…) need dark text on them to stay readable (WCAG 4.5:1).
    {
        const QColor ac(t.accent);
        const auto lin = [](double c) { c /= 255.0; return c <= 0.03928 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); };
        const double lum = 0.2126 * lin(ac.red()) + 0.7152 * lin(ac.green()) + 0.0722 * lin(ac.blue());
        const double contrast_white = 1.05 / (lum + 0.05);
        const double contrast_black = (lum + 0.05) / 0.05;
        t.accent_text = contrast_black > contrast_white ? QStringLiteral("#101010") : QStringLiteral("#FFFFFF");
    }
    return t;
}

ThemeTokens buildThemeTokens(const UserPreferences& prefs) {
    return buildThemeTokens(prefs.theme_mode, prefs.accent_key);
}

QPalette buildPalette(const ThemeTokens& t) {
    QPalette pal;
    pal.setColor(QPalette::Window, QColor(t.bg_app));
    pal.setColor(QPalette::WindowText, QColor(t.text_primary));
    pal.setColor(QPalette::Base, QColor(t.bg_input));
    pal.setColor(QPalette::AlternateBase, QColor(t.bg_surface_alt));
    pal.setColor(QPalette::ToolTipBase, QColor(t.bg_menu));
    pal.setColor(QPalette::ToolTipText, QColor(t.text_primary));
    pal.setColor(QPalette::Text, QColor(t.text_primary));
    pal.setColor(QPalette::Button, QColor(t.bg_button));
    pal.setColor(QPalette::ButtonText, QColor(t.text_primary));
    pal.setColor(QPalette::Highlight, QColor(t.accent));
    pal.setColor(QPalette::HighlightedText, QColor(t.accent_text));
    pal.setColor(QPalette::PlaceholderText, QColor(t.text_muted));
    return pal;
}

QString buildStylesheet(const ThemeTokens& t) {
    const QString check_svg = QStringLiteral(":/assets/check.svg");
    const QString chevron_svg = (t.mode == "light")
                                    ? QStringLiteral(":/assets/chevron_down_light.svg")
                                    : QStringLiteral(":/assets/chevron_down_dark.svg");
    // Geist and Geist Mono ship inside the app. When they loaded, name only them: Qt before 6.5 reads just one
    // family from a style sheet's list and fell through to the generic face on Linux.
    const QString font_stack = uiFontFamily() == QLatin1String("Geist") ? QStringLiteral("\"Geist\"")
                                                                        : QStringLiteral("\"Segoe UI Variable Text\", \"Segoe UI\", sans-serif");
    const QString mono_stack = QStringLiteral("\"%1\"").arg(monoFontFamily());

    // Split into several literals: MSVC refuses a single string literal over ~16 KB (error C2026).
    QString qss = QStringLiteral(R"QSS(
    QMainWindow, QDialog {
        background-color: {{bg_app}};
        color: {{text_primary}};
        font-family: {{font_stack}};
        font-size: 13px;
    }
    QWidget {
        color: {{text_primary}};
        font-family: {{font_stack}};
    }
    QLabel {
        background: transparent;
        color: {{text_primary}};
    }
    QLabel[role="muted"] {
        color: {{text_muted}};
        font-weight: 400;
    }
    QLabel[role="mono"] {
        font-family: {{mono_stack}};
        color: {{text_secondary}};
    }
    QLabel[role="secondary"] {
        color: {{text_secondary}};
        font-weight: 400;
    }
    QLabel[role="section-title"] {
        color: {{text_muted}};
        font-size: 12px;
        font-weight: 600;
    }
    QFrame#TopBar {
        background-color: {{bg_app}};
        border-bottom: 1px solid {{border}};
    }
    QFrame#SidebarPanel, QFrame#InspectorPanel {
        background-color: {{bg_app}};
        border: none;
        border-radius: 0px;
    }
    QFrame#CenterPanel {
        background-color: {{bg_app}};
        border: none;
        border-radius: 0px;
    }
    QLabel#Wordmark {
        font-family: "{{pixel_family}}";
        font-size: 15px;
        color: {{text_primary}};
    }
    QLabel[role="h1"] {
        font-size: 34px;
        font-weight: 600;
        color: {{text_primary}};
    }
    QLabel[role="h1-count"] {
        font-size: 34px;
        font-weight: 400;
        color: {{text_muted}};
    }
    QLabel[role="crumb-path"], QPushButton[variant="pathcrumb"] {
        font-family: {{mono_stack}};
        font-size: 12px;
        color: {{accent_link}};
        background: transparent;
        border: none;
        padding: 0px;
    }
    QPushButton[variant="pathcrumb"]:hover { text-decoration: underline; }
    QFrame#StatStrip {
        background-color: {{border}};
        border: 1px solid {{border}};
        border-radius: 10px;
    }
    QFrame#StatCell {
        background-color: {{bg_surface}};
    }
    QFrame#StatCell[first="true"] { border-top-left-radius: 9px; border-bottom-left-radius: 9px; }
    QFrame#StatCell[last="true"] { border-top-right-radius: 9px; border-bottom-right-radius: 9px; }
    QLabel[role="stat-label"] { font-size: 12px; color: {{text_muted}}; }
    QLabel[role="stat-value"] { font-size: 18px; font-weight: 600; color: {{text_primary}}; }
    QPushButton[variant="typechip"] {
        background-color: transparent;
        color: {{text_primary}};
        border: 1px solid {{border}};
        border-radius: 8px;
        padding: 0px 12px;
        min-height: 30px;
        font-size: 13px;
        font-weight: 500;
    }
    QPushButton[variant="typechip"]:hover { background-color: {{bg_chip}}; }
    QPushButton[variant="typechip"]:checked {
        background-color: {{text_primary}};
        color: {{bg_app}};
        border-color: {{text_primary}};
        font-weight: 600;
    }
    QPushButton[variant="link"] {
        background: transparent;
        border: none;
        padding: 2px 0px;
        color: {{text_muted}};
        font-size: 12px;
        text-align: left;
    }
    QPushButton[variant="link"]:hover { color: {{text_primary}}; text-decoration: underline; }
    QFrame#CommandBar {
        background-color: #141414;
        border: 1px solid #2A2A2A;
        border-radius: 14px;
    }
    QFrame#CommandField {
        background-color: #1E1E1E;
        border-radius: 9px;
    }
    QFrame#CommandBar QLineEdit {
        background: transparent;
        border: none;
        color: #EDEDED;
        font-size: 14px;
        padding: 0px;
        selection-background-color: {{accent}};
        selection-color: #101010;
    }
    QLabel#Kbd {
        font-family: {{mono_stack}};
        font-size: 11px;
        color: #9A9A9A;
        border: 1px solid #333333;
        border-radius: 5px;
        padding: 1px 6px;
    }
    QPushButton#CommandImport {
        background-color: #EDEDED;
        color: #101010;
        border: none;
        border-radius: 9px;
        padding: 0px 16px;
        min-height: 40px;
        font-size: 14px;
        font-weight: 600;
    }
    QPushButton#CommandImport:hover { background-color: #FFFFFF; }
    QPushButton#CommandGhost {
        background-color: transparent;
        color: #CFCFCF;
        border: 1px solid #2A2A2A;
        border-radius: 9px;
        padding: 0px 12px;
        min-height: 40px;
        font-size: 13px;
        font-weight: 500;
    }
    QPushButton#CommandGhost:hover { background-color: #1E1E1E; color: #FFFFFF; }
    QFrame#CommandPalette {
        background-color: #141414;
        border: 1px solid #2A2A2A;
        border-radius: 14px;
    }
    QFrame#CommandPalette QListWidget {
        background: transparent;
        border: none;
        color: #EDEDED;
        outline: none;
        font-size: 13.5px;
    }
    QFrame#CommandPalette QListWidget::item { padding: 7px 10px; border-radius: 8px; }
    QFrame#CommandPalette QListWidget::item:selected { background-color: #262626; color: #FFFFFF; }
    QFrame#CommandPalette QLabel { color: #9A9A9A; font-size: 12px; }
    QPushButton[variant="send"] {
        background-color: {{accent}};
        color: {{accent_text}};
        border: none;
        border-radius: 9px;
        min-height: 42px;
        font-size: 14px;
        font-weight: 600;
    }
    QPushButton[variant="send"]:hover { background-color: {{accent_hover}}; }
    QPushButton[variant="send"]:disabled { background-color: {{bg_chip}}; color: {{text_disabled}}; }
    QFrame#CardBox {
        background-color: {{bg_surface_alt}};
        border: 1px solid {{border_subtle}};
        border-radius: 10px;
    }
    QFrame#BreadcrumbBar {
        background-color: transparent;
        border: none;
    }
    QFrame#FilterBar {
        background-color: transparent;
        border: none;
    }
    QFrame#AdvancedFilterDrawer {
        background-color: {{bg_surface_alt}};
        border-bottom: 1px solid {{border_subtle}};
    }
    QFrame#StatusFooter {
        background-color: {{bg_app}};
        border-top: 1px solid {{border}};
    }
    QFrame#ModeSwitchContainer {
        background-color: {{bg_input}};
        border: 1px solid {{border_subtle}};
        border-radius: 16px;
    }
    QFrame#ScopeHint { background: transparent; border: none; }
    QLabel[scopeText="hint"] { color: {{text_muted}}; font-size: 12px; font-weight: 400; }
    QFrame#ScopePill[scope="source"] {
        background-color: {{source_bg}};
        border: 1px solid {{source_border}};
        border-radius: 10px;
    }
    QFrame#ScopePill[scope="workspace"] {
        background-color: {{workspace_bg}};
        border: 1px solid {{workspace_border}};
        border-radius: 10px;
    }
    QLabel[scopeText="source"] {
        color: {{source_fg}};
        font-size: 11.5px;
        font-weight: 600;
    }
    QLabel[scopeText="workspace"] {
        color: {{workspace_fg}};
        font-size: 11.5px;
        font-weight: 600;
    }
    QSplitter::handle {
        background-color: {{border}};
        width: 1px;
        height: 1px;
    }
    QSplitter::handle:hover {
        background-color: {{accent}};
    }
    QPushButton, QToolButton {
        background-color: {{bg_button}};
        color: {{text_primary}};
        border: 1px solid {{border}};
        border-radius: 9px;
        padding: 5px 12px;
        font-size: 12.5px;
        font-weight: 500;
    }
    QPushButton:hover, QToolButton:hover {
        background-color: {{bg_button_hover}};
        border-color: {{border_strong}};
    }
    QPushButton:pressed, QToolButton:pressed {
        background-color: {{bg_button_pressed}};
        border-color: {{border_strong}};
    }
    QPushButton:focus, QToolButton:focus {
        border: 2px solid {{accent}};
        outline: none;
    }
    *[dropHot="true"] {
        background-color: {{accent_soft}};
        border: 2px dashed {{accent}};
        border-radius: 8px;
    }
    QCheckBox:focus, QRadioButton:focus {
        color: {{accent}};
    }
    QListView:focus, QTreeView:focus, QTableView:focus, QPlainTextEdit:focus, QSpinBox:focus {
        border: 1px solid {{accent}};
    }
    QTreeWidget:focus, QListView#AssetGridView:focus { border: none; }
    QTreeWidget[boxed="true"]:focus { border: 1px solid {{accent}}; }
    QPushButton:disabled, QToolButton:disabled {
        background-color: transparent;
        color: {{text_disabled}};
        border-color: {{border_subtle}};
    }
    QPushButton[variant="primary"] {
        background-color: {{accent}};
        color: {{accent_text}};
        border: 1px solid {{accent}};
        border-radius: 9px;
        font-weight: 600;
    }
    QPushButton[variant="primary"]:hover {
        background-color: {{accent_hover}};
        border-color: {{accent_hover}};
    }
    QPushButton[variant="primary"]:pressed {
        background-color: {{accent_pressed}};
    }
    QPushButton[variant="ghost"], QToolButton[variant="ghost"] {
        background-color: transparent;
        color: {{text_secondary}};
        border: 1px solid transparent;
        border-radius: 8px;
        padding: 5px 9px;
        font-weight: 500;
    }
    QPushButton[variant="ghost"]:hover, QToolButton[variant="ghost"]:hover {
        background-color: {{bg_button}};
        color: {{text_primary}};
        border-color: {{border_subtle}};
    }
    QPushButton[variant="ghost"]:pressed, QToolButton[variant="ghost"]:pressed {
        background-color: {{bg_button_pressed}};
    }
    QPushButton[variant="ghost"]:checked, QToolButton[variant="ghost"]:checked {
        background-color: {{accent_soft}};
        color: {{accent}};
        border-color: {{accent_border}};
    }
    QPushButton[variant="ghost"]:disabled, QToolButton[variant="ghost"]:disabled {
        background-color: transparent;
        border-color: transparent;
        color: {{text_disabled}};
    }
    QToolButton[iconOnly="true"], QToolButton[variant="ghost"][iconOnly="true"] {
        padding: 0px;
        border-radius: 8px;
    }
    QPushButton[variant="segment"] {
        background-color: transparent;
        border: none;
        border-radius: 13px;
        padding: 5px 12px;
        color: {{text_secondary}};
        font-weight: 500;
        font-size: 12px;
    }
    QPushButton[variant="segment"]:hover {
        color: {{text_primary}};
        background-color: {{bg_button}};
    }
    QPushButton[variant="segment"]:checked {
        background-color: {{accent}};
        color: {{accent_text}};
        font-weight: 600;
    }
    QPushButton[variant="toggle"] {
        background-color: {{bg_surface_alt}};
        border: 1px solid {{border}};
        border-radius: 9px;
        padding: 5px 11px;
        color: {{text_secondary}};
        font-size: 12px;
        font-weight: 500;
    }
    QPushButton[variant="toggle"]:hover {
        background-color: {{bg_button_hover}};
        border-color: {{border_strong}};
        color: {{text_primary}};
    }
)QSS") +
                  QStringLiteral(R"QSS(
    QPushButton[variant="toggle"]:checked, QPushButton[variant="toggle"][hasActive="true"] {
        background-color: {{accent_soft}};
        border-color: {{accent_border}};
        color: {{accent}};
        font-weight: 600;
    }
    QPushButton[variant="danger"] {
        background-color: {{danger_soft}};
        color: {{danger}};
        border: 1px solid transparent;
        border-radius: 9px;
        font-weight: 500;
    }
    QPushButton[variant="danger"]:hover {
        background-color: {{danger}};
        color: #FFFFFF;
    }
    QPushButton[variant="danger"]:disabled {
        background-color: transparent;
        color: {{text_disabled}};
        border-color: {{border_subtle}};
    }
    QPushButton[variant="chip"] {
        background-color: {{bg_chip}};
        color: {{text_secondary}};
        border: 1px solid {{border_subtle}};
        border-radius: 12px;
        padding: 3px 10px;
        font-size: 11.5px;
        font-weight: 500;
    }
    QPushButton[variant="chip"]:hover {
        background-color: {{bg_chip_hover}};
        color: {{text_primary}};
        border-color: {{border}};
    }
    QPushButton[variant="chip"]:checked {
        background-color: {{accent_soft}};
        color: {{accent}};
        border-color: {{accent_border}};
        font-weight: 600;
    }
    QPushButton[variant="nav"] {
        background-color: transparent;
        border: 1px solid transparent;
        border-radius: 8px;
        padding: 5px 9px;
        text-align: left;
        color: {{text_secondary}};
        font-size: 12.5px;
        font-weight: 500;
    }
    QPushButton[variant="nav"]:hover {
        background-color: {{bg_button}};
        color: {{text_primary}};
    }
    QPushButton[variant="nav"]:checked {
        background-color: {{accent_soft}};
        border-color: {{accent_border}};
        color: {{text_primary}};
        font-weight: 600;
    }
    QPushButton[variant="crumb"] {
        background-color: transparent;
        border: 1px solid transparent;
        border-radius: 7px;
        padding: 3px 8px;
        color: {{text_secondary}};
        font-size: 12.5px;
        font-weight: 500;
    }
    QPushButton[variant="crumb"]:hover {
        background-color: {{bg_button}};
        color: {{text_primary}};
    }
    QPushButton[variant="crumb"][current="true"] {
        color: {{text_primary}};
        font-weight: 600;
    }
    QLineEdit {
        background-color: {{bg_input}};
        color: {{text_primary}};
        border: 1px solid {{border}};
        border-radius: 9px;
        padding: 5px 11px;
        font-size: 12.5px;
        font-weight: 400;
        selection-background-color: {{accent}};
        selection-color: {{accent_text}};
    }
    QLineEdit:hover {
        border-color: {{border_strong}};
    }
    QLineEdit:focus {
        border-color: {{accent}};
    }
    QComboBox {
        background-color: {{bg_input}};
        color: {{text_primary}};
        border: 1px solid {{border}};
        border-radius: 9px;
        padding: 5px 28px 5px 11px;
        font-size: 12.5px;
        font-weight: 500;
        min-height: 20px;
    }
    QComboBox:hover {
        border-color: {{border_strong}};
    }
    QComboBox:focus {
        border-color: {{accent}};
    }
    QComboBox::drop-down {
        border: none;
        width: 24px;
    }
    QComboBox::down-arrow {
        image: url("{{chevron_svg}}");
        width: 12px;
        height: 12px;
    }
    QComboBox QAbstractItemView {
        background-color: {{bg_menu}};
        color: {{text_primary}};
        border: 1px solid {{border}};
        border-radius: 10px;
        padding: 4px;
        outline: none;
        selection-background-color: {{accent_soft}};
        selection-color: {{text_primary}};
    }
    QTreeWidget {
        background-color: transparent;
        border: none;
        outline: none;
        padding: 2px 0px;
        font-size: 12.5px;
        font-weight: 500;
        show-decoration-selected: 0;
    }
    QTreeWidget::item {
        height: 28px;
        padding: 2px 7px;
        border-radius: 8px;
        color: {{text_primary}};
    }
    QTreeWidget::item:hover {
        background-color: {{bg_button}};
    }
    QTreeWidget::item:selected {
        background-color: {{bg_chip}};
        color: {{text_primary}};
        border: none;
    }
    QTreeWidget::branch:selected {
        background-color: transparent;
    }
    QListView#AssetGridView {
        background-color: {{bg_app}};
        border: none;
        outline: none;
        padding: 8px;
    }
    QProgressBar {
        background-color: {{bg_input}};
        border: 1px solid {{border_subtle}};
        border-radius: 5px;
    }
    QProgressBar::chunk {
        background-color: {{accent}};
        border-radius: 4px;
    }
    QMenu {
        background-color: {{bg_menu}};
        color: {{text_primary}};
        border: 1px solid {{border}};
        border-radius: 10px;
        padding: 6px;
    }
    QMenu::item {
        padding: 6px 24px 6px 12px;
        border-radius: 7px;
        font-size: 12.5px;
        font-weight: 500;
    }
    QMenu::item:selected {
        background-color: {{accent_soft}};
        color: {{text_primary}};
    }
    QMenu::item:disabled {
        color: {{text_disabled}};
    }
    QMenu::separator {
        height: 1px;
        background: {{border_subtle}};
        margin: 5px 8px;
    }
    QSlider::groove:horizontal {
        background: {{border}};
        height: 4px;
        border-radius: 2px;
    }
    QSlider::sub-page:horizontal {
        background: {{accent}};
        height: 4px;
        border-radius: 2px;
    }
    QSlider::handle:horizontal {
        background: {{accent}};
        border: 2px solid {{bg_surface}};
        width: 14px;
        height: 14px;
        margin: -6px 0;
        border-radius: 7px;
    }
    QSlider::handle:horizontal:hover {
        background: {{accent_hover}};
    }
    QCheckBox {
        spacing: 9px;
        font-size: 12.5px;
        font-weight: 400;
        color: {{text_primary}};
    }
    QCheckBox::indicator {
        width: 16px;
        height: 16px;
        border-radius: 5px;
        border: 1px solid {{border_strong}};
        background-color: {{bg_input}};
    }
    QCheckBox::indicator:hover {
        border-color: {{accent}};
    }
    QCheckBox::indicator:checked {
        background-color: {{accent}};
        border-color: {{accent}};
        image: url("{{check_svg}}");
    }
    QScrollArea {
        background: transparent;
        border: none;
    }
    QScrollArea > QWidget > QWidget {
        background: transparent;
    }
    QWidget#ScrollContent {
        background: transparent;
    }
    QScrollBar:vertical {
        background: transparent;
        width: 10px;
        margin: 2px;
    }
    QScrollBar::handle:vertical {
        background: {{scrollbar_thumb}};
        min-height: 28px;
        border-radius: 3px;
    }
    QScrollBar::handle:vertical:hover {
        background: {{scrollbar_hover}};
    }
    QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical,
    QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical {
        background: transparent;
        height: 0px;
    }
    QScrollBar:horizontal {
        background: transparent;
        height: 10px;
        margin: 2px;
    }
    QScrollBar::handle:horizontal {
        background: {{scrollbar_thumb}};
        min-width: 28px;
        border-radius: 3px;
    }
    QScrollBar::handle:horizontal:hover {
        background: {{scrollbar_hover}};
    }
    QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal,
    QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal {
        background: transparent;
        width: 0px;
    }
    QToolTip {
        background-color: {{bg_menu}};
        color: {{text_primary}};
        border: 1px solid {{border}};
        border-radius: 8px;
        padding: 6px 10px;
        font-size: 12px;
        font-weight: 400;
    }

    /* ---------- dialogs: rounded card chrome (see dialog_chrome.cpp) ---------- */
    QDialog[chrome="true"] {
        background: transparent;
    }
    QWidget#ChromeHeader {
        background: transparent;
    }
    QLabel#ChromeTitle {
        font-size: 13.5px;
        font-weight: 600;
        color: {{text_primary}};
    }
    QToolButton#ChromeClose {
        background: transparent;
        border: 1px solid transparent;
        border-radius: 9px;
        padding: 0px;
        min-width: 0px;
        min-height: 0px;
    }
    QToolButton#ChromeClose:hover {
        background-color: {{danger_soft}};
        border-color: {{danger}};
    }
    QToolButton#ChromeClose:pressed {
        background-color: {{danger}};
    }
    QSizeGrip#ChromeGrip {
        background: transparent;
    }
    QPushButton[variant="primary"]:disabled {
        background-color: {{bg_button}};
        color: {{text_disabled}};
        border-color: {{border_subtle}};
    }
    QFrame#Card {
        background-color: {{bg_surface}};
        border: 1px solid {{border_subtle}};
        border-radius: 12px;
    }
    QFrame#Card:hover {
        border-color: {{border}};
    }
    QLabel[role="pill-ok"], QLabel[role="pill-warn"], QLabel[role="pill-idle"] {
        border-radius: 10px;
        padding: 2px 9px;
        font-size: 11.5px;
        font-weight: 600;
    }
    QLabel[role="pill-ok"] { background-color: {{workspace_bg}}; color: {{workspace_fg}}; border: 1px solid {{workspace_border}}; }
    QLabel[role="pill-warn"] { background-color: {{source_bg}}; color: {{source_fg}}; border: 1px solid {{source_border}}; }
    QLabel[role="pill-idle"] { background-color: {{bg_chip}}; color: {{text_secondary}}; border: 1px solid {{border_subtle}}; }
    QLabel[role="dialog-title"] {
        font-size: 18px;
        font-weight: 600;
        color: {{text_primary}};
    }
    /* ---------- prompts and progress (prompt_dialogs.cpp) ---------- */
    QLabel#PromptHeadline {
        font-size: 15px;
        font-weight: 600;
        color: {{text_primary}};
    }
    QLabel#ProgressPercent {
        font-family: {{mono_stack}};
        font-size: 12px;
        font-weight: 600;
        color: {{accent}};
    }
    QProgressBar[slim="true"] {
        min-height: 8px;
        max-height: 8px;
        border: none;
        border-radius: 4px;
        background-color: {{bg_input}};
    }
    QProgressBar[slim="true"]::chunk {
        border-radius: 4px;
        background-color: {{accent}};
    }
    /* "+ Add to collection" style: a dashed chip that reads as an action, not as content. */
    QPushButton[variant="add-chip"] {
        background-color: transparent;
        color: {{text_secondary}};
        border: 1px dashed {{border}};
        border-radius: 12px;
        padding: 3px 11px;
        font-size: 11.5px;
        font-weight: 500;
    }
    QPushButton[variant="add-chip"]:hover {
        color: {{accent}};
        border-color: {{accent_border}};
        background-color: {{accent_soft}};
    }
)QSS") +
                  QStringLiteral(R"QSS(
    QPushButton[variant="add-chip"]:disabled {
        color: {{text_disabled}};
        border-color: {{border_subtle}};
    }
    QPushButton[variant="add-chip"]::menu-indicator {
        width: 0px;
    }
    /* Breadcrumb path in the online-drive browser: clickable segments, current one bright. */
    QToolButton#Crumb {
        background: transparent;
        border: 1px solid transparent;
        border-radius: 7px;
        padding: 3px 6px;
        color: {{text_secondary}};
        font-size: 12.5px;
    }
    QToolButton#Crumb:hover {
        background-color: {{bg_button_hover}};
        color: {{text_primary}};
    }
    QToolButton#Crumb[current="true"] {
        color: {{text_primary}};
        font-weight: 600;
    }
    QToolButton#Crumb::menu-indicator {
        width: 0px;
    }
    QLabel#CrumbSep {
        color: {{text_muted}};
        padding: 0px 1px;
    }
    QFrame#Crumbs {
        background-color: {{bg_input}};
        border: 1px solid {{border_subtle}};
        border-radius: 10px;
    }
    QListWidget, QTableWidget, QTreeWidget[boxed="true"], QPlainTextEdit, QTextEdit {
        background-color: {{bg_input}};
        border: 1px solid {{border_subtle}};
        border-radius: 10px;
        padding: 4px;
        outline: none;
        selection-background-color: {{accent_soft}};
        selection-color: {{text_primary}};
    }
    QListWidget::item {
        border-radius: 8px;
        padding: 4px;
    }
    QListWidget::item:hover {
        background-color: {{bg_card_hover}};
    }
    QListWidget::item:selected {
        background-color: {{accent_soft}};
        border: 1px solid {{accent_border}};
        color: {{text_primary}};
    }
    QHeaderView {
        background: transparent;
        border: none;
    }
    QHeaderView::section {
        background-color: transparent;
        color: {{text_muted}};
        border: none;
        border-bottom: 1px solid {{border_subtle}};
        padding: 6px 8px;
        font-size: 11.5px;
        font-weight: 600;
    }
    QTableWidget {
        gridline-color: {{border_subtle}};
    }
    QRadioButton {
        spacing: 8px;
        outline: none;
    }
    QRadioButton::indicator {
        width: 16px;
        height: 16px;
        border-radius: 9px;
        border: 1px solid {{border_strong}};
        background-color: {{bg_input}};
    }
    QRadioButton::indicator:hover {
        border-color: {{accent}};
    }
    QRadioButton::indicator:checked {
        border: 1px solid {{accent}};
        background-color: qradialgradient(cx:0.5, cy:0.5, radius:0.5, fx:0.5, fy:0.5, stop:0 {{accent_text}}, stop:0.34 {{accent_text}},
                                          stop:0.42 {{accent}}, stop:1 {{accent}});
    }
    QCheckBox {
        spacing: 8px;
        outline: none;
    }
    QSpinBox, QDoubleSpinBox {
        background-color: {{bg_input}};
        border: 1px solid {{border_subtle}};
        border-radius: 8px;
        padding: 4px 6px;
        min-height: 22px;
    }
    QSpinBox:focus, QDoubleSpinBox:focus {
        border-color: {{accent}};
    }
)QSS");

    qss.replace(QStringLiteral("{{font_stack}}"), font_stack);
    qss.replace(QStringLiteral("{{mono_stack}}"), mono_stack);
    qss.replace(QStringLiteral("{{check_svg}}"), check_svg);
    qss.replace(QStringLiteral("{{pixel_family}}"), pixelFontFamily());
    qss.replace(QStringLiteral("{{accent_link}}"), t.accent);
    qss.replace(QStringLiteral("{{chevron_svg}}"), chevron_svg);
    qss.replace(QStringLiteral("{{accent}}"), t.accent);
    qss.replace(QStringLiteral("{{accent_hover}}"), t.accent_hover);
    qss.replace(QStringLiteral("{{accent_pressed}}"), t.accent_pressed);
    qss.replace(QStringLiteral("{{accent_soft}}"), t.accent_soft);
    qss.replace(QStringLiteral("{{accent_border}}"), t.accent_border);
    qss.replace(QStringLiteral("{{accent_text}}"), t.accent_text);
    qss.replace(QStringLiteral("{{bg_app}}"), t.bg_app);
    qss.replace(QStringLiteral("{{bg_header}}"), t.bg_header);
    qss.replace(QStringLiteral("{{bg_panel}}"), t.bg_panel);
    qss.replace(QStringLiteral("{{bg_surface}}"), t.bg_surface);
    qss.replace(QStringLiteral("{{bg_surface_alt}}"), t.bg_surface_alt);
    qss.replace(QStringLiteral("{{bg_input}}"), t.bg_input);
    qss.replace(QStringLiteral("{{bg_card_hover}}"), t.bg_card_hover);
    qss.replace(QStringLiteral("{{bg_button}}"), t.bg_button);
    qss.replace(QStringLiteral("{{bg_button_hover}}"), t.bg_button_hover);
    qss.replace(QStringLiteral("{{bg_button_pressed}}"), t.bg_button_pressed);
    qss.replace(QStringLiteral("{{bg_menu}}"), t.bg_menu);
    qss.replace(QStringLiteral("{{bg_chip}}"), t.bg_chip);
    qss.replace(QStringLiteral("{{bg_chip_hover}}"), t.bg_chip_hover);
    qss.replace(QStringLiteral("{{border}}"), t.border);
    qss.replace(QStringLiteral("{{border_subtle}}"), t.border_subtle);
    qss.replace(QStringLiteral("{{border_strong}}"), t.border_strong);
    qss.replace(QStringLiteral("{{text_primary}}"), t.text_primary);
    qss.replace(QStringLiteral("{{text_secondary}}"), t.text_secondary);
    qss.replace(QStringLiteral("{{text_muted}}"), t.text_muted);
    qss.replace(QStringLiteral("{{text_disabled}}"), t.text_disabled);
    qss.replace(QStringLiteral("{{source_bg}}"), t.source_bg);
    qss.replace(QStringLiteral("{{source_fg}}"), t.source_fg);
    qss.replace(QStringLiteral("{{source_border}}"), t.source_border);
    qss.replace(QStringLiteral("{{workspace_bg}}"), t.workspace_bg);
    qss.replace(QStringLiteral("{{workspace_fg}}"), t.workspace_fg);
    qss.replace(QStringLiteral("{{workspace_border}}"), t.workspace_border);
    qss.replace(QStringLiteral("{{danger}}"), t.danger);
    qss.replace(QStringLiteral("{{danger_soft}}"), t.danger_soft);
    qss.replace(QStringLiteral("{{scrollbar_thumb}}"), t.scrollbar_thumb);
    qss.replace(QStringLiteral("{{scrollbar_hover}}"), t.scrollbar_hover);
    return qss;
}

bool isReducedMotionActive(const UserPreferences& prefs) noexcept {
    return prefs.reduced_motion || platform::isWindowsReducedMotionEnabled();
}

}  // namespace iao::ui
