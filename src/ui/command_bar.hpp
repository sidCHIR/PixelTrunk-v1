#pragma once

#include <QFrame>
#include <QPointer>
#include <QString>

#include <functional>
#include <vector>

class QLineEdit;
class QListWidget;
class QPushButton;
class QLabel;

namespace iao::ui {

// One thing the user can do, shared by the command bar (Ctrl+K, "/") and the Actions menu so both always list the
// same actions with the same plain-language descriptions.
struct AppCommand {
    QString id;
    QString title;     // "Export selection…"
    QString detail;    // one plain sentence: what it does
    QString group;     // "Export & credits"
    QString shortcut;  // "Ctrl+Shift+X" or empty
    QString keywords;  // extra words to match ("zip folder copy")
    std::function<bool()> enabled;
    std::function<void()> run;
    bool checkable = false;
    std::function<bool()> checked;
};

// The floating bar at the bottom of the library: type to search assets, or type "/" to find and run any command.
class CommandBar : public QFrame {
    Q_OBJECT

public:
    explicit CommandBar(QWidget* host);

    void setCommandProvider(std::function<std::vector<AppCommand>()> provider);
    void focusSearch();                  // Ctrl+K
    void openCommands(const QString& filter = {});  // shows every command (or the matches)
    void setSearchText(const QString& text);  // keeps the field in step when filters are cleared elsewhere
    QString searchText() const;
    void reposition();                   // places the bar (and palette) over the bottom of the host
    int overlayHeight() const;           // how much of the host's bottom the bar covers

signals:
    void searchTextChanged(const QString& text);
    void importRequested();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void onTextEdited(const QString& text);
    void refreshPalette(const QString& filter);
    void closePalette();
    void runSelected();

    QWidget* host_ = nullptr;
    QLineEdit* edit_ = nullptr;
    QPushButton* commands_btn_ = nullptr;
    QPushButton* import_btn_ = nullptr;
    QFrame* palette_ = nullptr;
    QLabel* palette_title_ = nullptr;
    QListWidget* list_ = nullptr;
    std::function<std::vector<AppCommand>()> provider_;
    std::vector<AppCommand> shown_;
    QString last_search_;
};

}  // namespace iao::ui
