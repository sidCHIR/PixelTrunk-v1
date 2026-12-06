#pragma once

#include "core/types.hpp"

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace iao::platform {

// Path separator used inside PixelTrunk: the native one. Windows builds keep backslashes (as before), Linux builds
// use '/'. Paths built from fixed parts go through nat(), which turns the backslashes of a literal into kSep.
#ifdef _WIN32
inline constexpr wchar_t kSep = L'\\';
inline constexpr const wchar_t* kSepStr = L"\\";
inline constexpr char kSepA = '\\';
#else
inline constexpr wchar_t kSep = L'/';
inline constexpr const wchar_t* kSepStr = L"/";
inline constexpr char kSepA = '/';
#endif
inline std::wstring nat(std::wstring_view s) {
    std::wstring r(s);
#ifndef _WIN32
    for (auto& c : r)
        if (c == L'\\') c = L'/';
#endif
    return r;
}
// Appends `leaf` to `dir` with exactly one separator.
inline std::wstring join(std::wstring_view dir, std::wstring_view leaf) {
    std::wstring r(dir);
    if (!r.empty() && r.back() != kSep) r.push_back(kSep);
    r.append(leaf);
    return r;
}


// Process-level security & desktop integration
void hardenProcessDllSearchOrder() noexcept;
void setWindowsAppUserModelId(const wchar_t* app_id = L"IndieAssetOrganizer.Native.v1") noexcept;

// UTF-8 <-> UTF-16 conversions (lossless Win32 MultiByteToWideChar / WideCharToMultiByte)
std::wstring utf8ToWide(std::string_view utf8);
std::string wideToUtf8(std::wstring_view wide);

// Deterministic OS-consistent Unicode case-folding & ordinal comparisons
std::wstring caseFold(std::wstring_view input);
std::string caseFoldUtf8(std::string_view input);
bool equalsOrdinalIgnoreCase(std::wstring_view a, std::wstring_view b) noexcept;

// Extended-length Win32 path helpers (\\?\ support for >260 char paths)
std::wstring toExtendedPath(std::wstring_view path);
std::wstring stripExtendedPrefix(std::wstring_view path);
std::wstring normalizeSeparators(std::wstring_view path);

// Link/reparse-free canonical path resolution & boundary guards.
//
// hasReparseAttribute() reports the raw FILE_ATTRIBUTE_REPARSE_POINT bit. That bit is ALSO set on
// ordinary files and folders that are not links at all: OneDrive / Cloud Files placeholders (including
// redirected Documents/Desktop folders), Data Deduplication and WOF-compressed files. Safety checks must
// therefore use the link-aware helpers below, which only refuse name-surrogate reparse points
// (symlinks, junctions, mount points) and AppExecLinks — the reparse kinds that can redirect a path.
bool hasReparseAttribute(std::uint32_t win32_attrs) noexcept;
bool isLinkReparseTag(std::uint32_t reparse_tag) noexcept;
bool isLinkReparse(std::uint32_t win32_attrs, std::uint32_t reparse_tag) noexcept;
// Queries the reparse tag only when the reparse bit is set. Fails closed (returns true) when the tag
// cannot be read, so an unreadable reparse point is still treated as a link.
bool pathIsLinkReparse(std::wstring_view path, std::uint32_t win32_attrs);
// Convenience: GetFileAttributesW + pathIsLinkReparse. Returns false for missing paths.
bool pathIsLink(std::wstring_view path);
// Cloud placeholder whose bytes are not on this machine (reading it would trigger a download).
bool isOnlineOnlyPlaceholder(std::uint32_t win32_attrs) noexcept;
bool verifyNoReparseAncestors(std::wstring_view raw_path, std::string* error_out = nullptr);
std::optional<std::wstring> canonicalPath(
    std::wstring_view raw_path,
    bool must_exist,
    std::string* error_out = nullptr);

// Strict segment-aware containment & overlap checks on canonical paths
bool isSubpathOrEqual(std::wstring_view candidate, std::wstring_view root) noexcept;
bool isStrictSubpath(std::wstring_view candidate, std::wstring_view root) noexcept;
bool pathsOverlap(std::wstring_view first, std::wstring_view second) noexcept;

// Windows leaf filename & batch-prefix validation (reserved devices, superscripts, UTF-16 <= 255)
bool validateWindowsLeafName(std::wstring_view name, std::string* error_out = nullptr);
bool validateBatchPrefix(std::wstring_view prefix, std::string* error_out = nullptr);

// Fast 128-bit NTFS/ReFS FileIdentity & CNG hardware-accelerated SHA-256
std::optional<FileIdentity> queryFileIdentity(
    std::wstring_view path,
    std::string* error_out = nullptr);

struct DirEntryIdentity {
    std::wstring name;
    FileIdentity identity;
    bool is_reparse = false;        // link reparse point (symlink / junction / mount point / AppExecLink)
    bool online_only = false;       // cloud placeholder whose content is not stored locally
    std::uint32_t attributes = 0;
    std::uint32_t reparse_tag = 0;
};

// Bulk directory enumeration. Uses FileIdExtdDirectoryInfo (128-bit ids) and falls back to
// FileIdBothDirectoryInfo, then to FindFirstFileExW for filesystems/redirectors that support neither
// (FAT/exFAT on some drivers, several network and virtual drives). Returns std::nullopt only when the
// directory itself cannot be opened or listed. Entries whose names differ only by case are all kept.
std::optional<std::vector<DirEntryIdentity>> enumerateDirectoryEntries(std::wstring_view dir_path);

// Case-folded name -> entry view over enumerateDirectoryEntries (empty map when the directory is unreadable).
std::unordered_map<std::wstring, DirEntryIdentity> enumerateDirectoryIdentities(std::wstring_view dir_path);

std::optional<std::string> sha256FileHex(
    std::wstring_view path,
    std::string* error_out = nullptr);

struct VerifiedFileSnapshot {
    std::wstring path;
    FileIdentity identity;
    std::string sha256_hex;
};

std::optional<VerifiedFileSnapshot> captureVerifiedSnapshot(
    std::wstring_view path,
    std::string* error_out = nullptr);

bool verifyPrimaryStreamOnly(std::wstring_view path, std::string* error_out = nullptr);

// Kernel-enforced no-overwrite rename / move (MoveFileExW with dwFlags == 0)
bool renameNoOverwrite(
    std::wstring_view source_path,
    std::wstring_view target_path,
    std::string* error_out = nullptr);

// Fast variant for tight batch loops whose parent directories were already verified link-free:
// still checks leaf FILE_ATTRIBUTE_REPARSE_POINT and enforces kernel no-overwrite MoveFileExW(..., 0).
bool renameNoOverwritePreverifiedParents(
    std::wstring_view source_path,
    std::wstring_view target_path,
    std::string* error_out = nullptr);

// Native CopyFile2 cross-volume / file copy with progress & no-overwrite
using ByteProgressCallback = std::function<bool(std::uint64_t delta_bytes)>;  // return false to cancel
bool copyFileNoOverwrite(
    std::wstring_view source_path,
    std::wstring_view target_path,
    bool flush_to_disk,
    const ByteProgressCallback& progress_cb = nullptr,
    std::string* error_out = nullptr);

// Atomic private JSON/config file replacement (temp + FlushFileBuffers + MoveFileExW)
bool atomicWriteFile(
    std::wstring_view target_path,
    std::string_view content,
    std::string* error_out = nullptr);

// Windows Recycle Bin (COM IFileOperation with FOFX_RECYCLEONDELETE — never permanently deletes)
using TrashFunction = std::function<bool(const std::wstring& path, std::string* err)>;
bool recycleSingleItemWithShell(const std::wstring& path, std::string* error_out = nullptr);

// Explorer shell integration & OS appearance
bool revealInExplorer(std::wstring_view path);
bool detectWindowsAppsUseLightTheme() noexcept;
bool isWindowsReducedMotionEnabled() noexcept;
std::string generateUuidV4();
std::string generateHexId32();
std::string currentUtcIso8601();
std::wstring userHomeDirectory();
std::wstring defaultNativeDataDirectory();
std::wstring defaultPythonRc62DataDirectory();
std::string currentUserNameUtf8();
std::string sha256BytesHex(const void* data, std::size_t len);

// Cross-process / cross-edition workspace mutation guard
class WorkspaceMutationLock {
public:
    WorkspaceMutationLock() = default;
    ~WorkspaceMutationLock();

    WorkspaceMutationLock(const WorkspaceMutationLock&) = delete;
    WorkspaceMutationLock& operator=(const WorkspaceMutationLock&) = delete;
    WorkspaceMutationLock(WorkspaceMutationLock&& other) noexcept;
    WorkspaceMutationLock& operator=(WorkspaceMutationLock&& other) noexcept;

    bool acquire(std::wstring_view canonical_workspace, std::string* error_out = nullptr);
    void release() noexcept;
    bool isHeld() const noexcept { return mutex_handle_ != nullptr; }

private:
    void* mutex_handle_ = nullptr;
    std::wstring workspace_;
};

}  // namespace iao::platform
