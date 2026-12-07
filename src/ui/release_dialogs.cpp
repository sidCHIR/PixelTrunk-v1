#include "ui/release_dialogs.hpp"
#include "ui/prompt_dialogs.hpp"
#include "platform/windows_platform.hpp"

#include <QCheckBox>
#include <QColorDialog>
#include <QDir>
#include <QSignalBlocker>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>

#include <filesystem>

namespace iao::ui {

namespace fs = std::filesystem;

namespace {
QLabel* heading(const QString& t, QWidget* p) {
    auto* l = new QLabel(t, p);
    QFont f = l->font();
    f.setPixelSize(17);
    f.setWeight(QFont::DemiBold);
    l->setFont(f);
    l->setWordWrap(true);
    return l;
}
QLabel* note(const QString& t, QWidget* p) {
    auto* l = new QLabel(t, p);
    l->setProperty("role", QStringLiteral("secondary"));
    l->setWordWrap(true);
    return l;
}
QPixmap zoomed(const QImage& img, int z) {
    if (img.isNull()) return {};
    QImage bg(img.size() * z, QImage::Format_ARGB32_Premultiplied);
    QPainter p(&bg);
    for (int y = 0; y < bg.height(); y += 8)
        for (int x = 0; x < bg.width(); x += 8) p.fillRect(x, y, 8, 8, ((x / 8 + y / 8) % 2) ? QColor(0x2A, 0x2A, 0x2A) : QColor(0x1E, 0x1E, 0x1E));
    p.drawImage(QRect(QPoint(0, 0), bg.size()), img);
    return QPixmap::fromImage(bg);
}
QLabel* imageBox(QWidget* parent, QVBoxLayout* into, const QString& caption) {
    auto* col = new QVBoxLayout();
    auto* scroll = new QScrollArea(parent);
    auto* l = new QLabel(scroll);
    l->setAlignment(Qt::AlignCenter);
    scroll->setWidget(l);
    scroll->setWidgetResizable(true);
    col->addWidget(new QLabel(caption, parent));
    col->addWidget(scroll, 1);
    into->addLayout(col, 1);
    return l;
}
}  // namespace

// ---------------------------------------------------------------- VersionHistoryDialog
VersionHistoryDialog::VersionHistoryDialog(std::wstring asset, VersionStore& store, const ThemeTokens&, QWidget* parent)
    : QDialog(parent), asset_(std::move(asset)), store_(store) {
    setWindowTitle(QStringLiteral("Version history"));
    resize(1100, 640);
    auto* root = new QHBoxLayout(this);
    auto* left = new QVBoxLayout();
    left->addWidget(heading(QString::fromStdWString(fs::path(asset_).filename().wstring()), this));
    left->addWidget(note(QStringLiteral("Save a version before risky edits. Compare any version with the current file; restoring "
                                        "creates a new file, so later work is never lost."), this));
    list_ = new QListWidget(this);
    list_->setAccessibleName(QStringLiteral("Saved versions, newest first"));
    left->addWidget(list_, 1);
    auto* save = new QPushButton(QStringLiteral("Save current version…"), this);
    save->setProperty("variant", QStringLiteral("primary"));
    auto* restore = new QPushButton(QStringLiteral("Restore selected as a new file"), this);
    left->addWidget(save);
    left->addWidget(restore);
    zoom_ = new QSpinBox(this);
    zoom_->setRange(1, 16);
    zoom_->setValue(4);
    zoom_->setSuffix(QStringLiteral("× zoom"));
    left->addWidget(zoom_);
    info_ = note(QString(), this);
    left->addWidget(info_);
    root->addLayout(left, 0);
    auto* right = new QVBoxLayout();
    auto* row = new QHBoxLayout();
    auto* c1 = new QVBoxLayout();
    auto* c2 = new QVBoxLayout();
    auto* c3 = new QVBoxLayout();
    before_ = imageBox(this, c1, QStringLiteral("Saved version"));
    after_ = imageBox(this, c2, QStringLiteral("Current file"));
    diff_ = imageBox(this, c3, QStringLiteral("Changed pixels (highlighted)"));
    row->addLayout(c1, 1);
    row->addLayout(c2, 1);
    row->addLayout(c3, 1);
    right->addLayout(row, 1);
    root->addLayout(right, 1);
    connect(list_, &QListWidget::currentRowChanged, this, [this](int) { showDiff(); });
    connect(zoom_, &QSpinBox::valueChanged, this, [this](int) { showDiff(); });
    connect(save, &QPushButton::clicked, this, [this]() {
        bool ok = false;
        PromptSpec spec;
        spec.title = QStringLiteral("Save version");
        spec.headline = QStringLiteral("Save a version of this asset");
        spec.hint = QStringLiteral("A copy is kept so you can compare or roll back later. The label is optional.");
        spec.placeholder = QStringLiteral("e.g. before recolour");
        spec.ok_text = QStringLiteral("Save version");
        spec.icon = QStringLiteral("check");
        spec.allow_empty = true;
        const QString label = PromptDialog::ask(this, spec, &ok);
        if (!ok) return;
        std::string err;
        if (!store_.save(asset_, label.toStdString(), &err)) info_->setText(QString::fromStdString(err));
        reload();
    });
    connect(restore, &QPushButton::clicked, this, [this]() {
        const int i = list_->currentRow();
        if (i < 0) return;
        std::string err;
        if (auto p = store_.restoreAsNew(asset_, versions_[static_cast<std::size_t>(i)], &err)) {
            restored_ = *p;
            info_->setText(QStringLiteral("Restored as %1").arg(QString::fromStdWString(fs::path(*p).filename().wstring())));
        } else {
            info_->setText(QString::fromStdString(err));
        }
    });
    reload();
}

void VersionHistoryDialog::reload() {
    versions_ = store_.list(asset_);
    QSignalBlocker b(list_);
    list_->clear();
    for (const auto& v : versions_) {
        list_->addItem(QStringLiteral("%1  %2  ·  %3").arg(QString::fromStdString(v.created).left(16).replace(QLatin1Char('T'), QLatin1Char(' ')),
                                                          v.label.empty() ? QString() : QStringLiteral("“%1”").arg(QString::fromStdString(v.label)),
                                                          QString::fromStdString(formatByteSize(v.size))));
    }
    if (!versions_.empty()) list_->setCurrentRow(0);
    info_->setText(versions_.empty() ? QStringLiteral("No saved versions yet.") : QStringLiteral("%1 version(s)").arg(versions_.size()));
    showDiff();
}

void VersionHistoryDialog::showDiff() {
    const QImage cur(QString::fromStdWString(asset_));
    after_->setPixmap(zoomed(cur, zoom_->value()));
    const int i = list_->currentRow();
    if (i < 0 || static_cast<std::size_t>(i) >= versions_.size()) {
        before_->clear();
        diff_->clear();
        return;
    }
    const QImage old(QString::fromStdWString(versions_[static_cast<std::size_t>(i)].file));
    before_->setPixmap(zoomed(old, zoom_->value()));
    if (old.isNull() || cur.isNull()) {
        diff_->setText(QStringLiteral("No visual diff for this file type"));
        return;
    }
    int changed = 0;
    diff_->setPixmap(zoomed(pixelDiff(old, cur, QColor(0xFF, 0x3B, 0x6B), &changed), zoom_->value()));
    info_->setText(QStringLiteral("%1 pixel(s) differ%2").arg(changed).arg(old.size() != cur.size() ? QStringLiteral(" · size changed") : QString()));
}

// ---------------------------------------------------------------- VariantDialog
VariantDialog::VariantDialog(std::wstring source, VariantStore& store, const ThemeTokens&, QWidget* parent)
    : QDialog(parent), source_(std::move(source)), store_(store), src_(QString::fromStdWString(source_)) {
    setWindowTitle(QStringLiteral("Make a variant"));
    resize(900, 560);
    auto* root = new QHBoxLayout(this);
    auto* left = new QVBoxLayout();
    left->addWidget(heading(QStringLiteral("Variant of %1").arg(QString::fromStdWString(fs::path(source_).filename().wstring())), this));
    left->addWidget(note(QStringLiteral("The original is never changed. PixelTrunk remembers the recipe and rebuilds the variant when "
                                        "the original changes (Actions → Rebuild Variants)."), this));
    auto* form = new QFormLayout();
    scale_ = new QSpinBox(this);
    scale_->setRange(1, 8);
    scale_->setValue(2);
    scale_->setSuffix(QStringLiteral("×"));
    trim_ = new QCheckBox(QStringLiteral("Trim transparent borders"), this);
    outline_ = new QSpinBox(this);
    outline_->setRange(0, 8);
    outline_->setSuffix(QStringLiteral(" px"));
    auto* outline_btn = new QPushButton(QStringLiteral("Outline colour…"), this);
    suffix_ = new QLineEdit(QStringLiteral("@2x"), this);
    form->addRow(QStringLiteral("Scale (pixel-perfect)"), scale_);
    form->addRow(QString(), trim_);
    form->addRow(QStringLiteral("Outline"), outline_);
    form->addRow(QString(), outline_btn);
    form->addRow(QStringLiteral("File suffix"), suffix_);
    left->addLayout(form);
    left->addWidget(new QLabel(QStringLiteral("Palette swap (exact colours)"), this));
    swaps_ = new QListWidget(this);
    swaps_->setMaximumHeight(110);
    left->addWidget(swaps_);
    auto* swap_row = new QHBoxLayout();
    auto* add_swap = new QPushButton(QStringLiteral("Add swap…"), this);
    auto* clear_swap = new QPushButton(QStringLiteral("Clear"), this);
    swap_row->addWidget(add_swap);
    swap_row->addWidget(clear_swap);
    left->addLayout(swap_row);
    left->addStretch(1);
    auto* build = new QPushButton(QStringLiteral("Build variant"), this);
    build->setProperty("variant", QStringLiteral("primary"));
    left->addWidget(build);
    root->addLayout(left, 0);
    auto* scroll = new QScrollArea(this);
    view_ = new QLabel(scroll);
    view_->setAlignment(Qt::AlignCenter);
    scroll->setWidget(view_);
    scroll->setWidgetResizable(true);
    root->addWidget(scroll, 1);
    connect(scale_, &QSpinBox::valueChanged, this, [this](int v) {
        suffix_->setText(v > 1 ? QStringLiteral("@%1x").arg(v) : QStringLiteral("_variant"));
        preview();
    });
    connect(trim_, &QCheckBox::toggled, this, &VariantDialog::preview);
    connect(outline_, &QSpinBox::valueChanged, this, &VariantDialog::preview);
    connect(outline_btn, &QPushButton::clicked, this, [this]() {
        const QColor c = QColorDialog::getColor(outline_color_, this, QStringLiteral("Outline colour"));
        if (c.isValid()) outline_color_ = c;
        preview();
    });
    connect(add_swap, &QPushButton::clicked, this, [this]() {
        const QColor from = QColorDialog::getColor(Qt::white, this, QStringLiteral("Colour to replace (exact)"));
        if (!from.isValid()) return;
        const QColor to = QColorDialog::getColor(from, this, QStringLiteral("Replace with"));
        if (!to.isValid()) return;
        swap_pairs_.emplace_back(from, to);
        swaps_->addItem(QStringLiteral("%1 → %2").arg(from.name(), to.name()));
        preview();
    });
    connect(clear_swap, &QPushButton::clicked, this, [this]() {
        swap_pairs_.clear();
        swaps_->clear();
        preview();
    });
    connect(build, &QPushButton::clicked, this, [this]() {
        std::string err;
        if (auto r = store_.build(source_, recipe(), &err)) {
            built_ = r->output;
            accept();
        } else {
            view_->setText(QString::fromStdString(err));
        }
    });
    preview();
}

VariantRecipe VariantDialog::recipe() const {
    VariantRecipe r;
    r.scale = scale_->value();
    r.trim = trim_->isChecked();
    r.outline_px = outline_->value();
    r.outline = outline_color_;
    r.palette_swap = swap_pairs_;
    r.suffix = suffix_->text().trimmed().toStdString();
    return r;
}

void VariantDialog::preview() {
    if (src_.isNull()) {
        view_->setText(QStringLiteral("Can't read this image."));
        return;
    }
    const QImage out = applyRecipe(src_, recipe());
    view_->setPixmap(zoomed(out, std::max(1, 256 / std::max(1, std::max(out.width(), out.height())))));
    view_->setToolTip(QStringLiteral("%1 × %2").arg(out.width()).arg(out.height()));
}

// ---------------------------------------------------------------- AlignmentDialog
AlignmentDialog::AlignmentDialog(const QImage& sheet, QSize guess, const ThemeTokens&, QWidget* parent)
    : QDialog(parent), sheet_(sheet.convertToFormat(QImage::Format_ARGB32)) {
    setWindowTitle(QStringLiteral("Animation alignment"));
    resize(1000, 620);
    auto* root = new QHBoxLayout(this);
    auto* left = new QVBoxLayout();
    left->addWidget(heading(QStringLiteral("Check the feet don't jitter"), this));
    left->addWidget(note(QStringLiteral("Each frame's ground contact is compared with the median. Frames that move more than the "
                                        "tolerance are flagged; the neighbours are shown faintly (onion skin)."), this));
    auto* form = new QFormLayout();
    auto spin = [this](int lo, int hi, int v) {
        auto* s = new QSpinBox(this);
        s->setRange(lo, hi);
        s->setValue(v);
        return s;
    };
    fw_ = spin(1, 4096, guess.width());
    fh_ = spin(1, 4096, guess.height());
    tol_ = spin(0, 32, 1);
    zoom_ = spin(1, 16, 6);
    form->addRow(QStringLiteral("Frame width"), fw_);
    form->addRow(QStringLiteral("Frame height"), fh_);
    form->addRow(QStringLiteral("Tolerance (px)"), tol_);
    form->addRow(QStringLiteral("Zoom"), zoom_);
    left->addLayout(form);
    summary_ = note(QString(), this);
    left->addWidget(summary_);
    table_ = new QTableWidget(0, 3, this);
    table_->setHorizontalHeaderLabels({QStringLiteral("Frame"), QStringLiteral("Foot shift"), QStringLiteral("")});
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    left->addWidget(table_, 1);
    root->addLayout(left, 0);
    auto* scroll = new QScrollArea(this);
    view_ = new QLabel(scroll);
    view_->setAlignment(Qt::AlignCenter);
    scroll->setWidget(view_);
    scroll->setWidgetResizable(true);
    root->addWidget(scroll, 1);
    for (QSpinBox* s : {fw_, fh_, tol_}) connect(s, &QSpinBox::valueChanged, this, &AlignmentDialog::analyse);
    connect(zoom_, &QSpinBox::valueChanged, this, [this](int) { showFrame(current_); });
    connect(table_, &QTableWidget::currentCellChanged, this, [this](int r, int, int, int) { showFrame(r); });
    analyse();
}

void AlignmentDialog::analyse() {
    frames_.clear();
    const int fw = fw_->value(), fh = fh_->value();
    for (int y = 0; y + fh <= sheet_.height(); y += fh)
        for (int x = 0; x + fw <= sheet_.width(); x += fw) frames_.push_back(sheet_.copy(x, y, fw, fh));
    report_ = analyseAlignment(frames_, tol_->value());
    table_->setRowCount(static_cast<int>(report_.frames.size()));
    for (std::size_t i = 0; i < report_.frames.size(); ++i) {
        const auto& f = report_.frames[i];
        const int r = static_cast<int>(i);
        table_->setItem(r, 0, new QTableWidgetItem(QString::number(f.index)));
        table_->setItem(r, 1, new QTableWidgetItem(f.empty ? QStringLiteral("empty") : QStringLiteral("%1, %2").arg(f.dx).arg(f.dy)));
        table_->setItem(r, 2, new QTableWidgetItem(f.flagged ? QStringLiteral("⚠ jumps") : QString()));
    }
    summary_->setText(QStringLiteral("%1 frames · %2 flagged · largest shift %3 px").arg(frames_.size()).arg(report_.flagged).arg(report_.max_shift));
    showFrame(std::min(current_, std::max(0, static_cast<int>(frames_.size()) - 1)));
}

void AlignmentDialog::showFrame(int i) {
    if (frames_.empty() || i < 0) return;
    current_ = i;
    view_->setPixmap(zoomed(onionSkin(frames_, i, report_), zoom_->value()));
}

// ---------------------------------------------------------------- PackUpdateDialog
PackUpdateDialog::PackUpdateDialog(std::vector<PackUpdateItem> items, const ThemeTokens&, QWidget* parent)
    : QDialog(parent), items_(std::move(items)) {
    setWindowTitle(QStringLiteral("Pack update review"));
    resize(980, 620);
    auto* root = new QVBoxLayout(this);
    int safe = 0, conflicts = 0, added = 0, removed = 0, used_safe = 0;
    for (const auto& it : items_) {
        safe += it.kind == PackUpdateKind::SafeUpdate;
        used_safe += it.kind == PackUpdateKind::SafeUpdate && !it.workspace_copy.empty();
        conflicts += it.kind == PackUpdateKind::Conflict;
        added += it.kind == PackUpdateKind::NewInPack;
        removed += it.kind == PackUpdateKind::RemovedInNew;
    }
    root->addWidget(heading(QStringLiteral("What changed in the new version of the pack"), this));
    root->addWidget(note(QStringLiteral("%1 changed file(s) are safe to update (%2 of them are in your Workspace and untouched by you). "
                                        "%3 conflict(s): you edited the Workspace copy and the pack changed it too; double-click to compare. "
                                        "%4 new, %5 removed.").arg(safe).arg(used_safe).arg(conflicts).arg(added).arg(removed), this));
    auto* table = new QTableWidget(0, 3, this);
    table->setHorizontalHeaderLabels({QStringLiteral("Status"), QStringLiteral("File in pack"), QStringLiteral("Your Workspace copy")});
    table->horizontalHeader()->setStretchLastSection(true);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    std::vector<int> rows_to_item;
    for (std::size_t i = 0; i < items_.size(); ++i) {
        const auto& it = items_[i];
        if (it.kind == PackUpdateKind::Unchanged) continue;
        const int r = table->rowCount();
        table->insertRow(r);
        rows_to_item.push_back(static_cast<int>(i));
        const QString st = it.kind == PackUpdateKind::SafeUpdate ? QStringLiteral("Safe update")
                         : it.kind == PackUpdateKind::Conflict ? QStringLiteral("⚠ Conflict")
                         : it.kind == PackUpdateKind::NewInPack ? QStringLiteral("New in pack")
                                                                 : QStringLiteral("Removed from pack");
        table->setItem(r, 0, new QTableWidgetItem(st));
        table->setItem(r, 1, new QTableWidgetItem(QString::fromStdString(it.relative)));
        table->setItem(r, 2, new QTableWidgetItem(QString::fromStdWString(fs::path(it.workspace_copy).filename().wstring())));
    }
    table->resizeColumnsToContents();
    root->addWidget(table, 1);
    connect(table, &QTableWidget::cellDoubleClicked, this, [this, rows_to_item](int r, int) {
        const auto& it = items_[static_cast<std::size_t>(rows_to_item[static_cast<std::size_t>(r)])];
        QDialog d(this);
        d.setWindowTitle(QString::fromStdString(it.relative));
        d.resize(900, 420);
        auto* lay = new QHBoxLayout(&d);
        auto add = [&](const std::wstring& f, const QString& cap) {
            auto* col = new QVBoxLayout();
            col->addWidget(new QLabel(cap, &d));
            auto* l = new QLabel(&d);
            const QImage img(QString::fromStdWString(f));
            l->setPixmap(zoomed(img, std::max(1, 200 / std::max(1, std::max(img.width(), img.height())))));
            col->addWidget(l, 1);
            lay->addLayout(col);
        };
        if (!it.old_file.empty()) add(it.old_file, QStringLiteral("Installed pack"));
        if (!it.new_file.empty()) add(it.new_file, QStringLiteral("New pack"));
        if (!it.workspace_copy.empty()) add(it.workspace_copy, QStringLiteral("Your Workspace copy"));
        d.exec();
    });
    switch_ = new QCheckBox(QStringLiteral("Afterwards, point this Source at the new pack folder"), this);
    switch_->setChecked(true);
    root->addWidget(switch_);
    auto* btns = new QHBoxLayout();
    btns->addStretch(1);
    auto* cancel = new QPushButton(QStringLiteral("Cancel"), this);
    auto* apply = new QPushButton(QStringLiteral("Update %1 untouched Workspace file(s)").arg(used_safe), this);
    apply->setProperty("variant", QStringLiteral("primary"));
    btns->addWidget(cancel);
    btns->addWidget(apply);
    root->addLayout(btns);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(apply, &QPushButton::clicked, this, [this]() {
        apply_safe_ = true;
        switch_pack_ = switch_->isChecked();
        accept();
    });
}

// ---------------------------------------------------------------- ReportDialog
ReportDialog::ReportDialog(const QString& title, const QString& summary, const QStringList& headers, const std::vector<QStringList>& rows,
                           const ThemeTokens&, QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(title);
    resize(1000, 620);
    auto* root = new QVBoxLayout(this);
    root->addWidget(heading(title, this));
    root->addWidget(note(summary, this));
    auto* table = new QTableWidget(static_cast<int>(rows.size()), static_cast<int>(headers.size()), this);
    table->setHorizontalHeaderLabels(headers);
    table->horizontalHeader()->setStretchLastSection(true);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSortingEnabled(false);
    for (std::size_t r = 0; r < rows.size(); ++r)
        for (int c = 0; c < rows[r].size() && c < headers.size(); ++c) table->setItem(static_cast<int>(r), c, new QTableWidgetItem(rows[r][c]));
    table->resizeColumnsToContents();
    table->setSortingEnabled(true);
    root->addWidget(table, 1);
    connect(table, &QTableWidget::cellDoubleClicked, this, [this](int r, int) { emit rowActivated(r); });
    auto* btns = new QHBoxLayout();
    btns->addStretch(1);
    auto* exp = new QPushButton(QStringLiteral("Export as Markdown…"), this);
    auto* close = new QPushButton(QStringLiteral("Close"), this);
    btns->addWidget(exp);
    btns->addWidget(close);
    root->addLayout(btns);
    connect(close, &QPushButton::clicked, this, &QDialog::accept);
    connect(exp, &QPushButton::clicked, this, [this, title, summary, headers, rows]() {
        const QString f = QFileDialog::getSaveFileName(this, QStringLiteral("Export report"), QStringLiteral("report.md"), QStringLiteral("Markdown (*.md)"));
        if (f.isEmpty()) return;
        QString md = QStringLiteral("# %1\n\n%2\n\n| %3 |\n|%4\n").arg(title, summary, headers.join(QStringLiteral(" | ")), QStringLiteral(" --- |").repeated(headers.size()));
        for (const auto& r : rows) {
            QStringList cells = r;
            for (auto& c : cells) c.replace(QLatin1Char('|'), QStringLiteral("\\|"));
            md += QStringLiteral("| %1 |\n").arg(cells.join(QStringLiteral(" | ")));
        }
        const QByteArray b = md.toUtf8();
        platform::atomicWriteFile(QDir::toNativeSeparators(f).toStdWString(), std::string_view(b.constData(), static_cast<std::size_t>(b.size())), nullptr);
    });
}

// ---------------------------------------------------------------- ReviewDialog
ReviewDialog::ReviewDialog(ReviewPackage package, const ThemeTokens&, QWidget* parent) : QDialog(parent), pkg_(std::move(package)) {
    setWindowTitle(QStringLiteral("Review: %1").arg(QString::fromStdString(pkg_.title)));
    resize(1000, 640);
    auto* root = new QHBoxLayout(this);
    auto* left = new QVBoxLayout();
    left->addWidget(heading(QString::fromStdString(pkg_.title), this));
    left->addWidget(note(QStringLiteral("Star the ones you like and leave a comment on any. Save your feedback and send the small "
                                        "file back; no account needed."), this));
    list_ = new QListWidget(this);
    list_->setIconSize(QSize(48, 48));
    for (std::size_t i = 0; i < pkg_.items.size(); ++i) {
        QIcon icon;
        if (i < pkg_.previews.size() && !pkg_.previews[i].isNull())
            icon = QIcon(QPixmap::fromImage(pkg_.previews[i].scaled(48, 48, Qt::KeepAspectRatio, Qt::FastTransformation)));
        list_->addItem(new QListWidgetItem(icon, QString::fromStdString(pkg_.items[i].name)));
    }
    left->addWidget(list_, 1);
    auto* form = new QFormLayout();
    reviewer_ = new QLineEdit(this);
    reviewer_->setPlaceholderText(QStringLiteral("Your name"));
    form->addRow(QStringLiteral("Reviewer"), reviewer_);
    left->addLayout(form);
    auto* save = new QPushButton(QStringLiteral("Save feedback…"), this);
    save->setProperty("variant", QStringLiteral("primary"));
    left->addWidget(save);
    root->addLayout(left, 0);
    auto* right = new QVBoxLayout();
    auto* scroll = new QScrollArea(this);
    view_ = new QLabel(scroll);
    view_->setAlignment(Qt::AlignCenter);
    scroll->setWidget(view_);
    scroll->setWidgetResizable(true);
    right->addWidget(scroll, 1);
    fav_ = new QCheckBox(QStringLiteral("★ Favourite"), this);
    comment_ = new QLineEdit(this);
    comment_->setPlaceholderText(QStringLiteral("Comment on this asset"));
    right->addWidget(fav_);
    right->addWidget(comment_);
    root->addLayout(right, 1);
    connect(list_, &QListWidget::currentRowChanged, this, &ReviewDialog::showItem);
    connect(fav_, &QCheckBox::toggled, this, [this](bool on) {
        if (current_ >= 0) {
            pkg_.items[static_cast<std::size_t>(current_)].favourite = on;
            list_->item(current_)->setText(QString::fromStdString(pkg_.items[static_cast<std::size_t>(current_)].name) + (on ? QStringLiteral("  ★") : QString()));
        }
    });
    connect(comment_, &QLineEdit::textChanged, this, [this](const QString& t) {
        if (current_ >= 0) pkg_.items[static_cast<std::size_t>(current_)].comment = t.toStdString();
    });
    connect(save, &QPushButton::clicked, this, [this]() {
        const QString f = QFileDialog::getSaveFileName(this, QStringLiteral("Save feedback"), QStringLiteral("feedback.ptfeedback"),
                                                       QStringLiteral("PixelTrunk feedback (*.ptfeedback)"));
        if (f.isEmpty()) return;
        const std::string json = reviewFeedbackJson(pkg_, reviewer_->text().trimmed().toStdString());
        if (platform::atomicWriteFile(QDir::toNativeSeparators(f).toStdWString(), json, nullptr)) accept();
    });
    if (!pkg_.items.empty()) list_->setCurrentRow(0);
}

void ReviewDialog::showItem(int i) {
    current_ = -1;
    if (i < 0 || static_cast<std::size_t>(i) >= pkg_.items.size()) return;
    const QImage& img = static_cast<std::size_t>(i) < pkg_.previews.size() ? pkg_.previews[static_cast<std::size_t>(i)] : QImage();
    view_->setPixmap(zoomed(img, std::max(1, 360 / std::max(1, std::max(img.width(), img.height())))));
    fav_->setChecked(pkg_.items[static_cast<std::size_t>(i)].favourite);
    comment_->setText(QString::fromStdString(pkg_.items[static_cast<std::size_t>(i)].comment));
    current_ = i;
}

}  // namespace iao::ui
