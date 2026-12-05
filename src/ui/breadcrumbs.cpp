#include "ui/breadcrumbs.hpp"
#include "ui/icons.hpp"

#include <QStyle>

namespace iao::ui {

BreadcrumbBar::BreadcrumbBar(QWidget* parent)
    : QFrame(parent) {
    setObjectName(QStringLiteral("BreadcrumbBar"));

    auto* root = new QHBoxLayout(this);
    root->setContentsMargins(12, 7, 12, 7);
    root->setSpacing(6);

    scope_pill_ = new QFrame(this);
    scope_pill_->setObjectName(QStringLiteral("ScopePill"));
    scope_pill_->setProperty("scope", QStringLiteral("workspace"));
    auto* pill_lay = new QHBoxLayout(scope_pill_);
    pill_lay->setContentsMargins(8, 3, 9, 3);
    pill_lay->setSpacing(5);
    scope_icon_ = new QLabel(scope_pill_);
    scope_text_ = new QLabel(QStringLiteral("Workspace"), scope_pill_);
    scope_text_->setProperty("scopeText", QStringLiteral("workspace"));
    pill_lay->addWidget(scope_icon_);
    pill_lay->addWidget(scope_text_);
    root->addWidget(scope_pill_, 0);

    trail_container_ = new QWidget(this);
    trail_container_->setMinimumWidth(0);
    trail_container_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    trail_layout_ = new QHBoxLayout(trail_container_);
    trail_layout_->setContentsMargins(2, 0, 2, 0);
    trail_layout_->setSpacing(2);
    root->addWidget(trail_container_, 1);

    virtual_chip_ = new QPushButton(this);
    virtual_chip_->setProperty("variant", QStringLiteral("chip"));
    virtual_chip_->setVisible(false);
    connect(virtual_chip_, &QPushButton::clicked, this, &BreadcrumbBar::clearVirtualViewRequested);
    root->addWidget(virtual_chip_, 0);

    auto* switch_box = new QFrame(this);
    switch_box->setObjectName(QStringLiteral("ModeSwitchContainer"));
    auto* sw_lay = new QHBoxLayout(switch_box);
    sw_lay->setContentsMargins(3, 3, 3, 3);
    sw_lay->setSpacing(3);

    btn_current_folder_ = new QPushButton(QStringLiteral("This folder"), switch_box);
    btn_current_folder_->setProperty("variant", QStringLiteral("segment"));
    btn_current_folder_->setCheckable(true);
    btn_current_folder_->setChecked(true);

    btn_all_assets_ = new QPushButton(QStringLiteral("All assets"), switch_box);
    btn_all_assets_->setProperty("variant", QStringLiteral("segment"));
    btn_all_assets_->setCheckable(true);

    connect(btn_current_folder_, &QPushButton::clicked, this, [this]() {
        if (updating_) return;
        btn_current_folder_->setChecked(true);
        btn_all_assets_->setChecked(false);
        emit allAssetsToggled(false);
    });
    connect(btn_all_assets_, &QPushButton::clicked, this, [this]() {
        if (updating_) return;
        btn_all_assets_->setChecked(true);
        btn_current_folder_->setChecked(false);
        emit allAssetsToggled(true);
    });

    // Never clip the labels (v1 bug): reserve the full text width plus padding.
    for (QPushButton* b : {btn_current_folder_, btn_all_assets_}) {
        b->setMinimumWidth(b->fontMetrics().horizontalAdvance(b->text()) + 30);
        b->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    }
    sw_lay->addWidget(btn_current_folder_);
    sw_lay->addWidget(btn_all_assets_);
    root->addWidget(switch_box, 0);
}

void BreadcrumbBar::setThemeTokens(const ThemeTokens& tokens) {
    tokens_ = tokens;
}

void BreadcrumbBar::updateState(
    const IndexSnapshot* snapshot,
    bool all_assets_mode,
    FolderId current_folder_id,
    const VirtualViewState& virtual_view) {
    updating_ = true;

    const bool show_all = all_assets_mode || (virtual_view.kind != VirtualViewKind::None);
    btn_all_assets_->setChecked(show_all);
    btn_current_folder_->setChecked(!show_all);

    const FolderEntry* cur = snapshot ? snapshot->findFolder(current_folder_id) : nullptr;
    QString scope_prop = QStringLiteral("workspace");
    QString icon_name = QStringLiteral("workspace");
    QString pill_title = QStringLiteral("Workspace");
    QString fg_hex = tokens_.workspace_fg.isEmpty() ? QStringLiteral("#5CE3CE") : tokens_.workspace_fg;

    if (show_all) {
        scope_prop = QStringLiteral("workspace");
        icon_name = QStringLiteral("grid");
        pill_title = QStringLiteral("Project Library");
    } else if (cur && cur->scope == ScopeKind::Source) {
        scope_prop = QStringLiteral("source");
        icon_name = QStringLiteral("shield");
        pill_title = QStringLiteral("Source (Protected)");
        fg_hex = tokens_.source_fg.isEmpty() ? QStringLiteral("#F4C16B") : tokens_.source_fg;
    }

    scope_pill_->setProperty("scope", scope_prop);
    scope_text_->setProperty("scopeText", scope_prop);
    scope_text_->setText(pill_title);
    scope_icon_->setPixmap(renderIconPixmap(icon_name, 13, fg_hex));
    scope_pill_->style()->unpolish(scope_pill_);
    scope_pill_->style()->polish(scope_pill_);
    scope_text_->style()->unpolish(scope_text_);
    scope_text_->style()->polish(scope_text_);

    while (QLayoutItem* it = trail_layout_->takeAt(0)) {
        if (QWidget* w = it->widget()) w->deleteLater();
        delete it;
    }

    if (show_all || !snapshot || !cur) {
        auto* lbl = new QLabel(
            snapshot ? QStringLiteral("All Sources & Workspace Folders") : QStringLiteral("No Project Loaded"),
            trail_container_);
        lbl->setProperty("role", QStringLiteral("secondary"));
        trail_layout_->addWidget(lbl);
    } else {
        const auto chain = snapshot->breadcrumbChain(current_folder_id);
        for (std::size_t i = 0; i < chain.size(); ++i) {
            const FolderEntry* f = snapshot->findFolder(chain[i]);
            if (!f) continue;
            if (i > 0) {
                auto* sep = new QLabel(QStringLiteral("›"), trail_container_);
                sep->setProperty("role", QStringLiteral("muted"));
                trail_layout_->addWidget(sep);
            }
            auto* crumb = new QPushButton(QString::fromStdWString(f->name), trail_container_);
            crumb->setProperty("variant", QStringLiteral("crumb"));
            const bool is_last = (i + 1 == chain.size());
            crumb->setProperty("current", is_last ? QStringLiteral("true") : QStringLiteral("false"));
            crumb->setToolTip(QString::fromStdWString(f->path));
            const FolderId fid = f->id;
            connect(crumb, &QPushButton::clicked, this, [this, fid]() { emit folderClicked(fid); });
            trail_layout_->addWidget(crumb);
        }
    }

    if (virtual_view.kind != VirtualViewKind::None) {
        virtual_chip_->setText(QString::fromStdString(virtual_view.label) + QStringLiteral("  ×"));
        virtual_chip_->setVisible(true);
    } else {
        virtual_chip_->setVisible(false);
    }

    updating_ = false;
}

}  // namespace iao::ui
