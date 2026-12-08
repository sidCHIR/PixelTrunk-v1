#pragma once

#include "core/asset_index.hpp"
#include "ui/theme.hpp"

#include <QHash>
#include <QListWidget>
#include <QTimer>
#include <QWidget>

#include <functional>
#include <memory>

class QComboBox;
class QLabel;
class QToolButton;
class QLineEdit;
class QPushButton;

namespace iao::ui {

// List that drags real files out (to Godot, Unity, Unreal, Aseprite, Explorer…).
class FileDragList : public QListWidget {
    Q_OBJECT
public:
    static QIcon placeholderIcon();
public:
    explicit FileDragList(QWidget* parent = nullptr);
protected:
    QMimeData* mimeData(const QList<QListWidgetItem*>& items) const override;
};

// Small always-on-top window that stays open beside the game engine: search, pick, drag in.
// Toggle with Ctrl+Alt+Space from anywhere in Windows.
class FloatingBrowser : public QWidget {
    Q_OBJECT
public:
    explicit FloatingBrowser(QWidget* parent = nullptr);
    void setSnapshot(std::shared_ptr<const IndexSnapshot> snap);
    void setTokens(const ThemeTokens& tokens);

protected:
    void paintEvent(QPaintEvent* e) override;
    void showEvent(QShowEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;

public:
    void setEngineLabel(const QString& label);  // "Send to Slime Quest · Godot" (empty hides)
    void toggle();

signals:
    void sendToEngineRequested(const std::vector<std::wstring>& paths);
    void revealInLibraryRequested(const std::wstring& path);

protected:
    void keyPressEvent(QKeyEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;

private:
    void refill();
    void requestThumbs();
    std::vector<std::wstring> selectedPaths() const;

    std::shared_ptr<const IndexSnapshot> snap_;
    QLineEdit* search_ = nullptr;
    QComboBox* type_ = nullptr;
    FileDragList* list_ = nullptr;
    QLabel* status_ = nullptr;
    QPushButton* send_ = nullptr;
    QTimer debounce_;
    QHash<QString, QIcon> icons_;
    QPoint drag_offset_;
    QLabel* logo_ = nullptr;
    QToolButton* close_ = nullptr;
    ThemeTokens tokens_;
    bool have_tokens_ = false;
    std::shared_ptr<int> generation_ = std::make_shared<int>(0);
};

}  // namespace iao::ui
