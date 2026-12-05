#include "core/font_preview.hpp"
#include "platform/windows_platform.hpp"

#include <QFile>
#include <QPainter>
#include <QPainterPath>
#include <QRawFont>

#include <algorithm>

namespace iao {

namespace {

QByteArray readFont(const std::wstring& path, std::string* err) {
    QFile f(QString::fromStdWString(platform::toExtendedPath(path)));
    if (!f.open(QIODevice::ReadOnly) || f.size() > 64LL * 1024 * 1024) {
        if (err) *err = "Cannot open the font file.";
        return {};
    }
    return f.readAll();
}

// Draws text glyph by glyph from the raw font (no installation, no system font fallback).
QImage drawText(const QRawFont& font, const QString& text, int px, QColor color, QString* missing) {
    QRawFont f = font;
    f.setPixelSize(px);
    QString shown;
    QString miss;
    for (const QChar ch : text) {
        if (ch.isSpace() || f.supportsCharacter(ch)) {
            shown += ch;
        } else {
            shown += QChar(0x25A1);
            if (!miss.contains(ch)) miss += ch;
        }
    }
    if (missing) *missing = miss;
    const QList<quint32> glyphs = f.glyphIndexesForString(shown);
    const QList<QPointF> adv = f.advancesForGlyphIndexes(glyphs);
    qreal width = 0;
    for (const auto& a : adv) width += a.x();
    const int W = std::max(8, static_cast<int>(width) + 4), H = std::max(8, static_cast<int>(f.ascent() + f.descent()) + 4);
    QImage img(W, H, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(color);
    qreal x = 2;
    for (int i = 0; i < glyphs.size(); ++i) {
        QPainterPath path = f.pathForGlyph(glyphs[i]);
        path.translate(x, 2 + f.ascent());
        p.drawPath(path);
        x += adv[i].x();
    }
    return img;
}

}  // namespace

bool isFontExtension(std::wstring_view ext) noexcept {
    std::wstring e(ext);
    std::transform(e.begin(), e.end(), e.begin(), ::towlower);
    return e == L".ttf" || e == L".otf";
}

bool readFontInfo(const std::wstring& path, FontInfo* out, std::string* err) {
    const QByteArray data = readFont(path, err);
    if (data.isEmpty()) return false;
    QRawFont f(data, 16);
    if (!f.isValid()) {
        if (err) *err = "Not a valid TrueType/OpenType font.";
        return false;
    }
    out->family = f.familyName();
    out->style = f.styleName();
    int count = 0;
    for (char32_t c = 0x20; c < 0x2FFF; ++c) {
        if (f.supportsCharacter(c)) ++count;
    }
    out->glyph_count = count;
    return true;
}

QImage renderFontThumbnail(const std::wstring& path, int size_px, QColor color, std::string* err) {
    const QByteArray data = readFont(path, err);
    if (data.isEmpty()) return {};
    QRawFont f(data, size_px * 0.5);
    if (!f.isValid()) {
        if (err) *err = "Not a valid TrueType/OpenType font.";
        return {};
    }
    const QImage aa = drawText(f, QStringLiteral("Aa"), std::max(12, size_px / 2), color, nullptr);
    QImage img(size_px, size_px, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    QPainter p(&img);
    const QImage scaled = aa.width() > size_px - 8 ? aa.scaledToWidth(size_px - 8, Qt::SmoothTransformation) : aa;
    p.drawImage((size_px - scaled.width()) / 2, (size_px - scaled.height()) / 2 - size_px / 10, scaled);
    const QImage name = drawText(f, f.familyName().left(18), std::max(8, size_px / 12), color, nullptr);
    const QImage nm = name.width() > size_px - 8 ? name.scaledToWidth(size_px - 8, Qt::SmoothTransformation) : name;
    p.drawImage((size_px - nm.width()) / 2, size_px - nm.height() - size_px / 12, nm);
    return img;
}

QImage renderFontSample(const std::wstring& path, const QString& text, int pixel_size, QColor color, QString* missing) {
    const QByteArray data = readFont(path, nullptr);
    if (data.isEmpty()) return {};
    QRawFont f(data, pixel_size);
    if (!f.isValid()) return {};
    return drawText(f, text, pixel_size, color, missing);
}

}  // namespace iao
