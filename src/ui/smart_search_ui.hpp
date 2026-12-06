#pragma once

#include "core/smart_index.hpp"
#include "ui/theme.hpp"

#include <QDialog>
#include <QObject>
#include <QTimer>

#include <memory>
#include <mutex>

class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QProgressBar;

namespace iao::ui {

// Owns smart search for the active project: the CLIP encoder (opened in the background once the model is there),
// the project's vector store and the indexer that keeps it current.
class SmartSearchController : public QObject {
    Q_OBJECT
public:
    explicit SmartSearchController(std::wstring data_dir, QObject* parent = nullptr);
    ~SmartSearchController() override;

    // Called when the project or its files change. Indexing starts as soon as the model is ready.
    void setProject(const std::string& project_id, std::vector<SmartIndexer::Item> items);
    bool modelInstalled() const;
    bool ready() const;  // encoder loaded
    QString statusText() const;
    SmartIndexer::Progress progress() const;
    void setPaused(bool p);
    bool paused() const;

    using Results = std::vector<std::pair<std::wstring, float>>;
    Results searchText(const QString& text, std::string* error_out);
    Results searchImage(const QImage& image, std::string* error_out);
    Results searchSimilar(const std::wstring& path_cf, std::string* error_out);
    RelevanceReport benchmark(const std::unordered_map<std::wstring, std::vector<std::string>>& tags_by_path_cf);

    // Downloads the model with a progress dialog, then loads it. `folder` instead copies the two .onnx files from a
    // folder the user picked (offline installs).
    void downloadModel(QWidget* parent);
    void installFromFolder(QWidget* parent);
    std::wstring dataDir() const { return data_dir_; }

signals:
    void stateChanged();

private:
    void openEncoderAsync();
    void restartIndexing();
    std::wstring data_dir_;
    std::string project_id_;
    std::vector<SmartIndexer::Item> items_;
    std::shared_ptr<ClipEncoder> encoder_;
    std::shared_ptr<EmbeddingStore> store_;
    std::unique_ptr<SmartIndexer> indexer_;
    QString load_error_;
    bool loading_ = false;
    bool paused_ = false;
    QTimer poll_;
};

// Ctrl+K: describe what you want, or drop / pick a reference image; results are ranked by how well they match.
class SmartSearchDialog : public QDialog {
    Q_OBJECT
public:
    SmartSearchDialog(SmartSearchController* ctl, const ThemeTokens& tokens, QWidget* parent = nullptr);
    void searchLike(const std::wstring& path_cf, const QString& label);  // "Find similar (smart)"

signals:
    void revealRequested(const std::wstring& path);
    void benchmarkRequested();

protected:
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dropEvent(QDropEvent* e) override;

private:
    void refreshStatus();
    void showResults(const SmartSearchController::Results& results, const QString& what, const std::string& err);
    void searchByImageFile(const QString& file);
    SmartSearchController* ctl_;
    QLabel* status_ = nullptr;
    QProgressBar* bar_ = nullptr;
    QPushButton* download_ = nullptr;
    QPushButton* from_folder_ = nullptr;
    QPushButton* pause_ = nullptr;
    QLineEdit* query_ = nullptr;
    QListWidget* results_ = nullptr;
    QLabel* summary_ = nullptr;
    int generation_ = 0;
};

}  // namespace iao::ui
