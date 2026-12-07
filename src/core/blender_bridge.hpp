#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace iao {

// Converting .blend files for Unreal Engine.
//
// Unreal can't import .blend files. PixelTrunk drives the user's own Blender in the background (no window, no user
// add-ons, auto-run scripts disabled) with an export script that applies Unreal's requirements: centimetre scale,
// face smoothing groups, triangulation, applied modifiers, one mesh per object with its pivot at the object's
// origin, UCX_ collision, rigs without leaf bones or an extra root bone, embedded textures and SM_/SK_ names.
// Blender is needed because only Blender can evaluate modifiers, materials, rigs and animation faithfully; the
// built-in .blend reader (blend_loader) is for previews only.

struct BlenderInstall {
    std::wstring exe;
    std::string version;  // "4.2.3"; from the folder name until probed, may be empty
    std::string where;    // "Program Files", "Steam", "PATH", "Flatpak" …
};

// Known install locations on this system (no process is started). Newest version first.
std::vector<BlenderInstall> findBlenderInstalls();

// Runs `blender --version` and returns e.g. "4.2.3", or nullopt when it isn't a working Blender.
std::optional<std::string> probeBlenderVersion(const std::wstring& exe, int timeout_ms = 20000);

// The export script needs Blender 2.80 or newer.
bool blenderVersionSupported(const std::string& version);

struct UnrealFbxOptions {
    bool per_object = true;       // one FBX per object (pivot at its origin); false: the whole file as one FBX
    bool prefixes = true;         // SM_ / SK_ names
    bool triangulate = true;
    bool apply_modifiers = true;
    bool animations = true;       // rigs: every action as its own animation
    bool embed_textures = true;
};

struct UnrealFbxOutput {
    std::wstring path;
    std::string name;          // "SM_Crate"
    bool skeletal = false;
    std::uint64_t triangles = 0;
    std::vector<std::string> objects;
    std::vector<std::string> collision;
    std::vector<std::string> actions;
    std::vector<std::string> warnings;
};

struct BlendConversion {
    std::wstring blend;
    bool ok = false;
    bool cancelled = false;
    std::string error;
    std::string blender_version;
    std::vector<UnrealFbxOutput> outputs;
    std::vector<std::string> warnings;  // about the whole file (units …)
    std::string log_tail;               // last lines Blender printed, for diagnosing failures
};

// Converts one .blend into FBX files in out_dir. work_dir is a scratch folder Blender can read and write (use the
// app's data folder, not /tmp: a Flatpak Blender has its own /tmp). taken_names: output names already used in this
// batch, so files from different .blend files don't overwrite each other. Blocks until Blender exits; call it
// from a worker thread.
BlendConversion convertBlendForUnreal(const std::wstring& blender_exe, const std::wstring& blend_path, const std::wstring& out_dir,
                                      const std::wstring& work_dir, const UnrealFbxOptions& options,
                                      const std::vector<std::string>& taken_names = {}, const std::function<bool()>& cancelled = {},
                                      int timeout_ms = 10 * 60 * 1000);

// The export script run inside Blender (resources/blender/unreal_export.py).
std::string unrealExportScript();

}  // namespace iao
