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

struct ProjectScanOutput {
    std::vector<ScannedFolderRaw> folders;
    std::vector<ScannedAssetRaw> assets;
    bool cancelled = false;
};

class DirectoryScanner {
public:
    static constexpr int kMaxDirectoryDepth = 64;

    // Scan Workspace + all registered Sources of a project using Win32 FindFirstFileExW (LARGE_FETCH).
    // Never follows junctions, symlinks, or reparse points.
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
        const std::atomic<bool>* cancel_flag = nullptr);

    // Lightweight header-only binary probe (reads <= 4 KB; zero pixel decompression!)
    static FastHeaderProbeResult probeImageHeaderFast(std::wstring_view path);

    // Should directory name be excluded from library tree (.iao-recovery, .git, etc.)?
    static bool isExcludedInfrastructureDir(std::wstring_view dir_name) noexcept;
};

}  // namespace iao
