#pragma once

#include "core/online_drive.hpp"
#include "ui/theme.hpp"

#include <QDialog>

#include <functional>
#include <map>

class QCheckBox;
class QLabel;
class QPushButton;

namespace iao::ui {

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
    std::map<DriveProvider, DriveAppConfig> configs_;
    std::map<DriveProvider, DriveToken> tokens_;
    std::wstring tokens_file_;
    std::map<DriveProvider, QLabel*> status_;
    std::map<DriveProvider, QPushButton*> sign_btn_;
    std::map<DriveProvider, QPushButton*> backup_btn_;
    QCheckBox* files_ = nullptr;
    std::optional<DriveProvider> chosen_;
};

}  // namespace iao::ui
