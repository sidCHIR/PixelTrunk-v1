#include "core/credits.hpp"
#include "platform/windows_platform.hpp"

#include <algorithm>
#include <map>

namespace iao {

namespace {

const SourcePackInfo* findPack(const std::vector<SourcePackInfo>& packs, const std::wstring& root) {
    for (const auto& p : packs) {
        if (platform::equalsOrdinalIgnoreCase(p.root, root)) return &p;
    }
    return nullptr;
}

std::string leafName(const std::wstring& path) {
    const auto sep = path.find_last_of(platform::kSep);
    return platform::wideToUtf8(sep == std::wstring::npos ? path : path.substr(sep + 1));
}

std::string csvCell(const std::string& raw) {
    std::string s = raw;
    if (!s.empty() && (s.front() == '=' || s.front() == '+' || s.front() == '-' || s.front() == '@')) s.insert(s.begin(), '\'');
    if (s.find_first_of(",\"\r\n") == std::string::npos) return s;
    std::string out = "\"";
    for (char c : s) {
        if (c == '"') out += "\"\"";
        else out.push_back(c);
    }
    out.push_back('"');
    return out;
}

bool hasLicenseInfo(const SourcePackInfo* p) {
    return p != nullptr && (!p->license.empty() || !p->credit_line.empty() || !p->creator.empty());
}

}  // namespace

std::wstring CreditsBuilder::resolveSourceRoot(
    const AssetEntry& asset,
    const std::vector<std::wstring>& source_roots,
    const std::unordered_map<std::wstring, AssetOrigin>& origins_by_path_cf) {
    auto rootContaining = [&](const std::wstring& path) -> std::wstring {
        std::wstring best;
        for (const auto& r : source_roots) {
            if (platform::isSubpathOrEqual(path, r) && r.size() > best.size()) best = r;
        }
        return best;
    };
    if (asset.scope == ScopeKind::Source) return rootContaining(asset.path);
    const auto it = origins_by_path_cf.find(asset.path_cf);
    if (it == origins_by_path_cf.end()) return {};
    if (!it->second.source_root.empty()) {
        // Prefer the currently registered spelling of that root.
        for (const auto& r : source_roots) {
            if (platform::equalsOrdinalIgnoreCase(r, it->second.source_root)) return r;
        }
        return it->second.source_root;
    }
    return rootContaining(it->second.source_path);
}

namespace {
// The effective record for one asset: its pack with the override's non-empty fields on top.
SourcePackInfo effectiveInfo(const SourcePackInfo* pack, const std::wstring& root, const AssetCreditOverride* ov) {
    SourcePackInfo e = pack ? *pack : SourcePackInfo{};
    e.root = root;
    if (ov != nullptr) {
        if (!ov->creator.empty()) e.creator = ov->creator;
        if (!ov->license.empty()) e.license = ov->license;
        if (!ov->credit_line.empty()) e.credit_line = ov->credit_line;
    }
    return e;
}

const AssetCreditOverride* findOverride(const CreditOverrideMap& overrides, const AssetEntry& a) {
    const auto it = overrides.find(a.path_cf);
    return (it == overrides.end() || it->second.empty()) ? nullptr : &it->second;
}
}  // namespace

ResolvedCredit CreditsBuilder::resolve(
    const AssetEntry& asset,
    const std::vector<std::wstring>& source_roots,
    const std::unordered_map<std::wstring, AssetOrigin>& origins_by_path_cf,
    const std::vector<SourcePackInfo>& packs,
    const CreditOverrideMap& overrides) {
    const std::wstring root = resolveSourceRoot(asset, source_roots, origins_by_path_cf);
    const SourcePackInfo* p = root.empty() ? nullptr : findPack(packs, root);
    const AssetCreditOverride* ov = findOverride(overrides, asset);
    const SourcePackInfo e = effectiveInfo(p, root, ov);
    ResolvedCredit r;
    r.pack_name = !e.pack_name.empty() ? e.pack_name : (root.empty() ? std::string() : leafName(root));
    r.creator = e.creator;
    r.license = e.license;
    r.credit_line = e.credit_line;
    r.url = e.url;
    r.license_file = e.license_file;
    r.from_override = ov != nullptr;
    return r;
}

std::string CreditsBuilder::creditLineFor(
    const AssetEntry& asset,
    const std::vector<std::wstring>& source_roots,
    const std::unordered_map<std::wstring, AssetOrigin>& origins_by_path_cf,
    const std::vector<SourcePackInfo>& packs,
    const CreditOverrideMap& overrides) {
    const ResolvedCredit r = resolve(asset, source_roots, origins_by_path_cf, packs, overrides);
    if (!r.credit_line.empty()) return r.credit_line;
    if (r.pack_name.empty() && r.creator.empty()) return {};
    if (!r.from_override) {
        // Unchanged v2 behaviour: nothing recorded for the pack means no credit line.
        const std::wstring root = resolveSourceRoot(asset, source_roots, origins_by_path_cf);
        if (root.empty() || findPack(packs, root) == nullptr) return {};
    }
    std::string line = r.pack_name.empty() ? leafName(asset.path) : r.pack_name;
    if (!r.creator.empty()) line += " by " + r.creator;
    if (!r.license.empty()) line += " (" + r.license + ")";
    if (!r.url.empty()) line += " - " + r.url;
    return line;
}

CreditsReport CreditsBuilder::build(
    const std::vector<const AssetEntry*>& assets,
    const std::vector<std::wstring>& source_roots,
    const std::unordered_map<std::wstring, AssetOrigin>& origins_by_path_cf,
    const std::vector<SourcePackInfo>& packs,
    CreditsFormat format,
    const std::string& project_name,
    const std::string& generated_at_iso,
    const CreditOverrideMap& overrides) {
    CreditsReport rep;
    rep.asset_count = assets.size();

    // Group key: the Source root, plus the override's fields for assets that carry an exception.
    struct Group {
        std::wstring root;
        SourcePackInfo info;
        bool has_pack = false;
        std::vector<std::string> names;
    };
    std::map<std::wstring, Group> groups;
    for (const AssetEntry* a : assets) {
        if (a == nullptr) continue;
        const std::wstring root = resolveSourceRoot(*a, source_roots, origins_by_path_cf);
        const AssetCreditOverride* ov = findOverride(overrides, *a);
        if (root.empty() && ov == nullptr) {
            if (a->scope == ScopeKind::Workspace) rep.unknown_origin.push_back(a->path);
            continue;
        }
        std::wstring key = platform::caseFold(root);
        if (ov != nullptr) {
            key += L"\x01" + platform::utf8ToWide(ov->creator + "\x01" + ov->license + "\x01" + ov->credit_line);
        }
        auto& g = groups[key];
        if (g.names.empty()) {
            const SourcePackInfo* p = root.empty() ? nullptr : findPack(packs, root);
            g.root = root;
            g.info = effectiveInfo(p, root, ov);
            g.has_pack = p != nullptr || ov != nullptr;
            if (g.info.pack_name.empty() && root.empty()) g.info.pack_name = "Individual credits";
        }
        g.names.push_back(a->name_utf8.empty() ? leafName(a->path) : a->name_utf8);
    }

    std::string out;
    if (format == CreditsFormat::Csv) {
        out = "\xEF\xBB\xBF" "Asset,Pack,Creator,Version,License,URL,Credit line\r\n";
    } else if (format == CreditsFormat::Markdown) {
        out += "# Credits\n\n";
        out += "_" + (project_name.empty() ? std::string("Project") : project_name) + " · generated by PixelTrunk on " +
               generated_at_iso + "_\n\n";
    } else {
        out += "CREDITS\n";
        out += (project_name.empty() ? std::string("Project") : project_name) + " - generated by PixelTrunk on " +
               generated_at_iso + "\n\n";
    }

    for (auto& [group_key, g] : groups) {
        const std::wstring& root = g.root;
        auto& names = g.names;
        std::sort(names.begin(), names.end(), [](const std::string& x, const std::string& y) {
            return makeNaturalSortKey(platform::caseFoldUtf8(x)) < makeNaturalSortKey(platform::caseFoldUtf8(y));
        });
        names.erase(std::unique(names.begin(), names.end()), names.end());
        const SourcePackInfo* p = g.has_pack ? &g.info : nullptr;
        const std::string pack_name = (p != nullptr && !p->pack_name.empty()) ? p->pack_name : leafName(root);
        if (hasLicenseInfo(p)) {
            rep.attributed_count += names.size();
        } else if (std::find(rep.packs_missing_info.begin(), rep.packs_missing_info.end(), root) == rep.packs_missing_info.end()) {
            rep.packs_missing_info.push_back(root);
        }

        if (format == CreditsFormat::Csv) {
            for (const auto& n : names) {
                out += csvCell(n) + "," + csvCell(pack_name) + "," + csvCell(p ? p->creator : "") + "," +
                       csvCell(p ? p->version : "") + "," + csvCell(p ? p->license : "") + "," + csvCell(p ? p->url : "") +
                       "," + csvCell(p ? p->credit_line : "") + "\r\n";
            }
            continue;
        }
        const bool md = (format == CreditsFormat::Markdown);
        out += md ? "## " + pack_name : pack_name;
        if (p && !p->creator.empty()) out += (md ? " — " : " - ") + p->creator;
        out += "\n";
        if (!md) out += std::string(pack_name.size(), '-') + "\n";
        auto field = [&](const char* label, const std::string& v) {
            if (v.empty()) return;
            out += md ? std::string("- **") + label + ":** " + v + "\n" : std::string(label) + ": " + v + "\n";
        };
        if (p) {
            field("License", p->license);
            field("Version", p->version);
            field("Source", p->url);
            if (!p->license_file.empty()) field("License file", leafName(p->license_file));
        }
        if (p && !p->credit_line.empty()) {
            out += md ? "\n> " + p->credit_line + "\n" : "Credit: " + p->credit_line + "\n";
        }
        if (!hasLicenseInfo(p)) {
            out += md ? "\n> ⚠ No licence or credit information recorded for this pack yet.\n"
                      : "WARNING: no licence or credit information recorded for this pack yet.\n";
        }
        constexpr std::size_t kListMax = 60;
        out += md ? "\n<details><summary>" + std::to_string(names.size()) + " asset(s) used</summary>\n\n"
                  : "Assets used (" + std::to_string(names.size()) + "): ";
        for (std::size_t i = 0; i < names.size() && i < kListMax; ++i) {
            out += md ? "- " + names[i] + "\n" : (i ? ", " : "") + names[i];
        }
        if (names.size() > kListMax) {
            out += md ? "- …and " + std::to_string(names.size() - kListMax) + " more\n"
                      : ", ...and " + std::to_string(names.size() - kListMax) + " more";
        }
        out += md ? "\n</details>\n\n" : "\n\n";
    }

    if (format != CreditsFormat::Csv && !rep.unknown_origin.empty()) {
        const bool md = (format == CreditsFormat::Markdown);
        out += md ? "## Needs review\n\nThese Workspace files have no recorded Source pack:\n\n"
                  : "NEEDS REVIEW - Workspace files with no recorded Source pack:\n";
        for (const auto& p : rep.unknown_origin) out += (md ? "- " : "  ") + platform::wideToUtf8(p) + "\n";
        out += "\n";
    } else if (format == CreditsFormat::Csv) {
        for (const auto& p : rep.unknown_origin) {
            out += csvCell(leafName(p)) + ",(unknown origin),,,,," + "\r\n";
        }
    }
    rep.text = std::move(out);
    return rep;
}

}  // namespace iao
