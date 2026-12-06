#pragma once

#include "core/library_ops.hpp"
#include "ui/theme.hpp"

#include <QDialog>

class QCheckBox;
class QLineEdit;
class QRadioButton;

namespace iao::ui {

// Standard export: a folder or a ZIP pack, optionally converted to PNG, with dependencies and credits.
class ExportDialog : public QDialog {
    Q_OBJECT
public:
    ExportDialog(std::size_t count, const QString& default_dir, const QString& project_name, const ThemeTokens& tokens, QWidget* parent = nullptr);
    ExportOptions options() const;
    bool includeCredits() const;
private:
    QRadioButton* to_folder_ = nullptr;
    QRadioButton* to_zip_ = nullptr;
    QLineEdit* dest_ = nullptr;
    QCheckBox* keep_ = nullptr;
    QCheckBox* png_ = nullptr;
    QCheckBox* deps_ = nullptr;
    QCheckBox* credits_ = nullptr;
    QString project_;
};

}  // namespace iao::ui
