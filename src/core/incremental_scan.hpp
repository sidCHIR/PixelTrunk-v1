#pragma once

#include "core/asset_index.hpp"
#include "core/directory_scanner.hpp"

#include <atomic>
#include <optional>
#include <string>
#include <vector>

namespace iao {

struct IncrementalScanResult {
    std::vector<ScannedFolderRaw> folders;
    std::vector<ScannedAssetRaw> assets;
    ScanDiagnostics diagnostics;
    std::size_t directories_listed = 0;  // shallow listings + subtree walks performed
};

// Turns a set of filesystem change notifications into a new raw scan by re-listing only the affected
// directories and reusing everything else from the previous snapshot.
//
// Before this existed, every change notification (an editor saving one sprite, Explorer copying one file)
// re-enumerated the Workspace and every Source from scratch. For large libraries on HDDs, USB drives or
// network shares that meant multi-second rescans for a one-file change.
//
// Returns std::nullopt when a full scan is required instead: a scan root itself changed, a root's
// availability may have changed, there are too many changed paths to be worth it, or the change set
// cannot be attributed to the previous snapshot.
class IncrementalScanner {
public:
    static constexpr std::size_t kMaxChangedPaths = 4000;

    static std::optional<IncrementalScanResult> reconcile(
        const IndexSnapshot& previous,
        const std::vector<std::wstring>& changed_paths,
        const std::atomic<bool>* cancel_flag = nullptr);

    // Converts a published snapshot back to raw scan records (decoded metadata included), so unaffected
    // parts of the library can be carried over without touching the disk.
    static void snapshotToRaw(
        const IndexSnapshot& snapshot,
        std::vector<ScannedFolderRaw>& out_folders,
        std::vector<ScannedAssetRaw>& out_assets);
};

}  // namespace iao
