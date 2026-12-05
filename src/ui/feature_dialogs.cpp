#include "ui/feature_dialogs.hpp"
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
    return r;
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

}  // namespace iao::ui
