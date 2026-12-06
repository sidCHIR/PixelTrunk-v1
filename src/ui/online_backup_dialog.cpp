#include "ui/online_backup_dialog.hpp"

#include "core/types.hpp"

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
#include <QComboBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QTreeWidget>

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
                                           "It gets permission to add its backup files and to read your files when you browse them, and the "
                                           "sign-in is stored encrypted for your Windows account."), this);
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

// ---------------------------------------------------------------------------------------------------------
// CloudBrowserDialog
// ---------------------------------------------------------------------------------------------------------
CloudBrowserDialog::CloudBrowserDialog(std::map<DriveProvider, DriveAppConfig> configs, std::wstring tokens_file, const ThemeTokens& theme,
                                       QWidget* parent)
    : QDialog(parent), configs_(std::move(configs)), tokens_file_(std::move(tokens_file)), theme_(theme) {
    setWindowTitle(QStringLiteral("Browse Online Drive"));
    resize(760, 540);
    auto* root = new QVBoxLayout(this);
    auto* top = new QHBoxLayout();
    provider_ = new QComboBox(this);
    provider_->setAccessibleName(QStringLiteral("Online drive"));
    top->addWidget(provider_);
    up_ = new QPushButton(QStringLiteral("↑ Up"), this);
    top->addWidget(up_);
    path_ = new QLabel(this);
    path_->setProperty("role", QStringLiteral("secondary"));
    top->addWidget(path_, 1);
    auto* signin = new QPushButton(QStringLiteral("Sign in…"), this);
    top->addWidget(signin);
    root->addLayout(top);
    list_ = new QTreeWidget(this);
    list_->setHeaderLabels({QStringLiteral("Name"), QStringLiteral("Size"), QStringLiteral("Modified")});
    list_->setRootIsDecorated(false);
    list_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    list_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    list_->setAccessibleName(QStringLiteral("Files"));
    root->addWidget(list_, 1);
    status_ = new QLabel(this);
    status_->setProperty("role", QStringLiteral("muted"));
    status_->setWordWrap(true);
    root->addWidget(status_);
    auto* btns = new QHBoxLayout();
    restore_ = new QPushButton(QStringLiteral("Restore This Backup…"), this);
    restore_->setToolTip(QStringLiteral("This folder is a PixelTrunk backup (it has manifest.json): download it and restore the project"));
    restore_->setVisible(false);
    btns->addWidget(restore_);
    btns->addStretch(1);
    auto* close = new QPushButton(QStringLiteral("Close"), this);
    import_ = new QPushButton(QStringLiteral("Download into Workspace"), this);
    import_->setProperty("variant", QStringLiteral("primary"));
    import_->setEnabled(false);
    btns->addWidget(close);
    btns->addWidget(import_);
    root->addLayout(btns);

    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    connect(provider_, &QComboBox::currentIndexChanged, this, [this](int) {
        stack_.clear();
        stack_.push_back({QString(), QStringLiteral("My files")});
        load();
    });
    connect(up_, &QPushButton::clicked, this, [this]() {
        if (stack_.size() > 1) {
            stack_.pop_back();
            load();
        }
    });
    connect(list_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* it, int) {
        const int i = it->data(0, Qt::UserRole).toInt();
        if (i < 0 || static_cast<std::size_t>(i) >= entries_.size() || !entries_[static_cast<std::size_t>(i)].is_folder) return;
        stack_.push_back({entries_[static_cast<std::size_t>(i)].id, entries_[static_cast<std::size_t>(i)].name});
        load();
    });
    connect(list_, &QTreeWidget::itemSelectionChanged, this, [this]() { import_->setEnabled(!list_->selectedItems().isEmpty()); });
    connect(import_, &QPushButton::clicked, this, [this]() {
        chosen_.clear();
        for (auto* it : list_->selectedItems()) {
            const int i = it->data(0, Qt::UserRole).toInt();
            if (i >= 0 && static_cast<std::size_t>(i) < entries_.size()) chosen_.push_back(entries_[static_cast<std::size_t>(i)]);
        }
        if (chosen_.empty()) return;
        action_ = Action::Import;
        accept();
    });
    connect(restore_, &QPushButton::clicked, this, [this]() {
        chosen_ = entries_;  // the whole backup folder
        backup_name_ = stack_.empty() ? QString() : stack_.back().second;
        action_ = Action::Restore;
        accept();
    });
    connect(signin, &QPushButton::clicked, this, [this]() {
        OnlineBackupDialog dlg(configs_, tokens_file_, theme_, this);
        dlg.exec();
        reloadProviders();
    });
    reloadProviders();
}

void CloudBrowserDialog::reloadProviders() {
    tokens_ = loadDriveTokens(tokens_file_);
    QSignalBlocker b(provider_);
    provider_->clear();
    for (DriveProvider p : {DriveProvider::GoogleDrive, DriveProvider::Dropbox, DriveProvider::OneDrive}) {
        if (!configs_.contains(p) || !configs_.at(p).configured() || !tokens_.contains(p) || !tokens_.at(p).valid()) continue;
        provider_->addItem(QStringLiteral("%1 · %2").arg(QString::fromLatin1(driveProviderName(p)), tokens_.at(p).account), static_cast<int>(p));
    }
    stack_.clear();
    stack_.push_back({QString(), QStringLiteral("My files")});
    if (provider_->count() == 0) {
        list_->clear();
        entries_.clear();
        status_->setText(QStringLiteral("Sign in to Google Drive, Dropbox or OneDrive first (Sign in…)."));
        path_->clear();
        return;
    }
    load();
}

void CloudBrowserDialog::load() {
    if (provider_->currentIndex() < 0) return;
    const DriveProvider p = static_cast<DriveProvider>(provider_->currentData().toInt());
    QStringList crumbs;
    for (const auto& [id, name] : stack_) crumbs << name;
    path_->setText(crumbs.join(QStringLiteral(" › ")));
    up_->setEnabled(stack_.size() > 1);
    list_->clear();
    entries_.clear();
    restore_->setVisible(false);
    import_->setEnabled(false);
    status_->setText(QStringLiteral("Loading…"));
    const quint64 ticket = ++ticket_;
    const DriveAppConfig cfg = configs_.at(p);
    DriveToken token = tokens_.at(p);
    const QString folder = stack_.back().first;
    const std::wstring tokens_file = tokens_file_;
    QPointer<CloudBrowserDialog> self(this);
    QThread* t = QThread::create([self, ticket, cfg, token, folder, tokens_file, p]() mutable {
        std::string err;
        auto entries = listDriveFolder(cfg, token, folder, &err);
        auto all = loadDriveTokens(tokens_file);
        if (all[p].access_token != token.access_token) {  // refreshed: keep it
            all[p] = token;
            saveDriveTokens(tokens_file, all);
        }
        QMetaObject::invokeMethod(qApp, [self, ticket, entries, err, token, p]() {
            if (!self || ticket != self->ticket_) return;
            self->tokens_[p] = token;
            if (!entries) {
                self->status_->setText(QString::fromStdString(err));
                return;
            }
            self->entries_ = *entries;
            bool backup = false;
            for (std::size_t i = 0; i < self->entries_.size(); ++i) {
                const auto& e = self->entries_[i];
                auto* it = new QTreeWidgetItem(self->list_);
                it->setText(0, (e.is_folder ? QStringLiteral("📁 ") : QString()) + e.name);
                it->setText(1, e.is_folder ? QString() : QString::fromStdString(formatByteSize(e.size)));
                it->setText(2, e.modified.left(10));
                it->setData(0, Qt::UserRole, static_cast<int>(i));
                backup = backup || (!e.is_folder && e.name == QLatin1String("manifest.json"));
            }
            self->restore_->setVisible(backup);
            self->status_->setText(self->entries_.empty() ? QStringLiteral("This folder is empty.")
                                                          : QStringLiteral("%1 item(s). Double-click a folder to open it; select files or folders "
                                                                           "to download them into the Workspace.").arg(self->entries_.size()));
        }, Qt::QueuedConnection);
    });
    connect(t, &QThread::finished, t, &QObject::deleteLater);
    t->start();
}

std::optional<DriveProvider> CloudBrowserDialog::provider() const {
    if (provider_->currentIndex() < 0) return std::nullopt;
    return static_cast<DriveProvider>(provider_->currentData().toInt());
}

DriveToken CloudBrowserDialog::tokenFor(DriveProvider p) const {
    const auto it = tokens_.find(p);
    return it == tokens_.end() ? DriveToken{} : it->second;
}

}  // namespace iao::ui
