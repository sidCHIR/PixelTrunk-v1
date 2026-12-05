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

struct AssetMetadataBundle {
    bool favorite = false;
    std::vector<std::string> tags;
    std::vector<std::string> collection_ids;
};

class MetadataRepository {
public:
    static constexpr int kCurrentSchemaVersion = 2;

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
    static bool rekeyAssetPathInTx(sqlite3* db, const std::string& old_utf8, const std::string& new_utf8, std::string* error_out);
    static std::wstring normalizeDbAssetPath(std::wstring_view raw_path);

    std::wstring metadata_dir_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, sqlite3*> connections_;
};

}  // namespace iao
