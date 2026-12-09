#include <new>
#include "ui/quick_look.hpp"
#include "ui/prompt_dialogs.hpp"

#include "core/blend_loader.hpp"

#include "core/thumbnail_pipeline.hpp"
#include "platform/windows_platform.hpp"
#include "ui/icons.hpp"

#include <QBuffer>
#include <QCloseEvent>
#include <QFile>
#include <QHBoxLayout>
#include <QImageReader>
#include <QSignalBlocker>
#include <QRegularExpression>
#include <QComboBox>
#include <QFileDialog>
#include <QSettings>
#include <QLocale>
#include "core/model_render.hpp"
#include "core/extra_formats.hpp"
#include <filesystem>
#include <QKeyEvent>
#include <QLabel>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSpinBox>
#include <QCheckBox>
#include <QSlider>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <thread>

namespace iao::ui {

namespace {
constexpr int kMaxPreviewSide = 4096;
constexpr qint64 kMaxGifBytes = 64LL * 1024 * 1024;
constexpr int kMaxGifFrames = 600;
constexpr qint64 kMaxGifPixelBytes = 512LL * 1024 * 1024;
constexpr int kZoomSteps[] = {1, 2, 3, 4, 6, 8, 12, 16};
}  // namespace

static QuickLookFrames decodeForQuickLookUnguarded(const std::wstring& path);
// Entry point used from worker threads: an exception escaping a thread ends the whole app, so a damaged or enormous
// file must turn into an ordinary failure here.
QuickLookFrames decodeForQuickLook(const std::wstring& path) {
    try {
        return decodeForQuickLookUnguarded(path);
    } catch (const std::bad_alloc&) {
        QuickLookFrames f;
        f.error = "Not enough memory to open this file (it may be damaged or extremely large).";
        return f;
    } catch (const std::exception& ex) {
        QuickLookFrames f;
        f.error = std::string("Could not read this file: ") + ex.what();
        return f;
    } catch (...) {
        QuickLookFrames f;
        f.error = "Could not read this file.";
        return f;
    }
}
static QuickLookFrames decodeForQuickLookUnguarded(const std::wstring& path) {
    QuickLookFrames out;
    // Aseprite: every frame with its own duration.
    {
        std::wstring ext = std::filesystem::path(path).extension().wstring();
        std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
        if (ext == L".ase" || ext == L".aseprite") {
            QFile f(QString::fromStdWString(platform::toExtendedPath(path)));
            if (f.open(QIODevice::ReadOnly) && f.size() < 256LL * 1024 * 1024) {
                std::string err;
                std::vector<int> durations;
                out.frames = decodeAseprite(f.readAll(), &durations, &err);
                if (out.frames.empty()) {
                    out.error = err;
                    return out;
                }
                out.orig_width = static_cast<std::uint32_t>(out.frames.front().width());
                out.orig_height = static_cast<std::uint32_t>(out.frames.front().height());
                if (out.frames.size() > 1) out.delays_ms = durations;
                return out;
            }
        }
    }
    // 3D models: a 24-frame turntable played by the same frame player as animated GIFs.
    if (isModelExtension(std::filesystem::path(path).extension().wstring())) {
        ModelGeometry g;
        ModelInfo info;
        std::string err;
        if (!loadModel(path, &info, &g, &err, 250000) || g.indices.empty()) {
            if (const QImage thumb = blendEmbeddedThumbnail(path); !thumb.isNull()) {  // .blend without a readable mesh
                out.frames.push_back(thumb.scaled(thumb.size() * 3, Qt::KeepAspectRatio, Qt::SmoothTransformation));
                out.model_summary = QStringLiteral("%1 · preview saved by Blender (%2)")
                                        .arg(QString::fromStdString(info.format.empty() ? std::string("Blender") : info.format),
                                             QString::fromStdString(err));
                return out;
            }
            out.error = err.empty() ? "The model has no triangles to draw" : err;
            return out;
        }
        ModelRenderOptions o;
        o.size_px = 560;
        o.wireframe = QSettings().value(QStringLiteral("quicklook/wireframe"), false).toBool();
        if (QSettings().value(QStringLiteral("quicklook/uv"), false).toBool()) {
            QImage uv = renderUvLayout(g, 560);
            if (!uv.isNull()) {
                out.frames.push_back(uv);
                out.model_summary = QStringLiteral("UV layout · %1 triangles").arg(QLocale().toString(info.triangles));
                return out;
            }
        }
        for (int f = 0; f < 24; ++f) {
            o.yaw_deg = -35.0f + 15.0f * static_cast<float>(f);
            out.frames.push_back(renderModel(g, o));
            out.delays_ms.push_back(80);
        }
        out.orig_width = 0;
        out.orig_height = 0;
        out.model_summary = QStringLiteral("%1 · %2 triangles · %3 material(s)%4%5")
                                .arg(QString::fromStdString(info.format))
                                .arg(QLocale().toString(info.triangles))
                                .arg(info.materials)
                                .arg(info.has_skin ? QStringLiteral(" · rigged (%1 bones)").arg(info.bones) : QString())
                                .arg(info.animations ? QStringLiteral(" · %1 animation(s)").arg(info.animations) : QString());
        return out;
    }
    // Animated GIFs: decode every frame through the explicit "gif" handler (no content sniffing).
    {
        QFile f(QString::fromStdWString(platform::toExtendedPath(path)));
        if (f.open(QIODevice::ReadOnly)) {
            const QByteArray head = f.peek(6);
            if (head.startsWith("GIF87a") || head.startsWith("GIF89a")) {
                if (f.size() > kMaxGifBytes) {
                    out.error = "GIF is too large to preview";
                    return out;
                }
                QByteArray bytes = f.readAll();
                QBuffer buf(&bytes);
                buf.open(QIODevice::ReadOnly);
                QImageReader reader(&buf, "gif");
                reader.setDecideFormatFromContent(false);
                const QSize sz = reader.size();
                if (sz.isValid() && (sz.width() > kMaxPreviewSide || sz.height() > kMaxPreviewSide)) {
                    out.error = "GIF dimensions exceed preview limits";
                    return out;
                }
                qint64 pixel_bytes = 0;
                while (static_cast<int>(out.frames.size()) < kMaxGifFrames) {
                    QImage frame = reader.read();
                    if (frame.isNull()) break;
                    pixel_bytes += frame.sizeInBytes();
                    if (pixel_bytes > kMaxGifPixelBytes) break;
                    out.frames.push_back(frame.convertToFormat(QImage::Format_ARGB32_Premultiplied));
                    const int d = reader.nextImageDelay();
                    out.delays_ms.push_back(d >= 20 ? d : 100);
                    if (!reader.canRead()) break;
                }
                if (!out.frames.empty()) {
                    out.orig_width = static_cast<std::uint32_t>(out.frames.front().width());
                    out.orig_height = static_cast<std::uint32_t>(out.frames.front().height());
                    if (out.frames.size() == 1) out.delays_ms.clear();
                    return out;
                }
                out.frames.clear();
                out.delays_ms.clear();
            }
        }
    }
    ThumbnailRequest req;
    req.path = path;
    req.bucket_px = kMaxPreviewSide;
    if (auto id = platform::queryFileIdentity(path)) {
        req.identity = *id;
        req.size_bytes = id->size_bytes;
    }
    auto item = ThumbnailPipeline::decodeThumbnailSafe(req);
    if (item.decode_failed || item.image.isNull()) {
        out.error = item.error_text.empty() ? "Cannot decode image" : item.error_text;
        return out;
    }
    out.orig_width = item.orig_width;
    out.orig_height = item.orig_height;
    out.frames.push_back(std::move(item.image));
    return out;
}

std::vector<QImage> sliceSpriteSheet(const QImage& sheet, int frame_w, int frame_h, int spacing, int margin) {
    std::vector<QImage> frames;
    if (sheet.isNull() || frame_w <= 0 || frame_h <= 0) return frames;
    const int step_x = frame_w + std::max(0, spacing);
    const int step_y = frame_h + std::max(0, spacing);
    for (int y = std::max(0, margin); y + frame_h <= sheet.height(); y += step_y) {
        for (int x = std::max(0, margin); x + frame_w <= sheet.width(); x += step_x) {
            frames.push_back(sheet.copy(x, y, frame_w, frame_h));
            if (frames.size() >= 4096) return frames;
        }
    }
    // Trailing empty cells (partially filled last row) would show as blank frames.
    auto isEmpty = [](const QImage& f) {
        if (!f.hasAlphaChannel()) return false;
        const QImage a = f.convertToFormat(QImage::Format_ARGB32);
        for (int y = 0; y < a.height(); ++y) {
            const QRgb* row = reinterpret_cast<const QRgb*>(a.constScanLine(y));
            for (int x = 0; x < a.width(); ++x) {
                if (qAlpha(row[x]) != 0) return false;
            }
        }
        return true;
    };
    while (frames.size() > 1 && isEmpty(frames.back())) frames.pop_back();
    return frames;
}

QSize guessFrameSize(const QImage& sheet) {
    if (sheet.isNull()) return {};
    const int w = sheet.width();
    const int h = sheet.height();
    if (w > h && h > 0 && w % h == 0) return {h, h};  // horizontal strip of square frames
    if (h > w && w > 0 && h % w == 0) return {w, w};  // vertical strip
    for (int cell : {64, 48, 32, 24, 16}) {          // common grid sizes
        if (w % cell == 0 && h % cell == 0 && w / cell >= 2) return {cell, cell};
    }
    return {w, h};
}

// ---------------------------------------------------------------------------------------------------------
// Canvas
// ---------------------------------------------------------------------------------------------------------
QuickLookCanvas::QuickLookCanvas(QWidget* parent) : QWidget(parent) {
    setMinimumSize(320, 240);
    setFocusPolicy(Qt::NoFocus);
    setMouseTracking(false);
    connect(&timer_, &QTimer::timeout, this, &QuickLookCanvas::advance);
}

void QuickLookCanvas::setTokens(const ThemeTokens& tokens) {
    tokens_ = tokens;
    update();
}

void QuickLookCanvas::setFrames(std::vector<QImage> frames, std::vector<int> delays_ms) {
    frames_ = std::move(frames);
    delays_ = std::move(delays_ms);
    frame_ = 0;
    message_.clear();
    pan_ = {};
    if (frames_.size() <= 1) setPlaying(false);
    emit frameChanged(frame_, frameCount());
    update();
}

void QuickLookCanvas::clear(const QString& message) {
    frames_.clear();
    delays_.clear();
    frame_ = 0;
    message_ = message;
    setPlaying(false);
    update();
}

const QImage& QuickLookCanvas::currentImage() const {
    static const QImage kEmpty;
    if (frames_.empty()) return kEmpty;
    return frames_[static_cast<std::size_t>(std::clamp(frame_, 0, frameCount() - 1))];
}

void QuickLookCanvas::setZoom(int zoom) {
    zoom_ = std::clamp(zoom, 0, 16);
    pan_ = {};
    emit zoomChanged(zoom_);
    update();
}

void QuickLookCanvas::setBackground(Background bg) {
    bg_ = bg;
    update();
}

void QuickLookCanvas::setFps(int fps) {
    fps_ = std::clamp(fps, 1, 60);
    if (playing_ && delays_.empty()) timer_.start(1000 / fps_);
}

void QuickLookCanvas::setPlaying(bool playing) {
    playing_ = playing && frames_.size() > 1;
    if (!playing_) {
        timer_.stop();
        return;
    }
    const int interval = delays_.empty() ? 1000 / fps_ : delays_[static_cast<std::size_t>(frame_) % delays_.size()];
    timer_.start(interval);
}

void QuickLookCanvas::setFrame(int index) {
    if (frames_.empty()) return;
    frame_ = std::clamp(index, 0, frameCount() - 1);
    emit frameChanged(frame_, frameCount());
    update();
}

void QuickLookCanvas::advance() {
    if (frames_.size() <= 1) return;
    if (!loop_ && frame_ + 1 >= frameCount()) {  // play once, then hold the last frame
        setPlaying(false);
        emit frameChanged(frame_, frameCount());
        return;
    }
    frame_ = (frame_ + 1) % frameCount();
    if (!delays_.empty()) timer_.start(delays_[static_cast<std::size_t>(frame_) % delays_.size()]);
    emit frameChanged(frame_, frameCount());
    update();
}

void QuickLookCanvas::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const QRectF r = rect();
    switch (bg_) {
        case Background::Checker:
            drawCheckerboard(&p, r, QColor(tokens_.checker_a.isEmpty() ? QStringLiteral("#2a2d33") : tokens_.checker_a),
                             QColor(tokens_.checker_b.isEmpty() ? QStringLiteral("#22252a") : tokens_.checker_b), 12);
            break;
        case Background::Dark: p.fillRect(r, QColor(18, 18, 20)); break;
        case Background::Light: p.fillRect(r, QColor(240, 240, 236)); break;
        case Background::Custom: p.fillRect(r, custom_bg_); break;
        case Background::Scene:
            if (!scene_.isNull()) {
                // Fill the window with the screenshot at its own pixel scale (cropped, centred).
                const QSizeF sz = QSizeF(scene_.size()).scaled(r.size(), Qt::KeepAspectRatioByExpanding);
                p.setRenderHint(QPainter::SmoothPixmapTransform, false);
                p.drawImage(QRectF(r.center().x() - sz.width() / 2, r.center().y() - sz.height() / 2, sz.width(), sz.height()), scene_);
            } else {
                p.fillRect(r, QColor(18, 18, 20));
            }
            break;
    }
    const QImage& img = currentImage();
    if (img.isNull()) {
        p.setPen(QColor(tokens_.text_muted.isEmpty() ? QStringLiteral("#9aa0a6") : tokens_.text_muted));
        p.drawText(r, Qt::AlignCenter, message_.isEmpty() ? QStringLiteral("Loading…") : message_);
        return;
    }
    double scale = 1.0;
    if (zoom_ <= 0) {
        const double fit = std::min((r.width() - 32) / img.width(), (r.height() - 32) / img.height());
        // Pixel art reads best at integer scales; fall back to fractional only when shrinking.
        scale = fit >= 1.0 ? std::floor(fit) : fit;
    } else {
        scale = zoom_;
    }
    const QSizeF dst_sz(img.width() * scale, img.height() * scale);
    const QPointF top_left(r.center().x() - dst_sz.width() / 2 + pan_.x(), r.center().y() - dst_sz.height() / 2 + pan_.y());
    p.setRenderHint(QPainter::SmoothPixmapTransform, scale < 1.0);  // nearest-neighbour when enlarging
    p.drawImage(QRectF(top_left, dst_sz), img);
}

void QuickLookCanvas::wheelEvent(QWheelEvent* e) {
    const int dir = e->angleDelta().y() > 0 ? 1 : -1;
    int cur = zoom_;
    if (cur <= 0) {
        const QImage& img = currentImage();
        cur = img.isNull() ? 1 : std::max(1, static_cast<int>(std::floor(std::min(
                                             (width() - 32.0) / img.width(), (height() - 32.0) / img.height()))));
    }
    const auto* it = std::find(std::begin(kZoomSteps), std::end(kZoomSteps), cur);
    std::ptrdiff_t idx = (it == std::end(kZoomSteps)) ? 0 : (it - std::begin(kZoomSteps));
    idx = std::clamp<std::ptrdiff_t>(idx + dir, 0, static_cast<std::ptrdiff_t>(std::size(kZoomSteps)) - 1);
    setZoom(kZoomSteps[idx]);
    e->accept();
}

void QuickLookCanvas::mousePressEvent(QMouseEvent* e) {
    if (e->button() == Qt::LeftButton) {
        dragging_ = true;
        drag_origin_ = e->position().toPoint();
        setCursor(Qt::ClosedHandCursor);
    }
}

void QuickLookCanvas::mouseMoveEvent(QMouseEvent* e) {
    if (!dragging_) return;
    const QPoint now = e->position().toPoint();
    pan_ += QPointF(now - drag_origin_);
    drag_origin_ = now;
    update();
}

void QuickLookCanvas::mouseReleaseEvent(QMouseEvent*) {
    dragging_ = false;
    unsetCursor();
}

// ---------------------------------------------------------------------------------------------------------
// Dialog
// ---------------------------------------------------------------------------------------------------------
QuickLookDialog::QuickLookDialog(QWidget* parent) : QDialog(parent) {
    setObjectName(QStringLiteral("QuickLook"));
    setWindowTitle(QStringLiteral("Quick Look"));
    setModal(false);
    resize(960, 720);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto* top = new QWidget(this);
    top->setObjectName(QStringLiteral("QuickLookBar"));
    auto* tl = new QHBoxLayout(top);
    tl->setContentsMargins(12, 8, 12, 8);
    tl->setSpacing(6);
    title_ = new QLabel(top);
    QFont tf = title_->font();
    tf.setWeight(QFont::DemiBold);
    title_->setFont(tf);
    info_ = new QLabel(top);
    info_->setProperty("role", QStringLiteral("muted"));
    tl->addWidget(title_);
    tl->addSpacing(8);
    tl->addWidget(info_, 1);

    auto mkBtn = [&](const QString& text, const QString& tip) {
        auto* b = new QPushButton(text, top);
        b->setToolTip(tip);
        b->setFocusPolicy(Qt::NoFocus);
        b->setCheckable(true);
        tl->addWidget(b);
        return b;
    };
    btn_fit_ = mkBtn(QStringLiteral("Fit"), QStringLiteral("Fit to window (0)"));
    btn_1x_ = mkBtn(QStringLiteral("1×"), QStringLiteral("Actual size (1)"));
    btn_2x_ = mkBtn(QStringLiteral("2×"), QStringLiteral("2× nearest-neighbour (2)"));
    btn_4x_ = mkBtn(QStringLiteral("4×"), QStringLiteral("4× nearest-neighbour (3)"));
    btn_8x_ = mkBtn(QStringLiteral("8×"), QStringLiteral("8× nearest-neighbour (4)"));
    btn_bg_ = new QPushButton(QStringLiteral("Background"), top);
    btn_bg_->setToolTip(QStringLiteral("Cycle background: checker / dark / light / custom (B)"));
    btn_bg_->setFocusPolicy(Qt::NoFocus);
    tl->addWidget(btn_bg_);
    btn_backdrop_ = new QPushButton(QStringLiteral("Game backdrop…"), top);
    btn_backdrop_->setToolTip(QStringLiteral("Preview the sprite on top of a screenshot of your game"));
    btn_backdrop_->setFocusPolicy(Qt::NoFocus);
    tl->addWidget(btn_backdrop_);
    btn_wire_ = new QPushButton(QStringLiteral("Wireframe"), top);
    btn_wire_->setCheckable(true);
    btn_wire_->setChecked(QSettings().value(QStringLiteral("quicklook/wireframe"), false).toBool());
    btn_wire_->setToolTip(QStringLiteral("3D models: draw the triangle edges (W)"));
    btn_wire_->setFocusPolicy(Qt::NoFocus);
    tl->addWidget(btn_wire_);
    btn_uv_ = new QPushButton(QStringLiteral("UV"), top);
    btn_uv_->setCheckable(true);
    btn_uv_->setChecked(QSettings().value(QStringLiteral("quicklook/uv"), false).toBool());
    btn_uv_->setToolTip(QStringLiteral("3D models: show the texture (UV) layout (U)"));
    btn_uv_->setFocusPolicy(Qt::NoFocus);
    tl->addWidget(btn_uv_);
    btn_sheet_ = mkBtn(QStringLiteral("Sprite sheet"), QStringLiteral("Animate as a sprite sheet (A)"));
    root->addWidget(top);

    sheet_bar_ = new QWidget(this);
    sheet_bar_->setObjectName(QStringLiteral("QuickLookSheetBar"));
    auto* sl = new QHBoxLayout(sheet_bar_);
    sl->setContentsMargins(12, 4, 12, 6);
    sl->setSpacing(6);
    btn_play_ = new QToolButton(sheet_bar_);
    btn_play_->setToolTip(QStringLiteral("Play / pause (P)"));
    btn_play_->setFocusPolicy(Qt::NoFocus);
    auto mkSpin = [&](const QString& label, int lo, int hi, int val) {
        auto* l = new QLabel(label, sheet_bar_);
        auto* s = new QSpinBox(sheet_bar_);
        s->setRange(lo, hi);
        s->setValue(val);
        s->setFocusPolicy(Qt::ClickFocus);
        sl->addWidget(l);
        sl->addWidget(s);
        return s;
    };
    sl->addWidget(btn_play_);
    spin_fw_ = mkSpin(QStringLiteral("Frame W"), 1, 4096, 32);
    spin_fh_ = mkSpin(QStringLiteral("H"), 1, 4096, 32);
    spin_gap_ = mkSpin(QStringLiteral("Gap"), 0, 512, 0);
    spin_gap_->setToolTip(QStringLiteral("Spacing between frames in the sheet, in pixels"));
    spin_margin_ = mkSpin(QStringLiteral("Margin"), 0, 512, 0);
    spin_margin_->setToolTip(QStringLiteral("Empty border around the whole sheet, in pixels"));
    spin_fps_ = mkSpin(QStringLiteral("FPS"), 1, 60, 8);
    chk_loop_ = new QCheckBox(QStringLiteral("Loop"), sheet_bar_);
    chk_loop_->setChecked(true);
    chk_loop_->setFocusPolicy(Qt::NoFocus);
    sl->addWidget(chk_loop_);
    clip_combo_ = new QComboBox(sheet_bar_);
    clip_combo_->setAccessibleName(QStringLiteral("Animation clip"));
    clip_combo_->setFocusPolicy(Qt::ClickFocus);
    sl->addWidget(clip_combo_);
    btn_save_clip_ = new QPushButton(QStringLiteral("Save clip…"), sheet_bar_);
    btn_save_clip_->setFocusPolicy(Qt::NoFocus);
    sl->addWidget(btn_save_clip_);
    frame_lbl_ = new QLabel(sheet_bar_);
    frame_lbl_->setProperty("role", QStringLiteral("muted"));
    sl->addSpacing(8);
    scrub_ = new QSlider(Qt::Horizontal, sheet_bar_);
    scrub_->setRange(0, 0);
    scrub_->setMinimumWidth(140);
    scrub_->setFocusPolicy(Qt::NoFocus);
    scrub_->setAccessibleName(QStringLiteral("Scrub frames"));
    scrub_->setToolTip(QStringLiteral("Drag to scrub through the frames ( , and . step one frame)"));
    sl->addWidget(scrub_, 1);
    sl->addWidget(frame_lbl_);
    root->addWidget(sheet_bar_);
    sheet_bar_->setVisible(false);

    canvas_ = new QuickLookCanvas(this);
    {
        QSettings st;
        const QString f = st.value(QStringLiteral("quicklook/backdrop")).toString();
        if (!f.isEmpty()) canvas_->setSceneImage(QImage(f));
    }
    root->addWidget(canvas_, 1);

    connect(btn_fit_, &QPushButton::clicked, this, [this]() { canvas_->setZoom(0); });
    connect(btn_1x_, &QPushButton::clicked, this, [this]() { canvas_->setZoom(1); });
    connect(btn_2x_, &QPushButton::clicked, this, [this]() { canvas_->setZoom(2); });
    connect(btn_4x_, &QPushButton::clicked, this, [this]() { canvas_->setZoom(4); });
    connect(btn_8x_, &QPushButton::clicked, this, [this]() { canvas_->setZoom(8); });
    connect(canvas_, &QuickLookCanvas::zoomChanged, this, [this](int z) {
        btn_fit_->setChecked(z == 0);
        btn_1x_->setChecked(z == 1);
        btn_2x_->setChecked(z == 2);
        btn_4x_->setChecked(z == 4);
        btn_8x_->setChecked(z == 8);
    });
    connect(btn_bg_, &QPushButton::clicked, this, [this]() {
        const int count = canvas_->hasScene() ? 5 : 4;
        const int next = (static_cast<int>(canvas_->background()) + 1) % count;
        canvas_->setBackground(static_cast<QuickLookCanvas::Background>(next));
    });
    connect(btn_backdrop_, &QPushButton::clicked, this, [this]() {
        QSettings st;
        const QString start = st.value(QStringLiteral("quicklook/backdrop")).toString();
        const QString f = QFileDialog::getOpenFileName(this, QStringLiteral("Choose a screenshot of your game"), start,
                                                       QStringLiteral("Images (*.png *.jpg *.jpeg *.bmp *.webp)"));
        if (f.isEmpty()) return;
        QImage img(f);
        if (img.isNull()) return;
        st.setValue(QStringLiteral("quicklook/backdrop"), f);
        canvas_->setSceneImage(img);
        canvas_->setBackground(QuickLookCanvas::Background::Scene);
    });
    connect(btn_wire_, &QPushButton::toggled, this, [this](bool on) {
        QSettings().setValue(QStringLiteral("quicklook/wireframe"), on);
        loadCurrent();
    });
    connect(btn_uv_, &QPushButton::toggled, this, [this](bool on) {
        QSettings().setValue(QStringLiteral("quicklook/uv"), on);
        loadCurrent();
    });
    connect(clip_combo_, &QComboBox::currentIndexChanged, this, [this](int) { applyClip(); });
    connect(btn_save_clip_, &QPushButton::clicked, this, [this]() {
        bool ok = false;
        PromptSpec spec;
        spec.title = QStringLiteral("Save clip");
        spec.headline = QStringLiteral("Save an animation clip");
        spec.hint = QStringLiteral("Type a name and a frame range. Frames count from 0, so “walk 0-5” is the first six frames.");
        spec.initial = QStringLiteral("idle 0-3");
        spec.ok_text = QStringLiteral("Save clip");
        spec.icon = QStringLiteral("play");
        const QString range = PromptDialog::ask(this, spec, &ok);
        if (!ok) return;
        const QRegularExpression re(QStringLiteral("^\\s*(\\S+)\\s+(\\d+)\\s*-\\s*(\\d+)\\s*$"));
        const auto m = re.match(range);
        if (!m.hasMatch()) return;
        Clip c;
        c.name = m.captured(1);
        c.first = m.captured(2).toInt();
        c.count = std::max(1, m.captured(3).toInt() - c.first + 1);
        c.fps = spin_fps_->value();
        std::erase_if(clips_, [&](const Clip& x) { return x.name == c.name; });
        clips_.push_back(c);
        saveClips();
        loadClips();
        clip_combo_->setCurrentText(c.name);
    });
    connect(btn_sheet_, &QPushButton::toggled, this, [this](bool) { applySheetMode(); });
    connect(spin_fw_, &QSpinBox::valueChanged, this, [this](int) { applySheetMode(); });
    connect(spin_fh_, &QSpinBox::valueChanged, this, [this](int) { applySheetMode(); });
    connect(spin_fps_, &QSpinBox::valueChanged, this, [this](int v) { canvas_->setFps(v); });
    connect(spin_gap_, &QSpinBox::valueChanged, this, [this](int) { applySheetMode(); });
    connect(spin_margin_, &QSpinBox::valueChanged, this, [this](int) { applySheetMode(); });
    connect(chk_loop_, &QCheckBox::toggled, this, [this](bool on) {
        canvas_->setLoop(on);
        if (on && !canvas_->isPlaying() && canvas_->frameCount() > 1) canvas_->setPlaying(true);
        syncLabels();
    });
    connect(scrub_, &QSlider::sliderPressed, this, [this]() {
        canvas_->setPlaying(false);
        syncLabels();
    });
    connect(scrub_, &QSlider::valueChanged, this, [this](int v) {
        if (v != canvas_->currentFrame()) canvas_->setFrame(v);
    });
    connect(btn_play_, &QToolButton::clicked, this, [this]() {
        canvas_->setPlaying(!canvas_->isPlaying());
        syncLabels();
    });
    connect(canvas_, &QuickLookCanvas::frameChanged, this, [this](int i, int n) {
        frame_lbl_->setText(n > 1 ? QStringLiteral("Frame %1 / %2").arg(i + 1).arg(n) : QString());
        QSignalBlocker sb(scrub_);
        scrub_->setRange(0, std::max(0, n - 1));
        scrub_->setValue(i);
        scrub_->setEnabled(n > 1);
    });
    canvas_->setZoom(0);
    loader_ = std::thread(&QuickLookDialog::loaderLoop, this);
}

QuickLookDialog::~QuickLookDialog() {
    {
        std::lock_guard lk(loader_mutex_);
        loader_stop_ = true;
    }
    loader_cv_.notify_all();
    if (loader_.joinable()) loader_.join();
}

void QuickLookDialog::loaderLoop() {
    std::uint64_t done_epoch = 0;
    while (true) {
        std::wstring path;
        std::uint64_t epoch = 0;
        {
            std::unique_lock lk(loader_mutex_);
            loader_cv_.wait(lk, [&] { return loader_stop_ || loader_epoch_ != done_epoch; });
            if (loader_stop_) return;
            path = loader_path_;
            epoch = loader_epoch_;
        }
        QuickLookFrames frames = decodeForQuickLook(path);
        done_epoch = epoch;
        QMetaObject::invokeMethod(
            this, [this, epoch, frames = std::move(frames)]() mutable { onFramesLoaded(epoch, std::move(frames)); },
            Qt::QueuedConnection);
    }
}

void QuickLookDialog::onFramesLoaded(std::uint64_t epoch, QuickLookFrames frames) {
    if (epoch != requested_epoch_) return;  // superseded by a newer selection
    loading_ = false;
    model_summary_ = frames.model_summary;
    if (frames.frames.empty()) {
        canvas_->clear(QString::fromStdString(frames.error));
        syncLabels();
        return;
    }
    if (frames.frames.size() > 1) {
        gif_frames_ = std::move(frames.frames);
        gif_delays_ = std::move(frames.delays_ms);
    } else {
        still_ = frames.frames.front();
        const QSize guess = guessFrameSize(still_);
        QSignalBlocker b1(spin_fw_);
        QSignalBlocker b2(spin_fh_);
        spin_fw_->setValue(guess.width());
        spin_fh_->setValue(guess.height());
    }
    applySheetMode();
}

void QuickLookDialog::setTokens(const ThemeTokens& tokens) {
    tokens_ = tokens;
    canvas_->setTokens(tokens);
    btn_play_->setIcon(renderIcon(canvas_->isPlaying() ? QStringLiteral("pause") : QStringLiteral("play"), 14,
                                  tokens_.icon_secondary.isEmpty() ? QStringLiteral("#c8ccd2") : tokens_.icon_secondary));
}

void QuickLookDialog::showSequence(std::vector<AssetEntry> sequence, int index) {
    sequence_ = std::move(sequence);
    index_ = std::clamp(index, 0, std::max(0, static_cast<int>(sequence_.size()) - 1));
    loadCurrent();
    if (!isVisible()) show();
    raise();
    activateWindow();
}

void QuickLookDialog::loadCurrent() {
    loadClips();
    if (sequence_.empty()) {
        canvas_->clear(QStringLiteral("Nothing selected"));
        return;
    }
    const AssetEntry& a = sequence_[static_cast<std::size_t>(index_)];
    still_ = QImage{};
    gif_frames_.clear();
    gif_delays_.clear();
    canvas_->clear(a.online_only ? QStringLiteral("Downloading cloud file…") : QStringLiteral("Loading…"));
    loading_ = true;
    syncLabels();
    emit currentAssetChanged(a.id);

    {
        std::lock_guard lk(loader_mutex_);
        loader_path_ = a.path;
        requested_epoch_ = ++loader_epoch_;
    }
    loader_cv_.notify_one();
}

void QuickLookDialog::applySheetMode() {
    const bool is_gif = !gif_frames_.empty();
    const bool sheet = btn_sheet_->isChecked() && !still_.isNull();
    sheet_bar_->setVisible(sheet || is_gif);
    spin_fw_->setEnabled(sheet);
    spin_fh_->setEnabled(sheet);
    spin_fps_->setEnabled(sheet);
    spin_gap_->setEnabled(sheet);
    spin_margin_->setEnabled(sheet);
    if (is_gif) {
        canvas_->setFrames(gif_frames_, gif_delays_);
        canvas_->setLoop(chk_loop_->isChecked());
        canvas_->setPlaying(true);
    } else if (sheet) {
        auto frames = sliceSpriteSheet(still_, spin_fw_->value(), spin_fh_->value(), spin_gap_->value(), spin_margin_->value());
        const int ci = clip_combo_->currentIndex() - 1;  // 0 = "All frames"
        if (ci >= 0 && static_cast<std::size_t>(ci) < clips_.size() && !frames.empty()) {
            const Clip& c = clips_[static_cast<std::size_t>(ci)];
            const int a = std::clamp(c.first, 0, static_cast<int>(frames.size()) - 1);
            const int b = std::clamp(c.first + c.count, a + 1, static_cast<int>(frames.size()));
            frames = std::vector<QImage>(frames.begin() + a, frames.begin() + b);
        }
        canvas_->setFrames(std::move(frames), {});
        canvas_->setFps(spin_fps_->value());
        canvas_->setLoop(chk_loop_->isChecked());
        canvas_->setPlaying(true);
    } else if (!still_.isNull()) {
        canvas_->setFrames({still_}, {});
    }
    syncLabels();
}

void QuickLookDialog::loadClips() {
    clips_.clear();
    QSignalBlocker b(clip_combo_);
    clip_combo_->clear();
    clip_combo_->addItem(QStringLiteral("All frames"));
    if (sequence_.empty()) return;
    QSettings st;
    const QString key = QStringLiteral("clips/") + QString::fromStdWString(sequence_[static_cast<std::size_t>(index_)].path_cf).toUtf8().toHex();
    for (const QString& line : st.value(key).toStringList()) {
        const QStringList f = line.split(QLatin1Char('|'));
        if (f.size() != 6 && f.size() != 8) continue;  // 8 fields since 2.2 (gap, margin)
        Clip c{f[0], f[1].toInt(), f[2].toInt(), f[3].toInt()};
        clips_.push_back(c);
        clip_combo_->addItem(c.name);
    }
}

void QuickLookDialog::saveClips() {
    if (sequence_.empty()) return;
    QSettings st;
    const QString key = QStringLiteral("clips/") + QString::fromStdWString(sequence_[static_cast<std::size_t>(index_)].path_cf).toUtf8().toHex();
    QStringList lines;
    for (const auto& c : clips_)
        lines << QStringLiteral("%1|%2|%3|%4|%5|%6|%7|%8")
                     .arg(c.name).arg(c.first).arg(c.count).arg(c.fps)
                     .arg(spin_fw_->value()).arg(spin_fh_->value()).arg(spin_gap_->value()).arg(spin_margin_->value());
    st.setValue(key, lines);
}

void QuickLookDialog::applyClip() {
    const int ci = clip_combo_->currentIndex() - 1;
    if (ci >= 0 && static_cast<std::size_t>(ci) < clips_.size()) {
        QSignalBlocker b(spin_fps_);
        spin_fps_->setValue(clips_[static_cast<std::size_t>(ci)].fps);
    }
    applySheetMode();
}

void QuickLookDialog::syncLabels() {
    if (sequence_.empty()) return;
    const AssetEntry& a = sequence_[static_cast<std::size_t>(index_)];
    title_->setText(QString::fromStdWString(a.name));
    const std::uint32_t w = a.width.load();
    const std::uint32_t h = a.height.load();
    QString dims = (w > 0 && h > 0) ? QStringLiteral("%1 × %2 px").arg(w).arg(h) : model_summary_;
    info_->setText(QStringLiteral("%1   %2 of %3").arg(dims).arg(index_ + 1).arg(sequence_.size()));
    btn_play_->setIcon(renderIcon(canvas_->isPlaying() ? QStringLiteral("pause") : QStringLiteral("play"), 14,
                                  tokens_.icon_secondary.isEmpty() ? QStringLiteral("#c8ccd2") : tokens_.icon_secondary));
}

void QuickLookDialog::step(int delta) {
    if (sequence_.empty()) return;
    const int n = static_cast<int>(sequence_.size());
    index_ = ((index_ + delta) % n + n) % n;
    loadCurrent();
}

void QuickLookDialog::keyPressEvent(QKeyEvent* e) {
    switch (e->key()) {
        case Qt::Key_Escape:
        case Qt::Key_Space: close(); return;
        case Qt::Key_Left:
        case Qt::Key_Up: step(-1); return;
        case Qt::Key_Right:
        case Qt::Key_Down: step(1); return;
        case Qt::Key_0: canvas_->setZoom(0); return;
        case Qt::Key_1: canvas_->setZoom(1); return;
        case Qt::Key_2: canvas_->setZoom(2); return;
        case Qt::Key_3: canvas_->setZoom(4); return;
        case Qt::Key_4: canvas_->setZoom(8); return;
        case Qt::Key_Plus:
        case Qt::Key_Equal: canvas_->setZoom(std::max(1, canvas_->zoom()) * 2); return;
        case Qt::Key_Minus: canvas_->setZoom(canvas_->zoom() <= 1 ? 0 : canvas_->zoom() / 2); return;
        case Qt::Key_B: btn_bg_->click(); return;
        case Qt::Key_W: btn_wire_->toggle(); return;
        case Qt::Key_U: btn_uv_->toggle(); return;
        case Qt::Key_A: btn_sheet_->toggle(); return;
        case Qt::Key_P: btn_play_->click(); return;
        case Qt::Key_Comma:
        case Qt::Key_Period:
            if (canvas_->frameCount() > 1) {
                canvas_->setPlaying(false);
                canvas_->setFrame(canvas_->currentFrame() + (e->key() == Qt::Key_Comma ? -1 : 1));
                syncLabels();
            }
            return;
        case Qt::Key_L: chk_loop_->toggle(); return;
        default: break;
    }
    QDialog::keyPressEvent(e);
}

void QuickLookDialog::closeEvent(QCloseEvent* e) {
    canvas_->setPlaying(false);
    QDialog::closeEvent(e);
}

}  // namespace iao::ui
