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
    TGA,  // v1.1: Truevision TGA (common for game textures); decoded through the explicit "tga" handler
    // v2.0: 3D models (thumbnails rendered by core/model_render)
    GLB,
    GLTF,
    FBX,
    OBJ,
    // v2.0 wave 2: audio (waveform thumbnails, playback) and fonts (glyph previews)
    WAV,
    OGG,
    MP3,
    FLAC,
    TTF,
    OTF,
    // v2.0: more game-dev image formats (decoded by core/extra_formats or Qt plugins)
    PSD,
    ASE,
    DDS,
    QOI,
    SVG,
    TIFF,
    ICO,
    // v2.3: Blender scenes (read directly, see core/blend_loader)
    BLEND,
};

inline bool isModelFormat(ImageFormat fmt) noexcept {
    return fmt == ImageFormat::GLB || fmt == ImageFormat::GLTF || fmt == ImageFormat::FBX || fmt == ImageFormat::OBJ ||
           fmt == ImageFormat::BLEND;
}
inline bool isAudioFormat(ImageFormat fmt) noexcept {
    return fmt == ImageFormat::WAV || fmt == ImageFormat::OGG || fmt == ImageFormat::MP3 || fmt == ImageFormat::FLAC;
}
inline bool isFontFormat(ImageFormat fmt) noexcept { return fmt == ImageFormat::TTF || fmt == ImageFormat::OTF; }
// Images decoded outside the standard PNG/JPG/WebP/BMP/GIF/TGA path.
inline bool isExtraImageFormat(ImageFormat fmt) noexcept {
    return fmt == ImageFormat::PSD || fmt == ImageFormat::ASE || fmt == ImageFormat::DDS || fmt == ImageFormat::QOI ||
           fmt == ImageFormat::SVG || fmt == ImageFormat::TIFF || fmt == ImageFormat::ICO;
}
// True for formats that are not pixel images (no width/height, own preview).
inline bool isNonImageFormat(ImageFormat fmt) noexcept { return isModelFormat(fmt) || isAudioFormat(fmt) || isFontFormat(fmt); }

inline const char* imageFormatLabel(ImageFormat fmt) noexcept {
    switch (fmt) {
        case ImageFormat::PNG:  return "PNG";
        case ImageFormat::JPG:  return "JPG";
        case ImageFormat::WEBP: return "WEBP";
        case ImageFormat::BMP:  return "BMP";
        case ImageFormat::GIF:  return "GIF";
        case ImageFormat::TGA:  return "TGA";
        case ImageFormat::GLB:  return "GLB";
        case ImageFormat::GLTF: return "GLTF";
        case ImageFormat::FBX:  return "FBX";
        case ImageFormat::OBJ:  return "OBJ";
        case ImageFormat::WAV:  return "WAV";
        case ImageFormat::OGG:  return "OGG";
        case ImageFormat::MP3:  return "MP3";
        case ImageFormat::FLAC: return "FLAC";
        case ImageFormat::TTF:  return "TTF";
        case ImageFormat::OTF:  return "OTF";
        case ImageFormat::PSD:  return "PSD";
        case ImageFormat::ASE:  return "ASE";
        case ImageFormat::DDS:  return "DDS";
        case ImageFormat::QOI:  return "QOI";
        case ImageFormat::SVG:  return "SVG";
        case ImageFormat::TIFF: return "TIFF";
        case ImageFormat::ICO:  return "ICO";
        case ImageFormat::BLEND: return "BLEND";
        default:                return "IMG";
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
    if (low == L"tga") return ImageFormat::TGA;
    if (low == L"glb") return ImageFormat::GLB;
    if (low == L"gltf") return ImageFormat::GLTF;
    if (low == L"fbx") return ImageFormat::FBX;
    if (low == L"obj") return ImageFormat::OBJ;
    if (low == L"wav") return ImageFormat::WAV;
    if (low == L"ogg") return ImageFormat::OGG;
    if (low == L"mp3") return ImageFormat::MP3;
    if (low == L"flac") return ImageFormat::FLAC;
    if (low == L"ttf") return ImageFormat::TTF;
    if (low == L"otf") return ImageFormat::OTF;
    if (low == L"psd") return ImageFormat::PSD;
    if (low == L"ase" || low == L"aseprite") return ImageFormat::ASE;
    if (low == L"dds") return ImageFormat::DDS;
    if (low == L"qoi") return ImageFormat::QOI;
    if (low == L"svg") return ImageFormat::SVG;
    if (low == L"tif" || low == L"tiff") return ImageFormat::TIFF;
    if (low == L"ico") return ImageFormat::ICO;
    if (low == L"blend") return ImageFormat::BLEND;
    return ImageFormat::Unknown;
}

inline bool isSupportedImageExtension(std::wstring_view filename_or_ext) noexcept {
    const auto dot = filename_or_ext.find_last_of(L'.');
    std::wstring_view ext = (dot == std::wstring_view::npos)
                                ? filename_or_ext
                                : filename_or_ext.substr(dot + 1);
    return parseImageFormat(ext) != ImageFormat::Unknown;
}

// TGA has no magic number: accept a header only when every field is in its valid range
// (image types 1/2/3/9/10/11, sane colour-map and pixel depths, non-zero bounded size).
inline bool plausibleTgaHeader(const unsigned char* h, std::size_t n, std::uint32_t* w_out = nullptr,
                               std::uint32_t* h_out = nullptr, bool* alpha_out = nullptr) noexcept {
    if (n < 18) return false;
    const unsigned cmap_type = h[1];
    const unsigned image_type = h[2];
    const unsigned w = static_cast<unsigned>(h[12]) | (static_cast<unsigned>(h[13]) << 8);
    const unsigned ht = static_cast<unsigned>(h[14]) | (static_cast<unsigned>(h[15]) << 8);
    const unsigned bpp = h[16];
    const unsigned alpha_bits = h[17] & 0x0F;
    if (cmap_type > 1) return false;
    if (image_type != 1 && image_type != 2 && image_type != 3 && image_type != 9 && image_type != 10 &&
        image_type != 11) {
        return false;
    }
    if (bpp != 8 && bpp != 15 && bpp != 16 && bpp != 24 && bpp != 32) return false;
    if (w == 0 || ht == 0 || w > 16384 || ht > 16384) return false;
    if ((h[17] & 0xC0) != 0) return false;  // reserved interleave bits
    if (w_out) *w_out = w;
    if (h_out) *h_out = ht;
    if (alpha_out) *alpha_out = (bpp == 32 && alpha_bits > 0) || (bpp == 16 && alpha_bits > 0);
    return true;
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
