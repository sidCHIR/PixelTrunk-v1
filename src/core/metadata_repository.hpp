#pragma once

#include "core/types.hpp"

#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

struct sqlite3;

namespace iao {

// Licensing record for one linked Source pack (B1: entered once per pack, inherited by every asset).
struct SourcePackInfo {
    std::wstring root;            // canonical Source root path
    std::string pack_name;
    std::string creator;
    std::string version;
    std::string url;
    std::string license;          // e.g. "CC0", "CC-BY 4.0", "Commercial (itch.io)"
    std::string credit_line;      // exact attribution text required by the license
    std::string notes;
    std::string updated_at;
    std::wstring license_file;    // v5: path of the pack's licence file (LICENSE.txt, License.pdf ...)

    bool empty() const noexcept {
        return pack_name.empty() && creator.empty() && version.empty() && url.empty() && license.empty() &&
               credit_line.empty() && notes.empty() && license_file.empty();
    }
};

// v5: per-asset exception to the pack's licence record (B1). Empty fields fall back to the pack.
struct AssetCreditOverride {
    std::wstring asset_path;
    std::string creator;
    std::string license;
    std::string credit_line;
    std::string updated_at;
    bool empty() const noexcept { return creator.empty() && license.empty() && credit_line.empty(); }
};

// What an asset's credits resolve to after applying an override on top of its pack.
struct ResolvedCredit {
    std::string pack_name, creator, license, credit_line, url;
    std::wstring license_file;
    bool from_override = false;   // at least one field came from the asset's own override
    bool known() const noexcept { return !creator.empty() && !license.empty(); }
};

// Provenance of a Workspace file: where it was copied from (B2). Follows renames/moves via rekeying.
struct AssetOrigin {
    std::wstring asset_path;
    std::wstring source_path;
    std::wstring source_root;     // registered Source root the file came from (empty for external imports)
    std::string imported_at;
};

struct AssetMetadataBundle {
    bool favorite = false;
    std::vector<std::string> tags;
    std::vector<std::string> collection_ids;
    std::string note;  // v4: short searchable note (B9)
};

enum class RecentKind : std::uint8_t { Viewed = 0, Imported = 1, Exported = 2 };

struct RecentItem {
    std::wstring path;
    RecentKind kind = RecentKind::Viewed;
    std::string at;  // ISO-8601 UTC
};

struct TagUsage {
    std::string name;
    int count = 0;
};

class MetadataRepository {
public:
    static constexpr int kCurrentSchemaVersion = 5;

    explicit MetadataRepository(std::wstring metadata_dir = {});
    ~MetadataRepository();

    MetadataRepository(const MetadataRepository&) = delete;
    MetadataRepository& operator=(const MetadataRepository&) = delete;

    const std::wstring& metadataDir() const noexcept { return metadata_dir_; }
    std::wstring dbPath(std::string_view project_id, std::string* error_out = nullptr) const;
    void closeProjectConnection(std::string_view project_id);
    void closeAll();

    int schemaVersion(std::string_view project_id, std::string* error_out = nullptr);

    // Bulk metadata read for active project (single lock + 3 indexed queries)
    std::unordered_map<std::wstring, AssetMetadataBundle> getProjectAssetMetadataMap(
        std::string_view project_id,
        std::string* error_out = nullptr);

    // Favorites (single & batched single-transaction)
    bool setFavorite(
        std::string_view project_id,
        std::wstring_view asset_path,
        bool favorite,
        std::string* error_out = nullptr);

    bool setFavoritesBulk(
        std::string_view project_id,
        const std::vector<std::wstring>& asset_paths,
        bool favorite,
        std::string* error_out = nullptr);

    // Tags (single & batched single-transaction)
    static std::string normalizeTag(std::string_view raw_tag);

    bool addTag(
        std::string_view project_id,
        std::wstring_view asset_path,
        std::string_view tag,
        std::string* error_out = nullptr);

    bool addTagBulk(
        std::string_view project_id,
        const std::vector<std::wstring>& asset_paths,
        std::string_view tag,
        std::string* error_out = nullptr);

    bool removeTag(
        std::string_view project_id,
        std::wstring_view asset_path,
        std::string_view tag,
        std::string* error_out = nullptr);

    // Collections
    // v4 (2.0): asset notes, tag cleanup, recently used.
    bool setNote(std::string_view project_id, std::wstring_view asset_path, std::string_view note, std::string* error_out = nullptr);
    std::vector<TagUsage> listTagUsage(std::string_view project_id, std::string* error_out = nullptr);
    // Renames `from` to `to`; if `to` already exists the two are merged. Returns assets affected, -1 on error.
    int renameOrMergeTag(std::string_view project_id, std::string_view from, std::string_view to, std::string* error_out = nullptr);
    bool recordRecent(std::string_view project_id, RecentKind kind, const std::vector<std::wstring>& paths, std::string* error_out = nullptr);
    std::vector<RecentItem> listRecent(std::string_view project_id, RecentKind kind, int limit = 200, std::string* error_out = nullptr);

    std::vector<CollectionItem> listCollections(
        std::string_view project_id,
        std::string* error_out = nullptr);

    std::optional<CollectionItem> createCollection(
        std::string_view project_id,
        std::string_view name,
        std::string_view color_hex = "#4F8CFF",
        std::string* error_out = nullptr);

    bool deleteCollection(
        std::string_view project_id,
        std::string_view collection_id,
        std::string* error_out = nullptr);

    bool addToCollection(
        std::string_view project_id,
        std::wstring_view asset_path,
        std::string_view collection_id,
        std::string* error_out = nullptr);

    bool addToCollectionBulk(
        std::string_view project_id,
        const std::vector<std::wstring>& asset_paths,
        std::string_view collection_id,
        std::string* error_out = nullptr);

    bool removeFromCollection(
        std::string_view project_id,
        std::wstring_view asset_path,
        std::string_view collection_id,
        std::string* error_out = nullptr);

    // Saved Searches
    std::vector<SavedSearchItem> listSavedSearches(
        std::string_view project_id,
        std::string* error_out = nullptr);

    std::optional<SavedSearchItem> saveSearch(
        std::string_view project_id,
        const SavedSearchItem& item,
        std::string* error_out = nullptr);

    bool deleteSavedSearch(
        std::string_view project_id,
        std::string_view search_id,
        std::string* error_out = nullptr);

    // Hidden Library Items (Remove from Library)
    std::vector<HiddenItemRecord> hideItems(
        std::string_view project_id,
        const std::vector<std::pair<std::wstring, bool>>& items,
        std::string* error_out = nullptr);

    int unhideItems(
        std::string_view project_id,
        const std::vector<std::wstring>& paths,
        std::string* error_out = nullptr);

    int unhideAll(
        std::string_view project_id,
        std::string* error_out = nullptr);

    std::vector<HiddenItemRecord> listHiddenItems(
        std::string_view project_id,
        std::string* error_out = nullptr);

    // Source pack licensing (schema v3)
    std::vector<SourcePackInfo> listSourcePacks(std::string_view project_id, std::string* error_out = nullptr);
    std::optional<SourcePackInfo> getSourcePack(std::string_view project_id, std::wstring_view root,
                                                std::string* error_out = nullptr);
    bool upsertSourcePack(std::string_view project_id, const SourcePackInfo& info, std::string* error_out = nullptr);

    // Per-asset credit exceptions (schema v5). An empty override deletes the row.
    bool setAssetCreditOverride(std::string_view project_id, const AssetCreditOverride& ov, std::string* error_out = nullptr);
    std::optional<AssetCreditOverride> getAssetCreditOverride(std::string_view project_id, std::wstring_view asset_path,
                                                              std::string* error_out = nullptr);
    std::unordered_map<std::wstring, AssetCreditOverride> getAssetCreditOverrides(std::string_view project_id,
                                                                                  std::string* error_out = nullptr);

    // Workspace provenance (schema v3)
    bool recordAssetOrigins(std::string_view project_id, const std::vector<AssetOrigin>& origins,
                            std::string* error_out = nullptr);
    std::optional<AssetOrigin> getAssetOrigin(std::string_view project_id, std::wstring_view asset_path,
                                              std::string* error_out = nullptr);
    std::unordered_map<std::wstring, AssetOrigin> getAssetOriginsMap(std::string_view project_id,
                                                                     std::string* error_out = nullptr);

    // Single-transaction path synchronization across Renames, Moves, Source Reconnect, and Undo
    bool applyPathUpdates(
        std::string_view project_id,
        const std::vector<MetadataPathUpdate>& updates,
        std::string* error_out = nullptr);

    // Online SQLite Backup & Integrity-Checked Restore (supports Schema v1 and v2 backups!)
    bool backupProjectDb(
        std::string_view project_id,
        std::wstring_view destination_file,
        std::string* error_out = nullptr);

    bool restoreProjectDb(
        std::string_view project_id,
        std::wstring_view backup_file,
        std::string* error_out = nullptr);

private:
    sqlite3* openOrGetConnectionLocked(std::string_view project_id, std::string* error_out);
    static bool ensureMigrated(sqlite3* db, std::string* error_out);
    static bool migrateToV1(sqlite3* db, std::string* error_out);
    static bool migrateToV2(sqlite3* db, std::string* error_out);
    static bool migrateToV3(sqlite3* db, std::string* error_out);
    static bool migrateToV4(sqlite3* db, std::string* error_out);
    static bool migrateToV5(sqlite3* db, std::string* error_out);
    static bool rekeyAssetPathInTx(sqlite3* db, const std::string& old_utf8, const std::string& new_utf8, std::string* error_out);
    static std::wstring normalizeDbAssetPath(std::wstring_view raw_path);

    std::wstring metadata_dir_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, sqlite3*> connections_;
};

}  // namespace iao
