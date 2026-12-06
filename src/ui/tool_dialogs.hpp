#pragma once

#include "core/asset_tools.hpp"
#include "core/metadata_repository.hpp"
#include "ui/theme.hpp"

#include <QDialog>
#include <QImage>

#include <functional>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QSlider;
class QSpinBox;
class QTableWidget;

namespace iao::ui {

// B4 — two sprites side by side at the same scale and background, with one zoom for both.
class CompareDialog : public QDialog {
    Q_OBJECT
public:
    CompareDialog(const std::vector<std::pair<QString, QImage>>& images, const ThemeTokens& tokens, QWidget* parent = nullptr);

private:
    void rebuild();
    std::vector<std::pair<QString, QImage>> images_;
    std::vector<QLabel*> views_;
    QSpinBox* zoom_ = nullptr;
    QComboBox* bg_ = nullptr;
};

// B13 — rename or merge tags across the whole project, with counts shown before applying.
class TagCleanupDialog : public QDialog {
    Q_OBJECT
public:
    TagCleanupDialog(std::vector<TagUsage> usage, std::function<int(const std::string&, const std::string&)> apply,
                     const ThemeTokens& tokens, QWidget* parent = nullptr);
    int changes() const noexcept { return changes_; }

private:
    void reload(std::vector<TagUsage> usage);
    std::function<int(const std::string&, const std::string&)> apply_;
    QListWidget* list_ = nullptr;
    QLineEdit* target_ = nullptr;
    QLabel* preview_ = nullptr;
    std::vector<TagUsage> usage_;
    int changes_ = 0;
};

// H5 — pack the selection into one atlas PNG + JSON.
class AtlasDialog : public QDialog {
    Q_OBJECT
public:
    AtlasDialog(std::vector<AtlasInput> inputs, QString default_dir, const ThemeTokens& tokens, QWidget* parent = nullptr);
    QString writtenPng() const { return written_png_; }

private:
    void preview();
    std::vector<AtlasInput> inputs_;
    QSpinBox* padding_ = nullptr;
    QSpinBox* extrude_ = nullptr;
    QComboBox* max_size_ = nullptr;
    QCheckBox* pow2_ = nullptr;
    QCheckBox* trim_ = nullptr;
    QLineEdit* out_dir_ = nullptr;
    QLineEdit* out_name_ = nullptr;
    QLabel* view_ = nullptr;
    QLabel* info_ = nullptr;
    AtlasResult last_;
    QString written_png_;
};

// H14 — set nine-slice margins and resize live.
class NineSliceDialog : public QDialog {
    Q_OBJECT
public:
    NineSliceDialog(const QImage& image, QString texture_ref, const ThemeTokens& tokens, QWidget* parent = nullptr);

private:
    void redraw();
    QImage image_;
    QString texture_ref_;
    QSpinBox* l_ = nullptr;
    QSpinBox* t_ = nullptr;
    QSpinBox* r_ = nullptr;
    QSpinBox* b_ = nullptr;
    QSlider* w_ = nullptr;
    QSlider* h_ = nullptr;
    QSpinBox* zoom_ = nullptr;
    QCheckBox* tile_ = nullptr;
    QLabel* view_ = nullptr;
};

// N15 — reusable rules ("inventory icons must be 32×32 PNG with alpha") checked against a selection.
class ValidationDialog : public QDialog {
    Q_OBJECT
public:
    ValidationDialog(std::vector<const AssetEntry*> assets, const ThemeTokens& tokens, QWidget* parent = nullptr);

private:
    void loadRules();
    void saveRules();
    void showRule(int idx);
    void readRule();
    void run();
    std::vector<const AssetEntry*> assets_;
    std::vector<ValidationRule> rules_;
    int current_ = -1;
    QComboBox* rule_combo_ = nullptr;
    QLineEdit* name_ = nullptr;
    QLineEdit* formats_ = nullptr;
    QSpinBox* exact_w_ = nullptr;
    QSpinBox* exact_h_ = nullptr;
    QSpinBox* max_w_ = nullptr;
    QSpinBox* max_h_ = nullptr;
    QSpinBox* max_kb_ = nullptr;
    QCheckBox* alpha_ = nullptr;
    QCheckBox* pow2_ = nullptr;
    QLineEdit* regex_ = nullptr;
    QTableWidget* results_ = nullptr;
    QLabel* summary_ = nullptr;
};

// H2 + engines — turn a sprite sheet into engine animations with named clips:
//  * Godot: a SpriteFrames .tres for AnimatedSprite2D;
//  * Unity: the sheet sliced into sprites (its .meta) and one AnimationClip .anim per clip;
//  * Unreal: a Paper2D sprite sheet (.paper2dsprites) that imports as one Sprite per frame.
struct SheetAnimationTargets {
    std::wstring sheet_path;
    QString godot_res_path;     // texture path inside Godot (res://…)
    QString godot_out;          // .tres to write
    std::wstring unity_dir;     // folder inside a Unity project's Assets (empty: next to the sheet)
    std::wstring unreal_dir;    // folder inside an Unreal project's Content (empty: next to the sheet)
    bool engines_allowed = true;  // Unity / Unreal targets are Pro
};

class SpriteFramesDialog : public QDialog {
    Q_OBJECT
public:
    SpriteFramesDialog(QSize image_size, QSize frame_guess, SheetAnimationTargets targets, const ThemeTokens& tokens,
                       QWidget* parent = nullptr);
    QString writtenPath() const { return written_; }

private:
    bool write();
    QSize image_size_;
    SheetAnimationTargets targets_;
    QString texture_res_path_;
    QComboBox* target_ = nullptr;
    QSpinBox* fw_ = nullptr;
    QSpinBox* fh_ = nullptr;
    QSpinBox* spacing_ = nullptr;
    QSpinBox* margin_ = nullptr;
    QTableWidget* clips_ = nullptr;
    QLineEdit* out_ = nullptr;
    QLabel* info_ = nullptr;
    QString written_;
};

}  // namespace iao::ui
