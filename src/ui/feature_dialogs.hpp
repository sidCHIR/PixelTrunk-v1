#pragma once

#include "core/directory_scanner.hpp"
#include "core/engine_link.hpp"
#include "core/library_cache.hpp"
#include "core/metadata_repository.hpp"
#include "platform/cloud_folders.hpp"
#include "ui/theme.hpp"

#include <QDialog>

#include <optional>

class QCheckBox;
class QComboBox;
class QListWidget;
class QLineEdit;
class QPlainTextEdit;

namespace iao::ui {

// Edit licensing details once per linked Source pack (creator, licence, exact credit line ...).
class PackInfoDialog : public QDialog {
    Q_OBJECT
public:
    PackInfoDialog(const SourcePackInfo& initial, const ThemeTokens& tokens, QWidget* parent = nullptr);
    SourcePackInfo result() const;

    static std::optional<SourcePackInfo> edit(QWidget* parent, const SourcePackInfo& initial, const ThemeTokens& tokens);

private:
    SourcePackInfo base_;
    QLineEdit* name_ = nullptr;
    QLineEdit* creator_ = nullptr;
    QLineEdit* version_ = nullptr;
    QLineEdit* url_ = nullptr;
    QComboBox* license_ = nullptr;
    QPlainTextEdit* credit_ = nullptr;
    QPlainTextEdit* notes_ = nullptr;
    QLineEdit* license_file_ = nullptr;
};

// Finds a licence file in a pack folder (LICENSE, License.txt, COPYING, *license*.pdf ...), top two levels.
std::wstring findLicenseFile(const std::wstring& pack_root);

// B1 exception: credits for one asset that differ from its pack. Empty fields fall back to the pack
// (shown as placeholders). Returns the edited override; an empty one means "remove the exception".
class AssetCreditDialog : public QDialog {
    Q_OBJECT
public:
    AssetCreditDialog(const QString& asset_name, const AssetCreditOverride& initial, const ResolvedCredit& pack_values,
                      QWidget* parent = nullptr);
    AssetCreditOverride result() const;
    static std::optional<AssetCreditOverride> edit(QWidget* parent, const QString& asset_name, const AssetCreditOverride& initial,
                                                   const ResolvedCredit& pack_values);

private:
    AssetCreditOverride base_;
    QLineEdit* creator_ = nullptr;
    QLineEdit* license_ = nullptr;
    QPlainTextEdit* credit_ = nullptr;
    bool cleared_ = false;
};

struct LibraryHealthData {
    std::size_t asset_count = 0;
    std::size_t folder_count = 0;
    std::size_t decode_failures = 0;
    std::size_t online_only = 0;
    std::size_t not_yet_probed = 0;
    std::vector<std::wstring> unavailable_roots;
    std::vector<std::wstring> broken_files;  // sample of files that failed to decode
    ScanDiagnostics diagnostics;
    LibraryCache::Stats cache;
    std::wstring log_path;
};

// Explains everything the library could not index or read, with one-click remedies.
class LibraryHealthDialog : public QDialog {
    Q_OBJECT
public:
    enum class Action { None, Rescan, ClearCache, OpenLogFolder };
    LibraryHealthDialog(const LibraryHealthData& data, const ThemeTokens& tokens, QWidget* parent = nullptr);
    Action chosenAction() const noexcept { return action_; }

    static Action show(QWidget* parent, const LibraryHealthData& data, const ThemeTokens& tokens);

    // Plain-text rendering of the report (shown in the dialog; also used by tests and "Copy report").
    static QString reportText(const LibraryHealthData& data);

private:
    Action action_ = Action::None;
};

// Pick a Dropbox / Google Drive / OneDrive folder (found via their desktop apps) or any folder.
// Used both to add a cloud folder as a Source and to choose where a backup is pushed.
class CloudFolderDialog : public QDialog {
    Q_OBJECT
public:
    enum class Purpose { AddSource, Backup };
    CloudFolderDialog(Purpose purpose, std::vector<platform::CloudFolder> folders, const ThemeTokens& tokens, QWidget* parent = nullptr);

    std::wstring chosenPath() const { return chosen_; }
    bool includeWorkspaceFiles() const noexcept { return include_files_; }

private:
    void choose(bool browse_inside);

    Purpose purpose_;
    std::vector<platform::CloudFolder> folders_;
    QListWidget* list_ = nullptr;
    QCheckBox* chk_files_ = nullptr;
    std::wstring chosen_;
    bool include_files_ = true;
};

// Confirm / edit a Godot, Unity or Unreal project link (import folder, folder layout, collisions).
class EngineLinkDialog : public QDialog {
    Q_OBJECT
public:
    EngineLinkDialog(const EngineLink& link, bool is_new, const ThemeTokens& tokens, QWidget* parent = nullptr);
    EngineLink result() const;

private:
    EngineLink base_;
    QLineEdit* subdir_ = nullptr;
    QComboBox* layout_ = nullptr;
    QComboBox* collision_ = nullptr;
    QCheckBox* default_ = nullptr;
    QLineEdit* rename_ = nullptr;
};

}  // namespace iao::ui
