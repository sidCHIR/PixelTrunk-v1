#pragma once

#include "core/asset_index.hpp"
#include "core/engine_link.hpp"
#include "core/types.hpp"

#include <QImage>

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace iao {

// ---------------------------------------------------------------- H7 version history
struct AssetVersion {
    std::wstring file;      // stored copy
    std::string label;      // user label ("before outline pass")
    std::string created;    // ISO-8601
    std::string sha256;
    std::uint64_t size = 0;
};

class VersionStore {
public:
    explicit VersionStore(std::wstring root);  // e.g. <data>/versions/<project id>
    // Stores a copy of `path` unless the newest version is byte-identical. Returns the version.
    std::optional<AssetVersion> save(const std::wstring& path, const std::string& label, std::string* error_out = nullptr);
    std::vector<AssetVersion> list(const std::wstring& path) const;  // newest first
    // Restores a version next to the asset as "<name> (v<date>).ext" (the later work is kept). Returns the new file.
    std::optional<std::wstring> restoreAsNew(const std::wstring& asset_path, const AssetVersion& v, std::string* error_out = nullptr) const;
    // Keeps version history attached when an asset is renamed or moved.
    void rekey(const std::wstring& old_path, const std::wstring& new_path);

private:
    std::wstring dirFor(const std::wstring& path) const;
    std::wstring root_;
};

// Pixel difference: unchanged pixels dimmed, changed pixels in `highlight`. `changed_out` = number of changed pixels.
QImage pixelDiff(const QImage& a, const QImage& b, QColor highlight, int* changed_out = nullptr);

// ---------------------------------------------------------------- H6 non-destructive variants
struct VariantRecipe {
    int scale = 1;                       // nearest-neighbour integer upscale
    bool trim = false;                   // crop transparent borders
    int outline_px = 0;                  // 0 = none
    QColor outline = QColor(0, 0, 0);
    std::vector<std::pair<QColor, QColor>> palette_swap;  // exact RGB from -> to (alpha kept)
    std::string suffix = "@2x";          // appended to the file stem
};

QImage applyRecipe(const QImage& src, const VariantRecipe& r);

struct VariantRecord {
    std::wstring source;
    std::wstring output;
    VariantRecipe recipe;
    std::string source_sha256;  // source content the output was built from
};

class VariantStore {
public:
    explicit VariantStore(std::wstring file);  // JSON file
    const std::vector<VariantRecord>& records() const noexcept { return records_; }
    // Builds (or rebuilds) a variant and remembers its recipe.
    std::optional<VariantRecord> build(const std::wstring& source, const VariantRecipe& r, std::string* error_out = nullptr);
    // Variants whose source changed since they were built (or whose output is missing).
    std::vector<VariantRecord> stale() const;
    int rebuildStale(std::string* error_out = nullptr);
    bool save(std::string* error_out = nullptr) const;

private:
    void load();
    std::wstring file_;
    std::vector<VariantRecord> records_;
};

// ---------------------------------------------------------------- H13 animation alignment
struct FrameAlignment {
    int index = 0;
    bool empty = false;
    QPoint foot;      // bottom-centre of the opaque pixels (ground contact)
    QPointF centroid; // centre of mass of opaque pixels
    int dx = 0;       // foot offset from the median foot position
    int dy = 0;
    bool flagged = false;
};

struct AlignmentReport {
    std::vector<FrameAlignment> frames;
    QPoint median_foot;
    int max_shift = 0;
    int flagged = 0;
};

// Flags frames whose feet move more than `tolerance_px` from the median ground point.
AlignmentReport analyseAlignment(const std::vector<QImage>& frames, int tolerance_px = 1);
// Neighbouring frames overlaid (onion skin) with the ground line and each frame's foot point.
QImage onionSkin(const std::vector<QImage>& frames, int index, const AlignmentReport& rep);

// ---------------------------------------------------------------- H3 engine usage map (Godot)
struct UsageReference {
    std::wstring file;   // scene / resource / script that refers to the asset
    int line = 0;
    bool confirmed = true;  // false = a script builds paths at runtime near a matching name
};

struct UsageMap {
    std::map<std::string, std::vector<UsageReference>> by_res_path;  // res://… -> references
    std::vector<std::wstring> dynamic_loaders;                        // scripts with load(<expression>)
    int files_scanned = 0;
};

// Reads .tscn / .tres / .gd / .gdshader / project.godot files and records every res:// reference
// (ext_resource paths, preload/load literals) plus uid:// resolution through .import files.
UsageMap buildGodotUsageMap(const std::wstring& project_root);

// ---------------------------------------------------------------- H4 dependencies
struct DependencyReport {
    std::vector<std::wstring> found;    // files the asset needs (absolute)
    std::vector<std::string> missing;   // referenced but not on disk (as written in the file)
};

// .gltf (buffers, images), .obj (mtllib, map_*), .mtl, Godot .tres/.tscn (ext_resource with relative/res:// paths).
DependencyReport findDependencies(const std::wstring& asset_path, const std::wstring& godot_root = {});

// ---------------------------------------------------------------- H8 release records
struct ReleaseEntry {
    std::string relative_path;  // inside the Workspace, '/' separated
    std::uint64_t size = 0;
    std::string sha256;
    std::string origin;         // original Source file, if known
};

struct ReleaseRecord {
    std::string name;           // "v0.3 demo"
    std::string created;
    std::string app_version;
    std::vector<ReleaseEntry> entries;
    std::map<std::string, std::string> settings;  // engine, import folder, …
};

ReleaseRecord recordRelease(const std::string& name, const std::wstring& workspace_root,
                            const std::map<std::wstring, std::wstring>& origins_by_path, const EngineProgressSink* progress = nullptr);
std::string releaseToJson(const ReleaseRecord& r);
std::optional<ReleaseRecord> releaseFromJson(const std::string& json);

struct ReleaseCheck {
    std::vector<std::string> missing;   // in the record, not on this machine
    std::vector<std::string> changed;   // different content
    std::vector<std::string> extra;     // on disk, not in the record
    int matching = 0;
    bool exact() const noexcept { return missing.empty() && changed.empty(); }
};

ReleaseCheck verifyRelease(const ReleaseRecord& r, const std::wstring& workspace_root, const EngineProgressSink* progress = nullptr);

// ---------------------------------------------------------------- H1 Source pack update review
enum class PackUpdateKind : std::uint8_t { SafeUpdate, Conflict, Unchanged, RemovedInNew, NewInPack };

struct PackUpdateItem {
    PackUpdateKind kind = PackUpdateKind::Unchanged;
    std::string relative;           // inside the pack
    std::wstring old_file, new_file;
    std::wstring workspace_copy;    // Workspace file that came from old_file (if any)
};

// Compares an installed pack (old root) with a new release of it, and the Workspace copies made from it.
//  * SafeUpdate: the Workspace copy is untouched and the pack changed it -> can be updated automatically
//  * Conflict:   both the Workspace copy and the pack changed -> needs a visual decision
std::vector<PackUpdateItem> reviewPackUpdate(const std::wstring& old_root, const std::wstring& new_root,
                                             const std::map<std::wstring, std::wstring>& workspace_by_source);

// ---------------------------------------------------------------- H12 review packages
struct ReviewItem {
    std::string id;           // stable id (sha256 of content)
    std::string name;
    std::wstring path;        // only meaningful in the sender's project
    bool favourite = false;
    std::string comment;
};

// Writes <out>.ptreview (a ZIP): review.json + one PNG preview per asset. No accounts, no server.
bool exportReviewPackage(const std::vector<std::pair<std::wstring, QImage>>& assets, const std::string& title,
                         const std::wstring& out_file, std::string* error_out = nullptr);
struct ReviewPackage {
    std::string title;
    std::vector<ReviewItem> items;
    std::vector<QImage> previews;
};
std::optional<ReviewPackage> openReviewPackage(const std::wstring& file, std::string* error_out = nullptr);
// The reviewer's answers: a small JSON file sent back to the asset owner.
std::string reviewFeedbackJson(const ReviewPackage& p, const std::string& reviewer);
std::optional<std::vector<ReviewItem>> parseReviewFeedback(const std::string& json, std::string* reviewer_out = nullptr);

}  // namespace iao
