#pragma once

#include "core/export_profiles.hpp"
#include "core/library_ops.hpp"

#include <functional>
#include "ui/theme.hpp"

#include <QDialog>

class QCheckBox;
class QLineEdit;
class QRadioButton;
class QListWidget;
class QTableWidget;
class QLabel;

namespace iao::ui {

// Standard export: a folder or a ZIP pack, optionally converted to PNG, with dependencies and credits.
class ExportDialog : public QDialog {
    Q_OBJECT
public:
    ExportDialog(std::size_t count, const QString& default_dir, const QString& project_name, const ThemeTokens& tokens, QWidget* parent = nullptr);
    ExportOptions options() const;
    bool includeCredits() const;
    // H4: the selection, so "Preview…" can show the destination layout before anything is written.
    void setItems(std::vector<ExportItem> items) { items_ = std::move(items); }
private:
    std::vector<ExportItem> items_;
    QRadioButton* to_folder_ = nullptr;
    QRadioButton* to_zip_ = nullptr;
    QLineEdit* dest_ = nullptr;
    QCheckBox* keep_ = nullptr;
    QCheckBox* png_ = nullptr;
    QCheckBox* deps_ = nullptr;
    QCheckBox* credits_ = nullptr;
    QString project_;
};

// N9: create, edit and run named export profiles. `runner(profile, dry_run)` performs (or previews) a run on
// the assets the dialog was opened for; the dialog shows the report.
class ExportProfilesDialog : public QDialog {
    Q_OBJECT
public:
    using Runner = std::function<ProfileRunReport(const ExportProfile&, bool dry_run)>;
    ExportProfilesDialog(std::vector<ExportProfile> profiles, std::size_t asset_count, Runner runner, QWidget* parent = nullptr);
    std::vector<ExportProfile> profiles() const { return profiles_; }

private:
    void loadProfile(int index);
    void storeProfile();
    void showReport(const ProfileRunReport& rep, bool dry_run);
    std::vector<ExportProfile> profiles_;
    Runner runner_;
    int current_ = -1;
    QListWidget* list_ = nullptr;
    QTableWidget* rules_ = nullptr;
    QLabel* hint_ = nullptr;
    std::function<void(const ExportProfileRule&)> addRuleRow_;  // adds one rule row
};

// Shows an export plan: every file with its place in the destination, dependencies, conversions, renames and
// missing references. Returns true when the user confirms ("Export"), false on "Back".
bool showExportPlan(QWidget* parent, const ExportPlan& plan, const QString& destination, bool confirm_button);

}  // namespace iao::ui
