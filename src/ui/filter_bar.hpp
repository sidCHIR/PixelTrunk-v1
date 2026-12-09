#pragma once

#include "ui/presentation_models.hpp"
#include "ui/theme.hpp"

#include <QComboBox>
#include <QFrame>
#include <QLineEdit>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QTimer>
#include <QWidget>

#include <array>
#include <utility>
#include <vector>

namespace iao::ui {

class FilterBar : public QWidget {
    Q_OBJECT

public:
    explicit FilterBar(QWidget* parent = nullptr);

    void setThemeTokens(const ThemeTokens& tokens, bool reduced_motion);
    void setAvailableTags(const std::vector<std::pair<std::string, int>>& tag_counts);

    FilterCriteria criteria() const;
    void applyCriteria(const FilterCriteria& c, bool emit_signal = false);
    void applySavedSearch(const SavedSearchItem& item);
    void clearAllFilters(bool emit_signal = true);
    void focusSearchInput();
    void setSearchText(const QString& text);
    QString searchText() const;

signals:
    void filtersChanged();
    void saveSearchRequested();

private:
    void syncUiDecorations();
    void toggleAdvancedDrawer(bool open);

    ThemeTokens tokens_;
    bool reduced_motion_ = false;
    bool suppress_signals_ = false;

    QFrame* primary_row_ = nullptr;
    QLineEdit* search_input_ = nullptr;
    QComboBox* format_combo_ = nullptr;
    QComboBox* sort_combo_ = nullptr;
    QPushButton* fav_btn_ = nullptr;
    std::vector<QPushButton*> type_chips_;
    // Compact mode (narrow window): the type chips fold into one menu button and Starred / Filters show icons only.
    QPushButton* type_btn_ = nullptr;
    bool compact_ = false;
    int full_width_ = 0;
    void applyCompact();
    void updateCompactLabels();

protected:
    void resizeEvent(QResizeEvent* e) override;

private:
    QPushButton* adv_btn_ = nullptr;
    QPushButton* save_search_btn_ = nullptr;
    QPushButton* clear_btn_ = nullptr;

    QFrame* adv_drawer_ = nullptr;
    QComboBox* dim_combo_ = nullptr;
    QComboBox* alpha_combo_ = nullptr;
    QComboBox* tag_combo_ = nullptr;
    QComboBox* aspect_combo_ = nullptr;

    QTimer search_debounce_;
    QPropertyAnimation* drawer_anim_ = nullptr;
};

}  // namespace iao::ui
