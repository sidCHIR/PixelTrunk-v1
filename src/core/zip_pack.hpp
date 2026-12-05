#pragma once

#include <QByteArray>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace iao {

struct ZipEntry {
    std::string name;  // UTF-8 path inside the archive, '/' separated
    std::uint64_t size = 0;
    std::uint64_t compressed = 0;
    bool is_dir = false;
    std::uint32_t index = 0;
};

// N5: browse an asset pack without extracting it.
class ZipPack {
public:
    ZipPack();
    ~ZipPack();
    ZipPack(const ZipPack&) = delete;
    ZipPack& operator=(const ZipPack&) = delete;

    bool open(const std::wstring& path, std::string* error_out = nullptr);
    void close();
    bool isOpen() const noexcept;
    const std::vector<ZipEntry>& entries() const noexcept { return entries_; }

    // Reads one file (refuses entries over `max_bytes`, protecting against zip bombs).
    std::optional<QByteArray> read(const std::string& name, std::uint64_t max_bytes = 256ull * 1024 * 1024,
                                   std::string* error_out = nullptr) const;

    // Extracts the chosen entries under `dest_dir`, keeping their folders (or flat). Entries that would land outside
    // `dest_dir` ("zip slip": ../ or absolute paths) are refused. Existing files are never overwritten: a numbered name
    // is used instead. Returns the paths written.
    std::vector<std::wstring> extract(const std::vector<std::string>& names, const std::wstring& dest_dir, bool keep_folders,
                                      std::vector<std::string>* errors = nullptr) const;

    // Normalises an archive path and rejects unsafe ones (absolute, drive letters, "..", ADS colons). Exposed for tests.
    static std::optional<std::wstring> safeRelativePath(const std::string& name_utf8);

private:
    struct Impl;
    Impl* d_ = nullptr;
    std::vector<ZipEntry> entries_;
};

}  // namespace iao
