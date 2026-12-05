#pragma once

#include "core/release_tools.hpp"
#include "ui/theme.hpp"

#include <QDialog>
#include <QImage>

#include <functional>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QSpinBox;
class QTableWidget;

namespace iao::ui {

// H7 — local revisions of one asset, visual diff against the current file, restore as a new file.
class VersionHistoryDialog : public QDialog {
    Q_OBJECT
public:
    VersionHistoryDialog(std::wstring asset_path, VersionStore& store, const ThemeTokens& tokens, QWidget* parent = nullptr);
    std::wstring restoredPath() const { return restored_; }
private:
    void reload();
    void showDiff();
    std::wstring asset_;
    VersionStore& store_;
    std::vector<AssetVersion> versions_;
    QListWidget* list_ = nullptr;
    QLabel* before_ = nullptr;
    QLabel* after_ = nullptr;
    QLabel* diff_ = nullptr;
    QLabel* info_ = nullptr;
    QSpinBox* zoom_ = nullptr;
    std::wstring restored_;
};

// H6 — recipes (scale, trim, outline, palette swap) that regenerate when the source changes.
class VariantDialog : public QDialog {
    Q_OBJECT
public:
    VariantDialog(std::wstring source, VariantStore& store, const ThemeTokens& tokens, QWidget* parent = nullptr);
    std::wstring builtPath() const { return built_; }
private:
    VariantRecipe recipe() const;
    void preview();
    std::wstring source_;
    VariantStore& store_;
    QImage src_;
    QSpinBox* scale_ = nullptr;
    QCheckBox* trim_ = nullptr;
    QSpinBox* outline_ = nullptr;
    QColor outline_color_ = QColor(0, 0, 0);
    QListWidget* swaps_ = nullptr;
    std::vector<std::pair<QColor, QColor>> swap_pairs_;
    QLineEdit* suffix_ = nullptr;
    QLabel* view_ = nullptr;
    std::wstring built_;
};

// H13 — onion skin + ground line, frames whose feet jump are flagged.
class AlignmentDialog : public QDialog {
    Q_OBJECT
public:
    AlignmentDialog(const QImage& sheet, QSize frame_guess, const ThemeTokens& tokens, QWidget* parent = nullptr);
private:
    void analyse();
    void showFrame(int i);
    QImage sheet_;
    std::vector<QImage> frames_;
    AlignmentReport report_;
    QSpinBox* fw_ = nullptr;
    QSpinBox* fh_ = nullptr;
    QSpinBox* tol_ = nullptr;
    QSpinBox* zoom_ = nullptr;
    QTableWidget* table_ = nullptr;
    QLabel* view_ = nullptr;
    QLabel* summary_ = nullptr;
    int current_ = 0;
};

// H1 — review a new release of a Source pack against the installed one and your Workspace copies.
class PackUpdateDialog : public QDialog {
    Q_OBJECT
public:
    PackUpdateDialog(std::vector<PackUpdateItem> items, const ThemeTokens& tokens, QWidget* parent = nullptr);
    bool applySafe() const noexcept { return apply_safe_; }
    bool switchPack() const noexcept { return switch_pack_; }
    const std::vector<PackUpdateItem>& items() const noexcept { return items_; }
private:
    std::vector<PackUpdateItem> items_;
    QCheckBox* switch_ = nullptr;
    bool apply_safe_ = false;
    bool switch_pack_ = false;
};

// Generic table report (H3 usage, H8 verification, H9 audit) with Markdown export.
class ReportDialog : public QDialog {
    Q_OBJECT
public:
    ReportDialog(const QString& title, const QString& summary, const QStringList& headers, const std::vector<QStringList>& rows,
                 const ThemeTokens& tokens, QWidget* parent = nullptr);
signals:
    void rowActivated(int row);
};

// H12 — the reviewer's side: stars and comments on a package, saved as a small feedback file.
class ReviewDialog : public QDialog {
    Q_OBJECT
public:
    ReviewDialog(ReviewPackage package, const ThemeTokens& tokens, QWidget* parent = nullptr);
private:
    void showItem(int i);
    ReviewPackage pkg_;
    QListWidget* list_ = nullptr;
    QLabel* view_ = nullptr;
    QCheckBox* fav_ = nullptr;
    QLineEdit* comment_ = nullptr;
    QLineEdit* reviewer_ = nullptr;
    int current_ = -1;
};

}  // namespace iao::ui
