#pragma once

#include "core/blender_bridge.hpp"
#include "core/engine_link.hpp"
#include "ui/theme.hpp"

#include <QDialog>

#include <optional>
#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;

namespace iao::ui {

// "Convert for Unreal Engine": which Blender, where the FBX files go, and the export options. Remembers the
// Blender path and options between runs.
class BlenderUnrealDialog : public QDialog {
    Q_OBJECT
public:
    struct Destination {
        std::optional<EngineLink> engine;  // set: send into this Unreal project's import folder
        std::wstring folder;               // otherwise: write here
    };

    // blend_count: how many .blend files are being converted. unreal_links: the project's linked Unreal projects
    // (preferred one first). workspace_exports: the default folder when no Unreal project is linked.
    BlenderUnrealDialog(int blend_count, const std::vector<EngineLink>& unreal_links, const std::wstring& workspace_exports,
                        const ThemeTokens& tokens, QWidget* parent = nullptr);

    std::wstring blenderExe() const { return blender_exe_; }
    UnrealFbxOptions options() const;
    Destination destination() const;

    static QString savedBlenderPath();
    static void saveBlenderPath(const QString& exe);

private:
    void setBlender(const QString& exe, const QString& version, const QString& where);
    void probe(const QString& exe, const QString& where);
    void chooseBlender();
    void syncConvertButton();
    void syncDestinationHelp();
    bool pickCustomFolder();  // false when the user cancelled

    ThemeTokens tokens_;
    std::vector<EngineLink> links_;
    std::wstring workspace_exports_;
    std::wstring custom_folder_;
    std::wstring blender_exe_;
    bool blender_ok_ = false;
    quint64 probe_ticket_ = 0;
    QLabel* blender_badge_ = nullptr;
    QLabel* blender_title_ = nullptr;
    QLabel* blender_detail_ = nullptr;
    QPushButton* blender_get_ = nullptr;
    QPushButton* blender_change_ = nullptr;
    QComboBox* dest_ = nullptr;
    QLabel* dest_help_ = nullptr;
    QCheckBox* per_object_ = nullptr;
    QCheckBox* prefixes_ = nullptr;
    QCheckBox* triangulate_ = nullptr;
    QCheckBox* modifiers_ = nullptr;
    QCheckBox* animations_ = nullptr;
    QCheckBox* textures_ = nullptr;
    QPushButton* convert_ = nullptr;
};

// What came out of a conversion: every FBX with its type and size, anything to check in Unreal, and the files
// that couldn't be converted (with Blender's last output for diagnosis).
class BlendConversionReportDialog : public QDialog {
    Q_OBJECT
public:
    BlendConversionReportDialog(const std::vector<BlendConversion>& results, const QString& destination_label,
                                const QString& open_folder, bool sent_to_engine, const ThemeTokens& tokens, QWidget* parent = nullptr);
};

}  // namespace iao::ui
