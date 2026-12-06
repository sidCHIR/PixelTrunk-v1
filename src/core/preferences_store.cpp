#include "core/preferences_store.hpp"
#include "platform/windows_platform.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>

namespace iao {

namespace {

bool isValidThemeMode(std::string_view m) noexcept {
    return m == "dark" || m == "black" || m == "light" || m == "system";
}

bool isValidAccentKey(std::string_view a) noexcept {
    return a == "lime" || a == "signal" || a == "sky" || a == "pink" ||
           a == "cobalt" || a == "teal" || a == "violet" ||
           a == "emerald" || a == "amber" || a == "rose";
}

}  // namespace

UserPreferences UserPreferences::normalized() const {
    UserPreferences out = *this;
    if (!isValidThemeMode(out.theme_mode)) {
        out.theme_mode = "dark";
    }
    if (!isValidAccentKey(out.accent_key)) {
        out.accent_key = "lime";
    }
    if (out.path_display != "full" && out.path_display != "relative" && out.path_display != "both") {
        out.path_display = "both";
    }
    // The v1.x switch and the v2 three-way setting stay consistent; the old switch wins when on.
    if (out.display_relative_paths_in_inspector) {
        out.path_display = "relative";
    } else if (out.path_display == "relative") {
        out.display_relative_paths_in_inspector = true;
    }
    out.thumbnail_size = std::clamp(out.thumbnail_size, 96, 232);
    if (out.splitter_sizes.has_value()) {
        const auto& s = *out.splitter_sizes;
        if (s[0] <= 0 || s[1] <= 0 || s[2] <= 0) {
            out.splitter_sizes.reset();
        }
    }
    return out;
}

PreferencesStore::PreferencesStore(std::wstring file_path) {
    if (file_path.empty()) {
        path_ = platform::defaultNativeDataDirectory() + platform::nat(L"\\preferences_v09.json");
    } else {
        path_ = platform::normalizeSeparators(file_path);
    }
    load();
}

UserPreferences PreferencesStore::load() {
    QFile file(QString::fromStdWString(path_));
    if (!file.exists() || !file.open(QIODevice::ReadOnly)) {
        prefs_ = UserPreferences{}.normalized();
        return prefs_;
    }
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
    file.close();
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        prefs_ = UserPreferences{}.normalized();
        return prefs_;
    }

    const QJsonObject obj = doc.object();
    UserPreferences merged;
    merged.theme_mode = obj.value(QStringLiteral("theme_mode")).toString(QStringLiteral("dark")).toStdString();
    merged.accent_key = obj.value(QStringLiteral("accent_key")).toString(QStringLiteral("cobalt")).toStdString();
    merged.thumbnail_size = obj.value(QStringLiteral("thumbnail_size")).toInt(156);
    merged.show_format_badges = obj.value(QStringLiteral("show_format_badges")).toBool(true);
    merged.show_dimensions_on_card = obj.value(QStringLiteral("show_dimensions_on_card")).toBool(true);
    merged.show_checkerboard_cards = obj.value(QStringLiteral("show_checkerboard_cards")).toBool(true);
    merged.show_checkerboard_inspector = obj.value(QStringLiteral("show_checkerboard_inspector")).toBool(true);
    merged.display_relative_paths_in_inspector =
        obj.value(QStringLiteral("display_relative_paths_in_inspector")).toBool(false);
    merged.reduced_motion = obj.value(QStringLiteral("reduced_motion")).toBool(false);
    if (obj.contains(QStringLiteral("path_display"))) {
        merged.path_display = obj.value(QStringLiteral("path_display")).toString().toStdString();
    } else {
        // v1.x files only had the relative-path switch.
        merged.path_display = merged.display_relative_paths_in_inspector ? "relative" : "full";
    }
    merged.show_file_size = obj.value(QStringLiteral("show_file_size")).toBool(true);
    merged.show_file_dates = obj.value(QStringLiteral("show_file_dates")).toBool(true);
    merged.show_file_hash = obj.value(QStringLiteral("show_file_hash")).toBool(false);

    const QJsonValue sp_val = obj.value(QStringLiteral("splitter_sizes"));
    if (sp_val.isArray()) {
        const QJsonArray arr = sp_val.toArray();
        if (arr.size() == 3 && arr[0].isDouble() && arr[1].isDouble() && arr[2].isDouble()) {
            const int a = arr[0].toInt();
            const int b = arr[1].toInt();
            const int c = arr[2].toInt();
            if (a > 0 && b > 0 && c > 0) {
                merged.splitter_sizes = std::array<int, 3>{a, b, c};
            }
        }
    }

    prefs_ = merged.normalized();
    return prefs_;
}

bool PreferencesStore::save(const UserPreferences& prefs, std::string* error_out) {
    prefs_ = prefs.normalized();
    return save(error_out);
}

bool PreferencesStore::save(std::string* error_out) {
    prefs_ = prefs_.normalized();
    QJsonObject obj;
    obj.insert(QStringLiteral("version"), 1);
    obj.insert(QStringLiteral("theme_mode"), QString::fromStdString(prefs_.theme_mode));
    obj.insert(QStringLiteral("accent_key"), QString::fromStdString(prefs_.accent_key));
    obj.insert(QStringLiteral("thumbnail_size"), prefs_.thumbnail_size);
    obj.insert(QStringLiteral("show_format_badges"), prefs_.show_format_badges);
    obj.insert(QStringLiteral("show_dimensions_on_card"), prefs_.show_dimensions_on_card);
    obj.insert(QStringLiteral("show_checkerboard_cards"), prefs_.show_checkerboard_cards);
    obj.insert(QStringLiteral("show_checkerboard_inspector"), prefs_.show_checkerboard_inspector);
    obj.insert(QStringLiteral("display_relative_paths_in_inspector"), prefs_.display_relative_paths_in_inspector);
    obj.insert(QStringLiteral("reduced_motion"), prefs_.reduced_motion);
    obj.insert(QStringLiteral("path_display"), QString::fromStdString(prefs_.path_display));
    obj.insert(QStringLiteral("show_file_size"), prefs_.show_file_size);
    obj.insert(QStringLiteral("show_file_dates"), prefs_.show_file_dates);
    obj.insert(QStringLiteral("show_file_hash"), prefs_.show_file_hash);
    if (prefs_.splitter_sizes.has_value()) {
        QJsonArray arr;
        for (int v : *prefs_.splitter_sizes) arr.append(v);
        obj.insert(QStringLiteral("splitter_sizes"), arr);
    } else {
        obj.insert(QStringLiteral("splitter_sizes"), QJsonValue::Null);
    }

    const QByteArray payload = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    return platform::atomicWriteFile(path_, std::string_view(payload.constData(), static_cast<std::size_t>(payload.size())), error_out);
}

}  // namespace iao
