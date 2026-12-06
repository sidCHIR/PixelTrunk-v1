#pragma once

#include "ui/theme.hpp"

#include <QFrame>

class QLabel;
class QPushButton;

namespace iao::ui {

// Floating bar shown over the asset grid while two or more assets are selected.
// Puts the bulk actions (batch rename, move, tag, send to engine) one click away.
class SelectionBar : public QFrame {
    Q_OBJECT
public:
    explicit SelectionBar(QWidget* host);

    void setThemeTokens(const ThemeTokens& tokens);
    void setSelectionCount(std::size_t count);
    void setEngineTarget(const QString& engine_name);  // empty = hide "Send to …"

signals:
    void batchRenameClicked();
    void moveClicked();
    void tagClicked();
    void sendToEngineClicked();
    void clearClicked();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

public:
    void setBottomOffset(int px) { bottom_offset_ = px; reposition(); }

private:
    void reposition();
    int bottom_offset_ = 18;

    QWidget* host_ = nullptr;
    QLabel* count_lbl_ = nullptr;
    QPushButton* btn_rename_ = nullptr;
    QPushButton* btn_move_ = nullptr;
    QPushButton* btn_tag_ = nullptr;
    QPushButton* btn_engine_ = nullptr;
    QPushButton* btn_clear_ = nullptr;
};

}  // namespace iao::ui
