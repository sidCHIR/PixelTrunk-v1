#pragma once

#include "core/preferences_store.hpp"
#include "core/thumbnail_pipeline.hpp"
#include "ui/motion.hpp"
#include "ui/presentation_models.hpp"
#include "ui/theme.hpp"

#include <QLabel>
#include <QListView>
#include <QPushButton>
#include <QStackedLayout>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QWidget>

#include <vector>

namespace iao::ui {

enum class EmptyStateKind : std::uint8_t {
    None = 0,
    NoProject,
    NoFilterMatches,
    NoSourcesLinked,
    EmptyFolder,
};

class AssetCardDelegate : public QStyledItemDelegate {
    Q_OBJECT

public:
    explicit AssetCardDelegate(
        AssetGridModel* model,
        ThumbnailPipeline* pipeline,
        QObject* parent = nullptr);

    void setAppearance(const ThemeTokens& tokens, const UserPreferences& prefs);

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;
    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override;

    QRect favoriteHitRect(const QRect& item_rect) const;
    std::uint16_t thumbBucket() const noexcept { return thumb_bucket_; }

private:
    AssetGridModel* model_ = nullptr;
    ThumbnailPipeline* pipeline_ = nullptr;
    ThemeTokens tokens_;
    UserPreferences prefs_;
    std::uint16_t thumb_bucket_ = 256;
};

class AssetListView : public QListView {
    Q_OBJECT

public:
    explicit AssetListView(
        AssetGridModel* model,
        AssetCardDelegate* delegate,
        ThumbnailPipeline* pipeline,
        QWidget* parent = nullptr);

    void setThemeTokens(const ThemeTokens& tokens);
    // Spread the cards evenly across the full width (no empty strip on the right).
    void justifyGrid();
    // Leaves room under the last row for the floating command bar.
    void setBottomInset(int px) { setViewportMargins(0, 0, 0, px); }

signals:
    void favoriteStarClicked(iao::AssetId asset_id);

protected:
    void resizeEvent(QResizeEvent* event) override;
    void startDrag(Qt::DropActions supportedActions) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    QPixmap buildDragPreviewPixmap(const std::vector<const AssetEntry*>& assets) const;

    AssetGridModel* model_ = nullptr;
    AssetCardDelegate* delegate_ = nullptr;
    ThumbnailPipeline* pipeline_ = nullptr;
    ThemeTokens tokens_;
    AssetId pressed_star_id_ = kInvalidAssetId;
};

class AssetGridPanel : public QWidget {
    Q_OBJECT

public:
    explicit AssetGridPanel(
        AssetGridModel* model,
        ThumbnailPipeline* pipeline,
        QWidget* parent = nullptr);

    void setAppearance(const ThemeTokens& tokens, const UserPreferences& prefs);
    void setEmptyState(EmptyStateKind kind);
    void setBottomInset(int px) { list_view_->setBottomInset(px); }
    QPixmap emptyIllustration(const QString& glyph) const;
    void scheduleViewportThumbnails();

    AssetListView* view() const noexcept { return list_view_; }
    std::vector<AssetId> selectedAssetIds() const;
    std::vector<AssetEntry> selectedAssets() const;
    void restoreSelectedAssetIds(const std::vector<AssetId>& ids);
    // Labels for the "Send to Engine" submenu; index 0 is the default engine.
    void setEngineTargets(const QStringList& labels) { engine_targets_ = labels; }
    void restoreSelectedPathsCaseFolded(const std::unordered_set<std::wstring>& paths_cf);

signals:
    void selectionChangedSignal();
    void assetActivated(iao::AssetId asset_id);
    void favoriteToggleRequested(iao::AssetId asset_id);
    void addToCollectionRequested(const std::vector<iao::AssetId>& ids, const std::string& collection_id);
    void addTagDialogRequested(const std::vector<iao::AssetId>& ids);
    void copyRequested();
    void cutRequested();
    void pasteRequested();
    void renameSingleRequested();
    void batchRenameRequested();
    void hideFromLibraryRequested(const std::vector<iao::AssetId>& ids);
    void deleteRequested();
    void newFolderRequested();
    void undoRequested();
    void emptyStateActionTriggered(iao::ui::EmptyStateKind kind);
    void quickLookRequested();
    void openExternallyRequested();
    void revealRequested(iao::AssetId asset_id);
    void findSimilarRequested(iao::AssetId asset_id);
    void smartSimilarRequested(iao::AssetId asset_id);
    // kind: 0 full path, 1 project-relative path, 2 Godot res:// path, 3 credit line
    void copyReferenceRequested(int kind);
    void packInfoRequested(iao::AssetId asset_id);
    void assetCreditsRequested(iao::AssetId asset_id);
    void showOriginRequested(iao::AssetId asset_id);
    void exportCreditsRequested();
    void sendToEngineRequested(int engine_index);
    void toolRequested(const QString& tool_id);
    void externalFilesDropped(const std::vector<std::wstring>& local_paths);

    // Query callbacks supplied by MainWindow for accurate context menu enablement
    void contextMenuAboutToShow(bool& can_paste_out, bool& can_undo_out, std::vector<iao::CollectionItem>& collections_out);

protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    QStringList engine_targets_;
    void showContextMenu(const QPoint& pos);
    void flushViewportThumbnailRequests();

    AssetGridModel* model_ = nullptr;
    ThumbnailPipeline* pipeline_ = nullptr;
    ThemeTokens tokens_;
    UserPreferences prefs_;

    QStackedLayout* stack_ = nullptr;
    AssetCardDelegate* delegate_ = nullptr;
    AssetListView* list_view_ = nullptr;
    FluidScrollBar* v_scroll_ = nullptr;

    QWidget* empty_widget_ = nullptr;
    QLabel* empty_icon_ = nullptr;
    QLabel* empty_title_ = nullptr;
    QLabel* empty_desc_ = nullptr;
    QPushButton* empty_btn_ = nullptr;
    EmptyStateKind empty_kind_ = EmptyStateKind::None;

    QTimer viewport_timer_;
};

}  // namespace iao::ui
