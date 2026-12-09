#include "ui/filter_bar.hpp"
#include "ui/icons.hpp"

#include <QEasingCurve>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QResizeEvent>
#include <QStyle>
#include <QVBoxLayout>

namespace iao::ui {

namespace {

void setComboByData(QComboBox* cb, const QString& data_val) {
    const int idx = cb->findData(data_val);
    cb->setCurrentIndex(idx >= 0 ? idx : 0);
}

}  // namespace

FilterBar::FilterBar(QWidget* parent)
    : QWidget(parent) {
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    primary_row_ = new QFrame(this);
    primary_row_->setObjectName(QStringLiteral("FilterBar"));
    auto* row = new QHBoxLayout(primary_row_);
    row->setContentsMargins(32, 4, 32, 10);
    row->setSpacing(6);

    // The text box lives in the floating command bar now; this hidden field keeps the filtering logic in one place.
    search_input_ = new QLineEdit(primary_row_);
    search_input_->setVisible(false);

    // Type chips (design): one click to show only sprites, models, sounds or fonts.
    const std::pair<const char*, const char*> chips[] = {{"All", "ALL"}, {"Sprites", "KIND_IMAGE"}, {"3D models", "KIND_MODEL"},
                                                         {"Audio", "KIND_AUDIO"}, {"Fonts", "KIND_FONT"}};
    for (const auto& [label, key] : chips) {
        auto* b = new QPushButton(QString::fromUtf8(label), primary_row_);
        b->setProperty("variant", QStringLiteral("typechip"));
        b->setCheckable(true);
        b->setCursor(Qt::PointingHandCursor);
        const QString k = QString::fromLatin1(key);
        b->setProperty("kindKey", k);
        connect(b, &QPushButton::clicked, this, [this, k]() {
            const int idx = format_combo_->findData(k);
            if (idx >= 0) format_combo_->setCurrentIndex(idx);
            syncUiDecorations();
        });
        type_chips_.push_back(b);
        row->addWidget(b);
    }
    type_btn_ = new QPushButton(QStringLiteral("All types"), primary_row_);
    type_btn_->setProperty("variant", QStringLiteral("typechip"));
    type_btn_->setCursor(Qt::PointingHandCursor);
    type_btn_->setToolTip(QStringLiteral("Show only one kind of asset"));
    {
        auto* menu = new QMenu(type_btn_);
        for (QPushButton* chip : type_chips_) {
            QAction* act = menu->addAction(chip->text() == QStringLiteral("All") ? QStringLiteral("All types") : chip->text());
            connect(act, &QAction::triggered, chip, &QPushButton::click);
        }
        type_btn_->setMenu(menu);
    }
    type_btn_->setStyleSheet(QStringLiteral("QPushButton::menu-indicator { image: none; width: 0px; }"));
    type_btn_->hide();
    row->addWidget(type_btn_);
    row->addStretch(1);

    format_combo_ = new QComboBox(primary_row_);
    format_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    format_combo_->setMinimumContentsLength(6);
    format_combo_->addItem(QStringLiteral("All types"), QStringLiteral("ALL"));
    format_combo_->addItem(QStringLiteral("Images (2D)"), QStringLiteral("KIND_IMAGE"));
    format_combo_->addItem(QStringLiteral("3D models"), QStringLiteral("KIND_MODEL"));
    format_combo_->addItem(QStringLiteral("Audio"), QStringLiteral("KIND_AUDIO"));
    format_combo_->addItem(QStringLiteral("Fonts"), QStringLiteral("KIND_FONT"));
    format_combo_->insertSeparator(format_combo_->count());
    format_combo_->addItem(QStringLiteral("PNG"), QStringLiteral("PNG"));
    format_combo_->addItem(QStringLiteral("JPG"), QStringLiteral("JPG"));
    format_combo_->addItem(QStringLiteral("WEBP"), QStringLiteral("WEBP"));
    format_combo_->addItem(QStringLiteral("BMP"), QStringLiteral("BMP"));
    format_combo_->addItem(QStringLiteral("GIF"), QStringLiteral("GIF"));
    format_combo_->addItem(QStringLiteral("TGA"), QStringLiteral("TGA"));
    format_combo_->addItem(QStringLiteral("GLB / glTF"), QStringLiteral("GLB"));
    format_combo_->addItem(QStringLiteral("FBX"), QStringLiteral("FBX"));
    format_combo_->addItem(QStringLiteral("OBJ"), QStringLiteral("OBJ"));
    format_combo_->addItem(QStringLiteral("Blender (.blend)"), QStringLiteral("BLEND"));
    sort_combo_ = new QComboBox(primary_row_);
    sort_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    sort_combo_->setMinimumContentsLength(8);
    sort_combo_->addItem(QStringLiteral("Name (A–Z)"), QStringLiteral("name_asc"));
    sort_combo_->addItem(QStringLiteral("Name (Z–A)"), QStringLiteral("name_desc"));
    sort_combo_->addItem(QStringLiteral("Size (Largest)"), QStringLiteral("size_desc"));
    sort_combo_->addItem(QStringLiteral("Size (Smallest)"), QStringLiteral("size_asc"));
    sort_combo_->addItem(QStringLiteral("Dimensions (Largest)"), QStringLiteral("dim_desc"));
    sort_combo_->addItem(QStringLiteral("Format"), QStringLiteral("fmt_asc"));
    row->addWidget(sort_combo_);

    sort_combo_->setToolTip(QStringLiteral("Sort order"));
    fav_btn_ = new QPushButton(QStringLiteral("Starred"), primary_row_);
    fav_btn_->setProperty("variant", QStringLiteral("toggle"));
    fav_btn_->setCheckable(true);
    row->addWidget(fav_btn_);

    adv_btn_ = new QPushButton(QStringLiteral("Filters"), primary_row_);
    adv_btn_->setProperty("variant", QStringLiteral("toggle"));
    adv_btn_->setCheckable(true);
    row->addWidget(adv_btn_);

    save_search_btn_ = new QPushButton(primary_row_);
    save_search_btn_->setProperty("variant", QStringLiteral("ghost"));
    save_search_btn_->setToolTip(QStringLiteral("Save this search and filters to the sidebar"));
    save_search_btn_->setFixedSize(32, 32);
    row->addWidget(save_search_btn_);

    clear_btn_ = new QPushButton(QStringLiteral("Clear"), primary_row_);
    clear_btn_->setProperty("variant", QStringLiteral("ghost"));
    clear_btn_->setVisible(false);
    row->addWidget(clear_btn_);

    outer->addWidget(primary_row_);

    // Advanced Filter Drawer
    adv_drawer_ = new QFrame(this);
    adv_drawer_->setObjectName(QStringLiteral("AdvancedFilterDrawer"));
    adv_drawer_->setVisible(false);
    auto* dlay = new QHBoxLayout(adv_drawer_);
    dlay->setContentsMargins(12, 7, 12, 7);
    dlay->setSpacing(10);

    auto addLabeledCombo = [&](const QString& label_text, QComboBox*& out_combo) {
        auto* lbl = new QLabel(label_text, adv_drawer_);
        lbl->setProperty("role", QStringLiteral("muted"));
        dlay->addWidget(lbl);
        out_combo = new QComboBox(adv_drawer_);
        dlay->addWidget(out_combo);
    };

    {
        auto* lbl = new QLabel(QStringLiteral("Format:"), adv_drawer_);
        lbl->setProperty("role", QStringLiteral("muted"));
        dlay->addWidget(lbl);
        format_combo_->setParent(adv_drawer_);
        dlay->addWidget(format_combo_);
    }
    addLabeledCombo(QStringLiteral("Dimensions:"), dim_combo_);
    dim_combo_->addItem(QStringLiteral("Any Size"), QStringLiteral("ANY"));
    dim_combo_->addItem(QStringLiteral("Small (≤ 128px)"), QStringLiteral("SMALL"));
    dim_combo_->addItem(QStringLiteral("Medium (129–512px)"), QStringLiteral("MEDIUM"));
    dim_combo_->addItem(QStringLiteral("Large (513–1024px)"), QStringLiteral("LARGE"));
    dim_combo_->addItem(QStringLiteral("HD (> 1024px)"), QStringLiteral("HD"));

    addLabeledCombo(QStringLiteral("Transparency:"), alpha_combo_);
    alpha_combo_->addItem(QStringLiteral("Any"), QStringLiteral("ANY"));
    alpha_combo_->addItem(QStringLiteral("Transparent (Alpha)"), QStringLiteral("ALPHA"));
    alpha_combo_->addItem(QStringLiteral("Opaque Only"), QStringLiteral("OPAQUE"));

    addLabeledCombo(QStringLiteral("Tag:"), tag_combo_);
    tag_combo_->setMinimumWidth(80);
    tag_combo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    tag_combo_->setMinimumContentsLength(5);
    tag_combo_->addItem(QStringLiteral("Any Tag"), QStringLiteral(""));

    addLabeledCombo(QStringLiteral("Aspect:"), aspect_combo_);
    aspect_combo_->addItem(QStringLiteral("Any"), QStringLiteral("ANY"));
    aspect_combo_->addItem(QStringLiteral("Square (1:1)"), QStringLiteral("SQUARE"));
    aspect_combo_->addItem(QStringLiteral("Landscape"), QStringLiteral("LANDSCAPE"));
    aspect_combo_->addItem(QStringLiteral("Portrait"), QStringLiteral("PORTRAIT"));

    dlay->addStretch(1);
    outer->addWidget(adv_drawer_);

    drawer_anim_ = new QPropertyAnimation(adv_drawer_, "maximumHeight", this);
    drawer_anim_->setDuration(150);
    drawer_anim_->setEasingCurve(QEasingCurve::OutCubic);
    connect(drawer_anim_, &QPropertyAnimation::finished, this, [this]() {
        if (!adv_btn_->isChecked()) {
            adv_drawer_->setVisible(false);
        } else {
            adv_drawer_->setMaximumHeight(16777215);
        }
    });

    search_debounce_.setSingleShot(true);
    search_debounce_.setInterval(90);
    connect(&search_debounce_, &QTimer::timeout, this, [this]() {
        syncUiDecorations();
        if (!suppress_signals_) emit filtersChanged();
    });

    connect(search_input_, &QLineEdit::textChanged, this, [this]() {
        if (!suppress_signals_) search_debounce_.start();
    });

    auto onImmediateFilterChange = [this]() {
        if (suppress_signals_) return;
        syncUiDecorations();
        emit filtersChanged();
    };
    connect(format_combo_, &QComboBox::currentIndexChanged, this, onImmediateFilterChange);
    connect(sort_combo_, &QComboBox::currentIndexChanged, this, onImmediateFilterChange);
    connect(fav_btn_, &QPushButton::toggled, this, onImmediateFilterChange);
    connect(dim_combo_, &QComboBox::currentIndexChanged, this, onImmediateFilterChange);
    connect(alpha_combo_, &QComboBox::currentIndexChanged, this, onImmediateFilterChange);
    connect(tag_combo_, &QComboBox::currentIndexChanged, this, onImmediateFilterChange);
    connect(aspect_combo_, &QComboBox::currentIndexChanged, this, onImmediateFilterChange);

    connect(adv_btn_, &QPushButton::toggled, this, &FilterBar::toggleAdvancedDrawer);
    connect(save_search_btn_, &QPushButton::clicked, this, &FilterBar::saveSearchRequested);
    connect(clear_btn_, &QPushButton::clicked, this, [this]() { clearAllFilters(true); });
}

void FilterBar::setThemeTokens(const ThemeTokens& tokens, bool reduced_motion) {
    tokens_ = tokens;
    reduced_motion_ = reduced_motion;
    syncUiDecorations();
}

void FilterBar::setAvailableTags(const std::vector<std::pair<std::string, int>>& tag_counts) {
    const QString prev = tag_combo_->currentData().toString();
    suppress_signals_ = true;
    tag_combo_->clear();
    tag_combo_->addItem(QStringLiteral("Any Tag"), QStringLiteral(""));
    for (const auto& [tag, cnt] : tag_counts) {
        const QString qtag = QString::fromStdString(tag);
        tag_combo_->addItem(QStringLiteral("#%1 (%2)").arg(qtag).arg(cnt), qtag);
    }
    setComboByData(tag_combo_, prev);
    suppress_signals_ = false;
    syncUiDecorations();
}

FilterCriteria FilterBar::criteria() const {
    FilterCriteria c;
    c.query = search_input_->text().toStdString();
    c.fmt = format_combo_->currentData().toString().toStdString();
    c.sort_key = sort_combo_->currentData().toString().toStdString();
    c.favorites_only = fav_btn_->isChecked();
    c.dimension_filter = dim_combo_->currentData().toString().toStdString();
    c.transparency_filter = alpha_combo_->currentData().toString().toStdString();
    c.tag = tag_combo_->currentData().toString().toStdString();
    c.orientation = aspect_combo_->currentData().toString().toStdString();
    return c;
}

void FilterBar::applyCriteria(const FilterCriteria& c, bool emit_signal) {
    suppress_signals_ = true;
    search_debounce_.stop();
    search_input_->setText(QString::fromStdString(c.query));
    setComboByData(format_combo_, QString::fromStdString(c.fmt));
    setComboByData(sort_combo_, QString::fromStdString(c.sort_key));
    fav_btn_->setChecked(c.favorites_only);
    setComboByData(dim_combo_, QString::fromStdString(c.dimension_filter));
    setComboByData(alpha_combo_, QString::fromStdString(c.transparency_filter));
    setComboByData(tag_combo_, QString::fromStdString(c.tag));
    setComboByData(aspect_combo_, QString::fromStdString(c.orientation));
    suppress_signals_ = false;
    syncUiDecorations();
    if (emit_signal) emit filtersChanged();
}

void FilterBar::applySavedSearch(const SavedSearchItem& item) {
    FilterCriteria c = criteria();
    c.query = item.query;
    c.fmt = item.fmt.empty() ? "ALL" : item.fmt;
    c.dimension_filter = item.dimension_filter.empty() ? "ANY" : item.dimension_filter;
    c.transparency_filter = item.transparency_filter.empty() ? "ANY" : item.transparency_filter;
    c.favorites_only = item.favorites_only;
    c.tag = item.tag;
    c.orientation = item.orientation.empty() ? "ANY" : item.orientation;
    applyCriteria(c, true);
}

void FilterBar::clearAllFilters(bool emit_signal) {
    FilterCriteria clean;
    clean.sort_key = sort_combo_->currentData().toString().toStdString();
    applyCriteria(clean, emit_signal);
}

void FilterBar::setSearchText(const QString& text) {
    if (search_input_->text() != text) search_input_->setText(text);
}

QString FilterBar::searchText() const { return search_input_->text(); }

void FilterBar::focusSearchInput() {
    search_input_->setFocus(Qt::ShortcutFocusReason);
    search_input_->selectAll();
}

void FilterBar::syncUiDecorations() {
    const FilterCriteria c = criteria();
    const int adv_cnt = c.activeAdvancedCount();
    const int total_cnt = c.totalActiveCount();

    fav_btn_->setIcon(renderIcon(
        c.favorites_only ? QStringLiteral("star_filled") : QStringLiteral("star"),
        14,
        c.favorites_only
            ? (tokens_.star_active.isEmpty() ? QStringLiteral("#FBBF24") : tokens_.star_active)
            : (tokens_.icon_secondary.isEmpty() ? QStringLiteral("#C6C6CE") : tokens_.icon_secondary)));

    adv_btn_->setText(adv_cnt > 0 ? QStringLiteral("Filters · %1").arg(adv_cnt) : QStringLiteral("Filters"));
    adv_btn_->setProperty("hasActive", adv_cnt > 0 ? QStringLiteral("true") : QStringLiteral("false"));
    adv_btn_->setIcon(renderIcon(
        QStringLiteral("filter"),
        14,
        (adv_btn_->isChecked() || adv_cnt > 0)
            ? (tokens_.accent.isEmpty() ? QStringLiteral("#4F8EFF") : tokens_.accent)
            : (tokens_.icon_secondary.isEmpty() ? QStringLiteral("#C6C6CE") : tokens_.icon_secondary)));
    adv_btn_->style()->unpolish(adv_btn_);
    adv_btn_->style()->polish(adv_btn_);

    save_search_btn_->setIcon(renderIcon(
        QStringLiteral("bookmark"),
        14,
        tokens_.icon_secondary.isEmpty() ? QStringLiteral("#C6C6CE") : tokens_.icon_secondary));

    clear_btn_->setVisible(total_cnt > 0);

    const QString fmt = QString::fromStdString(c.fmt);
    for (QPushButton* b : type_chips_) {
        const QString k = b->property("kindKey").toString();
        b->setChecked(k == fmt || (k == QStringLiteral("ALL") && !fmt.startsWith(QStringLiteral("KIND_")) && fmt == QStringLiteral("ALL")));
    }
    updateCompactLabels();
}

void FilterBar::toggleAdvancedDrawer(bool open) {
    syncUiDecorations();
    drawer_anim_->stop();
    if (reduced_motion_) {
        adv_drawer_->setMaximumHeight(16777215);
        adv_drawer_->setVisible(open);
        return;
    }
    if (open) {
        adv_drawer_->setMaximumHeight(0);
        adv_drawer_->setVisible(true);
        const int target_h = std::max(44, adv_drawer_->sizeHint().height());
        drawer_anim_->setStartValue(0);
        drawer_anim_->setEndValue(target_h);
        drawer_anim_->start();
    } else {
        drawer_anim_->setStartValue(adv_drawer_->height());
        drawer_anim_->setEndValue(0);
        drawer_anim_->start();
    }
}

void FilterBar::resizeEvent(QResizeEvent* e) {
    QWidget::resizeEvent(e);
    applyCompact();
}

void FilterBar::applyCompact() {
    if (!type_btn_ || !primary_row_->layout()) return;
    if (!compact_) full_width_ = primary_row_->layout()->sizeHint().width();
    // A little hysteresis so the row doesn't flicker between modes while the window is dragged.
    const bool want = compact_ ? width() < full_width_ + 24 : width() < full_width_;
    if (want == compact_) return;
    compact_ = want;
    for (QPushButton* chip : type_chips_) chip->setVisible(!compact_);
    type_btn_->setVisible(compact_);
    fav_btn_->setToolTip(compact_ ? QStringLiteral("Starred only") : QString());
    adv_btn_->setToolTip(compact_ ? QStringLiteral("Filters") : QString());
    updateCompactLabels();
}

void FilterBar::updateCompactLabels() {
    if (!type_btn_) return;
    QString current = QStringLiteral("All types");
    for (QPushButton* chip : type_chips_)
        if (chip->isChecked() && chip->text() != QStringLiteral("All")) current = chip->text();
    type_btn_->setText(current + QStringLiteral("  ▾"));
    if (compact_) {
        fav_btn_->setText(QString());
        const int n = criteria().activeAdvancedCount();
        adv_btn_->setText(n > 0 ? QString::number(n) : QString());
    } else {
        fav_btn_->setText(QStringLiteral("Starred"));
    }
}

}  // namespace iao::ui
