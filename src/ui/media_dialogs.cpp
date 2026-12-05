#include "ui/media_dialogs.hpp"
#include "core/font_preview.hpp"
#include "platform/windows_platform.hpp"

#include <QApplication>
#include <QBuffer>
#include <QSignalBlocker>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QImageReader>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QTableWidget>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <filesystem>
#include <map>

namespace iao::ui {

namespace fs = std::filesystem;

namespace {
QLabel* heading(const QString& t, QWidget* p) {
    auto* l = new QLabel(t, p);
    QFont f = l->font();
    f.setPixelSize(17);
    f.setWeight(QFont::DemiBold);
    l->setFont(f);
    l->setWordWrap(true);
    return l;
}
QLabel* note(const QString& t, QWidget* p) {
    auto* l = new QLabel(t, p);
    l->setProperty("role", QStringLiteral("secondary"));
    l->setWordWrap(true);
    return l;
}
QString fmtTime(double s) {
    return QStringLiteral("%1:%2").arg(int(s) / 60).arg(QString::number(std::fmod(s, 60.0), 'f', 2).rightJustified(5, QLatin1Char('0')));
}
}  // namespace

// ---------------------------------------------------------------- WaveformView
WaveformView::WaveformView(QWidget* parent) : QWidget(parent) {
    setMinimumHeight(140);
    setCursor(Qt::PointingHandCursor);
    setAccessibleName(QStringLiteral("Waveform; click to play from that point"));
}

void WaveformView::setClip(std::shared_ptr<const AudioClip> clip, QColor color) {
    clip_ = std::move(clip);
    color_ = color;
    cache_ = {};
    playhead_ = -1;
    update();
}

void WaveformView::setPlayhead(double s) {
    playhead_ = s;
    update();
}

void WaveformView::resizeEvent(QResizeEvent*) { cache_ = {}; }

void WaveformView::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), palette().base());
    if (!clip_) return;
    if (cache_.size() != size()) cache_ = renderWaveform(*clip_, width(), height(), color_);
    p.drawImage(0, 0, cache_);
    if (playhead_ >= 0 && clip_->seconds() > 0) {
        const int x = static_cast<int>(playhead_ / clip_->seconds() * width());
        p.setPen(QPen(palette().text().color(), 2));
        p.drawLine(x, 0, x, height());
    }
}

void WaveformView::mousePressEvent(QMouseEvent* e) {
    if (clip_ && width() > 0) emit seekRequested(clip_->seconds() * e->position().x() / width());
}

// ---------------------------------------------------------------- AudioPreviewDialog
AudioPreviewDialog::AudioPreviewDialog(std::vector<std::wstring> paths, int index, const ThemeTokens& t, QWidget* parent)
    : QDialog(parent), paths_(std::move(paths)), color_(t.accent.isEmpty() ? QColor(0x5B, 0xC8, 0xFF) : QColor(t.accent)) {
    setWindowTitle(QStringLiteral("Listen"));
    resize(820, 340);
    auto* root = new QVBoxLayout(this);
    title_ = heading(QString(), this);
    root->addWidget(title_);
    info_ = note(QString(), this);
    root->addWidget(info_);
    wave_ = new WaveformView(this);
    root->addWidget(wave_, 1);
    auto* bar = new QHBoxLayout();
    auto* prev = new QPushButton(QStringLiteral("◀ Previous"), this);
    play_ = new QPushButton(QStringLiteral("Play  (Space)"), this);
    play_->setProperty("variant", QStringLiteral("primary"));
    auto* next = new QPushButton(QStringLiteral("Next ▶"), this);
    loop_ = new QCheckBox(QStringLiteral("Loop (L)"), this);
    for (QWidget* w : std::initializer_list<QWidget*>{prev, play_, next, loop_}) w->setFocusPolicy(Qt::NoFocus);
    bar->addWidget(prev);
    bar->addWidget(play_);
    bar->addWidget(next);
    bar->addWidget(loop_);
    bar->addStretch(1);
    bar->addWidget(note(QStringLiteral("←/→ step through the sounds in the current view"), this));
    root->addLayout(bar);
    connect(prev, &QPushButton::clicked, this, [this]() { load(index_ - 1); });
    connect(next, &QPushButton::clicked, this, [this]() { load(index_ + 1); });
    connect(play_, &QPushButton::clicked, this, &AudioPreviewDialog::togglePlay);
    connect(loop_, &QCheckBox::toggled, this, [this]() {
        if (player_.isPlaying()) player_.play(clip_, 0, loop_->isChecked());
    });
    connect(wave_, &WaveformView::seekRequested, this, [this](double s) {
        player_.play(clip_, s, loop_->isChecked());
    });
    tick_.setInterval(30);
    connect(&tick_, &QTimer::timeout, this, [this]() {
        const bool playing = player_.isPlaying();
        wave_->setPlayhead(playing ? player_.positionSeconds() : -1);
        play_->setText(playing ? QStringLiteral("Stop  (Space)") : QStringLiteral("Play  (Space)"));
    });
    tick_.start();
    load(index);
}

AudioPreviewDialog::~AudioPreviewDialog() { player_.stop(); }

void AudioPreviewDialog::load(int index) {
    if (paths_.empty()) return;
    const int n = static_cast<int>(paths_.size());
    index_ = ((index % n) + n) % n;
    player_.stop();
    const std::wstring& path = paths_[static_cast<std::size_t>(index_)];
    auto clip = std::make_shared<AudioClip>();
    std::string err;
    title_->setText(QString::fromStdWString(fs::path(path).filename().wstring()));
    if (!decodeAudio(path, clip.get(), &err)) {
        info_->setText(QString::fromStdString(err));
        clip_.reset();
        wave_->setClip(nullptr, color_);
        return;
    }
    clip_ = clip;
    info_->setText(QStringLiteral("%1 · %2 · %3 Hz · %4 ch   —   %5 of %6")
                       .arg(QString::fromStdString(clip->format), fmtTime(clip->seconds()))
                       .arg(clip->sample_rate)
                       .arg(clip->channels)
                       .arg(index_ + 1)
                       .arg(n));
    wave_->setClip(clip_, color_);
    player_.play(clip_, 0, loop_->isChecked());  // auditioning: start straight away
    emit currentPathChanged(path);
}

void AudioPreviewDialog::togglePlay() {
    if (player_.isPlaying()) {
        player_.stop();
    } else if (clip_) {
        player_.play(clip_, 0, loop_->isChecked());
    }
}

void AudioPreviewDialog::keyPressEvent(QKeyEvent* e) {
    switch (e->key()) {
        case Qt::Key_Space: togglePlay(); return;
        case Qt::Key_Left: load(index_ - 1); return;
        case Qt::Key_Right: load(index_ + 1); return;
        case Qt::Key_L: loop_->toggle(); return;
        default: QDialog::keyPressEvent(e);
    }
}

// ---------------------------------------------------------------- FontPreviewDialog
FontPreviewDialog::FontPreviewDialog(std::wstring path, const ThemeTokens& t, QWidget* parent)
    : QDialog(parent), path_(std::move(path)), ink_(t.text_primary.isEmpty() ? QColor(0xED, 0xED, 0xED) : QColor(t.text_primary)) {
    setWindowTitle(QStringLiteral("Font preview"));
    resize(900, 620);
    auto* root = new QVBoxLayout(this);
    FontInfo fi;
    std::string err;
    readFontInfo(path_, &fi, &err);
    root->addWidget(heading(fi.family.isEmpty() ? QString::fromStdWString(fs::path(path_).filename().wstring())
                                                : QStringLiteral("%1 %2").arg(fi.family, fi.style), this));
    root->addWidget(note(QStringLiteral("Type what your game will show. Characters the font is missing appear as □ and are listed below."), this));
    sample_ = new QLineEdit(QStringLiteral("HP 100/100 • ₹50 · Level 3 — The quick brown fox jumps! 0123456789"), this);
    sample_->setAccessibleName(QStringLiteral("Sample text"));
    root->addWidget(sample_);
    missing_ = new QLabel(this);
    root->addWidget(missing_);
    auto* scroll = new QScrollArea(this);
    view_ = new QLabel(scroll);
    view_->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    scroll->setWidget(view_);
    scroll->setWidgetResizable(true);
    root->addWidget(scroll, 1);
    connect(sample_, &QLineEdit::textChanged, this, &FontPreviewDialog::render);
    render();
}

void FontPreviewDialog::render() {
    const QString text = sample_->text();
    std::vector<std::pair<int, QImage>> rows;
    QString missing;
    int w = 200, h = 10;
    for (int px : {8, 12, 16, 24, 32, 48, 72}) {
        QString miss;
        QImage img = renderFontSample(path_, text, px, ink_, &miss);
        if (miss.size() > missing.size()) missing = miss;
        w = std::max(w, img.width() + 60);
        h += img.height() + 14;
        rows.emplace_back(px, img);
    }
    QImage sheet(w, h, QImage::Format_ARGB32_Premultiplied);
    sheet.fill(Qt::transparent);
    QPainter p(&sheet);
    p.setPen(palette().placeholderText().color());
    int y = 6;
    for (const auto& [px, img] : rows) {
        p.drawText(QRect(0, y, 50, img.height()), Qt::AlignVCenter | Qt::AlignRight, QStringLiteral("%1 px").arg(px));
        p.drawImage(60, y, img);
        y += img.height() + 14;
    }
    p.end();
    view_->setPixmap(QPixmap::fromImage(sheet));
    missing_->setText(missing.isEmpty() ? QStringLiteral("✓ Every character in the sample is available.")
                                        : QStringLiteral("Missing characters: %1").arg(missing));
}

// ---------------------------------------------------------------- ZipBrowserDialog
ZipBrowserDialog::ZipBrowserDialog(std::wstring zip_path, std::wstring default_dest, const ThemeTokens&, QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(QStringLiteral("Browse pack"));
    resize(980, 640);
    auto* root = new QVBoxLayout(this);
    root->addWidget(heading(QString::fromStdWString(fs::path(zip_path).filename().wstring()), this));
    std::string err;
    const bool ok = zip_.open(zip_path, &err);
    root->addWidget(note(ok ? QStringLiteral("Tick what you need and import only that; the archive is never unpacked as a whole.")
                            : QString::fromStdString(err), this));
    auto* split = new QHBoxLayout();
    tree_ = new QTreeWidget(this);
    tree_->setHeaderLabels({QStringLiteral("File"), QStringLiteral("Size")});
    tree_->setAccessibleName(QStringLiteral("Files in the archive"));
    split->addWidget(tree_, 3);
    preview_ = new QLabel(this);
    preview_->setAlignment(Qt::AlignCenter);
    preview_->setMinimumWidth(320);
    split->addWidget(preview_, 2);
    root->addLayout(split, 1);
    std::map<QString, QTreeWidgetItem*> folders;
    std::function<QTreeWidgetItem*(const QString&)> folderItem = [&](const QString& dir) -> QTreeWidgetItem* {
        if (dir.isEmpty()) return nullptr;
        if (auto it = folders.find(dir); it != folders.end()) return it->second;
        const int slash = dir.lastIndexOf(QLatin1Char('/'));
        QTreeWidgetItem* parent_item = folderItem(slash > 0 ? dir.left(slash) : QString());
        auto* item = parent_item ? new QTreeWidgetItem(parent_item) : new QTreeWidgetItem(tree_);
        item->setText(0, dir.mid(slash + 1));
        item->setFlags(item->flags() | Qt::ItemIsAutoTristate | Qt::ItemIsUserCheckable);
        item->setCheckState(0, Qt::Unchecked);
        folders[dir] = item;
        return item;
    };
    int supported = 0;
    for (const auto& e : zip_.entries()) {
        if (e.is_dir) continue;
        QString name = QString::fromStdString(e.name);
        const int slash = name.lastIndexOf(QLatin1Char('/'));
        QTreeWidgetItem* parent_item = folderItem(slash > 0 ? name.left(slash) : QString());
        auto* item = parent_item ? new QTreeWidgetItem(parent_item) : new QTreeWidgetItem(tree_);
        item->setText(0, name.mid(slash + 1));
        item->setText(1, QString::fromStdString(formatByteSize(e.size)));
        item->setData(0, Qt::UserRole, name);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        const bool known = isSupportedImageExtension(name.toStdWString());
        item->setCheckState(0, Qt::Unchecked);
        if (!known) item->setForeground(0, palette().placeholderText());
        supported += known ? 1 : 0;
    }
    tree_->expandToDepth(1);
    tree_->resizeColumnToContents(0);
    auto* row = new QHBoxLayout();
    row->addWidget(new QLabel(QStringLiteral("Import into"), this));
    dest_ = new QLineEdit(QString::fromStdWString(default_dest), this);
    row->addWidget(dest_, 1);
    auto* browse = new QPushButton(QStringLiteral("…"), this);
    browse->setAccessibleName(QStringLiteral("Choose destination folder"));
    connect(browse, &QPushButton::clicked, this, [this]() {
        const QString d = QFileDialog::getExistingDirectory(this, QStringLiteral("Import into"), dest_->text());
        if (!d.isEmpty()) dest_->setText(QDir::toNativeSeparators(d));
    });
    row->addWidget(browse);
    keep_ = new QCheckBox(QStringLiteral("Keep folders"), this);
    keep_->setChecked(true);
    row->addWidget(keep_);
    root->addLayout(row);
    status_ = note(QStringLiteral("%1 files, %2 PixelTrunk can show.").arg(zip_.entries().size()).arg(supported), this);
    auto* btns = new QHBoxLayout();
    btns->addWidget(status_, 1);
    auto* all = new QPushButton(QStringLiteral("Tick all supported"), this);
    auto* cancel = new QPushButton(QStringLiteral("Close"), this);
    auto* imp = new QPushButton(QStringLiteral("Import ticked files"), this);
    imp->setProperty("variant", QStringLiteral("primary"));
    btns->addWidget(all);
    btns->addWidget(cancel);
    btns->addWidget(imp);
    root->addLayout(btns);
    connect(all, &QPushButton::clicked, this, [this]() {
        for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
            const QString n = (*it)->data(0, Qt::UserRole).toString();
            if (!n.isEmpty() && isSupportedImageExtension(n.toStdWString())) (*it)->setCheckState(0, Qt::Checked);
        }
    });
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(tree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* cur) {
        if (cur) showPreview(cur->data(0, Qt::UserRole).toString());
    });
    connect(imp, &QPushButton::clicked, this, [this]() {
        std::vector<std::string> names;
        for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
            const QString n = (*it)->data(0, Qt::UserRole).toString();
            if (!n.isEmpty() && (*it)->checkState(0) == Qt::Checked) names.push_back(n.toStdString());
        }
        if (names.empty()) {
            status_->setText(QStringLiteral("Tick at least one file."));
            return;
        }
        std::vector<std::string> errors;
        written_ = zip_.extract(names, destination(), keep_->isChecked(), &errors);
        if (!errors.empty()) status_->setText(QStringLiteral("%1 imported, %2 skipped: %3").arg(written_.size()).arg(errors.size()).arg(QString::fromStdString(errors.front())));
        if (!written_.empty()) accept();
    });
}

std::wstring ZipBrowserDialog::destination() const { return QDir::toNativeSeparators(dest_->text()).toStdWString(); }

void ZipBrowserDialog::showPreview(const QString& name) {
    preview_->clear();
    if (name.isEmpty()) return;
    const ImageFormat f = parseImageFormat(name.mid(name.lastIndexOf(QLatin1Char('.')) + 1).toStdWString());
    if (f == ImageFormat::Unknown || isNonImageFormat(f)) {
        preview_->setText(isNonImageFormat(f) ? QStringLiteral("Preview after import") : QStringLiteral("Not an asset PixelTrunk shows"));
        return;
    }
    std::string err;
    auto bytes = zip_.read(name.toStdString(), 64ull * 1024 * 1024, &err);
    if (!bytes) {
        preview_->setText(QString::fromStdString(err));
        return;
    }
    QBuffer buf(&*bytes);
    buf.open(QIODevice::ReadOnly);
    QImageReader reader(&buf);
    const QSize sz = reader.size();
    if (sz.isValid() && (sz.width() > 8192 || sz.height() > 8192)) {
        preview_->setText(QStringLiteral("Too large to preview"));
        return;
    }
    QImage img = reader.read();
    if (img.isNull()) {
        preview_->setText(QStringLiteral("Can't preview this file"));
        return;
    }
    const int k = std::max(1, std::min(300 / std::max(1, img.width()), 300 / std::max(1, img.height())));
    if (k > 1) img = img.scaled(img.size() * k, Qt::KeepAspectRatio, Qt::FastTransformation);
    else if (img.width() > 300 || img.height() > 300) img = img.scaled(300, 300, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    preview_->setPixmap(QPixmap::fromImage(img));
    preview_->setToolTip(QStringLiteral("%1 × %2").arg(sz.width()).arg(sz.height()));
}

// ---------------------------------------------------------------- TileCanvas
TileCanvas::TileCanvas(QWidget* parent) : QWidget(parent) {
    map_.assign(static_cast<std::size_t>(cols_ * rows_), -1);
    setMouseTracking(false);
    setAccessibleName(QStringLiteral("Map canvas: left button paints the selected tile, right button erases"));
}

void TileCanvas::setTileset(const QImage& sheet, int tw, int th) {
    tiles_.clear();
    tw_ = std::max(1, tw);
    th_ = std::max(1, th);
    for (int y = 0; y + th_ <= sheet.height(); y += th_)
        for (int x = 0; x + tw_ <= sheet.width(); x += tw_) tiles_.push_back(sheet.copy(x, y, tw_, th_));
    for (int& m : map_) {
        if (m >= static_cast<int>(tiles_.size())) m = -1;
    }
    setMinimumSize(cols_ * tw_ * zoom_, rows_ * th_ * zoom_);
    update();
}

void TileCanvas::setZoom(int z) {
    zoom_ = std::clamp(z, 1, 8);
    setMinimumSize(cols_ * tw_ * zoom_, rows_ * th_ * zoom_);
    update();
}

void TileCanvas::fillAll() {
    std::fill(map_.begin(), map_.end(), selected_);
    update();
}

void TileCanvas::clearAll() {
    std::fill(map_.begin(), map_.end(), -1);
    update();
}

QImage TileCanvas::renderMap() const {
    QImage img(cols_ * tw_, rows_ * th_, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    QPainter p(&img);
    for (int y = 0; y < rows_; ++y)
        for (int x = 0; x < cols_; ++x) {
            const int t = map_[static_cast<std::size_t>(y * cols_ + x)];
            if (t >= 0 && t < static_cast<int>(tiles_.size())) p.drawImage(x * tw_, y * th_, tiles_[static_cast<std::size_t>(t)]);
        }
    return img;
}

void TileCanvas::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), QColor(0x1A, 0x1A, 0x1A));
    p.setRenderHint(QPainter::SmoothPixmapTransform, false);
    p.drawImage(QRect(0, 0, cols_ * tw_ * zoom_, rows_ * th_ * zoom_), renderMap());
    if (grid_) {
        p.setPen(QColor(255, 255, 255, 30));
        for (int x = 0; x <= cols_; ++x) p.drawLine(x * tw_ * zoom_, 0, x * tw_ * zoom_, rows_ * th_ * zoom_);
        for (int y = 0; y <= rows_; ++y) p.drawLine(0, y * th_ * zoom_, cols_ * tw_ * zoom_, y * th_ * zoom_);
    }
}

void TileCanvas::paintAt(const QPoint& pos, Qt::MouseButtons b) {
    const int x = pos.x() / (tw_ * zoom_), y = pos.y() / (th_ * zoom_);
    if (x < 0 || y < 0 || x >= cols_ || y >= rows_) return;
    map_[static_cast<std::size_t>(y * cols_ + x)] = (b & Qt::RightButton) ? -1 : selected_;
    update();
}

void TileCanvas::mousePressEvent(QMouseEvent* e) { paintAt(e->pos(), e->buttons()); }
void TileCanvas::mouseMoveEvent(QMouseEvent* e) { paintAt(e->pos(), e->buttons()); }

// ---------------------------------------------------------------- TilesetCanvasDialog
TilesetCanvasDialog::TilesetCanvasDialog(const QImage& sheet, QSize guess, const ThemeTokens&, QWidget* parent)
    : QDialog(parent), sheet_(sheet.convertToFormat(QImage::Format_ARGB32_Premultiplied)) {
    setWindowTitle(QStringLiteral("Tileset test"));
    resize(1100, 680);
    auto* root = new QHBoxLayout(this);
    auto* left = new QVBoxLayout();
    left->addWidget(heading(QStringLiteral("Paint with the tiles"), this));
    left->addWidget(note(QStringLiteral("Left-click paints, right-click erases. Fill the map with one tile to spot seams."), this));
    auto* form = new QFormLayout();
    tw_ = new QSpinBox(this);
    th_ = new QSpinBox(this);
    tw_->setRange(1, 512);
    th_->setRange(1, 512);
    tw_->setValue(guess.width());
    th_->setValue(guess.height());
    auto* zoom = new QSpinBox(this);
    zoom->setRange(1, 8);
    zoom->setValue(guess.width() <= 16 ? 3 : 2);
    zoom->setSuffix(QStringLiteral("×"));
    auto* grid = new QCheckBox(QStringLiteral("Show grid"), this);
    grid->setChecked(true);
    form->addRow(QStringLiteral("Tile width"), tw_);
    form->addRow(QStringLiteral("Tile height"), th_);
    form->addRow(QStringLiteral("Zoom"), zoom);
    form->addRow(QString(), grid);
    left->addLayout(form);
    palette_ = new QListWidget(this);
    palette_->setViewMode(QListView::IconMode);
    palette_->setIconSize(QSize(40, 40));
    palette_->setResizeMode(QListView::Adjust);
    palette_->setAccessibleName(QStringLiteral("Tile palette"));
    left->addWidget(palette_, 1);
    auto* fill = new QPushButton(QStringLiteral("Fill map with selected tile"), this);
    auto* clear = new QPushButton(QStringLiteral("Clear map"), this);
    auto* save = new QPushButton(QStringLiteral("Save map as PNG…"), this);
    left->addWidget(fill);
    left->addWidget(clear);
    left->addWidget(save);
    root->addLayout(left, 0);
    auto* scroll = new QScrollArea(this);
    canvas_ = new TileCanvas(scroll);
    scroll->setWidget(canvas_);
    root->addWidget(scroll, 1);
    canvas_->setZoom(zoom->value());
    rebuildPalette();
    connect(tw_, &QSpinBox::valueChanged, this, &TilesetCanvasDialog::rebuildPalette);
    connect(th_, &QSpinBox::valueChanged, this, &TilesetCanvasDialog::rebuildPalette);
    connect(zoom, &QSpinBox::valueChanged, canvas_, &TileCanvas::setZoom);
    connect(grid, &QCheckBox::toggled, canvas_, &TileCanvas::setGrid);
    connect(palette_, &QListWidget::currentRowChanged, canvas_, &TileCanvas::setSelectedTile);
    connect(fill, &QPushButton::clicked, canvas_, &TileCanvas::fillAll);
    connect(clear, &QPushButton::clicked, canvas_, &TileCanvas::clearAll);
    connect(save, &QPushButton::clicked, this, [this]() {
        const QString f = QFileDialog::getSaveFileName(this, QStringLiteral("Save map"), QStringLiteral("map_test.png"), QStringLiteral("PNG (*.png)"));
        if (!f.isEmpty()) canvas_->renderMap().save(f, "PNG");
    });
}

void TilesetCanvasDialog::rebuildPalette() {
    canvas_->setTileset(sheet_, tw_->value(), th_->value());
    palette_->clear();
    for (int i = 0; i < canvas_->tileCount(); ++i) {
        const QImage& t = canvas_->tile(i);
        auto* it = new QListWidgetItem(QIcon(QPixmap::fromImage(t.scaled(40, 40, Qt::KeepAspectRatio, Qt::FastTransformation))), QString(), palette_);
        it->setToolTip(QStringLiteral("Tile %1").arg(i));
    }
    if (palette_->count() > 0) palette_->setCurrentRow(0);
}

// ---------------------------------------------------------------- RulesDialog
RulesDialog::RulesDialog(std::vector<OrgRule> rules, std::function<std::pair<int, std::vector<std::wstring>>(const OrgRule&)> preview,
                         std::function<int(const OrgRule&)> apply, const ThemeTokens&, QWidget* parent)
    : QDialog(parent), rules_(std::move(rules)), preview_(std::move(preview)), apply_(std::move(apply)) {
    setWindowTitle(QStringLiteral("Organise with rules"));
    resize(900, 560);
    auto* root = new QHBoxLayout(this);
    auto* left = new QVBoxLayout();
    left->addWidget(heading(QStringLiteral("Rules for this project"), this));
    list_ = new QListWidget(this);
    left->addWidget(list_, 1);
    auto* lb = new QHBoxLayout();
    auto* add = new QPushButton(QStringLiteral("New rule"), this);
    auto* del = new QPushButton(QStringLiteral("Delete"), this);
    lb->addWidget(add);
    lb->addWidget(del);
    left->addLayout(lb);
    root->addLayout(left, 1);
    auto* right = new QVBoxLayout();
    auto* form = new QFormLayout();
    cond_ = new QComboBox(this);
    cond_->addItems({QStringLiteral("Folder path contains"), QStringLiteral("Extension is"), QStringLiteral("File name contains"),
                     QStringLiteral("Type is (image, audio, model, font)")});
    value_ = new QLineEdit(this);
    value_->setPlaceholderText(QStringLiteral("e.g. Footsteps"));
    act_ = new QComboBox(this);
    act_->addItems({QStringLiteral("Add tag"), QStringLiteral("Add to collection")});
    target_ = new QLineEdit(this);
    target_->setPlaceholderText(QStringLiteral("e.g. sfx"));
    form->addRow(QStringLiteral("If"), cond_);
    form->addRow(QStringLiteral("Value"), value_);
    form->addRow(QStringLiteral("Then"), act_);
    form->addRow(QStringLiteral("Tag / collection"), target_);
    right->addLayout(form);
    auto* pv = new QPushButton(QStringLiteral("Preview"), this);
    right->addWidget(pv);
    sample_ = new QPlainTextEdit(this);
    sample_->setReadOnly(true);
    sample_->setPlaceholderText(QStringLiteral("Preview shows how many assets match and a sample of them."));
    right->addWidget(sample_, 1);
    auto* rb = new QHBoxLayout();
    auto* apply_one = new QPushButton(QStringLiteral("Apply this rule"), this);
    auto* apply_all = new QPushButton(QStringLiteral("Apply all rules"), this);
    apply_all->setProperty("variant", QStringLiteral("primary"));
    auto* done = new QPushButton(QStringLiteral("Done"), this);
    rb->addWidget(apply_one);
    rb->addWidget(apply_all);
    rb->addStretch(1);
    rb->addWidget(done);
    right->addLayout(rb);
    root->addLayout(right, 2);

    reloadList();
    auto show = [this](int i) {
        readEditor();
        current_ = i;
        if (i < 0 || static_cast<std::size_t>(i) >= rules_.size()) return;
        const auto& r = rules_[static_cast<std::size_t>(i)];
        QSignalBlocker b1(cond_), b2(act_);
        cond_->setCurrentIndex(static_cast<int>(r.condition));
        value_->setText(QString::fromStdString(r.value));
        act_->setCurrentIndex(static_cast<int>(r.action));
        target_->setText(QString::fromStdString(r.target));
    };
    connect(list_, &QListWidget::currentRowChanged, this, show);
    connect(add, &QPushButton::clicked, this, [this]() {
        readEditor();
        OrgRule r;
        r.value = "Footsteps";
        r.target = "sfx";
        rules_.push_back(r);
        reloadList();
        list_->setCurrentRow(static_cast<int>(rules_.size()) - 1);
    });
    connect(del, &QPushButton::clicked, this, [this]() {
        if (current_ < 0) return;
        rules_.erase(rules_.begin() + current_);
        current_ = -1;
        reloadList();
    });
    connect(pv, &QPushButton::clicked, this, [this]() {
        readEditor();
        if (current_ < 0) return;
        const auto [n, sample] = preview_(rules_[static_cast<std::size_t>(current_)]);
        QString text = QStringLiteral("%1 asset(s) match.\n\n").arg(n);
        for (const auto& s : sample) text += QString::fromStdWString(s) + QLatin1Char('\n');
        if (static_cast<int>(sample.size()) < n) text += QStringLiteral("… and %1 more").arg(n - static_cast<int>(sample.size()));
        sample_->setPlainText(text);
    });
    connect(apply_one, &QPushButton::clicked, this, [this]() {
        readEditor();
        if (current_ < 0) return;
        const int n = apply_(rules_[static_cast<std::size_t>(current_)]);
        sample_->setPlainText(QStringLiteral("Applied: %1 asset(s) updated.").arg(n));
    });
    connect(apply_all, &QPushButton::clicked, this, [this]() {
        readEditor();
        int total = 0;
        for (const auto& r : rules_) total += r.enabled ? apply_(r) : 0;
        sample_->setPlainText(QStringLiteral("Applied %1 rule(s): %2 asset change(s).").arg(rules_.size()).arg(total));
    });
    connect(done, &QPushButton::clicked, this, [this]() {
        readEditor();
        accept();
    });
    if (!rules_.empty()) list_->setCurrentRow(0);
}

void RulesDialog::reloadList() {
    QSignalBlocker b(list_);
    list_->clear();
    for (const auto& r : rules_) list_->addItem(QString::fromStdString(describeOrgRule(r)));
}

void RulesDialog::readEditor() {
    if (current_ < 0 || static_cast<std::size_t>(current_) >= rules_.size()) return;
    auto& r = rules_[static_cast<std::size_t>(current_)];
    r.condition = static_cast<OrgRule::Condition>(cond_->currentIndex());
    r.value = value_->text().trimmed().toStdString();
    r.action = static_cast<OrgRule::Action>(act_->currentIndex());
    r.target = target_->text().trimmed().toStdString();
    if (auto* it = list_->item(current_)) it->setText(QString::fromStdString(describeOrgRule(r)));
}

// ---------------------------------------------------------------- CrossProjectSearchDialog
CrossProjectSearchDialog::CrossProjectSearchDialog(std::vector<CrossProjectRoot> roots, MetadataRepository& repo, const ThemeTokens&,
                                                   QWidget* parent)
    : QDialog(parent), roots_(std::move(roots)), repo_(repo) {
    setWindowTitle(QStringLiteral("Search all projects"));
    resize(960, 600);
    auto* root = new QVBoxLayout(this);
    root->addWidget(heading(QStringLiteral("Search every project"), this));
    root->addWidget(note(QStringLiteral("Finds files by name, #tag or note across all your projects without merging them. "
                                        "Double-click a result to open its project and show it."), this));
    auto* row = new QHBoxLayout();
    query_ = new QLineEdit(this);
    query_->setPlaceholderText(QStringLiteral("e.g. explosion   or   #enemy slime"));
    query_->setAccessibleName(QStringLiteral("Search text"));
    auto* go = new QPushButton(QStringLiteral("Search"), this);
    go->setProperty("variant", QStringLiteral("primary"));
    row->addWidget(query_, 1);
    row->addWidget(go);
    root->addLayout(row);
    table_ = new QTableWidget(0, 4, this);
    table_->setHorizontalHeaderLabels({QStringLiteral("Project"), QStringLiteral("File"), QStringLiteral("Matched"), QStringLiteral("Folder")});
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    root->addWidget(table_, 1);
    status_ = note(QStringLiteral("%1 folders across your projects.").arg(roots_.size()), this);
    root->addWidget(status_);
    connect(go, &QPushButton::clicked, this, &CrossProjectSearchDialog::runSearch);
    connect(query_, &QLineEdit::returnPressed, this, &CrossProjectSearchDialog::runSearch);
    connect(table_, &QTableWidget::cellDoubleClicked, this, [this](int r, int) {
        if (r >= 0 && static_cast<std::size_t>(r) < hits_.size()) {
            emit openRequested(hits_[static_cast<std::size_t>(r)].project_id, hits_[static_cast<std::size_t>(r)].path);
            accept();
        }
    });
}

CrossProjectSearchDialog::~CrossProjectSearchDialog() {
    if (cancel_) cancel_->store(true);
    if (worker_.joinable()) worker_.join();
}

void CrossProjectSearchDialog::runSearch() {
    if (cancel_) cancel_->store(true);
    if (worker_.joinable()) worker_.join();
    cancel_ = std::make_shared<std::atomic<bool>>(false);
    const std::string q = query_->text().trimmed().toStdString();
    if (q.empty()) return;
    status_->setText(QStringLiteral("Searching…"));
    table_->setRowCount(0);
    QPointer<CrossProjectSearchDialog> self(this);
    worker_ = std::thread([self, q, roots = roots_, repo = &repo_, cancel = cancel_]() {
        auto hits = searchAcrossProjects(roots, q, *repo, 500, cancel.get());
        if (cancel->load()) return;
        QMetaObject::invokeMethod(qApp, [self, hits = std::move(hits)]() mutable {
            if (!self) return;
            self->hits_ = std::move(hits);
            self->table_->setRowCount(static_cast<int>(self->hits_.size()));
            for (std::size_t i = 0; i < self->hits_.size(); ++i) {
                const auto& h = self->hits_[i];
                const int r = static_cast<int>(i);
                self->table_->setItem(r, 0, new QTableWidgetItem(QString::fromStdString(h.project_name) + (h.is_source ? QStringLiteral(" · Source") : QString())));
                self->table_->setItem(r, 1, new QTableWidgetItem(QString::fromStdWString(fs::path(h.path).filename().wstring())));
                self->table_->setItem(r, 2, new QTableWidgetItem(QString::fromStdString(h.matched)));
                self->table_->setItem(r, 3, new QTableWidgetItem(QString::fromStdWString(fs::path(h.path).parent_path().wstring())));
            }
            self->table_->resizeColumnsToContents();
            self->status_->setText(QStringLiteral("%1 result(s)%2").arg(self->hits_.size()).arg(self->hits_.size() >= 500 ? QStringLiteral(" (first 500)") : QString()));
        }, Qt::QueuedConnection);
    });
}

// ---------------------------------------------------------------- ImportSummaryDialog
ImportSummaryDialog::ImportSummaryDialog(const ImportSummary& s, const ThemeTokens& t, QWidget* parent) : QDialog(parent) {
    setWindowTitle(QStringLiteral("Import summary"));
    setMinimumWidth(620);
    auto* root = new QVBoxLayout(this);
    root->addWidget(heading(QStringLiteral("Import %1 file(s) into %2").arg(s.new_files + s.conflicts).arg(s.destination), this));
    auto* grid = new QFormLayout();
    grid->addRow(QStringLiteral("New files"), new QLabel(QString::number(s.new_files), this));
    grid->addRow(QStringLiteral("Name clashes"), new QLabel(QString::number(s.conflicts), this));
    if (s.skipped) grid->addRow(QStringLiteral("Not importable"), new QLabel(QString::number(s.skipped), this));
    grid->addRow(QStringLiteral("Size"), new QLabel(QString::fromStdString(formatByteSize(s.bytes)), this));
    auto* free_lbl = new QLabel(QString::fromStdString(formatByteSize(s.free_bytes)), this);
    if (s.free_bytes > 0 && s.free_bytes < s.bytes) {
        free_lbl->setText(free_lbl->text() + QStringLiteral(" — not enough space"));
        free_lbl->setStyleSheet(QStringLiteral("color: %1;").arg(t.danger));
    }
    grid->addRow(QStringLiteral("Free space"), free_lbl);
    root->addLayout(grid);
    if (!s.conflict_pairs.empty()) {
        root->addWidget(note(QStringLiteral("These names already exist in the destination:"), this));
        auto* list = new QListWidget(this);
        for (const auto& [in, existing] : s.conflict_pairs) {
            list->addItem(QStringLiteral("%1   ↔   existing %2").arg(QString::fromStdWString(fs::path(in).filename().wstring()),
                                                                     QString::fromStdWString(fs::path(existing).filename().wstring())));
        }
        list->setMaximumHeight(160);
        root->addWidget(list);
    }
    for (const auto& p : s.problems) root->addWidget(note(QString::fromStdString(p), this));
    auto* btns = new QHBoxLayout();
    btns->addStretch(1);
    auto add = [&](const QString& text, Choice c, bool primary) {
        auto* b = new QPushButton(text, this);
        if (primary) b->setProperty("variant", QStringLiteral("primary"));
        connect(b, &QPushButton::clicked, this, [this, c]() {
            choice_ = c;
            c == Choice::Cancel ? reject() : accept();
        });
        btns->addWidget(b);
    };
    add(QStringLiteral("Cancel"), Choice::Cancel, false);
    if (s.conflicts > 0) {
        add(QStringLiteral("Skip clashes"), Choice::SkipExisting, false);
        add(QStringLiteral("Keep both"), Choice::KeepBoth, true);
    } else {
        add(QStringLiteral("Import"), Choice::KeepBoth, true);
    }
    root->addLayout(btns);
}

}  // namespace iao::ui
