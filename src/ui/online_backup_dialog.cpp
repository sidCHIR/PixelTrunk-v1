#include "ui/online_backup_dialog.hpp"

#include "core/types.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QDesktopServices>
#include <QGridLayout>
#include <QLabel>
#include <QCursor>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QThread>
#include <QUrl>
#include <QVBoxLayout>
#include "ui/icons.hpp"
#include <QStyle>
#include <QLineEdit>
#include <QFrame>
#include <QFormLayout>
#include <QFileInfo>
#include <QDir>
#include <QClipboard>
#include <QComboBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QTreeWidget>

namespace iao::ui {

namespace {

struct ProviderLook {
    QString name, letter, colour, console_url, console_label;
};
ProviderLook lookOf(DriveProvider p) {
    switch (p) {
        case DriveProvider::GoogleDrive:
            return {QStringLiteral("Google Drive"), QStringLiteral("G"), QStringLiteral("#1A73E8"),
                    QStringLiteral("https://console.cloud.google.com/apis/credentials"), QStringLiteral("Open Google Cloud Console")};
        case DriveProvider::Dropbox:
            return {QStringLiteral("Dropbox"), QStringLiteral("D"), QStringLiteral("#0061FE"), QStringLiteral("https://www.dropbox.com/developers/apps"),
                    QStringLiteral("Open Dropbox App Console")};
        case DriveProvider::OneDrive:
            return {QStringLiteral("OneDrive"), QStringLiteral("O"), QStringLiteral("#0F6CBD"),
                    QStringLiteral("https://entra.microsoft.com/#view/Microsoft_AAD_RegisteredApps/ApplicationsListBlade"),
                    QStringLiteral("Open Microsoft Entra")};
    }
    return {};
}

QLabel* providerBadge(DriveProvider p, QWidget* parent) {
    const ProviderLook look = lookOf(p);
    auto* b = new QLabel(look.letter, parent);
    b->setFixedSize(40, 40);
    b->setAlignment(Qt::AlignCenter);
    b->setStyleSheet(QStringLiteral("background-color: %1; color: white; border-radius: 12px; font-size: 17px; font-weight: 700;").arg(look.colour));
    return b;
}

QString setupSteps(DriveProvider p) {
    switch (p) {
        case DriveProvider::GoogleDrive:
            return QStringLiteral(
                "<ol style='margin-left:-20px'>"
                "<li>In Google Cloud Console create a project, enable the <b>Google Drive API</b>, and set up the OAuth consent screen "
                "(add yourself as a test user).</li>"
                "<li><b>Create credentials → OAuth client ID → Desktop app</b>. No redirect URI is needed.</li>"
                "<li>Paste the <b>Client ID</b> and <b>Client secret</b> below.</li></ol>");
        case DriveProvider::Dropbox:
            return QStringLiteral(
                "<ol style='margin-left:-20px'>"
                "<li>In the Dropbox App Console: <b>Create app → Scoped access → Full Dropbox</b>.</li>"
                "<li>Permissions: tick <b>files.content.write</b>, <b>files.content.read</b>, <b>files.metadata.read</b>, "
                "<b>account_info.read</b>.</li>"
                "<li>Settings → OAuth 2 → Redirect URIs: add the three addresses below.</li>"
                "<li>Paste the <b>App key</b> below (no secret is needed).</li></ol>");
        case DriveProvider::OneDrive:
            return QStringLiteral(
                "<ol style='margin-left:-20px'>"
                "<li>Microsoft Entra → <b>App registrations → New registration</b>, accounts in any organisation <b>and personal "
                "Microsoft accounts</b>.</li>"
                "<li>Authentication → <b>Add a platform → Mobile and desktop applications</b>, redirect URI below.</li>"
                "<li>API permissions: <b>Files.ReadWrite</b>, <b>offline_access</b>, <b>User.Read</b> (delegated).</li>"
                "<li>Paste the <b>Application (client) ID</b> below.</li></ol>");
    }
    return {};
}

QString redirectUris(DriveProvider p) {
    switch (p) {
        case DriveProvider::GoogleDrive: return {};
        case DriveProvider::Dropbox: return QStringLiteral("http://localhost:53682\nhttp://localhost:53683\nhttp://localhost:53684");
        case DriveProvider::OneDrive: return QStringLiteral("http://localhost");
    }
    return {};
}

}  // namespace

DriveSetupDialog::DriveSetupDialog(DriveProvider p, const DriveAppConfig& current, QWidget* parent) : QDialog(parent), provider_(p) {
    const ProviderLook look = lookOf(p);
    setWindowTitle(QStringLiteral("Connect %1").arg(look.name));
    setMinimumWidth(560);
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(22, 18, 22, 20);
    root->setSpacing(12);
    auto* head = new QHBoxLayout();
    head->setSpacing(14);
    head->addWidget(providerBadge(p, this), 0, Qt::AlignTop);
    auto* hcol = new QVBoxLayout();
    hcol->setSpacing(4);
    auto* t = new QLabel(QStringLiteral("One-time setup for %1").arg(look.name), this);
    t->setProperty("role", QStringLiteral("dialog-title"));
    auto* sub = new QLabel(QStringLiteral("Every app that signs in to %1 needs its own free registration. You do this once (about 5 minutes); "
                                          "after that, signing in is one click in your browser.").arg(look.name), this);
    sub->setWordWrap(true);
    sub->setProperty("role", QStringLiteral("secondary"));
    hcol->addWidget(t);
    hcol->addWidget(sub);
    head->addLayout(hcol, 1);
    root->addLayout(head);

    auto* card = new QFrame(this);
    card->setObjectName(QStringLiteral("Card"));
    auto* cl = new QVBoxLayout(card);
    cl->setContentsMargins(16, 12, 16, 14);
    cl->setSpacing(10);
    auto* steps = new QLabel(setupSteps(p), card);
    steps->setWordWrap(true);
    steps->setTextFormat(Qt::RichText);
    cl->addWidget(steps);
    auto* open = new QPushButton(renderIcon(QStringLiteral("link"), 14, QStringLiteral("#9AA0A6")), look.console_label, card);
    connect(open, &QPushButton::clicked, this, [url = look.console_url]() { QDesktopServices::openUrl(QUrl(url)); });
    cl->addWidget(open, 0, Qt::AlignLeft);
    const QString uris = redirectUris(p);
    if (!uris.isEmpty()) {
        auto* rl = new QHBoxLayout();
        auto* box = new QLabel(uris, card);
        box->setProperty("role", QStringLiteral("mono"));
        box->setTextInteractionFlags(Qt::TextSelectableByMouse);
        auto* copy = new QPushButton(QStringLiteral("Copy"), card);
        copy->setProperty("variant", QStringLiteral("ghost"));
        connect(copy, &QPushButton::clicked, this, [uris, copy]() {
            QApplication::clipboard()->setText(uris);
            copy->setText(QStringLiteral("Copied"));
        });
        rl->addWidget(box, 1);
        rl->addWidget(copy, 0, Qt::AlignTop);
        cl->addLayout(rl);
    }
    root->addWidget(card);

    auto* form = new QFormLayout();
    form->setHorizontalSpacing(14);
    form->setVerticalSpacing(10);
    id_ = new QLineEdit(current.client_id, this);
    id_->setPlaceholderText(p == DriveProvider::Dropbox ? QStringLiteral("App key") : QStringLiteral("Client ID"));
    form->addRow(p == DriveProvider::Dropbox ? QStringLiteral("App key") : QStringLiteral("Client ID"), id_);
    if (p == DriveProvider::GoogleDrive) {
        secret_ = new QLineEdit(current.client_secret, this);
        secret_->setEchoMode(QLineEdit::PasswordEchoOnEdit);
        secret_->setPlaceholderText(QStringLiteral("Client secret (Desktop apps' secret isn't confidential, but keep it private)"));
        form->addRow(QStringLiteral("Client secret"), secret_);
    }
    root->addLayout(form);
    auto* btns = new QHBoxLayout();
    auto* guide = new QLabel(QStringLiteral("Full guide: docs/ONLINE_BACKUP_SETUP.md in the PixelTrunk folder."), this);
    guide->setProperty("role", QStringLiteral("muted"));
    btns->addWidget(guide, 1);
    auto* cancel = new QPushButton(QStringLiteral("Cancel"), this);
    auto* save = new QPushButton(QStringLiteral("Save && Sign in"), this);
    save->setProperty("variant", QStringLiteral("primary"));
    save->setDefault(true);
    btns->addWidget(cancel);
    btns->addWidget(save);
    root->addLayout(btns);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(save, &QPushButton::clicked, this, [this]() {
        if (id_->text().trimmed().isEmpty()) {
            id_->setFocus();
            return;
        }
        if (secret_ && secret_->text().trimmed().isEmpty()) {
            secret_->setFocus();
            return;
        }
        accept();
    });
}

QString DriveSetupDialog::clientId() const { return id_->text().trimmed(); }
QString DriveSetupDialog::clientSecret() const { return secret_ ? secret_->text().trimmed() : QString(); }

OnlineBackupDialog::OnlineBackupDialog(std::map<DriveProvider, DriveAppConfig> configs, std::wstring tokens_file, const ThemeTokens& theme, QWidget* parent)
    : QDialog(parent), configs_(std::move(configs)), tokens_file_(std::move(tokens_file)), theme_(theme) {
    setWindowTitle(QStringLiteral("Online Drives"));
    setMinimumWidth(640);
    tokens_ = loadDriveTokens(tokens_file_);
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(22, 18, 22, 20);
    root->setSpacing(12);
    auto* title = new QLabel(QStringLiteral("Back up and browse your online drives"), this);
    title->setProperty("role", QStringLiteral("dialog-title"));
    root->addWidget(title);
    auto* note = new QLabel(QStringLiteral("You sign in on the provider's own page in your browser, so PixelTrunk never sees your password. "
                                           "The sign-in is kept encrypted for your user account on this PC."), this);
    note->setWordWrap(true);
    note->setProperty("role", QStringLiteral("secondary"));
    root->addWidget(note);
    root->addSpacing(4);
    for (DriveProvider p : {DriveProvider::GoogleDrive, DriveProvider::Dropbox, DriveProvider::OneDrive}) {
        auto* card = new QFrame(this);
        card->setObjectName(QStringLiteral("Card"));
        // OneDrive is paused until PixelTrunk has a Microsoft app registration; its card only appears once a build or
        // a developer cloud_apps.json provides one, so users never see a button that can't work.
        card->setVisible(p != DriveProvider::OneDrive || (configs_.contains(p) && configs_.at(p).configured()));
        auto* h = new QHBoxLayout(card);
        h->setContentsMargins(14, 12, 14, 12);
        h->setSpacing(14);
        h->addWidget(providerBadge(p, card));
        auto* col = new QVBoxLayout();
        col->setSpacing(3);
        auto* name_row = new QHBoxLayout();
        name_row->setSpacing(8);
        auto* name = new QLabel(lookOf(p).name, card);
        QFont nf = name->font();
        nf.setPixelSize(14);
        nf.setWeight(QFont::DemiBold);
        name->setFont(nf);
        pill_[p] = new QLabel(card);
        name_row->addWidget(name);
        name_row->addWidget(pill_[p]);
        name_row->addStretch(1);
        col->addLayout(name_row);
        status_[p] = new QLabel(card);
        status_[p]->setProperty("role", QStringLiteral("muted"));
        status_[p]->setWordWrap(true);
        col->addWidget(status_[p]);
        h->addLayout(col, 1);
        sign_btn_[p] = new QPushButton(card);
        backup_btn_[p] = new QPushButton(QStringLiteral("Back up now"), card);
        backup_btn_[p]->setProperty("variant", QStringLiteral("primary"));
        h->addWidget(sign_btn_[p]);
        h->addWidget(backup_btn_[p]);
        root->addWidget(card);
        connect(sign_btn_[p], &QPushButton::clicked, this, [this, p]() {
            if (!configs_.at(p).configured()) {
                return;
            } else if (tokens_.contains(p) && tokens_[p].valid()) {
                tokens_.erase(p);
                saveDriveTokens(tokens_file_, tokens_);
                refresh();
            } else {
                signIn(p);
            }
        });
        connect(backup_btn_[p], &QPushButton::clicked, this, [this, p]() {
            if (!configs_.at(p).configured()) {
                setUp(p);
                return;
            }
            if (!(tokens_.contains(p) && tokens_[p].valid())) {
                signIn(p);
                return;
            }
            chosen_ = p;
            accept();
        });
    }
    files_ = new QCheckBox(QStringLiteral("Include Workspace files (untick to back up only tags, notes, credits and the manifest)"), this);
    files_->setChecked(true);
    root->addSpacing(2);
    root->addWidget(files_);
    auto* btns = new QHBoxLayout();
    // App keys are the developer's job (they ship with the release in cloud_apps.json). This small link stays for
    // people who build PixelTrunk themselves; ordinary users never need it.
    auto* dev = new QPushButton(QStringLiteral("Developer: app keys…"), this);
    dev->setProperty("variant", QStringLiteral("link"));
    dev->setCursor(Qt::PointingHandCursor);
    connect(dev, &QPushButton::clicked, this, [this]() {
        QMenu m(this);
        for (DriveProvider p : {DriveProvider::GoogleDrive, DriveProvider::Dropbox, DriveProvider::OneDrive})
            m.addAction(lookOf(p).name, this, [this, p]() { setUp(p); });
        m.exec(QCursor::pos());
    });
    btns->addWidget(dev);
    btns->addStretch(1);
    auto* close = new QPushButton(QStringLiteral("Close"), this);
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    btns->addWidget(close);
    root->addLayout(btns);
    refresh();
}

void OnlineBackupDialog::setUp(DriveProvider p) {
    DriveSetupDialog dlg(p, configs_.at(p), this);
    if (dlg.exec() != QDialog::Accepted) return;
    const std::wstring data_dir = QFileInfo(QString::fromStdWString(tokens_file_)).absolutePath().toStdWString();
    std::string err;
    if (!saveDriveAppConfig(QDir::toNativeSeparators(QString::fromStdWString(data_dir)).toStdWString(), p, dlg.clientId(), dlg.clientSecret(), &err)) {
        QMessageBox::warning(this, QStringLiteral("Online drives"), QString::fromStdString(err));
        return;
    }
    configs_[p].client_id = dlg.clientId();
    configs_[p].client_secret = dlg.clientSecret();
    refresh();
    signIn(p);
}

bool OnlineBackupDialog::includeWorkspaceFiles() const { return files_->isChecked(); }

DriveToken OnlineBackupDialog::tokenFor(DriveProvider p) const {
    auto it = tokens_.find(p);
    return it == tokens_.end() ? DriveToken{} : it->second;
}

void OnlineBackupDialog::refresh() {
    auto pill = [this](DriveProvider p, const QString& text, const char* role) {
        pill_[p]->setText(text);
        pill_[p]->setProperty("role", QString::fromLatin1(role));
        pill_[p]->style()->unpolish(pill_[p]);
        pill_[p]->style()->polish(pill_[p]);
    };
    for (const auto& [p, cfg] : configs_) {
        if (!status_.contains(p)) continue;
        const bool signed_in = tokens_.contains(p) && tokens_.at(p).valid();
        sign_btn_[p]->setEnabled(true);
        if (!cfg.configured()) {
            pill(p, QStringLiteral("Not available"), "pill-idle");
            status_[p]->setText(QStringLiteral("This copy of PixelTrunk was released without %1 sign-in. Update to a release that includes it.")
                                    .arg(lookOf(p).name));
            sign_btn_[p]->setText(QStringLiteral("Sign in"));
            sign_btn_[p]->setProperty("variant", QStringLiteral("primary"));
            sign_btn_[p]->setEnabled(false);
            backup_btn_[p]->setVisible(false);
        } else if (signed_in) {
            pill(p, QStringLiteral("Connected"), "pill-ok");
            const QString acc = tokens_.at(p).account;
            status_[p]->setText(acc.isEmpty() ? QStringLiteral("Signed in.") : QStringLiteral("Signed in as %1").arg(acc));
            sign_btn_[p]->setText(QStringLiteral("Sign out"));
            sign_btn_[p]->setProperty("variant", QStringLiteral("ghost"));
            backup_btn_[p]->setVisible(true);
            backup_btn_[p]->setEnabled(true);
        } else {
            pill(p, QStringLiteral("Not signed in"), "pill-idle");
            status_[p]->setText(QStringLiteral("Opens %1 in your browser. Sign in, press Allow, and you're done.").arg(lookOf(p).name));
            sign_btn_[p]->setText(QStringLiteral("Sign in with %1").arg(lookOf(p).name));
            sign_btn_[p]->setProperty("variant", QStringLiteral("primary"));
            backup_btn_[p]->setVisible(false);
        }
        sign_btn_[p]->style()->unpolish(sign_btn_[p]);
        sign_btn_[p]->style()->polish(sign_btn_[p]);
    }
}

void OnlineBackupDialog::signIn(DriveProvider p) {
    status_[p]->setText(QStringLiteral("Your browser is open: finish signing in there, then come back here…"));
    sign_btn_[p]->setText(QStringLiteral("Waiting…"));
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
    up_ = new QPushButton(renderIcon(QStringLiteral("arrow_up"), 14, theme_.text_secondary), QStringLiteral("Up"), this);
    top->addWidget(up_);
    path_ = new QLabel(this);
    path_->setProperty("role", QStringLiteral("secondary"));
    top->addWidget(path_, 1);
    signin_ = new QPushButton(renderIcon(QStringLiteral("cloud"), 14, theme_.text_secondary), QStringLiteral("Drives…"), this);
    auto* signin = signin_;
    top->addWidget(signin);
    root->addLayout(top);
    list_ = new QTreeWidget(this);
    list_->setHeaderLabels({QStringLiteral("Name"), QStringLiteral("Size"), QStringLiteral("Modified")});
    list_->setRootIsDecorated(false);
    list_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    list_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    list_->setAccessibleName(QStringLiteral("Files"));
    list_->setProperty("boxed", true);
    root->addWidget(list_, 1);
    // Empty state shown instead of the list until a drive is connected.
    empty_ = new QFrame(this);
    empty_->setObjectName(QStringLiteral("Card"));
    {
        auto* el = new QVBoxLayout(empty_);
        el->setContentsMargins(30, 40, 30, 40);
        el->setSpacing(10);
        el->addStretch(1);
        auto* ic = new QLabel(empty_);
        ic->setPixmap(renderIconPixmap(QStringLiteral("cloud"), 40, theme_.accent));
        ic->setAlignment(Qt::AlignCenter);
        auto* et = new QLabel(QStringLiteral("Connect an online drive"), empty_);
        et->setProperty("role", QStringLiteral("dialog-title"));
        et->setAlignment(Qt::AlignCenter);
        auto* ex = new QLabel(QStringLiteral("Browse Google Drive or Dropbox here, download assets straight into your Workspace, and "
                                             "restore PixelTrunk backups from the cloud."), empty_);
        ex->setWordWrap(true);
        ex->setAlignment(Qt::AlignCenter);
        ex->setProperty("role", QStringLiteral("secondary"));
        auto* go = new QPushButton(QStringLiteral("Connect a Drive…"), empty_);
        go->setProperty("variant", QStringLiteral("primary"));
        go->setMinimumWidth(180);
        connect(go, &QPushButton::clicked, this, [this]() {
            OnlineBackupDialog dlg(configs_, tokens_file_, theme_, this);
            dlg.exec();
            reloadProviders();
        });
        el->addWidget(ic);
        el->addWidget(et);
        el->addWidget(ex);
        el->addSpacing(6);
        el->addWidget(go, 0, Qt::AlignCenter);
        el->addStretch(1);
    }
    root->insertWidget(root->indexOf(list_), empty_, 1);
    empty_->setVisible(false);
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
    configs_ = loadDriveAppConfigs(QDir::toNativeSeparators(QFileInfo(QString::fromStdWString(tokens_file_)).absolutePath()).toStdWString());
    QSignalBlocker b(provider_);
    provider_->clear();
    for (DriveProvider p : {DriveProvider::GoogleDrive, DriveProvider::Dropbox, DriveProvider::OneDrive}) {
        if (!configs_.contains(p) || !configs_.at(p).configured() || !tokens_.contains(p) || !tokens_.at(p).valid()) continue;
        provider_->addItem(QStringLiteral("%1 · %2").arg(QString::fromLatin1(driveProviderName(p)), tokens_.at(p).account), static_cast<int>(p));
    }
    stack_.clear();
    stack_.push_back({QString(), QStringLiteral("My files")});
    provider_->setVisible(provider_->count() > 0);
    up_->setVisible(provider_->count() > 0);
    empty_->setVisible(provider_->count() == 0);
    signin_->setVisible(provider_->count() > 0);
    import_->setVisible(provider_->count() > 0);
    list_->setVisible(provider_->count() > 0);
    path_->setVisible(provider_->count() > 0);
    if (provider_->count() == 0) {
        list_->clear();
        entries_.clear();
        status_->clear();
        path_->clear();
        provider_->setVisible(false);
        up_->setVisible(false);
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
                it->setText(0, e.name);
                if (e.is_folder) it->setIcon(0, renderIcon(QStringLiteral("folder"), 16, self->theme_.accent));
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
