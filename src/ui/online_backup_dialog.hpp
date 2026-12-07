#pragma once

#include "core/online_drive.hpp"
#include "ui/theme.hpp"

#include <QDialog>

#include <functional>
#include <map>
#include <optional>
#include <vector>

class QCheckBox;
class QLabel;
class QPushButton;
class QComboBox;
class QTreeWidget;
class QLineEdit;
class QFrame;
class QHBoxLayout;
class QStackedWidget;
class QToolButton;

namespace iao::ui {

// One-time app registration for a provider, done inside PixelTrunk: the exact steps, a button to the provider's
// console, the redirect addresses to paste, and fields for the IDs (saved to cloud_apps.json; no rebuild needed).
class DriveSetupDialog : public QDialog {
    Q_OBJECT
public:
    DriveSetupDialog(DriveProvider p, const DriveAppConfig& current, QWidget* parent = nullptr);
    QString clientId() const;
    QString clientSecret() const;

private:
    DriveProvider provider_;
    QLineEdit* id_ = nullptr;
    QLineEdit* secret_ = nullptr;
};

// Sign in to Google Drive, Dropbox or OneDrive in the browser, then back the project up there.
class OnlineBackupDialog : public QDialog {
    Q_OBJECT
public:
    OnlineBackupDialog(std::map<DriveProvider, DriveAppConfig> configs, std::wstring tokens_file, const ThemeTokens& tokens, QWidget* parent = nullptr);
    std::optional<DriveProvider> chosenProvider() const { return chosen_; }
    bool includeWorkspaceFiles() const;
    DriveToken tokenFor(DriveProvider p) const;
    std::wstring tokensFile() const { return tokens_file_; }
    const DriveAppConfig& config(DriveProvider p) const { return configs_.at(p); }
private:
    void refresh();
    void signIn(DriveProvider p);
    void setUp(DriveProvider p);
    std::map<DriveProvider, DriveAppConfig> configs_;
    ThemeTokens theme_;
    std::map<DriveProvider, QLabel*> pill_;
    std::map<DriveProvider, DriveToken> tokens_;
    std::wstring tokens_file_;
    std::map<DriveProvider, QLabel*> status_;
    std::map<DriveProvider, QPushButton*> sign_btn_;
    std::map<DriveProvider, QPushButton*> backup_btn_;
    QCheckBox* files_ = nullptr;
    std::optional<DriveProvider> chosen_;
};

// Browse an online drive and bring files in: download files or folders into the Workspace, or restore a
// PixelTrunk backup straight from the cloud.
class CloudBrowserDialog : public QDialog {
    Q_OBJECT
public:
    enum class Action { None, Import, Restore };
    CloudBrowserDialog(std::map<DriveProvider, DriveAppConfig> configs, std::wstring tokens_file, const ThemeTokens& theme, QWidget* parent = nullptr);
    Action action() const { return action_; }
    const std::vector<DriveEntry>& chosen() const { return chosen_; }
    QString backupName() const { return backup_name_; }
    std::optional<DriveProvider> provider() const;
    DriveToken tokenFor(DriveProvider p) const;
    const DriveAppConfig& config(DriveProvider p) const { return configs_.at(p); }
    // Opens a folder chain directly: (folder id, display name) pairs from "My files" down. Used to reopen a folder
    // and by the UI gallery.
    void openFolderChain(std::vector<std::pair<QString, QString>> chain);

protected:
    bool eventFilter(QObject* obj, QEvent* e) override;

private:
    enum class BodyState { List, Loading, Empty, Error };
    void reloadProviders();
    void load();
    void openLevel(std::size_t depth);  // keep stack_[0..depth] and reload
    void rebuildCrumbs();               // path segments that always fit: middle ones fold into a "…" menu
    void showState(BodyState s, const QString& title = {}, const QString& text = {});
    std::map<DriveProvider, DriveAppConfig> configs_;
    std::map<DriveProvider, DriveToken> tokens_;
    std::wstring tokens_file_;
    ThemeTokens theme_;
    std::vector<std::pair<QString, QString>> stack_;  // (folder id, display name)
    std::vector<DriveEntry> entries_;
    std::vector<DriveEntry> chosen_;
    QString backup_name_;
    Action action_ = Action::None;
    quint64 ticket_ = 0;
    QComboBox* provider_ = nullptr;
    QToolButton* up_ = nullptr;
    QFrame* crumbs_ = nullptr;
    QHBoxLayout* crumbs_row_ = nullptr;
    QStackedWidget* body_ = nullptr;
    QWidget* state_ = nullptr;
    QLabel* state_icon_ = nullptr;
    QLabel* state_title_ = nullptr;
    QLabel* state_text_ = nullptr;
    QPushButton* retry_ = nullptr;
    QTreeWidget* list_ = nullptr;
    QFrame* empty_ = nullptr;
    QPushButton* signin_ = nullptr;
    QLabel* status_ = nullptr;
    QPushButton* restore_ = nullptr;
    QPushButton* import_ = nullptr;
};

}  // namespace iao::ui
