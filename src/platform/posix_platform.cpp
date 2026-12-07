// Linux implementation of platform/windows_platform.hpp plus the Win32 file shim (platform/win32_compat.hpp).
// Semantics follow the Windows version: no-overwrite renames are enforced by the kernel (renameat2 NOREPLACE),
// links are never followed, writes are atomic (temp file + fsync + rename), timestamps use FILETIME units so data
// files stay compatible between the two systems.
#ifndef _WIN32

#include "platform/windows_platform.hpp"
#include "platform/win32_compat.hpp"

#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QString>
#include <QUrl>
#include <QUuid>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <linux/fs.h>
#include <pwd.h>
#include <random>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>

namespace {
thread_local DWORD g_last_error = 0;

std::string u8(LPCWSTR p) { return iao::platform::wideToUtf8(p ? std::wstring_view(p) : std::wstring_view()); }

bool renameNoReplace(const std::string& from, const std::string& to) {
#ifdef SYS_renameat2
    if (syscall(SYS_renameat2, AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), RENAME_NOREPLACE) == 0) return true;
    if (errno != EINVAL && errno != ENOSYS) return false;
#endif
    // File systems without RENAME_NOREPLACE: link + unlink for files (atomic no-overwrite), checked rename for dirs.
    struct stat st {};
    if (lstat(from.c_str(), &st) != 0) return false;
    if (!S_ISDIR(st.st_mode)) {
        if (link(from.c_str(), to.c_str()) != 0) return false;
        unlink(from.c_str());
        return true;
    }
    if (access(to.c_str(), F_OK) == 0) {
        errno = EEXIST;
        return false;
    }
    return rename(from.c_str(), to.c_str()) == 0;
}

DWORD attrsOf(const struct stat& st, const std::string& path) {
    DWORD a = 0;
    if (S_ISDIR(st.st_mode)) a |= FILE_ATTRIBUTE_DIRECTORY;
    if (S_ISLNK(st.st_mode)) a |= FILE_ATTRIBUTE_REPARSE_POINT;
    if ((st.st_mode & S_IWUSR) == 0) a |= FILE_ATTRIBUTE_READONLY;
    const auto slash = path.find_last_of('/');
    const std::string leaf = slash == std::string::npos ? path : path.substr(slash + 1);
    if (!leaf.empty() && leaf[0] == '.' && leaf != "." && leaf != "..") a |= FILE_ATTRIBUTE_HIDDEN;
    return a ? a : FILE_ATTRIBUTE_NORMAL;
}

void fillTime(FILETIME& ft, const struct timespec& ts) {
    const std::int64_t v = iao::platform::posixToFileTime(ts.tv_sec, ts.tv_nsec);
    ft.dwLowDateTime = static_cast<DWORD>(v & 0xFFFFFFFF);
    ft.dwHighDateTime = static_cast<DWORD>(static_cast<std::uint64_t>(v) >> 32);
}

struct FindState {
    DIR* dir = nullptr;
    std::string base;
};

bool fillFind(FindState* fs, WIN32_FIND_DATAW* out) {
    while (dirent* e = readdir(fs->dir)) {
        const std::string name = e->d_name;
        const std::string full = fs->base + "/" + name;
        struct stat st {};
        if (lstat(full.c_str(), &st) != 0) continue;
        std::memset(out, 0, sizeof(*out));
        out->dwFileAttributes = attrsOf(st, full);
        out->dwReserved0 = S_ISLNK(st.st_mode) ? IO_REPARSE_TAG_SYMLINK : 0;
        out->nFileSizeLow = static_cast<DWORD>(static_cast<std::uint64_t>(st.st_size) & 0xFFFFFFFF);
        out->nFileSizeHigh = static_cast<DWORD>(static_cast<std::uint64_t>(st.st_size) >> 32);
        fillTime(out->ftLastWriteTime, st.st_mtim);
        fillTime(out->ftCreationTime, st.st_ctim);
        const std::wstring w = iao::platform::utf8ToWide(name);
        const std::size_t n = std::min<std::size_t>(w.size(), 1023);
        std::wmemcpy(out->cFileName, w.data(), n);
        out->cFileName[n] = 0;
        return true;
    }
    return false;
}

}  // namespace

// ================================================================================================ Win32 shim
DWORD GetLastError() { return g_last_error; }
void SetLastError(DWORD c) { g_last_error = c; }

DWORD GetFileAttributesW(LPCWSTR path) {
    const std::string p = u8(path);
    struct stat st {};
    if (lstat(p.c_str(), &st) != 0) {
        g_last_error = iao::platform::win32ErrorFromErrno(errno);
        return INVALID_FILE_ATTRIBUTES;
    }
    return attrsOf(st, p);
}

BOOL MoveFileExW(LPCWSTR from, LPCWSTR to, DWORD flags) {
    const std::string a = u8(from), b = u8(to);
    bool ok = (flags & MOVEFILE_REPLACE_EXISTING) ? rename(a.c_str(), b.c_str()) == 0 : renameNoReplace(a, b);
    if (!ok && errno == EXDEV && (flags & MOVEFILE_COPY_ALLOWED)) {
        std::error_code ec;
        std::filesystem::copy(a, b, (flags & MOVEFILE_REPLACE_EXISTING) ? std::filesystem::copy_options::overwrite_existing
                                                                       : std::filesystem::copy_options::none, ec);
        ok = !ec && std::filesystem::remove(a, ec);
        if (!ok) errno = EIO;
    }
    if (!ok) {
        g_last_error = iao::platform::win32ErrorFromErrno(errno);
        return FALSE;
    }
    if (flags & MOVEFILE_WRITE_THROUGH) {
        const auto slash = b.find_last_of('/');
        const std::string dir = slash == std::string::npos ? std::string(".") : b.substr(0, std::max<std::size_t>(1, slash));
        const int fd = open(dir.c_str(), O_RDONLY | O_DIRECTORY);
        if (fd >= 0) {
            fsync(fd);
            close(fd);
        }
    }
    return TRUE;
}

BOOL DeleteFileW(LPCWSTR path) {
    if (unlink(u8(path).c_str()) != 0) {
        g_last_error = iao::platform::win32ErrorFromErrno(errno);
        return FALSE;
    }
    return TRUE;
}

BOOL RemoveDirectoryW(LPCWSTR path) {
    if (rmdir(u8(path).c_str()) != 0) {
        g_last_error = iao::platform::win32ErrorFromErrno(errno);
        return FALSE;
    }
    return TRUE;
}

BOOL CreateDirectoryW(LPCWSTR path, void*) {
    if (mkdir(u8(path).c_str(), 0755) != 0) {
        g_last_error = iao::platform::win32ErrorFromErrno(errno);
        return FALSE;
    }
    return TRUE;
}

BOOL CopyFileW(LPCWSTR from, LPCWSTR to, BOOL fail_if_exists) {
    std::error_code ec;
    const bool ok = std::filesystem::copy_file(u8(from), u8(to),
                                               fail_if_exists ? std::filesystem::copy_options::none : std::filesystem::copy_options::overwrite_existing, ec);
    if (!ok || ec) {
        g_last_error = ec == std::errc::file_exists ? ERROR_FILE_EXISTS : iao::platform::win32ErrorFromErrno(ec.value());
        return FALSE;
    }
    return TRUE;
}

HANDLE FindFirstFileExW(LPCWSTR pattern, FINDEX_INFO_LEVELS, WIN32_FIND_DATAW* out, FINDEX_SEARCH_OPS, void*, DWORD) {
    std::string p = u8(pattern);
    // Patterns are always "<dir>/*" (or "<dir>\*").
    if (p.size() >= 2 && p.back() == '*' && (p[p.size() - 2] == '/' || p[p.size() - 2] == '\\')) p.resize(p.size() - 2);
    if (p.empty()) p = "/";
    DIR* d = opendir(p.c_str());
    if (!d) {
        g_last_error = iao::platform::win32ErrorFromErrno(errno);
        return INVALID_HANDLE_VALUE;
    }
    auto* fs = new FindState{d, p};
    if (!fillFind(fs, out)) {
        closedir(d);
        delete fs;
        g_last_error = ERROR_FILE_NOT_FOUND;
        return INVALID_HANDLE_VALUE;
    }
    return fs;
}

BOOL FindNextFileW(HANDLE h, WIN32_FIND_DATAW* out) {
    if (!h || h == INVALID_HANDLE_VALUE) return FALSE;
    if (fillFind(static_cast<FindState*>(h), out)) return TRUE;
    g_last_error = ERROR_NO_MORE_FILES;
    return FALSE;
}

BOOL FindClose(HANDLE h) {
    if (!h || h == INVALID_HANDLE_VALUE) return FALSE;
    auto* fs = static_cast<FindState*>(h);
    closedir(fs->dir);
    delete fs;
    return TRUE;
}

ULONGLONG GetTickCount64() {
    return static_cast<ULONGLONG>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
void Sleep(DWORD ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

namespace iao::platform {

std::int64_t posixToFileTime(std::int64_t sec, std::int64_t nsec) { return sec * 10'000'000LL + nsec / 100 + 116444736000000000LL; }

DWORD win32ErrorFromErrno(int e) {
    switch (e) {
        case 0: return ERROR_SUCCESS;
        case ENOENT: return ERROR_FILE_NOT_FOUND;
        case ENOTDIR: return ERROR_PATH_NOT_FOUND;
        case EACCES:
        case EPERM:
        case EROFS: return ERROR_ACCESS_DENIED;
        case EEXIST: return ERROR_ALREADY_EXISTS;
        case ENOTEMPTY: return ERROR_DIR_NOT_EMPTY;
        case EXDEV: return ERROR_NOT_SAME_DEVICE;
        case EBUSY: return ERROR_SHARING_VIOLATION;
        default: return 1000u + static_cast<DWORD>(e);
    }
}

namespace {
std::string errnoMessage(const std::string& prefix, int e) { return prefix + ": " + std::strerror(e); }
std::string utf8Path(std::wstring_view p) { return wideToUtf8(stripExtendedPrefix(p)); }
}  // namespace

// ================================================================================================ platform API
void hardenProcessDllSearchOrder() noexcept {}
void setWindowsAppUserModelId(const wchar_t*) noexcept {}

std::wstring utf8ToWide(std::string_view utf8) {
    return QString::fromUtf8(utf8.data(), static_cast<qsizetype>(utf8.size())).toStdWString();
}
std::string wideToUtf8(std::wstring_view wide) {
    return QString::fromWCharArray(wide.data(), static_cast<qsizetype>(wide.size())).toUtf8().toStdString();
}
std::wstring caseFold(std::wstring_view input) {
    return QString::fromWCharArray(input.data(), static_cast<qsizetype>(input.size())).toLower().toStdWString();
}
std::string caseFoldUtf8(std::string_view input) {
    return QString::fromUtf8(input.data(), static_cast<qsizetype>(input.size())).toLower().toUtf8().toStdString();
}
bool equalsOrdinalIgnoreCase(std::wstring_view a, std::wstring_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (a[i] != b[i] && std::towlower(static_cast<wint_t>(a[i])) != std::towlower(static_cast<wint_t>(b[i]))) return false;
    return true;
}
std::wstring stripExtendedPrefix(std::wstring_view path) { return std::wstring(path); }
std::wstring normalizeSeparators(std::wstring_view path) {
    std::wstring clean(path);
    for (wchar_t& c : clean)
        if (c == L'\\') c = L'/';
    // collapse duplicate slashes
    std::wstring out;
    out.reserve(clean.size());
    for (wchar_t c : clean)
        if (!(c == L'/' && !out.empty() && out.back() == L'/')) out.push_back(c);
    while (out.size() > 1 && out.back() == L'/') out.pop_back();
    return out;
}
std::wstring toExtendedPath(std::wstring_view path) {
    if (path.empty()) return {};
    std::wstring n = normalizeSeparators(path);
    if (!n.empty() && n.front() != L'/') {
        std::error_code ec;
        n = normalizeSeparators((std::filesystem::current_path(ec) / std::filesystem::path(wideToUtf8(n))).wstring());
    }
    return n;
}
bool hasReparseAttribute(std::uint32_t a) noexcept { return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT) != 0; }
// Same rule as Windows (name-surrogate bit 29, plus AppExecLink) so project data moved between systems reads the same.
bool isLinkReparseTag(std::uint32_t tag) noexcept { return (tag & 0x20000000U) != 0 || tag == 0x8000001BU; }
bool isLinkReparse(std::uint32_t a, std::uint32_t tag) noexcept { return hasReparseAttribute(a) && (tag == 0 || isLinkReparseTag(tag)); }
bool pathIsLinkReparse(std::wstring_view path, std::uint32_t) { return pathIsLink(path); }
bool pathIsLink(std::wstring_view path) {
    struct stat st {};
    return lstat(utf8Path(path).c_str(), &st) == 0 && S_ISLNK(st.st_mode);
}
// Linux has no cloud placeholders of its own; the Windows rule is kept so attributes recorded on Windows read the same.
bool isOnlineOnlyPlaceholder(std::uint32_t a) noexcept { return a != INVALID_FILE_ATTRIBUTES && (a & (0x00400000U | 0x00001000U)) != 0; }

bool verifyNoReparseAncestors(std::wstring_view raw_path, std::string* error_out) {
    // Every existing component must be a real directory, not a symlink (same rule as junctions on Windows).
    const std::string p = wideToUtf8(normalizeSeparators(raw_path));
    std::string cur;
    std::size_t i = 0;
    if (!p.empty() && p[0] == '/') {
        cur = "/";
        i = 1;
    }
    while (i <= p.size()) {
        const std::size_t j = p.find('/', i);
        const std::string part = p.substr(i, j == std::string::npos ? std::string::npos : j - i);
        if (!part.empty()) {
            cur += (cur.empty() || cur.back() == '/') ? part : "/" + part;
            struct stat st {};
            if (lstat(cur.c_str(), &st) != 0) break;  // rest doesn't exist yet
            if (S_ISLNK(st.st_mode) && j != std::string::npos) {
                if (error_out) *error_out = "Links are not allowed inside managed folders: " + cur;
                return false;
            }
        }
        if (j == std::string::npos) break;
        i = j + 1;
    }
    return true;
}

std::optional<std::wstring> canonicalPath(std::wstring_view raw_path, bool must_exist, std::string* error_out) {
    if (!verifyNoReparseAncestors(raw_path, error_out)) return std::nullopt;
    const std::wstring abs = toExtendedPath(raw_path);
    const std::string p = wideToUtf8(abs);
    struct stat st {};
    if (lstat(p.c_str(), &st) == 0) {
        if (S_ISLNK(st.st_mode)) {
            if (error_out) *error_out = "Links are not allowed for this operation: " + p;
            return std::nullopt;
        }
        char buf[PATH_MAX];
        if (realpath(p.c_str(), buf)) return normalizeSeparators(utf8ToWide(buf));
        return abs;
    }
    if (must_exist) {
        if (error_out) *error_out = errnoMessage("Path does not exist or is inaccessible: " + p, errno);
        return std::nullopt;
    }
    std::filesystem::path fp(p);
    std::vector<std::string> tail;
    while (!fp.empty() && fp != fp.root_path()) {
        char buf[PATH_MAX];
        if (realpath(fp.c_str(), buf)) {
            std::filesystem::path acc(buf);
            for (auto it = tail.rbegin(); it != tail.rend(); ++it) acc /= *it;
            return normalizeSeparators(utf8ToWide(acc.string()));
        }
        tail.push_back(fp.filename().string());
        fp = fp.parent_path();
    }
    return abs;
}

bool isSubpathOrEqual(std::wstring_view candidate, std::wstring_view root) noexcept {
    const std::wstring c = normalizeSeparators(candidate), r = normalizeSeparators(root);
    if (c.empty() || r.empty() || c.size() < r.size()) return false;
    if (equalsOrdinalIgnoreCase(c, r)) return true;
    if (!equalsOrdinalIgnoreCase(std::wstring_view(c).substr(0, r.size()), r)) return false;
    if (r.back() == L'/') return true;
    return c[r.size()] == L'/';
}
bool isStrictSubpath(std::wstring_view candidate, std::wstring_view root) noexcept {
    return isSubpathOrEqual(candidate, root) && !equalsOrdinalIgnoreCase(normalizeSeparators(candidate), normalizeSeparators(root));
}
bool pathsOverlap(std::wstring_view a, std::wstring_view b) noexcept { return isSubpathOrEqual(a, b) || isSubpathOrEqual(b, a); }

bool validateWindowsLeafName(std::wstring_view name, std::string* error_out) {
    // The Windows rules are kept on Linux so a project can move between the two systems.
    auto fail = [&](std::string_view m) {
        if (error_out) *error_out = std::string(m);
        return false;
    };
    if (name.empty() || name == L"." || name == L"..") return fail("Enter a valid name, not an empty or relative path.");
    if (name.size() > 255) return fail("Name exceeds 255 characters.");
    if (name.back() == L' ' || name.back() == L'.') return fail("Names cannot end with a space or period (Windows can't open them).");
    for (wchar_t ch : name) {
        if (ch < 32) return fail("Name contains invalid control characters.");
        if (ch == L'\\' || ch == L'/' || ch == L':' || ch == L'*' || ch == L'?' || ch == L'"' || ch == L'<' || ch == L'>' || ch == L'|')
            return fail("Name contains characters Windows doesn't allow (\\ / : * ? \" < > |).");
    }
    std::wstring stem(name.substr(0, std::min(name.find(L'.'), name.size())));
    while (!stem.empty() && stem.back() == L' ') stem.pop_back();
    for (auto& c : stem) c = static_cast<wchar_t>(std::towupper(static_cast<wint_t>(c)));
    static const wchar_t* kReserved[] = {L"CON", L"PRN", L"AUX", L"NUL", L"CLOCK$", L"CONIN$", L"CONOUT$"};
    for (const wchar_t* r : kReserved)
        if (stem == r) return fail("Name uses a reserved Windows device name.");
    if (stem.size() == 4 && (stem.starts_with(L"COM") || stem.starts_with(L"LPT")) && ((stem[3] >= L'1' && stem[3] <= L'9') || stem[3] == 0x00B9 || stem[3] == 0x00B2 || stem[3] == 0x00B3))
        return fail("Name uses a reserved Windows device name.");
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
    const std::string p = utf8Path(path);
    struct stat st {};
    if (lstat(p.c_str(), &st) != 0) {
        if (error_out) *error_out = errnoMessage("Cannot inspect file identity: " + p, errno);
        return std::nullopt;
    }
    if (S_ISLNK(st.st_mode)) {
        if (error_out) *error_out = "Links are not allowed: " + p;
        return std::nullopt;
    }
    FileIdentity out;
    out.is_directory = S_ISDIR(st.st_mode);
    out.mtime_100ns = posixToFileTime(st.st_mtim.tv_sec, st.st_mtim.tv_nsec);
    out.ctime_100ns = posixToFileTime(st.st_ctim.tv_sec, st.st_ctim.tv_nsec);
    out.size_bytes = out.is_directory ? 0 : static_cast<std::uint64_t>(st.st_size);
    out.volume_serial = static_cast<std::uint64_t>(st.st_dev);
    out.file_id_low = static_cast<std::uint64_t>(st.st_ino);
    out.file_id_high = 0;
    out.valid = true;
    return out;
}

std::optional<std::vector<DirEntryIdentity>> enumerateDirectoryEntries(std::wstring_view dir_path) {
    const std::string d = utf8Path(dir_path);
    DIR* dir = opendir(d.c_str());
    if (!dir) return std::nullopt;
    std::vector<DirEntryIdentity> out;
    const int dfd = dirfd(dir);
    while (dirent* e = readdir(dir)) {
        if (std::strcmp(e->d_name, ".") == 0 || std::strcmp(e->d_name, "..") == 0) continue;
        struct stat st {};
        if (fstatat(dfd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
        DirEntryIdentity de;
        de.name = utf8ToWide(e->d_name);
        de.attributes = attrsOf(st, e->d_name);
        de.is_reparse = S_ISLNK(st.st_mode);
        de.reparse_tag = de.is_reparse ? IO_REPARSE_TAG_SYMLINK : 0;
        de.identity.is_directory = S_ISDIR(st.st_mode);
        if (de.is_reparse) {
            // A symlink's own lstat isn't a directory; report what it points at, as Windows does for a directory
            // link, so the scanner lists linked folders it skips instead of silently dropping them.
            struct stat target {};
            const std::string full = utf8Path(normalizeSeparators(std::wstring(dir_path) + L"/" + de.name));
            if (::stat(full.c_str(), &target) == 0) de.identity.is_directory = S_ISDIR(target.st_mode);
        }
        de.identity.size_bytes = de.identity.is_directory ? 0 : static_cast<std::uint64_t>(st.st_size);
        de.identity.mtime_100ns = posixToFileTime(st.st_mtim.tv_sec, st.st_mtim.tv_nsec);
        de.identity.ctime_100ns = posixToFileTime(st.st_ctim.tv_sec, st.st_ctim.tv_nsec);
        de.identity.volume_serial = static_cast<std::uint64_t>(st.st_dev);
        de.identity.file_id_low = static_cast<std::uint64_t>(st.st_ino);
        de.identity.valid = !de.is_reparse;
        out.push_back(std::move(de));
    }
    closedir(dir);
    return out;
}

std::unordered_map<std::wstring, DirEntryIdentity> enumerateDirectoryIdentities(std::wstring_view dir_path) {
    std::unordered_map<std::wstring, DirEntryIdentity> out;
    if (auto v = enumerateDirectoryEntries(dir_path))
        for (auto& e : *v) out.emplace(caseFold(e.name), std::move(e));
    return out;
}

std::string sha256BytesHex(const void* data, std::size_t len) {
    return QCryptographicHash::hash(QByteArrayView(static_cast<const char*>(data), static_cast<qsizetype>(len)), QCryptographicHash::Sha256).toHex().toStdString();
}

std::optional<std::string> sha256FileHex(std::wstring_view path, std::string* error_out) {
    QFile f(QString::fromStdWString(std::wstring(path)));
    if (!f.open(QIODevice::ReadOnly)) {
        if (error_out) *error_out = "Cannot read " + wideToUtf8(path);
        return std::nullopt;
    }
    QCryptographicHash h(QCryptographicHash::Sha256);
    if (!h.addData(&f)) {
        if (error_out) *error_out = "Cannot read " + wideToUtf8(path);
        return std::nullopt;
    }
    return h.result().toHex().toStdString();
}

std::optional<VerifiedFileSnapshot> captureVerifiedSnapshot(std::wstring_view path, std::string* error_out) {
    auto id = queryFileIdentity(path, error_out);
    if (!id) return std::nullopt;
    auto hex = sha256FileHex(path, error_out);
    if (!hex) return std::nullopt;
    auto id2 = queryFileIdentity(path, error_out);
    if (!id2 || id2->mtime_100ns != id->mtime_100ns || id2->size_bytes != id->size_bytes) {
        if (error_out) *error_out = "File changed while it was being read: " + wideToUtf8(path);
        return std::nullopt;
    }
    return VerifiedFileSnapshot{std::wstring(path), *id, *hex};
}

bool verifyPrimaryStreamOnly(std::wstring_view, std::string*) { return true; }  // no alternate data streams on Linux

bool renameNoOverwrite(std::wstring_view s, std::wstring_view t, std::string* error_out) {
    if (!verifyNoReparseAncestors(s, error_out) || !verifyNoReparseAncestors(t, error_out)) return false;
    return renameNoOverwritePreverifiedParents(s, t, error_out);
}

bool renameNoOverwritePreverifiedParents(std::wstring_view s, std::wstring_view t, std::string* error_out) {
    const std::string a = utf8Path(s), b = utf8Path(t);
    struct stat st {};
    if (lstat(a.c_str(), &st) != 0) {
        if (error_out) *error_out = errnoMessage("Source missing before rename: " + a, errno);
        return false;
    }
    if (S_ISLNK(st.st_mode)) {
        if (error_out) *error_out = "Links are not allowed: " + a;
        return false;
    }
    if (!renameNoReplace(a, b)) {
        if (error_out) *error_out = errnoMessage(errno == EEXIST ? "Target already exists: " + b : "Rename failed: " + a, errno);
        return false;
    }
    return true;
}

bool copyFileNoOverwrite(std::wstring_view source_path, std::wstring_view target_path, bool flush_to_disk, const ByteProgressCallback& progress_cb,
                         std::string* error_out) {
    const std::string a = utf8Path(source_path), b = utf8Path(target_path);
    const int in = open(a.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (in < 0) {
        if (error_out) *error_out = errnoMessage("Cannot open " + a, errno);
        return false;
    }
    struct stat st {};
    fstat(in, &st);
    const int out = open(b.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, st.st_mode & 0777 ? (st.st_mode & 0777) : 0644);
    if (out < 0) {
        if (error_out) *error_out = errnoMessage("Cannot create " + b, errno);
        close(in);
        return false;
    }
    std::vector<char> buf(1 << 20);
    bool ok = true;
    for (;;) {
        const ssize_t n = read(in, buf.data(), buf.size());
        if (n == 0) break;
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = false;
            if (error_out) *error_out = errnoMessage("Read failed: " + a, errno);
            break;
        }
        ssize_t off = 0;
        while (off < n) {
            const ssize_t w = write(out, buf.data() + off, static_cast<std::size_t>(n - off));
            if (w < 0) {
                if (errno == EINTR) continue;
                ok = false;
                if (error_out) *error_out = errnoMessage("Write failed: " + b, errno);
                break;
            }
            off += w;
        }
        if (!ok) break;
        if (progress_cb && !progress_cb(static_cast<std::uint64_t>(n))) {
            ok = false;
            if (error_out) *error_out = "Cancelled.";
            break;
        }
    }
    if (ok && flush_to_disk && fsync(out) != 0) {
        ok = false;
        if (error_out) *error_out = errnoMessage("fsync failed: " + b, errno);
    }
    if (ok) {
        struct timespec times[2] = {st.st_atim, st.st_mtim};  // keep the modified time like CopyFile does
        futimens(out, times);
    }
    close(out);
    close(in);
    if (!ok) unlink(b.c_str());
    return ok;
}

bool atomicWriteFile(std::wstring_view target_path, std::string_view content, std::string* error_out) {
    if (!verifyNoReparseAncestors(target_path, error_out)) return false;
    const std::filesystem::path dst(utf8Path(normalizeSeparators(target_path)));
    std::error_code ec;
    if (dst.has_parent_path()) std::filesystem::create_directories(dst.parent_path(), ec);
    const std::filesystem::path tmp = dst.parent_path() / ("." + dst.filename().string() + "." + generateHexId32().substr(0, 12) + ".tmp");
    const int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        if (error_out) *error_out = errnoMessage("Cannot create staging file " + tmp.string(), errno);
        return false;
    }
    std::size_t off = 0;
    while (off < content.size()) {
        const ssize_t w = write(fd, content.data() + off, content.size() - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            const int e = errno;
            close(fd);
            unlink(tmp.c_str());
            if (error_out) *error_out = errnoMessage("Write failed", e);
            return false;
        }
        off += static_cast<std::size_t>(w);
    }
    if (fsync(fd) != 0) {
        const int e = errno;
        close(fd);
        unlink(tmp.c_str());
        if (error_out) *error_out = errnoMessage("fsync failed", e);
        return false;
    }
    close(fd);
    if (rename(tmp.c_str(), dst.c_str()) != 0) {
        const int e = errno;
        unlink(tmp.c_str());
        if (error_out) *error_out = errnoMessage("Atomic replace failed for " + dst.string(), e);
        return false;
    }
    if (const int dfd = open(dst.parent_path().empty() ? "." : dst.parent_path().c_str(), O_RDONLY | O_DIRECTORY); dfd >= 0) {
        fsync(dfd);
        close(dfd);
    }
    return true;
}

bool recycleSingleItemWithShell(const std::wstring& path, std::string* error_out) {
    if (!verifyNoReparseAncestors(path, error_out)) return false;
    // freedesktop.org Trash (what Files / Dolphin / Thunar show as "Trash").
    QString in_trash;
    if (!QFile::moveToTrash(QString::fromStdWString(path), &in_trash)) {
        if (error_out) *error_out = "Couldn't move to the Trash: " + wideToUtf8(path);
        return false;
    }
    return true;
}

bool revealInExplorer(std::wstring_view path) {
    const QString p = QString::fromStdWString(std::wstring(path));
    // Ask the file manager to select the item (Nautilus, Dolphin, Nemo… implement FileManager1); else open the folder.
    if (QProcess::execute(QStringLiteral("dbus-send"), {QStringLiteral("--session"), QStringLiteral("--dest=org.freedesktop.FileManager1"),
                                                      QStringLiteral("--type=method_call"), QStringLiteral("/org/freedesktop/FileManager1"),
                                                      QStringLiteral("org.freedesktop.FileManager1.ShowItems"),
                                                      QStringLiteral("array:string:%1").arg(QUrl::fromLocalFile(p).toString()),
                                                      QStringLiteral("string:")}) == 0)
        return true;
    const QFileInfo fi(p);
    return QDesktopServices::openUrl(QUrl::fromLocalFile(fi.isDir() ? p : fi.absolutePath()));
}

bool detectWindowsAppsUseLightTheme() noexcept {
    const QByteArray gtk = qgetenv("GTK_THEME").toLower();
    if (gtk.contains("dark")) return false;
    QProcess p;
    p.start(QStringLiteral("gsettings"), {QStringLiteral("get"), QStringLiteral("org.gnome.desktop.interface"), QStringLiteral("color-scheme")});
    if (p.waitForFinished(800) && p.readAllStandardOutput().contains("dark")) return false;
    return true;
}
bool isWindowsReducedMotionEnabled() noexcept { return false; }

std::string generateUuidV4() { return QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString(); }
std::string generateHexId32() { return QUuid::createUuid().toString(QUuid::Id128).toStdString(); }

std::string currentUtcIso8601() {
    const auto now = std::chrono::system_clock::now();
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()) % 1000000;
    const std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm t{};
    gmtime_r(&tt, &t);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d.%06lld+00:00", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min,
                  t.tm_sec, static_cast<long long>(us.count()));
    return buf;
}

std::wstring userHomeDirectory() { return normalizeSeparators(QDir::homePath().toStdWString()); }
std::wstring defaultNativeDataDirectory() {
    // Linux convention: $XDG_DATA_HOME/PixelTrunk (normally ~/.local/share/PixelTrunk). A folder from an earlier
    // build in the home directory keeps being used so nothing is lost.
    const std::wstring legacy = userHomeDirectory() + L"/.indie_asset_organizer_native";
    if (QFileInfo(QString::fromStdWString(legacy)).isDir()) return legacy;
    QString xdg = qEnvironmentVariable("XDG_DATA_HOME");
    if (xdg.isEmpty() || !QDir::isAbsolutePath(xdg)) xdg = QDir::homePath() + QStringLiteral("/.local/share");
    return normalizeSeparators(QString(xdg + QStringLiteral("/PixelTrunk")).toStdWString());
}
std::wstring defaultPythonRc62DataDirectory() { return userHomeDirectory() + L"/.indie_asset_organizer"; }
std::string currentUserNameUtf8() {
    if (const passwd* pw = getpwuid(getuid()); pw && pw->pw_name) return pw->pw_name;
    return "user";
}

// ---------------------------------------------------------------------------- WorkspaceMutationLock (flock)
WorkspaceMutationLock::~WorkspaceMutationLock() { release(); }
WorkspaceMutationLock::WorkspaceMutationLock(WorkspaceMutationLock&& o) noexcept : mutex_handle_(o.mutex_handle_), workspace_(std::move(o.workspace_)) {
    o.mutex_handle_ = nullptr;
}
WorkspaceMutationLock& WorkspaceMutationLock::operator=(WorkspaceMutationLock&& o) noexcept {
    if (this != &o) {
        release();
        mutex_handle_ = o.mutex_handle_;
        workspace_ = std::move(o.workspace_);
        o.mutex_handle_ = nullptr;
    }
    return *this;
}
bool WorkspaceMutationLock::acquire(std::wstring_view canonical_workspace, std::string* error_out) {
    release();
    const std::string folded = wideToUtf8(caseFold(normalizeSeparators(canonical_workspace)));
    const std::string digest = sha256BytesHex(folded.data(), folded.size()).substr(0, 24);
    QString dir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (dir.isEmpty()) dir = QDir::tempPath();
    const std::string file = QString(dir + QStringLiteral("/pixeltrunk_ws_%1.lock").arg(QString::fromStdString(digest))).toStdString();
    const int fd = open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) {
        if (error_out) *error_out = errnoMessage("Cannot create the Workspace lock", errno);
        return false;
    }
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        if (error_out) *error_out = "Another PixelTrunk process is currently changing this Workspace.";
        return false;
    }
    mutex_handle_ = reinterpret_cast<void*>(static_cast<std::intptr_t>(fd + 1));  // +1 so fd 0 isn't "null"
    workspace_ = canonical_workspace;
    return true;
}
void WorkspaceMutationLock::release() noexcept {
    if (mutex_handle_ != nullptr) {
        const int fd = static_cast<int>(reinterpret_cast<std::intptr_t>(mutex_handle_)) - 1;
        flock(fd, LOCK_UN);
        close(fd);
        mutex_handle_ = nullptr;
    }
    workspace_.clear();
}

}  // namespace iao::platform

#endif  // !_WIN32
