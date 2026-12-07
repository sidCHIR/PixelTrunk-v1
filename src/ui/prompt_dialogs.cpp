#include "ui/prompt_dialogs.hpp"

#include "core/types.hpp"
#include "ui/dialog_chrome.hpp"
#include "ui/icons.hpp"

#include <QCloseEvent>
#include <QComboBox>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QShowEvent>
#include <QVBoxLayout>

#include <algorithm>

namespace iao::ui {

namespace {
constexpr int kProgressWidth = 480;  // content width is fixed: long file names elide instead of widening the window

QLabel* headlineLabel(const QString& text, QWidget* parent) {
    auto* l = new QLabel(text, parent);
    l->setObjectName(QStringLiteral("PromptHeadline"));
    l->setWordWrap(true);
    return l;
}

}  // namespace

const ThemeTokens& activeTokens() {
    if (const ThemeTokens* t = DialogChrome::tokens()) return *t;
    static const ThemeTokens t = buildThemeTokens("black", "cobalt");
    return t;
}

QLabel* makeIconBadge(const QString& icon, const QString& colour, const ThemeTokens& tokens, QWidget* parent, int size) {
    auto* badge = new QLabel(parent);
    badge->setFixedSize(size, size);
    badge->setAlignment(Qt::AlignCenter);
    QColor bg(colour);
    bg.setAlpha(tokens.mode == "light" ? 30 : 38);
    QColor edge(colour);
    edge.setAlpha(110);
    badge->setStyleSheet(QStringLiteral("background-color: %1; border: 1px solid %2; border-radius: %3px;")
                             .arg(bg.name(QColor::HexArgb), edge.name(QColor::HexArgb))
                             .arg(size / 3 + 1));
    badge->setPixmap(renderIconPixmap(icon, size / 2, colour));
    return badge;
}

// ---------------------------------------------------------------------------------------------------------------------
// TaskProgressDialog
// ---------------------------------------------------------------------------------------------------------------------
TaskProgressDialog::TaskProgressDialog(const QString& title, const QString& icon, const QString& headline, const ThemeTokens& tokens,
                                       QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(title);
    setProperty("chromeTitle", false);  // the headline says it
    setWindowModality(Qt::WindowModal);
    setFixedWidth(kProgressWidth);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(22, 20, 22, 18);
    root->setSpacing(0);

    auto* top = new QHBoxLayout();
    top->setSpacing(14);
    top->addWidget(makeIconBadge(icon, tokens.accent, tokens, this), 0, Qt::AlignTop);
    auto* col = new QVBoxLayout();
    col->setSpacing(4);
    headline_ = headlineLabel(headline, this);
    step_ = new QLabel(this);
    step_->setProperty("role", QStringLiteral("secondary"));
    step_->setTextFormat(Qt::PlainText);
    step_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);  // never asks for more width
    col->addWidget(headline_);
    col->addWidget(step_);
    top->addLayout(col, 1);
    root->addLayout(top);
    root->addSpacing(18);

    bar_ = new QProgressBar(this);
    bar_->setProperty("slim", true);
    bar_->setTextVisible(false);
    bar_->setRange(0, 0);
    bar_->setAccessibleName(QStringLiteral("Progress"));
    root->addWidget(bar_);
    root->addSpacing(8);

    auto* meta_row = new QHBoxLayout();
    meta_row->setSpacing(10);
    meta_ = new QLabel(this);
    meta_->setProperty("role", QStringLiteral("muted"));
    meta_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    percent_ = new QLabel(this);
    percent_->setObjectName(QStringLiteral("ProgressPercent"));
    percent_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    meta_row->addWidget(meta_, 1);
    meta_row->addWidget(percent_);
    root->addLayout(meta_row);
    root->addSpacing(18);

    auto* btns = new QHBoxLayout();
    btns->addStretch(1);
    cancel_ = new QPushButton(QStringLiteral("Cancel"), this);
    cancel_->setMinimumWidth(96);
    connect(cancel_, &QPushButton::clicked, this, &TaskProgressDialog::reject);
    btns->addWidget(cancel_);
    root->addLayout(btns);
    setBusy(QString());
}

void TaskProgressDialog::setHeadline(const QString& text) { headline_->setText(text); }

void TaskProgressDialog::setStep(const QString& text) {
    step_text_ = text;
    applyStep();
}

void TaskProgressDialog::applyStep() {
    const int w = std::max(80, step_->width());
    step_->setText(step_->fontMetrics().elidedText(step_text_, Qt::ElideMiddle, w));
    step_->setToolTip(step_->text() == step_text_ ? QString() : step_text_);
    step_->setVisible(!step_text_.isEmpty());
}

void TaskProgressDialog::resizeEvent(QResizeEvent* e) {
    QDialog::resizeEvent(e);
    applyStep();
}

void TaskProgressDialog::setBytes(std::uint64_t done, std::uint64_t total) {
    if (total == 0) {
        setBusy(QString());
        return;
    }
    done = std::min(done, total);
    const int permille = static_cast<int>(done * 1000 / total);
    if (bar_->maximum() != 1000) bar_->setRange(0, 1000);
    bar_->setValue(permille);
    meta_->setText(QStringLiteral("%1 of %2").arg(QString::fromStdString(formatByteSize(done)), QString::fromStdString(formatByteSize(total))));
    percent_->setText(QStringLiteral("%1%").arg(permille / 10));
}

void TaskProgressDialog::setCount(int done, int total, const QString& noun_plural) {
    if (total <= 0) {
        setBusy(QString());
        return;
    }
    done = std::clamp(done, 0, total);
    if (bar_->maximum() != 1000) bar_->setRange(0, 1000);
    bar_->setValue(done * 1000 / total);
    meta_->setText(QStringLiteral("%1 of %2 %3").arg(done).arg(total).arg(noun_plural));
    percent_->setText(QStringLiteral("%1%").arg(done * 100 / total));
}

void TaskProgressDialog::setBusy(const QString& note) {
    bar_->setRange(0, 0);
    meta_->setText(note);
    percent_->clear();
}

void TaskProgressDialog::reject() {
    if (canceled_) return;
    canceled_ = true;
    cancel_->setEnabled(false);
    cancel_->setText(QStringLiteral("Cancelling…"));
    setStep(QStringLiteral("Stopping safely — anything already finished is kept."));
    emit canceled();
}

void TaskProgressDialog::closeEvent(QCloseEvent* e) {
    e->ignore();
    reject();
}

// ---------------------------------------------------------------------------------------------------------------------
// PromptDialog
// ---------------------------------------------------------------------------------------------------------------------
PromptDialog::PromptDialog(const PromptSpec& spec, const ThemeTokens& tokens, QWidget* parent) : QDialog(parent), spec_(spec) {
    setWindowTitle(spec.title);
    setProperty("chromeTitle", false);
    setModal(true);
    setFixedWidth(460);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(22, 20, 22, 18);
    root->setSpacing(0);

    auto* top = new QHBoxLayout();
    top->setSpacing(14);
    top->addWidget(makeIconBadge(spec.icon, tokens.accent, tokens, this), 0, Qt::AlignTop);
    auto* col = new QVBoxLayout();
    col->setSpacing(4);
    col->addWidget(headlineLabel(spec.headline.isEmpty() ? spec.title : spec.headline, this));
    if (!spec.hint.isEmpty()) {
        auto* hint = new QLabel(spec.hint, this);
        hint->setProperty("role", QStringLiteral("secondary"));
        hint->setWordWrap(true);
        col->addWidget(hint);
    }
    top->addLayout(col, 1);
    root->addLayout(top);
    root->addSpacing(18);

    if (!spec.choices.isEmpty()) {
        combo_ = new QComboBox(this);
        combo_->addItems(spec.choices);
        combo_->setMinimumHeight(38);
        combo_->setAccessibleName(spec.headline.isEmpty() ? spec.title : spec.headline);
        const int i = spec.choices.indexOf(spec.initial);
        if (i >= 0) combo_->setCurrentIndex(i);
        root->addWidget(combo_);
    } else {
        edit_ = new QLineEdit(spec.initial, this);
        edit_->setPlaceholderText(spec.placeholder);
        edit_->setMinimumHeight(38);
        edit_->setClearButtonEnabled(true);
        edit_->setAccessibleName(spec.headline.isEmpty() ? spec.title : spec.headline);
        root->addWidget(edit_);
    }
    root->addSpacing(18);

    auto* btns = new QHBoxLayout();
    btns->setSpacing(8);
    btns->addStretch(1);
    auto* cancel = new QPushButton(QStringLiteral("Cancel"), this);
    cancel->setMinimumWidth(88);
    ok_ = new QPushButton(spec.ok_text, this);
    ok_->setProperty("variant", QStringLiteral("primary"));
    ok_->setMinimumWidth(96);
    ok_->setDefault(true);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(ok_, &QPushButton::clicked, this, &QDialog::accept);
    btns->addWidget(cancel);
    btns->addWidget(ok_);
    root->addLayout(btns);

    if (edit_ && !spec.allow_empty) {
        auto sync = [this]() { ok_->setEnabled(!edit_->text().trimmed().isEmpty()); };
        connect(edit_, &QLineEdit::textChanged, this, sync);
        sync();
    }
}

QString PromptDialog::value() const { return combo_ ? combo_->currentText() : edit_->text(); }

void PromptDialog::showEvent(QShowEvent* e) {
    QDialog::showEvent(e);
    if (!edit_) {
        combo_->setFocus();
        return;
    }
    edit_->setFocus();
    const QString t = edit_->text();
    if (spec_.select_stem) {
        const QString suffix = QFileInfo(t).completeSuffix();
        edit_->setSelection(0, suffix.isEmpty() ? t.size() : t.size() - suffix.size() - 1);
    } else {
        edit_->selectAll();
    }
}

QString PromptDialog::ask(QWidget* parent, const PromptSpec& spec, bool* ok) {
    PromptDialog d(spec, activeTokens(), parent);
    const bool accepted = d.exec() == QDialog::Accepted;
    if (ok) *ok = accepted;
    return accepted ? d.value() : QString();
}

}  // namespace iao::ui
