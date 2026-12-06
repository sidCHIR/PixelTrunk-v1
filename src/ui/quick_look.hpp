#pragma once

#include "core/asset_index.hpp"
#include "ui/theme.hpp"

#include <QDialog>
#include <QImage>
#include <QTimer>

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class QLabel;
class QComboBox;
class QPushButton;
class QSpinBox;
class QToolButton;
class QSlider;
class QCheckBox;

namespace iao::ui {

// Decodes a full-resolution still (bounded to 4096 px) or all frames of an animated GIF using the same
// hardened container sniffing / metadata stripping as the thumbnail pipeline.
struct QuickLookFrames {
    std::vector<QImage> frames;
    std::vector<int> delays_ms;  // per frame (GIF), empty for stills
    std::uint32_t orig_width = 0;
    std::uint32_t orig_height = 0;
    std::string error;
    QString model_summary;  // 3D models: format, triangles, materials, rig, animations
};
QuickLookFrames decodeForQuickLook(const std::wstring& path);

// Slices a sprite sheet into frames (row-major), dropping trailing fully transparent cells.
std::vector<QImage> sliceSpriteSheet(const QImage& sheet, int frame_w, int frame_h, int spacing = 0, int margin = 0);
// Best-guess frame size: square cells for horizontal/vertical strips, else the whole image.
QSize guessFrameSize(const QImage& sheet);

class QuickLookCanvas : public QWidget {
    Q_OBJECT
public:
    enum class Background : std::uint8_t { Checker, Dark, Light, Custom, Scene };

    explicit QuickLookCanvas(QWidget* parent = nullptr);
    void setTokens(const ThemeTokens& tokens);
    void setFrames(std::vector<QImage> frames, std::vector<int> delays_ms);
    void clear(const QString& message = {});

    // zoom <= 0 means "fit to window"
    void setZoom(int zoom);
    int zoom() const noexcept { return zoom_; }
    void setBackground(Background bg);
    Background background() const noexcept { return bg_; }
    void setCustomBackground(const QColor& c) { custom_bg_ = c; update(); }
    // B10: a screenshot of the game behind the sprite, so it can be judged at real size in context.
    void setSceneImage(const QImage& img) { scene_ = img; update(); }
    bool hasScene() const noexcept { return !scene_.isNull(); }
    void setPlaying(bool playing);
    bool isPlaying() const noexcept { return playing_; }
    void setFps(int fps);
    int frameCount() const noexcept { return static_cast<int>(frames_.size()); }
    int currentFrame() const noexcept { return frame_; }
    void setFrame(int index);           // N1 scrub: jump to a frame (keeps play state)
    void setLoop(bool loop) { loop_ = loop; }
    bool loops() const noexcept { return loop_; }
    const QImage& currentImage() const;

signals:
    void zoomChanged(int zoom);
    void frameChanged(int index, int count);

protected:
    void paintEvent(QPaintEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;

private:
    void advance();

    ThemeTokens tokens_;
    std::vector<QImage> frames_;
    std::vector<int> delays_;
    int frame_ = 0;
    int zoom_ = 0;
    int fps_ = 8;
    bool playing_ = false;
    bool loop_ = true;
    Background bg_ = Background::Checker;
    QColor custom_bg_ = QColor(40, 60, 40);
    QImage scene_;
    QString message_;
    QPointF pan_;
    QPoint drag_origin_;
    bool dragging_ = false;
    QTimer timer_;
};

class QuickLookDialog : public QDialog {
    Q_OBJECT
public:
    explicit QuickLookDialog(QWidget* parent = nullptr);
    ~QuickLookDialog() override;

    void setTokens(const ThemeTokens& tokens);
    // Shows sequence[index]; Left/Right step through the sequence (the grid's current order).
    void showSequence(std::vector<AssetEntry> sequence, int index);
    int currentIndex() const noexcept { return index_; }
    QuickLookCanvas* canvas() const noexcept { return canvas_; }
    bool isLoading() const noexcept { return loading_; }

signals:
    void currentAssetChanged(iao::AssetId id);

protected:
    void keyPressEvent(QKeyEvent* e) override;
    void closeEvent(QCloseEvent* e) override;

private:
    void loadClips();
    void saveClips();
    void applyClip();
    QComboBox* clip_combo_ = nullptr;
    QPushButton* btn_save_clip_ = nullptr;
    QPushButton* btn_backdrop_ = nullptr;
    QPushButton* btn_wire_ = nullptr;
    QPushButton* btn_uv_ = nullptr;
    // N1: named clips per sprite sheet: name -> (first frame, frame count, fps)
    struct Clip { QString name; int first = 0; int count = 1; int fps = 8; };
    std::vector<Clip> clips_;
    QString model_summary_;
    void loadCurrent();
    void loaderLoop();
    void onFramesLoaded(std::uint64_t epoch, QuickLookFrames frames);
    void step(int delta);
    void applySheetMode();
    void syncLabels();

    ThemeTokens tokens_;
    std::vector<AssetEntry> sequence_;
    int index_ = 0;
    // Single background loader: only the most recent request is decoded; results for superseded requests
    // are dropped. Joined in the destructor, so no decode can outlive the dialog.
    std::thread loader_;
    std::mutex loader_mutex_;
    std::condition_variable loader_cv_;
    std::wstring loader_path_;
    std::uint64_t loader_epoch_ = 0;     // guarded by loader_mutex_
    std::uint64_t requested_epoch_ = 0;  // GUI thread
    bool loader_stop_ = false;
    bool loading_ = false;
    QImage still_;  // decoded still (sheet source)
    std::vector<QImage> gif_frames_;
    std::vector<int> gif_delays_;

    QuickLookCanvas* canvas_ = nullptr;
    QLabel* title_ = nullptr;
    QLabel* info_ = nullptr;
    QPushButton* btn_fit_ = nullptr;
    QPushButton* btn_1x_ = nullptr;
    QPushButton* btn_2x_ = nullptr;
    QPushButton* btn_4x_ = nullptr;
    QPushButton* btn_8x_ = nullptr;
    QPushButton* btn_bg_ = nullptr;
    QPushButton* btn_sheet_ = nullptr;
    QToolButton* btn_play_ = nullptr;
    QSpinBox* spin_fw_ = nullptr;
    QSpinBox* spin_fh_ = nullptr;
    QSpinBox* spin_fps_ = nullptr;
    QSpinBox* spin_gap_ = nullptr;
    QSpinBox* spin_margin_ = nullptr;
    QCheckBox* chk_loop_ = nullptr;
    QSlider* scrub_ = nullptr;
    QLabel* frame_lbl_ = nullptr;
    QWidget* sheet_bar_ = nullptr;
};

}  // namespace iao::ui
