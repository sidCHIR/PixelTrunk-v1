#include "ui/feature_dialogs.hpp"

#include <QDesktopServices>
#include <QUrl>
#include <QListWidget>
#include <QFileDialog>
#include <QDir>
#include <QCheckBox>
#include "platform/windows_platform.hpp"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

namespace iao::ui {

// ---------------------------------------------------------------------------------------------------------
// PackInfoDialog
// ---------------------------------------------------------------------------------------------------------
PackInfoDialog::PackInfoDialog(const SourcePackInfo& initial, const ThemeTokens& tokens, QWidget* parent)
    : QDialog(parent), base_(initial) {
    setWindowTitle(QStringLiteral("Pack Info & License"));
    setModal(true);
    setMinimumWidth(520);
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 18, 18, 14);
    root->setSpacing(12);

    auto* intro = new QLabel(
        QStringLiteral("Recorded once for this Source pack and used for every asset that comes from it "
                       "(credits export, “Copy Credit Line”).\n%1")
            .arg(QString::fromStdWString(initial.root)),
        this);
    intro->setWordWrap(true);
    intro->setProperty("role", QStringLiteral("muted"));
    root->addWidget(intro);

    auto* form = new QFormLayout();
    form->setLabelAlignment(Qt::AlignRight);
    name_ = new QLineEdit(QString::fromStdString(initial.pack_name), this);
    name_->setPlaceholderText(QStringLiteral("e.g. Tiny Dungeon"));
    creator_ = new QLineEdit(QString::fromStdString(initial.creator), this);
    creator_->setPlaceholderText(QStringLiteral("e.g. Kenney"));
    version_ = new QLineEdit(QString::fromStdString(initial.version), this);
    version_->setPlaceholderText(QStringLiteral("e.g. 1.2"));
    url_ = new QLineEdit(QString::fromStdString(initial.url), this);
    url_->setPlaceholderText(QStringLiteral("https://…"));
    license_ = new QComboBox(this);
    license_->setEditable(true);
    license_->addItems({QString(), QStringLiteral("CC0 1.0"), QStringLiteral("CC BY 4.0"), QStringLiteral("CC BY-SA 4.0"),
                        QStringLiteral("CC BY-NC 4.0"), QStringLiteral("MIT"), QStringLiteral("OFL 1.1"),
                        QStringLiteral("Commercial license"), QStringLiteral("Custom / see notes")});
    license_->setCurrentText(QString::fromStdString(initial.license));
    credit_ = new QPlainTextEdit(QString::fromStdString(initial.credit_line), this);
    credit_->setPlaceholderText(QStringLiteral("Exact attribution text required by the license"));
    credit_->setFixedHeight(64);
    notes_ = new QPlainTextEdit(QString::fromStdString(initial.notes), this);
    notes_->setFixedHeight(56);
    form->addRow(QStringLiteral("Pack name"), name_);
    form->addRow(QStringLiteral("Creator"), creator_);
    form->addRow(QStringLiteral("Version"), version_);
    form->addRow(QStringLiteral("URL"), url_);
    form->addRow(QStringLiteral("License"), license_);
    form->addRow(QStringLiteral("Credit line"), credit_);
    {
        std::wstring lf = initial.license_file;
        if (lf.empty()) lf = findLicenseFile(initial.root);  // suggest one the first time
        license_file_ = new QLineEdit(QString::fromStdWString(lf), this);
        license_file_->setPlaceholderText(QStringLiteral("LICENSE.txt in the pack (optional)"));
        auto* row = new QWidget(this);
        auto* h = new QHBoxLayout(row);
        h->setContentsMargins(0, 0, 0, 0);
        h->addWidget(license_file_, 1);
        auto* browse = new QPushButton(QStringLiteral("Browse…"), row);
        auto* open = new QPushButton(QStringLiteral("Open"), row);
        h->addWidget(browse);
        h->addWidget(open);
        connect(browse, &QPushButton::clicked, this, [this, root_dir = QString::fromStdWString(initial.root)]() {
            const QString f = QFileDialog::getOpenFileName(this, QStringLiteral("Licence file"), root_dir);
            if (!f.isEmpty()) license_file_->setText(QDir::toNativeSeparators(f));
        });
        connect(open, &QPushButton::clicked, this, [this]() {
            if (!license_file_->text().trimmed().isEmpty())
                QDesktopServices::openUrl(QUrl::fromLocalFile(license_file_->text().trimmed()));
        });
        form->addRow(QStringLiteral("Licence file"), row);
    }
    form->addRow(QStringLiteral("Notes"), notes_);
    root->addLayout(form);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);
    Q_UNUSED(tokens);
}

SourcePackInfo PackInfoDialog::result() const {
    SourcePackInfo r = base_;
    r.pack_name = name_->text().trimmed().toStdString();
    r.creator = creator_->text().trimmed().toStdString();
    r.version = version_->text().trimmed().toStdString();
    r.url = url_->text().trimmed().toStdString();
    r.license = license_->currentText().trimmed().toStdString();
    r.credit_line = credit_->toPlainText().trimmed().toStdString();
    r.notes = notes_->toPlainText().trimmed().toStdString();
    r.license_file = QDir::toNativeSeparators(license_file_->text().trimmed()).toStdWString();
    return r;
}

std::wstring findLicenseFile(const std::wstring& pack_root) {
    if (pack_root.empty()) return {};
    const QDir root(QString::fromStdWString(pack_root));
    if (!root.exists()) return {};
    auto score = [](const QString& name) {
        const QString n = name.toLower();
        if (n == QStringLiteral("license") || n == QStringLiteral("licence") || n.startsWith(QStringLiteral("license.")) ||
            n.startsWith(QStringLiteral("licence."))) return 3;
        if (n.startsWith(QStringLiteral("copying"))) return 2;
        if (n.contains(QStringLiteral("license")) || n.contains(QStringLiteral("licence"))) return 1;
        return 0;
    };
    QString best;
    int best_score = 0;
    auto consider = [&](const QDir& d) {
        for (const QFileInfo& fi : d.entryInfoList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name)) {
            const int sc = score(fi.fileName());
            if (sc > best_score) best_score = sc, best = fi.absoluteFilePath();
        }
    };
    consider(root);
    if (best_score < 3) {
        for (const QFileInfo& sub : root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) consider(QDir(sub.absoluteFilePath()));
    }
    return best.isEmpty() ? std::wstring() : QDir::toNativeSeparators(best).toStdWString();
}

AssetCreditDialog::AssetCreditDialog(const QString& asset_name, const AssetCreditOverride& initial, const ResolvedCredit& pack,
                                     QWidget* parent)
    : QDialog(parent), base_(initial) {
    setWindowTitle(QStringLiteral("Credits for This Asset"));
    setModal(true);
    setMinimumWidth(500);
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 18, 18, 14);
    root->setSpacing(12);
    auto* intro = new QLabel(QStringLiteral("<b>%1</b><br>Fill in only what differs from the pack%2. Empty fields use the pack's values.")
                                 .arg(asset_name.toHtmlEscaped(),
                                      pack.pack_name.empty() ? QString() : QStringLiteral(" (%1)").arg(QString::fromStdString(pack.pack_name).toHtmlEscaped())),
                             this);
    intro->setWordWrap(true);
    root->addWidget(intro);
    auto* form = new QFormLayout();
    creator_ = new QLineEdit(QString::fromStdString(initial.creator), this);
    creator_->setPlaceholderText(pack.creator.empty() ? QStringLiteral("Unknown") : QString::fromStdString(pack.creator));
    license_ = new QLineEdit(QString::fromStdString(initial.license), this);
    license_->setPlaceholderText(pack.license.empty() ? QStringLiteral("Unknown") : QString::fromStdString(pack.license));
    credit_ = new QPlainTextEdit(QString::fromStdString(initial.credit_line), this);
    credit_->setPlaceholderText(pack.credit_line.empty() ? QStringLiteral("Exact attribution text") : QString::fromStdString(pack.credit_line));
    credit_->setFixedHeight(64);
    form->addRow(QStringLiteral("Creator"), creator_);
    form->addRow(QStringLiteral("License"), license_);
    form->addRow(QStringLiteral("Credit line"), credit_);
    root->addLayout(form);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    if (!initial.empty()) {
        auto* clear = buttons->addButton(QStringLiteral("Use Pack Credits"), QDialogButtonBox::ResetRole);
        connect(clear, &QPushButton::clicked, this, [this]() {
            cleared_ = true;
            accept();
        });
    }
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);
}

AssetCreditOverride AssetCreditDialog::result() const {
    AssetCreditOverride r = base_;
    if (cleared_) {
        r.creator.clear(), r.license.clear(), r.credit_line.clear();
        return r;
    }
    r.creator = creator_->text().trimmed().toStdString();
    r.license = license_->text().trimmed().toStdString();
    r.credit_line = credit_->toPlainText().trimmed().toStdString();
    return r;
}

std::optional<AssetCreditOverride> AssetCreditDialog::edit(QWidget* parent, const QString& asset_name, const AssetCreditOverride& initial,
                                                           const ResolvedCredit& pack_values) {
    AssetCreditDialog dlg(asset_name, initial, pack_values, parent);
    if (dlg.exec() != QDialog::Accepted) return std::nullopt;
    return dlg.result();
}

std::optional<SourcePackInfo> PackInfoDialog::edit(QWidget* parent, const SourcePackInfo& initial, const ThemeTokens& tokens) {
    PackInfoDialog dlg(initial, tokens, parent);
    if (dlg.exec() != QDialog::Accepted) return std::nullopt;
    return dlg.result();
}

// ---------------------------------------------------------------------------------------------------------
// LibraryHealthDialog
// ---------------------------------------------------------------------------------------------------------
QString LibraryHealthDialog::reportText(const LibraryHealthData& d) {
    QString t;
    auto line = [&](const QString& s) { t += s + QLatin1Char('\n'); };
    auto list = [&](const QString& title, const std::vector<std::wstring>& items, std::size_t max_items = 25) {
        if (items.empty()) return;
        line(QString());
        line(QStringLiteral("%1 (%2)").arg(title).arg(items.size()));
        for (std::size_t i = 0; i < items.size() && i < max_items; ++i) {
            line(QStringLiteral("  • ") + QString::fromStdWString(items[i]));
        }
        if (items.size() > max_items) line(QStringLiteral("  …and %1 more").arg(items.size() - max_items));
    };
    line(QStringLiteral("Indexed: %1 assets in %2 folders").arg(d.asset_count).arg(d.folder_count));
    const bool clean = d.diagnostics.empty() && d.unavailable_roots.empty() && d.decode_failures == 0;
    line(clean ? QStringLiteral("Status: healthy — every reachable folder was indexed.")
               : QStringLiteral("Status: some items need attention (details below)."));
    if (d.online_only > 0) {
        line(QStringLiteral("Cloud files not downloaded: %1 (indexed; previews load when opened)").arg(d.online_only));
    }
    if (d.not_yet_probed > 0) line(QStringLiteral("Still reading image headers: %1").arg(d.not_yet_probed));
    list(QStringLiteral("Unavailable Workspace/Source folders — reconnect them from the sidebar"), d.unavailable_roots);
    list(QStringLiteral("Folders that could not be read (permissions, disconnected drive or share)"),
         d.diagnostics.unreadable_dirs);
    list(QStringLiteral("Linked folders skipped (symlinks / junctions are never followed — link the target as a "
                        "Source instead)"),
         d.diagnostics.skipped_links);
    list(QStringLiteral("Folders nested deeper than %1 levels").arg(DirectoryScanner::kMaxDirectoryDepth),
         d.diagnostics.depth_limited);
    if (d.decode_failures > 0) {
        list(QStringLiteral("Unreadable or unsupported images (%1 total; sample)").arg(d.decode_failures), d.broken_files);
    }
    line(QString());
    line(QStringLiteral("Cache: %1 thumbnails (%2), %3 metadata records")
             .arg(d.cache.thumb_count)
             .arg(QString::fromStdString(formatByteSize(d.cache.thumb_bytes)))
             .arg(d.cache.meta_count));
    if (!d.log_path.empty()) line(QStringLiteral("Log: ") + QString::fromStdWString(d.log_path));
    return t;
}

LibraryHealthDialog::LibraryHealthDialog(const LibraryHealthData& data, const ThemeTokens& tokens, QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(QStringLiteral("Library Health"));
    setModal(true);
    resize(680, 520);
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 18, 18, 14);
    root->setSpacing(10);
    auto* text = new QPlainTextEdit(reportText(data), this);
    text->setReadOnly(true);
    text->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    root->addWidget(text, 1);

    auto* row = new QHBoxLayout();
    auto* copy = new QPushButton(QStringLiteral("Copy Report"), this);
    auto* logs = new QPushButton(QStringLiteral("Open Log Folder"), this);
    auto* clear = new QPushButton(QStringLiteral("Clear Thumbnail Cache"), this);
    auto* rescan = new QPushButton(QStringLiteral("Rescan Library"), this);
    auto* close = new QPushButton(QStringLiteral("Close"), this);
    rescan->setDefault(true);
    row->addWidget(copy);
    row->addWidget(logs);
    row->addStretch(1);
    row->addWidget(clear);
    row->addWidget(rescan);
    row->addWidget(close);
    root->addLayout(row);
    logs->setEnabled(!data.log_path.empty());
    connect(copy, &QPushButton::clicked, this, [text]() { QApplication::clipboard()->setText(text->toPlainText()); });
    connect(logs, &QPushButton::clicked, this, [this]() { action_ = Action::OpenLogFolder; accept(); });
    connect(clear, &QPushButton::clicked, this, [this]() { action_ = Action::ClearCache; accept(); });
    connect(rescan, &QPushButton::clicked, this, [this]() { action_ = Action::Rescan; accept(); });
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    Q_UNUSED(tokens);
}

LibraryHealthDialog::Action LibraryHealthDialog::show(QWidget* parent, const LibraryHealthData& data, const ThemeTokens& tokens) {
    LibraryHealthDialog dlg(data, tokens, parent);
    dlg.exec();
    return dlg.chosenAction();
}

// ---------------------------------------------------------------------------
// CloudFolderDialog
// ---------------------------------------------------------------------------
CloudFolderDialog::CloudFolderDialog(Purpose purpose, std::vector<platform::CloudFolder> folders, const ThemeTokens&, QWidget* parent)
    : QDialog(parent), purpose_(purpose), folders_(std::move(folders)) {
    const bool backup = purpose_ == Purpose::Backup;
    setWindowTitle(backup ? QStringLiteral("Back up project") : QStringLiteral("Add a cloud folder"));
    setMinimumWidth(560);
    setModal(true);
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 16);
    root->setSpacing(10);

    auto* title = new QLabel(backup ? QStringLiteral("Where should the backup go?")
                                    : QStringLiteral("Add assets from Dropbox, Google Drive or OneDrive"), this);
    QFont tf = title->font();
    tf.setPixelSize(16);
    tf.setWeight(QFont::DemiBold);
    title->setFont(tf);
    root->addWidget(title);

    auto* note = new QLabel(
        backup ? QStringLiteral("Pick a cloud folder and its desktop app uploads the backup for you. "
                                "Source packs are listed in the backup, not copied, so it stays small.")
               : QStringLiteral("PixelTrunk uses the folders that the Dropbox, Google Drive and OneDrive desktop apps keep in sync. "
                                "There is nothing to sign in to here, and your files stay protected as a Source."),
        this);
    note->setProperty("role", QStringLiteral("secondary"));
    note->setWordWrap(true);
    root->addWidget(note);

    list_ = new QListWidget(this);
    list_->setMinimumHeight(150);
    list_->setAccessibleName(QStringLiteral("Cloud folders found on this PC"));
    for (const auto& f : folders_) {
        auto* item = new QListWidgetItem(QStringLiteral("%1\n%2").arg(QString::fromStdWString(f.label), QString::fromStdWString(f.path)), list_);
        item->setData(Qt::UserRole, QString::fromStdWString(f.path));
    }
    if (folders_.empty()) {
        auto* item = new QListWidgetItem(
            QStringLiteral("No Dropbox, Google Drive or OneDrive folder found.\n"
                           "Install the provider's desktop app and sign in there, or use “Choose another folder…”."), list_);
        item->setFlags(Qt::NoItemFlags);
    } else {
        list_->setCurrentRow(0);
    }
    root->addWidget(list_, 1);

    if (backup) {
        chk_files_ = new QCheckBox(QStringLiteral("Include Workspace files (uncheck for a metadata-only backup)"), this);
        chk_files_->setChecked(true);
        root->addWidget(chk_files_);
    }

    auto* btns = new QHBoxLayout();
    auto* other = new QPushButton(QStringLiteral("Choose another folder…"), this);
    other->setProperty("variant", QStringLiteral("ghost"));
    connect(other, &QPushButton::clicked, this, [this]() {
        const QString dir = QFileDialog::getExistingDirectory(this, QStringLiteral("Choose a folder"));
        if (dir.isEmpty()) return;
        chosen_ = QDir::toNativeSeparators(dir).toStdWString();
        if (chk_files_) include_files_ = chk_files_->isChecked();
        accept();
    });
    btns->addWidget(other);
    btns->addStretch(1);
    auto* cancel = new QPushButton(QStringLiteral("Cancel"), this);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    btns->addWidget(cancel);
    if (!backup) {
        auto* inside = new QPushButton(QStringLiteral("Pick a subfolder…"), this);
        inside->setEnabled(!folders_.empty());
        connect(inside, &QPushButton::clicked, this, [this]() { choose(true); });
        btns->addWidget(inside);
    }
    auto* ok = new QPushButton(backup ? QStringLiteral("Back up here") : QStringLiteral("Add whole folder"), this);
    ok->setProperty("variant", QStringLiteral("primary"));
    ok->setEnabled(!folders_.empty());
    ok->setDefault(true);
    connect(ok, &QPushButton::clicked, this, [this]() { choose(false); });
    btns->addWidget(ok);
    root->addLayout(btns);
}

void CloudFolderDialog::choose(bool browse_inside) {
    QListWidgetItem* it = list_->currentItem();
    if (!it || !(it->flags() & Qt::ItemIsEnabled)) return;
    QString path = it->data(Qt::UserRole).toString();
    if (browse_inside) {
        const QString dir = QFileDialog::getExistingDirectory(this, QStringLiteral("Pick a folder inside %1").arg(path), path);
        if (dir.isEmpty()) return;
        path = QDir::toNativeSeparators(dir);
    }
    chosen_ = path.toStdWString();
    if (chk_files_) include_files_ = chk_files_->isChecked();
    accept();
}

// ---------------------------------------------------------------------------
// EngineLinkDialog
// ---------------------------------------------------------------------------
EngineLinkDialog::EngineLinkDialog(const EngineLink& link, bool is_new, const ThemeTokens&, QWidget* parent)
    : QDialog(parent), base_(link) {
    const QString engine = QString::fromLatin1(engineKindName(link.kind));
    setWindowTitle(is_new ? QStringLiteral("Link %1 project").arg(engine) : QStringLiteral("%1 link settings").arg(engine));
    setMinimumWidth(560);
    setModal(true);
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 16);
    root->setSpacing(10);

    auto* title = new QLabel(QStringLiteral("%1 · %2").arg(QString::fromStdString(link.name), engine), this);
    QFont tf = title->font();
    tf.setPixelSize(17);
    tf.setWeight(QFont::DemiBold);
    title->setFont(tf);
    root->addWidget(title);
    auto* meta = new QLabel(QStringLiteral("%1%2").arg(
                                link.engine_version.empty() ? QString() : QStringLiteral("Version %1 · ").arg(QString::fromStdString(link.engine_version)),
                                QString::fromStdWString(link.project_root)),
                            this);
    meta->setProperty("role", QStringLiteral("mono"));
    meta->setWordWrap(true);
    root->addWidget(meta);

    QString how;
    switch (link.kind) {
        case EngineKind::Godot:
            how = QStringLiteral("Godot imports new files as soon as its editor window gets focus. References use res:// paths.");
            break;
        case EngineKind::Unity:
            how = QStringLiteral("Unity imports files placed under Assets/ automatically and keeps their .meta GUIDs when a file is replaced. "
                                 "glTF needs the glTFast package.");
            break;
        case EngineKind::Unreal:
            how = QStringLiteral("Unreal imports files dropped into Content/ when “Monitor Content Directories” is on "
                                 "(Editor Preferences › Loading & Saving, on by default). References use /Game/ paths.");
            break;
    }
    auto* howl = new QLabel(how, this);
    howl->setProperty("role", QStringLiteral("secondary"));
    howl->setWordWrap(true);
    root->addWidget(howl);

    auto* form = new QFormLayout();
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(8);
    auto* sub_row = new QHBoxLayout();
    subdir_ = new QLineEdit(QString::fromStdWString(link.import_subdir), this);
    subdir_->setAccessibleName(QStringLiteral("Import folder inside the engine project"));
    auto* browse = new QPushButton(QStringLiteral("Browse…"), this);
    connect(browse, &QPushButton::clicked, this, [this]() {
        const QString start = QString::fromStdWString(base_.project_root);
        const QString dir = QFileDialog::getExistingDirectory(this, QStringLiteral("Import folder"), start);
        if (dir.isEmpty()) return;
        const QString rel = QDir(start).relativeFilePath(dir);
        if (rel.startsWith(QStringLiteral(".."))) return;  // must stay inside the engine project
        subdir_->setText(QDir::toNativeSeparators(rel));
    });
    sub_row->addWidget(subdir_, 1);
    sub_row->addWidget(browse);
    form->addRow(QStringLiteral("Import into"), sub_row);

    layout_ = new QComboBox(this);
    layout_->addItem(QStringLiteral("Keep folder structure"));
    layout_->addItem(QStringLiteral("Put everything in one folder"));
    layout_->setCurrentIndex(link.layout == EngineFolderLayout::Flat ? 1 : 0);
    form->addRow(QStringLiteral("Folders"), layout_);

    collision_ = new QComboBox(this);
    collision_->addItem(QStringLiteral("Replace it (engine references stay intact)"));
    collision_->addItem(QStringLiteral("Keep both (adds “(2)”)"));
    collision_->addItem(QStringLiteral("Skip it"));
    collision_->setCurrentIndex(link.collision == EngineCollision::KeepBoth ? 1 : link.collision == EngineCollision::Skip ? 2 : 0);
    form->addRow(QStringLiteral("If a file exists"), collision_);
    rename_ = new QLineEdit(QString::fromStdWString(link.rename_pattern), this);
    rename_->setPlaceholderText(QStringLiteral("Keep names  (or e.g. spr_{name}, {folder}_{name})"));
    rename_->setAccessibleName(QStringLiteral("Naming rule when sending"));
    form->addRow(QStringLiteral("Rename on send"), rename_);
    root->addLayout(form);

    default_ = new QCheckBox(QStringLiteral("Use as the default “Send to” engine for this project"), this);
    default_->setChecked(link.is_default || is_new);
    root->addWidget(default_);

    auto* btns = new QHBoxLayout();
    btns->addStretch(1);
    auto* cancel = new QPushButton(QStringLiteral("Cancel"), this);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    auto* ok = new QPushButton(is_new ? QStringLiteral("Link project") : QStringLiteral("Save"), this);
    ok->setProperty("variant", QStringLiteral("primary"));
    ok->setDefault(true);
    connect(ok, &QPushButton::clicked, this, &QDialog::accept);
    btns->addWidget(cancel);
    btns->addWidget(ok);
    root->addLayout(btns);
}

EngineLink EngineLinkDialog::result() const {
    EngineLink l = base_;
    QString sub = QDir::toNativeSeparators(subdir_->text().trimmed());
    while (sub.startsWith(QLatin1Char('\\')) || sub.startsWith(QLatin1Char('/'))) sub.remove(0, 1);
    if (sub.contains(QStringLiteral(".."))) sub = QString::fromStdWString(defaultImportSubdir(l.kind));
    l.import_subdir = sub.toStdWString();
    l.layout = layout_->currentIndex() == 1 ? EngineFolderLayout::Flat : EngineFolderLayout::KeepStructure;
    l.collision = collision_->currentIndex() == 1 ? EngineCollision::KeepBoth
                : collision_->currentIndex() == 2 ? EngineCollision::Skip
                                                  : EngineCollision::Replace;
    l.is_default = default_->isChecked();
    l.rename_pattern = rename_->text().trimmed().toStdWString();
    return l;
}

}  // namespace iao::ui
