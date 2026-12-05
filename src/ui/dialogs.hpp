#pragma once

#include "core/filesystem_engine.hpp"
#include "core/preferences_store.hpp"
#include "core/recovery_journal.hpp"
#include "core/types.hpp"
#include "ui/theme.hpp"

#include <QCheckBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QPushButton>
#include <QComboBox>
#include <QSlider>
#include <QSpinBox>
#include <QStringListModel>
#include <QTimer>
#include <QTreeWidget>
#include <QUrl>

#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace iao::ui {

// 1. NoticeDialog (silent themed replacement for QMessageBox::warning)
class NoticeDialog : public QDialog {
    Q_OBJECT

public:
    NoticeDialog(
        const QString& title,
        const QString& message,
        const ThemeTokens& tokens,
        QWidget* parent = nullptr);

    static void showNotice(
        QWidget* parent,
        const QString& title,
        const QString& message,
        const ThemeTokens& tokens);
};

// 2. ConfirmationDialog (default Cancel focus for destructive/boundary confirmations)
class ConfirmationDialog : public QDialog {
    Q_OBJECT

public:
    ConfirmationDialog(
        const ConfirmationRequest& req,
        const QString& confirm_label,
        bool destructive,
        const ThemeTokens& tokens,
        QWidget* parent = nullptr);

    static bool ask(
        QWidget* parent,
        const ConfirmationRequest& req,
        const QString& confirm_label,
        bool destructive,
        const ThemeTokens& tokens);
};

// 3. RenameFilenameDialog (stem selection + automatic extension preservation)
class RenameFilenameDialog : public QDialog {
    Q_OBJECT

public:
    RenameFilenameDialog(
        const std::wstring& current_filename,
        ScopeKind scope,
        const ThemeTokens& tokens,
        QWidget* parent = nullptr);

    std::wstring finalFilename() const;

protected:
    void showEvent(QShowEvent* event) override;

private:
    void validateInput();

    std::wstring original_name_;
    std::wstring original_ext_;
    ScopeKind scope_;
    QLineEdit* edit_ = nullptr;
    QLabel* error_lbl_ = nullptr;
    QPushButton* btn_rename_ = nullptr;
};

// 4. BatchRenameDialog (virtualized QListView + cached sibling map for < 5ms 1,000-item live preview)
class BatchRenameDialog : public QDialog {
    Q_OBJECT

public:
    BatchRenameDialog(
        std::vector<std::wstring> source_paths,
        ProjectRootsContext roots_ctx,
        const ThemeTokens& tokens,
        QWidget* parent = nullptr,
        std::vector<RenameTokenValues> file_info = {});

    const std::vector<std::pair<std::wstring, std::wstring>>& validatedPlan() const noexcept {
        return current_preview_.plan;
    }

private:
    void recomputePreview();

    std::vector<std::wstring> source_paths_;
    ProjectRootsContext roots_ctx_;
    std::unordered_map<std::wstring, std::unordered_map<std::wstring, std::wstring>> cached_siblings_;
    BatchRenamePreviewResult current_preview_;

    std::vector<RenameTokenValues> file_info_;
    QLineEdit* prefix_edit_ = nullptr;
    QLineEdit* find_edit_ = nullptr;
    QLineEdit* replace_edit_ = nullptr;
    QComboBox* case_combo_ = nullptr;
    QSpinBox* start_spin_ = nullptr;
    QComboBox* template_combo_ = nullptr;
    QLabel* ext_warning_lbl_ = nullptr;
    QStringListModel* preview_model_ = nullptr;
    QListView* preview_view_ = nullptr;
    QLabel* status_lbl_ = nullptr;
    QPushButton* btn_apply_ = nullptr;
    QTimer debounce_timer_;
};

// 5. HiddenItemsDialog (Source non-destructive hidden items manager)
class HiddenItemsDialog : public QDialog {
    Q_OBJECT

public:
    HiddenItemsDialog(
        const std::vector<HiddenItemRecord>& items,
        const ThemeTokens& tokens,
        QWidget* parent = nullptr);

    const std::vector<std::wstring>& pathsToRestore() const noexcept { return restore_paths_; }

private:
    std::vector<HiddenItemRecord> items_;
    std::vector<std::wstring> restore_paths_;
    QListWidget* list_ = nullptr;
};

// 6. AppearanceDialog (live-applying theme, accent, display & accurate Native About card — fixes Bug B10!)
class AppearanceDialog : public QDialog {
    Q_OBJECT

public:
    AppearanceDialog(
        const UserPreferences& initial_prefs,
        std::function<void(const UserPreferences&)> on_live_change,
        QWidget* parent = nullptr);

    const UserPreferences& preferences() const noexcept { return prefs_; }

private:
    void syncControlsFromPrefs();
    void notifyLiveChange();

    UserPreferences prefs_;
    std::function<void(const UserPreferences&)> on_live_change_;
    bool updating_ = false;

    std::vector<std::pair<std::string, QPushButton*>> theme_buttons_;
    std::vector<std::pair<std::string, QPushButton*>> accent_buttons_;
    QSlider* thumb_slider_ = nullptr;
    QLabel* thumb_val_lbl_ = nullptr;
    QCheckBox* chk_badges_ = nullptr;
    QCheckBox* chk_dims_ = nullptr;
    QCheckBox* chk_grid_alpha_ = nullptr;
    QCheckBox* chk_insp_alpha_ = nullptr;
    std::vector<std::pair<std::string, QPushButton*>> path_buttons_;
    QCheckBox* chk_file_size_ = nullptr;
    QCheckBox* chk_file_dates_ = nullptr;
    QCheckBox* chk_file_hash_ = nullptr;
    QCheckBox* chk_reduced_motion_ = nullptr;
};

// 7. NewProjectDialog
struct NewProjectInput {
    std::string name;
    std::wstring workspace_dir;
    std::vector<std::wstring> source_dirs;
};

class NewProjectDialog : public QDialog {
    Q_OBJECT

public:
    explicit NewProjectDialog(const ThemeTokens& tokens, QWidget* parent = nullptr);

    NewProjectInput resultInput() const;

private:
    void validateForm();

    QLineEdit* name_edit_ = nullptr;
    QLineEdit* ws_edit_ = nullptr;
    QLineEdit* src_edit_ = nullptr;
    QLabel* error_lbl_ = nullptr;
    QPushButton* btn_create_ = nullptr;
};

// 8. RecoveryReviewDialog (Batch summary + Copy-Only Missing Originals Recovery + Mark Reviewed)
class RecoveryReviewDialog : public QDialog {
    Q_OBJECT

public:
    RecoveryReviewDialog(
        DurableRecoveryJournal& journal,
        const std::vector<JournalBatchRecord>& blocking_batches,
        const ThemeTokens& tokens,
        QWidget* parent = nullptr);

    bool unblocked() const noexcept { return unblocked_; }

private:
    DurableRecoveryJournal& journal_;
    std::vector<JournalBatchRecord> batches_;
    bool unblocked_ = false;
    QLabel* status_lbl_ = nullptr;
};

// 9. DuplicateReviewDialog (SHA-256 Workspace Duplicate Inspector with Keeper Protection)
class DuplicateReviewDialog : public QDialog {
    Q_OBJECT

public:
    DuplicateReviewDialog(
        const DuplicateScanResult& scan,
        const ThemeTokens& tokens,
        QWidget* parent = nullptr);

    std::vector<std::wstring> selectedPathsToRecycle() const;

private:
    void selectSuggested();

    DuplicateScanResult scan_;
    QTreeWidget* tree_ = nullptr;
};

// 10. Focused Modal Choice Prompts (Single prompt, default Cancel — fixes Bug B6!)
enum class WorkspaceDeleteMode : std::uint8_t {
    Cancel = 0,
    ManagedDelete = 1,
    RecycleBin = 2,
};

CollisionChoice promptCollisionChoice(
    QWidget* parent,
    const std::wstring& dest_dir,
    const std::vector<std::pair<std::wstring, std::wstring>>& collisions);

WorkspaceDeleteMode promptWorkspaceDeleteMode(
    QWidget* parent,
    std::size_t item_count,
    bool is_folder);

// 11. AboutDialog (PixelTrunk branding & explicit-click external links)
class AboutDialog : public QDialog {
    Q_OBJECT

public:
    using UrlOpener = std::function<void(const QUrl&)>;

    explicit AboutDialog(
        const ThemeTokens& tokens,
        QWidget* parent = nullptr,
        UrlOpener url_opener = {});

    static QString officialProductUrl();
    const std::vector<QPushButton*>& linkButtons() const noexcept { return link_buttons_; }

private:
    UrlOpener url_opener_;
    std::vector<QPushButton*> link_buttons_;
};

}  // namespace iao::ui
