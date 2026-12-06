#include "core/zip_pack.hpp"
#include "platform/windows_platform.hpp"

#include <QFile>
#include <QString>

#include <filesystem>

#include "miniz.h"

namespace iao {

namespace fs = std::filesystem;

struct ZipPack::Impl {
    mz_zip_archive zip{};
    QByteArray bytes;  // whole archive in memory (Unicode-safe path handling)
    bool open = false;
};

ZipPack::ZipPack() : d_(new Impl) {}
ZipPack::~ZipPack() {
    close();
    delete d_;
}

bool ZipPack::isOpen() const noexcept { return d_->open; }

void ZipPack::close() {
    if (d_->open) mz_zip_reader_end(&d_->zip);
    d_->open = false;
    d_->zip = mz_zip_archive{};
    d_->bytes.clear();
    entries_.clear();
}

bool ZipPack::open(const std::wstring& path, std::string* err) {
    close();
    QFile f(QString::fromStdWString(platform::toExtendedPath(path)));
    if (!f.open(QIODevice::ReadOnly)) {
        if (err) *err = "Cannot open the archive.";
        return false;
    }
    if (f.size() > 4LL * 1024 * 1024 * 1024) {
        if (err) *err = "Archives over 4 GB are not supported.";
        return false;
    }
    d_->bytes = f.readAll();
    if (!mz_zip_reader_init_mem(&d_->zip, d_->bytes.constData(), static_cast<size_t>(d_->bytes.size()), 0)) {
        if (err) *err = "Not a valid ZIP archive.";
        d_->bytes.clear();
        return false;
    }
    d_->open = true;
    const mz_uint n = mz_zip_reader_get_num_files(&d_->zip);
    for (mz_uint i = 0; i < n; ++i) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&d_->zip, i, &st)) continue;
        ZipEntry e;
        e.name = st.m_filename;
        e.size = st.m_uncomp_size;
        e.compressed = st.m_comp_size;
        e.is_dir = mz_zip_reader_is_file_a_directory(&d_->zip, i);
        e.index = i;
        entries_.push_back(std::move(e));
    }
    return true;
}

std::optional<QByteArray> ZipPack::read(const std::string& name, std::uint64_t max_bytes, std::string* err) const {
    if (!d_->open) return std::nullopt;
    for (const auto& e : entries_) {
        if (e.name != name || e.is_dir) continue;
        if (e.size > max_bytes) {
            if (err) *err = "The file is too large to preview.";
            return std::nullopt;
        }
        QByteArray out(static_cast<qsizetype>(e.size), Qt::Uninitialized);
        if (!mz_zip_reader_extract_to_mem(&d_->zip, e.index, out.data(), static_cast<size_t>(out.size()), 0)) {
            if (err) *err = "The archive entry is damaged.";
            return std::nullopt;
        }
        return out;
    }
    if (err) *err = "Not found in the archive.";
    return std::nullopt;
}

std::optional<std::wstring> ZipPack::safeRelativePath(const std::string& name) {
    std::wstring w = QString::fromUtf8(name.c_str()).toStdWString();
    for (auto& c : w) {
        if (c == L'/') c = platform::kSep;
    }
    if (w.empty() || w.front() == platform::kSep || w.find(L':') != std::wstring::npos) return std::nullopt;
    std::wstring out;
    std::size_t start = 0;
    while (start <= w.size()) {
        const std::size_t end = w.find(platform::kSep, start);
        const std::wstring part = w.substr(start, end == std::wstring::npos ? std::wstring::npos : end - start);
        if (part == L"..") return std::nullopt;
        if (!part.empty() && part != L".") {
            if (!platform::validateWindowsLeafName(part, nullptr)) return std::nullopt;
            out += (out.empty() ? L"" : platform::kSepStr) + part;
        }
        if (end == std::wstring::npos) break;
        start = end + 1;
    }
    if (out.empty()) return std::nullopt;
    return out;
}

std::vector<std::wstring> ZipPack::extract(const std::vector<std::string>& names, const std::wstring& dest, bool keep_folders,
                                           std::vector<std::string>* errors) const {
    std::vector<std::wstring> written;
    for (const auto& name : names) {
        auto rel = safeRelativePath(name);
        if (!rel) {
            if (errors) errors->push_back(name + ": unsafe path, skipped");
            continue;
        }
        fs::path target = keep_folders ? fs::path(dest) / *rel : fs::path(dest) / fs::path(*rel).filename();
        std::error_code ec;
        for (int n = 2; fs::exists(target, ec) && n < 10000; ++n) {
            const fs::path base = keep_folders ? fs::path(dest) / *rel : fs::path(dest) / fs::path(*rel).filename();
            target = base.parent_path() / (base.stem().wstring() + L" (" + std::to_wstring(n) + L")" + base.extension().wstring());
        }
        std::string err;
        auto bytes = read(name, 2ull * 1024 * 1024 * 1024, &err);
        if (!bytes) {
            if (errors) errors->push_back(name + ": " + err);
            continue;
        }
        fs::create_directories(target.parent_path(), ec);
        if (!platform::atomicWriteFile(target.wstring(), std::string_view(bytes->constData(), static_cast<std::size_t>(bytes->size())), &err)) {
            if (errors) errors->push_back(name + ": " + err);
            continue;
        }
        written.push_back(target.wstring());
    }
    return written;
}

}  // namespace iao
