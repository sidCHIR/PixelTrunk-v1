#pragma once

#include "ui/theme.hpp"

#include <QObject>

class QApplication;
class QDialog;
class QWidget;

namespace iao::ui {

// One look for every dialog in the app: a rounded card with a soft shadow, PixelTrunk's own title row (icon,
// title, a clearly visible close button) instead of the plain system frame, drag-to-move on the title row and a
// resize grip where the dialog can be resized. Installed once on the application; dialogs need no changes.
//
// A dialog opts out with setProperty("noChrome", true); setProperty("chromeTitle", false) keeps the close button but
// hides the title (for dialogs that show a large title of their own).
class DialogChrome : public QObject {
    Q_OBJECT
public:
    static void install(QApplication* app, const ThemeTokens* tokens);
    // The theme the chrome is drawing with (nullptr before install); lets helpers style themselves without a tokens argument.
    static const ThemeTokens* tokens();
    static constexpr int kShadow = 16;
    static constexpr int kHeader = 46;
    static constexpr int kRadius = 14;

    // Paints PixelTrunk's rounded card (shadow, fill, hairline border) on `w`, inset by `shadow` px.
    static void paintCard(QWidget* w, const ThemeTokens& t, int shadow, int radius, int header_height);

protected:
    bool eventFilter(QObject* obj, QEvent* e) override;

private:
    explicit DialogChrome(const ThemeTokens& tokens, QObject* parent) : QObject(parent), theme_(tokens), tokens_(&theme_) {}
    void decorate(QDialog* d);
    void layoutChrome(QDialog* d);
    // Own copy of the theme: the tokens passed to install() may belong to a window that is destroyed before the app.
    ThemeTokens theme_;
    const ThemeTokens* tokens_;
};

}  // namespace iao::ui
