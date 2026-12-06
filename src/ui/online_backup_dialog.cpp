#include "ui/online_backup_dialog.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QDesktopServices>
#include <QGridLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QThread>
#include <QUrl>
#include <QVBoxLayout>

namespace iao::ui {

OnlineBackupDialog::OnlineBackupDialog(std::map<DriveProvider, DriveAppConfig> configs, std::wstring tokens_file, const ThemeTokens&, QWidget* parent)
    : QDialog(parent), configs_(std::move(configs)), tokens_file_(std::move(tokens_file)) {
    setWindowTitle(QStringLiteral("Online backup"));
    setMinimumWidth(620);
    tokens_ = loadDriveTokens(tokens_file_);
    auto* root = new QVBoxLayout(this);
    auto* title = new QLabel(QStringLiteral("Back up to your online drive"), this);
    QFont f = title->font();
    f.setPixelSize(17);
    f.setWeight(QFont::DemiBold);
    title->setFont(f);
    root->addWidget(title);
    auto* note = new QLabel(QStringLiteral("Sign-in happens in your browser on the provider's own page; PixelTrunk never sees your password. "
                                           "It only gets permission to add its own backup files, and the sign-in is stored encrypted for "
                                           "your Windows account."), this);
    note->setWordWrap(true);
    note->setProperty("role", QStringLiteral("secondary"));
    root->addWidget(note);
    auto* grid = new QGridLayout();
    int row = 0;
    for (DriveProvider p : {DriveProvider::GoogleDrive, DriveProvider::Dropbox, DriveProvider::OneDrive}) {
        auto* name = new QLabel(QString::fromLatin1(driveProviderName(p)), this);
        QFont nf = name->font();
        nf.setWeight(QFont::DemiBold);
        name->setFont(nf);
        status_[p] = new QLabel(this);
        status_[p]->setProperty("role", QStringLiteral("muted"));
        sign_btn_[p] = new QPushButton(this);
        backup_btn_[p] = new QPushButton(QStringLiteral("Back up here"), this);
        backup_btn_[p]->setProperty("variant", QStringLiteral("primary"));
        grid->addWidget(name, row, 0);
        grid->addWidget(status_[p], row, 1);
        grid->addWidget(sign_btn_[p], row, 2);
        grid->addWidget(backup_btn_[p], row, 3);
        connect(sign_btn_[p], &QPushButton::clicked, this, [this, p]() {
            if (tokens_.contains(p) && tokens_[p].valid()) {
                tokens_.erase(p);
                saveDriveTokens(tokens_file_, tokens_);
                refresh();
            } else {
                signIn(p);
            }
        });
        connect(backup_btn_[p], &QPushButton::clicked, this, [this, p]() {
            chosen_ = p;
            accept();
        });
        ++row;
    }
    grid->setColumnStretch(1, 1);
    root->addLayout(grid);
    files_ = new QCheckBox(QStringLiteral("Include Workspace files (uncheck to back up only tags, notes, credits and the manifest)"), this);
    files_->setChecked(true);
    root->addWidget(files_);
    auto* close = new QPushButton(QStringLiteral("Close"), this);
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    root->addWidget(close, 0, Qt::AlignRight);
    refresh();
}

bool OnlineBackupDialog::includeWorkspaceFiles() const { return files_->isChecked(); }

DriveToken OnlineBackupDialog::tokenFor(DriveProvider p) const {
    auto it = tokens_.find(p);
    return it == tokens_.end() ? DriveToken{} : it->second;
}

void OnlineBackupDialog::refresh() {
    for (const auto& [p, cfg] : configs_) {
        const bool signed_in = tokens_.contains(p) && tokens_.at(p).valid();
        if (!cfg.configured()) {
            status_[p]->setText(QStringLiteral("Not set up in this build (see ONLINE_BACKUP_SETUP.md)"));
            sign_btn_[p]->setText(QStringLiteral("Sign in"));
            sign_btn_[p]->setEnabled(false);
            backup_btn_[p]->setEnabled(false);
            continue;
        }
        status_[p]->setText(signed_in ? QStringLiteral("Signed in%1").arg(tokens_.at(p).account.isEmpty() ? QString() : QStringLiteral(" as ") + tokens_.at(p).account)
                                      : QStringLiteral("Not signed in"));
        sign_btn_[p]->setText(signed_in ? QStringLiteral("Sign out") : QStringLiteral("Sign in…"));
        sign_btn_[p]->setEnabled(true);
        backup_btn_[p]->setEnabled(signed_in);
    }
}

void OnlineBackupDialog::signIn(DriveProvider p) {
    status_[p]->setText(QStringLiteral("Waiting for you to sign in in the browser…"));
    sign_btn_[p]->setEnabled(false);
    QPointer<OnlineBackupDialog> self(this);
    const DriveAppConfig cfg = configs_.at(p);
    QThread* t = QThread::create([self, cfg, p]() {
        std::string err;
        auto tok = signInInteractive(cfg, &err, 300000, [](const QString& url) {
            QMetaObject::invokeMethod(qApp, [url]() { QDesktopServices::openUrl(QUrl(url)); }, Qt::QueuedConnection);
        });
        QMetaObject::invokeMethod(qApp, [self, tok, err, p]() {
            if (!self) return;
            if (tok) {
                self->tokens_[p] = *tok;
                std::string serr;
                saveDriveTokens(self->tokens_file_, self->tokens_, &serr);
            } else {
                QMessageBox::warning(self, QStringLiteral("Sign-in"), QString::fromStdString(err));
            }
            self->refresh();
        }, Qt::QueuedConnection);
    });
    connect(t, &QThread::finished, t, &QObject::deleteLater);
    t->start();
}

}  // namespace iao::ui
