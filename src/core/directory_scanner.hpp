#pragma once

#include "core/asset_index.hpp"
#include "core/project_registry.hpp"
#include "core/types.hpp"

#include <atomic>
#include <string>
#include <vector>

namespace iao {

struct FastHeaderProbeResult {
    bool ok = false;
    ImageFormat fmt = ImageFormat::Unknown;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    bool has_alpha = false;
};

// What a scan could not index, so the UI can explain "missing" folders instead of hiding them silently.
struct ScanDiagnostics {
    std::vector<std::wstring> skipped_links;    // symlinks / junctions / mount points (never followed)
    std::vector<std::wstring> unreadable_dirs;  // access denied, disconnected share, I/O error
    std::vector<std::wstring> depth_limited;    // folders deeper than kMaxDirectoryDepth
    std::size_t online_only_files = 0;          // cloud placeholders indexed without downloading them

    bool empty() const noexcept {
        return skipped_links.empty() && unreadable_dirs.empty() && depth_limited.empty();
    }
    void merge(ScanDiagnostics&& other);
};

struct ProjectScanOutput {
    std::vector<ScannedFolderRaw> folders;
    std::vector<ScannedAssetRaw> assets;
    ScanDiagnostics diagnostics;
    bool cancelled = false;
};

class DirectoryScanner {
public:
    static constexpr int kMaxDirectoryDepth = 64;

    // Scan Workspace + all registered Sources of a project. Directories are enumerated by a small pool of
    // worker threads (directory listing is latency-bound, especially on network and USB drives).
    // Never follows junctions, symlinks or mount points; OneDrive/Cloud Files placeholders are regular
    // entries. Output is deterministic: folders and assets are sorted by case-folded path.
    // probe_headers_inline: read image headers (<= 64 KB each) for every asset during the scan.
    static ProjectScanOutput scanProjectRoots(
        const ProjectEntry& project,
        bool probe_headers_inline = false,
        const std::atomic<bool>* cancel_flag = nullptr);

    // Scan a single root tree (Workspace or Source)
    static void scanRootTree(
        std::wstring_view raw_root,
        ScopeKind scope,
        std::vector<ScannedFolderRaw>& out_folders,
        std::vector<ScannedAssetRaw>& out_assets,
        bool probe_headers_inline = false,
        const std::atomic<bool>* cancel_flag = nullptr,
        ScanDiagnostics* diagnostics = nullptr);

    // Walks the tree below `dir_path` (excluding `dir_path` itself) and appends its folders and assets.
    // `base_depth` is the depth of dir_path below its scan root (depth limit bookkeeping).
    static void walkSubtree(
        const std::wstring& dir_path,
        ScopeKind scope,
        int base_depth,
        std::vector<ScannedFolderRaw>& out_folders,
        std::vector<ScannedAssetRaw>& out_assets,
        bool probe_headers_inline = false,
        const std::atomic<bool>* cancel_flag = nullptr,
        ScanDiagnostics* diagnostics = nullptr);

    // Lists one directory (non-recursive): child folders and image assets directly inside it.
    // Returns false when the directory cannot be listed.
    static bool listDirectory(
        const std::wstring& dir_path,
        ScopeKind scope,
        int depth,
        std::vector<ScannedFolderRaw>& out_child_folders,
        std::vector<ScannedAssetRaw>& out_assets,
        ScanDiagnostics* diagnostics = nullptr);

    // Probes headers of every not-yet-probed, locally available asset using the scan worker pool.
    // Returns the indices of assets that were probed by this call.
    static std::vector<std::size_t> probeHeaders(
        std::vector<ScannedAssetRaw>& assets,
        const std::atomic<bool>* cancel_flag = nullptr);

    // Lightweight header-only binary probe (zero pixel decompression). Reads the first 4 KB; JPEG files
    // whose frame header sits behind large EXIF/XMP/ICC segments are followed segment-by-segment.
    static FastHeaderProbeResult probeImageHeaderFast(std::wstring_view path);
    static FastHeaderProbeResult probeImageHeaderFastUnguarded(std::wstring_view path);

    // Should directory name be excluded from library tree (.iao-recovery, .git, etc.)?
    static bool isExcludedInfrastructureDir(std::wstring_view dir_name) noexcept;

    // Should a file be skipped as PixelTrunk's own staging/temp artifact?
    static bool isInternalTempFile(std::wstring_view file_name) noexcept;

    // Worker threads used for directory enumeration.
    static unsigned int scanWorkerCount() noexcept;
};

}  // namespace iao
