#pragma once
// On Windows this is <windows.h>. On Linux it provides the small set of Win32 file functions PixelTrunk's core uses
// (attributes, no-overwrite / replacing moves, directory listing, delete, mkdir, copy, last-error codes), implemented
// on POSIX with the same semantics, so the filesystem engine, undo and recovery logic stay a single code path.
// Paths are UTF-32 wchar_t on Linux; they are converted to UTF-8 at this boundary.

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else

#include <cstdint>
#include <cwchar>

using DWORD = std::uint32_t;
using BOOL = int;
using HANDLE = void*;
using LPCWSTR = const wchar_t*;
using ULONGLONG = unsigned long long;
#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
#define WINAPI
#define MAX_PATH 260
#define INVALID_HANDLE_VALUE (reinterpret_cast<HANDLE>(static_cast<std::intptr_t>(-1)))
#define INVALID_FILE_ATTRIBUTES (static_cast<DWORD>(0xFFFFFFFFu))

#define FILE_ATTRIBUTE_READONLY 0x00000001u
#define FILE_ATTRIBUTE_HIDDEN 0x00000002u
#define FILE_ATTRIBUTE_SYSTEM 0x00000004u
#define FILE_ATTRIBUTE_DIRECTORY 0x00000010u
#define FILE_ATTRIBUTE_ARCHIVE 0x00000020u
#define FILE_ATTRIBUTE_NORMAL 0x00000080u
#define FILE_ATTRIBUTE_REPARSE_POINT 0x00000400u
#define FILE_ATTRIBUTE_OFFLINE 0x00001000u
#define FILE_ATTRIBUTE_RECALL_ON_OPEN 0x00040000u
#define FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS 0x00400000u
#define IO_REPARSE_TAG_SYMLINK 0xA000000Cu
#define IO_REPARSE_TAG_MOUNT_POINT 0xA0000003u

#define MOVEFILE_REPLACE_EXISTING 0x1u
#define MOVEFILE_COPY_ALLOWED 0x2u
#define MOVEFILE_WRITE_THROUGH 0x8u

#define ERROR_SUCCESS 0u
#define ERROR_FILE_NOT_FOUND 2u
#define ERROR_PATH_NOT_FOUND 3u
#define ERROR_ACCESS_DENIED 5u
#define ERROR_NOT_SAME_DEVICE 17u
#define ERROR_NO_MORE_FILES 18u
#define ERROR_HANDLE_EOF 38u
#define ERROR_NETNAME_DELETED 64u
#define ERROR_FILE_EXISTS 80u
#define ERROR_DIR_NOT_EMPTY 145u
#define ERROR_ALREADY_EXISTS 183u
#define ERROR_NOTIFY_ENUM_DIR 1022u
#define ERROR_SHARING_VIOLATION 32u

struct FILETIME {
    DWORD dwLowDateTime;
    DWORD dwHighDateTime;
};
struct WIN32_FIND_DATAW {
    DWORD dwFileAttributes;
    FILETIME ftCreationTime;
    FILETIME ftLastAccessTime;
    FILETIME ftLastWriteTime;
    DWORD nFileSizeHigh;
    DWORD nFileSizeLow;
    DWORD dwReserved0;  // reparse tag
    DWORD dwReserved1;
    wchar_t cFileName[1024];
    wchar_t cAlternateFileName[14];
};
enum FINDEX_INFO_LEVELS { FindExInfoStandard, FindExInfoBasic };
enum FINDEX_SEARCH_OPS { FindExSearchNameMatch, FindExSearchLimitToDirectories };
#define FIND_FIRST_EX_LARGE_FETCH 0x2u

DWORD GetLastError();
void SetLastError(DWORD code);
DWORD GetFileAttributesW(LPCWSTR path);
BOOL MoveFileExW(LPCWSTR from, LPCWSTR to, DWORD flags);
BOOL DeleteFileW(LPCWSTR path);
BOOL RemoveDirectoryW(LPCWSTR path);
BOOL CreateDirectoryW(LPCWSTR path, void* security);
BOOL CopyFileW(LPCWSTR from, LPCWSTR to, BOOL fail_if_exists);
HANDLE FindFirstFileExW(LPCWSTR pattern, FINDEX_INFO_LEVELS, WIN32_FIND_DATAW* out, FINDEX_SEARCH_OPS, void*, DWORD);
BOOL FindNextFileW(HANDLE h, WIN32_FIND_DATAW* out);
BOOL FindClose(HANDLE h);
ULONGLONG GetTickCount64();
void Sleep(DWORD ms);

namespace iao::platform {
// FILETIME-compatible 100 ns ticks since 1601 from a POSIX time.
std::int64_t posixToFileTime(std::int64_t sec, std::int64_t nsec);
// Errno -> Win32 error code (for messages and the code paths that test ERROR_*).
DWORD win32ErrorFromErrno(int e);
}  // namespace iao::platform

#endif
