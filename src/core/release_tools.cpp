#include "core/release_tools.hpp"
#include "core/zip_pack.hpp"
#include "platform/windows_platform.hpp"
#include "pixeltrunk_version.h"

#include <QBuffer>
#include <QDateTime>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QRegularExpression>
#include <QTextStream>
#include <QUrl>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <set>

#include "miniz.h"

namespace iao {

namespace fs = std::filesystem;

namespace {

std::string nowIso() { return QDateTime::currentDateTimeUtc().toString(Qt::ISODate).toStdString(); }

std::string shaOf(const std::wstring& p) {
    std::string err;
    auto h = platform::sha256FileHex(p, &err);
    return h ? *h : std::string();
}

QString readText(const fs::path& p, qint64 cap = 8 * 1024 * 1024) {
    QFile f(QString::fromStdWString(p.wstring()));
    if (!f.open(QIODevice::ReadOnly) || f.size() > cap) return {};
    return QString::fromUtf8(f.readAll());
}

bool writeJson(const std::wstring& file, const QJsonDocument& doc, std::string* err) {
    const QByteArray b = doc.toJson(QJsonDocument::Indented);
    std::error_code ec;
    fs::create_directories(fs::path(file).parent_path(), ec);
    return platform::atomicWriteFile(file, std::string_view(b.constData(), static_cast<std::size_t>(b.size())), err);
}

QString colorHex(const QColor& c) { return c.name(QColor::HexRgb); }

}  // namespace

// ---------------------------------------------------------------- VersionStore
VersionStore::VersionStore(std::wstring root) : root_(std::move(root)) {}

std::wstring VersionStore::dirFor(const std::wstring& path) const {
    const std::wstring key = platform::caseFold(platform::normalizeSeparators(path));
    const std::string u8 = platform::wideToUtf8(key);
    return (fs::path(root_) / platform::utf8ToWide(platform::sha256BytesHex(u8.data(), u8.size()).substr(0, 24))).wstring();
}

std::vector<AssetVersion> VersionStore::list(const std::wstring& path) const {
    std::vector<AssetVersion> out;
    const QJsonArray arr = QJsonDocument::fromJson(readText(fs::path(dirFor(path)) / L"versions.json").toUtf8()).array();
    for (const QJsonValue& v : arr) {
        const QJsonObject o = v.toObject();
        AssetVersion av;
        av.file = (fs::path(dirFor(path)) / o.value(QStringLiteral("file")).toString().toStdWString()).wstring();
        av.label = o.value(QStringLiteral("label")).toString().toStdString();
        av.created = o.value(QStringLiteral("created")).toString().toStdString();
        av.sha256 = o.value(QStringLiteral("sha256")).toString().toStdString();
        av.size = static_cast<std::uint64_t>(o.value(QStringLiteral("size")).toInteger());
        out.push_back(av);
    }
    std::reverse(out.begin(), out.end());
    return out;
}

std::optional<AssetVersion> VersionStore::save(const std::wstring& path, const std::string& label, std::string* err) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
        if (err) *err = "The asset file is missing.";
        return std::nullopt;
    }
    const std::string sha = shaOf(path);
    auto existing = list(path);
    if (!existing.empty() && existing.front().sha256 == sha) {
        if (err) *err = "This version is already saved (no changes since the last one).";
        return std::nullopt;
    }
    const fs::path dir = dirFor(path);
    fs::create_directories(dir, ec);
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    const std::wstring name = stamp.toStdWString() + L"_" + platform::utf8ToWide(sha.substr(0, 8)) + fs::path(path).extension().wstring();
    fs::copy_file(path, dir / name, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        if (err) *err = "Could not store the version: " + ec.message();
        return std::nullopt;
    }
    AssetVersion v{(dir / name).wstring(), label, nowIso(), sha, fs::file_size(path, ec)};
    QJsonArray arr = QJsonDocument::fromJson(readText(dir / L"versions.json").toUtf8()).array();
    QJsonObject o;
    o.insert(QStringLiteral("file"), QString::fromStdWString(name));
    o.insert(QStringLiteral("label"), QString::fromStdString(label));
    o.insert(QStringLiteral("created"), QString::fromStdString(v.created));
    o.insert(QStringLiteral("sha256"), QString::fromStdString(sha));
    o.insert(QStringLiteral("size"), static_cast<qint64>(v.size));
    o.insert(QStringLiteral("asset"), QString::fromStdWString(path));
    arr.append(o);
    if (!writeJson((dir / L"versions.json").wstring(), QJsonDocument(arr), err)) return std::nullopt;
    return v;
}

std::optional<std::wstring> VersionStore::restoreAsNew(const std::wstring& asset, const AssetVersion& v, std::string* err) const {
    const fs::path a(asset);
    const QString date = QString::fromStdString(v.created).left(10);
    fs::path out = a.parent_path() / (a.stem().wstring() + L" (v" + date.toStdWString() + L")" + a.extension().wstring());
    std::error_code ec;
    for (int n = 2; fs::exists(out, ec) && n < 1000; ++n)
        out = a.parent_path() / (a.stem().wstring() + L" (v" + date.toStdWString() + L"-" + std::to_wstring(n) + L")" + a.extension().wstring());
    fs::copy_file(v.file, out, fs::copy_options::none, ec);
    if (ec) {
        if (err) *err = ec.message();
        return std::nullopt;
    }
    return out.wstring();
}

void VersionStore::rekey(const std::wstring& old_path, const std::wstring& new_path) {
    std::error_code ec;
    const fs::path from = dirFor(old_path), to = dirFor(new_path);
    if (!fs::is_directory(from, ec) || fs::exists(to, ec)) return;
    fs::rename(from, to, ec);
}

QImage pixelDiff(const QImage& a0, const QImage& b0, QColor hl, int* changed_out) {
    const QSize s(std::max(a0.width(), b0.width()), std::max(a0.height(), b0.height()));
    QImage a(s, QImage::Format_ARGB32), b(s, QImage::Format_ARGB32);
    a.fill(Qt::transparent);
    b.fill(Qt::transparent);
    {
        QPainter pa(&a);
        pa.drawImage(0, 0, a0);
        QPainter pb(&b);
        pb.drawImage(0, 0, b0);
    }
    QImage out(s, QImage::Format_ARGB32);
    int changed = 0;
    for (int y = 0; y < s.height(); ++y) {
        const auto* la = reinterpret_cast<const QRgb*>(a.constScanLine(y));
        const auto* lb = reinterpret_cast<const QRgb*>(b.constScanLine(y));
        auto* lo = reinterpret_cast<QRgb*>(out.scanLine(y));
        for (int x = 0; x < s.width(); ++x) {
            if (la[x] != lb[x]) {
                ++changed;
                lo[x] = hl.rgba();
            } else {
                const QRgb p = la[x];
                lo[x] = qRgba(qRed(p) / 3, qGreen(p) / 3, qBlue(p) / 3, qAlpha(p) / 2);
            }
        }
    }
    if (changed_out) *changed_out = changed;
    return out;
}

// ---------------------------------------------------------------- variants
QImage applyRecipe(const QImage& src0, const VariantRecipe& r) {
    QImage img = src0.convertToFormat(QImage::Format_ARGB32);
    if (!r.palette_swap.empty()) {
        for (int y = 0; y < img.height(); ++y) {
            auto* line = reinterpret_cast<QRgb*>(img.scanLine(y));
            for (int x = 0; x < img.width(); ++x) {
                for (const auto& [from, to] : r.palette_swap) {
                    if (qAlpha(line[x]) && (line[x] & 0xFFFFFF) == (from.rgb() & 0xFFFFFF)) {
                        line[x] = qRgba(to.red(), to.green(), to.blue(), qAlpha(line[x]));
                        break;
                    }
                }
            }
        }
    }
    if (r.trim) {
        int x0 = img.width(), y0 = img.height(), x1 = -1, y1 = -1;
        for (int y = 0; y < img.height(); ++y)
            for (int x = 0; x < img.width(); ++x)
                if (qAlpha(img.pixel(x, y))) { x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y); }
        if (x1 >= 0) img = img.copy(x0, y0, x1 - x0 + 1, y1 - y0 + 1);
    }
    if (r.outline_px > 0) {
        const int o = std::min(r.outline_px, 16);
        QImage out(img.width() + 2 * o, img.height() + 2 * o, QImage::Format_ARGB32);
        out.fill(Qt::transparent);
        for (int y = 0; y < out.height(); ++y)
            for (int x = 0; x < out.width(); ++x) {
                const int sx = x - o, sy = y - o;
                if (sx >= 0 && sy >= 0 && sx < img.width() && sy < img.height() && qAlpha(img.pixel(sx, sy))) continue;
                bool near = false;
                for (int dy = -o; dy <= o && !near; ++dy)
                    for (int dx = -o; dx <= o && !near; ++dx) {
                        if (std::abs(dx) + std::abs(dy) > o) continue;
                        const int nx = sx + dx, ny = sy + dy;
                        near = nx >= 0 && ny >= 0 && nx < img.width() && ny < img.height() && qAlpha(img.pixel(nx, ny));
                    }
                if (near) out.setPixel(x, y, r.outline.rgba());
            }
        QPainter p(&out);
        p.drawImage(o, o, img);
        img = out;
    }
    if (r.scale > 1) img = img.scaled(img.size() * std::min(r.scale, 16), Qt::IgnoreAspectRatio, Qt::FastTransformation);
    return img;
}

VariantStore::VariantStore(std::wstring file) : file_(std::move(file)) { load(); }

void VariantStore::load() {
    records_.clear();
    for (const QJsonValue& v : QJsonDocument::fromJson(readText(file_).toUtf8()).array()) {
        const QJsonObject o = v.toObject();
        VariantRecord r;
        r.source = o.value(QStringLiteral("source")).toString().toStdWString();
        r.output = o.value(QStringLiteral("output")).toString().toStdWString();
        r.source_sha256 = o.value(QStringLiteral("source_sha256")).toString().toStdString();
        const QJsonObject rc = o.value(QStringLiteral("recipe")).toObject();
        r.recipe.scale = rc.value(QStringLiteral("scale")).toInt(1);
        r.recipe.trim = rc.value(QStringLiteral("trim")).toBool();
        r.recipe.outline_px = rc.value(QStringLiteral("outline_px")).toInt();
        r.recipe.outline = QColor(rc.value(QStringLiteral("outline")).toString(QStringLiteral("#000000")));
        r.recipe.suffix = rc.value(QStringLiteral("suffix")).toString().toStdString();
        for (const QJsonValue& sw : rc.value(QStringLiteral("palette_swap")).toArray()) {
            const QJsonArray pair = sw.toArray();
            if (pair.size() == 2) r.recipe.palette_swap.emplace_back(QColor(pair[0].toString()), QColor(pair[1].toString()));
        }
        records_.push_back(std::move(r));
    }
}

bool VariantStore::save(std::string* err) const {
    QJsonArray arr;
    for (const auto& r : records_) {
        QJsonObject rc;
        rc.insert(QStringLiteral("scale"), r.recipe.scale);
        rc.insert(QStringLiteral("trim"), r.recipe.trim);
        rc.insert(QStringLiteral("outline_px"), r.recipe.outline_px);
        rc.insert(QStringLiteral("outline"), colorHex(r.recipe.outline));
        rc.insert(QStringLiteral("suffix"), QString::fromStdString(r.recipe.suffix));
        QJsonArray sw;
        for (const auto& [a, b] : r.recipe.palette_swap) sw.append(QJsonArray{colorHex(a), colorHex(b)});
        rc.insert(QStringLiteral("palette_swap"), sw);
        QJsonObject o;
        o.insert(QStringLiteral("source"), QString::fromStdWString(r.source));
        o.insert(QStringLiteral("output"), QString::fromStdWString(r.output));
        o.insert(QStringLiteral("source_sha256"), QString::fromStdString(r.source_sha256));
        o.insert(QStringLiteral("recipe"), rc);
        arr.append(o);
    }
    return writeJson(file_, QJsonDocument(arr), err);
}

std::optional<VariantRecord> VariantStore::build(const std::wstring& source, const VariantRecipe& r, std::string* err) {
    QImage src(QString::fromStdWString(source));
    if (src.isNull()) {
        if (err) *err = "Could not read the source image.";
        return std::nullopt;
    }
    const fs::path sp(source);
    std::string suffix = r.suffix.empty() ? std::string("_variant") : r.suffix;
    const fs::path out = sp.parent_path() / (sp.stem().wstring() + QString::fromStdString(suffix).toStdWString() + L".png");
    if (platform::caseFold(out.wstring()) == platform::caseFold(sp.wstring())) {
        if (err) *err = "The variant would overwrite its source; choose a suffix.";
        return std::nullopt;
    }
    const QImage img = applyRecipe(src, r);
    if (!img.save(QString::fromStdWString(out.wstring()), "PNG")) {
        if (err) *err = "Could not write the variant.";
        return std::nullopt;
    }
    VariantRecord rec{source, out.wstring(), r, shaOf(source)};
    std::erase_if(records_, [&](const VariantRecord& x) { return platform::caseFold(x.output) == platform::caseFold(rec.output); });
    records_.push_back(rec);
    save(err);
    return rec;
}

std::vector<VariantRecord> VariantStore::stale() const {
    std::vector<VariantRecord> out;
    for (const auto& r : records_) {
        std::error_code ec;
        if (!fs::exists(r.source, ec)) continue;  // source gone: nothing to rebuild from
        if (!fs::exists(r.output, ec) || shaOf(r.source) != r.source_sha256) out.push_back(r);
    }
    return out;
}

int VariantStore::rebuildStale(std::string* err) {
    int n = 0;
    for (const auto& r : stale()) {
        if (build(r.source, r.recipe, err)) ++n;
    }
    return n;
}

// ---------------------------------------------------------------- alignment
AlignmentReport analyseAlignment(const std::vector<QImage>& frames, int tol) {
    AlignmentReport rep;
    std::vector<int> fx, fy;
    for (std::size_t i = 0; i < frames.size(); ++i) {
        const QImage f = frames[i].convertToFormat(QImage::Format_ARGB32);
        FrameAlignment a;
        a.index = static_cast<int>(i);
        int bottom = -1, minx = f.width(), maxx = -1;
        double sx = 0, sy = 0, n = 0;
        for (int y = 0; y < f.height(); ++y)
            for (int x = 0; x < f.width(); ++x)
                if (qAlpha(f.pixel(x, y)) > 0) {
                    bottom = std::max(bottom, y);
                    sx += x;
                    sy += y;
                    n += 1;
                }
        if (n == 0) {
            a.empty = true;
            rep.frames.push_back(a);
            continue;
        }
        // Foot = horizontal centre of the opaque pixels in the lowest 2 rows.
        for (int y = std::max(0, bottom - 1); y <= bottom; ++y)
            for (int x = 0; x < f.width(); ++x)
                if (qAlpha(f.pixel(x, y)) > 0) { minx = std::min(minx, x); maxx = std::max(maxx, x); }
        a.foot = QPoint((minx + maxx) / 2, bottom);
        a.centroid = QPointF(sx / n, sy / n);
        fx.push_back(a.foot.x());
        fy.push_back(a.foot.y());
        rep.frames.push_back(a);
    }
    if (fx.empty()) return rep;
    auto median = [](std::vector<int> v) { std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2), v.end()); return v[v.size() / 2]; };
    rep.median_foot = QPoint(median(fx), median(fy));
    for (auto& a : rep.frames) {
        if (a.empty) continue;
        a.dx = a.foot.x() - rep.median_foot.x();
        a.dy = a.foot.y() - rep.median_foot.y();
        a.flagged = std::abs(a.dx) > tol || std::abs(a.dy) > tol;
        rep.max_shift = std::max({rep.max_shift, std::abs(a.dx), std::abs(a.dy)});
        rep.flagged += a.flagged ? 1 : 0;
    }
    return rep;
}

QImage onionSkin(const std::vector<QImage>& frames, int index, const AlignmentReport& rep) {
    if (frames.empty()) return {};
    const int n = static_cast<int>(frames.size());
    index = std::clamp(index, 0, n - 1);
    const QSize s = frames[static_cast<std::size_t>(index)].size();
    QImage out(s, QImage::Format_ARGB32_Premultiplied);
    out.fill(Qt::transparent);
    QPainter p(&out);
    p.setOpacity(0.28);
    if (index > 0) p.drawImage(0, 0, frames[static_cast<std::size_t>(index - 1)]);
    if (index + 1 < n) p.drawImage(0, 0, frames[static_cast<std::size_t>(index + 1)]);
    p.setOpacity(1.0);
    p.drawImage(0, 0, frames[static_cast<std::size_t>(index)]);
    p.setPen(QColor(0xC6, 0xF4, 0x32));
    p.drawLine(0, rep.median_foot.y(), s.width(), rep.median_foot.y());
    if (static_cast<std::size_t>(index) < rep.frames.size() && !rep.frames[static_cast<std::size_t>(index)].empty) {
        const auto& f = rep.frames[static_cast<std::size_t>(index)];
        p.setPen(f.flagged ? QColor(0xFF, 0x4D, 0x4D) : QColor(0x5B, 0xC8, 0xFF));
        p.drawPoint(f.foot);
        p.drawLine(rep.median_foot.x(), 0, rep.median_foot.x(), s.height());
    }
    return out;
}

// ---------------------------------------------------------------- Godot usage map
UsageMap buildGodotUsageMap(const std::wstring& project_root) {
    UsageMap map;
    std::map<std::string, std::string> uid_to_res;  // uid://… -> res://…
    const fs::path root(project_root);
    std::error_code ec;
    std::vector<fs::path> text_files;
    for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        std::error_code e2;
        const std::wstring leaf = it->path().filename().wstring();
        if (it->is_directory(e2)) {
            if (leaf == L".godot" || leaf == L".git" || leaf == L".import") it.disable_recursion_pending();
            continue;
        }
        std::wstring ext = it->path().extension().wstring();
        std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
        if (ext == L".import") {
            // uid="uid://abc" in [remap] of foo.png.import
            const QString t = readText(it->path(), 64 * 1024);
            const auto m = QRegularExpression(QStringLiteral("uid=\"(uid://[^\"]+)\"")).match(t);
            if (m.hasMatch()) {
                fs::path asset = it->path();
                asset.replace_extension();
                std::wstring rel = fs::relative(asset, root, e2).wstring();
                std::replace(rel.begin(), rel.end(), platform::kSep, L'/');
                uid_to_res[m.captured(1).toStdString()] = "res://" + platform::wideToUtf8(rel);
            }
        } else if (ext == L".tscn" || ext == L".tres" || ext == L".gd" || ext == L".gdshader" || ext == L".godot" || ext == L".cfg") {
            text_files.push_back(it->path());
        }
    }
    const QRegularExpression res_re(QStringLiteral("res://[^\"'\\s)\\]]+"));
    const QRegularExpression uid_re(QStringLiteral("uid://[a-z0-9]+"));
    const QRegularExpression dyn_re(QStringLiteral("\\b(load|preload|ResourceLoader\\.load)\\s*\\(\\s*[^\"'\\s)]"));
    for (const auto& f : text_files) {
        const QString text = readText(f);
        ++map.files_scanned;
        bool dynamic = false;
        const QStringList lines = text.split(QLatin1Char('\n'));
        for (int ln = 0; ln < lines.size(); ++ln) {
            const QString& line = lines[ln];
            std::set<std::string> on_line;
            for (auto it = res_re.globalMatch(line); it.hasNext();) on_line.insert(it.next().captured(0).toStdString());
            if (!line.contains(QStringLiteral("path=\""))) {
                for (auto it = uid_re.globalMatch(line); it.hasNext();) {
                    if (auto u = uid_to_res.find(it.next().captured(0).toStdString()); u != uid_to_res.end()) on_line.insert(u->second);
                }
            }
            for (const auto& r : on_line) map.by_res_path[r].push_back({f.wstring(), ln + 1, true});
            if (f.extension() == L".gd" && dyn_re.match(line).hasMatch()) dynamic = true;
        }
        if (dynamic) map.dynamic_loaders.push_back(f.wstring());
    }
    return map;
}

// ---------------------------------------------------------------- dependencies
DependencyReport findDependencies(const std::wstring& asset_path, const std::wstring& godot_root) {
    DependencyReport rep;
    const fs::path a(asset_path);
    std::wstring ext = a.extension().wstring();
    std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
    std::set<std::wstring> seen;
    auto add = [&](const QString& ref, const fs::path& base) {
        if (ref.isEmpty() || ref.startsWith(QStringLiteral("data:"))) return;
        fs::path p;
        if (ref.startsWith(QStringLiteral("res://"))) {
            if (godot_root.empty()) {
                rep.missing.push_back(ref.toStdString());
                return;
            }
            p = fs::path(godot_root) / ref.mid(6).toStdWString();
        } else {
            p = base / QUrl::fromPercentEncoding(ref.toUtf8()).toStdWString();
        }
        p = p.lexically_normal();
        std::error_code ec;
        if (fs::is_regular_file(p, ec)) {
            if (seen.insert(platform::caseFold(p.wstring())).second) rep.found.push_back(p.wstring());
        } else {
            rep.missing.push_back(ref.toStdString());
        }
    };
    if (ext == L".gltf") {
        const QJsonObject o = QJsonDocument::fromJson(readText(a, 256 * 1024 * 1024).toUtf8()).object();
        for (const char* key : {"buffers", "images"})
            for (const QJsonValue& v : o.value(QString::fromLatin1(key)).toArray()) add(v.toObject().value(QStringLiteral("uri")).toString(), a.parent_path());
    } else if (ext == L".obj" || ext == L".mtl") {
        const QString t = readText(a, 256 * 1024 * 1024);
        for (const QString& line : t.split(QLatin1Char('\n'))) {
            const QString l = line.trimmed();
            if (ext == L".obj" && l.startsWith(QStringLiteral("mtllib "))) {
                const QString mtl = l.mid(7).trimmed();
                add(mtl, a.parent_path());
                const auto sub = findDependencies((a.parent_path() / mtl.toStdWString()).wstring(), godot_root);
                for (const auto& f : sub.found)
                    if (seen.insert(platform::caseFold(f)).second) rep.found.push_back(f);
                for (const auto& m : sub.missing) rep.missing.push_back(m);
            } else if (ext == L".mtl" && (l.startsWith(QStringLiteral("map_")) || l.startsWith(QStringLiteral("bump ")) ||
                                          l.startsWith(QStringLiteral("disp ")) || l.startsWith(QStringLiteral("norm ")))) {
                const QStringList parts = l.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
                if (parts.size() >= 2) add(parts.last(), a.parent_path());  // options precede the file name
            }
        }
    } else if (ext == L".tres" || ext == L".tscn") {
        const QString t = readText(a);
        const QRegularExpression re(QStringLiteral("\\[ext_resource[^\\]]*path=\"([^\"]+)\""));
        for (auto it = re.globalMatch(t); it.hasNext();) add(it.next().captured(1), a.parent_path());
    }
    return rep;
}

// ---------------------------------------------------------------- releases
ReleaseRecord recordRelease(const std::string& name, const std::wstring& ws, const std::map<std::wstring, std::wstring>& origins,
                            const EngineProgressSink* progress) {
    ReleaseRecord r;
    r.name = name;
    r.created = nowIso();
    r.app_version = PIXELTRUNK_VERSION;
    std::vector<fs::path> files;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(ws, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        std::error_code e2;
        if (it->is_directory(e2)) {
            if (it->path().filename() == L".pixeltrunk") it.disable_recursion_pending();
            continue;
        }
        if (it->is_regular_file(e2)) files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    if (progress && progress->onStartRunning) progress->onStartRunning(static_cast<std::int64_t>(files.size()), 0);
    for (const auto& f : files) {
        if (progress && progress->isCancelled && progress->isCancelled()) break;
        ReleaseEntry e;
        std::wstring rel = fs::relative(f, ws, ec).wstring();
        std::replace(rel.begin(), rel.end(), platform::kSep, L'/');
        e.relative_path = platform::wideToUtf8(rel);
        e.size = fs::file_size(f, ec);
        e.sha256 = shaOf(f.wstring());
        if (auto o = origins.find(platform::caseFold(platform::normalizeSeparators(f.wstring()))); o != origins.end()) e.origin = platform::wideToUtf8(o->second);
        r.entries.push_back(std::move(e));
        if (progress && progress->onAdvance) progress->onAdvance(1, 0, 0, 0, "");
    }
    return r;
}

std::string releaseToJson(const ReleaseRecord& r) {
    QJsonObject o;
    o.insert(QStringLiteral("format"), QStringLiteral("pixeltrunk-release"));
    o.insert(QStringLiteral("name"), QString::fromStdString(r.name));
    o.insert(QStringLiteral("created"), QString::fromStdString(r.created));
    o.insert(QStringLiteral("app_version"), QString::fromStdString(r.app_version));
    QJsonObject settings;
    for (const auto& [k, v] : r.settings) settings.insert(QString::fromStdString(k), QString::fromStdString(v));
    o.insert(QStringLiteral("settings"), settings);
    QJsonArray arr;
    for (const auto& e : r.entries) {
        QJsonObject x;
        x.insert(QStringLiteral("path"), QString::fromStdString(e.relative_path));
        x.insert(QStringLiteral("size"), static_cast<qint64>(e.size));
        x.insert(QStringLiteral("sha256"), QString::fromStdString(e.sha256));
        if (!e.origin.empty()) x.insert(QStringLiteral("origin"), QString::fromStdString(e.origin));
        arr.append(x);
    }
    o.insert(QStringLiteral("files"), arr);
    return QJsonDocument(o).toJson(QJsonDocument::Indented).toStdString();
}

std::optional<ReleaseRecord> releaseFromJson(const std::string& json) {
    const QJsonObject o = QJsonDocument::fromJson(QByteArray::fromStdString(json)).object();
    if (o.value(QStringLiteral("format")).toString() != QStringLiteral("pixeltrunk-release")) return std::nullopt;
    ReleaseRecord r;
    r.name = o.value(QStringLiteral("name")).toString().toStdString();
    r.created = o.value(QStringLiteral("created")).toString().toStdString();
    r.app_version = o.value(QStringLiteral("app_version")).toString().toStdString();
    const QJsonObject st = o.value(QStringLiteral("settings")).toObject();
    for (auto it = st.begin(); it != st.end(); ++it) r.settings[it.key().toStdString()] = it.value().toString().toStdString();
    for (const QJsonValue& v : o.value(QStringLiteral("files")).toArray()) {
        const QJsonObject x = v.toObject();
        r.entries.push_back({x.value(QStringLiteral("path")).toString().toStdString(), static_cast<std::uint64_t>(x.value(QStringLiteral("size")).toInteger()),
                             x.value(QStringLiteral("sha256")).toString().toStdString(), x.value(QStringLiteral("origin")).toString().toStdString()});
    }
    return r;
}

ReleaseCheck verifyRelease(const ReleaseRecord& r, const std::wstring& ws, const EngineProgressSink* progress) {
    ReleaseCheck c;
    std::set<std::string> listed;
    if (progress && progress->onStartRunning) progress->onStartRunning(static_cast<std::int64_t>(r.entries.size()), 0);
    for (const auto& e : r.entries) {
        listed.insert(e.relative_path);
        const fs::path p = fs::path(ws) / QString::fromStdString(e.relative_path).toStdWString();
        std::error_code ec;
        if (!fs::is_regular_file(p, ec)) {
            c.missing.push_back(e.relative_path);
        } else if (fs::file_size(p, ec) != e.size || shaOf(p.wstring()) != e.sha256) {
            c.changed.push_back(e.relative_path);
        } else {
            ++c.matching;
        }
        if (progress && progress->onAdvance) progress->onAdvance(1, 0, 0, 0, "");
    }
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(ws, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        std::error_code e2;
        if (it->is_directory(e2)) {
            if (it->path().filename() == L".pixeltrunk") it.disable_recursion_pending();
            continue;
        }
        std::wstring rel = fs::relative(it->path(), ws, e2).wstring();
        std::replace(rel.begin(), rel.end(), platform::kSep, L'/');
        if (!listed.contains(platform::wideToUtf8(rel))) c.extra.push_back(platform::wideToUtf8(rel));
    }
    return c;
}

// ---------------------------------------------------------------- pack update review
std::vector<PackUpdateItem> reviewPackUpdate(const std::wstring& old_root, const std::wstring& new_root,
                                             const std::map<std::wstring, std::wstring>& ws_by_source) {
    std::vector<PackUpdateItem> out;
    auto collect = [](const std::wstring& root) {
        std::map<std::string, fs::path> m;
        std::error_code ec;
        for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec);
             !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            std::error_code e2;
            if (!it->is_regular_file(e2)) continue;
            std::wstring rel = fs::relative(it->path(), root, e2).wstring();
            std::replace(rel.begin(), rel.end(), platform::kSep, L'/');
            m[platform::caseFoldUtf8(platform::wideToUtf8(rel))] = it->path();
        }
        return m;
    };
    const auto olds = collect(old_root), news = collect(new_root);
    for (const auto& [key, op] : olds) {
        PackUpdateItem item;
        std::wstring rel = fs::relative(op, old_root).wstring();
        std::replace(rel.begin(), rel.end(), platform::kSep, L'/');
        item.relative = platform::wideToUtf8(rel);
        item.old_file = op.wstring();
        if (auto w = ws_by_source.find(platform::caseFold(platform::normalizeSeparators(op.wstring()))); w != ws_by_source.end()) item.workspace_copy = w->second;
        const auto np = news.find(key);
        if (np == news.end()) {
            item.kind = PackUpdateKind::RemovedInNew;
            out.push_back(item);
            continue;
        }
        item.new_file = np->second.wstring();
        const std::string old_sha = shaOf(item.old_file);
        if (old_sha == shaOf(item.new_file)) {
            item.kind = PackUpdateKind::Unchanged;
        } else if (item.workspace_copy.empty()) {
            item.kind = PackUpdateKind::SafeUpdate;  // nothing in the Workspace depends on it
        } else {
            std::error_code ec;
            const bool ws_untouched = fs::exists(item.workspace_copy, ec) && shaOf(item.workspace_copy) == old_sha;
            item.kind = ws_untouched ? PackUpdateKind::SafeUpdate : PackUpdateKind::Conflict;
        }
        out.push_back(item);
    }
    for (const auto& [key, np] : news) {
        if (olds.contains(key)) continue;
        PackUpdateItem item;
        item.kind = PackUpdateKind::NewInPack;
        std::wstring rel = fs::relative(np, new_root).wstring();
        std::replace(rel.begin(), rel.end(), platform::kSep, L'/');
        item.relative = platform::wideToUtf8(rel);
        item.new_file = np.wstring();
        out.push_back(item);
    }
    return out;
}

// ---------------------------------------------------------------- review packages
bool exportReviewPackage(const std::vector<std::pair<std::wstring, QImage>>& assets, const std::string& title, const std::wstring& out_file,
                         std::string* err) {
    mz_zip_archive zw{};
    if (!mz_zip_writer_init_heap(&zw, 0, 0)) {
        if (err) *err = "Could not start the package.";
        return false;
    }
    QJsonArray items;
    int i = 0;
    for (const auto& [path, img] : assets) {
        QByteArray png;
        QBuffer b(&png);
        b.open(QIODevice::WriteOnly);
        QImage shown = img;
        if (shown.width() > 1024 || shown.height() > 1024) shown = shown.scaled(1024, 1024, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        shown.save(&b, "PNG");
        const std::string file = "previews/" + std::to_string(i++) + ".png";
        mz_zip_writer_add_mem(&zw, file.c_str(), png.constData(), static_cast<size_t>(png.size()), MZ_DEFAULT_COMPRESSION);
        QJsonObject o;
        o.insert(QStringLiteral("id"), QString::fromStdString(shaOf(path)));
        o.insert(QStringLiteral("name"), QString::fromStdWString(fs::path(path).filename().wstring()));
        o.insert(QStringLiteral("preview"), QString::fromStdString(file));
        items.append(o);
    }
    QJsonObject root;
    root.insert(QStringLiteral("format"), QStringLiteral("pixeltrunk-review"));
    root.insert(QStringLiteral("title"), QString::fromStdString(title));
    root.insert(QStringLiteral("items"), items);
    const QByteArray json = QJsonDocument(root).toJson();
    mz_zip_writer_add_mem(&zw, "review.json", json.constData(), static_cast<size_t>(json.size()), MZ_DEFAULT_COMPRESSION);
    void* mem = nullptr;
    size_t size = 0;
    const bool ok = mz_zip_writer_finalize_heap_archive(&zw, &mem, &size);
    std::string werr;
    const bool written = ok && platform::atomicWriteFile(out_file, std::string_view(static_cast<const char*>(mem), size), &werr);
    mz_zip_writer_end(&zw);
    if (!written && err) *err = werr.empty() ? "Could not write the package." : werr;
    return written;
}

std::optional<ReviewPackage> openReviewPackage(const std::wstring& file, std::string* err) {
    ZipPack z;
    if (!z.open(file, err)) return std::nullopt;
    auto json = z.read("review.json", 16 * 1024 * 1024, err);
    if (!json) return std::nullopt;
    const QJsonObject root = QJsonDocument::fromJson(*json).object();
    if (root.value(QStringLiteral("format")).toString() != QStringLiteral("pixeltrunk-review")) {
        if (err) *err = "Not a PixelTrunk review package.";
        return std::nullopt;
    }
    ReviewPackage p;
    p.title = root.value(QStringLiteral("title")).toString().toStdString();
    for (const QJsonValue& v : root.value(QStringLiteral("items")).toArray()) {
        const QJsonObject o = v.toObject();
        ReviewItem it;
        it.id = o.value(QStringLiteral("id")).toString().toStdString();
        it.name = o.value(QStringLiteral("name")).toString().toStdString();
        p.items.push_back(it);
        auto png = z.read(o.value(QStringLiteral("preview")).toString().toStdString(), 32 * 1024 * 1024);
        p.previews.push_back(png ? QImage::fromData(*png) : QImage());
    }
    return p;
}

std::string reviewFeedbackJson(const ReviewPackage& p, const std::string& reviewer) {
    QJsonObject root;
    root.insert(QStringLiteral("format"), QStringLiteral("pixeltrunk-review-feedback"));
    root.insert(QStringLiteral("title"), QString::fromStdString(p.title));
    root.insert(QStringLiteral("reviewer"), QString::fromStdString(reviewer));
    root.insert(QStringLiteral("created"), QString::fromStdString(nowIso()));
    QJsonArray arr;
    for (const auto& it : p.items) {
        if (!it.favourite && it.comment.empty()) continue;
        QJsonObject o;
        o.insert(QStringLiteral("id"), QString::fromStdString(it.id));
        o.insert(QStringLiteral("name"), QString::fromStdString(it.name));
        o.insert(QStringLiteral("favourite"), it.favourite);
        o.insert(QStringLiteral("comment"), QString::fromStdString(it.comment));
        arr.append(o);
    }
    root.insert(QStringLiteral("items"), arr);
    return QJsonDocument(root).toJson().toStdString();
}

std::optional<std::vector<ReviewItem>> parseReviewFeedback(const std::string& json, std::string* reviewer_out) {
    const QJsonObject root = QJsonDocument::fromJson(QByteArray::fromStdString(json)).object();
    if (root.value(QStringLiteral("format")).toString() != QStringLiteral("pixeltrunk-review-feedback")) return std::nullopt;
    if (reviewer_out) *reviewer_out = root.value(QStringLiteral("reviewer")).toString().toStdString();
    std::vector<ReviewItem> out;
    for (const QJsonValue& v : root.value(QStringLiteral("items")).toArray()) {
        const QJsonObject o = v.toObject();
        ReviewItem it;
        it.id = o.value(QStringLiteral("id")).toString().toStdString();
        it.name = o.value(QStringLiteral("name")).toString().toStdString();
        it.favourite = o.value(QStringLiteral("favourite")).toBool();
        it.comment = o.value(QStringLiteral("comment")).toString().toStdString();
        out.push_back(it);
    }
    return out;
}

}  // namespace iao
