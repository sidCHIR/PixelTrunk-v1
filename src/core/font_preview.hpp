#pragma once

#include <QImage>
#include <QString>

#include <string>
#include <vector>

namespace iao {

struct FontInfo {
    QString family;
    QString style;
    int glyph_count = 0;
};

bool isFontExtension(std::wstring_view ext_lower_with_dot) noexcept;
// Reads the family/style of a TTF/OTF without installing it.
bool readFontInfo(const std::wstring& path, FontInfo* out, std::string* error_out = nullptr);
// "Aa" specimen thumbnail.
QImage renderFontThumbnail(const std::wstring& path, int size_px, QColor color, std::string* error_out = nullptr);
// Renders `text` at `pixel_size`; characters the font lacks are listed in `missing`.
QImage renderFontSample(const std::wstring& path, const QString& text, int pixel_size, QColor color, QString* missing = nullptr);

}  // namespace iao
