#include "ui/export_dialog.hpp"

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

}  // namespace iao::ui
