#include <new>
#include "core/directory_scanner.hpp"
#include "platform/windows_platform.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifdef _WIN32
#include <windows.h>
#else
#include "platform/win32_compat.hpp"
#include <fcntl.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <thread>

namespace iao {

namespace {

std::uint16_t readBe16(const unsigned char* p) noexcept {
    return static_cast<std::uint16_t>((static_cast<unsigned>(p[0]) << 8) | p[1]);
}

std::uint32_t readBe32(const unsigned char* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

std::uint16_t readLe16(const unsigned char* p) noexcept {
    return static_cast<std::uint16_t>(p[0] | (static_cast<unsigned>(p[1]) << 8));
}

std::uint32_t readLe24(const unsigned char* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16);
}

std::int32_t readLe32Signed(const unsigned char* p) noexcept {
    const std::uint32_t u = static_cast<std::uint32_t>(p[0]) |
                            (static_cast<std::uint32_t>(p[1]) << 8) |
                            (static_cast<std::uint32_t>(p[2]) << 16) |
                            (static_cast<std::uint32_t>(p[3]) << 24);
    return static_cast<std::int32_t>(u);
}

std::wstring leafNameOf(std::wstring_view norm_path) {
    const auto sep = norm_path.find_last_of(platform::kSep);
    if (sep == std::wstring_view::npos || sep + 1 >= norm_path.size()) {
        return std::wstring(norm_path);
    }
    return std::wstring(norm_path.substr(sep + 1));
}

}  // namespace

void ScanDiagnostics::merge(ScanDiagnostics&& other) {
    auto append = [](std::vector<std::wstring>& dst, std::vector<std::wstring>& src) {
        dst.insert(dst.end(), std::make_move_iterator(src.begin()), std::make_move_iterator(src.end()));
    };
    append(skipped_links, other.skipped_links);
    append(unreadable_dirs, other.unreadable_dirs);
    append(depth_limited, other.depth_limited);
    online_only_files += other.online_only_files;
}

bool DirectoryScanner::isExcludedInfrastructureDir(std::wstring_view dir_name) noexcept {
    if (dir_name.empty() || dir_name == L"." || dir_name == L"..") return true;
    if (dir_name.ends_with(L".iao-recovery")) return true;
    if (platform::equalsOrdinalIgnoreCase(dir_name, L".git") ||
        platform::equalsOrdinalIgnoreCase(dir_name, L".svn") ||
        platform::equalsOrdinalIgnoreCase(dir_name, L".hg") ||
        platform::equalsOrdinalIgnoreCase(dir_name, L"__pycache__")) {
        return true;
    }
    return false;
}

bool DirectoryScanner::isInternalTempFile(std::wstring_view file_name) noexcept {
    return file_name.starts_with(L".iao_") || file_name.starts_with(L".import_");
}

unsigned int DirectoryScanner::scanWorkerCount() noexcept {
    const unsigned int hw = std::thread::hardware_concurrency();
    // Enumeration is I/O-latency bound; a few concurrent listings saturate SSDs and hide network RTT.
    return std::clamp(hw == 0 ? 4u : hw, 2u, 6u);
}

ProjectScanOutput DirectoryScanner::scanProjectRoots(
    const ProjectEntry& project,
    bool probe_headers_inline,
    const std::atomic<bool>* cancel_flag) {
    ProjectScanOutput out;
    scanRootTree(project.workspace, ScopeKind::Workspace, out.folders, out.assets, probe_headers_inline,
                 cancel_flag, &out.diagnostics);
    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        out.cancelled = true;
        return out;
    }
    for (const auto& src : project.sources) {
        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
            out.cancelled = true;
            return out;
        }
        scanRootTree(src, ScopeKind::Source, out.folders, out.assets, probe_headers_inline, cancel_flag,
                     &out.diagnostics);
    }
    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        out.cancelled = true;
    }
    return out;
}

namespace {

struct DirTask {
    std::wstring path;
    int depth = 0;
};

// Shared LIFO work queue with completion tracking for the parallel tree walk.
class ScanQueue {
public:
    void push(DirTask t) {
        {
            std::lock_guard lk(m_);
            tasks_.push_back(std::move(t));
            ++outstanding_;
        }
        cv_.notify_one();
    }
    // Blocks until a task is available or all work is finished. Returns false when finished/cancelled.
    bool pop(DirTask& out, const std::atomic<bool>* cancel) {
        std::unique_lock lk(m_);
        cv_.wait(lk, [&] { return !tasks_.empty() || outstanding_ == 0 || aborted_; });
        if (aborted_ || (cancel && cancel->load(std::memory_order_relaxed))) {
            aborted_ = true;
            cv_.notify_all();
            return false;
        }
        if (tasks_.empty()) return false;
        out = std::move(tasks_.back());
        tasks_.pop_back();
        return true;
    }
    void done() {
        std::lock_guard lk(m_);
        if (--outstanding_ == 0) cv_.notify_all();
    }

private:
    std::mutex m_;
    std::condition_variable cv_;
    std::vector<DirTask> tasks_;
    std::size_t outstanding_ = 0;
    bool aborted_ = false;
};

struct WorkerResult {
    std::vector<ScannedFolderRaw> folders;
    std::vector<ScannedAssetRaw> assets;
    ScanDiagnostics diag;
};

// Sorts v[from..] by case-folded path, folding each key once (comparators must not allocate per compare).
template <typename T, typename PathOf>
void sortByFoldedPath(std::vector<T>& v, std::size_t from, PathOf path_of) {
    if (v.size() <= from + 1) return;
    const std::size_t n = v.size() - from;
    std::vector<std::pair<std::wstring, std::size_t>> keys;
    keys.reserve(n);
    for (std::size_t i = 0; i < n; ++i) keys.emplace_back(platform::caseFold(path_of(v[from + i])), i);
    std::sort(keys.begin(), keys.end());
    std::vector<T> sorted;
    sorted.reserve(n);
    for (auto& k : keys) sorted.push_back(std::move(v[from + k.second]));
    std::move(sorted.begin(), sorted.end(), v.begin() + static_cast<std::ptrdiff_t>(from));
}

std::wstring joinPath(const std::wstring& dir, std::wstring_view leaf) {
    std::wstring p = dir;
    if (!p.empty() && p.back() != platform::kSep) p.push_back(platform::kSep);
    p.append(leaf);
    return p;
}

void scanOneDirectory(
    const DirTask& cur,
    ScopeKind scope,
    bool probe_headers_inline,
    ScanQueue* queue,
    WorkerResult& res) {
    const auto entries = platform::enumerateDirectoryEntries(cur.path);
    if (!entries.has_value()) {
        res.diag.unreadable_dirs.push_back(cur.path);
        return;
    }
    for (const auto& dent : *entries) {
        const std::wstring_view fname(dent.name);
        if (dent.is_reparse) {
            // Links are never followed (safety contract), but they are reported instead of vanishing.
            if (dent.identity.is_directory && !DirectoryScanner::isExcludedInfrastructureDir(fname)) {
                res.diag.skipped_links.push_back(joinPath(cur.path, fname));
            }
            continue;
        }
        if (dent.identity.is_directory) {
            if (DirectoryScanner::isExcludedInfrastructureDir(fname)) continue;
            std::wstring sub_path = joinPath(cur.path, fname);
            if (cur.depth + 1 > DirectoryScanner::kMaxDirectoryDepth) {
                res.diag.depth_limited.push_back(std::move(sub_path));
                continue;
            }
            ScannedFolderRaw sf;
            sf.path = sub_path;
            sf.parent_path = cur.path;
            sf.name = dent.name;
            sf.scope = scope;
            sf.is_root = false;
            sf.available = true;
            res.folders.push_back(std::move(sf));
            if (queue != nullptr) queue->push({std::move(sub_path), cur.depth + 1});
            continue;
        }
        if (DirectoryScanner::isInternalTempFile(fname) || !isSupportedImageExtension(fname)) {
            continue;
        }

        ScannedAssetRaw asset;
        asset.path = joinPath(cur.path, fname);
        asset.folder_path = cur.path;
        asset.name = dent.name;
        asset.scope = scope;
        asset.fmt = parseImageFormat(fname.substr(fname.find_last_of(L'.') + 1));
        asset.size_bytes = dent.identity.size_bytes;
        asset.mtime_100ns = dent.identity.mtime_100ns;
        asset.identity = dent.identity;
        asset.online_only = dent.online_only;
        if (asset.online_only) ++res.diag.online_only_files;

        // Never read cloud placeholders during a scan: that would download every file.
        if (probe_headers_inline && asset.size_bytes > 0 && !asset.online_only) {
            const auto hdr = DirectoryScanner::probeImageHeaderFast(asset.path);
            asset.header_probed = true;
            if (hdr.ok) {
                asset.width = hdr.width;
                asset.height = hdr.height;
                asset.has_alpha = hdr.has_alpha;
                if (hdr.fmt != ImageFormat::Unknown) asset.fmt = hdr.fmt;
            }
        }
        res.assets.push_back(std::move(asset));
    }
}

}  // namespace

void DirectoryScanner::scanRootTree(
    std::wstring_view raw_root,
    ScopeKind scope,
    std::vector<ScannedFolderRaw>& out_folders,
    std::vector<ScannedAssetRaw>& out_assets,
    bool probe_headers_inline,
    const std::atomic<bool>* cancel_flag,
    ScanDiagnostics* diagnostics) {
    const std::wstring raw_norm = platform::normalizeSeparators(raw_root);
    std::string err;
    auto canon_opt = platform::canonicalPath(raw_norm, true, &err);
    const DWORD root_attrs = canon_opt.has_value()
                                 ? GetFileAttributesW(platform::toExtendedPath(*canon_opt).c_str())
                                 : INVALID_FILE_ATTRIBUTES;
    if (!canon_opt.has_value() ||
        root_attrs == INVALID_FILE_ATTRIBUTES ||
        (root_attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        platform::pathIsLinkReparse(*canon_opt, root_attrs)) {
        ScannedFolderRaw unavail;
        unavail.path = raw_norm;
        unavail.name = leafNameOf(raw_norm);
        unavail.scope = scope;
        unavail.is_root = true;
        unavail.available = false;
        out_folders.push_back(std::move(unavail));
        return;
    }

    const std::wstring root_path = *canon_opt;
    ScannedFolderRaw root_entry;
    root_entry.path = root_path;
    root_entry.name = leafNameOf(root_path);
    root_entry.scope = scope;
    root_entry.is_root = true;
    root_entry.available = true;
    out_folders.push_back(std::move(root_entry));

    walkSubtree(root_path, scope, 0, out_folders, out_assets, probe_headers_inline, cancel_flag, diagnostics);
}

void DirectoryScanner::walkSubtree(
    const std::wstring& dir_path,
    ScopeKind scope,
    int base_depth,
    std::vector<ScannedFolderRaw>& out_folders,
    std::vector<ScannedAssetRaw>& out_assets,
    bool probe_headers_inline,
    const std::atomic<bool>* cancel_flag,
    ScanDiagnostics* diagnostics) {
    ScanQueue queue;
    queue.push({dir_path, base_depth});

    const unsigned int n_workers = scanWorkerCount();
    std::vector<WorkerResult> results(n_workers);
    auto worker = [&](unsigned int idx) {
        DirTask task;
        while (queue.pop(task, cancel_flag)) {
            scanOneDirectory(task, scope, probe_headers_inline, &queue, results[idx]);
            queue.done();
        }
    };
    {
        std::vector<std::thread> pool;
        pool.reserve(n_workers - 1);
        for (unsigned int i = 1; i < n_workers; ++i) pool.emplace_back(worker, i);
        worker(0);
        for (auto& t : pool) t.join();
    }
    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        return;
    }

    // Merge and order deterministically (parallel completion order must never leak into ids or the UI).
    const std::size_t folder_base = out_folders.size();
    const std::size_t asset_base = out_assets.size();
    ScanDiagnostics merged;
    for (auto& r : results) {
        out_folders.insert(out_folders.end(), std::make_move_iterator(r.folders.begin()),
                           std::make_move_iterator(r.folders.end()));
        out_assets.insert(out_assets.end(), std::make_move_iterator(r.assets.begin()),
                          std::make_move_iterator(r.assets.end()));
        merged.merge(std::move(r.diag));
    }
    sortByFoldedPath(out_folders, folder_base, [](const ScannedFolderRaw& f) -> const std::wstring& { return f.path; });
    sortByFoldedPath(out_assets, asset_base, [](const ScannedAssetRaw& a) -> const std::wstring& { return a.path; });
    auto identity = [](const std::wstring& p) -> const std::wstring& { return p; };
    sortByFoldedPath(merged.skipped_links, 0, identity);
    sortByFoldedPath(merged.unreadable_dirs, 0, identity);
    sortByFoldedPath(merged.depth_limited, 0, identity);
    if (diagnostics != nullptr) diagnostics->merge(std::move(merged));
}

bool DirectoryScanner::listDirectory(
    const std::wstring& dir_path,
    ScopeKind scope,
    int depth,
    std::vector<ScannedFolderRaw>& out_child_folders,
    std::vector<ScannedAssetRaw>& out_assets,
    ScanDiagnostics* diagnostics) {
    WorkerResult res;
    scanOneDirectory(DirTask{dir_path, depth}, scope, false, nullptr, res);
    const bool ok = res.diag.unreadable_dirs.empty();
    out_child_folders.insert(out_child_folders.end(), std::make_move_iterator(res.folders.begin()),
                             std::make_move_iterator(res.folders.end()));
    out_assets.insert(out_assets.end(), std::make_move_iterator(res.assets.begin()),
                      std::make_move_iterator(res.assets.end()));
    if (diagnostics != nullptr) diagnostics->merge(std::move(res.diag));
    return ok;
}

std::vector<std::size_t> DirectoryScanner::probeHeaders(
    std::vector<ScannedAssetRaw>& assets,
    const std::atomic<bool>* cancel_flag) {
    std::vector<std::size_t> todo;
    for (std::size_t i = 0; i < assets.size(); ++i) {
        const auto& a = assets[i];
        if (!a.header_probed && !a.online_only && a.size_bytes > 0) todo.push_back(i);
    }
    if (todo.empty()) return todo;
    std::atomic<std::size_t> next{0};
    auto worker = [&]() {
        while (true) {
            if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) return;
            const std::size_t k = next.fetch_add(1, std::memory_order_relaxed);
            if (k >= todo.size()) return;
            auto& a = assets[todo[k]];  // each index is touched by exactly one worker
            const auto hdr = probeImageHeaderFast(a.path);
            a.header_probed = true;
            if (hdr.ok) {
                a.width = hdr.width;
                a.height = hdr.height;
                a.has_alpha = hdr.has_alpha;
                if (hdr.fmt != ImageFormat::Unknown) a.fmt = hdr.fmt;
            }
        }
    };
    const unsigned int n = std::min<unsigned int>(scanWorkerCount(), static_cast<unsigned int>(todo.size()));
    std::vector<std::thread> pool;
    for (unsigned int i = 1; i < n; ++i) pool.emplace_back(worker);
    worker();
    for (auto& t : pool) t.join();
    return todo;
}

#ifndef _WIN32
namespace {
// The header probe below is written against the Win32 file API; on Linux these few calls map straight onto POSIX.
// O_NOFOLLOW keeps the "never follow a link" guarantee of FILE_FLAG_OPEN_REPARSE_POINT.
constexpr DWORD GENERIC_READ = 0x80000000u, FILE_SHARE_READ = 1, FILE_SHARE_WRITE = 2, FILE_SHARE_DELETE = 4;
constexpr DWORD OPEN_EXISTING = 3, FILE_FLAG_OPEN_REPARSE_POINT = 0x00200000u, FILE_FLAG_SEQUENTIAL_SCAN = 0x08000000u;
constexpr DWORD FILE_BEGIN = 0;
struct FILE_ATTRIBUTE_TAG_INFO { DWORD FileAttributes; DWORD ReparseTag; };
enum { FileAttributeTagInfo = 9 };
union LARGE_INTEGER { long long QuadPart; };
using LONGLONG = long long;
HANDLE CreateFileW(const wchar_t* path, DWORD, DWORD, void*, DWORD, DWORD flags, void*) {
    const std::string p = platform::wideToUtf8(path);
    const int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC | ((flags & FILE_FLAG_OPEN_REPARSE_POINT) ? O_NOFOLLOW : 0));
    return fd < 0 ? INVALID_HANDLE_VALUE : reinterpret_cast<HANDLE>(static_cast<std::intptr_t>(fd));
}
int fdOf(HANDLE h) { return static_cast<int>(reinterpret_cast<std::intptr_t>(h)); }
BOOL GetFileInformationByHandleEx(HANDLE, int, void*, DWORD) { return FALSE; }  // no reparse points on Linux
BOOL ReadFile(HANDLE h, void* buf, DWORD len, DWORD* got, void*) {
    std::size_t total = 0;
    while (total < len) {
        const ssize_t r = ::read(fdOf(h), static_cast<char*>(buf) + total, len - total);
        if (r < 0) return FALSE;
        if (r == 0) break;
        total += static_cast<std::size_t>(r);
    }
    *got = static_cast<DWORD>(total);
    return TRUE;
}
BOOL SetFilePointerEx(HANDLE h, LARGE_INTEGER li, void*, DWORD) { return ::lseek(fdOf(h), li.QuadPart, SEEK_SET) >= 0; }
BOOL CloseHandle(HANDLE h) { return ::close(fdOf(h)) == 0; }
}  // namespace
#endif

// Entry point used from worker threads: an exception escaping a thread ends the whole app, so a damaged or enormous
// file must turn into an ordinary failure here.
FastHeaderProbeResult DirectoryScanner::probeImageHeaderFast(std::wstring_view path) {
    try {
        return probeImageHeaderFastUnguarded(path);
    } catch (const std::bad_alloc&) {
        return FastHeaderProbeResult{};
    } catch (const std::exception& ex) {
        return FastHeaderProbeResult{};
    } catch (...) {
        return FastHeaderProbeResult{};
    }
}
FastHeaderProbeResult DirectoryScanner::probeImageHeaderFastUnguarded(std::wstring_view path) {
    FastHeaderProbeResult out;
    const std::wstring ext = platform::toExtendedPath(path);
    HANDLE h = CreateFileW(
        ext.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return out;
    }
    // Opening with FILE_FLAG_OPEN_REPARSE_POINT guarantees a link is never followed. Non-link reparse
    // files (deduplicated, WOF-compressed, hydrated cloud files) must be re-opened through their filter
    // driver, otherwise ReadFile returns the stub instead of the image bytes.
    {
        FILE_ATTRIBUTE_TAG_INFO tag{};
        if (GetFileInformationByHandleEx(h, FileAttributeTagInfo, &tag, sizeof(tag)) &&
            (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            CloseHandle(h);
            if (platform::isLinkReparseTag(tag.ReparseTag) || platform::isOnlineOnlyPlaceholder(tag.FileAttributes)) {
                return out;
            }
            h = CreateFileW(ext.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (h == INVALID_HANDLE_VALUE) return out;
        }
    }

    std::array<unsigned char, 4096> buf{};
    DWORD n = 0;
    const BOOL ok_read = ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &n, nullptr);
    if (!ok_read || n < 10) {
        CloseHandle(h);
        return out;
    }
    struct HandleCloser {
        HANDLE& h;
        ~HandleCloser() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    } closer{h};

    // 1. PNG: 89 50 4E 47 0D 0A 1A 0A + IHDR chunk
    if (n >= 26 && std::memcmp(buf.data(), "\x89PNG\r\n\x1a\n", 8) == 0 &&
        std::memcmp(buf.data() + 12, "IHDR", 4) == 0) {
        out.fmt = ImageFormat::PNG;
        out.width = readBe32(buf.data() + 16);
        out.height = readBe32(buf.data() + 20);
        const unsigned char color_type = buf[25];
        out.has_alpha = (color_type == 4 || color_type == 6);
        // Check early chunks for tRNS palette transparency
        if (!out.has_alpha) {
            std::size_t pos = 8;
            while (pos + 8 <= n) {
                const std::uint32_t clen = readBe32(buf.data() + pos);
                if (std::memcmp(buf.data() + pos + 4, "tRNS", 4) == 0) {
                    out.has_alpha = true;
                    break;
                }
                if (std::memcmp(buf.data() + pos + 4, "IDAT", 4) == 0 || clen > n) break;
                pos += 12ULL + clen;
            }
        }
        out.ok = (out.width > 0 && out.height > 0);
        return out;
    }

    // 2. GIF: GIF87a / GIF89a
    if (n >= 13 && (std::memcmp(buf.data(), "GIF87a", 6) == 0 || std::memcmp(buf.data(), "GIF89a", 6) == 0)) {
        out.fmt = ImageFormat::GIF;
        out.width = readLe16(buf.data() + 6);
        out.height = readLe16(buf.data() + 8);
        // Check Graphic Control Extension 21 F9 04 <packed> for transparent color flag (bit 0)
        for (std::size_t i = 10; i + 4 < n; ++i) {
            if (buf[i] == 0x21 && buf[i + 1] == 0xF9 && buf[i + 2] == 0x04) {
                if ((buf[i + 3] & 0x01) != 0) out.has_alpha = true;
                break;
            }
        }
        out.ok = (out.width > 0 && out.height > 0);
        return out;
    }

    // 3. WEBP: RIFF....WEBP
    if (n >= 30 && std::memcmp(buf.data(), "RIFF", 4) == 0 && std::memcmp(buf.data() + 8, "WEBP", 4) == 0) {
        out.fmt = ImageFormat::WEBP;
        if (std::memcmp(buf.data() + 12, "VP8X", 4) == 0) {
            out.has_alpha = (buf[20] & 0x10) != 0;
            out.width = readLe24(buf.data() + 24) + 1;
            out.height = readLe24(buf.data() + 27) + 1;
            out.ok = (out.width > 0 && out.height > 0);
            return out;
        }
        if (std::memcmp(buf.data() + 12, "VP8L", 4) == 0 && buf[20] == 0x2F) {
            const std::uint32_t bits = static_cast<std::uint32_t>(readLe32Signed(buf.data() + 21));
            out.width = (bits & 0x3FFFU) + 1;
            out.height = ((bits >> 14) & 0x3FFFU) + 1;
            out.has_alpha = ((bits >> 28) & 0x1U) != 0;
            out.ok = (out.width > 0 && out.height > 0);
            return out;
        }
        if (std::memcmp(buf.data() + 12, "VP8 ", 4) == 0 &&
            buf[23] == 0x9D && buf[24] == 0x01 && buf[25] == 0x2A) {
            out.width = readLe16(buf.data() + 26) & 0x3FFFU;
            out.height = readLe16(buf.data() + 28) & 0x3FFFU;
            out.has_alpha = false;
            out.ok = (out.width > 0 && out.height > 0);
            return out;
        }
    }

    // 4. BMP: 'BM'
    if (n >= 30 && buf[0] == 'B' && buf[1] == 'M') {
        const std::int32_t dib_size = readLe32Signed(buf.data() + 14);
        if (dib_size >= 40) {
            const std::int32_t bmp_w = readLe32Signed(buf.data() + 18);
            const std::int32_t bmp_h = readLe32Signed(buf.data() + 22);
            const std::uint16_t bpp = readLe16(buf.data() + 28);
            if (bmp_w > 0 && bmp_h != 0) {
                out.fmt = ImageFormat::BMP;
                out.width = static_cast<std::uint32_t>(bmp_w);
                out.height = static_cast<std::uint32_t>(bmp_h < 0 ? -bmp_h : bmp_h);
                out.has_alpha = (bpp == 32);
                out.ok = true;
                return out;
            }
        }
    }

    // 5. TGA (by extension only; no magic number)
    if (parseImageFormat(std::wstring_view(path).substr(std::wstring_view(path).find_last_of(L'.') + 1)) == ImageFormat::TGA) {
        std::uint32_t w = 0;
        std::uint32_t h2 = 0;
        bool alpha = false;
        if (plausibleTgaHeader(buf.data(), n, &w, &h2, &alpha)) {
            out.fmt = ImageFormat::TGA;
            out.width = w;
            out.height = h2;
            out.has_alpha = alpha;
            out.ok = true;
        }
        return out;
    }

    // 6. JPEG: FF D8 ... SOF0..SOF3 / SOF5..SOF7 / SOF9..SOF11 / SOF13..SOF15
    //    Camera/editor exports often place 20-64 KB of EXIF/XMP/ICC segments before the frame header, so
    //    segments are walked with seeks (bounded to 64 markers / 4 MB) instead of giving up after 4 KB.
    if (n >= 4 && buf[0] == 0xFF && buf[1] == 0xD8) {
        out.fmt = ImageFormat::JPG;
        out.has_alpha = false;
        std::uint64_t file_pos = 2;  // absolute offset of the next marker
        for (int markers = 0; markers < 64 && file_pos < 4ULL * 1024 * 1024; ++markers) {
            unsigned char hdr[9]{};
            DWORD got = 0;
            if (file_pos + sizeof(hdr) <= n) {
                std::memcpy(hdr, buf.data() + file_pos, sizeof(hdr));
                got = sizeof(hdr);
            } else {
                LARGE_INTEGER li{};
                li.QuadPart = static_cast<LONGLONG>(file_pos);
                if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN) || !ReadFile(h, hdr, sizeof(hdr), &got, nullptr)) {
                    break;
                }
            }
            if (got < 4 || hdr[0] != 0xFF) break;
            const unsigned char marker = hdr[1];
            if (marker == 0xFF) { ++file_pos; continue; }  // fill byte
            if (marker == 0xD9 || marker == 0xDA) break;    // EOI or SOS: no frame header
            if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) { file_pos += 2; continue; }
            const std::uint16_t seg_len = readBe16(hdr + 2);
            if (seg_len < 2) break;
            const bool is_sof = (marker >= 0xC0 && marker <= 0xCF &&
                                 marker != 0xC4 && marker != 0xC8 && marker != 0xCC);
            if (is_sof) {
                if (got < 9) break;
                out.height = readBe16(hdr + 5);
                out.width = readBe16(hdr + 7);
                out.ok = (out.width > 0 && out.height > 0);
                return out;
            }
            file_pos += 2ULL + seg_len;
        }
    }

    return out;
}

}  // namespace iao
