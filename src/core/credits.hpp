#pragma once

#include "core/asset_index.hpp"
#include "core/metadata_repository.hpp"

#include <string>
#include <unordered_map>
#include <vector>

namespace iao {

enum class CreditsFormat : std::uint8_t { Markdown, PlainText, Csv };

struct CreditsReport {
    std::string text;
    std::size_t asset_count = 0;
    std::size_t attributed_count = 0;           // assets resolved to a pack with licence/credit information
    std::vector<std::wstring> unknown_origin;   // Workspace files with no recorded Source and not inside one
    std::vector<std::wstring> packs_missing_info;  // Source roots used but without licence/credit details
};

// Builds a credits / attribution document for `assets` (N10):
//  * Source assets belong to the Source root that contains them;
//  * Workspace assets are traced through their recorded origin (copied from a Source) — see AssetOrigin;
//  * assets are grouped by pack, carrying the creator, licence, URL and the exact credit line once per pack;
//  * anything that cannot be attributed is listed for review instead of being silently dropped.
//  * an asset with its own override (B1 exception) uses the override's fields and falls back to the pack for the rest.
using CreditOverrideMap = std::unordered_map<std::wstring, AssetCreditOverride>;  // keyed by case-folded path

class CreditsBuilder {
public:
    static CreditsReport build(
        const std::vector<const AssetEntry*>& assets,
        const std::vector<std::wstring>& source_roots,
        const std::unordered_map<std::wstring, AssetOrigin>& origins_by_path_cf,
        const std::vector<SourcePackInfo>& packs,
        CreditsFormat format,
        const std::string& project_name,
        const std::string& generated_at_iso,
        const CreditOverrideMap& overrides = {});

    // The credit line for one asset ("" when nothing is known). Used by "Copy Reference → Credit Line".
    static std::string creditLineFor(
        const AssetEntry& asset,
        const std::vector<std::wstring>& source_roots,
        const std::unordered_map<std::wstring, AssetOrigin>& origins_by_path_cf,
        const std::vector<SourcePackInfo>& packs,
        const CreditOverrideMap& overrides = {});

    // Pack record + the asset's own override, field by field.
    static ResolvedCredit resolve(
        const AssetEntry& asset,
        const std::vector<std::wstring>& source_roots,
        const std::unordered_map<std::wstring, AssetOrigin>& origins_by_path_cf,
        const std::vector<SourcePackInfo>& packs,
        const CreditOverrideMap& overrides = {});

    // Which registered Source root an asset traces back to (empty if unknown).
    static std::wstring resolveSourceRoot(
        const AssetEntry& asset,
        const std::vector<std::wstring>& source_roots,
        const std::unordered_map<std::wstring, AssetOrigin>& origins_by_path_cf);
};

}  // namespace iao
