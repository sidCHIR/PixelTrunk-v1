#include "core/engine_link.hpp"
#include "core/rename_pattern.hpp"
#include "platform/windows_platform.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QString>

#include "platform/win32_compat.hpp"

#include <algorithm>
#include <filesystem>
#include <set>
#include <system_error>

namespace iao {

namespace fs = std::filesystem;

const char* engineKindName(EngineKind k) noexcept {
    switch (k) {
        case EngineKind::Godot: return "Godot";
        case EngineKind::Unity: return "Unity";
        case EngineKind::Unreal: return "Unreal Engine";
    }
    return "Engine";
}

const char* engineKindKey(EngineKind k) noexcept {
    switch (k) {
        case EngineKind::Godot: return "godot";
        case EngineKind::Unity: return "unity";
        case EngineKind::Unreal: return "unreal";
    }
    return "godot";
}

std::optional<EngineKind> engineKindFromKey(std::string_view key) noexcept {
    if (key == "godot") return EngineKind::Godot;
    if (key == "unity") return EngineKind::Unity;
    if (key == "unreal") return EngineKind::Unreal;
    return std::nullopt;
}

std::wstring defaultImportSubdir(EngineKind kind) {
    switch (kind) {
        case EngineKind::Godot: return L"assets";
        case EngineKind::Unity: return platform::nat(L"Assets\\PixelTrunk");
        case EngineKind::Unreal: return platform::nat(L"Content\\PixelTrunk");
    }
    return L"assets";
}

namespace {

QString readSmallText(const fs::path& p) {
    QFile f(QString::fromStdWString(p.wstring()));
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(f.read(256 * 1024));
}

std::optional<EngineLink> detectAt(const fs::path& dir) {
    std::error_code ec;
    // Godot: project.godot
    const fs::path godot = dir / L"project.godot";
    if (fs::is_regular_file(godot, ec)) {
        EngineLink l;
        l.kind = EngineKind::Godot;
        l.project_root = dir.wstring();
        const QString text = readSmallText(godot);
        const auto name = QRegularExpression(QStringLiteral("config/name\\s*=\\s*\"([^\"]*)\"")).match(text);
        l.name = name.hasMatch() ? name.captured(1).toStdString() : platform::wideToUtf8(dir.filename().wstring());
        const auto feat = QRegularExpression(QStringLiteral("config/features\\s*=\\s*PackedStringArray\\(\"(\\d+\\.\\d+)")).match(text);
        if (feat.hasMatch()) {
            l.engine_version = feat.captured(1).toStdString();
        } else if (QRegularExpression(QStringLiteral("config_version\\s*=\\s*4")).match(text).hasMatch()) {
            l.engine_version = "3.x";
        }
        l.import_subdir = defaultImportSubdir(l.kind);
        return l;
    }
    // Unreal: <Name>.uproject
    for (const auto& e : fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
        std::error_code e2;
        if (!e.is_regular_file(e2)) continue;
        std::wstring ext = e.path().extension().wstring();
        std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
        if (ext != L".uproject") continue;
        EngineLink l;
        l.kind = EngineKind::Unreal;
        l.project_root = dir.wstring();
        l.name = platform::wideToUtf8(e.path().stem().wstring());
        const QJsonDocument doc = QJsonDocument::fromJson(readSmallText(e.path()).toUtf8());
        l.engine_version = doc.object().value(QStringLiteral("EngineAssociation")).toString().toStdString();
        l.import_subdir = defaultImportSubdir(l.kind);
        return l;
    }
    ec.clear();
    // Unity: Assets/ + ProjectSettings/ProjectVersion.txt
    const fs::path ver = dir / L"ProjectSettings" / L"ProjectVersion.txt";
    if (fs::is_directory(dir / L"Assets", ec) && fs::is_regular_file(ver, ec)) {
        EngineLink l;
        l.kind = EngineKind::Unity;
        l.project_root = dir.wstring();
        l.name = platform::wideToUtf8(dir.filename().wstring());
        const QString settings = readSmallText(dir / L"ProjectSettings" / L"ProjectSettings.asset");
        const auto pn = QRegularExpression(QStringLiteral("productName:\\s*(.+)")).match(settings);
        if (pn.hasMatch()) l.name = pn.captured(1).trimmed().toStdString();
        const auto v = QRegularExpression(QStringLiteral("m_EditorVersion:\\s*(\\S+)")).match(readSmallText(ver));
        if (v.hasMatch()) l.engine_version = v.captured(1).toStdString();
        l.import_subdir = defaultImportSubdir(l.kind);
        return l;
    }
    return std::nullopt;
}

std::wstring lowerExt(const fs::path& p) {
    std::wstring e = p.extension().wstring();
    std::transform(e.begin(), e.end(), e.begin(), ::towlower);
    return e;
}

}  // namespace

std::optional<EngineLink> detectEngineProject(const std::wstring& folder) {
    std::error_code ec;
    fs::path dir(folder);
    if (fs::is_regular_file(dir, ec)) dir = dir.parent_path();
    for (int i = 0; i < 8 && !dir.empty(); ++i) {
        if (auto l = detectAt(dir)) {
            l->project_root = platform::normalizeSeparators(l->project_root);
            return l;
        }
        if (dir == dir.parent_path()) break;
        dir = dir.parent_path();
    }
    return std::nullopt;
}

bool engineSupportsExtension(EngineKind kind, std::wstring_view ext) {
    static const std::set<std::wstring> common = {
        L".png", L".jpg", L".jpeg", L".bmp", L".tga", L".exr", L".hdr", L".wav", L".ogg", L".ttf", L".otf",
        L".fbx", L".obj", L".json", L".csv", L".txt", L".tif", L".tiff"};
    static const std::set<std::wstring> godot = {L".webp", L".svg", L".dds", L".ktx", L".glb", L".gltf", L".dae",
                                                 L".blend", L".mp3", L".woff", L".woff2", L".fnt", L".tres", L".res", L".dds"};
    static const std::set<std::wstring> unity = {L".psd", L".gif", L".tif", L".tiff", L".dae", L".3ds", L".dxf", L".blend",
                                                 L".mp3", L".aif", L".aiff", L".flac", L".mod", L".it", L".s3m", L".xm",
                                                 L".bytes", L".xml", L".yaml"};
    static const std::set<std::wstring> unreal = {L".psd", L".dds", L".tif", L".tiff", L".glb", L".gltf", L".usd", L".usda",
                                                  L".usdz", L".aif", L".aiff", L".flac", L".abc"};
    const std::wstring e(ext);
    if (common.contains(e)) return true;
    switch (kind) {
        case EngineKind::Godot: return godot.contains(e);
        case EngineKind::Unity: return unity.contains(e);
        case EngineKind::Unreal: return unreal.contains(e);
    }
    return false;
}

std::string engineReferencePath(const EngineLink& link, const std::wstring& abs_path) {
    const std::wstring root = platform::normalizeSeparators(link.project_root);
    std::wstring norm = platform::normalizeSeparators(abs_path);
    std::wstring rel = norm;
    if (platform::isSubpathOrEqual(norm, root)) {
        rel = norm.substr(root.size());
        while (!rel.empty() && (rel.front() == platform::kSep || rel.front() == L'/')) rel.erase(rel.begin());
    }
    std::replace(rel.begin(), rel.end(), platform::kSep, L'/');
    switch (link.kind) {
        case EngineKind::Godot:
            return "res://" + platform::wideToUtf8(rel);
        case EngineKind::Unity:
            return platform::wideToUtf8(rel);  // already starts with Assets/
        case EngineKind::Unreal: {
            // Content/PixelTrunk/hero.png  ->  /Game/PixelTrunk/hero
            std::wstring r = rel;
            if (r.rfind(L"Content/", 0) == 0) r = r.substr(8);
            const auto dot = r.find_last_of(L'.');
            const auto slash = r.find_last_of(L'/');
            if (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash)) r = r.substr(0, dot);
            // Unreal asset names cannot contain spaces or dots.
            for (auto& c : r) {
                if (c == L' ' || c == L'.') c = L'_';
            }
            return "/Game/" + platform::wideToUtf8(r);
        }
    }
    return platform::wideToUtf8(rel);
}

EngineSendResult sendToEngine(const EngineLink& link, const std::vector<EngineSendItem>& items, const EngineProgressSink* progress) {
    EngineSendResult res;
    std::error_code ec;
    if (!fs::is_directory(link.project_root, ec)) {
        res.outcome.message = "The " + std::string(engineKindName(link.kind)) + " project folder is missing. Re-link it in Engines.";
        return res;
    }
    const fs::path base = fs::path(link.project_root) / link.import_subdir;
    std::uint64_t total = 0;
    for (const auto& it : items) {
        std::error_code e2;
        total += fs::file_size(it.source_path, e2);
    }
    if (progress && progress->onStartRunning) progress->onStartRunning(static_cast<std::int64_t>(items.size()), total);

    std::size_t copied = 0, skipped = 0;
    for (const auto& it : items) {
        if (progress && progress->isCancelled && progress->isCancelled()) {
            res.outcome.cancelled = true;
            break;
        }
        const fs::path src(it.source_path);
        const std::string leaf_u8 = platform::wideToUtf8(src.filename().wstring());
        if (!engineSupportsExtension(link.kind, lowerExt(src))) {
            res.unsupported.push_back(it.source_path);
            res.outcome.skipped.push_back(it.source_path);
            if (progress && progress->onAdvance) progress->onAdvance(0, 0, 1, 0, leaf_u8);
            continue;
        }
        fs::path dst_dir = base;
        if (link.layout == EngineFolderLayout::KeepStructure && !it.relative_folder.empty()) dst_dir /= it.relative_folder;
        fs::create_directories(dst_dir, ec);
        if (ec) {
            res.outcome.failed.push_back({it.source_path, "Could not create " + platform::wideToUtf8(dst_dir.wstring()) + ": " + ec.message()});
            ec.clear();
            continue;
        }
        fs::path dst = dst_dir / src.filename();
        if (!link.rename_pattern.empty()) {
            RenamePatternOptions ro;
            ro.pattern = link.rename_pattern;
            RenameTokenValues tv;
            tv.stem = src.stem().wstring();
            tv.folder = src.parent_path().filename().wstring();
            tv.index = copied + skipped + 1;
            std::string perr;
            if (auto stem = expandRenamePattern(ro, tv, &perr); stem && platform::validateWindowsLeafName(*stem + src.extension().wstring(), nullptr)) {
                dst = dst_dir / (*stem + src.extension().wstring());
            }
        }
        std::error_code e3;
        if (fs::exists(dst, e3)) {
            if (link.collision == EngineCollision::Skip) {
                ++skipped;
                res.outcome.skipped.push_back(it.source_path);
                if (progress && progress->onAdvance) progress->onAdvance(0, 0, 1, 0, leaf_u8);
                continue;
            }
            if (link.collision == EngineCollision::KeepBoth) {
                for (int n = 2; n < 10000 && fs::exists(dst, e3); ++n) {
                    dst = dst_dir / (src.stem().wstring() + L" (" + std::to_wstring(n) + L")" + src.extension().wstring());
                }
            }
        }
        // Copy to a temp file next to the target, then swap it in, so the engine never sees a half-written file.
        const fs::path tmp = dst_dir / (L".pixeltrunk-" + src.filename().wstring() + L".tmp");
        std::string ce;
        if (!CopyFileW(platform::toExtendedPath(src.wstring()).c_str(), platform::toExtendedPath(tmp.wstring()).c_str(), FALSE)) {
            ce = "Copy failed (Windows error " + std::to_string(GetLastError()) + ")";
        } else if (!MoveFileExW(platform::toExtendedPath(tmp.wstring()).c_str(), platform::toExtendedPath(dst.wstring()).c_str(),
                                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            ce = "Could not replace the existing file (Windows error " + std::to_string(GetLastError()) + "). Is it open in the editor?";
            std::error_code rm;
            fs::remove(tmp, rm);
        }
        if (!ce.empty()) {
            res.outcome.failed.push_back({it.source_path, ce});
            if (progress && progress->onAdvance) progress->onAdvance(0, 1, 0, 0, leaf_u8);
            continue;
        }
        ++copied;
        std::error_code se;
        const auto sz = fs::file_size(dst, se);
        res.outcome.bytes_transferred += se ? 0 : sz;
        res.written.push_back(dst.wstring());
        res.references.push_back(engineReferencePath(link, dst.wstring()));
        res.outcome.completed.push_back({it.source_path, dst.wstring()});
        if (progress && progress->onAdvance) progress->onAdvance(1, 0, 0, se ? 0 : sz, leaf_u8);
    }
    res.outcome.ok = res.outcome.failed.empty() && !res.outcome.cancelled;
    std::string msg = "Sent " + std::to_string(copied) + " file(s) to " + link.name + " (" + engineKindName(link.kind) + ").";
    if (skipped) msg += " " + std::to_string(skipped) + " already there (skipped).";
    if (!res.unsupported.empty()) msg += " " + std::to_string(res.unsupported.size()) + " file type(s) this engine can't import were left out.";
    if (!res.outcome.failed.empty()) msg += " " + std::to_string(res.outcome.failed.size()) + " failed.";
    res.outcome.message = msg;
    return res;
}

// ---------------------------------------------------------------------------
// EngineLinkStore
// ---------------------------------------------------------------------------
EngineLinkStore::EngineLinkStore(std::wstring file_path) {
    path_ = file_path.empty() ? platform::defaultNativeDataDirectory() + platform::nat(L"\\engine_links.json")
                              : platform::normalizeSeparators(file_path);
    load();
}

std::vector<EngineLink> EngineLinkStore::linksFor(const std::string& project_id) const {
    if (auto it = links_.find(project_id); it != links_.end()) return it->second;
    return {};
}

std::optional<EngineLink> EngineLinkStore::defaultFor(const std::string& project_id) const {
    const auto links = linksFor(project_id);
    for (const auto& l : links) {
        if (l.is_default) return l;
    }
    if (!links.empty()) return links.front();
    return std::nullopt;
}

bool EngineLinkStore::setLinks(const std::string& project_id, std::vector<EngineLink> links, std::string* error_out) {
    links_[project_id] = std::move(links);
    return save(error_out);
}

bool EngineLinkStore::addOrUpdate(const std::string& project_id, const EngineLink& link, std::string* error_out) {
    auto& v = links_[project_id];
    if (link.is_default) {
        for (auto& l : v) l.is_default = false;
    }
    const std::wstring key = platform::caseFold(link.project_root);
    auto it = std::find_if(v.begin(), v.end(), [&](const EngineLink& l) { return platform::caseFold(l.project_root) == key; });
    if (it != v.end()) {
        *it = link;
    } else {
        v.push_back(link);
    }
    if (std::none_of(v.begin(), v.end(), [](const EngineLink& l) { return l.is_default; })) v.front().is_default = true;
    return save(error_out);
}

bool EngineLinkStore::remove(const std::string& project_id, const std::wstring& project_root, std::string* error_out) {
    auto& v = links_[project_id];
    const std::wstring key = platform::caseFold(project_root);
    v.erase(std::remove_if(v.begin(), v.end(), [&](const EngineLink& l) { return platform::caseFold(l.project_root) == key; }), v.end());
    if (!v.empty() && std::none_of(v.begin(), v.end(), [](const EngineLink& l) { return l.is_default; })) v.front().is_default = true;
    return save(error_out);
}

bool EngineLinkStore::load() {
    links_.clear();
    QFile f(QString::fromStdWString(path_));
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) return false;
    const QJsonObject projects = doc.object().value(QStringLiteral("projects")).toObject();
    for (auto it = projects.begin(); it != projects.end(); ++it) {
        std::vector<EngineLink> v;
        for (const QJsonValue& jv : it.value().toArray()) {
            const QJsonObject o = jv.toObject();
            const auto kind = engineKindFromKey(o.value(QStringLiteral("kind")).toString().toStdString());
            if (!kind) continue;
            EngineLink l;
            l.kind = *kind;
            l.project_root = o.value(QStringLiteral("project_root")).toString().toStdWString();
            l.name = o.value(QStringLiteral("name")).toString().toStdString();
            l.engine_version = o.value(QStringLiteral("engine_version")).toString().toStdString();
            l.import_subdir = o.value(QStringLiteral("import_subdir")).toString(QString::fromStdWString(defaultImportSubdir(l.kind))).toStdWString();
            l.layout = o.value(QStringLiteral("layout")).toString() == QStringLiteral("flat") ? EngineFolderLayout::Flat
                                                                                              : EngineFolderLayout::KeepStructure;
            const QString col = o.value(QStringLiteral("collision")).toString();
            l.collision = col == QStringLiteral("skip") ? EngineCollision::Skip
                        : col == QStringLiteral("keep_both") ? EngineCollision::KeepBoth
                                                             : EngineCollision::Replace;
            l.is_default = o.value(QStringLiteral("default")).toBool(false);
            l.rename_pattern = o.value(QStringLiteral("rename_pattern")).toString().toStdWString();
            if (!l.project_root.empty()) v.push_back(std::move(l));
        }
        links_[it.key().toStdString()] = std::move(v);
    }
    return true;
}

bool EngineLinkStore::save(std::string* error_out) const {
    QJsonObject projects;
    for (const auto& [pid, v] : links_) {
        QJsonArray arr;
        for (const auto& l : v) {
            QJsonObject o;
            o.insert(QStringLiteral("kind"), QString::fromLatin1(engineKindKey(l.kind)));
            o.insert(QStringLiteral("project_root"), QString::fromStdWString(l.project_root));
            o.insert(QStringLiteral("name"), QString::fromStdString(l.name));
            o.insert(QStringLiteral("engine_version"), QString::fromStdString(l.engine_version));
            o.insert(QStringLiteral("import_subdir"), QString::fromStdWString(l.import_subdir));
            o.insert(QStringLiteral("layout"), l.layout == EngineFolderLayout::Flat ? QStringLiteral("flat") : QStringLiteral("keep"));
            o.insert(QStringLiteral("collision"), l.collision == EngineCollision::Skip ? QStringLiteral("skip")
                                                  : l.collision == EngineCollision::KeepBoth ? QStringLiteral("keep_both")
                                                                                             : QStringLiteral("replace"));
            o.insert(QStringLiteral("default"), l.is_default);
            o.insert(QStringLiteral("rename_pattern"), QString::fromStdWString(l.rename_pattern));
            arr.append(o);
        }
        projects.insert(QString::fromStdString(pid), arr);
    }
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("projects"), projects);
    const QByteArray payload = QJsonDocument(root).toJson(QJsonDocument::Indented);
    return platform::atomicWriteFile(path_, std::string_view(payload.constData(), static_cast<std::size_t>(payload.size())), error_out);
}

}  // namespace iao
