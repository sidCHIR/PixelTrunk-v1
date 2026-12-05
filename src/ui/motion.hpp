#pragma once

#include "ui/theme.hpp"

#include <QEnterEvent>
#include <QPropertyAnimation>
#include <QScrollBar>
#include <QSplitter>
#include <QSplitterHandle>

namespace iao::ui {

class FluidScrollBar : public QScrollBar {
    Q_OBJECT
    Q_PROPERTY(qreal expandProgress READ expandProgress WRITE setExpandProgress)

public:
    explicit FluidScrollBar(Qt::Orientation orientation = Qt::Vertical, QWidget* parent = nullptr);

    void setThemeTokens(const ThemeTokens& tokens, bool reduced_motion);

    qreal expandProgress() const noexcept { return expand_progress_; }
    void setExpandProgress(qreal v);

    QSize sizeHint() const override;

protected:
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    void animateTo(qreal target);

    ThemeTokens tokens_;
    bool reduced_motion_ = false;
    bool hovered_ = false;
    bool pressed_ = false;
    qreal expand_progress_ = 0.0;
    QPropertyAnimation* anim_ = nullptr;
};

class SubtleSplitterHandle : public QSplitterHandle {
    Q_OBJECT
    Q_PROPERTY(qreal hoverProgress READ hoverProgress WRITE setHoverProgress)

public:
    SubtleSplitterHandle(Qt::Orientation orientation, QSplitter* parent);

    void setThemeTokens(const ThemeTokens& tokens, bool reduced_motion);

    qreal hoverProgress() const noexcept { return hover_progress_; }
    void setHoverProgress(qreal v);

    QSize sizeHint() const override;

protected:
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    void animateTo(qreal target);

    ThemeTokens tokens_;
    bool reduced_motion_ = false;
    bool dragging_ = false;
    qreal hover_progress_ = 0.0;
    QPropertyAnimation* anim_ = nullptr;
};

class FluidSidebarSplitter : public QSplitter {
    Q_OBJECT

public:
    explicit FluidSidebarSplitter(Qt::Orientation orientation = Qt::Vertical, QWidget* parent = nullptr);

    void setThemeTokens(const ThemeTokens& tokens, bool reduced_motion);

protected:
    QSplitterHandle* createHandle() override;

private:
    ThemeTokens tokens_;
    bool reduced_motion_ = false;
};

}  // namespace iao::ui
