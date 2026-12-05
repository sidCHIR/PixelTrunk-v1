#include "core/directory_scanner.hpp"
#include "platform/windows_platform.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>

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
    const auto sep = norm_path.find_last_of(L'\\');
    if (sep == std::wstring_view::npos || sep + 1 >= norm_path.size()) {
        return std::wstring(norm_path);
    }
    return std::wstring(norm_path.substr(sep + 1));
}

}  // namespace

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

ProjectScanOutput DirectoryScanner::scanProjectRoots(
    const ProjectEntry& project,
    bool probe_headers_inline,
    const std::atomic<bool>* cancel_flag) {
    ProjectScanOutput out;
    scanRootTree(project.workspace, ScopeKind::Workspace, out.folders, out.assets, probe_headers_inline, cancel_flag);
    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        out.cancelled = true;
        return out;
    }
    for (const auto& src : project.sources) {
        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
            out.cancelled = true;
            return out;
        }
        scanRootTree(src, ScopeKind::Source, out.folders, out.assets, probe_headers_inline, cancel_flag);
    }
    return out;
}

void DirectoryScanner::scanRootTree(
    std::wstring_view raw_root,
    ScopeKind scope,
    std::vector<ScannedFolderRaw>& out_folders,
    std::vector<ScannedAssetRaw>& out_assets,
    bool probe_headers_inline,
    const std::atomic<bool>* cancel_flag) {
    const std::wstring raw_norm = platform::normalizeSeparators(raw_root);
    std::string err;
    auto canon_opt = platform::canonicalPath(raw_norm, true, &err);
    if (!canon_opt.has_value()) {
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
    const DWORD root_attrs = GetFileAttributesW(platform::toExtendedPath(root_path).c_str());
    if (root_attrs == INVALID_FILE_ATTRIBUTES ||
        platform::hasReparseAttribute(root_attrs) ||
        (root_attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        ScannedFolderRaw unavail;
        unavail.path = raw_norm;
        unavail.name = leafNameOf(raw_norm);
        unavail.scope = scope;
        unavail.is_root = true;
        unavail.available = false;
        out_folders.push_back(std::move(unavail));
        return;
    }

    ScannedFolderRaw root_entry;
    root_entry.path = root_path;
    root_entry.name = leafNameOf(root_path);
    root_entry.scope = scope;
    root_entry.is_root = true;
    root_entry.available = true;
    out_folders.push_back(std::move(root_entry));

    struct StackItem {
        std::wstring path;
        int depth = 0;
    };
    std::vector<StackItem> stack;
    stack.push_back({root_path, 0});

    while (!stack.empty()) {
        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
            return;
        }
        StackItem cur = std::move(stack.back());
        stack.pop_back();

        const auto dir_entries = platform::enumerateDirectoryIdentities(cur.path);
        std::vector<std::wstring> child_dirs;

        for (const auto& [_, dent] : dir_entries) {
            if (dent.is_reparse) {
                continue;
            }
            const std::wstring_view fname(dent.name);
            if (dent.identity.is_directory) {
                if (isExcludedInfrastructureDir(fname)) {
                    continue;
                }
                if (cur.depth + 1 <= kMaxDirectoryDepth) {
                    child_dirs.push_back(dent.name);
                }
            } else {
                if (fname.starts_with(L".iao_") || fname.starts_with(L".import_")) {
                    continue;
                }
                if (!isSupportedImageExtension(fname)) {
                    continue;
                }

                std::wstring full_file = cur.path;
                if (!full_file.empty() && full_file.back() != L'\\') full_file.push_back(L'\\');
                full_file.append(fname);

                ScannedAssetRaw asset;
                asset.path = std::move(full_file);
                asset.folder_path = cur.path;
                asset.name = dent.name;
                asset.scope = scope;
                asset.fmt = parseImageFormat(fname.substr(fname.find_last_of(L'.') + 1));
                asset.size_bytes = dent.identity.size_bytes;
                asset.mtime_100ns = dent.identity.mtime_100ns;
                asset.identity = dent.identity;

                if (probe_headers_inline && asset.size_bytes > 0 && out_assets.size() < 256) {
                    const auto hdr = probeImageHeaderFast(asset.path);
                    if (hdr.ok) {
                        asset.width = hdr.width;
                        asset.height = hdr.height;
                        asset.has_alpha = hdr.has_alpha;
                        if (hdr.fmt != ImageFormat::Unknown) asset.fmt = hdr.fmt;
                        asset.header_probed = true;
                    }
                }
                out_assets.push_back(std::move(asset));
            }
        }

        // Sort child directories in reverse so LIFO pop visits them in A-Z order
        std::sort(child_dirs.begin(), child_dirs.end(), [](const std::wstring& a, const std::wstring& b) {
            return platform::caseFold(a) > platform::caseFold(b);
        });
        for (const auto& dname : child_dirs) {
            std::wstring sub_path = cur.path;
            if (!sub_path.empty() && sub_path.back() != L'\\') sub_path.push_back(L'\\');
            sub_path += dname;

            ScannedFolderRaw sf;
            sf.path = sub_path;
            sf.parent_path = cur.path;
            sf.name = dname;
            sf.scope = scope;
            sf.is_root = false;
            sf.available = true;
            out_folders.push_back(std::move(sf));

            stack.push_back({std::move(sub_path), cur.depth + 1});
        }
    }
}

FastHeaderProbeResult DirectoryScanner::probeImageHeaderFast(std::wstring_view path) {
    FastHeaderProbeResult out;
    const std::wstring ext = platform::toExtendedPath(path);
    HANDLE h = CreateFileW(
        ext.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return out;
    }

    std::array<unsigned char, 4096> buf{};
    DWORD n = 0;
    const BOOL ok_read = ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &n, nullptr);
    CloseHandle(h);
    if (!ok_read || n < 10) {
        return out;
    }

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

    // 5. JPEG: FF D8 ... SOF0..SOF3 / SOF5..SOF7 / SOF9..SOF11 / SOF13..SOF15
    if (n >= 4 && buf[0] == 0xFF && buf[1] == 0xD8) {
        out.fmt = ImageFormat::JPG;
        out.has_alpha = false;
        std::size_t pos = 2;
        while (pos + 9 <= n) {
            while (pos < n && buf[pos] != 0xFF) ++pos;
            while (pos < n && buf[pos] == 0xFF) ++pos;
            if (pos >= n) break;
            const unsigned char marker = buf[pos++];
            if (marker == 0xD9 || marker == 0xDA) break;  // EOI or SOS
            if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) continue;
            if (pos + 2 > n) break;
            const std::uint16_t seg_len = readBe16(buf.data() + pos);
            if (seg_len < 2) break;
            const bool is_sof = (marker >= 0xC0 && marker <= 0xCF &&
                                 marker != 0xC4 && marker != 0xC8 && marker != 0xCC);
            if (is_sof && pos + 7 <= n) {
                out.height = readBe16(buf.data() + pos + 3);
                out.width = readBe16(buf.data() + pos + 5);
                out.ok = (out.width > 0 && out.height > 0);
                return out;
            }
            pos += seg_len;
        }
    }

    return out;
}

}  // namespace iao
