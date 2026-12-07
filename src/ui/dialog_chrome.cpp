#include "ui/dialog_chrome.hpp"

#include "ui/icons.hpp"

#include <QApplication>
#include <QColorDialog>
#include <QDialog>
#include <QEvent>
#include <QFileDialog>
#include <QFontDialog>
#include <QHBoxLayout>
#include <QLayout>

#include <algorithm>
#include <QLabel>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QProgressDialog>
#include <QSizeGrip>
#include <QToolButton>
#include <QWindow>

namespace iao::ui {

namespace {
const char* kDone = "pt_chrome_done";

QWidget* header(QDialog* d) { return d->findChild<QWidget*>(QStringLiteral("ChromeHeader"), Qt::FindDirectChildrenOnly); }
QSizeGrip* grip(QDialog* d) { return d->findChild<QSizeGrip*>(QStringLiteral("ChromeGrip"), Qt::FindDirectChildrenOnly); }

bool excluded(QDialog* d) {
    return qobject_cast<QFileDialog*>(d) || qobject_cast<QProgressDialog*>(d) || qobject_cast<QColorDialog*>(d) ||
           qobject_cast<QFontDialog*>(d) || d->property("noChrome").toBool() || d->windowType() == Qt::Popup;
}
}  // namespace

namespace {
DialogChrome* g_chrome = nullptr;
}

const ThemeTokens* DialogChrome::tokens() { return g_chrome ? g_chrome->tokens_ : nullptr; }

void DialogChrome::install(QApplication* app, const ThemeTokens* tokens) {
    DialogChrome*& instance = g_chrome;
    if (!tokens) return;
    if (instance) {
        instance->theme_ = *tokens;
        return;
    }
    instance = new DialogChrome(*tokens, app);
    app->installEventFilter(instance);
}

void DialogChrome::paintCard(QWidget* w, const ThemeTokens& t, int sh, int radius, int header_h) {
    QPainter p(w);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF card = QRectF(w->rect()).adjusted(sh, sh, -sh, -sh);
    // Soft shadow: stacked rounded rects, darker toward the card, a little lower than the card (light from above).
    const bool light = t.mode == "light";
    for (int i = sh; i > 0; i -= 2) {
        const double a = (light ? 0.07 : 0.20) * (1.0 - static_cast<double>(i) / sh) * (1.0 - static_cast<double>(i) / sh);
        QPainterPath path;
        path.addRoundedRect(card.adjusted(-i, -i + 3, i, i + 3), radius + i, radius + i);
        p.fillPath(path, QColor(0, 0, 0, static_cast<int>(255 * a)));
    }
    QPainterPath body;
    body.addRoundedRect(card, radius, radius);
    p.fillPath(body, QColor(t.bg_panel));
    if (header_h > 0) {
        // Title row a touch lighter than the body, separated by a hairline.
        QPainterPath top;
        top.addRoundedRect(QRectF(card.left(), card.top(), card.width(), header_h + radius), radius, radius);
        QPainterPath clip;
        clip.addRect(QRectF(card.left(), card.top(), card.width(), header_h));
        p.fillPath(top.intersected(clip), QColor(t.bg_surface));
        p.setPen(QPen(QColor(t.border_subtle), 1));
        p.drawLine(QPointF(card.left() + 1, card.top() + header_h + 0.5), QPointF(card.right() - 1, card.top() + header_h + 0.5));
    }
    p.setPen(QPen(QColor(t.border), 1));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(card.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
}

void DialogChrome::decorate(QDialog* d) {
    d->setProperty(kDone, true);
    d->setProperty("chrome", true);
    d->setWindowFlags((d->windowFlags() & ~Qt::WindowContextHelpButtonHint) | Qt::FramelessWindowHint | Qt::Dialog);
    d->setAttribute(Qt::WA_TranslucentBackground);
    // Dialogs built with the default (tight) layout margins get the same comfortable padding as the hand-tuned ones.
    if (QLayout* l = d->layout()) {
        const QMargins lm = l->contentsMargins();
        if (lm.left() < 16 || lm.top() < 12) l->setContentsMargins(std::max(lm.left(), 22), std::max(lm.top(), 16), std::max(lm.right(), 22),
                                                                    std::max(lm.bottom(), 18));
        if (l->spacing() >= 0 && l->spacing() < 10) l->setSpacing(10);
    }
    const QMargins m = d->contentsMargins();
    d->setContentsMargins(m.left() + kShadow, m.top() + kShadow + kHeader, m.right() + kShadow, m.bottom() + kShadow);

    auto* bar = new QWidget(d);
    bar->setObjectName(QStringLiteral("ChromeHeader"));
    bar->setAttribute(Qt::WA_TranslucentBackground);
    auto* h = new QHBoxLayout(bar);
    h->setContentsMargins(16, 0, 8, 0);
    h->setSpacing(10);
    auto* icon = new QLabel(bar);
    icon->setPixmap(renderIconPixmap(QStringLiteral("logo"), 18, tokens_->accent));
    auto* title = new QLabel(d->windowTitle(), bar);
    title->setObjectName(QStringLiteral("ChromeTitle"));
    const bool show_title = d->property("chromeTitle").isValid() ? d->property("chromeTitle").toBool() : true;
    icon->setVisible(show_title);
    title->setVisible(show_title);
    auto* close = new QToolButton(bar);
    close->setObjectName(QStringLiteral("ChromeClose"));
    close->setIcon(renderIcon(QStringLiteral("close"), 16, tokens_->text_secondary));
    close->setIconSize(QSize(16, 16));
    close->setFixedSize(32, 32);
    close->setCursor(Qt::PointingHandCursor);
    close->setToolTip(QStringLiteral("Close (Esc)"));
    close->setAccessibleName(QStringLiteral("Close"));
    connect(close, &QToolButton::clicked, d, &QDialog::reject);
    h->addWidget(icon);
    h->addWidget(title, 1);
    if (!show_title) h->addStretch(1);
    h->addWidget(close);
    bar->installEventFilter(this);

    // Message boxes: PixelTrunk's own badge instead of the system's (or Wine's) generic icon.
    if (auto* mb = qobject_cast<QMessageBox*>(d)) {
        const QMessageBox::Icon kind = mb->icon();
        if (kind != QMessageBox::NoIcon) {
            const bool warn = kind == QMessageBox::Warning || kind == QMessageBox::Critical;
            const QString colour = kind == QMessageBox::Critical ? tokens_->danger : warn ? tokens_->source_fg : tokens_->accent;
            QPixmap pm(40, 40);
            pm.fill(Qt::transparent);
            QPainter p(&pm);
            p.setRenderHint(QPainter::Antialiasing);
            QColor bg(colour);
            bg.setAlpha(40);
            p.setBrush(bg);
            p.setPen(QPen(QColor(colour), 1));
            p.drawRoundedRect(QRectF(0.5, 0.5, 39, 39), 11, 11);
            p.drawPixmap(10, 10, renderIconPixmap(warn ? QStringLiteral("warning") : QStringLiteral("info"), 20, colour));
            p.end();
            mb->setIconPixmap(pm);
        }
    }
    const bool resizable = d->minimumSize() != d->maximumSize() && d->maximumWidth() > d->minimumWidth() + 40;
    if (resizable) {
        auto* g = new QSizeGrip(d);
        g->setObjectName(QStringLiteral("ChromeGrip"));
        g->setFixedSize(16, 16);
    }
    layoutChrome(d);
}

void DialogChrome::layoutChrome(QDialog* d) {
    if (QWidget* bar = header(d)) {
        bar->setGeometry(kShadow + 1, kShadow + 1, d->width() - 2 * kShadow - 2, kHeader - 1);
        bar->raise();
    }
    if (QSizeGrip* g = grip(d)) {
        g->move(d->width() - kShadow - 18, d->height() - kShadow - 18);
        g->raise();
    }
}

bool DialogChrome::eventFilter(QObject* obj, QEvent* e) {
    if (auto* d = qobject_cast<QDialog*>(obj)) {
        switch (e->type()) {
            case QEvent::Polish:
                if (!d->property(kDone).toBool() && d->isWindow() && !excluded(d)) decorate(d);
                break;
            case QEvent::Resize:
                if (d->property("chrome").toBool()) layoutChrome(d);
                break;
            case QEvent::Paint:
                if (d->property("chrome").toBool()) {
                    const bool titled = !d->property("chromeTitle").isValid() || d->property("chromeTitle").toBool();
                    paintCard(d, *tokens_, kShadow, kRadius, titled ? kHeader : 0);
                }
                break;
            case QEvent::WindowTitleChange:
                if (QWidget* bar = header(d))
                    if (auto* t = bar->findChild<QLabel*>(QStringLiteral("ChromeTitle"))) t->setText(d->windowTitle());
                break;
            default:
                break;
        }
        return false;
    }
    // Drag the dialog by its title row.
    if (auto* w = qobject_cast<QWidget*>(obj); w && w->objectName() == QLatin1String("ChromeHeader")) {
        auto* d = qobject_cast<QDialog*>(w->parentWidget());
        if (!d) return false;
        if (e->type() == QEvent::MouseButtonPress) {
            auto* me = static_cast<QMouseEvent*>(e);
            if (me->button() == Qt::LeftButton) {
                // Prefer the window system's own move (works on Wayland and snaps like a normal window).
                if (d->windowHandle() && d->windowHandle()->startSystemMove()) return true;
                w->setProperty("dragOffset", me->globalPosition().toPoint() - d->frameGeometry().topLeft());
                return true;
            }
        } else if (e->type() == QEvent::MouseMove) {
            auto* me = static_cast<QMouseEvent*>(e);
            const QVariant off = w->property("dragOffset");
            if ((me->buttons() & Qt::LeftButton) && off.isValid()) {
                d->move(me->globalPosition().toPoint() - off.toPoint());
                return true;
            }
        } else if (e->type() == QEvent::MouseButtonRelease) {
            w->setProperty("dragOffset", QVariant());
        } else if (e->type() == QEvent::MouseButtonDblClick) {
            return true;
        }
    }
    return false;
}

}  // namespace iao::ui
