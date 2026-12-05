#pragma once

#include "core/filesystem_engine.hpp"
#include "core/types.hpp"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace iao {

enum class EngineKind : std::uint8_t { Godot, Unity, Unreal };

const char* engineKindName(EngineKind k) noexcept;      // "Godot", "Unity", "Unreal Engine"
const char* engineKindKey(EngineKind k) noexcept;       // "godot", "unity", "unreal"
std::optional<EngineKind> engineKindFromKey(std::string_view key) noexcept;

enum class EngineFolderLayout : std::uint8_t {
    KeepStructure,  // keep the asset's folders (relative to its Workspace / Source root)
    Flat,           // put every file straight into the import folder
};

enum class EngineCollision : std::uint8_t {
    Replace,   // overwrite in place: engines keep their references (Godot uid / Unity .meta GUID) intact
    KeepBoth,  // write name (2).png
    Skip,
};

// A game-engine project linked to a PixelTrunk project.
struct EngineLink {
    EngineKind kind = EngineKind::Godot;
    std::wstring project_root;   // folder holding project.godot / Assets+ProjectSettings / *.uproject
    std::string name;            // game name read from the engine project
    std::string engine_version;  // e.g. "4.3", "6000.0.23f1", "5.4"
    std::wstring import_subdir;  // relative to project_root, e.g. "assets", "Assets/PixelTrunk", "Content/PixelTrunk"
    EngineFolderLayout layout = EngineFolderLayout::KeepStructure;
    EngineCollision collision = EngineCollision::Replace;
    bool is_default = false;
    std::wstring rename_pattern;  // N9: optional naming rule on export, e.g. L"spr_{name}" ({name} {n:03} {folder} …)
};

// Looks at a folder (and its parents, up to 8 levels) for a Godot, Unity or Unreal project.
std::optional<EngineLink> detectEngineProject(const std::wstring& folder);

// Default folder inside the engine project that PixelTrunk copies into.
std::wstring defaultImportSubdir(EngineKind kind);

// The path a script or the engine uses to refer to a file inside the engine project:
//   Godot   res://assets/hero.png
//   Unity   Assets/PixelTrunk/hero.png
//   Unreal  /Game/PixelTrunk/hero          (object path; Unreal drops the extension)
std::string engineReferencePath(const EngineLink& link, const std::wstring& absolute_path_in_project);

// True when the engine can import this file type.
bool engineSupportsExtension(EngineKind kind, std::wstring_view ext_lower_with_dot);

struct EngineSendItem {
    std::wstring source_path;
    std::wstring relative_folder;  // used with KeepStructure, e.g. L"characters\\slimes"
};

struct EngineSendResult {
    OperationOutcome outcome;
    std::vector<std::wstring> written;
    std::vector<std::string> references;  // engine reference for each written file
    std::vector<std::wstring> unsupported;  // file types the engine cannot import (not copied)
};

// Copies files into the engine project's import folder. Godot, Unity and Unreal all watch their project
// folders and import new or changed files automatically while the editor is open.
EngineSendResult sendToEngine(
    const EngineLink& link,
    const std::vector<EngineSendItem>& items,
    const EngineProgressSink* progress = nullptr);

// Persists engine links per PixelTrunk project in a small JSON file.
class EngineLinkStore {
public:
    explicit EngineLinkStore(std::wstring file_path = {});

    const std::wstring& path() const noexcept { return path_; }
    std::vector<EngineLink> linksFor(const std::string& project_id) const;
    std::optional<EngineLink> defaultFor(const std::string& project_id) const;
    bool setLinks(const std::string& project_id, std::vector<EngineLink> links, std::string* error_out = nullptr);
    bool addOrUpdate(const std::string& project_id, const EngineLink& link, std::string* error_out = nullptr);
    bool remove(const std::string& project_id, const std::wstring& project_root, std::string* error_out = nullptr);

    bool load();
    bool save(std::string* error_out = nullptr) const;

private:
    std::wstring path_;
    std::map<std::string, std::vector<EngineLink>> links_;
};

}  // namespace iao
