#pragma once

#include "core/model_loader.hpp"

#include "core/asset_index.hpp"
#include "core/preferences_store.hpp"
#include "core/thumbnail_pipeline.hpp"
#include "ui/flow_layout.hpp"
#include "ui/motion.hpp"
#include "ui/theme.hpp"

#include <QComboBox>
#include <QFrame>
#include <QHash>
#include <QPlainTextEdit>
#include <QTimer>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QToolButton>
#include <QWidget>

#include <string>
#include <vector>

namespace iao::ui {

class PreviewCanvas : public QWidget {
    Q_OBJECT
    Q_PROPERTY(qreal fadeOpacity READ fadeOpacity WRITE setFadeOpacity)

public:
    explicit PreviewCanvas(ThumbnailPipeline* pipeline, QWidget* parent = nullptr);

    void setAppearance(const ThemeTokens& tokens, bool show_checkerboard, bool reduced_motion);
    void setAsset(const AssetEntry* asset);
    void notifyThumbnailsReady();

    qreal fadeOpacity() const noexcept { return fade_opacity_; }
    void setFadeOpacity(qreal v);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    ThumbnailPipeline* pipeline_ = nullptr;
    ThemeTokens tokens_;
    bool show_checkerboard_ = true;
    bool reduced_motion_ = false;
    std::optional<AssetEntry> current_asset_;
    QImage cached_preview_;
    qreal fade_opacity_ = 1.0;
    QPropertyAnimation* fade_anim_ = nullptr;
};

class InspectorPanel : public QFrame {
    Q_OBJECT

public:
    explicit InspectorPanel(ThumbnailPipeline* pipeline, QWidget* parent = nullptr);

    void setAppearance(const ThemeTokens& tokens, const UserPreferences& prefs);
    void setProjectRoots(std::wstring workspace_root, std::vector<std::wstring> source_roots);
    void setSelection(
        const std::vector<AssetEntry>& selected_assets,
        const std::vector<CollectionItem>& all_collections);
    void notifyThumbnailsReady();
    // Updates the dimensions/format rows when background probing finished for the shown asset.
    void refreshMetadataIfShowing(const std::vector<AssetId>& updated_ids, const std::vector<AssetEntry>& selected_assets);

    QString displayedLocationText() const;
    void setEngineTarget(const QString& engine_label);  // empty hides "Send to …"
    // N11: "Copied from <pack file> · edited since import" (empty hides the row)
    void setOriginInfo(const QString& text);
    std::wstring copyPathValue() const noexcept { return current_copy_path_; }

signals:
    void checkerboardToggled(bool enabled);
    // Multi-select safe organizational actions (fixes RC6.2 Bug B7!)
    void setFavoriteRequested(const std::vector<iao::AssetId>& ids, bool favorite);
    void addTagRequested(const std::vector<iao::AssetId>& ids, const std::string& tag);
    void removeTagRequested(const std::vector<iao::AssetId>& ids, const std::string& tag);
    void assignCollectionRequested(const std::vector<iao::AssetId>& ids, const std::string& collection_id);
    void removeCollectionRequested(const std::vector<iao::AssetId>& ids, const std::string& collection_id);
    void newCollectionForSelectionRequested(const std::vector<iao::AssetId>& ids);

    void copyPathRequested(const std::wstring& path);
    void copyAssetsRequested();
    void sendToEngineRequested();
    void noteEdited(const std::wstring& path, const std::string& note);
    void cutAssetsRequested();
    void renameAssetRequested();
    void deleteAssetsRequested();

private:
    void showDimsAndFormat(const AssetEntry& a);
    void showPathRows(const AssetEntry& a);
    void showModelFacts(const AssetEntry& a);
    void showMediaFacts(const AssetEntry& a);
    void applyFileInfoVisibility(bool single);
    void requestHash(const AssetEntry& a);
    std::wstring relativeDisplayFor(const AssetEntry& a) const;

    ThemeTokens tokens_;
    UserPreferences prefs_;
    bool suppress_signals_ = false;

    std::vector<AssetId> selected_ids_;
    bool all_selected_favorite_ = false;
    std::wstring current_copy_path_;
    std::wstring workspace_root_;
    std::vector<std::wstring> source_roots_;
    std::optional<AssetEntry> last_single_asset_;

    QToolButton* checker_btn_ = nullptr;
    QToolButton* fav_btn_ = nullptr;
    FluidScrollBar* v_scroll_ = nullptr;

    PreviewCanvas* canvas_ = nullptr;
    QLabel* filename_lbl_ = nullptr;
    QFrame* scope_pill_ = nullptr;
    QLabel* scope_icon_ = nullptr;
    QLabel* scope_text_ = nullptr;

    QLabel* val_dims_ = nullptr;
    QLabel* val_format_ = nullptr;
    QLabel* val_size_ = nullptr;
    QLabel* val_location_ = nullptr;
    QLabel* val_relative_ = nullptr;
    QLabel* val_modified_ = nullptr;
    QLabel* val_hash_ = nullptr;
    QLabel* key_location_ = nullptr;
    QLabel* key_relative_ = nullptr;
    QLabel* key_size_ = nullptr;
    QLabel* key_modified_ = nullptr;
    QLabel* key_hash_ = nullptr;
    QLabel* key_origin_ = nullptr;
    QLabel* val_origin_ = nullptr;
    QPushButton* btn_copy_rel_ = nullptr;
    QPlainTextEdit* note_edit_ = nullptr;
    QTimer note_timer_;
    QString current_relative_;
    QString hash_pending_key_;
    QHash<QString, QString> hash_cache_;
    QHash<QString, std::pair<ModelInfo, QString>> model_cache_;
    QString model_pending_key_;
    QHash<QString, std::pair<QString, QString>> media_cache_;
    QString media_pending_key_;
    QLabel* key_dims_ = nullptr;
    QLabel* key_format_ = nullptr;
    QPushButton* btn_copy_path_ = nullptr;

    QPushButton* btn_copy_ = nullptr;
    QPushButton* btn_send_engine_ = nullptr;
    QPushButton* btn_cut_ = nullptr;
    QPushButton* btn_rename_ = nullptr;
    QPushButton* btn_delete_ = nullptr;

    QWidget* tags_host_ = nullptr;
    FlowLayout* tags_flow_ = nullptr;
    QLineEdit* tag_input_ = nullptr;
    QPushButton* btn_add_tag_ = nullptr;

    QWidget* cols_host_ = nullptr;
    FlowLayout* cols_flow_ = nullptr;
    QPushButton* btn_add_col_ = nullptr;  // "+ Add to collection": a menu of collections (checked = already in) and "New collection…"
};

}  // namespace iao::ui
