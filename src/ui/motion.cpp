#include "ui/motion.hpp"

#include <QEasingCurve>
#include <QMouseEvent>
#include <QPainter>
#include <QStyle>
#include <QStyleOptionSlider>

#include <algorithm>
#include <cmath>

namespace iao::ui {

// ---------------------------------------------------------------------------
// FluidScrollBar
// ---------------------------------------------------------------------------
FluidScrollBar::FluidScrollBar(Qt::Orientation orientation, QWidget* parent)
    : QScrollBar(orientation, parent) {
    setAttribute(Qt::WA_OpaquePaintEvent, false);
    if (orientation == Qt::Vertical) {
        setFixedWidth(11);
    } else {
        setFixedHeight(11);
    }
    anim_ = new QPropertyAnimation(this, "expandProgress", this);
    anim_->setDuration(130);
    anim_->setEasingCurve(QEasingCurve::OutCubic);
}

void FluidScrollBar::setThemeTokens(const ThemeTokens& tokens, bool reduced_motion) {
    tokens_ = tokens;
    reduced_motion_ = reduced_motion;
    update();
}

void FluidScrollBar::setExpandProgress(qreal v) {
    expand_progress_ = std::clamp(v, 0.0, 1.0);
    update();
}

QSize FluidScrollBar::sizeHint() const {
    return (orientation() == Qt::Vertical) ? QSize(11, 100) : QSize(100, 11);
}

void FluidScrollBar::animateTo(qreal target) {
    anim_->stop();
    if (reduced_motion_) {
        setExpandProgress(target);
        return;
    }
    anim_->setStartValue(expand_progress_);
    anim_->setEndValue(target);
    anim_->start();
}

void FluidScrollBar::enterEvent(QEnterEvent* event) {
    hovered_ = true;
    animateTo(1.0);
    QScrollBar::enterEvent(event);
}

void FluidScrollBar::leaveEvent(QEvent* event) {
    hovered_ = false;
    if (!pressed_) {
        animateTo(0.0);
    }
    QScrollBar::leaveEvent(event);
}

void FluidScrollBar::mousePressEvent(QMouseEvent* event) {
    pressed_ = true;
    animateTo(1.0);
    QScrollBar::mousePressEvent(event);
}

void FluidScrollBar::mouseReleaseEvent(QMouseEvent* event) {
    pressed_ = false;
    if (!hovered_) {
        animateTo(0.0);
    }
    QScrollBar::mouseReleaseEvent(event);
}

void FluidScrollBar::paintEvent(QPaintEvent*) {
    if (maximum() <= minimum()) {
        return;
    }

    QStyleOptionSlider opt;
    initStyleOption(&opt);
    const QRect groove = style()->subControlRect(QStyle::CC_ScrollBar, &opt, QStyle::SC_ScrollBarGroove, this);
    const QRect slider = style()->subControlRect(QStyle::CC_ScrollBar, &opt, QStyle::SC_ScrollBarSlider, this);
    if (!groove.isValid() || !slider.isValid()) {
        return;
    }

    const qreal t = expand_progress_;
    const qreal thickness = 3.5 + 4.0 * t;  // 3.5px idle -> 7.5px hover/drag
    const qreal edge_margin = 2.0;

    QColor thumb_col;
    if (tokens_.mode == "light") {
        thumb_col = QColor(24, 26, 31, static_cast<int>(std::lround(44.0 + 52.0 * t)));
    } else if (tokens_.mode == "black") {
        thumb_col = QColor(244, 244, 246, static_cast<int>(std::lround(46.0 + 52.0 * t)));
    } else {
        thumb_col = QColor(235, 238, 246, static_cast<int>(std::lround(48.0 + 50.0 * t)));
    }

    QRectF thumb_rect;
    if (orientation() == Qt::Vertical) {
        const qreal len = std::max<qreal>(24.0, slider.height());
        const qreal x = width() - edge_margin - thickness;
        const qreal y = std::clamp<qreal>(slider.top(), edge_margin, std::max<qreal>(edge_margin, height() - edge_margin - len));
        thumb_rect = QRectF(x, y, thickness, len);
    } else {
        const qreal len = std::max<qreal>(24.0, slider.width());
        const qreal y = height() - edge_margin - thickness;
        const qreal x = std::clamp<qreal>(slider.left(), edge_margin, std::max<qreal>(edge_margin, width() - edge_margin - len));
        thumb_rect = QRectF(x, y, len, thickness);
    }

    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(thumb_col);
    const qreal r = thickness * 0.5;
    p.drawRoundedRect(thumb_rect, r, r);
}

// ---------------------------------------------------------------------------
// SubtleSplitterHandle & FluidSidebarSplitter
// ---------------------------------------------------------------------------
SubtleSplitterHandle::SubtleSplitterHandle(Qt::Orientation orientation, QSplitter* parent)
    : QSplitterHandle(orientation, parent) {
    anim_ = new QPropertyAnimation(this, "hoverProgress", this);
    anim_->setDuration(120);
    anim_->setEasingCurve(QEasingCurve::OutCubic);
}

void SubtleSplitterHandle::setThemeTokens(const ThemeTokens& tokens, bool reduced_motion) {
    tokens_ = tokens;
    reduced_motion_ = reduced_motion;
    update();
}

void SubtleSplitterHandle::setHoverProgress(qreal v) {
    hover_progress_ = std::clamp(v, 0.0, 1.0);
    update();
}

QSize SubtleSplitterHandle::sizeHint() const {
    return (orientation() == Qt::Vertical) ? QSize(100, 12) : QSize(8, 100);
}

void SubtleSplitterHandle::animateTo(qreal target) {
    anim_->stop();
    if (reduced_motion_) {
        setHoverProgress(target);
        return;
    }
    anim_->setStartValue(hover_progress_);
    anim_->setEndValue(target);
    anim_->start();
}

void SubtleSplitterHandle::enterEvent(QEnterEvent* event) {
    animateTo(1.0);
    QSplitterHandle::enterEvent(event);
}

void SubtleSplitterHandle::leaveEvent(QEvent* event) {
    if (!dragging_) {
        animateTo(0.0);
    }
    QSplitterHandle::leaveEvent(event);
}

void SubtleSplitterHandle::mousePressEvent(QMouseEvent* event) {
    dragging_ = true;
    animateTo(1.0);
    update();
    QSplitterHandle::mousePressEvent(event);
}

void SubtleSplitterHandle::mouseReleaseEvent(QMouseEvent* event) {
    dragging_ = false;
    if (!underMouse()) {
        animateTo(0.0);
    }
    update();
    QSplitterHandle::mouseReleaseEvent(event);
}

void SubtleSplitterHandle::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const qreal t = hover_progress_;
    QColor line_col(tokens_.border_subtle.isEmpty() ? QStringLiteral("#24272E") : tokens_.border_subtle);
    line_col.setAlpha(std::clamp(static_cast<int>(std::lround(180.0 + 50.0 * t)), 0, 255));

    if (orientation() == Qt::Vertical) {
        const qreal cy = height() * 0.5;
        p.setPen(QPen(line_col, 1.0));
        p.drawLine(QPointF(4.0, cy), QPointF(std::max(4.0, width() - 4.0), cy));

        if (t > 0.01 || dragging_) {
            const qreal pill_w = 28.0 + 16.0 * t;
            const qreal pill_h = 2.0 + 1.5 * t;
            QColor pill_col(dragging_
                                ? (tokens_.accent.isEmpty() ? QStringLiteral("#4F8EFF") : tokens_.accent)
                                : (tokens_.border_strong.isEmpty() ? QStringLiteral("#454954") : tokens_.border_strong));
            pill_col.setAlpha(dragging_ ? 240 : static_cast<int>(std::lround(210.0 * t)));
            p.setPen(Qt::NoPen);
            p.setBrush(pill_col);
            const QRectF pill((width() - pill_w) * 0.5, (height() - pill_h) * 0.5, pill_w, pill_h);
            p.drawRoundedRect(pill, pill_h * 0.5, pill_h * 0.5);
        }
    }
}

FluidSidebarSplitter::FluidSidebarSplitter(Qt::Orientation orientation, QWidget* parent)
    : QSplitter(orientation, parent) {
    setChildrenCollapsible(false);
    setHandleWidth(12);
}

void FluidSidebarSplitter::setThemeTokens(const ThemeTokens& tokens, bool reduced_motion) {
    tokens_ = tokens;
    reduced_motion_ = reduced_motion;
    for (int i = 1; i < count(); ++i) {
        if (auto* h = qobject_cast<SubtleSplitterHandle*>(handle(i))) {
            h->setThemeTokens(tokens, reduced_motion);
        }
    }
}

QSplitterHandle* FluidSidebarSplitter::createHandle() {
    auto* h = new SubtleSplitterHandle(orientation(), this);
    h->setThemeTokens(tokens_, reduced_motion_);
    return h;
}

}  // namespace iao::ui
