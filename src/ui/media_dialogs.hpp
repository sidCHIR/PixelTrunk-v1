#pragma once

#include "core/audio.hpp"
#include "core/library_ops.hpp"
#include "core/zip_pack.hpp"
#include "ui/theme.hpp"

#include <QDialog>
#include <QImage>
#include <QTimer>
#include <QWidget>

#include <functional>
#include <memory>
#include <thread>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTableWidget;
class QTreeWidget;

namespace iao::ui {

// ---------------------------------------------------------------- N3 audio
class WaveformView : public QWidget {
    Q_OBJECT
public:
    explicit WaveformView(QWidget* parent = nullptr);
    void setClip(std::shared_ptr<const AudioClip> clip, QColor color);
    void setPlayhead(double seconds);
signals:
    void seekRequested(double seconds);
protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent* e) override;
    void resizeEvent(QResizeEvent*) override;
private:
    std::shared_ptr<const AudioClip> clip_;
    QColor color_;
    QImage cache_;
    double playhead_ = -1.0;
};

// Plays the sounds in the current view one after another: Space play/stop, L loop, ←/→ previous/next.
class AudioPreviewDialog : public QDialog {
    Q_OBJECT
public:
    AudioPreviewDialog(std::vector<std::wstring> paths, int index, const ThemeTokens& tokens, QWidget* parent = nullptr);
    ~AudioPreviewDialog() override;
signals:
    void currentPathChanged(const std::wstring& path);
protected:
    void keyPressEvent(QKeyEvent* e) override;
private:
    void load(int index);
    void togglePlay();
    std::vector<std::wstring> paths_;
    int index_ = 0;
    std::shared_ptr<const AudioClip> clip_;
    AudioPlayer player_;
    WaveformView* wave_ = nullptr;
    QLabel* title_ = nullptr;
    QLabel* info_ = nullptr;
    QPushButton* play_ = nullptr;
    QCheckBox* loop_ = nullptr;
    QTimer tick_;
    QColor color_;
};

// ---------------------------------------------------------------- N4 fonts
class FontPreviewDialog : public QDialog {
    Q_OBJECT
public:
    FontPreviewDialog(std::wstring path, const ThemeTokens& tokens, QWidget* parent = nullptr);
private:
    void render();
    std::wstring path_;
    QColor ink_;
    QLineEdit* sample_ = nullptr;
    QLabel* view_ = nullptr;
    QLabel* missing_ = nullptr;
};

// ---------------------------------------------------------------- N5 ZIP packs
class ZipBrowserDialog : public QDialog {
    Q_OBJECT
public:
    ZipBrowserDialog(std::wstring zip_path, std::wstring default_dest, const ThemeTokens& tokens, QWidget* parent = nullptr);
    const std::vector<std::wstring>& written() const noexcept { return written_; }
    std::wstring destination() const;
private:
    void showPreview(const QString& name);
    ZipPack zip_;
    QTreeWidget* tree_ = nullptr;
    QLabel* preview_ = nullptr;
    QLabel* status_ = nullptr;
    QLineEdit* dest_ = nullptr;
    QCheckBox* keep_ = nullptr;
    std::vector<std::wstring> written_;
};

// ---------------------------------------------------------------- N2 tileset canvas
class TileCanvas : public QWidget {
    Q_OBJECT
public:
    explicit TileCanvas(QWidget* parent = nullptr);
    void setTileset(const QImage& sheet, int tile_w, int tile_h);
    void setSelectedTile(int t) { selected_ = t; }
    void setZoom(int z);
    void setGrid(bool on) { grid_ = on; update(); }
    void fillAll();
    void clearAll();
    int tileCount() const noexcept { return static_cast<int>(tiles_.size()); }
    const QImage& tile(int i) const { return tiles_[static_cast<std::size_t>(i)]; }
    QImage renderMap() const;
protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
private:
    void paintAt(const QPoint& pos, Qt::MouseButtons buttons);
    std::vector<QImage> tiles_;
    std::vector<int> map_;  // -1 = empty
    int cols_ = 20, rows_ = 12, tw_ = 16, th_ = 16, zoom_ = 2, selected_ = 0;
    bool grid_ = true;
};

class TilesetCanvasDialog : public QDialog {
    Q_OBJECT
public:
    TilesetCanvasDialog(const QImage& sheet, QSize tile_guess, const ThemeTokens& tokens, QWidget* parent = nullptr);
private:
    void rebuildPalette();
    QImage sheet_;
    TileCanvas* canvas_ = nullptr;
    QListWidget* palette_ = nullptr;
    QSpinBox* tw_ = nullptr;
    QSpinBox* th_ = nullptr;
};

// ---------------------------------------------------------------- N8 rules
class RulesDialog : public QDialog {
    Q_OBJECT
public:
    // `preview` returns (matching count, sample paths); `apply` runs one rule and returns the assets changed.
    RulesDialog(std::vector<OrgRule> rules, std::function<std::pair<int, std::vector<std::wstring>>(const OrgRule&)> preview,
                std::function<int(const OrgRule&)> apply, const ThemeTokens& tokens, QWidget* parent = nullptr);
    const std::vector<OrgRule>& rules() const noexcept { return rules_; }
private:
    void reloadList();
    void readEditor();
    std::vector<OrgRule> rules_;
    std::function<std::pair<int, std::vector<std::wstring>>(const OrgRule&)> preview_;
    std::function<int(const OrgRule&)> apply_;
    QListWidget* list_ = nullptr;
    QComboBox* cond_ = nullptr;
    QLineEdit* value_ = nullptr;
    QComboBox* act_ = nullptr;
    QLineEdit* target_ = nullptr;
    QPlainTextEdit* sample_ = nullptr;
    int current_ = -1;
};

// ---------------------------------------------------------------- N12 search across projects
class CrossProjectSearchDialog : public QDialog {
    Q_OBJECT
public:
    CrossProjectSearchDialog(std::vector<CrossProjectRoot> roots, MetadataRepository& repo, const ThemeTokens& tokens,
                             QWidget* parent = nullptr);
    ~CrossProjectSearchDialog() override;
signals:
    void openRequested(const std::string& project_id, const std::wstring& path);
private:
    void runSearch();
    std::vector<CrossProjectRoot> roots_;
    MetadataRepository& repo_;
    QLineEdit* query_ = nullptr;
    QTableWidget* table_ = nullptr;
    QLabel* status_ = nullptr;
    std::vector<CrossProjectHit> hits_;
    std::thread worker_;
    std::shared_ptr<std::atomic<bool>> cancel_;
};

// ---------------------------------------------------------------- B5 import summary
struct ImportSummary {
    int new_files = 0;
    int conflicts = 0;
    int skipped = 0;
    std::uint64_t bytes = 0;
    std::uint64_t free_bytes = 0;
    std::vector<std::pair<std::wstring, std::wstring>> conflict_pairs;  // (incoming, existing)
    std::vector<std::string> problems;
    QString destination;
};

class ImportSummaryDialog : public QDialog {
    Q_OBJECT
public:
    enum class Choice { Cancel, KeepBoth, Replace, SkipExisting };
    ImportSummaryDialog(const ImportSummary& summary, const ThemeTokens& tokens, QWidget* parent = nullptr);
    Choice choice() const noexcept { return choice_; }
private:
    Choice choice_ = Choice::Cancel;
};

}  // namespace iao::ui
