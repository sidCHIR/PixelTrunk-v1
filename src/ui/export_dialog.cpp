#include "ui/export_dialog.hpp"
#include "ui/dialogs.hpp"
#include "ui/prompt_dialogs.hpp"

#include <QCheckBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QVBoxLayout>
#include <QTreeWidget>
#include <QComboBox>
#include <QHeaderView>
#include <QListWidget>
#include <QTableWidget>
#include <QMessageBox>
#include <QHash>
#include <functional>

namespace iao::ui {

ExportDialog::ExportDialog(std::size_t count, const QString& default_dir, const QString& project_name, const ThemeTokens&, QWidget* parent)
    : QDialog(parent), project_(project_name) {
    setWindowTitle(QStringLiteral("Export"));
    setMinimumWidth(560);
    auto* root = new QVBoxLayout(this);
    auto* title = new QLabel(QStringLiteral("Export %1 asset(s)").arg(count), this);
    QFont f = title->font();
    f.setPixelSize(17);
    f.setWeight(QFont::DemiBold);
    title->setFont(f);
    root->addWidget(title);
    to_folder_ = new QRadioButton(QStringLiteral("Copy into a folder"), this);
    to_zip_ = new QRadioButton(QStringLiteral("Make a ZIP pack (to share or upload)"), this);
    to_folder_->setChecked(true);
    root->addWidget(to_folder_);
    root->addWidget(to_zip_);
    auto* row = new QHBoxLayout();
    dest_ = new QLineEdit(default_dir, this);
    dest_->setAccessibleName(QStringLiteral("Destination"));
    auto* browse = new QPushButton(QStringLiteral("Choose…"), this);
    row->addWidget(dest_, 1);
    row->addWidget(browse);
    root->addLayout(row);
    keep_ = new QCheckBox(QStringLiteral("Keep folders"), this);
    keep_->setChecked(true);
    png_ = new QCheckBox(QStringLiteral("Convert images to PNG (PSD, DDS, Aseprite, TGA, WebP…)"), this);
    deps_ = new QCheckBox(QStringLiteral("Include what models need (textures, .bin, .mtl)"), this);
    deps_->setChecked(true);
    credits_ = new QCheckBox(QStringLiteral("Add CREDITS.md for these assets"), this);
    credits_->setChecked(true);
    for (QCheckBox* c : {keep_, png_, deps_, credits_}) root->addWidget(c);
    auto* btns = new QHBoxLayout();
    btns->addStretch(1);
    auto* preview = new QPushButton(QStringLiteral("Preview…"), this);
    preview->setToolTip(QStringLiteral("See exactly what will be written where, before exporting"));
    btns->insertWidget(0, preview);
    connect(preview, &QPushButton::clicked, this, [this]() {
        if (dest_->text().trimmed().isEmpty()) return;
        if (showExportPlan(this, planExport(items_, options()), dest_->text().trimmed(), true)) accept();
    });
    auto* cancel = new QPushButton(QStringLiteral("Cancel"), this);
    auto* ok = new QPushButton(QStringLiteral("Export"), this);
    ok->setProperty("variant", QStringLiteral("primary"));
    ok->setDefault(true);
    btns->addWidget(cancel);
    btns->addWidget(ok);
    root->addLayout(btns);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(ok, &QPushButton::clicked, this, [this]() {
        if (!dest_->text().trimmed().isEmpty()) accept();
    });
    connect(to_zip_, &QRadioButton::toggled, this, [this](bool zip) {
        QString d = dest_->text();
        if (zip && !d.endsWith(QStringLiteral(".zip"), Qt::CaseInsensitive)) d = QDir(d).filePath((project_.isEmpty() ? QStringLiteral("assets") : project_) + QStringLiteral("_pack.zip"));
        if (!zip && d.endsWith(QStringLiteral(".zip"), Qt::CaseInsensitive)) d = QFileInfo(d).absolutePath();
        dest_->setText(QDir::toNativeSeparators(d));
    });
    connect(browse, &QPushButton::clicked, this, [this]() {
        const QString d = to_zip_->isChecked()
            ? QFileDialog::getSaveFileName(this, QStringLiteral("Save ZIP pack"), dest_->text(), QStringLiteral("ZIP (*.zip)"))
            : QFileDialog::getExistingDirectory(this, QStringLiteral("Export into"), dest_->text());
        if (!d.isEmpty()) dest_->setText(QDir::toNativeSeparators(d));
    });
}

ExportOptions ExportDialog::options() const {
    ExportOptions o;
    o.destination = QDir::toNativeSeparators(dest_->text().trimmed()).toStdWString();
    o.as_zip = to_zip_->isChecked();
    o.keep_folders = keep_->isChecked();
    o.convert_to_png = png_->isChecked();
    o.include_dependencies = deps_->isChecked();
    return o;
}

bool ExportDialog::includeCredits() const { return credits_->isChecked(); }

namespace {
enum RuleCol { ColMatch, ColDest, ColKeep, ColRename, ColConflict, ColCount };
}

ExportProfilesDialog::ExportProfilesDialog(std::vector<ExportProfile> profiles, std::size_t asset_count, Runner runner, QWidget* parent)
    : QDialog(parent), profiles_(std::move(profiles)), runner_(std::move(runner)) {
    setWindowTitle(QStringLiteral("Export Profiles"));
    resize(980, 520);
    auto* root = new QVBoxLayout(this);
    auto* intro = new QLabel(QStringLiteral("A profile sends different assets to different folders in one go. Each asset goes to the "
                                            "<b>first</b> rule whose search matches it (same search as the search box: "
                                            "<code>in:ui</code>, <code>ext:png</code>, <code>is:audio</code>, <code>#character</code>…)."),
                             this);
    intro->setWordWrap(true);
    root->addWidget(intro);
    auto* body = new QHBoxLayout();
    auto* left = new QVBoxLayout();
    list_ = new QListWidget(this);
    list_->setMaximumWidth(220);
    list_->setAccessibleName(QStringLiteral("Profiles"));
    left->addWidget(list_, 1);
    auto* pbtns = new QHBoxLayout();
    auto* add_p = new QPushButton(QStringLiteral("New"), this);
    auto* del_p = new QPushButton(QStringLiteral("Delete"), this);
    pbtns->addWidget(add_p);
    pbtns->addWidget(del_p);
    left->addLayout(pbtns);
    body->addLayout(left);
    auto* right = new QVBoxLayout();
    rules_ = new QTableWidget(0, ColCount, this);
    rules_->setHorizontalHeaderLabels({QStringLiteral("Assets (search)"), QStringLiteral("Destination folder"), QStringLiteral("Keep folders"),
                                       QStringLiteral("Rename"), QStringLiteral("If the file exists")});
    rules_->horizontalHeader()->setSectionResizeMode(ColDest, QHeaderView::Stretch);
    rules_->setColumnWidth(ColMatch, 200);
    rules_->setColumnWidth(ColRename, 120);
    rules_->setColumnWidth(ColConflict, 130);
    rules_->verticalHeader()->setVisible(false);
    rules_->verticalHeader()->setDefaultSectionSize(38);
    rules_->setWordWrap(false);
    rules_->setTextElideMode(Qt::ElideMiddle);
    rules_->setShowGrid(false);
    rules_->setAccessibleName(QStringLiteral("Rules"));
    right->addWidget(rules_, 1);
    auto* rbtns = new QHBoxLayout();
    auto* add_r = new QPushButton(QStringLiteral("+ Rule"), this);
    auto* del_r = new QPushButton(QStringLiteral("Remove Rule"), this);
    auto* browse = new QPushButton(QStringLiteral("Choose Folder…"), this);
    rbtns->addWidget(add_r);
    rbtns->addWidget(del_r);
    rbtns->addWidget(browse);
    rbtns->addStretch(1);
    right->addLayout(rbtns);
    body->addLayout(right, 1);
    root->addLayout(body, 1);
    hint_ = new QLabel(QStringLiteral("Runs on %1 asset(s): the selection, or everything in view when nothing is selected.").arg(asset_count), this);
    hint_->setProperty("role", QStringLiteral("muted"));
    root->addWidget(hint_);
    auto* btns = new QHBoxLayout();
    btns->addStretch(1);
    auto* close = new QPushButton(QStringLiteral("Save && Close"), this);
    auto* preview = new QPushButton(QStringLiteral("Preview"), this);
    auto* run = new QPushButton(QStringLiteral("Run Profile"), this);
    run->setProperty("variant", QStringLiteral("primary"));
    btns->addWidget(close);
    btns->addWidget(preview);
    btns->addWidget(run);
    root->addLayout(btns);

    for (const auto& p : profiles_) list_->addItem(QString::fromStdString(p.name));
    connect(list_, &QListWidget::currentRowChanged, this, [this](int row) {
        storeProfile();
        loadProfile(row);
    });
    connect(add_p, &QPushButton::clicked, this, [this]() {
        PromptSpec spec;
        spec.title = QStringLiteral("New profile");
        spec.headline = QStringLiteral("Name the export profile");
        spec.hint = QStringLiteral("A profile remembers where each kind of asset goes in your game, so exports are one click.");
        spec.placeholder = QStringLiteral("e.g. Slime Quest build");
        spec.ok_text = QStringLiteral("Create");
        spec.icon = QStringLiteral("export");
        const QString name = PromptDialog::ask(this, spec);
        if (name.trimmed().isEmpty()) return;
        storeProfile();
        ExportProfile p;
        p.name = name.trimmed().toStdString();
        p.rules.push_back({});
        profiles_.push_back(p);
        list_->addItem(name.trimmed());
        list_->setCurrentRow(list_->count() - 1);
    });
    connect(del_p, &QPushButton::clicked, this, [this]() {
        const int row = list_->currentRow();
        if (row < 0) return;
        current_ = -1;
        profiles_.erase(profiles_.begin() + row);
        delete list_->takeItem(row);
        loadProfile(list_->currentRow());
    });
    auto addRuleRow = [this](const ExportProfileRule& r) {
        const int row = rules_->rowCount();
        rules_->insertRow(row);
        rules_->setItem(row, ColMatch, new QTableWidgetItem(QString::fromStdString(r.match)));
        rules_->setItem(row, ColDest, new QTableWidgetItem(QString::fromStdWString(r.destination)));
        auto* keep = new QTableWidgetItem();
        keep->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable | Qt::ItemIsSelectable);
        keep->setCheckState(r.keep_folders ? Qt::Checked : Qt::Unchecked);
        rules_->setItem(row, ColKeep, keep);
        rules_->setItem(row, ColRename, new QTableWidgetItem(QString::fromStdWString(r.rename_pattern)));
        auto* conflict = new QComboBox(rules_);
        conflict->addItems({QStringLiteral("Keep both"), QStringLiteral("Replace"), QStringLiteral("Skip")});
        conflict->setCurrentIndex(static_cast<int>(r.on_conflict));
        rules_->setCellWidget(row, ColConflict, conflict);
    };
    connect(add_r, &QPushButton::clicked, this, [this, addRuleRow]() {
        if (current_ < 0) return;
        addRuleRow({});
    });
    connect(del_r, &QPushButton::clicked, this, [this]() {
        if (rules_->currentRow() >= 0) rules_->removeRow(rules_->currentRow());
    });
    connect(browse, &QPushButton::clicked, this, [this]() {
        const int row = rules_->currentRow();
        if (row < 0) return;
        const QString d = QFileDialog::getExistingDirectory(this, QStringLiteral("Destination"), rules_->item(row, ColDest)->text());
        if (!d.isEmpty()) rules_->item(row, ColDest)->setText(QDir::toNativeSeparators(d));
    });
    auto doRun = [this](bool dry) {
        storeProfile();
        if (current_ < 0 || !runner_) return;
        const ExportProfile& p = profiles_[static_cast<std::size_t>(current_)];
        if (std::none_of(p.rules.begin(), p.rules.end(), [](const ExportProfileRule& r) { return !r.destination.empty(); })) {
            NoticeDialog::showNotice(this, QStringLiteral("Export Profiles"), QStringLiteral("Give at least one rule a destination folder."), activeTokens());
            return;
        }
        showReport(runner_(p, dry), dry);
    };
    connect(preview, &QPushButton::clicked, this, [doRun]() { doRun(true); });
    connect(run, &QPushButton::clicked, this, [doRun]() { doRun(false); });
    connect(close, &QPushButton::clicked, this, [this]() {
        storeProfile();
        accept();
    });
    addRuleRow_ = addRuleRow;
    if (!profiles_.empty()) list_->setCurrentRow(0);
    else loadProfile(-1);
}

void ExportProfilesDialog::loadProfile(int index) {
    current_ = index;
    rules_->setRowCount(0);
    rules_->setEnabled(index >= 0);
    if (index < 0 || static_cast<std::size_t>(index) >= profiles_.size()) {
        current_ = -1;
        return;
    }
    for (const auto& r : profiles_[static_cast<std::size_t>(index)].rules) addRuleRow_(r);
}

void ExportProfilesDialog::storeProfile() {
    if (current_ < 0 || static_cast<std::size_t>(current_) >= profiles_.size()) return;
    auto& p = profiles_[static_cast<std::size_t>(current_)];
    p.rules.clear();
    for (int row = 0; row < rules_->rowCount(); ++row) {
        ExportProfileRule r;
        r.match = rules_->item(row, ColMatch) ? rules_->item(row, ColMatch)->text().trimmed().toStdString() : std::string();
        r.destination = rules_->item(row, ColDest) ? QDir::toNativeSeparators(rules_->item(row, ColDest)->text().trimmed()).toStdWString() : std::wstring();
        r.keep_folders = rules_->item(row, ColKeep) && rules_->item(row, ColKeep)->checkState() == Qt::Checked;
        r.rename_pattern = rules_->item(row, ColRename) ? rules_->item(row, ColRename)->text().trimmed().toStdWString() : std::wstring();
        if (auto* c = qobject_cast<QComboBox*>(rules_->cellWidget(row, ColConflict))) r.on_conflict = static_cast<ProfileConflict>(c->currentIndex());
        p.rules.push_back(std::move(r));
    }
}

void ExportProfilesDialog::showReport(const ProfileRunReport& rep, bool dry_run) {
    QDialog dlg(this);
    dlg.setWindowTitle(dry_run ? QStringLiteral("Profile Preview — nothing written yet") : QStringLiteral("Profile Run"));
    dlg.resize(820, 460);
    auto* lay = new QVBoxLayout(&dlg);
    auto* head = new QLabel(QString::fromStdString((dry_run ? std::string("Would be: ") : std::string()) + rep.summary()), &dlg);
    head->setWordWrap(true);
    lay->addWidget(head);
    auto* tree = new QTreeWidget(&dlg);
    tree->setHeaderLabels({QStringLiteral("Result"), QStringLiteral("Written to"), QStringLiteral("From")});
    tree->setRootIsDecorated(false);
    static const char* kStatus[] = {"written", "replaced", "written as copy", "skipped (exists)", "FAILED"};
    for (const auto& w : rep.writes) {
        auto* it = new QTreeWidgetItem(tree);
        QString st = QString::fromLatin1(kStatus[static_cast<int>(w.status)]);
        if (!w.error.empty()) st += QStringLiteral(": ") + QString::fromStdString(w.error);
        it->setText(0, st);
        it->setText(1, QString::fromStdWString(w.target));
        it->setText(2, QString::fromStdWString(w.source));
    }
    for (const auto& u : rep.unmatched) {
        auto* it = new QTreeWidgetItem(tree);
        it->setText(0, QStringLiteral("no rule matched"));
        it->setText(2, QString::fromStdWString(u));
    }
    tree->setColumnWidth(0, 150);
    tree->setColumnWidth(1, 380);
    lay->addWidget(tree, 1);
    auto* ok = new QPushButton(QStringLiteral("Close"), &dlg);
    QObject::connect(ok, &QPushButton::clicked, &dlg, &QDialog::accept);
    lay->addWidget(ok, 0, Qt::AlignRight);
    dlg.exec();
}

bool showExportPlan(QWidget* parent, const ExportPlan& plan, const QString& destination, bool confirm_button) {
    QDialog dlg(parent);
    dlg.setWindowTitle(QStringLiteral("Export Preview"));
    dlg.resize(760, 520);
    auto* root = new QVBoxLayout(&dlg);
    int deps = 0, conv = 0, ren = 0;
    for (const auto& e : plan.entries) deps += e.dependency, conv += e.converts, ren += e.renamed;
    auto* head = new QLabel(QStringLiteral("<b>%1 file(s)</b> into <b>%2</b> · %3<br>%4 dependency file(s) · %5 converted to PNG · %6 renamed to avoid a clash%7")
                                .arg(plan.entries.size())
                                .arg(destination.toHtmlEscaped())
                                .arg(QString::fromStdString(formatByteSize(plan.bytes)))
                                .arg(deps).arg(conv).arg(ren)
                                .arg(plan.missing.empty() ? QString()
                                                          : QStringLiteral(" · <span style='color:#E5484D'>%1 referenced file(s) missing</span>").arg(plan.missing.size())),
                            &dlg);
    head->setWordWrap(true);
    root->addWidget(head);
    auto* tree = new QTreeWidget(&dlg);
    tree->setColumnCount(3);
    tree->setHeaderLabels({QStringLiteral("Destination"), QStringLiteral("Note"), QStringLiteral("From")});
    tree->setRootIsDecorated(true);
    tree->setUniformRowHeights(true);
    QHash<QString, QTreeWidgetItem*> folders;
    std::function<QTreeWidgetItem*(const QString&)> folderItem = [&](const QString& rel) -> QTreeWidgetItem* {
        if (rel.isEmpty() || rel == QStringLiteral(".")) return nullptr;
        if (auto it = folders.find(rel); it != folders.end()) return *it;
        const int cut = rel.lastIndexOf(QDir::separator());
        QTreeWidgetItem* parent_item = cut > 0 ? folderItem(rel.left(cut)) : nullptr;
        auto* item = parent_item ? new QTreeWidgetItem(parent_item) : new QTreeWidgetItem(tree);
        item->setText(0, (cut > 0 ? rel.mid(cut + 1) : rel) + QDir::separator());
        item->setExpanded(true);
        folders.insert(rel, item);
        return item;
    };
    for (const auto& e : plan.entries) {
        const QString rel = QString::fromStdWString(e.relative_target);
        const int cut = rel.lastIndexOf(QDir::separator());
        QTreeWidgetItem* parent_item = cut > 0 ? folderItem(rel.left(cut)) : nullptr;
        auto* item = parent_item ? new QTreeWidgetItem(parent_item) : new QTreeWidgetItem(tree);
        item->setText(0, cut > 0 ? rel.mid(cut + 1) : rel);
        QStringList notes;
        if (e.dependency) notes << QStringLiteral("needed by a model or scene");
        if (e.converts) notes << QStringLiteral("converted to PNG");
        if (e.renamed) notes << QStringLiteral("renamed, name was taken");
        item->setText(1, notes.join(QStringLiteral(", ")));
        item->setText(2, QString::fromStdWString(e.source));
        item->setToolTip(2, QString::fromStdWString(e.source));
    }
    for (const auto& m : plan.missing) {
        auto* item = new QTreeWidgetItem(tree);
        item->setText(0, QString::fromStdString(m));
        item->setText(1, QStringLiteral("MISSING — referenced but not found"));
        item->setForeground(1, QColor(0xE5, 0x48, 0x4D));
    }
    tree->resizeColumnToContents(0);
    tree->setColumnWidth(0, std::min(tree->columnWidth(0) + 24, 320));
    root->addWidget(tree, 1);
    auto* btns = new QHBoxLayout();
    btns->addStretch(1);
    auto* back = new QPushButton(confirm_button ? QStringLiteral("Back") : QStringLiteral("Close"), &dlg);
    btns->addWidget(back);
    QObject::connect(back, &QPushButton::clicked, &dlg, &QDialog::reject);
    if (confirm_button) {
        auto* go = new QPushButton(QStringLiteral("Export"), &dlg);
        go->setProperty("variant", QStringLiteral("primary"));
        go->setDefault(true);
        btns->addWidget(go);
        QObject::connect(go, &QPushButton::clicked, &dlg, &QDialog::accept);
    }
    root->addLayout(btns);
    return dlg.exec() == QDialog::Accepted;
}

}  // namespace iao::ui
