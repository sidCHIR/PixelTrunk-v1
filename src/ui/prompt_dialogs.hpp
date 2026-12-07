#pragma once

#include "ui/theme.hpp"

#include <QDialog>
#include <QStringList>

#include <cstdint>

class QLabel;
class QLineEdit;
class QComboBox;
class QProgressBar;
class QPushButton;

namespace iao::ui {

// The theme in use (the one DialogChrome draws with), for code that has no tokens of its own.
const ThemeTokens& activeTokens();

// A rounded square badge with an icon in it: the visual anchor every PixelTrunk prompt uses at its top-left.
QLabel* makeIconBadge(const QString& icon, const QString& colour, const ThemeTokens& tokens, QWidget* parent, int size = 38);

// ---------------------------------------------------------------------------------------------------------------------
// Progress for long jobs (online backup, downloads, model download). Replaces QProgressDialog, which can't take the
// app's look: a headline, the current file (elided in the middle so the window never grows), a slim bar, "x of y"
// and a percentage *beside* the bar, and Cancel. The window has a fixed width.
//
// Cancel / Esc / the close button don't close it: they emit canceled() once, switch the button to "Cancelling…"
// and leave it to the owner to delete the dialog when the job has actually stopped.
// ---------------------------------------------------------------------------------------------------------------------
class TaskProgressDialog : public QDialog {
    Q_OBJECT
public:
    TaskProgressDialog(const QString& title, const QString& icon, const QString& headline, const ThemeTokens& tokens,
                       QWidget* parent = nullptr);

    void setHeadline(const QString& text);
    // One line under the headline, e.g. "Uploading ss_003.png". Long names are elided in the middle.
    void setStep(const QString& text);
    // Determinate progress in bytes. total == 0 switches to the busy (indeterminate) bar.
    void setBytes(std::uint64_t done, std::uint64_t total);
    // Determinate progress in items: "2 of 5 files" and the percentage.
    void setCount(int done, int total, const QString& noun_plural);
    // Busy bar with a short note in place of "x of y" (e.g. "Packing the manifest and metadata").
    void setBusy(const QString& note);
    bool wasCanceled() const { return canceled_; }

signals:
    void canceled();

public slots:
    void reject() override;

protected:
    void closeEvent(QCloseEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;

private:
    void applyStep();
    QLabel* headline_ = nullptr;
    QLabel* step_ = nullptr;
    QProgressBar* bar_ = nullptr;
    QLabel* meta_ = nullptr;
    QLabel* percent_ = nullptr;
    QPushButton* cancel_ = nullptr;
    QString step_text_;
    bool canceled_ = false;
};

// ---------------------------------------------------------------------------------------------------------------------
// Single-question prompts (names, labels, one choice from a list). Replaces QInputDialog, whose bare "Name:" label and
// system layout look out of place: badge + headline + a sentence of help, a roomy field, and a primary button that
// names the action ("Create", "Rename") and stays disabled while the field is empty.
// ---------------------------------------------------------------------------------------------------------------------
struct PromptSpec {
    QString title;           // window title (also used as the headline when headline is empty)
    QString headline;        // e.g. "Name the new collection"
    QString hint;            // one sentence under the headline (optional)
    QString placeholder;     // example inside the field
    QString initial;         // pre-filled text; its stem is selected (extension kept) when select_stem is set
    QString ok_text = QStringLiteral("OK");
    QString icon = QStringLiteral("rename");
    bool allow_empty = false;
    bool select_stem = false;
    QStringList choices;     // non-empty: show a list to pick from instead of a text field
};

class PromptDialog : public QDialog {
    Q_OBJECT
public:
    PromptDialog(const PromptSpec& spec, const ThemeTokens& tokens, QWidget* parent = nullptr);
    QString value() const;

    // Drop-in for QInputDialog::getText / getItem. *ok (if given) is false when the user cancelled.
    static QString ask(QWidget* parent, const PromptSpec& spec, bool* ok = nullptr);

protected:
    void showEvent(QShowEvent* e) override;

private:
    PromptSpec spec_;
    QLineEdit* edit_ = nullptr;
    QComboBox* combo_ = nullptr;
    QPushButton* ok_ = nullptr;
};

}  // namespace iao::ui
