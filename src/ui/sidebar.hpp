#pragma once

#include "core/asset_index.hpp"
#include "core/project_registry.hpp"
#include "ui/flow_layout.hpp"
#include "ui/motion.hpp"
#include "ui/presentation_models.hpp"
#include "ui/theme.hpp"

#include <QComboBox>
#include <QFrame>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <string>
#include <unordered_map>
#include <vector>

namespace iao::ui {

class ElidedLabel : public QLabel {
    Q_OBJECT

public:
    explicit ElidedLabel(const QString& text = {}, QWidget* parent = nullptr);

    void setFullText(const QString& text);
    QString fullText() const noexcept { return full_text_; }

    QSize minimumSizeHint() const override;

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void updateElidedText();
    QString full_text_;
};

class ElidedNavButton : public QPushButton {
    Q_OBJECT

public:
    explicit ElidedNavButton(const QString& text = {}, QWidget* parent = nullptr);

    void setFullText(const QString& text);
    QString fullText() const noexcept { return full_text_; }

    QSize minimumSizeHint() const override;

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void updateElidedText();
    QString full_text_;
};

class CollapsibleSection : public QWidget {
    Q_OBJECT

public:
    CollapsibleSection(
        const QString& title,
        bool expanded,
        bool show_add_btn,
        const QString& add_tooltip,
        QWidget* parent = nullptr);

    void setTitle(const QString& title);
    void setThemeTokens(const ThemeTokens& tokens);
    QWidget* bodyWidget() const noexcept { return body_; }
    QVBoxLayout* bodyLayout() const noexcept { return body_layout_; }

signals:
    void addClicked();

private:
    void syncHeaderIcons();

    ThemeTokens tokens_;
    bool expanded_ = false;
    QToolButton* toggle_btn_ = nullptr;
    QToolButton* add_btn_ = nullptr;
    QWidget* body_ = nullptr;
    QVBoxLayout* body_layout_ = nullptr;
};

class ExplorerTreeWidget : public QTreeWidget {
    Q_OBJECT

public:
    explicit ExplorerTreeWidget(QWidget* parent = nullptr);

signals:
    void filesDroppedOnFolder(iao::FolderId target_folder_id, const std::vector<std::wstring>& local_paths);

protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dropEvent(QDropEvent* event) override;
};

class ExplorerSidebar : public QFrame {
    Q_OBJECT

public:
    explicit ExplorerSidebar(QWidget* parent = nullptr);

    void setAppearance(const ThemeTokens& tokens, bool reduced_motion);

    void setProjects(const std::vector<ProjectEntry>& projects, const std::string& active_id);
    // Linked game-engine projects: (label, project_root, ok) where ok = folder still exists.
    struct EngineRow {
        QString label;
        QString badge;  // "G", "U", "UE"
        QString badge_color;
        std::wstring project_root;
        bool ok = true;
        bool is_default = false;
    };
    void setEngines(const std::vector<EngineRow>& rows);
    void setScopeMode(ScopeKind scope);
    ScopeKind scopeMode() const noexcept { return scope_mode_; }
    QTreeWidget* folderTree() const noexcept;  // exposed for tests and accessibility tooling

    void refreshFromSnapshot(
        const IndexSnapshot* snapshot,
        bool recursive_counts,
        bool all_assets_mode,
        FolderId current_folder_id,
        const VirtualViewState& virtual_view,
        const std::wstring& cut_folder_path_cf);

signals:
    // Project actions
    void projectActivated(const std::string& project_id);
    void newProjectRequested();
    void renameProjectRequested();
    void importFromRc62Requested();
    void removeProjectRequested();

    // Scope & library navigation
    void scopeModeChanged(iao::ScopeKind scope);
    void allAssetsSelected();
    void favoritesSelected();
    void collectionSelected(const std::string& collection_id, const std::string& name);
    void newCollectionRequested();
    void deleteCollectionRequested(const std::string& collection_id);
    void tagSelected(const std::string& tag);
    void savedSearchSelected(const iao::SavedSearchItem& item);
    void deleteSavedSearchRequested(const std::string& search_id);

    // Folder tree navigation & actions
    void folderSelected(iao::FolderId folder_id);
    void addSourceFolderRequested();
    void linkEngineRequested();
    void filesDroppedOnEngine(const std::wstring& engine_root, const std::vector<std::wstring>& paths);
    void filesDroppedOnCollection(const std::string& collection_id, const std::vector<std::wstring>& paths);
    void recentRequested(int kind);  // 0 viewed, 1 imported, 2 exported
    void missingCreditsRequested();
    void engineClicked(const std::wstring& project_root, const QPoint& global_pos);
    void addCloudSourceRequested();
    void importFilesRequested(iao::FolderId target_folder_id, bool whole_folder);
    void reconnectSourceRequested(const std::wstring& old_source_path);
    void removeSourceReferenceRequested(const std::wstring& source_path);
    void renameWorkspaceRequested();
    void reconnectWorkspaceRequested();
    void newFolderInRequested(iao::FolderId parent_folder_id);
    void renameFolderRequested(iao::FolderId folder_id);
    void cutFolderRequested(iao::FolderId folder_id);
    void pasteIntoFolderRequested(iao::FolderId folder_id);
    void copyFolderPathRequested(const std::wstring& path);
    void revealInExplorerRequested(const std::wstring& path);
    void hideFolderFromLibraryRequested(iao::FolderId folder_id);
    void deleteOrRecycleFolderRequested(iao::FolderId folder_id);
    void undoRequested();
    void filesDroppedOnFolder(iao::FolderId folder_id, const std::vector<std::wstring>& paths);

    void treeContextMenuQuery(bool& can_paste_out, bool& can_undo_out);

private:
    void syncModeBannerAndButtons();
    void showProjectMenu();
    void showTreeContextMenu(const QPoint& pos);
    void refreshFolderTree(
        const IndexSnapshot* snapshot,
        bool recursive_counts,
        bool all_assets_mode,
        FolderId current_folder_id,
        const VirtualViewState& virtual_view,
        const std::wstring& cut_folder_path_cf);

    ThemeTokens tokens_;
    bool reduced_motion_ = false;
    bool suppress_signals_ = false;
    ScopeKind scope_mode_ = ScopeKind::Workspace;

    QComboBox* project_combo_ = nullptr;
    QToolButton* project_menu_btn_ = nullptr;
    bool has_active_project_ = false;

    QPushButton* btn_mode_source_ = nullptr;
    QPushButton* btn_mode_workspace_ = nullptr;
    QFrame* scope_pill_ = nullptr;
    QLabel* scope_icon_ = nullptr;
    ElidedLabel* scope_label_ = nullptr;

    FluidSidebarSplitter* v_splitter_ = nullptr;
    FluidScrollBar* lib_scroll_bar_ = nullptr;
    ElidedNavButton* nav_all_assets_ = nullptr;
    ElidedNavButton* nav_favorites_ = nullptr;
    CollapsibleSection* sec_collections_ = nullptr;
    CollapsibleSection* sec_tags_ = nullptr;
    QWidget* tags_flow_host_ = nullptr;
    FlowLayout* tags_flow_ = nullptr;
    CollapsibleSection* sec_saved_searches_ = nullptr;
    CollapsibleSection* sec_engines_ = nullptr;
    std::vector<EngineRow> engine_rows_;

    QLabel* explorer_title_ = nullptr;
    QToolButton* explorer_action_btn_ = nullptr;
    ExplorerTreeWidget* folder_tree_ = nullptr;
    FluidScrollBar* tree_scroll_bar_ = nullptr;

    // Incremental refresh state. The tree is only rebuilt when the folder structure changes; otherwise
    // counts, icons and selection are updated in place (keeping expansion and scroll position).
    std::size_t tree_structure_sig_ = 0;
    std::unordered_map<std::wstring, QTreeWidgetItem*> tree_items_by_path_cf_;
    QString collections_sig_;
    QString tags_sig_;
    QString saved_searches_sig_;
};

}  // namespace iao::ui
