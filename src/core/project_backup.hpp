#pragma once

#include "core/filesystem_engine.hpp"
#include "core/types.hpp"

#include <functional>
#include <string>
#include <vector>

namespace iao {

struct ProjectBackupOptions {
    std::wstring destination_root;  // e.g. a OneDrive / Dropbox / Google Drive folder, or any folder
    std::string project_name;
    std::string project_id;
    std::wstring workspace_root;
    std::vector<std::wstring> source_roots;
    bool include_workspace_files = true;  // false = metadata + manifest only (small)
    std::string timestamp;                // folder name; defaults to now (yyyy-MM-dd_HHmmss)
};

// Writes  <destination>/PixelTrunk Backups/<project>/<timestamp>/
//   manifest.json   project name, app version, workspace + linked Source packs (to reconnect on restore), and
//                   the size and SHA-256 of every file, so a restore can prove each file came back intact.
//                   "complete" is false when some files couldn't be copied (they are listed in "failed_files").
//   metadata.db     tags, favourites, collections, credits (via write_metadata_db)
//   Workspace/...   a copy of the Workspace files (optional)
// Source packs are referenced, not copied: they are the creator's originals and usually large.
OperationOutcome writeProjectBackup(
    const ProjectBackupOptions& opts,
    const std::function<bool(const std::wstring& out_db_path, std::string* error)>& write_metadata_db,
    const EngineProgressSink* progress = nullptr,
    std::wstring* backup_dir_out = nullptr);

// Copies src to dst through "<dst>.ptpart" (so a half-written file never has the real name), hashing what it reads
// (SHA-256, hex) and keeping the modification time. Replaces an existing dst. False (with *error) on any read or
// write failure, including a full disk; the partial file is removed.
bool copyFileHashed(const std::wstring& src, const std::wstring& dst, std::string* sha256_hex, std::uint64_t* bytes,
                    std::string* error);

// Folder-name-safe version of a project name.
std::wstring safeBackupFolderName(const std::string& name_utf8);

}  // namespace iao
