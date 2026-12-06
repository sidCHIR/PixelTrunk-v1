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

private:
    void reloadProviders();
    void load();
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
    QPushButton* up_ = nullptr;
    QLabel* path_ = nullptr;
    QTreeWidget* list_ = nullptr;
    QFrame* empty_ = nullptr;
    QPushButton* signin_ = nullptr;
    QLabel* status_ = nullptr;
    QPushButton* restore_ = nullptr;
    QPushButton* import_ = nullptr;
};

}  // namespace iao::ui
