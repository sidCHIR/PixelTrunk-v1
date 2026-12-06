#include "ui/icons.hpp"

#include <QPainterPath>
#include <QPen>

#include <algorithm>
#include <cmath>
#include <list>
#include <mutex>
#include <numbers>
#include <unordered_map>

// Must be called at global namespace scope so static library resources.qrc is never stripped by /OPT:REF
static void ensureIaoResourcesRegistered() {
    static const bool registered = []() {
        Q_INIT_RESOURCE(resources);
        return true;
    }();
    (void)registered;
}

namespace iao::ui {

namespace {

QPainterPath softFolderPath(double s, double right_inset, double bottom_inset) {
    const double left = 1.7;
    const double right = s - right_inset;
    const double top = 3.8;
    const double mid = 5.6;
    const double bottom = s - bottom_inset;
    const double r = 1.8;

    QPainterPath p;
    p.moveTo(left + r, top);
    p.lineTo(5.6, top);
    p.quadTo(6.5, top, 7.1, top + 0.9);
    p.lineTo(7.7, mid);
    p.lineTo(right - r, mid);
    p.quadTo(right, mid, right, mid + r);
    p.lineTo(right, bottom - r);
    p.quadTo(right, bottom, right - r, bottom);
    p.lineTo(left + r, bottom);
    p.quadTo(left, bottom, left, bottom - r);
    p.lineTo(left, top + r);
    p.quadTo(left, top, left + r, top);
    p.closeSubpath();
    return p;
}

QPainterPath softShieldPath(double cx, double cy, double rx, double ry) {
    QPainterPath p;
    p.moveTo(cx, cy - ry);
    p.quadTo(cx + rx * 0.6, cy - ry * 0.72, cx + rx, cy - ry * 0.56);
    p.quadTo(cx + rx * 0.95, cy + ry * 0.42, cx, cy + ry);
    p.quadTo(cx - rx * 0.95, cy + ry * 0.42, cx - rx, cy - ry * 0.56);
    p.quadTo(cx - rx * 0.6, cy - ry * 0.72, cx, cy - ry);
    p.closeSubpath();
    return p;
}

QPainterPath softStarPath(double cx, double cy, double r_out, double r_in) {
    QPointF pts[10];
    for (int i = 0; i < 10; ++i) {
        const double angle = (-90.0 + i * 36.0) * (std::numbers::pi / 180.0);
        const double r = (i % 2 == 0) ? r_out : r_in;
        pts[i] = QPointF(cx + r * std::cos(angle), cy + r * std::sin(angle));
    }
    QPainterPath p;
    for (int i = 0; i < 10; ++i) {
        const QPointF& prev = pts[(i + 9) % 10];
        const QPointF& curr = pts[i];
        const QPointF& next = pts[(i + 1) % 10];
        const QPointF start = 0.78 * curr + 0.22 * prev;
        const QPointF end = 0.78 * curr + 0.22 * next;
        if (i == 0) {
            p.moveTo(start);
        } else {
            p.lineTo(start);
        }
        p.quadTo(curr, end);
    }
    p.closeSubpath();
    return p;
}

struct IconCacheEntry {
    QString key;
    QPixmap pixmap;
};

std::mutex g_icon_mutex;
std::list<IconCacheEntry> g_icon_lru;
std::unordered_map<std::string, std::list<IconCacheEntry>::iterator> g_icon_map;
constexpr std::size_t kMaxCachedIcons = 384;

}  // namespace

QPixmap renderIconPixmap(const QString& name, int size, const QString& color_hex) {
    if (size <= 0) size = 16;
    const QString cache_qkey = QStringLiteral("%1|%2|%3").arg(name).arg(size).arg(color_hex);
    const std::string cache_skey = cache_qkey.toStdString();

    {
        std::lock_guard lk(g_icon_mutex);
        auto it = g_icon_map.find(cache_skey);
        if (it != g_icon_map.end()) {
            g_icon_lru.splice(g_icon_lru.begin(), g_icon_lru, it->second);
            return it->second->pixmap;
        }
    }

    QPixmap pm(size * 2, size * 2);
    pm.setDevicePixelRatio(2.0);
    pm.fill(Qt::transparent);

    QPainter painter(&pm);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const double s = static_cast<double>(size);
    const QColor c(color_hex);
    const double stroke_w = std::clamp(s * 0.10, 1.35, 1.75);
    QPen default_pen(c, stroke_w, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    painter.setPen(default_pen);
    painter.setBrush(Qt::NoBrush);

    if (name == QStringLiteral("logo")) {
        painter.setPen(Qt::NoPen);
        const double gap = 0.10 * s;
        const double pad = 0.10 * s;
        const double cell = (s - 2.0 * pad - gap) / 2.0;
        const double r = 0.34 * cell;
        painter.setBrush(c);
        painter.drawRoundedRect(QRectF(pad, pad, cell, cell), r, r);
        painter.setBrush(c.lighter(122));
        painter.drawRoundedRect(QRectF(pad + cell + gap, pad, cell, cell), r, r);
        QColor c_bl = c;
        c_bl.setAlpha(180);
        painter.setBrush(c_bl);
        painter.drawRoundedRect(QRectF(pad, pad + cell + gap, cell, cell), r, r);
        painter.setBrush(c);
        painter.drawRoundedRect(QRectF(pad + cell + gap, pad + cell + gap, cell, cell), r, r);
    } else if (name == QStringLiteral("folder")) {
        QColor fill = c;
        fill.setAlpha(34);
        painter.setBrush(fill);
        painter.drawPath(softFolderPath(s, 1.6, 2.2));
    } else if (name == QStringLiteral("source_folder")) {
        QColor fill = c;
        fill.setAlpha(30);
        painter.setBrush(fill);
        painter.drawPath(softFolderPath(s, 2.2, 2.8));
        painter.setBrush(c);
        painter.setPen(QPen(c.darker(145), 0.9, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawPath(softShieldPath(s - 4.3, s - 4.5, 3.0, 3.2));
    } else if (name == QStringLiteral("workspace")) {
        painter.drawRoundedRect(QRectF(2.1, 2.5, s - 4.2, s - 5.0), 3.0, 3.0);
        painter.drawLine(QPointF(2.3, 6.2), QPointF(s - 2.3, 6.2));
        painter.drawLine(QPointF(0.46 * s, 6.2), QPointF(0.46 * s, s - 2.7));
    } else if (name == QStringLiteral("shield")) {
        QColor fill = c;
        fill.setAlpha(36);
        painter.setBrush(fill);
        painter.drawPath(softShieldPath(s / 2.0, 0.50 * s, 0.34 * s, 0.39 * s));
    } else if (name == QStringLiteral("star") || name == QStringLiteral("star_filled")) {
        if (name == QStringLiteral("star_filled")) {
            painter.setBrush(c);
        }
        painter.drawPath(softStarPath(s / 2.0, s / 2.0 + 0.25, 0.41 * s, 0.20 * s));
    } else if (name == QStringLiteral("grid")) {
        const double gap = 2.2;
        const double pad = 2.4;
        const double box = (s - 2.0 * pad - gap) / 2.0;
        const double r = 1.9;
        painter.drawRoundedRect(QRectF(pad, pad, box, box), r, r);
        painter.drawRoundedRect(QRectF(pad + box + gap, pad, box, box), r, r);
        painter.drawRoundedRect(QRectF(pad, pad + box + gap, box, box), r, r);
        painter.drawRoundedRect(QRectF(pad + box + gap, pad + box + gap, box, box), r, r);
    } else if (name == QStringLiteral("collection")) {
        QColor fill = c;
        fill.setAlpha(34);
        painter.setBrush(fill);
        painter.drawRoundedRect(QRectF(2.2, 5.4, s - 4.4, s - 7.6), 2.6, 2.6);
        painter.setBrush(Qt::NoBrush);
        painter.drawLine(QPointF(4.2, 3.1), QPointF(s - 4.2, 3.1));
    } else if (name == QStringLiteral("tag")) {
        QPainterPath p;
        p.moveTo(4.0, 2.4);
        p.lineTo(7.8, 2.4);
        p.quadTo(8.8, 2.4, 9.5, 3.1);
        p.lineTo(s - 2.6, s - 8.5);
        p.quadTo(s - 1.9, s - 7.8, s - 2.6, s - 7.1);
        p.lineTo(s - 7.1, s - 2.6);
        p.quadTo(s - 7.8, s - 1.9, s - 8.5, s - 2.6);
        p.lineTo(3.1, 9.5);
        p.quadTo(2.4, 8.8, 2.4, 7.8);
        p.lineTo(2.4, 4.0);
        p.quadTo(2.4, 2.4, 4.0, 2.4);
        p.closeSubpath();
        painter.drawPath(p);
        painter.setPen(Qt::NoPen);
        painter.setBrush(c);
        painter.drawEllipse(QPointF(5.4, 5.4), 1.15, 1.15);
    } else if (name == QStringLiteral("bookmark")) {
        QPainterPath p;
        p.moveTo(4.0, 3.8);
        p.quadTo(4.0, 2.2, 5.6, 2.2);
        p.lineTo(s - 5.6, 2.2);
        p.quadTo(s - 4.0, 2.2, s - 4.0, 3.8);
        p.lineTo(s - 4.0, s - 2.4);
        p.lineTo(s / 2.0, s - 5.3);
        p.lineTo(4.0, s - 2.4);
        p.closeSubpath();
        painter.drawPath(p);
    } else if (name == QStringLiteral("cloud")) {
        QPainterPath p;
        p.moveTo(0.27 * s, 0.76 * s);
        p.cubicTo(0.08 * s, 0.76 * s, 0.07 * s, 0.50 * s, 0.25 * s, 0.48 * s);
        p.cubicTo(0.27 * s, 0.26 * s, 0.56 * s, 0.20 * s, 0.64 * s, 0.40 * s);
        p.cubicTo(0.84 * s, 0.34 * s, 0.97 * s, 0.56 * s, 0.86 * s, 0.70 * s);
        p.cubicTo(0.83 * s, 0.74 * s, 0.79 * s, 0.76 * s, 0.74 * s, 0.76 * s);
        p.closeSubpath();
        painter.drawPath(p);
    } else if (name == QStringLiteral("pulse")) {
        QPainterPath p;
        p.moveTo(0.08 * s, 0.55 * s);
        p.lineTo(0.30 * s, 0.55 * s);
        p.lineTo(0.42 * s, 0.25 * s);
        p.lineTo(0.58 * s, 0.82 * s);
        p.lineTo(0.70 * s, 0.55 * s);
        p.lineTo(0.92 * s, 0.55 * s);
        painter.drawPath(p);
    } else if (name == QStringLiteral("play")) {
        QPainterPath p;
        p.moveTo(0.32 * s, 0.20 * s);
        p.lineTo(0.80 * s, 0.50 * s);
        p.lineTo(0.32 * s, 0.80 * s);
        p.closeSubpath();
        painter.setBrush(c);
        painter.drawPath(p);
    } else if (name == QStringLiteral("pause")) {
        painter.setBrush(c);
        painter.setPen(Qt::NoPen);
        painter.drawRoundedRect(QRectF(0.26 * s, 0.20 * s, 0.16 * s, 0.60 * s), 1.0, 1.0);
        painter.drawRoundedRect(QRectF(0.58 * s, 0.20 * s, 0.16 * s, 0.60 * s), 1.0, 1.0);
    } else if (name == QStringLiteral("compare")) {
        painter.drawRoundedRect(QRectF(0.10 * s, 0.22 * s, 0.34 * s, 0.56 * s), 1.6, 1.6);
        painter.drawRoundedRect(QRectF(0.56 * s, 0.22 * s, 0.34 * s, 0.56 * s), 1.6, 1.6);
    } else if (name == QStringLiteral("export")) {
        painter.drawLine(QPointF(0.50 * s, 0.62 * s), QPointF(0.50 * s, 0.12 * s));
        painter.drawLine(QPointF(0.30 * s, 0.32 * s), QPointF(0.50 * s, 0.12 * s));
        painter.drawLine(QPointF(0.70 * s, 0.32 * s), QPointF(0.50 * s, 0.12 * s));
        QPainterPath tray;
        tray.moveTo(0.16 * s, 0.56 * s);
        tray.lineTo(0.16 * s, 0.86 * s);
        tray.lineTo(0.84 * s, 0.86 * s);
        tray.lineTo(0.84 * s, 0.56 * s);
        painter.drawPath(tray);
    } else if (name == QStringLiteral("info")) {
        painter.drawEllipse(QPointF(0.5 * s, 0.5 * s), 0.40 * s, 0.40 * s);
        painter.drawLine(QPointF(0.5 * s, 0.46 * s), QPointF(0.5 * s, 0.70 * s));
        painter.setBrush(c);
        painter.drawEllipse(QPointF(0.5 * s, 0.32 * s), 0.035 * s, 0.035 * s);
    } else if (name == QStringLiteral("search")) {
        painter.drawEllipse(QPointF(6.8, 6.8), 4.2, 4.2);
        painter.drawLine(QPointF(10.0, 10.0), QPointF(s - 2.3, s - 2.3));
    } else if (name == QStringLiteral("filter")) {
        QPainterPath p;
        p.moveTo(2.6, 3.2);
        p.lineTo(s - 2.6, 3.2);
        p.lineTo(0.61 * s, 0.54 * s);
        p.lineTo(0.61 * s, s - 2.6);
        p.lineTo(0.39 * s, s - 3.6);
        p.lineTo(0.39 * s, 0.54 * s);
        p.closeSubpath();
        painter.drawPath(p);
    } else if (name == QStringLiteral("plus")) {
        const double m = s / 2.0;
        painter.drawLine(QPointF(m, 3.3), QPointF(m, s - 3.3));
        painter.drawLine(QPointF(3.3, m), QPointF(s - 3.3, m));
    } else if (name == QStringLiteral("close")) {
        const double a = s * 0.3, b = s * 0.7;
        painter.drawLine(QPointF(a, a), QPointF(b, b));
        painter.drawLine(QPointF(b, a), QPointF(a, b));
    } else if (name == QStringLiteral("arrow_up")) {
        const double m = s / 2.0;
        painter.drawLine(QPointF(m, s * 0.8), QPointF(m, s * 0.22));
        painter.drawLine(QPointF(m, s * 0.22), QPointF(s * 0.28, s * 0.44));
        painter.drawLine(QPointF(m, s * 0.22), QPointF(s * 0.72, s * 0.44));
    } else if (name == QStringLiteral("check")) {
        painter.drawLine(QPointF(s * 0.22, s * 0.52), QPointF(s * 0.42, s * 0.72));
        painter.drawLine(QPointF(s * 0.42, s * 0.72), QPointF(s * 0.8, s * 0.3));
    } else if (name == QStringLiteral("warning")) {
        QPainterPath tri;
        tri.moveTo(s / 2.0, s * 0.14);
        tri.lineTo(s * 0.9, s * 0.84);
        tri.lineTo(s * 0.1, s * 0.84);
        tri.closeSubpath();
        painter.drawPath(tri);
        painter.drawLine(QPointF(s / 2.0, s * 0.4), QPointF(s / 2.0, s * 0.6));
        painter.drawPoint(QPointF(s / 2.0, s * 0.72));
    } else if (name == QStringLiteral("link")) {
        painter.drawLine(QPointF(s * 0.42, s * 0.58), QPointF(s * 0.74, s * 0.26));
        painter.drawLine(QPointF(s * 0.56, s * 0.24), QPointF(s * 0.76, s * 0.24));
        painter.drawLine(QPointF(s * 0.76, s * 0.24), QPointF(s * 0.76, s * 0.44));
        QPainterPath box;
        box.moveTo(s * 0.62, s * 0.56);
        box.lineTo(s * 0.62, s * 0.78);
        box.lineTo(s * 0.22, s * 0.78);
        box.lineTo(s * 0.22, s * 0.38);
        box.lineTo(s * 0.44, s * 0.38);
        painter.drawPath(box);
    } else if (name == QStringLiteral("settings")) {
        const QPointF center(s / 2.0, s / 2.0);
        painter.drawEllipse(center, 2.3, 2.3);
        painter.drawEllipse(center, 4.6, 4.6);
        for (int i = 0; i < 6; ++i) {
            const double a = (i * 60.0) * (std::numbers::pi / 180.0);
            painter.drawLine(
                QPointF(center.x() + 4.7 * std::cos(a), center.y() + 4.7 * std::sin(a)),
                QPointF(center.x() + 6.1 * std::cos(a), center.y() + 6.1 * std::sin(a)));
        }
    } else if (name == QStringLiteral("sun")) {
        const QPointF center(s / 2.0, s / 2.0);
        painter.drawEllipse(center, 2.9, 2.9);
        for (int i = 0; i < 8; ++i) {
            const double a = (i * 45.0) * (std::numbers::pi / 180.0);
            painter.drawLine(
                QPointF(center.x() + 4.8 * std::cos(a), center.y() + 4.8 * std::sin(a)),
                QPointF(center.x() + 6.1 * std::cos(a), center.y() + 6.1 * std::sin(a)));
        }
    } else if (name == QStringLiteral("moon")) {
        QPainterPath p;
        p.moveTo(10.6, 2.6);
        p.arcTo(QRectF(2.6, 2.6, 10.8, 10.8), 65.0, 225.0);
        p.quadTo(QPointF(7.3, 9.4), QPointF(10.6, 2.6));
        painter.drawPath(p);
    } else if (name == QStringLiteral("copy")) {
        painter.drawRoundedRect(QRectF(5.6, 5.6, 7.8, 8.2), 2.0, 2.0);
        QPainterPath p;
        p.moveTo(3.4, 10.2);
        p.lineTo(3.4, 4.4);
        p.quadTo(3.4, 2.8, 5.0, 2.8);
        p.lineTo(10.2, 2.8);
        painter.drawPath(p);
    } else if (name == QStringLiteral("cut")) {
        painter.drawEllipse(QPointF(4.6, 11.8), 2.0, 2.0);
        painter.drawEllipse(QPointF(4.6, 4.2), 2.0, 2.0);
        painter.drawLine(QPointF(6.3, 5.3), QPointF(13.3, 11.6));
        painter.drawLine(QPointF(6.3, 10.7), QPointF(13.3, 4.4));
    } else if (name == QStringLiteral("paste")) {
        painter.drawRoundedRect(QRectF(3.2, 3.8, s - 6.4, s - 5.8), 2.2, 2.2);
        painter.drawRoundedRect(QRectF(5.8, 2.0, s - 11.6, 2.8), 1.2, 1.2);
    } else if (name == QStringLiteral("rename")) {
        painter.drawLine(QPointF(3.2, 13.0), QPointF(12.8, 13.0));
        QPainterPath p;
        p.moveTo(4.2, 9.8);
        p.lineTo(10.3, 3.7);
        p.quadTo(11.1, 2.9, 11.9, 3.7);
        p.lineTo(12.3, 4.1);
        p.quadTo(13.1, 4.9, 12.3, 5.7);
        p.lineTo(6.2, 11.8);
        p.lineTo(3.8, 12.2);
        p.closeSubpath();
        painter.drawPath(p);
    } else if (name == QStringLiteral("trash")) {
        painter.drawLine(QPointF(3.0, 4.3), QPointF(s - 3.0, 4.3));
        painter.drawLine(QPointF(6.0, 2.5), QPointF(s - 6.0, 2.5));
        painter.drawRoundedRect(QRectF(4.3, 4.3, s - 8.6, s - 6.6), 2.0, 2.0);
        painter.drawLine(QPointF(6.8, 6.9), QPointF(6.8, s - 4.5));
        painter.drawLine(QPointF(s - 6.8, 6.9), QPointF(s - 6.8, s - 4.5));
    } else if (name == QStringLiteral("undo")) {
        painter.drawLine(QPointF(3.2, 6.4), QPointF(6.2, 3.5));
        painter.drawLine(QPointF(3.2, 6.4), QPointF(6.2, 9.3));
        QPainterPath p;
        p.moveTo(3.6, 6.4);
        p.lineTo(9.8, 6.4);
        p.arcTo(QRectF(6.8, 6.4, 6.0, 6.0), 90.0, -180.0);
        p.lineTo(7.4, 12.4);
        painter.drawPath(p);
    } else if (name == QStringLiteral("chevron_down")) {
        QPainterPath p;
        p.moveTo(4.2, 6.1);
        p.lineTo(s / 2.0, 10.1);
        p.lineTo(s - 4.2, 6.1);
        painter.drawPath(p);
    } else if (name == QStringLiteral("chevron_right")) {
        QPainterPath p;
        p.moveTo(6.1, 4.2);
        p.lineTo(10.1, s / 2.0);
        p.lineTo(6.1, s - 4.2);
        painter.drawPath(p);
    } else if (name == QStringLiteral("more")) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(c);
        const double y = s / 2.0;
        painter.drawEllipse(QPointF(3.8, y), 1.35, 1.35);
        painter.drawEllipse(QPointF(s / 2.0, y), 1.35, 1.35);
        painter.drawEllipse(QPointF(s - 3.8, y), 1.35, 1.35);
    } else if (name == QStringLiteral("new_folder")) {
        painter.drawPath(softFolderPath(s, 1.7, 2.3));
        const double cx = 0.54 * s;
        const double cy = 0.63 * s;
        painter.drawLine(QPointF(cx, cy - 2.1), QPointF(cx, cy + 2.1));
        painter.drawLine(QPointF(cx - 2.1, cy), QPointF(cx + 2.1, cy));
    } else if (name == QStringLiteral("eye_off")) {
        // Fixes RC6.2 Bug B8 where "eye_off" was missing in icons.py
        QPainterPath eye;
        eye.moveTo(2.0, s / 2.0);
        eye.quadTo(s / 2.0, 2.8, s - 2.0, s / 2.0);
        eye.quadTo(s / 2.0, s - 2.8, 2.0, s / 2.0);
        painter.drawPath(eye);
        painter.drawEllipse(QPointF(s / 2.0, s / 2.0), 1.9, 1.9);
        painter.drawLine(QPointF(2.8, s - 2.8), QPointF(s - 2.8, 2.8));
    }

    painter.end();

    {
        std::lock_guard lk(g_icon_mutex);
        auto it = g_icon_map.find(cache_skey);
        if (it == g_icon_map.end()) {
            while (g_icon_lru.size() >= kMaxCachedIcons) {
                g_icon_map.erase(g_icon_lru.back().key.toStdString());
                g_icon_lru.pop_back();
            }
            g_icon_lru.push_front({cache_qkey, pm});
            g_icon_map[cache_skey] = g_icon_lru.begin();
        }
    }
    return pm;
}

QIcon renderIcon(const QString& name, int size, const QString& color_hex) {
    return QIcon(renderIconPixmap(name, size, color_hex));
}

QIcon officialAppIcon() {
    ensureIaoResourcesRegistered();
    static QIcon icon(QStringLiteral(":/assets/app_icon.ico"));
    if (icon.isNull()) {
        icon = QIcon(QStringLiteral(":/assets/app_icon.png"));
    }
    return icon;
}

void drawCheckerboard(
    QPainter* painter,
    const QRectF& rect,
    const QColor& color_a,
    const QColor& color_b,
    int cell_size) {
    if (cell_size <= 0) cell_size = 10;
    painter->save();
    painter->setClipRect(rect);
    painter->fillRect(rect, color_a);

    const int left = static_cast<int>(std::floor(rect.left()));
    const int top = static_cast<int>(std::floor(rect.top()));
    const int right = static_cast<int>(std::ceil(rect.right()));
    const int bottom = static_cast<int>(std::ceil(rect.bottom()));

    int row = 0;
    for (int y = top; y < bottom; y += cell_size, ++row) {
        const int offset = (row % 2 == 1) ? cell_size : 0;
        for (int x = left + offset; x < right; x += cell_size * 2) {
            painter->fillRect(QRect(x, y, cell_size, cell_size), color_b);
        }
    }
    painter->restore();
}

}  // namespace iao::ui
