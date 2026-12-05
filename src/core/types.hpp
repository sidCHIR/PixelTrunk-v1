#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace iao {

using AssetId = std::uint64_t;
using FolderId = std::uint32_t;

inline constexpr AssetId kInvalidAssetId = 0;
inline constexpr FolderId kInvalidFolderId = 0;

enum class ScopeKind : std::uint8_t {
    Workspace = 0,
    Source = 1,
};

enum class ItemScopeClass : std::uint8_t {
    Unowned = 0,
    WorkspaceFileOrSub = 1,
    WorkspaceRoot = 2,
    SourceFileOrSub = 3,
    SourceRoot = 4,
};

enum class ImageFormat : std::uint8_t {
    Unknown = 0,
    PNG,
    JPG,
    WEBP,
    BMP,
    GIF,
};

inline const char* imageFormatLabel(ImageFormat fmt) noexcept {
    switch (fmt) {
        case ImageFormat::PNG:  return "PNG";
        case ImageFormat::JPG:  return "JPG";
        case ImageFormat::WEBP: return "WEBP";
        case ImageFormat::BMP:  return "BMP";
        case ImageFormat::GIF:  return "GIF";
        default:                return "PNG";
    }
}

inline ImageFormat parseImageFormat(std::wstring_view ext_or_name) noexcept {
    std::wstring low;
    low.reserve(ext_or_name.size());
    for (wchar_t ch : ext_or_name) {
        if (ch == L'.') continue;
        low.push_back((ch >= L'A' && ch <= L'Z') ? static_cast<wchar_t>(ch - L'A' + L'a') : ch);
    }
    if (low == L"png") return ImageFormat::PNG;
    if (low == L"jpg" || low == L"jpeg") return ImageFormat::JPG;
    if (low == L"webp") return ImageFormat::WEBP;
    if (low == L"bmp") return ImageFormat::BMP;
    if (low == L"gif") return ImageFormat::GIF;
    return ImageFormat::Unknown;
}

inline bool isSupportedImageExtension(std::wstring_view filename_or_ext) noexcept {
    const auto dot = filename_or_ext.find_last_of(L'.');
    std::wstring_view ext = (dot == std::wstring_view::npos)
                                ? filename_or_ext
                                : filename_or_ext.substr(dot + 1);
    return parseImageFormat(ext) != ImageFormat::Unknown;
}

// 128-bit Windows NTFS/ReFS File Identity + Volume Serial + Size + Timestamps
struct FileIdentity {
    std::uint64_t volume_serial = 0;
    std::uint64_t file_id_low = 0;
    std::uint64_t file_id_high = 0;
    std::uint64_t size_bytes = 0;
    std::int64_t mtime_100ns = 0;
    std::int64_t ctime_100ns = 0;
    bool is_directory = false;
    bool valid = false;

    bool sameObject(const FileIdentity& other) const noexcept {
        return valid && other.valid &&
               volume_serial == other.volume_serial &&
               file_id_low == other.file_id_low &&
               file_id_high == other.file_id_high;
    }

    // Relocated check: NTFS rename/move preserves volume_serial, file_id, size, and mtime,
    // while ctime (change time) may legitimately advance on Windows NTFS metadata rename.
    bool matchesRelocated(const FileIdentity& other) const noexcept {
        return sameObject(other) &&
               size_bytes == other.size_bytes &&
               mtime_100ns == other.mtime_100ns &&
               is_directory == other.is_directory;
    }

    bool matchesExact(const FileIdentity& other) const noexcept {
        return matchesRelocated(other) && ctime_100ns == other.ctime_100ns;
    }
};

struct CollectionItem {
    std::string id;
    std::string name;
    std::string color_hex = "#4F8CFF";
    int sort_order = 0;
};

struct SavedSearchItem {
    std::string id;
    std::string name;
    std::string query;
    std::string fmt = "ALL";
    std::string dimension_filter = "ANY";     // ANY, SMALL, MEDIUM, LARGE, HD
    std::string transparency_filter = "ANY";  // ANY, ALPHA, OPAQUE
    bool favorites_only = false;
    std::string tag;
    std::string orientation = "ANY";          // ANY, SQUARE, LANDSCAPE, PORTRAIT
};

struct HiddenItemRecord {
    std::wstring path;
    std::wstring path_cf;
    bool is_dir = false;
    std::string hidden_at;
    bool exists_on_disk = true;
};

enum class OperationPhase : std::uint8_t {
    Queued = 0,
    Validating,
    Running,
    Finalizing,
    Completed,
    CompletedWithFailures,
    Failed,
    RecoveryRequired,
};

inline const char* phaseDisplayText(OperationPhase p) noexcept {
    switch (p) {
        case OperationPhase::Queued:                return "Queued";
        case OperationPhase::Validating:            return "Validating";
        case OperationPhase::Running:               return "Running";
        case OperationPhase::Finalizing:            return "Finalizing";
        case OperationPhase::Completed:             return "Completed";
        case OperationPhase::CompletedWithFailures: return "Completed with failures";
        case OperationPhase::Failed:                return "Failed";
        case OperationPhase::RecoveryRequired:      return "Recovery required";
    }
    return "Running";
}

inline bool isTerminalPhase(OperationPhase p) noexcept {
    return p == OperationPhase::Completed ||
           p == OperationPhase::CompletedWithFailures ||
           p == OperationPhase::Failed ||
           p == OperationPhase::RecoveryRequired;
}

// Toolkit-independent progress snapshot (Milestone G contract)
struct OperationProgress {
    std::string operation_id;
    std::string operation_type;
    std::string project_id;
    std::int64_t total_files = 0;
    std::int64_t completed_files = 0;
    std::int64_t failed_files = 0;
    std::int64_t skipped_files = 0;
    std::uint64_t bytes_transferred = 0;
    std::uint64_t total_bytes = 0;
    OperationPhase current_phase = OperationPhase::Queued;
    std::string current_status;
    std::string current_item;

    std::int64_t processedFiles() const noexcept {
        const auto raw = completed_files + failed_files + skipped_files;
        return (total_files > 0 && raw > total_files) ? total_files : raw;
    }

    int percent() const noexcept {
        if (total_files <= 0) {
            return isTerminalPhase(current_phase) ? 100 : 0;
        }
        const auto pct = (processedFiles() * 100) / total_files;
        if (pct < 0) return 0;
        if (pct > 100) return 100;
        return static_cast<int>(pct);
    }
};

struct MetadataPathUpdate {
    std::string kind;  // "file_rename", "file_move", "folder_rename", "folder_move", "source_reconnect", "unhide_items"
    std::wstring old_path;
    std::wstring new_path;
    bool is_dir = false;
    std::vector<std::pair<std::wstring, std::wstring>> descendant_mappings;
    std::vector<std::wstring> paths;
};

struct ConfirmationRequest {
    std::string kind;
    std::string title;
    std::string message;
    std::vector<std::wstring> paths;
    std::optional<std::wstring> destination;
    bool undoable = true;
    bool default_cancel = true;
};

enum class CollisionChoice : std::uint8_t {
    Cancel = 0,
    RenameCopy = 1,
    SkipExisting = 2,
};

struct CompletedItemInfo {
    std::wstring source;
    std::wstring target;
    bool is_dir = false;
};

struct FailedItemInfo {
    std::wstring path;
    std::string error;
};

struct OperationOutcome {
    bool ok = false;
    bool cancelled = false;
    bool requires_recovery_review = false;
    std::string message;
    std::vector<CompletedItemInfo> completed;
    std::vector<FailedItemInfo> failed;
    std::vector<std::wstring> skipped;
    std::uint64_t bytes_transferred = 0;
    std::vector<MetadataPathUpdate> metadata_updates;
};

inline std::string formatByteSize(std::uint64_t bytes) {
    char buf[64];
    if (bytes < 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
        return buf;
    }
    const double kb = static_cast<double>(bytes) / 1024.0;
    if (kb < 1024.0) {
        std::snprintf(buf, sizeof(buf), "%.1f KB", kb);
        return buf;
    }
    const double mb = kb / 1024.0;
    if (mb < 1024.0) {
        std::snprintf(buf, sizeof(buf), "%.2f MB", mb);
        return buf;
    }
    std::snprintf(buf, sizeof(buf), "%.2f GB", mb / 1024.0);
    return buf;
}

}  // namespace iao
