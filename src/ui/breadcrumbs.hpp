#pragma once

#include "core/asset_index.hpp"
#include "ui/presentation_models.hpp"
#include "ui/theme.hpp"

#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>

namespace iao::ui {

class BreadcrumbBar : public QFrame {
    Q_OBJECT

public:
    explicit BreadcrumbBar(QWidget* parent = nullptr);

    void setThemeTokens(const ThemeTokens& tokens);
    void updateState(
        const IndexSnapshot* snapshot,
        bool all_assets_mode,
        FolderId current_folder_id,
        const VirtualViewState& virtual_view);

    void setStats(int shown, int sprites, int models, const QString& size_text);

signals:
    void folderClicked(iao::FolderId folder_id);
    void allAssetsToggled(bool all_assets);
    void clearVirtualViewRequested();

private:
    ThemeTokens tokens_;
    QFrame* scope_pill_ = nullptr;
    QLabel* scope_icon_ = nullptr;
    QLabel* scope_text_ = nullptr;
    QWidget* trail_container_ = nullptr;
    QHBoxLayout* trail_layout_ = nullptr;
    QPushButton* virtual_chip_ = nullptr;
    QPushButton* btn_current_folder_ = nullptr;
    QPushButton* btn_all_assets_ = nullptr;
    bool updating_ = false;
    void renderTitle();
    QLabel* title_ = nullptr;
    QFrame* stats_ = nullptr;
    void fitStats();

protected:
    void resizeEvent(QResizeEvent* e) override;

private:
    QLabel* stat_label_[3] = {};
    QLabel* stat_value_[3] = {};
    QString title_text_;
    int shown_ = 0;
};

}  // namespace iao::ui
