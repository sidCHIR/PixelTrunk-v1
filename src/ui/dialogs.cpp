#include "ui/dialogs.hpp"
#include "pixeltrunk_version.h"
#include "platform/windows_platform.hpp"
#include "ui/icons.hpp"

#include <QDesktopServices>
#include <QFileDialog>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QMessageBox>
#include <QSettings>
#include <QShowEvent>
#include <QStyle>
#include <QVBoxLayout>

#include <algorithm>
#include <filesystem>

namespace iao::ui {

// ---------------------------------------------------------------------------
// 1. NoticeDialog
// ---------------------------------------------------------------------------
NoticeDialog::NoticeDialog(
    const QString& title,
    const QString& message,
    const ThemeTokens& tokens,
    QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(title);
    setProperty("chromeTitle", false);  // the large title below is enough
    setMinimumWidth(420);
    setMaximumWidth(540);
    setModal(true);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 18, 18, 16);
    root->setSpacing(14);

    auto* top = new QHBoxLayout();
    top->setSpacing(12);
    auto* badge = new QLabel(this);
    badge->setFixedSize(36, 36);
    badge->setAlignment(Qt::AlignCenter);
    badge->setStyleSheet(QStringLiteral("background-color: %1; border: 1px solid %2; border-radius: 10px;")
                             .arg(tokens.source_bg, tokens.source_border));
    badge->setPixmap(renderIconPixmap(QStringLiteral("shield"), 18, tokens.source_fg));
    top->addWidget(badge, 0, Qt::AlignTop);

    auto* text_col = new QVBoxLayout();
    text_col->setSpacing(5);
    auto* t_lbl = new QLabel(title, this);
    QFont tf = t_lbl->font();
    tf.setPixelSize(15);
    tf.setWeight(QFont::DemiBold);
    t_lbl->setFont(tf);
    text_col->addWidget(t_lbl);

    auto* m_lbl = new QLabel(message, this);
    m_lbl->setProperty("role", QStringLiteral("secondary"));
    m_lbl->setWordWrap(true);
    m_lbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
    text_col->addWidget(m_lbl);
    top->addLayout(text_col, 1);
    root->addLayout(top);

    auto* btns = new QHBoxLayout();
    btns->addStretch(1);
    auto* ok_btn = new QPushButton(QStringLiteral("OK"), this);
    ok_btn->setProperty("variant", QStringLiteral("primary"));
    ok_btn->setMinimumWidth(88);
    ok_btn->setDefault(true);
    connect(ok_btn, &QPushButton::clicked, this, &QDialog::accept);
    btns->addWidget(ok_btn);
    root->addLayout(btns);
}

void NoticeDialog::showNotice(
    QWidget* parent,
    const QString& title,
    const QString& message,
    const ThemeTokens& tokens) {
    NoticeDialog dlg(title, message, tokens, parent);
    dlg.exec();
}

// ---------------------------------------------------------------------------
// 2. ConfirmationDialog
// ---------------------------------------------------------------------------
ConfirmationDialog::ConfirmationDialog(
    const ConfirmationRequest& req,
    const QString& confirm_label,
    bool destructive,
    const ThemeTokens& tokens,
    QWidget* parent)
    : QDialog(parent) {
    const QString qtitle = QString::fromStdString(req.title);
    setWindowTitle(qtitle);
    setMinimumWidth(460);
    setMaximumWidth(580);
    setModal(true);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 18, 18, 16);
    root->setSpacing(12);

    auto* hdr = new QHBoxLayout();
    hdr->setSpacing(12);
    auto* badge = new QLabel(this);
    badge->setFixedSize(38, 38);
    badge->setAlignment(Qt::AlignCenter);
    if (destructive) {
        badge->setStyleSheet(QStringLiteral("background-color: %1; border-radius: 10px;").arg(tokens.danger_soft));
        badge->setPixmap(renderIconPixmap(QStringLiteral("trash"), 18, tokens.danger));
    } else {
        badge->setStyleSheet(QStringLiteral("background-color: %1; border: 1px solid %2; border-radius: 10px;")
                                 .arg(tokens.source_bg, tokens.source_border));
        badge->setPixmap(renderIconPixmap(QStringLiteral("shield"), 18, tokens.source_fg));
    }
    hdr->addWidget(badge, 0, Qt::AlignTop);

    auto* hcol = new QVBoxLayout();
    hcol->setSpacing(4);
    auto* t_lbl = new QLabel(qtitle, this);
    QFont tf = t_lbl->font();
    tf.setPixelSize(15);
    tf.setWeight(QFont::DemiBold);
    t_lbl->setFont(tf);
    hcol->addWidget(t_lbl);

    auto* msg_lbl = new QLabel(QString::fromStdString(req.message), this);
    msg_lbl->setProperty("role", QStringLiteral("secondary"));
    msg_lbl->setWordWrap(true);
    hcol->addWidget(msg_lbl);
    hdr->addLayout(hcol, 1);
    root->addLayout(hdr);

    if (!req.paths.empty() || req.destination.has_value()) {
        auto* card = new QFrame(this);
        card->setObjectName(QStringLiteral("CardBox"));
        auto* clay = new QVBoxLayout(card);
        clay->setContentsMargins(10, 8, 10, 8);
        clay->setSpacing(4);

        if (req.destination.has_value()) {
            auto* dl = new QLabel(
                QStringLiteral("Destination: %1").arg(QString::fromStdWString(*req.destination)), card);
            dl->setProperty("role", QStringLiteral("secondary"));
            dl->setWordWrap(true);
            clay->addWidget(dl);
        }

        const std::size_t show_n = std::min<std::size_t>(4, req.paths.size());
        for (std::size_t i = 0; i < show_n; ++i) {
            const std::filesystem::path p(req.paths[i]);
            auto* il = new QLabel(QStringLiteral("• %1").arg(QString::fromStdWString(p.filename().wstring())), card);
            clay->addWidget(il);
        }
        if (req.paths.size() > show_n) {
            auto* more = new QLabel(
                QStringLiteral("… and %1 more item(s)").arg(req.paths.size() - show_n), card);
            more->setProperty("role", QStringLiteral("muted"));
            clay->addWidget(more);
        }
        root->addWidget(card);
    }

    auto* undo_note = new QLabel(
        req.undoable
            ? QStringLiteral("Undoable within this session via Ctrl+Z.")
            : QStringLiteral("This action is not undoable via Ctrl+Z (items move to Windows Recycle Bin)."),
        this);
    undo_note->setProperty("role", QStringLiteral("muted"));
    root->addWidget(undo_note);

    auto* btns = new QHBoxLayout();
    btns->addStretch(1);
    auto* btn_cancel = new QPushButton(QStringLiteral("Cancel"), this);
    btn_cancel->setMinimumWidth(88);
    auto* btn_confirm = new QPushButton(confirm_label, this);
    btn_confirm->setProperty("variant", destructive ? QStringLiteral("danger") : QStringLiteral("primary"));
    btn_confirm->setMinimumWidth(110);

    connect(btn_cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(btn_confirm, &QPushButton::clicked, this, &QDialog::accept);

    btns->addWidget(btn_cancel);
    btns->addWidget(btn_confirm);
    root->addLayout(btns);

    if (req.default_cancel) {
        btn_cancel->setDefault(true);
        btn_cancel->setFocus();
    } else {
        btn_confirm->setDefault(true);
    }
}

bool ConfirmationDialog::ask(
    QWidget* parent,
    const ConfirmationRequest& req,
    const QString& confirm_label,
    bool destructive,
    const ThemeTokens& tokens) {
    ConfirmationDialog dlg(req, confirm_label, destructive, tokens, parent);
    return dlg.exec() == QDialog::Accepted;
}

// ---------------------------------------------------------------------------
// 3. RenameFilenameDialog
// ---------------------------------------------------------------------------
RenameFilenameDialog::RenameFilenameDialog(
    const std::wstring& current_filename,
    ScopeKind scope,
    const ThemeTokens& tokens,
    QWidget* parent)
    : QDialog(parent),
      original_name_(current_filename),
      original_ext_(std::filesystem::path(current_filename).extension().wstring()),
      scope_(scope) {
    setWindowTitle(QStringLiteral("Rename Asset"));
    setMinimumWidth(420);
    setModal(true);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 16);
    root->setSpacing(10);

    auto* lbl = new QLabel(QStringLiteral("New filename:"), this);
    root->addWidget(lbl);

    edit_ = new QLineEdit(QString::fromStdWString(current_filename), this);
    edit_->setMinimumHeight(34);
    root->addWidget(edit_);

    auto* hint = new QLabel(
        QStringLiteral("Extension is preserved by default; change it only if intended."), this);
    hint->setProperty("role", QStringLiteral("muted"));
    root->addWidget(hint);

    error_lbl_ = new QLabel(this);
    error_lbl_->setStyleSheet(QStringLiteral("color: %1;").arg(tokens.danger));
    error_lbl_->setVisible(false);
    root->addWidget(error_lbl_);

    auto* btns = new QHBoxLayout();
    btns->addStretch(1);
    auto* btn_cancel = new QPushButton(QStringLiteral("Cancel"), this);
    btn_rename_ = new QPushButton(QStringLiteral("Rename"), this);
    btn_rename_->setProperty("variant", QStringLiteral("primary"));
    btn_rename_->setDefault(true);

    connect(btn_cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(btn_rename_, &QPushButton::clicked, this, &QDialog::accept);
    connect(edit_, &QLineEdit::textChanged, this, [this]() { validateInput(); });

    btns->addWidget(btn_cancel);
    btns->addWidget(btn_rename_);
    root->addLayout(btns);
    validateInput();
}

void RenameFilenameDialog::showEvent(QShowEvent* event) {
    QDialog::showEvent(event);
    edit_->setFocus();
    const int full_len = static_cast<int>(original_name_.size());
    const int ext_len = static_cast<int>(original_ext_.size());
    const int stem_len = (full_len > ext_len) ? (full_len - ext_len) : full_len;
    edit_->setSelection(0, stem_len);
}

std::wstring RenameFilenameDialog::finalFilename() const {
    std::wstring typed = edit_->text().trimmed().toStdWString();
    if (typed.empty()) return {};
    if (!original_ext_.empty()) {
        const std::wstring typed_ext = std::filesystem::path(typed).extension().wstring();
        if (typed_ext.empty() || !isSupportedImageExtension(typed_ext)) {
            typed += original_ext_;
        }
    }
    return typed;
}

void RenameFilenameDialog::validateInput() {
    const std::wstring candidate = finalFilename();
    std::string err;
    if (!platform::validateWindowsLeafName(candidate, &err)) {
        error_lbl_->setText(QString::fromStdString(err));
        error_lbl_->setVisible(true);
        btn_rename_->setEnabled(false);
        return;
    }
    if (scope_ == ScopeKind::Source && !isSupportedImageExtension(candidate)) {
        error_lbl_->setText(QStringLiteral("Source assets must keep a supported image extension."));
        error_lbl_->setVisible(true);
        btn_rename_->setEnabled(false);
        return;
    }
    error_lbl_->setVisible(false);
    btn_rename_->setEnabled(true);
}

// ---------------------------------------------------------------------------
// 4. BatchRenameDialog
// ---------------------------------------------------------------------------
BatchRenameDialog::BatchRenameDialog(
    std::vector<std::wstring> source_paths,
    ProjectRootsContext roots_ctx,
    const ThemeTokens& tokens,
    QWidget* parent,
    std::vector<RenameTokenValues> file_info)
    : QDialog(parent),
      source_paths_(std::move(source_paths)),
      roots_ctx_(std::move(roots_ctx)),
      file_info_(std::move(file_info)) {
    setWindowTitle(QStringLiteral("Batch Rename"));
    setMinimumWidth(600);
    setModal(true);

    // Snapshot sibling filenames ONCE on open so live keystroke preview performs ZERO disk I/O!
    for (const auto& sp : source_paths_) {
        const std::wstring parent_dir = platform::normalizeSeparators(std::filesystem::path(sp).parent_path().wstring());
        const std::wstring parent_cf = platform::caseFold(parent_dir);
        if (!cached_siblings_.contains(parent_cf)) {
            cached_siblings_.emplace(parent_cf, FilesystemEngine::enumerateDirectoryCaseFolded(parent_dir));
        }
    }

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 16);
    root->setSpacing(10);

    auto* hdr = new QLabel(QStringLiteral("Batch rename %1 assets").arg(source_paths_.size()), this);
    QFont hf = hdr->font();
    hf.setPixelSize(17);
    hf.setWeight(QFont::DemiBold);
    hdr->setFont(hf);
    root->addWidget(hdr);
    auto* sub = new QLabel(QStringLiteral("Renames files on disk. Undo anytime with Ctrl+Z; clashing names are flagged before anything changes."), this);
    sub->setProperty("role", QStringLiteral("muted"));
    sub->setWordWrap(true);
    root->addWidget(sub);

    auto* prefix_lbl = new QLabel(QStringLiteral("Pattern"), this);
    root->addWidget(prefix_lbl);

    // NOTE: the pattern field must stay the dialog's first QLineEdit (tests and accessibility rely on it).
    prefix_edit_ = new QLineEdit(this);
    prefix_edit_->setMinimumHeight(36);
    prefix_edit_->setProperty("role", QStringLiteral("mono"));
    prefix_edit_->setPlaceholderText(QStringLiteral("e.g. enemy_{name}_{n:02}   or just a prefix like Dungeon_Enemy"));
    prefix_edit_->setAccessibleName(QStringLiteral("Rename pattern"));
    prefix_lbl->setBuddy(prefix_edit_);
    root->addWidget(prefix_edit_);

    // Clickable tokens insert at the cursor.
    auto* tok_row = new QHBoxLayout();
    tok_row->setSpacing(6);
    const std::pair<const char*, const char*> toks[] = {
        {"{name}", "Original name"}, {"{n:03}", "Number, padded to 3 digits"}, {"{n}", "Number"},
        {"{w}x{h}", "Width x height in pixels"}, {"{folder}", "Containing folder"}, {"{date}", "Modified date (YYYY-MM-DD)"}};
    for (const auto& [tok, tip] : toks) {
        auto* tb = new QPushButton(QString::fromLatin1(tok), this);
        tb->setProperty("variant", QStringLiteral("chip"));
        tb->setToolTip(QString::fromLatin1(tip));
        const QString t = QString::fromLatin1(tok);
        connect(tb, &QPushButton::clicked, this, [this, t]() {
            prefix_edit_->insert(t);
            prefix_edit_->setFocus();
        });
        tok_row->addWidget(tb);
    }
    tok_row->addStretch(1);
    root->addLayout(tok_row);

    // Find & replace / case / start number / saved patterns
    auto* opt_grid = new QGridLayout();
    opt_grid->setHorizontalSpacing(8);
    opt_grid->setVerticalSpacing(6);
    find_edit_ = new QLineEdit(this);
    find_edit_->setPlaceholderText(QStringLiteral("Find in {name}"));
    find_edit_->setAccessibleName(QStringLiteral("Find text in original name"));
    replace_edit_ = new QLineEdit(this);
    replace_edit_->setPlaceholderText(QStringLiteral("Replace with"));
    replace_edit_->setAccessibleName(QStringLiteral("Replacement text"));
    case_combo_ = new QComboBox(this);
    case_combo_->addItems({QStringLiteral("Keep case"), QStringLiteral("lowercase"), QStringLiteral("UPPERCASE"),
                           QStringLiteral("snake_case"), QStringLiteral("kebab-case")});
    case_combo_->setAccessibleName(QStringLiteral("Letter case"));
    start_spin_ = new QSpinBox(this);
    start_spin_->setRange(0, 99999);
    start_spin_->setValue(1);
    start_spin_->setPrefix(QStringLiteral("Start at "));
    start_spin_->setAccessibleName(QStringLiteral("First number"));
    opt_grid->addWidget(find_edit_, 0, 0);
    opt_grid->addWidget(replace_edit_, 0, 1);
    opt_grid->addWidget(case_combo_, 1, 0);
    opt_grid->addWidget(start_spin_, 1, 1);
    root->addLayout(opt_grid);

    auto* tmpl_row = new QHBoxLayout();
    template_combo_ = new QComboBox(this);
    template_combo_->setAccessibleName(QStringLiteral("Saved patterns"));
    template_combo_->addItem(QStringLiteral("Saved patterns…"));
    {
        QSettings st;
        for (const QString& t : st.value(QStringLiteral("rename/templates")).toStringList()) template_combo_->addItem(t);
    }
    auto* btn_save_tmpl = new QPushButton(QStringLiteral("Save pattern"), this);
    btn_save_tmpl->setProperty("variant", QStringLiteral("ghost"));
    connect(template_combo_, &QComboBox::activated, this, [this](int idx) {
        if (idx > 0) prefix_edit_->setText(template_combo_->itemText(idx));
    });
    connect(btn_save_tmpl, &QPushButton::clicked, this, [this]() {
        const QString t = prefix_edit_->text().trimmed();
        if (t.isEmpty()) return;
        QSettings st;
        QStringList list = st.value(QStringLiteral("rename/templates")).toStringList();
        list.removeAll(t);
        list.prepend(t);
        while (list.size() > 12) list.removeLast();
        st.setValue(QStringLiteral("rename/templates"), list);
        template_combo_->clear();
        template_combo_->addItem(QStringLiteral("Saved patterns…"));
        template_combo_->addItems(list);
    });
    tmpl_row->addWidget(template_combo_, 1);
    tmpl_row->addWidget(btn_save_tmpl);
    root->addLayout(tmpl_row);

    auto* guidance_lbl = new QLabel(
        QStringLiteral("The original extension is always kept. A plain prefix works like v1: "
                       "\"Dungeon_Enemy\" → Dungeon_Enemy_001.png, Dungeon_Enemy_002.png …"),
        this);
    guidance_lbl->setProperty("role", QStringLiteral("muted"));
    guidance_lbl->setWordWrap(true);
    root->addWidget(guidance_lbl);

    ext_warning_lbl_ = new QLabel(this);
    ext_warning_lbl_->setObjectName(QStringLiteral("BatchRenameExtWarning"));
    ext_warning_lbl_->setStyleSheet(QStringLiteral("color: %1;").arg(
        tokens.source_fg.isEmpty() ? QStringLiteral("#F4C16B") : tokens.source_fg));
    ext_warning_lbl_->setWordWrap(true);
    ext_warning_lbl_->setVisible(false);
    root->addWidget(ext_warning_lbl_);

    preview_model_ = new QStringListModel(this);
    preview_view_ = new QListView(this);
    preview_view_->setModel(preview_model_);
    preview_view_->setUniformItemSizes(true);
    preview_view_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    preview_view_->setMinimumHeight(180);
    preview_view_->setMaximumHeight(240);
    root->addWidget(preview_view_);

    status_lbl_ = new QLabel(this);
    status_lbl_->setStyleSheet(QStringLiteral("color: %1;").arg(tokens.danger));
    status_lbl_->setWordWrap(true);
    status_lbl_->setVisible(false);
    root->addWidget(status_lbl_);

    auto* btns = new QHBoxLayout();
    btns->addStretch(1);
    auto* btn_cancel = new QPushButton(QStringLiteral("Cancel"), this);
    btn_apply_ = new QPushButton(QStringLiteral("Rename All"), this);
    btn_apply_->setProperty("variant", QStringLiteral("primary"));
    btn_apply_->setEnabled(false);

    connect(btn_cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(btn_apply_, &QPushButton::clicked, this, &QDialog::accept);

    debounce_timer_.setSingleShot(true);
    debounce_timer_.setInterval(50);
    connect(&debounce_timer_, &QTimer::timeout, this, &BatchRenameDialog::recomputePreview);
    connect(prefix_edit_, &QLineEdit::textChanged, this, [this]() { debounce_timer_.start(); });
    connect(find_edit_, &QLineEdit::textChanged, this, [this]() { debounce_timer_.start(); });
    connect(replace_edit_, &QLineEdit::textChanged, this, [this]() { debounce_timer_.start(); });
    connect(case_combo_, &QComboBox::currentIndexChanged, this, [this]() { debounce_timer_.start(); });
    connect(start_spin_, &QSpinBox::valueChanged, this, [this]() { debounce_timer_.start(); });

    btns->addWidget(btn_cancel);
    btns->addWidget(btn_apply_);
    root->addLayout(btns);
}

void BatchRenameDialog::recomputePreview() {
    const std::wstring prefix = prefix_edit_->text().trimmed().toStdWString();
    if (prefix.empty()) {
        preview_model_->setStringList({});
        ext_warning_lbl_->setVisible(false);
        status_lbl_->setVisible(false);
        btn_apply_->setEnabled(false);
        return;
    }

    const std::wstring typed_ext = std::filesystem::path(prefix).extension().wstring();
    if (!typed_ext.empty() && isSupportedImageExtension(prefix)) {
        ext_warning_lbl_->setText(
            QStringLiteral("Note: \"%1\" ends with \"%2\". Numbering and original file extensions are added "
                           "automatically, so entering a prefix like \"Dungeon_Enemy\" avoids \"%1_001%2\".")
                .arg(QString::fromStdWString(prefix))
                .arg(QString::fromStdWString(typed_ext)));
        ext_warning_lbl_->setVisible(true);
    } else {
        ext_warning_lbl_->setVisible(false);
    }

    if (prefix.find(L'{') == std::wstring::npos && find_edit_->text().isEmpty() && case_combo_->currentIndex() == 0 &&
        start_spin_->value() == 1) {
        // v1 prefix behaviour (keeps the prefix validation and messages users know)
        current_preview_ = FilesystemEngine::buildAndValidateBatchRename(
            source_paths_, prefix, roots_ctx_, &cached_siblings_);
    } else {
        RenamePatternOptions opts;
        opts.pattern = prefix;
        opts.find = find_edit_->text().toStdWString();
        opts.replace = replace_edit_->text().toStdWString();
        opts.letter_case = static_cast<RenameCase>(case_combo_->currentIndex());
        opts.start = static_cast<std::size_t>(start_spin_->value());
        current_preview_ = FilesystemEngine::buildAndValidateBatchRenamePattern(
            source_paths_, opts, roots_ctx_, &cached_siblings_, file_info_.empty() ? nullptr : &file_info_);
    }

    QStringList rows;
    rows.reserve(static_cast<qsizetype>(current_preview_.preview_rows.size()));
    for (const auto& r : current_preview_.preview_rows) {
        rows.push_back(QString::fromUtf8(r.data(), static_cast<qsizetype>(r.size())));
    }
    preview_model_->setStringList(rows);

    if (!current_preview_.valid) {
        status_lbl_->setText(QString::fromStdString(current_preview_.error_message));
        status_lbl_->setVisible(true);
        btn_apply_->setEnabled(false);
    } else if (current_preview_.plan.empty()) {
        status_lbl_->setText(QStringLiteral("All selected filenames already match this pattern."));
        status_lbl_->setVisible(true);
        btn_apply_->setEnabled(false);
    } else {
        status_lbl_->setVisible(false);
        btn_apply_->setEnabled(true);
    }
}

// ---------------------------------------------------------------------------
// 5. HiddenItemsDialog
// ---------------------------------------------------------------------------
HiddenItemsDialog::HiddenItemsDialog(
    const std::vector<HiddenItemRecord>& items,
    const ThemeTokens&,
    QWidget* parent)
    : QDialog(parent), items_(items) {
    setWindowTitle(QStringLiteral("Hidden Source Items (%1)").arg(items_.size()));
    setMinimumWidth(560);
    setModal(true);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 16);
    root->setSpacing(10);

    auto* desc = new QLabel(
        QStringLiteral("Items below were hidden from the library view without modifying or deleting files on disk."),
        this);
    desc->setProperty("role", QStringLiteral("secondary"));
    desc->setWordWrap(true);
    root->addWidget(desc);

    list_ = new QListWidget(this);
    list_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    list_->setMinimumHeight(200);
    for (const auto& rec : items_) {
        const QString kind = rec.is_dir ? QStringLiteral("[Folder] ") : QStringLiteral("[Asset] ");
        const QString miss = rec.exists_on_disk ? QString{} : QStringLiteral(" (missing on disk)");
        auto* li = new QListWidgetItem(kind + QString::fromStdWString(rec.path) + miss, list_);
        li->setData(Qt::UserRole, QString::fromStdWString(rec.path));
    }
    root->addWidget(list_);

    auto* btns = new QHBoxLayout();
    auto* btn_all = new QPushButton(QStringLiteral("Restore All"), this);
    btn_all->setEnabled(!items_.empty());
    connect(btn_all, &QPushButton::clicked, this, [this]() {
        restore_paths_.clear();
        for (const auto& rec : items_) restore_paths_.push_back(rec.path);
        accept();
    });
    btns->addWidget(btn_all);
    btns->addStretch(1);

    auto* btn_close = new QPushButton(QStringLiteral("Close"), this);
    connect(btn_close, &QPushButton::clicked, this, &QDialog::reject);
    btns->addWidget(btn_close);

    auto* btn_sel = new QPushButton(QStringLiteral("Restore Selected"), this);
    btn_sel->setProperty("variant", QStringLiteral("primary"));
    btn_sel->setEnabled(!items_.empty());
    connect(btn_sel, &QPushButton::clicked, this, [this]() {
        restore_paths_.clear();
        for (QListWidgetItem* sel : list_->selectedItems()) {
            restore_paths_.push_back(sel->data(Qt::UserRole).toString().toStdWString());
        }
        if (!restore_paths_.empty()) accept();
    });
    btns->addWidget(btn_sel);
    root->addLayout(btns);
}

// ---------------------------------------------------------------------------
// 6. AppearanceDialog (Fixes Bug B10 stale mock-data About copy!)
// ---------------------------------------------------------------------------
AppearanceDialog::AppearanceDialog(
    const UserPreferences& initial_prefs,
    std::function<void(const UserPreferences&)> on_live_change,
    QWidget* parent)
    : QDialog(parent),
      prefs_(initial_prefs.normalized()),
      on_live_change_(std::move(on_live_change)) {
    setWindowTitle(QStringLiteral("Appearance & Preferences"));
    setMinimumWidth(510);
    setModal(true);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 16);
    root->setSpacing(12);

    // 1. APPLICATION THEME
    auto* th_lbl = new QLabel(QStringLiteral("Appearance"), this);
    th_lbl->setProperty("role", QStringLiteral("section-title"));
    root->addWidget(th_lbl);

    auto* th_grid = new QGridLayout();
    th_grid->setSpacing(8);
    const QString sys_det = platform::detectWindowsAppsUseLightTheme() ? QStringLiteral("Light") : QStringLiteral("Dark");
    const std::pair<const char*, QString> modes[4] = {
        {"system", QStringLiteral("System (%1)").arg(sys_det)},
        {"dark", QStringLiteral("Dark")},
        {"black", QStringLiteral("OLED (pure black)")},
        {"light", QStringLiteral("Light")},
    };
    for (int i = 0; i < 4; ++i) {
        auto* b = new QPushButton(modes[i].second, this);
        b->setProperty("variant", QStringLiteral("toggle"));
        b->setCheckable(true);
        const std::string key = modes[i].first;
        connect(b, &QPushButton::clicked, this, [this, key]() {
            prefs_.theme_mode = key;
            syncControlsFromPrefs();
            notifyLiveChange();
        });
        theme_buttons_.emplace_back(key, b);
        th_grid->addWidget(b, i / 2, i % 2);
    }
    root->addLayout(th_grid);

    // 2. ACCENT COLOR
    auto* ac_lbl = new QLabel(QStringLiteral("Accent colour"), this);
    ac_lbl->setProperty("role", QStringLiteral("section-title"));
    root->addWidget(ac_lbl);

    auto* ac_grid = new QGridLayout();
    ac_grid->setSpacing(8);
    for (std::size_t i = 0; i < kAccentPresets.size(); ++i) {
        const auto& preset = kAccentPresets[i];
        auto* b = new QPushButton(this);
        b->setProperty("variant", QStringLiteral("toggle"));
        b->setCheckable(true);
        b->setFixedSize(40, 34);
        b->setToolTip(QString::fromLatin1(preset.display_name));
        b->setAccessibleName(QString::fromLatin1(preset.display_name));
        QPixmap sw(18 * 2, 18 * 2);
        sw.setDevicePixelRatio(2.0);
        sw.fill(Qt::transparent);
        {
            QPainter sp(&sw);
            sp.setRenderHint(QPainter::Antialiasing, true);
            sp.setPen(Qt::NoPen);
            sp.setBrush(QColor(QString::fromLatin1(preset.dark_hex)));
            sp.drawRoundedRect(QRectF(1.0, 1.0, 16.0, 16.0), 4.0, 4.0);
        }
        b->setIconSize(QSize(18, 18));
        b->setIcon(QIcon(sw));
        const std::string key = preset.key;
        connect(b, &QPushButton::clicked, this, [this, key]() {
            prefs_.accent_key = key;
            syncControlsFromPrefs();
            notifyLiveChange();
        });
        accent_buttons_.emplace_back(key, b);
        ac_grid->addWidget(b, 0, static_cast<int>(i));
    }
    ac_grid->setColumnStretch(static_cast<int>(kAccentPresets.size()), 1);
    root->addLayout(ac_grid);

    // 3. THUMBNAIL & PREVIEW DISPLAY
    auto* dp_lbl = new QLabel(QStringLiteral("Thumbnails & preview"), this);
    dp_lbl->setProperty("role", QStringLiteral("section-title"));
    root->addWidget(dp_lbl);

    auto* sl_row = new QHBoxLayout();
    sl_row->addWidget(new QLabel(QStringLiteral("Card Thumbnail Size:"), this));
    thumb_slider_ = new QSlider(Qt::Horizontal, this);
    thumb_slider_->setRange(96, 232);
    thumb_slider_->setSingleStep(8);
    sl_row->addWidget(thumb_slider_, 1);
    thumb_val_lbl_ = new QLabel(this);
    thumb_val_lbl_->setFixedWidth(44);
    sl_row->addWidget(thumb_val_lbl_);
    root->addLayout(sl_row);

    chk_badges_ = new QCheckBox(QStringLiteral("Show format badges (PNG, JPG, WEBP, BMP, GIF) on cards"), this);
    chk_dims_ = new QCheckBox(QStringLiteral("Show pixel dimensions and file size on cards"), this);
    chk_grid_alpha_ = new QCheckBox(QStringLiteral("Render alpha checkerboard behind transparent grid cards"), this);
    chk_insp_alpha_ = new QCheckBox(QStringLiteral("Render alpha checkerboard in Inspector preview"), this);
    chk_reduced_motion_ = new QCheckBox(QStringLiteral("Reduce interface motion animations"), this);

    root->addWidget(chk_badges_);
    root->addWidget(chk_dims_);
    root->addWidget(chk_grid_alpha_);
    root->addWidget(chk_insp_alpha_);
    root->addWidget(chk_reduced_motion_);

    // 3b. FILE INFO (Inspector)
    auto* fi_lbl = new QLabel(QStringLiteral("File info"), this);
    fi_lbl->setProperty("role", QStringLiteral("section-title"));
    root->addWidget(fi_lbl);
    auto* pd_row = new QHBoxLayout();
    pd_row->setSpacing(6);
    pd_row->addWidget(new QLabel(QStringLiteral("Show path as:"), this));
    const std::pair<const char*, const char*> pmodes[3] = {{"full", "Full"}, {"relative", "Relative"}, {"both", "Both"}};
    for (const auto& [key, label] : pmodes) {
        auto* b = new QPushButton(QString::fromLatin1(label), this);
        b->setProperty("variant", QStringLiteral("toggle"));
        b->setCheckable(true);
        const std::string k = key;
        connect(b, &QPushButton::clicked, this, [this, k]() {
            prefs_.path_display = k;
            prefs_.display_relative_paths_in_inspector = (k == "relative");
            syncControlsFromPrefs();
            notifyLiveChange();
        });
        path_buttons_.emplace_back(k, b);
        pd_row->addWidget(b);
    }
    pd_row->addStretch(1);
    root->addLayout(pd_row);
    chk_file_size_ = new QCheckBox(QStringLiteral("Show file size"), this);
    chk_file_dates_ = new QCheckBox(QStringLiteral("Show created / modified dates"), this);
    chk_file_hash_ = new QCheckBox(QStringLiteral("Show file hash (SHA-256, for spotting duplicates)"), this);
    root->addWidget(chk_file_size_);
    root->addWidget(chk_file_dates_);
    root->addWidget(chk_file_hash_);

    connect(thumb_slider_, &QSlider::valueChanged, this, [this](int v) {
        if (updating_) return;
        prefs_.thumbnail_size = v;
        thumb_val_lbl_->setText(QStringLiteral("%1px").arg(v));
        notifyLiveChange();
    });
    auto onChk = [this]() {
        if (updating_) return;
        prefs_.show_format_badges = chk_badges_->isChecked();
        prefs_.show_dimensions_on_card = chk_dims_->isChecked();
        prefs_.show_checkerboard_cards = chk_grid_alpha_->isChecked();
        prefs_.show_checkerboard_inspector = chk_insp_alpha_->isChecked();
        prefs_.show_file_size = chk_file_size_->isChecked();
        prefs_.show_file_dates = chk_file_dates_->isChecked();
        prefs_.show_file_hash = chk_file_hash_->isChecked();
        prefs_.reduced_motion = chk_reduced_motion_->isChecked();
        notifyLiveChange();
    };
    connect(chk_badges_, &QCheckBox::toggled, this, onChk);
    connect(chk_dims_, &QCheckBox::toggled, this, onChk);
    connect(chk_grid_alpha_, &QCheckBox::toggled, this, onChk);
    connect(chk_insp_alpha_, &QCheckBox::toggled, this, onChk);
    connect(chk_file_size_, &QCheckBox::toggled, this, onChk);
    connect(chk_file_dates_, &QCheckBox::toggled, this, onChk);
    connect(chk_file_hash_, &QCheckBox::toggled, this, onChk);
    connect(chk_reduced_motion_, &QCheckBox::toggled, this, onChk);

    // 4. Native Offline Privacy & Architecture Card (Fixes Bug B10!)
    auto* about_card = new QFrame(this);
    about_card->setObjectName(QStringLiteral("CardBox"));
    auto* alay = new QVBoxLayout(about_card);
    alay->setContentsMargins(12, 10, 12, 10);
    alay->setSpacing(4);
    auto* atitle = new QLabel(QStringLiteral("PixelTrunk — Indie Asset Organizer (v" PIXELTRUNK_VERSION ")"), about_card);
    QFont af = atitle->font();
    af.setWeight(QFont::DemiBold);
    atitle->setFont(af);
    alay->addWidget(atitle);
    auto* atag = new QLabel(
        QStringLiteral("Organize faster. Create more. · Fast. Lightweight. Offline."),
        about_card);
    atag->setProperty("role", QStringLiteral("muted"));
    atag->setWordWrap(true);
    alay->addWidget(atag);
    auto* abody = new QLabel(
        QStringLiteral("100% offline local operation · Zero telemetry, no accounts · Cloud folders sync through your own Dropbox, Google Drive or OneDrive app · "
                       "Protected Source roots & journaled filesystem safety."),
        about_card);
    abody->setProperty("role", QStringLiteral("secondary"));
    abody->setWordWrap(true);
    alay->addWidget(abody);
    root->addWidget(about_card);

    // 5. Footer
    auto* footer = new QHBoxLayout();
    auto* btn_reset = new QPushButton(QStringLiteral("Reset Defaults"), this);
    btn_reset->setProperty("variant", QStringLiteral("ghost"));
    connect(btn_reset, &QPushButton::clicked, this, [this]() {
        const auto saved_split = prefs_.splitter_sizes;
        prefs_ = UserPreferences{};
        prefs_.splitter_sizes = saved_split;
        syncControlsFromPrefs();
        notifyLiveChange();
    });
    footer->addWidget(btn_reset);
    footer->addStretch(1);

    auto* btn_done = new QPushButton(QStringLiteral("Done"), this);
    btn_done->setProperty("variant", QStringLiteral("primary"));
    btn_done->setDefault(true);
    connect(btn_done, &QPushButton::clicked, this, &QDialog::accept);
    footer->addWidget(btn_done);
    root->addLayout(footer);

    syncControlsFromPrefs();
}

void AppearanceDialog::syncControlsFromPrefs() {
    updating_ = true;
    for (auto& [k, b] : theme_buttons_) {
        b->setChecked(prefs_.theme_mode == k);
    }
    for (auto& [k, b] : accent_buttons_) {
        b->setChecked(prefs_.accent_key == k);
    }
    thumb_slider_->setValue(prefs_.thumbnail_size);
    thumb_val_lbl_->setText(QStringLiteral("%1px").arg(prefs_.thumbnail_size));
    chk_badges_->setChecked(prefs_.show_format_badges);
    chk_dims_->setChecked(prefs_.show_dimensions_on_card);
    chk_grid_alpha_->setChecked(prefs_.show_checkerboard_cards);
    chk_insp_alpha_->setChecked(prefs_.show_checkerboard_inspector);
    for (auto& [k, b] : path_buttons_) {
        b->setChecked(prefs_.path_display == k);
    }
    chk_file_size_->setChecked(prefs_.show_file_size);
    chk_file_dates_->setChecked(prefs_.show_file_dates);
    chk_file_hash_->setChecked(prefs_.show_file_hash);
    chk_reduced_motion_->setChecked(prefs_.reduced_motion);
    updating_ = false;
}

void AppearanceDialog::notifyLiveChange() {
    if (on_live_change_) {
        on_live_change_(prefs_);
    }
}

// ---------------------------------------------------------------------------
// 7. NewProjectDialog
// ---------------------------------------------------------------------------
NewProjectDialog::NewProjectDialog(const ThemeTokens& tokens, QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(QStringLiteral("Create New Project"));
    setMinimumWidth(500);
    setModal(true);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 16);
    root->setSpacing(10);

    root->addWidget(new QLabel(QStringLiteral("Project Name:"), this));
    name_edit_ = new QLineEdit(this);
    name_edit_->setPlaceholderText(QStringLiteral("e.g. Dungeon Action RPG"));
    root->addWidget(name_edit_);

    root->addWidget(new QLabel(QStringLiteral("Dedicated Workspace Folder (editable working library):"), this));
    auto* ws_row = new QHBoxLayout();
    ws_edit_ = new QLineEdit(this);
    ws_edit_->setPlaceholderText(QStringLiteral("Select or create a dedicated Workspace folder..."));
    auto* ws_browse = new QPushButton(QStringLiteral("Browse..."), this);
    connect(ws_browse, &QPushButton::clicked, this, [this]() {
        const QString dir = QFileDialog::getExistingDirectory(this, QStringLiteral("Select Workspace Folder"));
        if (!dir.isEmpty()) ws_edit_->setText(QDir::toNativeSeparators(dir));
    });
    ws_row->addWidget(ws_edit_, 1);
    ws_row->addWidget(ws_browse, 0);
    root->addLayout(ws_row);

    root->addWidget(new QLabel(QStringLiteral("Optional Initial Source Pack Folder (protected root):"), this));
    auto* src_row = new QHBoxLayout();
    src_edit_ = new QLineEdit(this);
    src_edit_->setPlaceholderText(QStringLiteral("Optional: select a downloaded asset pack folder..."));
    auto* src_browse = new QPushButton(QStringLiteral("Browse..."), this);
    connect(src_browse, &QPushButton::clicked, this, [this]() {
        const QString dir = QFileDialog::getExistingDirectory(this, QStringLiteral("Select Source Pack Folder"));
        if (!dir.isEmpty()) src_edit_->setText(QDir::toNativeSeparators(dir));
    });
    src_row->addWidget(src_edit_, 1);
    src_row->addWidget(src_browse, 0);
    root->addLayout(src_row);

    error_lbl_ = new QLabel(this);
    error_lbl_->setStyleSheet(QStringLiteral("color: %1;").arg(tokens.danger));
    error_lbl_->setVisible(false);
    root->addWidget(error_lbl_);

    auto* btns = new QHBoxLayout();
    btns->addStretch(1);
    auto* btn_cancel = new QPushButton(QStringLiteral("Cancel"), this);
    btn_create_ = new QPushButton(QStringLiteral("Create Project"), this);
    btn_create_->setProperty("variant", QStringLiteral("primary"));
    btn_create_->setEnabled(false);

    connect(btn_cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(btn_create_, &QPushButton::clicked, this, &QDialog::accept);
    connect(name_edit_, &QLineEdit::textChanged, this, [this]() { validateForm(); });
    connect(ws_edit_, &QLineEdit::textChanged, this, [this]() { validateForm(); });

    btns->addWidget(btn_cancel);
    btns->addWidget(btn_create_);
    root->addLayout(btns);
}

void NewProjectDialog::validateForm() {
    const bool ok = !name_edit_->text().trimmed().isEmpty() && !ws_edit_->text().trimmed().isEmpty();
    btn_create_->setEnabled(ok);
}

NewProjectInput NewProjectDialog::resultInput() const {
    NewProjectInput out;
    out.name = name_edit_->text().trimmed().toStdString();
    out.workspace_dir = platform::normalizeSeparators(ws_edit_->text().trimmed().toStdWString());
    const std::wstring s = platform::normalizeSeparators(src_edit_->text().trimmed().toStdWString());
    if (!s.empty()) out.source_dirs.push_back(s);
    return out;
}

// ---------------------------------------------------------------------------
// 8. RecoveryReviewDialog
// ---------------------------------------------------------------------------
RecoveryReviewDialog::RecoveryReviewDialog(
    DurableRecoveryJournal& journal,
    const std::vector<JournalBatchRecord>& blocking_batches,
    const ThemeTokens& tokens,
    QWidget* parent)
    : QDialog(parent), journal_(journal), batches_(blocking_batches) {
    setWindowTitle(QStringLiteral("Recovery Review Required"));
    setMinimumWidth(620);
    setModal(true);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 16);
    root->setSpacing(12);

    auto* intro = new QLabel(
        QStringLiteral("Unresolved operation journal record(s) were detected for this Workspace. "
                       "New mutating operations remain paused until you review or recover them."),
        this);
    intro->setProperty("role", QStringLiteral("secondary"));
    intro->setWordWrap(true);
    root->addWidget(intro);

    bool any_recoverable = false;
    const std::size_t show_b = std::min<std::size_t>(5, batches_.size());
    for (std::size_t i = 0; i < show_b; ++i) {
        const auto summary = DurableRecoveryJournal::summarizeBatch(batches_[i]);
        if (summary.recoverable_from_temp_or_target > 0 && !summary.is_legacy_json) {
            any_recoverable = true;
        }

        auto* card = new QFrame(this);
        card->setObjectName(QStringLiteral("CardBox"));
        auto* clay = new QVBoxLayout(card);
        clay->setContentsMargins(10, 8, 10, 8);
        clay->setSpacing(4);

        auto* btitle = new QLabel(
            QStringLiteral("Batch %1 · %2 · status=%3 (%4 entries: %5 at source, %6 at target, %7 recoverable)")
                .arg(QString::fromStdString(summary.batch_id.substr(0, 10)))
                .arg(QString::fromStdString(summary.kind))
                .arg(QString::fromStdString(summary.status))
                .arg(summary.total_entries)
                .arg(summary.untouched_at_source)
                .arg(summary.completed_at_target)
                .arg(summary.recoverable_from_temp_or_target),
            card);
        QFont bf = btitle->font();
        bf.setWeight(QFont::DemiBold);
        btitle->setFont(bf);
        btitle->setWordWrap(true);
        clay->addWidget(btitle);

        for (const auto& sample : summary.sample_lines) {
            auto* sl = new QLabel(QStringLiteral("  • %1").arg(QString::fromStdString(sample)), card);
            sl->setProperty("role", QStringLiteral("muted"));
            clay->addWidget(sl);
        }
        root->addWidget(card);
    }

    status_lbl_ = new QLabel(this);
    status_lbl_->setStyleSheet(QStringLiteral("color: %1;").arg(tokens.workspace_fg));
    status_lbl_->setWordWrap(true);
    status_lbl_->setVisible(false);
    root->addWidget(status_lbl_);

    auto* btns = new QHBoxLayout();
    if (any_recoverable) {
        auto* btn_rec = new QPushButton(QStringLiteral("Recover Missing Originals (Copy-Only)"), this);
        connect(btn_rec, &QPushButton::clicked, this, [this]() {
            int recovered = 0;
            for (const auto& b : batches_) {
                if (!b.is_legacy_json) {
                    const auto out = journal_.recoverMissingOriginals(b.id);
                    recovered += static_cast<int>(out.completed.size());
                }
            }
            status_lbl_->setText(
                QStringLiteral("Copied back %1 verified missing original(s).Staging evidence was preserved.")
                    .arg(recovered));
            status_lbl_->setVisible(true);
        });
        btns->addWidget(btn_rec);
    }

    btns->addStretch(1);

    auto* btn_keep = new QPushButton(QStringLiteral("Keep Blocked"), this);
    btn_keep->setDefault(true);
    connect(btn_keep, &QPushButton::clicked, this, &QDialog::reject);
    btns->addWidget(btn_keep);

    auto* btn_mark = new QPushButton(QStringLiteral("Mark Reviewed"), this);
    btn_mark->setProperty("variant", QStringLiteral("primary"));
    connect(btn_mark, &QPushButton::clicked, this, [this]() {
        bool all_ok = true;
        for (const auto& b : batches_) {
            if (!journal_.markReviewed(b.id)) {
                all_ok = false;
            }
        }
        unblocked_ = all_ok && !journal_.hasBlockingBatches(false);
        accept();
    });
    btns->addWidget(btn_mark);
    root->addLayout(btns);
    btn_keep->setFocus();
}

// ---------------------------------------------------------------------------
// 9. DuplicateReviewDialog
// ---------------------------------------------------------------------------
DuplicateReviewDialog::DuplicateReviewDialog(
    const DuplicateScanResult& scan,
    const ThemeTokens&,
    QWidget* parent)
    : QDialog(parent), scan_(scan) {
    setWindowTitle(QStringLiteral("Duplicates Found in Workspace"));
    resize(840, 520);
    setModal(true);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 16);
    root->setSpacing(10);

    auto* desc = new QLabel(
        QStringLiteral("Found %1 byte-identical SHA-256 duplicate group(s) in Workspace. "
                       "At least one keeper copy per group is always protected."),
        this);
    desc->setProperty("role", QStringLiteral("secondary"));
    desc->setWordWrap(true);
    root->addWidget(desc);

    tree_ = new QTreeWidget(this);
    tree_->setColumnCount(3);
    tree_->setHeaderLabels({QStringLiteral("File / Group"), QStringLiteral("Size"), QStringLiteral("Full Path")});
    tree_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    tree_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    tree_->header()->setSectionResizeMode(2, QHeaderView::Stretch);

    for (std::size_t g = 0; g < scan_.groups.size(); ++g) {
        const auto& [sha, items] = scan_.groups[g];
        auto* grp = new QTreeWidgetItem(tree_, {
            QStringLiteral("Group %1 (%2 identical copies · SHA-256 %3…)")
                .arg(g + 1)
                .arg(items.size())
                .arg(QString::fromStdString(sha.substr(0, 12))),
            QString::fromStdString(formatByteSize(items.empty() ? 0 : items[0].identity.size_bytes)),
            {}});
        grp->setExpanded(true);

        for (std::size_t i = 0; i < items.size(); ++i) {
            const std::filesystem::path p(items[i].path);
            const QString tag = (i == 0) ? QStringLiteral(" [Keep]") : QStringLiteral(" [Duplicate]");
            auto* child = new QTreeWidgetItem(grp, {
                QString::fromStdWString(p.filename().wstring()) + tag,
                QString::fromStdString(formatByteSize(items[i].identity.size_bytes)),
                QString::fromStdWString(items[i].path)});
            child->setData(0, Qt::UserRole, QString::fromStdWString(items[i].path));
            child->setFlags(child->flags() | Qt::ItemIsUserCheckable);
            child->setCheckState(0, (i == 0) ? Qt::Unchecked : Qt::Checked);
        }
    }
    root->addWidget(tree_, 1);

    auto* btns = new QHBoxLayout();
    auto* btn_sug = new QPushButton(QStringLiteral("Select Duplicates (Keep First)"), this);
    connect(btn_sug, &QPushButton::clicked, this, &DuplicateReviewDialog::selectSuggested);
    btns->addWidget(btn_sug);
    btns->addStretch(1);

    auto* btn_close = new QPushButton(QStringLiteral("Cancel"), this);
    btn_close->setDefault(true);
    connect(btn_close, &QPushButton::clicked, this, &QDialog::reject);
    btns->addWidget(btn_close);

    auto* btn_rec = new QPushButton(QStringLiteral("Move Selected to Recycle Bin"), this);
    btn_rec->setProperty("variant", QStringLiteral("danger"));
    connect(btn_rec, &QPushButton::clicked, this, &QDialog::accept);
    btns->addWidget(btn_rec);
    root->addLayout(btns);
    btn_close->setFocus();
}

void DuplicateReviewDialog::selectSuggested() {
    for (int g = 0; g < tree_->topLevelItemCount(); ++g) {
        QTreeWidgetItem* grp = tree_->topLevelItem(g);
        for (int i = 0; i < grp->childCount(); ++i) {
            grp->child(i)->setCheckState(0, (i == 0) ? Qt::Unchecked : Qt::Checked);
        }
    }
}

std::vector<std::wstring> DuplicateReviewDialog::selectedPathsToRecycle() const {
    std::vector<std::wstring> out;
    for (int g = 0; g < tree_->topLevelItemCount(); ++g) {
        QTreeWidgetItem* grp = tree_->topLevelItem(g);
        for (int i = 0; i < grp->childCount(); ++i) {
            QTreeWidgetItem* ch = grp->child(i);
            if (ch->checkState(0) == Qt::Checked) {
                out.push_back(ch->data(0, Qt::UserRole).toString().toStdWString());
            }
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// 10. Collision & Delete Mode Prompts
// ---------------------------------------------------------------------------
CollisionChoice promptCollisionChoice(
    QWidget* parent,
    const std::wstring& dest_dir,
    const std::vector<std::pair<std::wstring, std::wstring>>& collisions) {
    QMessageBox box(parent);
    box.setIcon(QMessageBox::Question);
    box.setWindowTitle(QStringLiteral("Filename Collision Detected"));

    QStringList names;
    const std::size_t n = std::min<std::size_t>(5, collisions.size());
    for (std::size_t i = 0; i < n; ++i) {
        names.push_back(QStringLiteral("• %1").arg(
            QString::fromStdWString(std::filesystem::path(collisions[i].first).filename().wstring())));
    }
    if (collisions.size() > n) {
        names.push_back(QStringLiteral("… and %1 more").arg(collisions.size() - n));
    }

    box.setText(QStringLiteral("%1 file(s) already exist in '%2':\n\n%3")
                    .arg(collisions.size())
                    .arg(QString::fromStdWString(std::filesystem::path(dest_dir).filename().wstring()))
                    .arg(names.join(QStringLiteral("\n"))));

    QPushButton* btn_keep = box.addButton(QStringLiteral("Keep Both (Rename Copy)"), QMessageBox::AcceptRole);
    QPushButton* btn_skip = box.addButton(QStringLiteral("Skip Existing"), QMessageBox::ActionRole);
    QPushButton* btn_cancel = box.addButton(QStringLiteral("Cancel"), QMessageBox::RejectRole);
    box.setDefaultButton(btn_cancel);

    box.exec();
    if (box.clickedButton() == btn_keep) return CollisionChoice::RenameCopy;
    if (box.clickedButton() == btn_skip) return CollisionChoice::SkipExisting;
    return CollisionChoice::Cancel;
}

WorkspaceDeleteMode promptWorkspaceDeleteMode(
    QWidget* parent,
    std::size_t item_count,
    bool is_folder) {
    QMessageBox box(parent);
    box.setIcon(QMessageBox::Question);
    box.setWindowTitle(is_folder ? QStringLiteral("Delete Workspace Folder")
                                 : QStringLiteral("Delete Workspace Assets"));
    box.setText(is_folder
                    ? QStringLiteral("Choose how to remove this Workspace folder:\n\n"
                                     "• Managed Delete retains the folder in Workspace recovery storage so Ctrl+Z restores it.\n"
                                     "• Move to Recycle Bin sends it to Windows Recycle Bin (not undoable via Ctrl+Z).")
                    : QStringLiteral("Choose how to remove %1 selected Workspace asset(s):\n\n"
                                     "• Managed Delete retains files in Workspace recovery storage so Ctrl+Z restores them.\n"
                                     "• Move to Recycle Bin sends them to Windows Recycle Bin (not undoable via Ctrl+Z).")
                          .arg(item_count));

    QPushButton* btn_managed = box.addButton(QStringLiteral("Managed Delete (Undoable)"), QMessageBox::AcceptRole);
    QPushButton* btn_recycle = box.addButton(QStringLiteral("Move to Recycle Bin"), QMessageBox::DestructiveRole);
    QPushButton* btn_cancel = box.addButton(QStringLiteral("Cancel"), QMessageBox::RejectRole);
    box.setDefaultButton(btn_cancel);

    box.exec();
    if (box.clickedButton() == btn_managed) return WorkspaceDeleteMode::ManagedDelete;
    if (box.clickedButton() == btn_recycle) return WorkspaceDeleteMode::RecycleBin;
    return WorkspaceDeleteMode::Cancel;
}

// ---------------------------------------------------------------------------
// 11. AboutDialog
// ---------------------------------------------------------------------------
QString AboutDialog::officialProductUrl() {
    return QStringLiteral("https://chirsid.itch.io/pixeltrunk");
}

AboutDialog::AboutDialog(
    const ThemeTokens& tokens,
    QWidget* parent,
    UrlOpener url_opener)
    : QDialog(parent),
      url_opener_(std::move(url_opener)) {
    setWindowTitle(QStringLiteral("About PixelTrunk"));
    setWindowIcon(officialAppIcon());
    setMinimumWidth(460);
    setMaximumWidth(560);
    setModal(true);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(20, 18, 20, 18);
    root->setSpacing(12);

    // Header row with official PixelTrunk icon
    auto* hdr = new QHBoxLayout();
    hdr->setSpacing(12);
    auto* icon_lbl = new QLabel(this);
    icon_lbl->setPixmap(officialAppIcon().pixmap(QSize(44, 44)));
    icon_lbl->setFixedSize(44, 44);
    hdr->addWidget(icon_lbl, 0, Qt::AlignTop);

    auto* title_col = new QVBoxLayout();
    title_col->setSpacing(2);
    auto* name_lbl = new QLabel(QStringLiteral("PixelTrunk"), this);
    QFont nf = name_lbl->font();
    nf.setPixelSize(18);
    nf.setWeight(QFont::Bold);
    name_lbl->setFont(nf);
    title_col->addWidget(name_lbl);

    auto* sub_lbl = new QLabel(QStringLiteral("Indie Asset Organizer · v" PIXELTRUNK_VERSION), this);
    sub_lbl->setProperty("role", QStringLiteral("secondary"));
    title_col->addWidget(sub_lbl);

    auto* tag_lbl = new QLabel(QStringLiteral("Organize faster. Create more. · Fast. Lightweight. Offline."), this);
    tag_lbl->setProperty("role", QStringLiteral("muted"));
    title_col->addWidget(tag_lbl);

    hdr->addLayout(title_col, 1);
    root->addLayout(hdr);

    // Description Card
    auto* desc_card = new QFrame(this);
    desc_card->setObjectName(QStringLiteral("CardBox"));
    auto* dlay = new QVBoxLayout(desc_card);
    dlay->setContentsMargins(14, 12, 14, 12);
    dlay->setSpacing(8);

    auto* desc_lbl = new QLabel(
        QStringLiteral("PixelTrunk is a lightweight, offline-first asset organizer built for indie game developers. "
                       "Free to download and use, with no subscriptions, accounts or locked features."),
        desc_card);
    desc_lbl->setWordWrap(true);
    dlay->addWidget(desc_lbl);

    auto* visit_lbl = new QLabel(
        QStringLiteral("Visit our official page for updates, feedback and optional donations."),
        desc_card);
    visit_lbl->setProperty("role", QStringLiteral("secondary"));
    visit_lbl->setWordWrap(true);
    dlay->addWidget(visit_lbl);
    root->addWidget(desc_card);

    // Official Links (explicit click only)
    auto* links_grid = new QGridLayout();
    links_grid->setSpacing(8);

    const QUrl target_url(officialProductUrl());
    const QString muted_hex = tokens.icon_secondary.isEmpty() ? QStringLiteral("#94949E") : tokens.icon_secondary;
    const std::array<std::pair<QString, QString>, 4> entries = {{
        {QStringLiteral("Official Website"), QStringLiteral("grid")},
        {QStringLiteral("Updates && Release Notes"), QStringLiteral("bookmark")},
        {QStringLiteral("Feedback && Suggestions"), QStringLiteral("rename")},
        {QStringLiteral("Support PixelTrunk"), QStringLiteral("star")},
    }};

    for (std::size_t i = 0; i < entries.size(); ++i) {
        auto* btn = new QPushButton(entries[i].first, this);
        btn->setIcon(renderIcon(entries[i].second, 14, muted_hex));
        btn->setToolTip(officialProductUrl());
        connect(btn, &QPushButton::clicked, this, [this, target_url]() {
            if (url_opener_) {
                url_opener_(target_url);
            } else {
                QDesktopServices::openUrl(target_url);
            }
        });
        links_grid->addWidget(btn, static_cast<int>(i / 2), static_cast<int>(i % 2));
        link_buttons_.push_back(btn);
    }
    root->addLayout(links_grid);

    auto* footer = new QHBoxLayout();
    footer->addStretch(1);
    auto* btn_close = new QPushButton(QStringLiteral("Close"), this);
    btn_close->setProperty("variant", QStringLiteral("primary"));
    btn_close->setDefault(true);
    connect(btn_close, &QPushButton::clicked, this, &QDialog::accept);
    footer->addWidget(btn_close);
    root->addLayout(footer);
}

}  // namespace iao::ui
