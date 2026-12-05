#include "platform/windows_platform.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <bcrypt.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <userenv.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <random>
#include <vector>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "user32.lib")

namespace iao::platform {

namespace {

std::string formatWin32Error(DWORD code, std::string_view prefix) {
    wchar_t* msg_buf = nullptr;
    const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    const DWORD len = FormatMessageW(flags, nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                                     reinterpret_cast<LPWSTR>(&msg_buf), 0, nullptr);
    std::string detail;
    if (len > 0 && msg_buf != nullptr) {
        std::wstring_view wv(msg_buf, len);
        while (!wv.empty() && (wv.back() == L'\r' || wv.back() == L'\n' || wv.back() == L' ')) {
            wv.remove_suffix(1);
        }
        detail = wideToUtf8(wv);
    }
    if (msg_buf != nullptr) {
        LocalFree(msg_buf);
    }
    char num[32];
    std::snprintf(num, sizeof(num), " (WinError %lu)", static_cast<unsigned long>(code));
    std::string out(prefix);
    if (!detail.empty()) {
        out += ": ";
        out += detail;
    }
    out += num;
    return out;
}

struct ScopedHandle {
    HANDLE h = INVALID_HANDLE_VALUE;
    ScopedHandle() = default;
    explicit ScopedHandle(HANDLE handle) : h(handle) {}
    ~ScopedHandle() {
        if (h != INVALID_HANDLE_VALUE && h != nullptr) {
            CloseHandle(h);
        }
    }
    ScopedHandle(const ScopedHandle&) = delete;
    ScopedHandle& operator=(const ScopedHandle&) = delete;
    bool valid() const noexcept { return h != INVALID_HANDLE_VALUE && h != nullptr; }
};

bool isReservedDeviceStem(std::wstring_view stem_raw) noexcept {
    while (!stem_raw.empty() && stem_raw.back() == L' ') {
        stem_raw.remove_suffix(1);
    }
    if (stem_raw.empty()) return false;
    std::wstring up;
    up.reserve(stem_raw.size());
    for (wchar_t ch : stem_raw) {
        up.push_back((ch >= L'a' && ch <= L'z') ? static_cast<wchar_t>(ch - L'a' + L'A') : ch);
    }
    if (up == L"CON" || up == L"PRN" || up == L"AUX" || up == L"NUL" ||
        up == L"CLOCK$" || up == L"CONIN$" || up == L"CONOUT$") {
        return true;
    }
    if (up.size() == 4 && (up.starts_with(L"COM") || up.starts_with(L"LPT"))) {
        const wchar_t d = up[3];
        if ((d >= L'1' && d <= L'9') || d == 0x00B9 || d == 0x00B2 || d == 0x00B3) {
            return true;
        }
    }
    return false;
}

}  // namespace

void hardenProcessDllSearchOrder() noexcept {
    SetDllDirectoryW(L"");
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
}

void setWindowsAppUserModelId(const wchar_t* app_id) noexcept {
    if (app_id != nullptr) {
        SetCurrentProcessExplicitAppUserModelID(app_id);
    }
}

std::wstring utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

std::string wideToUtf8(std::wstring_view wide) {
    if (wide.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring caseFold(std::wstring_view input) {
    if (input.empty()) return {};
    const int needed = LCMapStringEx(
        LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE,
        input.data(), static_cast<int>(input.size()),
        nullptr, 0, nullptr, nullptr, 0);
    if (needed <= 0) {
        std::wstring fallback(input);
        for (wchar_t& c : fallback) c = static_cast<wchar_t>(std::towlower(c));
        return fallback;
    }
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    LCMapStringEx(
        LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE,
        input.data(), static_cast<int>(input.size()),
        out.data(), needed, nullptr, nullptr, 0);
    return out;
}

std::string caseFoldUtf8(std::string_view input) {
    return wideToUtf8(caseFold(utf8ToWide(input)));
}

bool equalsOrdinalIgnoreCase(std::wstring_view a, std::wstring_view b) noexcept {
    if (a.size() != b.size()) return false;
    return CompareStringOrdinal(
               a.data(), static_cast<int>(a.size()),
               b.data(), static_cast<int>(b.size()),
               TRUE) == CSTR_EQUAL;
}

std::wstring stripExtendedPrefix(std::wstring_view path) {
    if (path.starts_with(L"\\\\?\\UNC\\")) {
        std::wstring out = L"\\\\";
        out.append(path.substr(8));
        return out;
    }
    if (path.starts_with(L"\\\\?\\")) {
        return std::wstring(path.substr(4));
    }
    return std::wstring(path);
}

std::wstring normalizeSeparators(std::wstring_view path) {
    std::wstring clean = stripExtendedPrefix(path);
    for (wchar_t& c : clean) {
        if (c == L'/') c = L'\\';
    }
    // Trim non-root trailing backslashes
    while (clean.size() > 3 && clean.back() == L'\\') {
        if (clean.size() == 3 && clean[1] == L':') break;
        clean.pop_back();
    }
    return clean;
}

std::wstring toExtendedPath(std::wstring_view path) {
    if (path.empty()) return {};
    if (path.starts_with(L"\\\\?\\")) return std::wstring(path);
    std::wstring norm = normalizeSeparators(path);
    // Obtain full path first so \\?\ prefix is always absolute & normalized
    const DWORD needed = GetFullPathNameW(norm.c_str(), 0, nullptr, nullptr);
    if (needed > 0) {
        std::wstring full(needed, L'\0');
        const DWORD written = GetFullPathNameW(norm.c_str(), needed, full.data(), nullptr);
        if (written > 0 && written < needed) {
            full.resize(written);
            norm = std::move(full);
        }
    }
    if (norm.size() < 240) {
        return norm;
    }
    if (norm.starts_with(L"\\\\")) {
        return L"\\\\?\\UNC\\" + norm.substr(2);
    }
    return L"\\\\?\\" + norm;
}

bool hasReparseAttribute(std::uint32_t win32_attrs) noexcept {
    return win32_attrs != INVALID_FILE_ATTRIBUTES &&
           (win32_attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

bool verifyNoReparseAncestors(std::wstring_view raw_path, std::string* error_out) {
    if (raw_path.empty()) {
        if (error_out) *error_out = "Empty filesystem path.";
        return false;
    }
    const std::wstring norm = normalizeSeparators(raw_path);
    const DWORD full_len = GetFullPathNameW(norm.c_str(), 0, nullptr, nullptr);
    std::wstring abs_path = norm;
    if (full_len > 0) {
        std::wstring buf(full_len, L'\0');
        const DWORD written = GetFullPathNameW(norm.c_str(), full_len, buf.data(), nullptr);
        if (written > 0 && written < full_len) {
            buf.resize(written);
            abs_path = std::move(buf);
        }
    }

    // Walk every prefix from drive root down to leaf
    std::size_t pos = 0;
    if (abs_path.size() >= 3 && abs_path[1] == L':' && abs_path[2] == L'\\') {
        pos = 3;
    } else if (abs_path.starts_with(L"\\\\")) {
        // UNC \\server\share\...
        pos = abs_path.find(L'\\', 2);
        if (pos != std::wstring::npos) {
            pos = abs_path.find(L'\\', pos + 1);
            pos = (pos == std::wstring::npos) ? abs_path.size() : pos + 1;
        } else {
            pos = abs_path.size();
        }
    }

    auto checkComponent = [&](const std::wstring& prefix) -> bool {
        const std::wstring ext = toExtendedPath(prefix);
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (!GetFileAttributesExW(ext.c_str(), GetFileExInfoStandard, &fad)) {
            const DWORD err = GetLastError();
            if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
                return true;  // Non-existent trailing segment is permitted for target paths
            }
            return true;
        }
        if (hasReparseAttribute(fad.dwFileAttributes)) {
            if (error_out) {
                *error_out = "Links/reparse points are not allowed for this operation: " + wideToUtf8(prefix);
            }
            return false;
        }
        return true;
    };

    if (pos > 0 && pos <= abs_path.size()) {
        if (!checkComponent(abs_path.substr(0, pos))) return false;
    }

    while (pos < abs_path.size()) {
        const std::size_t next_sep = abs_path.find(L'\\', pos);
        const std::size_t end = (next_sep == std::wstring::npos) ? abs_path.size() : next_sep;
        if (end > pos) {
            if (!checkComponent(abs_path.substr(0, end))) return false;
        }
        if (next_sep == std::wstring::npos) break;
        pos = next_sep + 1;
    }
    return true;
}

std::optional<std::wstring> canonicalPath(
    std::wstring_view raw_path,
    bool must_exist,
    std::string* error_out) {
    if (!verifyNoReparseAncestors(raw_path, error_out)) {
        return std::nullopt;
    }
    const std::wstring ext = toExtendedPath(raw_path);
    ScopedHandle h(CreateFileW(
        ext.c_str(),
        0,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
        nullptr));

    if (h.valid()) {
        BY_HANDLE_FILE_INFORMATION bhfi{};
        if (GetFileInformationByHandle(h.h, &bhfi) && hasReparseAttribute(bhfi.dwFileAttributes)) {
            if (error_out) {
                *error_out = "Links/reparse points are not allowed for this operation: " + wideToUtf8(raw_path);
            }
            return std::nullopt;
        }
        const DWORD needed = GetFinalPathNameByHandleW(h.h, nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (needed > 0) {
            std::wstring final_buf(needed, L'\0');
            const DWORD written = GetFinalPathNameByHandleW(h.h, final_buf.data(), needed, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
            if (written > 0 && written < needed) {
                final_buf.resize(written);
                return normalizeSeparators(final_buf);
            }
        }
    } else if (must_exist) {
        const DWORD err = GetLastError();
        if (error_out) {
            *error_out = formatWin32Error(err, "Path does not exist or is inaccessible: " + wideToUtf8(raw_path));
        }
        return std::nullopt;
    }

    // Non-existent path: resolve closest existing ancestor and append remaining clean segments
    std::filesystem::path p(normalizeSeparators(raw_path));
    std::vector<std::wstring> tail;
    std::filesystem::path cur = p;
    while (!cur.empty() && cur != cur.root_path()) {
        std::string sub_err;
        auto resolved_cur = canonicalPath(cur.wstring(), true, &sub_err);
        if (resolved_cur.has_value()) {
            std::filesystem::path acc(*resolved_cur);
            for (auto it = tail.rbegin(); it != tail.rend(); ++it) {
                acc /= *it;
            }
            return normalizeSeparators(acc.wstring());
        }
        if (sub_err.find("reparse") != std::string::npos) {
            if (error_out) *error_out = sub_err;
            return std::nullopt;
        }
        tail.push_back(cur.filename().wstring());
        cur = cur.parent_path();
    }
    const DWORD full_len = GetFullPathNameW(ext.c_str(), 0, nullptr, nullptr);
    if (full_len > 0) {
        std::wstring buf(full_len, L'\0');
        const DWORD written = GetFullPathNameW(ext.c_str(), full_len, buf.data(), nullptr);
        if (written > 0 && written < full_len) {
            buf.resize(written);
            return normalizeSeparators(buf);
        }
    }
    return normalizeSeparators(raw_path);
}

bool isSubpathOrEqual(std::wstring_view candidate, std::wstring_view root) noexcept {
    const std::wstring c = normalizeSeparators(candidate);
    const std::wstring r = normalizeSeparators(root);
    if (c.empty() || r.empty() || c.size() < r.size()) return false;
    if (equalsOrdinalIgnoreCase(c, r)) return true;
    if (!equalsOrdinalIgnoreCase(std::wstring_view(c).substr(0, r.size()), r)) {
        return false;
    }
    if (r.back() == L'\\') return true;
    return c[r.size()] == L'\\';
}

bool isStrictSubpath(std::wstring_view candidate, std::wstring_view root) noexcept {
    return isSubpathOrEqual(candidate, root) &&
           !equalsOrdinalIgnoreCase(normalizeSeparators(candidate), normalizeSeparators(root));
}

bool pathsOverlap(std::wstring_view first, std::wstring_view second) noexcept {
    return isSubpathOrEqual(first, second) || isSubpathOrEqual(second, first);
}

bool validateWindowsLeafName(std::wstring_view name, std::string* error_out) {
    auto fail = [&](std::string_view msg) {
        if (error_out) *error_out = std::string(msg);
        return false;
    };
    if (name.empty() || name == L"." || name == L"..") {
        return fail("Enter a valid Windows name, not an empty or relative path.");
    }
    if (name.size() > 255) {
        return fail("Name exceeds 255 UTF-16 characters.");
    }
    if (name.back() == L' ' || name.back() == L'.') {
        return fail("Windows filenames and folder names cannot end with a space or period.");
    }
    for (std::size_t i = 0; i < name.size(); ++i) {
        const wchar_t ch = name[i];
        if (ch < 32) {
            return fail("Name contains invalid control characters.");
        }
        if (ch == L'\\' || ch == L'/' || ch == L':' || ch == L'*' ||
            ch == L'?' || ch == L'"' || ch == L'<' || ch == L'>' || ch == L'|') {
            return fail("Name contains forbidden Windows filename characters (\\ / : * ? \" < > |).");
        }
        // Reject unpaired UTF-16 surrogates
        if (ch >= 0xD800 && ch <= 0xDBFF) {
            if (i + 1 >= name.size() || name[i + 1] < 0xDC00 || name[i + 1] > 0xDFFF) {
                return fail("Name contains invalid Unicode surrogate characters.");
            }
            ++i;
        } else if (ch >= 0xDC00 && ch <= 0xDFFF) {
            return fail("Name contains invalid Unicode surrogate characters.");
        }
    }
    const std::size_t dot = name.find(L'.');
    const std::wstring_view stem = (dot == std::wstring_view::npos) ? name : name.substr(0, dot);
    if (isReservedDeviceStem(stem)) {
        return fail("Name uses a reserved Windows device name (CON, PRN, AUX, NUL, COM1-9, LPT1-9).");
    }
    return true;
}

bool validateBatchPrefix(std::wstring_view prefix, std::string* error_out) {
    if (prefix.size() > 240) {
        if (error_out) *error_out = "Batch rename prefix is too long.";
        return false;
    }
    return validateWindowsLeafName(prefix, error_out);
}

std::optional<FileIdentity> queryFileIdentity(std::wstring_view path, std::string* error_out) {
    const std::wstring ext = toExtendedPath(path);
    ScopedHandle h(CreateFileW(
        ext.c_str(),
        FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
        nullptr));
    if (!h.valid()) {
        if (error_out) *error_out = formatWin32Error(GetLastError(), "Cannot inspect file identity: " + wideToUtf8(path));
        return std::nullopt;
    }

    FILE_BASIC_INFO basic{};
    if (!GetFileInformationByHandleEx(h.h, FileBasicInfo, &basic, sizeof(basic))) {
        if (error_out) *error_out = formatWin32Error(GetLastError(), "Cannot query FileBasicInfo");
        return std::nullopt;
    }
    if (hasReparseAttribute(basic.FileAttributes)) {
        if (error_out) *error_out = "Links/reparse points are not allowed: " + wideToUtf8(path);
        return std::nullopt;
    }

    FileIdentity out{};
    out.is_directory = (basic.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    out.mtime_100ns = basic.LastWriteTime.QuadPart;
    out.ctime_100ns = basic.ChangeTime.QuadPart;

    if (!out.is_directory) {
        LARGE_INTEGER sz{};
        if (!GetFileSizeEx(h.h, &sz)) {
            if (error_out) *error_out = formatWin32Error(GetLastError(), "Cannot query file size");
            return std::nullopt;
        }
        out.size_bytes = static_cast<std::uint64_t>(sz.QuadPart);
    }

    FILE_ID_INFO id_info{};
    if (GetFileInformationByHandleEx(h.h, FileIdInfo, &id_info, sizeof(id_info))) {
        out.volume_serial = id_info.VolumeSerialNumber;
        std::memcpy(&out.file_id_low, id_info.FileId.Identifier, 8);
        std::memcpy(&out.file_id_high, id_info.FileId.Identifier + 8, 8);
        out.valid = true;
    } else {
        BY_HANDLE_FILE_INFORMATION bhfi{};
        if (!GetFileInformationByHandle(h.h, &bhfi)) {
            if (error_out) *error_out = formatWin32Error(GetLastError(), "Cannot query BY_HANDLE_FILE_INFORMATION");
            return std::nullopt;
        }
        out.volume_serial = bhfi.dwVolumeSerialNumber;
        out.file_id_low = (static_cast<std::uint64_t>(bhfi.nFileIndexHigh) << 32) | bhfi.nFileIndexLow;
        out.file_id_high = 0;
        out.valid = true;
    }
    return out;
}

std::unordered_map<std::wstring, DirEntryIdentity> enumerateDirectoryIdentities(std::wstring_view dir_path) {
    std::unordered_map<std::wstring, DirEntryIdentity> out;
    const std::wstring ext = toExtendedPath(dir_path);
    ScopedHandle h(CreateFileW(
        ext.c_str(),
        FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
        nullptr));
    if (!h.valid()) {
        return out;
    }

    std::uint64_t vol_serial = 0;
    FILE_ID_INFO dir_id{};
    if (GetFileInformationByHandleEx(h.h, FileIdInfo, &dir_id, sizeof(dir_id))) {
        vol_serial = dir_id.VolumeSerialNumber;
    } else {
        BY_HANDLE_FILE_INFORMATION bhfi{};
        if (GetFileInformationByHandle(h.h, &bhfi)) {
            vol_serial = bhfi.dwVolumeSerialNumber;
        }
    }

    alignas(8) std::vector<unsigned char> buf(65536);
    bool first = true;
    bool use_extd = true;

    while (true) {
        const FILE_INFO_BY_HANDLE_CLASS cls =
            use_extd ? (first ? FileIdExtdDirectoryRestartInfo : FileIdExtdDirectoryInfo)
                     : (first ? FileIdBothDirectoryRestartInfo : FileIdBothDirectoryInfo);

        if (!GetFileInformationByHandleEx(h.h, cls, buf.data(), static_cast<DWORD>(buf.size()))) {
            if (first && use_extd) {
                use_extd = false;
                continue;
            }
            break;
        }
        first = false;

        const unsigned char* ptr = buf.data();
        while (true) {
            ULONG next_offset = 0;
            std::wstring name;
            DWORD attrs = 0;
            std::uint64_t sz = 0;
            std::int64_t mtime = 0;
            std::int64_t ctime = 0;
            std::uint64_t fid_lo = 0;
            std::uint64_t fid_hi = 0;

            if (use_extd) {
                const auto* info = reinterpret_cast<const FILE_ID_EXTD_DIR_INFO*>(ptr);
                next_offset = info->NextEntryOffset;
                name.assign(info->FileName, info->FileNameLength / sizeof(wchar_t));
                attrs = info->FileAttributes;
                sz = static_cast<std::uint64_t>(info->EndOfFile.QuadPart);
                mtime = info->LastWriteTime.QuadPart;
                ctime = info->ChangeTime.QuadPart;
                std::memcpy(&fid_lo, info->FileId.Identifier, 8);
                std::memcpy(&fid_hi, info->FileId.Identifier + 8, 8);
            } else {
                const auto* info = reinterpret_cast<const FILE_ID_BOTH_DIR_INFO*>(ptr);
                next_offset = info->NextEntryOffset;
                name.assign(info->FileName, info->FileNameLength / sizeof(wchar_t));
                attrs = info->FileAttributes;
                sz = static_cast<std::uint64_t>(info->EndOfFile.QuadPart);
                mtime = info->LastWriteTime.QuadPart;
                ctime = info->ChangeTime.QuadPart;
                fid_lo = static_cast<std::uint64_t>(info->FileId.QuadPart);
                fid_hi = 0;
            }

            if (name != L"." && name != L"..") {
                DirEntryIdentity entry;
                entry.name = name;
                entry.is_reparse = hasReparseAttribute(attrs);
                entry.identity.is_directory = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
                entry.identity.size_bytes = entry.identity.is_directory ? 0 : sz;
                entry.identity.mtime_100ns = mtime;
                entry.identity.ctime_100ns = ctime;
                entry.identity.volume_serial = vol_serial;
                entry.identity.file_id_low = fid_lo;
                entry.identity.file_id_high = fid_hi;
                entry.identity.valid = !entry.is_reparse;
                out.emplace(caseFold(name), std::move(entry));
            }

            if (next_offset == 0) break;
            ptr += next_offset;
        }
    }
    return out;
}

std::string sha256BytesHex(const void* data, std::size_t len) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::array<unsigned char, 32> digest{};
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0) {
        if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
            if (len > 0) {
                BCryptHashData(hash, static_cast<PUCHAR>(const_cast<void*>(data)), static_cast<ULONG>(len), 0);
            }
            BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0);
            BCryptDestroyHash(hash);
        }
        BCryptCloseAlgorithmProvider(alg, 0);
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.resize(64);
    for (std::size_t i = 0; i < 32; ++i) {
        out[i * 2] = kHex[(digest[i] >> 4) & 0xF];
        out[i * 2 + 1] = kHex[digest[i] & 0xF];
    }
    return out;
}

std::optional<std::string> sha256FileHex(std::wstring_view path, std::string* error_out) {
    const std::wstring ext = toExtendedPath(path);
    ScopedHandle h(CreateFileW(
        ext.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OPEN_REPARSE_POINT,
        nullptr));
    if (!h.valid()) {
        if (error_out) *error_out = formatWin32Error(GetLastError(), "Cannot open file for SHA-256: " + wideToUtf8(path));
        return std::nullopt;
    }

    BY_HANDLE_FILE_INFORMATION bhfi{};
    if (!GetFileInformationByHandle(h.h, &bhfi)) {
        if (error_out) *error_out = formatWin32Error(GetLastError(), "Cannot inspect open file");
        return std::nullopt;
    }
    if (hasReparseAttribute(bhfi.dwFileAttributes) || (bhfi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        if (error_out) *error_out = "Only regular link-free files can be hashed: " + wideToUtf8(path);
        return std::nullopt;
    }

    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) {
        if (error_out) *error_out = "BCryptOpenAlgorithmProvider(SHA256) failed.";
        return std::nullopt;
    }
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) != 0) {
        BCryptCloseAlgorithmProvider(alg, 0);
        if (error_out) *error_out = "BCryptCreateHash failed.";
        return std::nullopt;
    }

    std::vector<unsigned char> buf(1024 * 1024);
    DWORD bytes_read = 0;
    bool read_ok = true;
    while (true) {
        if (!ReadFile(h.h, buf.data(), static_cast<DWORD>(buf.size()), &bytes_read, nullptr)) {
            read_ok = false;
            if (error_out) *error_out = formatWin32Error(GetLastError(), "ReadFile failed during SHA-256");
            break;
        }
        if (bytes_read == 0) break;
        if (BCryptHashData(hash, buf.data(), bytes_read, 0) != 0) {
            read_ok = false;
            if (error_out) *error_out = "BCryptHashData failed.";
            break;
        }
    }

    std::array<unsigned char, 32> digest{};
    if (read_ok && BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) != 0) {
        read_ok = false;
        if (error_out) *error_out = "BCryptFinishHash failed.";
    }
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(alg, 0);

    if (!read_ok) return std::nullopt;

    static constexpr char kHex[] = "0123456789abcdef";
    std::string hex(64, '0');
    for (std::size_t i = 0; i < 32; ++i) {
        hex[i * 2] = kHex[(digest[i] >> 4) & 0xF];
        hex[i * 2 + 1] = kHex[digest[i] & 0xF];
    }
    return hex;
}

std::optional<VerifiedFileSnapshot> captureVerifiedSnapshot(
    std::wstring_view path,
    std::string* error_out) {
    if (!verifyNoReparseAncestors(path, error_out)) return std::nullopt;
    auto before = queryFileIdentity(path, error_out);
    if (!before.has_value()) return std::nullopt;
    if (before->is_directory) {
        if (error_out) *error_out = "Only regular files are supported: " + wideToUtf8(path);
        return std::nullopt;
    }
    auto digest = sha256FileHex(path, error_out);
    if (!digest.has_value()) return std::nullopt;
    auto after = queryFileIdentity(path, error_out);
    if (!after.has_value()) return std::nullopt;
    if (!before->matchesExact(*after)) {
        if (error_out) *error_out = "File changed concurrently during verification: " + wideToUtf8(path);
        return std::nullopt;
    }
    return VerifiedFileSnapshot{normalizeSeparators(path), *after, *digest};
}

bool verifyPrimaryStreamOnly(std::wstring_view path, std::string* error_out) {
    const std::wstring ext = toExtendedPath(path);
    WIN32_FIND_STREAM_DATA fsd{};
    HANDLE h = FindFirstStreamW(ext.c_str(), FindStreamInfoStandard, &fsd, 0);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        if (err == ERROR_HANDLE_EOF) {
            return true;
        }
        if (error_out) *error_out = formatWin32Error(err, "Cannot verify NTFS streams; operation refused: " + wideToUtf8(path));
        return false;
    }
    bool ok = true;
    do {
        const std::wstring_view sname(fsd.cStreamName);
        if (!equalsOrdinalIgnoreCase(sname, L"::$DATA") &&
            !equalsOrdinalIgnoreCase(sname, L":Zone.Identifier:$DATA")) {
            ok = false;
            if (error_out) {
                *error_out = "File contains an NTFS alternate data stream (" + wideToUtf8(sname) +
                             "); destructive unlinking refused: " + wideToUtf8(path);
            }
            break;
        }
    } while (FindNextStreamW(h, &fsd));

    if (ok) {
        const DWORD err = GetLastError();
        if (err != ERROR_HANDLE_EOF) {
            ok = false;
            if (error_out) *error_out = formatWin32Error(err, "Incomplete NTFS stream enumeration");
        }
    }
    FindClose(h);
    return ok;
}

bool renameNoOverwrite(
    std::wstring_view source_path,
    std::wstring_view target_path,
    std::string* error_out) {
    if (!verifyNoReparseAncestors(source_path, error_out) ||
        !verifyNoReparseAncestors(target_path, error_out)) {
        return false;
    }
    return renameNoOverwritePreverifiedParents(source_path, target_path, error_out);
}

bool renameNoOverwritePreverifiedParents(
    std::wstring_view source_path,
    std::wstring_view target_path,
    std::string* error_out) {
    const std::wstring src_ext = toExtendedPath(source_path);
    const std::wstring dst_ext = toExtendedPath(target_path);

    const DWORD src_attrs = GetFileAttributesW(src_ext.c_str());
    if (src_attrs == INVALID_FILE_ATTRIBUTES) {
        if (error_out) *error_out = formatWin32Error(GetLastError(), "Source missing before rename: " + wideToUtf8(source_path));
        return false;
    }
    if (hasReparseAttribute(src_attrs)) {
        if (error_out) *error_out = "Links/reparse points are not allowed: " + wideToUtf8(source_path);
        return false;
    }

    // MoveFileExW with dwFlags == 0 strictly refuses cross-volume moves AND refuses overwriting existing targets!
    if (!MoveFileExW(src_ext.c_str(), dst_ext.c_str(), 0)) {
        const DWORD err = GetLastError();
        if (error_out) {
            *error_out = formatWin32Error(err, "No-overwrite rename failed (" + wideToUtf8(source_path) +
                                                   " -> " + wideToUtf8(target_path) + ")");
        }
        return false;
    }
    return true;
}

namespace {

struct CopyCallbackCtx {
    const ByteProgressCallback* cb = nullptr;
    std::uint64_t last_transferred = 0;
};

COPYFILE2_MESSAGE_ACTION CALLBACK copyFile2ProgressRoutine(
    const COPYFILE2_MESSAGE* message,
    PVOID callback_context) noexcept {
    if (message == nullptr || callback_context == nullptr) {
        return COPYFILE2_PROGRESS_CONTINUE;
    }
    auto* ctx = static_cast<CopyCallbackCtx*>(callback_context);
    if (ctx->cb != nullptr && *ctx->cb && message->Type == COPYFILE2_CALLBACK_CHUNK_FINISHED) {
        const std::uint64_t cur = message->Info.ChunkFinished.uliTotalBytesTransferred.QuadPart;
        const std::uint64_t delta = (cur >= ctx->last_transferred) ? (cur - ctx->last_transferred) : 0;
        ctx->last_transferred = cur;
        if (delta > 0 && !(*ctx->cb)(delta)) {
            return COPYFILE2_PROGRESS_CANCEL;
        }
    }
    return COPYFILE2_PROGRESS_CONTINUE;
}

}  // namespace

bool copyFileNoOverwrite(
    std::wstring_view source_path,
    std::wstring_view target_path,
    bool flush_to_disk,
    const ByteProgressCallback& progress_cb,
    std::string* error_out) {
    if (!verifyNoReparseAncestors(source_path, error_out) ||
        !verifyNoReparseAncestors(target_path, error_out)) {
        return false;
    }
    const std::wstring src_ext = toExtendedPath(source_path);
    const std::wstring dst_ext = toExtendedPath(target_path);

    CopyCallbackCtx ctx{&progress_cb, 0};
    COPYFILE2_EXTENDED_PARAMETERS params{};
    params.dwSize = sizeof(params);
    params.dwCopyFlags = COPY_FILE_FAIL_IF_EXISTS | COPY_FILE_OPEN_SOURCE_FOR_WRITE;
    params.pfCancel = nullptr;
    params.pProgressRoutine = progress_cb ? &copyFile2ProgressRoutine : nullptr;
    params.pvCallbackContext = progress_cb ? &ctx : nullptr;

    HRESULT hr = CopyFile2(src_ext.c_str(), dst_ext.c_str(), &params);
    if (FAILED(hr) && hr == HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED)) {
        // Source may be read-only (e.g. Source folder asset): retry without OPEN_SOURCE_FOR_WRITE
        params.dwCopyFlags = COPY_FILE_FAIL_IF_EXISTS;
        ctx.last_transferred = 0;
        hr = CopyFile2(src_ext.c_str(), dst_ext.c_str(), &params);
    }
    if (FAILED(hr)) {
        if (error_out) {
            *error_out = formatWin32Error(HRESULT_CODE(hr), "CopyFile2 failed: " + wideToUtf8(target_path));
        }
        return false;
    }

    if (flush_to_disk) {
        ScopedHandle h(CreateFileW(
            dst_ext.c_str(),
            GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr));
        if (h.valid()) {
            FlushFileBuffers(h.h);
        }
    }
    return true;
}

bool atomicWriteFile(
    std::wstring_view target_path,
    std::string_view content,
    std::string* error_out) {
    if (!verifyNoReparseAncestors(target_path, error_out)) {
        return false;
    }
    std::filesystem::path dst(normalizeSeparators(target_path));
    std::error_code ec;
    if (dst.has_parent_path()) {
        std::filesystem::create_directories(dst.parent_path(), ec);
    }
    const std::wstring tmp_name = L"." + dst.filename().wstring() + L"." + utf8ToWide(generateHexId32().substr(0, 12)) + L".tmp";
    const std::filesystem::path tmp_path = dst.parent_path() / tmp_name;
    const std::wstring tmp_ext = toExtendedPath(tmp_path.wstring());

    {
        ScopedHandle h(CreateFileW(
            tmp_ext.c_str(),
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL,
            nullptr));
        if (!h.valid()) {
            if (error_out) *error_out = formatWin32Error(GetLastError(), "Cannot create staging metadata file");
            return false;
        }
        std::size_t offset = 0;
        while (offset < content.size()) {
            const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(content.size() - offset, 1024 * 1024));
            DWORD written = 0;
            if (!WriteFile(h.h, content.data() + offset, chunk, &written, nullptr) || written != chunk) {
                const DWORD err = GetLastError();
                CloseHandle(h.h);
                h.h = INVALID_HANDLE_VALUE;
                DeleteFileW(tmp_ext.c_str());
                if (error_out) *error_out = formatWin32Error(err, "WriteFile failed on metadata staging file");
                return false;
            }
            offset += written;
        }
        if (!FlushFileBuffers(h.h)) {
            const DWORD err = GetLastError();
            CloseHandle(h.h);
            h.h = INVALID_HANDLE_VALUE;
            DeleteFileW(tmp_ext.c_str());
            if (error_out) *error_out = formatWin32Error(err, "FlushFileBuffers failed on metadata staging file");
            return false;
        }
    }

    const std::wstring dst_ext = toExtendedPath(dst.wstring());
    if (!MoveFileExW(tmp_ext.c_str(), dst_ext.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD err = GetLastError();
        DeleteFileW(tmp_ext.c_str());
        if (error_out) *error_out = formatWin32Error(err, "Atomic replace failed for " + wideToUtf8(dst.wstring()));
        return false;
    }
    return true;
}

bool recycleSingleItemWithShell(const std::wstring& path, std::string* error_out) {
    if (!verifyNoReparseAncestors(path, error_out)) {
        return false;
    }
    const std::wstring norm = normalizeSeparators(path);
    const HRESULT co_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool need_uninit = SUCCEEDED(co_hr);

    IFileOperation* file_op = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&file_op));
    if (FAILED(hr) || file_op == nullptr) {
        if (need_uninit) CoUninitialize();
        if (error_out) *error_out = formatWin32Error(HRESULT_CODE(hr), "Cannot initialize Windows Shell IFileOperation");
        return false;
    }

    // FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE strictly requires Recycle Bin; never permanently deletes!
    const DWORD flags = FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT | FOFX_EARLYFAILURE;
    hr = file_op->SetOperationFlags(flags);

    IShellItem* shell_item = nullptr;
    if (SUCCEEDED(hr)) {
        hr = SHCreateItemFromParsingName(norm.c_str(), nullptr, IID_PPV_ARGS(&shell_item));
    }
    if (SUCCEEDED(hr) && shell_item != nullptr) {
        hr = file_op->DeleteItem(shell_item, nullptr);
    }
    if (SUCCEEDED(hr)) {
        hr = file_op->PerformOperations();
    }
    BOOL aborted = FALSE;
    if (SUCCEEDED(hr)) {
        file_op->GetAnyOperationsAborted(&aborted);
    }

    if (shell_item != nullptr) shell_item->Release();
    file_op->Release();
    if (need_uninit) CoUninitialize();

    if (FAILED(hr) || aborted) {
        if (error_out) {
            *error_out = aborted
                             ? ("Recycle Bin operation was aborted for " + wideToUtf8(norm))
                             : formatWin32Error(HRESULT_CODE(hr), "Windows Recycle Bin refused item (original left untouched): " + wideToUtf8(norm));
        }
        return false;
    }

    // Confirm item was actually removed from its original location
    if (GetFileAttributesW(toExtendedPath(norm).c_str()) != INVALID_FILE_ATTRIBUTES) {
        if (error_out) *error_out = "Recycle Bin did not remove item: " + wideToUtf8(norm);
        return false;
    }
    return true;
}

bool revealInExplorer(std::wstring_view path) {
    const std::wstring norm = normalizeSeparators(path);
    const DWORD attrs = GetFileAttributesW(toExtendedPath(norm).c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        return false;
    }
    const HRESULT co_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool need_uninit = SUCCEEDED(co_hr);

    bool ok = false;
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        HINSTANCE res = ShellExecuteW(nullptr, L"open", norm.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        ok = reinterpret_cast< std::intptr_t >(res) > 32;
    } else {
        PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(norm.c_str());
        if (pidl != nullptr) {
            ok = SUCCEEDED(SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0));
            ILFree(pidl);
        }
    }
    if (need_uninit) CoUninitialize();
    return ok;
}

bool detectWindowsAppsUseLightTheme() noexcept {
    HKEY key = nullptr;
    if (RegOpenKeyExW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            0, KEY_READ, &key) == ERROR_SUCCESS) {
        DWORD val = 0;
        DWORD sz = sizeof(val);
        const LSTATUS st = RegQueryValueExW(key, L"AppsUseLightTheme", nullptr, nullptr, reinterpret_cast<LPBYTE>(&val), &sz);
        RegCloseKey(key);
        if (st == ERROR_SUCCESS) {
            return val == 1;
        }
    }
    return false;
}

bool isWindowsReducedMotionEnabled() noexcept {
    BOOL anim_enabled = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &anim_enabled, 0)) {
        return anim_enabled == FALSE;
    }
    return false;
}

std::string generateUuidV4() {
    unsigned char b[16]{};
    if (BCryptGenRandom(nullptr, b, sizeof(b), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        std::random_device rd;
        for (auto& x : b) x = static_cast<unsigned char>(rd() & 0xFF);
    }
    b[6] = static_cast<unsigned char>((b[6] & 0x0F) | 0x40);
    b[8] = static_cast<unsigned char>((b[8] & 0x3F) | 0x80);
    char out[37];
    std::snprintf(
        out, sizeof(out),
        "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
        b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
    return out;
}

std::string generateHexId32() {
    unsigned char b[16]{};
    BCryptGenRandom(nullptr, b, sizeof(b), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(32, '0');
    for (std::size_t i = 0; i < 16; ++i) {
        out[i * 2] = kHex[(b[i] >> 4) & 0xF];
        out[i * 2 + 1] = kHex[b[i] & 0xF];
    }
    return out;
}

std::string currentUtcIso8601() {
    const auto now = std::chrono::system_clock::now();
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()) % 1000000;
    const std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm utc_tm{};
    gmtime_s(&utc_tm, &tt);
    char buf[64];
    std::snprintf(
        buf, sizeof(buf),
        "%04d-%02d-%02dT%02d:%02d:%02d.%06lld+00:00",
        utc_tm.tm_year + 1900, utc_tm.tm_mon + 1, utc_tm.tm_mday,
        utc_tm.tm_hour, utc_tm.tm_min, utc_tm.tm_sec,
        static_cast<long long>(us.count()));
    return buf;
}

std::wstring userHomeDirectory() {
    PWSTR known_path = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &known_path)) && known_path != nullptr) {
        std::wstring res(known_path);
        CoTaskMemFree(known_path);
        return normalizeSeparators(res);
    }
    wchar_t env_buf[MAX_PATH]{};
    const DWORD n = GetEnvironmentVariableW(L"USERPROFILE", env_buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        return normalizeSeparators(std::wstring_view(env_buf, n));
    }
    return L".";
}

std::wstring defaultNativeDataDirectory() {
    return userHomeDirectory() + L"\\.indie_asset_organizer_native";
}

std::wstring defaultPythonRc62DataDirectory() {
    return userHomeDirectory() + L"\\.indie_asset_organizer";
}

std::string currentUserNameUtf8() {
    wchar_t buf[256]{};
    DWORD sz = 256;
    if (GetUserNameW(buf, &sz) && sz > 1) {
        return wideToUtf8(std::wstring_view(buf, sz - 1));
    }
    return "user";
}

// ---------------------------------------------------------------------------
// WorkspaceMutationLock
// ---------------------------------------------------------------------------
WorkspaceMutationLock::~WorkspaceMutationLock() {
    release();
}

WorkspaceMutationLock::WorkspaceMutationLock(WorkspaceMutationLock&& other) noexcept
    : mutex_handle_(other.mutex_handle_), workspace_(std::move(other.workspace_)) {
    other.mutex_handle_ = nullptr;
}

WorkspaceMutationLock& WorkspaceMutationLock::operator=(WorkspaceMutationLock&& other) noexcept {
    if (this != &other) {
        release();
        mutex_handle_ = other.mutex_handle_;
        workspace_ = std::move(other.workspace_);
        other.mutex_handle_ = nullptr;
    }
    return *this;
}

bool WorkspaceMutationLock::acquire(std::wstring_view canonical_workspace, std::string* error_out) {
    release();
    const std::string folded = wideToUtf8(caseFold(normalizeSeparators(canonical_workspace)));
    const std::string digest = sha256BytesHex(folded.data(), folded.size()).substr(0, 24);
    const std::wstring mutex_name = L"Local\\iao_ws_lock_" + utf8ToWide(digest);

    HANDLE h = CreateMutexW(nullptr, FALSE, mutex_name.c_str());
    if (h == nullptr) {
        if (error_out) *error_out = formatWin32Error(GetLastError(), "Cannot create Workspace lock mutex");
        return false;
    }
    const DWORD wait_res = WaitForSingleObject(h, 0);
    if (wait_res != WAIT_OBJECT_0 && wait_res != WAIT_ABANDONED) {
        CloseHandle(h);
        if (error_out) {
            *error_out = "Another Indie Asset Organizer process is currently mutating this Workspace.";
        }
        return false;
    }
    mutex_handle_ = h;
    workspace_ = canonical_workspace;
    return true;
}

void WorkspaceMutationLock::release() noexcept {
    if (mutex_handle_ != nullptr) {
        ReleaseMutex(static_cast<HANDLE>(mutex_handle_));
        CloseHandle(static_cast<HANDLE>(mutex_handle_));
        mutex_handle_ = nullptr;
    }
    workspace_.clear();
}

}  // namespace iao::platform
