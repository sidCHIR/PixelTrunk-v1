#include "ui/selection_bar.hpp"

#include <QEvent>
#include <QGraphicsDropShadowEffect>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>

namespace iao::ui {

SelectionBar::SelectionBar(QWidget* host) : QFrame(host), host_(host) {
    setObjectName(QStringLiteral("SelectionBar"));
    auto* lay = new QHBoxLayout(this);
    lay->setContentsMargins(14, 6, 6, 6);
    lay->setSpacing(4);
    count_lbl_ = new QLabel(this);
    count_lbl_->setObjectName(QStringLiteral("SelectionBarCount"));
    lay->addWidget(count_lbl_);
    lay->addSpacing(8);

    auto mk = [this, lay](const QString& text, const char* name) {
        auto* b = new QPushButton(text, this);
        b->setObjectName(QString::fromLatin1(name));
        b->setCursor(Qt::PointingHandCursor);
        b->setMinimumHeight(32);
        lay->addWidget(b);
        return b;
    };
    btn_rename_ = mk(QStringLiteral("Batch rename"), "SelectionBarPrimary");
    btn_move_ = mk(QStringLiteral("Move"), "SelectionBarButton");
    btn_tag_ = mk(QStringLiteral("Tag"), "SelectionBarButton");
    btn_engine_ = mk(QStringLiteral("Send to engine"), "SelectionBarButton");
    btn_clear_ = mk(QStringLiteral("✕"), "SelectionBarButton");
    btn_clear_->setFixedWidth(34);
    btn_clear_->setToolTip(QStringLiteral("Clear selection (Esc)"));
    btn_clear_->setAccessibleName(QStringLiteral("Clear selection"));
    btn_engine_->setVisible(false);

    connect(btn_rename_, &QPushButton::clicked, this, &SelectionBar::batchRenameClicked);
    connect(btn_move_, &QPushButton::clicked, this, &SelectionBar::moveClicked);
    connect(btn_tag_, &QPushButton::clicked, this, &SelectionBar::tagClicked);
    connect(btn_engine_, &QPushButton::clicked, this, &SelectionBar::sendToEngineClicked);
    connect(btn_clear_, &QPushButton::clicked, this, &SelectionBar::clearClicked);

    auto* shadow = new QGraphicsDropShadowEffect(this);
    shadow->setBlurRadius(28);
    shadow->setOffset(0, 8);
    shadow->setColor(QColor(0, 0, 0, 110));
    setGraphicsEffect(shadow);

    host_->installEventFilter(this);
    hide();
}

void SelectionBar::setThemeTokens(const ThemeTokens& t) {
    setStyleSheet(QStringLiteral(
        "QFrame#SelectionBar { background: %1; border-radius: 12px; }"
        "QLabel#SelectionBarCount { color: %2; font-weight: 600; font-size: 13px; }"
        "QPushButton#SelectionBarPrimary { background: %2; color: %1; border: 0; border-radius: 8px; padding: 0 12px; font-weight: 600; }"
        "QPushButton#SelectionBarButton { background: rgba(0,0,0,0.10); color: %2; border: 0; border-radius: 8px; padding: 0 12px; font-weight: 600; }"
        "QPushButton#SelectionBarButton:hover { background: rgba(0,0,0,0.18); }"
        "QPushButton:focus { outline: 2px solid %2; }")
                      .arg(t.accent, t.accent_text));
}

void SelectionBar::setSelectionCount(std::size_t count) {
    count_lbl_->setText(QStringLiteral("%1 selected").arg(count));
    setVisible(count >= 2);
    if (isVisible()) {
        adjustSize();
        reposition();
        raise();
    }
}

void SelectionBar::setEngineTarget(const QString& engine_name) {
    btn_engine_->setVisible(!engine_name.isEmpty());
    btn_engine_->setText(QStringLiteral("Send to %1").arg(engine_name));
    adjustSize();
    reposition();
}

bool SelectionBar::eventFilter(QObject* watched, QEvent* event) {
    if (watched == host_ && (event->type() == QEvent::Resize || event->type() == QEvent::Show)) reposition();
    return QFrame::eventFilter(watched, event);
}

void SelectionBar::reposition() {
    if (!host_) return;
    const QSize sz = sizeHint();
    move((host_->width() - sz.width()) / 2, host_->height() - sz.height() - bottom_offset_);
    resize(sz);
}

}  // namespace iao::ui
