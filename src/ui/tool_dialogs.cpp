#include "ui/tool_dialogs.hpp"
#include <QFile>
#include "platform/windows_platform.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QSlider>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>

#include <filesystem>
#include <set>

namespace iao::ui {

namespace {

QLabel* heading(const QString& text, QWidget* parent) {
    auto* l = new QLabel(text, parent);
    QFont f = l->font();
    f.setPixelSize(17);
    f.setWeight(QFont::DemiBold);
    l->setFont(f);
    return l;
}

QLabel* note(const QString& text, QWidget* parent) {
    auto* l = new QLabel(text, parent);
    l->setProperty("role", QStringLiteral("secondary"));
    l->setWordWrap(true);
    return l;
}

QImage checker(QSize s, QColor a, QColor b, int cell = 8) {
    QImage img(s, QImage::Format_ARGB32_Premultiplied);
    QPainter p(&img);
    for (int y = 0; y < s.height(); y += cell)
        for (int x = 0; x < s.width(); x += cell) p.fillRect(x, y, cell, cell, ((x / cell + y / cell) % 2) ? a : b);
    return img;
}

QPixmap composeOn(const QImage& src, int zoom, int bg_mode) {
    const QSize s = src.size() * std::max(1, zoom);
    QImage canvas = bg_mode == 0 ? checker(s, QColor(0x2A, 0x2A, 0x2A), QColor(0x1E, 0x1E, 0x1E))
                  : bg_mode == 1 ? checker(s, QColor(0xEE, 0xEE, 0xEE), QColor(0xFF, 0xFF, 0xFF))
                                 : QImage(s, QImage::Format_ARGB32_Premultiplied);
    if (bg_mode == 2) canvas.fill(QColor(0xFF, 0x00, 0xFF));
    if (bg_mode == 3) canvas.fill(QColor(0x40, 0x8A, 0x3C));
    QPainter p(&canvas);
    p.setRenderHint(QPainter::SmoothPixmapTransform, false);
    p.drawImage(QRect(QPoint(0, 0), s), src);
    return QPixmap::fromImage(canvas);
}

}  // namespace

// ---------------------------------------------------------------- CompareDialog
CompareDialog::CompareDialog(const std::vector<std::pair<QString, QImage>>& images, const ThemeTokens&, QWidget* parent)
    : QDialog(parent), images_(images) {
    setWindowTitle(QStringLiteral("Compare"));
    resize(1000, 640);
    auto* root = new QVBoxLayout(this);
    auto* bar = new QHBoxLayout();
    bar->addWidget(heading(QStringLiteral("Compare %1 assets").arg(images_.size()), this));
    bar->addStretch(1);
    bar->addWidget(new QLabel(QStringLiteral("Zoom"), this));
    zoom_ = new QSpinBox(this);
    zoom_->setRange(1, 16);
    zoom_->setSuffix(QStringLiteral("×"));
    int max_side = 1;
    for (const auto& [n, img] : images_) max_side = std::max({max_side, img.width(), img.height()});
    zoom_->setValue(std::clamp(256 / max_side, 1, 8));
    zoom_->setAccessibleName(QStringLiteral("Zoom for both images"));
    bar->addWidget(zoom_);
    bg_ = new QComboBox(this);
    bg_->addItems({QStringLiteral("Dark checker"), QStringLiteral("Light checker"), QStringLiteral("Magenta"), QStringLiteral("Grass green")});
    bg_->setAccessibleName(QStringLiteral("Background"));
    bar->addWidget(bg_);
    root->addLayout(bar);
    auto* row = new QHBoxLayout();
    for (const auto& [name, img] : images_) {
        auto* col = new QVBoxLayout();
        auto* scroll = new QScrollArea(this);
        scroll->setAlignment(Qt::AlignCenter);
        auto* view = new QLabel(scroll);
        view->setAlignment(Qt::AlignCenter);
        scroll->setWidget(view);
        scroll->setWidgetResizable(true);
        views_.push_back(view);
        col->addWidget(scroll, 1);
        auto* cap = new QLabel(QStringLiteral("%1  ·  %2 × %3").arg(name).arg(img.width()).arg(img.height()), this);
        cap->setAlignment(Qt::AlignCenter);
        col->addWidget(cap);
        row->addLayout(col, 1);
    }
    root->addLayout(row, 1);
    connect(zoom_, &QSpinBox::valueChanged, this, &CompareDialog::rebuild);
    connect(bg_, &QComboBox::currentIndexChanged, this, &CompareDialog::rebuild);
    rebuild();
}

void CompareDialog::rebuild() {
    for (std::size_t i = 0; i < images_.size(); ++i) views_[i]->setPixmap(composeOn(images_[i].second, zoom_->value(), bg_->currentIndex()));
}

// ---------------------------------------------------------------- TagCleanupDialog
TagCleanupDialog::TagCleanupDialog(std::vector<TagUsage> usage, std::function<int(const std::string&, const std::string&)> apply,
                                   const ThemeTokens&, QWidget* parent)
    : QDialog(parent), apply_(std::move(apply)) {
    setWindowTitle(QStringLiteral("Clean up tags"));
    setMinimumSize(520, 520);
    auto* root = new QVBoxLayout(this);
    root->addWidget(heading(QStringLiteral("Clean up tags"), this));
    root->addWidget(note(QStringLiteral("Pick a tag, type its new name and apply. If the new name already exists, the two tags are merged. "
                                        "Saved searches that used the old tag are updated."), this));
    list_ = new QListWidget(this);
    list_->setAccessibleName(QStringLiteral("Tags and how many assets use them"));
    root->addWidget(list_, 1);
    auto* row = new QHBoxLayout();
    row->addWidget(new QLabel(QStringLiteral("Rename to"), this));
    target_ = new QLineEdit(this);
    target_->setPlaceholderText(QStringLiteral("e.g. sfx"));
    target_->setAccessibleName(QStringLiteral("New tag name"));
    row->addWidget(target_, 1);
    auto* apply_btn = new QPushButton(QStringLiteral("Apply"), this);
    apply_btn->setProperty("variant", QStringLiteral("primary"));
    row->addWidget(apply_btn);
    root->addLayout(row);
    preview_ = note(QString(), this);
    root->addWidget(preview_);
    auto* close = new QPushButton(QStringLiteral("Done"), this);
    connect(close, &QPushButton::clicked, this, &QDialog::accept);
    root->addWidget(close, 0, Qt::AlignRight);

    auto update_preview = [this]() {
        auto* it = list_->currentItem();
        const QString to = target_->text().trimmed().toLower();
        if (!it || to.isEmpty()) {
            preview_->setText(QStringLiteral("Select a tag and type a new name."));
            return;
        }
        const std::size_t idx = static_cast<std::size_t>(list_->currentRow());
        const auto from = usage_[idx];
        const bool merge = std::any_of(usage_.begin(), usage_.end(), [&](const TagUsage& u) { return QString::fromStdString(u.name) == to; });
        preview_->setText(merge ? QStringLiteral("Merges #%1 (%2 assets) into the existing #%3.").arg(QString::fromStdString(from.name)).arg(from.count).arg(to)
                                : QStringLiteral("Renames #%1 to #%2 on %3 assets.").arg(QString::fromStdString(from.name), to).arg(from.count));
    };
    connect(list_, &QListWidget::currentRowChanged, this, [update_preview](int) { update_preview(); });
    connect(target_, &QLineEdit::textChanged, this, [update_preview]() { update_preview(); });
    connect(apply_btn, &QPushButton::clicked, this, [this]() {
        const int row_i = list_->currentRow();
        if (row_i < 0 || target_->text().trimmed().isEmpty()) return;
        const int n = apply_(usage_[static_cast<std::size_t>(row_i)].name, target_->text().trimmed().toStdString());
        if (n >= 0) {
            changes_ += 1;
            preview_->setText(QStringLiteral("Done: %1 asset(s) updated.").arg(n));
            target_->clear();
        }
    });
    reload(std::move(usage));
}

void TagCleanupDialog::reload(std::vector<TagUsage> usage) {
    usage_ = std::move(usage);
    list_->clear();
    for (const auto& u : usage_) list_->addItem(QStringLiteral("#%1   (%2)").arg(QString::fromStdString(u.name)).arg(u.count));
}

// ---------------------------------------------------------------- AtlasDialog
AtlasDialog::AtlasDialog(std::vector<AtlasInput> inputs, QString default_dir, const ThemeTokens&, QWidget* parent)
    : QDialog(parent), inputs_(std::move(inputs)) {
    setWindowTitle(QStringLiteral("Build atlas"));
    resize(860, 620);
    auto* root = new QHBoxLayout(this);
    auto* left = new QVBoxLayout();
    left->addWidget(heading(QStringLiteral("Atlas from %1 images").arg(inputs_.size()), this));
    left->addWidget(note(QStringLiteral("The same images always give an identical PNG and JSON, so rebuilding unchanged art keeps "
                                        "version control clean."), this));
    auto* form = new QFormLayout();
    padding_ = new QSpinBox(this);
    padding_->setRange(0, 64);
    padding_->setValue(2);
    extrude_ = new QSpinBox(this);
    extrude_->setRange(0, 16);
    extrude_->setValue(1);
    max_size_ = new QComboBox(this);
    for (int s : {512, 1024, 2048, 4096, 8192}) max_size_->addItem(QString::number(s), s);
    max_size_->setCurrentIndex(3);
    pow2_ = new QCheckBox(QStringLiteral("Power-of-two size"), this);
    pow2_->setChecked(true);
    trim_ = new QCheckBox(QStringLiteral("Trim transparent borders"), this);
    out_dir_ = new QLineEdit(default_dir, this);
    out_name_ = new QLineEdit(QStringLiteral("atlas"), this);
    form->addRow(QStringLiteral("Padding (px)"), padding_);
    form->addRow(QStringLiteral("Extrude edges (px)"), extrude_);
    form->addRow(QStringLiteral("Max size"), max_size_);
    form->addRow(QString(), pow2_);
    form->addRow(QString(), trim_);
    auto* dir_row = new QHBoxLayout();
    dir_row->addWidget(out_dir_, 1);
    auto* browse = new QPushButton(QStringLiteral("…"), this);
    browse->setAccessibleName(QStringLiteral("Choose output folder"));
    connect(browse, &QPushButton::clicked, this, [this]() {
        const QString d = QFileDialog::getExistingDirectory(this, QStringLiteral("Output folder"), out_dir_->text());
        if (!d.isEmpty()) out_dir_->setText(QDir::toNativeSeparators(d));
    });
    dir_row->addWidget(browse);
    form->addRow(QStringLiteral("Folder"), dir_row);
    form->addRow(QStringLiteral("Name"), out_name_);
    left->addLayout(form);
    info_ = note(QString(), this);
    left->addWidget(info_);
    left->addStretch(1);
    auto* save = new QPushButton(QStringLiteral("Save PNG + JSON"), this);
    save->setProperty("variant", QStringLiteral("primary"));
    left->addWidget(save);
    root->addLayout(left, 0);
    auto* scroll = new QScrollArea(this);
    view_ = new QLabel(scroll);
    view_->setAlignment(Qt::AlignCenter);
    scroll->setWidget(view_);
    scroll->setWidgetResizable(true);
    root->addWidget(scroll, 1);
    for (QObject* o : std::initializer_list<QObject*>{padding_, extrude_}) connect(static_cast<QSpinBox*>(o), &QSpinBox::valueChanged, this, &AtlasDialog::preview);
    connect(max_size_, &QComboBox::currentIndexChanged, this, &AtlasDialog::preview);
    connect(pow2_, &QCheckBox::toggled, this, &AtlasDialog::preview);
    connect(trim_, &QCheckBox::toggled, this, &AtlasDialog::preview);
    connect(save, &QPushButton::clicked, this, [this]() {
        if (!last_.ok) return;
        const QString name = out_name_->text().trimmed().isEmpty() ? QStringLiteral("atlas") : out_name_->text().trimmed();
        const QString png = QDir(out_dir_->text()).filePath(name + QStringLiteral(".png"));
        const QString json = QDir(out_dir_->text()).filePath(name + QStringLiteral(".json"));
        if (!last_.image.save(png, "PNG")) {
            info_->setText(QStringLiteral("Couldn't write %1").arg(png));
            return;
        }
        std::string err;
        const std::string text = atlasToJson(last_, QString(name + QStringLiteral(".png")).toStdString());
        if (!platform::atomicWriteFile(QDir::toNativeSeparators(json).toStdWString(), text, &err)) {
            info_->setText(QString::fromStdString(err));
            return;
        }
        written_png_ = png;
        accept();
    });
    preview();
}

void AtlasDialog::preview() {
    AtlasOptions o;
    o.padding = padding_->value();
    o.extrude = extrude_->value();
    o.max_size = max_size_->currentData().toInt();
    o.power_of_two = pow2_->isChecked();
    o.trim = trim_->isChecked();
    last_ = packAtlas(inputs_, o);
    if (!last_.ok) {
        info_->setText(QString::fromStdString(last_.error));
        view_->clear();
        return;
    }
    info_->setText(QStringLiteral("%1 × %2 px · %3 sprites").arg(last_.image.width()).arg(last_.image.height()).arg(last_.rects.size()));
    QImage shown = last_.image;
    if (shown.width() > 1200) shown = shown.scaledToWidth(1200, Qt::FastTransformation);
    view_->setPixmap(composeOn(shown, 1, 0));
}

// ---------------------------------------------------------------- NineSliceDialog
NineSliceDialog::NineSliceDialog(const QImage& image, QString texture_ref, const ThemeTokens&, QWidget* parent)
    : QDialog(parent), image_(image.convertToFormat(QImage::Format_ARGB32_Premultiplied)), texture_ref_(std::move(texture_ref)) {
    setWindowTitle(QStringLiteral("Nine-slice tester"));
    resize(980, 640);
    auto* root = new QHBoxLayout(this);
    auto* left = new QVBoxLayout();
    left->addWidget(heading(QStringLiteral("Nine-slice"), this));
    left->addWidget(note(QStringLiteral("Set how many pixels of each edge must not stretch, then drag the size sliders to check "
                                        "small and wide layouts."), this));
    auto mk = [this](int max, int val) {
        auto* s = new QSpinBox(this);
        s->setRange(0, max);
        s->setValue(val);
        return s;
    };
    const int q = std::max(1, std::min(image_.width(), image_.height()) / 3);
    l_ = mk(image_.width(), q);
    r_ = mk(image_.width(), q);
    t_ = mk(image_.height(), q);
    b_ = mk(image_.height(), q);
    w_ = new QSlider(Qt::Horizontal, this);
    w_->setRange(1, std::max(8, image_.width() * 8));
    w_->setValue(image_.width() * 3);
    h_ = new QSlider(Qt::Horizontal, this);
    h_->setRange(1, std::max(8, image_.height() * 6));
    h_->setValue(image_.height() * 2);
    zoom_ = new QSpinBox(this);
    zoom_->setRange(1, 8);
    zoom_->setValue(image_.width() <= 64 ? 3 : 1);
    zoom_->setSuffix(QStringLiteral("×"));
    tile_ = new QCheckBox(QStringLiteral("Tile the centre instead of stretching"), this);
    auto* form = new QFormLayout();
    form->addRow(QStringLiteral("Left"), l_);
    form->addRow(QStringLiteral("Top"), t_);
    form->addRow(QStringLiteral("Right"), r_);
    form->addRow(QStringLiteral("Bottom"), b_);
    form->addRow(QStringLiteral("Width"), w_);
    form->addRow(QStringLiteral("Height"), h_);
    form->addRow(QStringLiteral("Zoom"), zoom_);
    form->addRow(QString(), tile_);
    left->addLayout(form);
    left->addStretch(1);
    auto* copy = new QPushButton(QStringLiteral("Copy Godot NinePatchRect settings"), this);
    copy->setProperty("variant", QStringLiteral("primary"));
    connect(copy, &QPushButton::clicked, this, [this]() {
        const NineSlice m{l_->value(), t_->value(), r_->value(), b_->value()};
        QApplication::clipboard()->setText(QString::fromStdString(godotNinePatchSnippet(texture_ref_.toStdString(), m)));
    });
    left->addWidget(copy);
    auto* copy_json = new QPushButton(QStringLiteral("Copy margins as JSON"), this);
    connect(copy_json, &QPushButton::clicked, this, [this]() {
        QApplication::clipboard()->setText(QStringLiteral("{\"left\": %1, \"top\": %2, \"right\": %3, \"bottom\": %4}")
                                               .arg(l_->value()).arg(t_->value()).arg(r_->value()).arg(b_->value()));
    });
    left->addWidget(copy_json);
    root->addLayout(left, 0);
    auto* scroll = new QScrollArea(this);
    view_ = new QLabel(scroll);
    view_->setAlignment(Qt::AlignCenter);
    scroll->setWidget(view_);
    scroll->setWidgetResizable(true);
    root->addWidget(scroll, 1);
    for (QSpinBox* s : {l_, t_, r_, b_, zoom_}) connect(s, &QSpinBox::valueChanged, this, &NineSliceDialog::redraw);
    connect(w_, &QSlider::valueChanged, this, &NineSliceDialog::redraw);
    connect(h_, &QSlider::valueChanged, this, &NineSliceDialog::redraw);
    connect(tile_, &QCheckBox::toggled, this, &NineSliceDialog::redraw);
    redraw();
}

void NineSliceDialog::redraw() {
    const NineSlice m{l_->value(), t_->value(), r_->value(), b_->value()};
    const QImage out = renderNineSlice(image_, m, w_->value(), h_->value(), tile_->isChecked());
    QPixmap pm = composeOn(out, zoom_->value(), 0);
    // Guides: where the slices start, drawn on the source at the top-left.
    {
        QPainter p(&pm);
        p.setPen(QPen(QColor(0xC6, 0xF4, 0x32, 200), 1, Qt::DashLine));
        const int z = zoom_->value();
        const int W = pm.width(), H = pm.height();
        p.drawLine(m.left * z, 0, m.left * z, H);
        p.drawLine(W - m.right * z, 0, W - m.right * z, H);
        p.drawLine(0, m.top * z, W, m.top * z);
        p.drawLine(0, H - m.bottom * z, W, H - m.bottom * z);
    }
    view_->setPixmap(pm);
}

// ---------------------------------------------------------------- ValidationDialog
ValidationDialog::ValidationDialog(std::vector<const AssetEntry*> assets, const ThemeTokens&, QWidget* parent)
    : QDialog(parent), assets_(std::move(assets)) {
    setWindowTitle(QStringLiteral("Validate assets"));
    resize(940, 620);
    auto* root = new QHBoxLayout(this);
    auto* left = new QVBoxLayout();
    left->addWidget(heading(QStringLiteral("Rules"), this));
    rule_combo_ = new QComboBox(this);
    rule_combo_->setAccessibleName(QStringLiteral("Saved rule"));
    left->addWidget(rule_combo_);
    auto* rule_btns = new QHBoxLayout();
    auto* add = new QPushButton(QStringLiteral("New rule"), this);
    auto* del = new QPushButton(QStringLiteral("Delete"), this);
    rule_btns->addWidget(add);
    rule_btns->addWidget(del);
    left->addLayout(rule_btns);
    auto* form = new QFormLayout();
    name_ = new QLineEdit(this);
    formats_ = new QLineEdit(this);
    formats_->setPlaceholderText(QStringLiteral("PNG, TGA  (empty = any)"));
    auto spin = [this](int max, const QString& suffix) {
        auto* s = new QSpinBox(this);
        s->setRange(0, max);
        s->setSpecialValueText(QStringLiteral("any"));
        s->setSuffix(suffix);
        return s;
    };
    exact_w_ = spin(16384, QStringLiteral(" px"));
    exact_h_ = spin(16384, QStringLiteral(" px"));
    max_w_ = spin(16384, QStringLiteral(" px"));
    max_h_ = spin(16384, QStringLiteral(" px"));
    max_kb_ = spin(1024 * 1024, QStringLiteral(" KB"));
    alpha_ = new QCheckBox(QStringLiteral("Must have transparency"), this);
    pow2_ = new QCheckBox(QStringLiteral("Power-of-two size"), this);
    regex_ = new QLineEdit(this);
    regex_->setPlaceholderText(QStringLiteral("^icon_[a-z_]+\\.png$  (optional)"));
    form->addRow(QStringLiteral("Name"), name_);
    form->addRow(QStringLiteral("Formats"), formats_);
    form->addRow(QStringLiteral("Exact width"), exact_w_);
    form->addRow(QStringLiteral("Exact height"), exact_h_);
    form->addRow(QStringLiteral("Max width"), max_w_);
    form->addRow(QStringLiteral("Max height"), max_h_);
    form->addRow(QStringLiteral("Max file size"), max_kb_);
    form->addRow(QString(), alpha_);
    form->addRow(QString(), pow2_);
    form->addRow(QStringLiteral("File name pattern"), regex_);
    left->addLayout(form);
    auto* run_btn = new QPushButton(QStringLiteral("Check %1 asset(s)").arg(assets_.size()), this);
    run_btn->setProperty("variant", QStringLiteral("primary"));
    left->addWidget(run_btn);
    left->addStretch(1);
    root->addLayout(left, 0);
    auto* right = new QVBoxLayout();
    summary_ = new QLabel(QStringLiteral("Pick or create a rule, then check."), this);
    right->addWidget(summary_);
    results_ = new QTableWidget(0, 2, this);
    results_->setHorizontalHeaderLabels({QStringLiteral("File"), QStringLiteral("Problem")});
    results_->horizontalHeader()->setStretchLastSection(true);
    results_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    right->addWidget(results_, 1);
    root->addLayout(right, 1);

    loadRules();
    connect(rule_combo_, &QComboBox::currentIndexChanged, this, [this](int i) {
        readRule();
        showRule(i);
    });
    connect(add, &QPushButton::clicked, this, [this]() {
        readRule();
        ValidationRule r;
        r.name = "Rule " + std::to_string(rules_.size() + 1);
        rules_.push_back(r);
        rule_combo_->addItem(QString::fromStdString(r.name));
        rule_combo_->setCurrentIndex(static_cast<int>(rules_.size()) - 1);
    });
    connect(del, &QPushButton::clicked, this, [this]() {
        if (current_ < 0 || rules_.size() <= 1) return;
        rules_.erase(rules_.begin() + current_);
        current_ = -1;
        rule_combo_->blockSignals(true);
        rule_combo_->clear();
        for (const auto& r : rules_) rule_combo_->addItem(QString::fromStdString(r.name));
        rule_combo_->blockSignals(false);
        showRule(0);
        saveRules();
    });
    connect(run_btn, &QPushButton::clicked, this, &ValidationDialog::run);
}

void ValidationDialog::loadRules() {
    QSettings st;
    rules_ = validationRulesFromJson(st.value(QStringLiteral("validation/rules")).toString().toStdString());
    if (rules_.empty()) {
        ValidationRule icons;
        icons.name = "Inventory icons: 32×32 PNG with transparency";
        icons.formats = {"PNG"};
        icons.exact_w = icons.exact_h = 32;
        icons.require_alpha = true;
        ValidationRule tex;
        tex.name = "Textures: power of two, ≤ 2048 px";
        tex.power_of_two = true;
        tex.max_w = tex.max_h = 2048;
        rules_ = {icons, tex};
    }
    rule_combo_->blockSignals(true);
    for (const auto& r : rules_) rule_combo_->addItem(QString::fromStdString(r.name));
    rule_combo_->blockSignals(false);
    showRule(0);
}

void ValidationDialog::saveRules() {
    QSettings st;
    st.setValue(QStringLiteral("validation/rules"), QString::fromStdString(validationRuleToJson(rules_)));
}

void ValidationDialog::showRule(int idx) {
    if (idx < 0 || static_cast<std::size_t>(idx) >= rules_.size()) return;
    current_ = idx;
    const auto& r = rules_[static_cast<std::size_t>(idx)];
    name_->setText(QString::fromStdString(r.name));
    QStringList f;
    for (const auto& x : r.formats) f << QString::fromStdString(x);
    formats_->setText(f.join(QStringLiteral(", ")));
    exact_w_->setValue(r.exact_w);
    exact_h_->setValue(r.exact_h);
    max_w_->setValue(r.max_w);
    max_h_->setValue(r.max_h);
    max_kb_->setValue(static_cast<int>(r.max_bytes / 1024));
    alpha_->setChecked(r.require_alpha);
    pow2_->setChecked(r.power_of_two);
    regex_->setText(QString::fromStdString(r.name_regex));
}

void ValidationDialog::readRule() {
    if (current_ < 0 || static_cast<std::size_t>(current_) >= rules_.size()) return;
    auto& r = rules_[static_cast<std::size_t>(current_)];
    r.name = name_->text().trimmed().toStdString();
    r.formats.clear();
    for (const QString& p : formats_->text().split(QLatin1Char(','), Qt::SkipEmptyParts)) r.formats.push_back(p.trimmed().toUpper().toStdString());
    r.exact_w = exact_w_->value();
    r.exact_h = exact_h_->value();
    r.max_w = max_w_->value();
    r.max_h = max_h_->value();
    r.max_bytes = static_cast<std::uint64_t>(max_kb_->value()) * 1024;
    r.require_alpha = alpha_->isChecked();
    r.power_of_two = pow2_->isChecked();
    r.name_regex = regex_->text().trimmed().toStdString();
    rule_combo_->setItemText(current_, QString::fromStdString(r.name));
}

void ValidationDialog::run() {
    readRule();
    saveRules();
    if (current_ < 0) return;
    const auto issues = validateAssets(assets_, rules_[static_cast<std::size_t>(current_)]);
    results_->setRowCount(static_cast<int>(issues.size()));
    std::set<std::wstring> bad;
    for (std::size_t i = 0; i < issues.size(); ++i) {
        bad.insert(issues[i].path);
        results_->setItem(static_cast<int>(i), 0, new QTableWidgetItem(QString::fromStdWString(std::filesystem::path(issues[i].path).filename().wstring())));
        results_->setItem(static_cast<int>(i), 1, new QTableWidgetItem(QString::fromStdString(issues[i].problem)));
        results_->item(static_cast<int>(i), 0)->setToolTip(QString::fromStdWString(issues[i].path));
    }
    results_->resizeColumnToContents(0);
    summary_->setText(bad.empty() ? QStringLiteral("All %1 asset(s) pass.").arg(assets_.size())
                                  : QStringLiteral("%1 of %2 asset(s) break the rule (%3 problems).").arg(bad.size()).arg(assets_.size()).arg(issues.size()));
}

// ---------------------------------------------------------------- SpriteFramesDialog
SpriteFramesDialog::SpriteFramesDialog(QSize image_size, QSize frame_guess, SheetAnimationTargets targets, const ThemeTokens&,
                                       QWidget* parent)
    : QDialog(parent), image_size_(image_size), targets_(std::move(targets)), texture_res_path_(targets_.godot_res_path) {
    setWindowTitle(QStringLiteral("Sheet to Engine Animation"));
    resize(660, 600);
    auto* root = new QVBoxLayout(this);
    root->addWidget(heading(QStringLiteral("Export Animations from a Sprite Sheet"), this));
    auto* trow = new QHBoxLayout();
    trow->addWidget(new QLabel(QStringLiteral("For"), this));
    target_ = new QComboBox(this);
    target_->addItem(QStringLiteral("Godot · SpriteFrames (.tres)"));
    target_->addItem(targets_.engines_allowed ? QStringLiteral("Unity · AnimationClips (.anim) + sliced sprites")
                                              : QStringLiteral("Unity · AnimationClips  (Pro)"));
    target_->addItem(targets_.engines_allowed ? QStringLiteral("Unreal · Paper2D sprite sheet (.paper2dsprites)")
                                              : QStringLiteral("Unreal · Paper2D sprite sheet  (Pro)"));
    trow->addWidget(target_, 1);
    root->addLayout(trow);
    auto* explain = note(QString(), this);
    root->addWidget(explain);
    auto* grid = new QGridLayout();
    auto mk = [this](int v, int max) {
        auto* s = new QSpinBox(this);
        s->setRange(0, max);
        s->setValue(v);
        return s;
    };
    fw_ = mk(frame_guess.width(), image_size.width());
    fh_ = mk(frame_guess.height(), image_size.height());
    spacing_ = mk(0, 64);
    margin_ = mk(0, 64);
    grid->addWidget(new QLabel(QStringLiteral("Frame width"), this), 0, 0);
    grid->addWidget(fw_, 0, 1);
    grid->addWidget(new QLabel(QStringLiteral("Frame height"), this), 0, 2);
    grid->addWidget(fh_, 0, 3);
    grid->addWidget(new QLabel(QStringLiteral("Spacing"), this), 1, 0);
    grid->addWidget(spacing_, 1, 1);
    grid->addWidget(new QLabel(QStringLiteral("Margin"), this), 1, 2);
    grid->addWidget(margin_, 1, 3);
    root->addLayout(grid);
    info_ = note(QString(), this);
    root->addWidget(info_);
    clips_ = new QTableWidget(0, 5, this);
    clips_->setHorizontalHeaderLabels({QStringLiteral("Clip"), QStringLiteral("First frame"), QStringLiteral("Frames"), QStringLiteral("FPS"),
                                       QStringLiteral("Loop")});
    clips_->horizontalHeader()->setStretchLastSection(true);
    root->addWidget(clips_, 1);
    auto add_clip = [this](const QString& name, int first, int count) {
        const int r = clips_->rowCount();
        clips_->insertRow(r);
        clips_->setItem(r, 0, new QTableWidgetItem(name));
        clips_->setItem(r, 1, new QTableWidgetItem(QString::number(first)));
        clips_->setItem(r, 2, new QTableWidgetItem(QString::number(count)));
        clips_->setItem(r, 3, new QTableWidgetItem(QStringLiteral("8")));
        auto* loop = new QTableWidgetItem();
        loop->setCheckState(Qt::Checked);
        clips_->setItem(r, 4, loop);
    };
    auto update_info = [this]() {
        SpriteSheetLayout L{image_size_.width(), image_size_.height(), fw_->value(), fh_->value(), spacing_->value(), margin_->value()};
        info_->setText(QStringLiteral("%1 columns × %2 rows = %3 frames, numbered left to right, top to bottom from 0")
                           .arg(L.columns()).arg(L.rows()).arg(L.columns() * L.rows()));
    };
    for (QSpinBox* s : {fw_, fh_, spacing_, margin_}) connect(s, &QSpinBox::valueChanged, this, update_info);
    update_info();
    {
        SpriteSheetLayout L{image_size_.width(), image_size_.height(), fw_->value(), fh_->value(), 0, 0};
        add_clip(QStringLiteral("default"), 0, std::max(1, L.columns() * L.rows()));
    }
    auto* clip_btns = new QHBoxLayout();
    auto* add = new QPushButton(QStringLiteral("Add clip"), this);
    auto* remove = new QPushButton(QStringLiteral("Remove clip"), this);
    connect(add, &QPushButton::clicked, this, [add_clip, this]() { add_clip(QStringLiteral("clip_%1").arg(clips_->rowCount() + 1), 0, 1); });
    connect(remove, &QPushButton::clicked, this, [this]() {
        if (clips_->currentRow() >= 0) clips_->removeRow(clips_->currentRow());
    });
    clip_btns->addWidget(add);
    clip_btns->addWidget(remove);
    clip_btns->addStretch(1);
    root->addLayout(clip_btns);
    auto* out_row = new QHBoxLayout();
    auto* out_lbl = new QLabel(QStringLiteral("Save as"), this);
    out_row->addWidget(out_lbl);
    out_ = new QLineEdit(targets_.godot_out, this);
    out_row->addWidget(out_, 1);
    auto* browse = new QPushButton(QStringLiteral("Choose…"), this);
    out_row->addWidget(browse);
    root->addLayout(out_row);
    auto* save = new QPushButton(QStringLiteral("Write"), this);
    save->setProperty("variant", QStringLiteral("primary"));
    root->addWidget(save, 0, Qt::AlignRight);

    const QString sheet_dir = QString::fromStdWString(std::filesystem::path(targets_.sheet_path).parent_path().wstring());
    auto sync_target = [=, this](int t) {
        if (t == 0) {
            explain->setText(QStringLiteral("A .tres you can drop onto an AnimatedSprite2D. Texture: %1").arg(texture_res_path_));
            out_lbl->setText(QStringLiteral("Save as"));
            out_->setText(targets_.godot_out);
            save->setText(QStringLiteral("Write .tres"));
        } else if (t == 1) {
            explain->setText(QStringLiteral("Slices the sheet into sprites in its .meta (Sprite Mode: Multiple, point filter, no compression) and writes "
                                            "one AnimationClip per clip. Drag a clip onto a GameObject with a SpriteRenderer. If the sheet isn't in that "
                                            "folder yet it is copied there; an existing .meta keeps its GUID."));
            out_lbl->setText(QStringLiteral("Into folder"));
            out_->setText(QString::fromStdWString(targets_.unity_dir.empty() ? std::filesystem::path(targets_.sheet_path).parent_path().wstring()
                                                                             : targets_.unity_dir));
            save->setText(QStringLiteral("Write for Unity"));
        } else {
            explain->setText(QStringLiteral("Writes a .paper2dsprites file next to the sheet. Import it into the Content Browser (Paper2D plugin on): "
                                            "every frame becomes a Sprite named <clip>_00, _01…; select a clip's sprites and choose "
                                            "“Create Flipbook”."));
            out_lbl->setText(QStringLiteral("Into folder"));
            out_->setText(QString::fromStdWString(targets_.unreal_dir.empty() ? std::filesystem::path(targets_.sheet_path).parent_path().wstring()
                                                                              : targets_.unreal_dir));
            save->setText(QStringLiteral("Write for Unreal"));
        }
        save->setEnabled(t == 0 || targets_.engines_allowed);
    };
    connect(target_, &QComboBox::currentIndexChanged, this, sync_target);
    sync_target(0);
    connect(browse, &QPushButton::clicked, this, [this, sheet_dir]() {
        const QString d = target_->currentIndex() == 0
                              ? QFileDialog::getSaveFileName(this, QStringLiteral("Save SpriteFrames"), out_->text(), QStringLiteral("Godot resource (*.tres)"))
                              : QFileDialog::getExistingDirectory(this, QStringLiteral("Into folder"), out_->text().isEmpty() ? sheet_dir : out_->text());
        if (!d.isEmpty()) out_->setText(QDir::toNativeSeparators(d));
    });
    connect(save, &QPushButton::clicked, this, [this]() {
        if (write()) accept();
    });
}

bool SpriteFramesDialog::write() {
    SpriteSheetLayout L{image_size_.width(), image_size_.height(), fw_->value(), fh_->value(), spacing_->value(), margin_->value()};
    std::vector<SpriteClip> clips;
    for (int r = 0; r < clips_->rowCount(); ++r) {
        SpriteClip c;
        c.name = clips_->item(r, 0) ? clips_->item(r, 0)->text().trimmed().toStdString() : "clip";
        c.first_frame = clips_->item(r, 1) ? clips_->item(r, 1)->text().toInt() : 0;
        c.frame_count = clips_->item(r, 2) ? clips_->item(r, 2)->text().toInt() : 1;
        c.fps = clips_->item(r, 3) ? clips_->item(r, 3)->text().toDouble() : 8.0;
        c.loop = clips_->item(r, 4) && clips_->item(r, 4)->checkState() == Qt::Checked;
        if (c.fps <= 0) c.fps = 8.0;
        clips.push_back(c);
    }
    std::string err;
    namespace fs = std::filesystem;
    const int t = target_->currentIndex();
    if (t == 0) {
        const std::string tres = godotSpriteFramesTres(texture_res_path_.toStdString(), L, clips, &err);
        if (tres.empty() || !platform::atomicWriteFile(QDir::toNativeSeparators(out_->text()).toStdWString(), tres, &err)) {
            info_->setText(QString::fromStdString(err));
            return false;
        }
        written_ = out_->text();
        return true;
    }
    // Unity / Unreal: the sheet has to sit in the chosen folder.
    const fs::path dir(QDir::toNativeSeparators(out_->text().trimmed()).toStdWString());
    const fs::path src(targets_.sheet_path);
    std::error_code ec;
    if (dir.empty() || !fs::is_directory(dir, ec)) {
        info_->setText(QStringLiteral("Choose an existing folder."));
        return false;
    }
    fs::path sheet = dir / src.filename();
    if (!fs::equivalent(src.parent_path(), dir, ec)) {
        if (!fs::exists(sheet, ec)) fs::copy_file(src, sheet, ec);
        if (ec) {
            info_->setText(QStringLiteral("Could not copy the sheet: %1").arg(QString::fromStdString(ec.message())));
            return false;
        }
    }
    if (t == 1) {
        std::string existing;
        {
            QFile mf(QString::fromStdWString(sheet.wstring() + L".meta"));
            if (mf.open(QIODevice::ReadOnly)) existing = mf.readAll().toStdString();
        }
        auto ex = unitySpriteSheetExport(sheet.stem().string(), L, clips, existing, 100, &err);
        if (!ex) {
            info_->setText(QString::fromStdString(err));
            return false;
        }
        if (!platform::atomicWriteFile(sheet.wstring() + L".meta", ex->meta, &err)) {
            info_->setText(QString::fromStdString(err));
            return false;
        }
        for (const auto& [name, yaml] : ex->clips) {
            if (!platform::atomicWriteFile((dir / platform::utf8ToWide(name)).wstring(), yaml, &err)) {
                info_->setText(QString::fromStdString(err));
                return false;
            }
        }
        written_ = QString::fromStdWString(dir.wstring());
        return true;
    }
    const std::string json = paper2dSpriteSheetJson(platform::wideToUtf8(sheet.filename().wstring()), L, clips, &err);
    const fs::path out = dir / (sheet.stem().wstring() + L".paper2dsprites");
    if (json.empty() || !platform::atomicWriteFile(out.wstring(), json, &err)) {
        info_->setText(QString::fromStdString(err));
        return false;
    }
    written_ = QString::fromStdWString(out.wstring());
    return true;
}

}  // namespace iao::ui
