#pragma once

#include <QColor>
#include <QIcon>
#include <QPainter>
#include <QPixmap>
#include <QRectF>
#include <QString>

namespace iao::ui {

// Renders 2x HiDPI crisp vector icons with bounded LRU pixmap cache (all 27 RC6.2 icons + eye_off)
QPixmap renderIconPixmap(const QString& name, int size, const QString& color_hex);
QIcon renderIcon(const QString& name, int size, const QString& color_hex);

// Official raster application icon helper
QIcon officialAppIcon();

// Alpha checkerboard renderer matching ui_v09/artwork.py
void drawCheckerboard(
    QPainter* painter,
    const QRectF& rect,
    const QColor& color_a,
    const QColor& color_b,
    int cell_size = 10);

}  // namespace iao::ui
