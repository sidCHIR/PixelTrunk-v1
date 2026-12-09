#include "core/blend_loader.hpp"

#include "platform/windows_platform.hpp"

#include <QFile>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "miniz.h"
#define ZSTD_STATIC_LINKING_ONLY
#include "zstd.h"

namespace iao {

namespace {

constexpr qint64 kMaxFileBytes = 2LL * 1024 * 1024 * 1024;  // refuse anything bigger than 2 GB (compressed or not)
constexpr std::size_t kMaxDecompressed = 3ULL * 1024 * 1024 * 1024;

std::uint32_t fourcc(const char* s) {
    return static_cast<std::uint32_t>(static_cast<unsigned char>(s[0])) | (static_cast<std::uint32_t>(static_cast<unsigned char>(s[1])) << 8) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(s[2])) << 16) | (static_cast<std::uint32_t>(static_cast<unsigned char>(s[3])) << 24);
}

bool zstdDecompress(const QByteArray& in, QByteArray& out, std::string* err) {
    ZSTD_DStream* ds = ZSTD_createDStream();
    if (!ds) return false;
    ZSTD_initDStream(ds);
    ZSTD_inBuffer ib{in.constData(), static_cast<size_t>(in.size()), 0};
    std::vector<char> buf(ZSTD_DStreamOutSize());
    out.clear();
    while (ib.pos < ib.size) {
        ZSTD_outBuffer ob{buf.data(), buf.size(), 0};
        const size_t r = ZSTD_decompressStream(ds, &ob, &ib);
        if (ZSTD_isError(r)) {
            if (err) *err = std::string("The compressed .blend is damaged (") + ZSTD_getErrorName(r) + ").";
            ZSTD_freeDStream(ds);
            return false;
        }
        out.append(buf.data(), static_cast<qsizetype>(ob.pos));
        if (static_cast<std::size_t>(out.size()) > kMaxDecompressed) {
            if (err) *err = "The .blend is too large to preview.";
            ZSTD_freeDStream(ds);
            return false;
        }
        if (r == 0 && ob.pos == 0 && ib.pos == ib.size) break;
    }
    ZSTD_freeDStream(ds);
    return true;
}

bool gzipDecompress(const QByteArray& in, QByteArray& out, std::string* err) {
    const auto* p = reinterpret_cast<const unsigned char*>(in.constData());
    const std::size_t n = static_cast<std::size_t>(in.size());
    if (n < 18 || p[2] != 8) return false;
    const unsigned flg = p[3];
    std::size_t pos = 10;
    if (flg & 4) {  // FEXTRA
        if (pos + 2 > n) return false;
        pos += 2 + (p[pos] | (p[pos + 1] << 8));
    }
    if (flg & 8)
        while (pos < n && p[pos++] != 0) {}  // FNAME
    if (flg & 16)
        while (pos < n && p[pos++] != 0) {}  // FCOMMENT
    if (flg & 2) pos += 2;                     // FHCRC
    if (pos >= n) return false;
    size_t out_len = 0;
    void* mem = tinfl_decompress_mem_to_heap(p + pos, n - pos, &out_len, 0);
    if (!mem) {
        if (err) *err = "The compressed .blend is damaged.";
        return false;
    }
    out = QByteArray(static_cast<const char*>(mem), static_cast<qsizetype>(out_len));
    mz_free(mem);
    return true;
}

// ------------------------------------------------------------------ SDNA
struct Field {
    std::string name;  // without '*', '[..]'
    int type = 0;
    bool pointer = false;
    int array = 1;
    int offset = 0;
    int size = 0;      // element size (pointer size for pointers)
};
struct StructDef {
    int type = 0;
    int size = 0;
    std::vector<Field> fields;
    const Field* find(std::string_view n) const {
        for (const auto& f : fields)
            if (f.name == n) return &f;
        return nullptr;
    }
};

struct Block {
    std::uint32_t code = 0;
    int sdna = 0;
    std::uint64_t old = 0;
    std::size_t len = 0;
    std::size_t nr = 0;
    std::size_t data = 0;  // offset in the file buffer
    int scope = -1;        // index of the ID block this DATA belongs to
};

class BlendFile {
public:
    static constexpr std::uint32_t kData = 0x41544144u;  // "DATA"
    bool open(QByteArray bytes, std::string* err) {
        buf_ = std::move(bytes);
        const char* d = buf_.constData();
        const std::size_t n = static_cast<std::size_t>(buf_.size());
        if (n < 12 || std::memcmp(d, "BLENDER", 7) != 0) return fail(err, "Not a Blender file.");
        std::size_t pos = 0;
        if (d[7] == '1' || d[7] == '2') {  // Blender 5 large-file header: "BLENDER17-01v0500"
            if (n < 17 || d[9] != '-' || d[12] != 'v') return fail(err, "Unsupported .blend header.");
            if (d[8] < '0' || d[8] > '9') return fail(err, "Unsupported .blend header.");
            const int hlen = (d[7] - '0') * 10 + (d[8] - '0');
            if (hlen < 17 || static_cast<std::size_t>(hlen) > n) return fail(err, "Unsupported .blend header.");
            large_ = true;
            ptr_ = 8;
            version_ = std::string(d + 13, 4);
            pos = static_cast<std::size_t>(hlen);
        } else {
            if (d[7] != '_' && d[7] != '-') return fail(err, "Unsupported .blend header.");
            if (d[8] != 'v') return fail(err, "Big-endian .blend files (very old PowerPC Macs) aren't supported.");
            ptr_ = d[7] == '-' ? 8 : 4;
            version_ = std::string(d + 9, 3);
            pos = 12;
        }
        int scope = -1;
        while (pos < n) {
            Block b;
            std::size_t hl = 0;
            if (large_) {
                if (pos + 32 > n) break;
                b.code = rd<std::uint32_t>(pos);
                b.sdna = rd<std::int32_t>(pos + 4);
                b.old = rd<std::uint64_t>(pos + 8);
                const auto len = rd<std::int64_t>(pos + 16);
                const auto nr = rd<std::int64_t>(pos + 24);
                if (len < 0 || nr < 0) return fail(err, "Damaged block in the .blend.");
                b.len = static_cast<std::size_t>(len);
                b.nr = static_cast<std::size_t>(nr);
                hl = 32;
            } else if (ptr_ == 8) {
                if (pos + 24 > n) break;
                b.code = rd<std::uint32_t>(pos);
                const auto len = rd<std::int32_t>(pos + 4);
                b.old = rd<std::uint64_t>(pos + 8);
                b.sdna = rd<std::int32_t>(pos + 16);
                const auto nr = rd<std::int32_t>(pos + 20);
                if (len < 0 || nr < 0) return fail(err, "Damaged block in the .blend.");
                b.len = static_cast<std::size_t>(len);
                b.nr = static_cast<std::size_t>(nr);
                hl = 24;
            } else {
                if (pos + 20 > n) break;
                b.code = rd<std::uint32_t>(pos);
                const auto len = rd<std::int32_t>(pos + 4);
                b.old = rd<std::uint32_t>(pos + 8);
                b.sdna = rd<std::int32_t>(pos + 12);
                const auto nr = rd<std::int32_t>(pos + 16);
                if (len < 0 || nr < 0) return fail(err, "Damaged block in the .blend.");
                b.len = static_cast<std::size_t>(len);
                b.nr = static_cast<std::size_t>(nr);
                hl = 20;
            }
            b.data = pos + hl;
            if (b.data + b.len > n) return fail(err, "The .blend file is cut short.");
            if (b.code == fourcc("ENDB")) break;
            const bool is_data = b.code == fourcc("DATA");
            const bool special = b.code == fourcc("DNA1") || b.code == fourcc("REND") || b.code == fourcc("TEST") ||
                                 b.code == fourcc("GLOB") || b.code == fourcc("USER");
            if (!is_data && !special) scope = static_cast<int>(blocks_.size());
            b.scope = is_data ? scope : static_cast<int>(blocks_.size());
            blocks_.push_back(b);
            pos = b.data + b.len;
        }
        for (std::size_t i = 0; i < blocks_.size(); ++i) {
            if (blocks_[i].old != 0) by_old_[blocks_[i].old].push_back(i);
            if (blocks_[i].code == fourcc("DNA1")) dna_ = static_cast<int>(i);
        }
        if (dna_ < 0) return fail(err, "The .blend has no SDNA (schema) block.");
        return parseDna(err);
    }

    std::string version() const {
        // The digits come straight from the file header: a damaged file must not reach std::stoi (it throws).
        if (version_.empty() || !std::all_of(version_.begin(), version_.end(), [](char c) { return c >= '0' && c <= '9'; })) return {};
        auto num = [](const std::string& s) { return std::to_string(std::atoi(s.c_str())); };
        if (version_.size() == 4) return num(version_.substr(0, 2)) + "." + num(version_.substr(2));
        if (version_.size() == 3) return version_.substr(0, 1) + "." + num(version_.substr(1));
        return version_;
    }
    int ptrSize() const { return ptr_; }
    const std::vector<Block>& blocks() const { return blocks_; }
    const StructDef* structOf(const Block& b) const {
        return b.sdna >= 0 && static_cast<std::size_t>(b.sdna) < structs_.size() ? &structs_[static_cast<std::size_t>(b.sdna)] : nullptr;
    }
    const StructDef* structNamed(std::string_view n) const {
        for (const auto& s : structs_)
            if (types_[static_cast<std::size_t>(s.type)] == n) return &s;
        return nullptr;
    }
    std::string_view typeName(int t) const { return types_[static_cast<std::size_t>(t)]; }

    // Resolves a stored pointer: blocks inside the same ID first (Blender 5 reuses addresses between IDs).
    const Block* resolve(std::uint64_t p, int scope) const {
        if (p == 0) return nullptr;
        const auto it = by_old_.find(p);
        if (it == by_old_.end()) return nullptr;
        for (std::size_t i : it->second) {
            if (scope == -2 ? blocks_[i].code != kData : blocks_[i].scope == scope) return &blocks_[i];  // -2: an ID
        }
        return &blocks_[it->second.front()];
    }

    // Typed reads relative to a block (bounds-checked; out of range gives 0).
    template <typename T>
    T at(const Block& b, std::size_t off) const {
        if (off + sizeof(T) > b.len) return T{};
        return rd<T>(b.data + off);
    }
    std::uint64_t ptrAt(const Block& b, std::size_t off) const {
        return ptr_ == 8 ? at<std::uint64_t>(b, off) : at<std::uint32_t>(b, off);
    }
    std::string cstr(const Block& b, std::size_t off, std::size_t max) const {
        std::string s;
        for (std::size_t i = 0; i < max && off + i < b.len; ++i) {
            const char c = buf_.constData()[b.data + off + i];
            if (c == 0) break;
            s.push_back(c);
        }
        return s;
    }
    const char* raw(const Block& b) const { return buf_.constData() + b.data; }

private:
    template <typename T>
    T rd(std::size_t off) const {
        T v{};
        if (off + sizeof(T) <= static_cast<std::size_t>(buf_.size())) std::memcpy(&v, buf_.constData() + off, sizeof(T));
        return v;
    }
    static bool fail(std::string* err, const char* m) {
        if (err) *err = m;
        return false;
    }

    bool parseDna(std::string* err) {
        const Block& b = blocks_[static_cast<std::size_t>(dna_)];
        const char* d = raw(b);
        const std::size_t n = b.len;
        std::size_t p = 0;
        auto need = [&](std::size_t k) { return p + k <= n; };
        auto tag = [&](const char* t) {
            if (!need(4) || std::memcmp(d + p, t, 4) != 0) return false;
            p += 4;
            return true;
        };
        auto i32 = [&]() {
            std::int32_t v = 0;
            if (need(4)) std::memcpy(&v, d + p, 4);
            p += 4;
            return v;
        };
        auto align = [&]() { p = (p + 3) & ~std::size_t(3); };
        auto strings = [&](std::vector<std::string>& outv, int count) {
            for (int i = 0; i < count; ++i) {
                const void* z = need(1) ? std::memchr(d + p, 0, n - p) : nullptr;
                if (!z) return false;
                const std::size_t e = static_cast<const char*>(z) - d;
                outv.emplace_back(d + p, e - p);
                p = e + 1;
            }
            return true;
        };
        if (!tag("SDNA") || !tag("NAME")) return fail(err, "Damaged SDNA in the .blend.");
        std::vector<std::string> names;
        int count = i32();
        if (count < 0 || count > 200000 || !strings(names, count)) return fail(err, "Damaged SDNA names.");
        align();
        if (!tag("TYPE")) return fail(err, "Damaged SDNA types.");
        count = i32();
        if (count < 0 || count > 100000 || !strings(types_, count)) return fail(err, "Damaged SDNA types.");
        align();
        if (!tag("TLEN") || !need(2 * types_.size())) return fail(err, "Damaged SDNA lengths.");
        std::vector<int> tlen(types_.size());
        for (std::size_t i = 0; i < types_.size(); ++i) {
            std::int16_t v = 0;
            std::memcpy(&v, d + p + 2 * i, 2);
            tlen[i] = static_cast<std::uint16_t>(v);
        }
        p += 2 * types_.size();
        align();
        if (!tag("STRC")) return fail(err, "Damaged SDNA structs.");
        count = i32();
        if (count < 0 || count > 100000) return fail(err, "Damaged SDNA structs.");
        for (int s = 0; s < count; ++s) {
            if (!need(4)) return fail(err, "Damaged SDNA structs.");
            std::int16_t t = 0, nf = 0;
            std::memcpy(&t, d + p, 2);
            std::memcpy(&nf, d + p + 2, 2);
            p += 4;
            if (t < 0 || static_cast<std::size_t>(t) >= types_.size() || nf < 0 || !need(4 * static_cast<std::size_t>(nf)))
                return fail(err, "Damaged SDNA structs.");
            StructDef sd;
            sd.type = t;
            sd.size = tlen[static_cast<std::size_t>(t)];
            int off = 0;
            for (int k = 0; k < nf; ++k) {
                std::int16_t ft = 0, fn = 0;
                std::memcpy(&ft, d + p, 2);
                std::memcpy(&fn, d + p + 2, 2);
                p += 4;
                if (ft < 0 || static_cast<std::size_t>(ft) >= types_.size() || fn < 0 || static_cast<std::size_t>(fn) >= names.size())
                    return fail(err, "Damaged SDNA fields.");
                const std::string& raw_name = names[static_cast<std::size_t>(fn)];
                Field f;
                f.type = ft;
                f.pointer = raw_name.find('*') != std::string::npos;
                for (std::size_t q = raw_name.find('['); q != std::string::npos; q = raw_name.find('[', q + 1))
                    f.array *= std::max(1, std::atoi(raw_name.c_str() + q + 1));
                for (char c : raw_name) {
                    if (c == '[') break;
                    if (c != '*' && c != '(' && c != ')') f.name.push_back(c);
                }
                f.size = f.pointer ? ptr_ : tlen[static_cast<std::size_t>(ft)];
                f.offset = off;
                off += f.size * f.array;
                sd.fields.push_back(std::move(f));
            }
            structs_.push_back(std::move(sd));
        }
        return true;
    }

    QByteArray buf_;
    bool large_ = false;
    int ptr_ = 8;
    std::string version_;
    std::vector<Block> blocks_;
    std::unordered_map<std::uint64_t, std::vector<std::size_t>> by_old_;
    int dna_ = -1;
    std::vector<std::string> types_;
    std::vector<StructDef> structs_;
};

// ------------------------------------------------------------------ mesh extraction
struct MeshData {
    std::vector<float> pos;                  // xyz per vertex, Blender space (Z up)
    std::vector<std::uint32_t> tri;          // indices into pos
    std::vector<int> tri_material;           // material slot per triangle
    std::vector<std::uint32_t> slot_rgb;     // material colour per slot
};

struct Attr {
    const Block* block = nullptr;  // the array
    std::size_t count = 0;         // elements
};

class MeshReader {
public:
    explicit MeshReader(const BlendFile& f) : f_(f) {}

    std::optional<MeshData> read(const Block& me) {
        const StructDef* sd = f_.structOf(me);
        if (!sd) return std::nullopt;
        me_ = &me;
        sd_ = sd;
        const int totvert = intField("totvert");
        const int totpoly = sd->find("totpoly") ? intField("totpoly") : intField("faces_num");
        const int totloop = sd->find("totloop") ? intField("totloop") : intField("corners_num");
        const int totface = intField("totface");
        if (totvert <= 0 || totvert > 50'000'000) return std::nullopt;
        MeshData m;
        if (!readPositions(totvert, m.pos)) return std::nullopt;

        // Corners and faces: named attributes (3.6+), or the classic MPoly / MLoop arrays (2.63 to 3.5).
        std::vector<std::int32_t> corner_vert;
        std::vector<std::int32_t> face_start, face_size, face_mat;
        if (totloop > 0 && totloop < 200'000'000) {
            if (Attr a = attribute(".corner_vert", "ldata"); a.block && a.count >= static_cast<std::size_t>(totloop)) {
                corner_vert.resize(static_cast<std::size_t>(totloop));
                std::memcpy(corner_vert.data(), f_.raw(*a.block), corner_vert.size() * 4);
            } else if (const Block* ml = pointee("mloop")) {
                const StructDef* ls = f_.structNamed("MLoop");
                const Field* v = ls ? ls->find("v") : nullptr;
                if (v) {
                    corner_vert.resize(static_cast<std::size_t>(totloop));
                    for (int i = 0; i < totloop; ++i) corner_vert[static_cast<std::size_t>(i)] = f_.at<std::int32_t>(*ml, static_cast<std::size_t>(i) * ls->size + v->offset);
                }
            }
        }
        if (!corner_vert.empty() && totpoly > 0) {
            if (const Block* po = pointee("poly_offset_indices"); po && po->len >= static_cast<std::size_t>(totpoly + 1) * 4) {
                for (int i = 0; i < totpoly; ++i) {
                    const int a = f_.at<std::int32_t>(*po, static_cast<std::size_t>(i) * 4);
                    const int b = f_.at<std::int32_t>(*po, static_cast<std::size_t>(i + 1) * 4);
                    face_start.push_back(a);
                    // 64-bit so damaged offsets cannot overflow; out-of-range faces are skipped below.
                    const std::int64_t k = static_cast<std::int64_t>(b) - a;
                    face_size.push_back(k < 0 || k > (1 << 30) ? 0 : static_cast<int>(k));
                }
            } else if (const Block* mp = pointee("mpoly")) {
                const StructDef* ps = f_.structNamed("MPoly");
                const Field* ls = ps ? ps->find("loopstart") : nullptr;
                const Field* tl = ps ? ps->find("totloop") : nullptr;
                const Field* mn = ps ? ps->find("mat_nr") : nullptr;
                if (ls && tl) {
                    for (int i = 0; i < totpoly; ++i) {
                        const std::size_t base = static_cast<std::size_t>(i) * ps->size;
                        face_start.push_back(f_.at<std::int32_t>(*mp, base + ls->offset));
                        face_size.push_back(f_.at<std::int32_t>(*mp, base + tl->offset));
                        if (mn) face_mat.push_back(f_.at<std::int16_t>(*mp, base + mn->offset));
                    }
                }
            }
            if (Attr a = attribute("material_index", "pdata"); a.block && a.count >= face_start.size()) {
                face_mat.resize(face_start.size());
                std::memcpy(face_mat.data(), f_.raw(*a.block), face_mat.size() * 4);
            }
            for (std::size_t fi = 0; fi < face_start.size(); ++fi) {
                const int s = face_start[fi], k = face_size[fi];
                if (s < 0 || k < 3 || static_cast<std::size_t>(s) + static_cast<std::size_t>(k) > corner_vert.size()) continue;
                for (int t = 1; t + 1 < k; ++t) {  // fan
                    const std::int32_t a = corner_vert[static_cast<std::size_t>(s)], b = corner_vert[static_cast<std::size_t>(s + t)],
                                       c = corner_vert[static_cast<std::size_t>(s + t + 1)];
                    if (a < 0 || b < 0 || c < 0 || a >= totvert || b >= totvert || c >= totvert) continue;
                    m.tri.insert(m.tri.end(), {static_cast<std::uint32_t>(a), static_cast<std::uint32_t>(b), static_cast<std::uint32_t>(c)});
                    m.tri_material.push_back(fi < face_mat.size() ? face_mat[fi] : 0);
                }
            }
        }
        // Blender before 2.63 (and some exporters) kept tessellated MFace quads/triangles only.
        if (m.tri.empty() && totface > 0) {
            if (const Block* mf = pointee("mface")) {
                const StructDef* fs = f_.structNamed("MFace");
                const Field* v1 = fs ? fs->find("v1") : nullptr;
                const Field* v4 = fs ? fs->find("v4") : nullptr;
                const Field* mn = fs ? fs->find("mat_nr") : nullptr;
                if (v1 && v4) {
                    for (int i = 0; i < totface; ++i) {
                        const std::size_t base = static_cast<std::size_t>(i) * fs->size;
                        std::uint32_t v[4];
                        for (int k = 0; k < 4; ++k) v[k] = f_.at<std::uint32_t>(*mf, base + v1->offset + 4 * k);
                        const int mat = mn ? f_.at<std::int16_t>(*mf, base + mn->offset) : 0;
                        if (v[0] >= static_cast<std::uint32_t>(totvert) || v[1] >= static_cast<std::uint32_t>(totvert) ||
                            v[2] >= static_cast<std::uint32_t>(totvert))
                            continue;
                        m.tri.insert(m.tri.end(), {v[0], v[1], v[2]});
                        m.tri_material.push_back(mat);
                        if (v[3] != 0 && v[3] < static_cast<std::uint32_t>(totvert)) {
                            m.tri.insert(m.tri.end(), {v[0], v[2], v[3]});
                            m.tri_material.push_back(mat);
                        }
                    }
                }
            }
        }
        if (m.tri.empty()) return std::nullopt;
        readMaterials(m.slot_rgb);
        return m;
    }

private:
    int intField(const char* n) const {
        const Field* f = sd_->find(n);
        return f ? f_.at<std::int32_t>(*me_, static_cast<std::size_t>(f->offset)) : 0;
    }
    const Block* pointee(const char* n) const {
        const Field* f = sd_->find(n);
        if (!f || !f->pointer) return nullptr;
        return f_.resolve(f_.ptrAt(*me_, static_cast<std::size_t>(f->offset)), me_->scope);
    }

    bool readPositions(int totvert, std::vector<float>& out) {
        const std::size_t need = static_cast<std::size_t>(totvert) * 3;
        if (Attr a = attribute("position", "vdata"); a.block && a.block->len >= need * 4) {
            out.resize(need);
            std::memcpy(out.data(), f_.raw(*a.block), need * 4);
            return true;
        }
        if (const Block* mv = pointee("mvert")) {  // MVert { float co[3]; … }
            const StructDef* vs = f_.structNamed("MVert");
            const Field* co = vs ? vs->find("co") : nullptr;
            if (!co) return false;
            out.resize(need);
            for (int i = 0; i < totvert; ++i)
                for (int k = 0; k < 3; ++k)
                    out[static_cast<std::size_t>(i) * 3 + k] = f_.at<float>(*mv, static_cast<std::size_t>(i) * vs->size + co->offset + 4 * k);
            return true;
        }
        return false;
    }

    // A named attribute, from Blender 5's AttributeStorage or from a CustomData layer list (3.5 – 4.x).
    Attr attribute(const char* name, const char* custom_data_field) const {
        if (const Field* as = sd_->find("attribute_storage")) {
            const StructDef* ass = f_.structNamed("AttributeStorage");
            const StructDef* at = f_.structNamed("Attribute");
            const StructDef* aa = f_.structNamed("AttributeArray");
            const Field* list = ass ? ass->find("dna_attributes") : nullptr;
            const Field* num = ass ? ass->find("dna_attributes_num") : nullptr;
            if (list && num && at && aa) {
                const std::size_t base = static_cast<std::size_t>(as->offset);
                const Block* arr = f_.resolve(f_.ptrAt(*me_, base + list->offset), me_->scope);
                const int n = f_.at<std::int32_t>(*me_, base + num->offset);
                const Field* nm = at->find("name");
                const Field* st = at->find("storage_type");
                const Field* dp = at->find("data");
                const Field* adata = aa->find("data");
                const Field* asize = aa->find("size");
                for (int i = 0; arr && nm && dp && adata && asize && i < n && i < 100000; ++i) {
                    const std::size_t o = static_cast<std::size_t>(i) * at->size;
                    const Block* nb = f_.resolve(f_.ptrAt(*arr, o + nm->offset), me_->scope);
                    if (!nb || f_.cstr(*nb, 0, 256) != name) continue;
                    if (st && f_.at<std::int8_t>(*arr, o + st->offset) != 0) return {};  // single value, not an array
                    const Block* holder = f_.resolve(f_.ptrAt(*arr, o + dp->offset), me_->scope);
                    if (!holder) return {};
                    const Block* data = f_.resolve(f_.ptrAt(*holder, adata->offset), me_->scope);
                    const auto count = f_.at<std::int64_t>(*holder, asize->offset);
                    if (!data || count <= 0) return {};
                    return {data, static_cast<std::size_t>(count)};
                }
            }
        }
        const Field* cd = sd_->find(custom_data_field);
        const StructDef* cds = f_.structNamed("CustomData");
        const StructDef* ls = f_.structNamed("CustomDataLayer");
        if (!cd || !cds || !ls) return {};
        const Field* layers = cds->find("layers");
        const Field* tot = cds->find("totlayer");
        const Field* lname = ls->find("name");
        const Field* ldata = ls->find("data");
        if (!layers || !tot || !lname || !ldata) return {};
        const std::size_t base = static_cast<std::size_t>(cd->offset);
        const Block* lb = f_.resolve(f_.ptrAt(*me_, base + layers->offset), me_->scope);
        const int n = f_.at<std::int32_t>(*me_, base + tot->offset);
        for (int i = 0; lb && i < n && i < 10000; ++i) {
            const std::size_t o = static_cast<std::size_t>(i) * ls->size;
            if (f_.cstr(*lb, o + lname->offset, static_cast<std::size_t>(lname->array)) != name) continue;
            const Block* data = f_.resolve(f_.ptrAt(*lb, o + ldata->offset), me_->scope);
            if (!data) return {};
            return {data, data->nr > 1 ? data->nr : data->len / 4};
        }
        return {};
    }

    void readMaterials(std::vector<std::uint32_t>& out) const {
        const Block* mats = pointee("mat");
        const Field* tc = sd_->find("totcol");
        const int n = !tc ? 0
                          : tc->size == 2 ? f_.at<std::int16_t>(*me_, static_cast<std::size_t>(tc->offset))
                                          : f_.at<std::int32_t>(*me_, static_cast<std::size_t>(tc->offset));
        for (int i = 0; mats && i < n && i < 1024; ++i) {
            const Block* mb = f_.resolve(f_.ptrAt(*mats, static_cast<std::size_t>(i) * static_cast<std::size_t>(f_.ptrSize())), -2);
            out.push_back(mb ? materialColour(*mb) : 0xB4B8C0u);
        }
    }

    std::uint32_t materialColour(const Block& mb) const {
        const StructDef* ms = f_.structOf(mb);
        if (!ms) return 0xB4B8C0u;
        const Field* r = ms->find("r");
        const Field* g = ms->find("g");
        const Field* b = ms->find("b");
        if (!r || !g || !b) return 0xB4B8C0u;
        auto c = [&](const Field* f) {
            float v = f_.at<float>(mb, static_cast<std::size_t>(f->offset));
            if (!std::isfinite(v)) v = 0.7f;
            v = std::clamp(v, 0.0f, 1.0f);
            v = v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;  // linear -> sRGB
            return static_cast<std::uint32_t>(std::lround(v * 255.0f));
        };
        return (c(r) << 16) | (c(g) << 8) | c(b);
    }

    const BlendFile& f_;
    const Block* me_ = nullptr;
    const StructDef* sd_ = nullptr;
};

// ------------------------------------------------------------------ object transforms
using Mat4 = std::array<float, 16>;  // column-major

Mat4 identity() { return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}; }
Mat4 mul(const Mat4& a, const Mat4& b) {
    Mat4 r{};
    for (int c = 0; c < 4; ++c)
        for (int rr = 0; rr < 4; ++rr) {
            float s = 0;
            for (int k = 0; k < 4; ++k) s += a[static_cast<std::size_t>(k * 4 + rr)] * b[static_cast<std::size_t>(c * 4 + k)];
            r[static_cast<std::size_t>(c * 4 + rr)] = s;
        }
    return r;
}

Mat4 eulerMatrix(float x, float y, float z, int order) {
    auto rx = [](float a) { return Mat4{1, 0, 0, 0, 0, std::cos(a), std::sin(a), 0, 0, -std::sin(a), std::cos(a), 0, 0, 0, 0, 1}; };
    auto ry = [](float a) { return Mat4{std::cos(a), 0, -std::sin(a), 0, 0, 1, 0, 0, std::sin(a), 0, std::cos(a), 0, 0, 0, 0, 1}; };
    auto rz = [](float a) { return Mat4{std::cos(a), std::sin(a), 0, 0, -std::sin(a), std::cos(a), 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}; };
    const Mat4 X = rx(x), Y = ry(y), Z = rz(z);
    switch (order) {  // Blender rotation modes: 1 XYZ, 2 XZY, 3 YXZ, 4 YZX, 5 ZXY, 6 ZYX (applied right to left)
        case 2: return mul(Y, mul(Z, X));
        case 3: return mul(Z, mul(X, Y));
        case 4: return mul(X, mul(Z, Y));
        case 5: return mul(Y, mul(X, Z));
        case 6: return mul(X, mul(Y, Z));
        default: return mul(Z, mul(Y, X));
    }
}

Mat4 quatMatrix(float w, float x, float y, float z) {
    const float n = std::sqrt(w * w + x * x + y * y + z * z);
    if (n < 1e-8f) return identity();
    w /= n, x /= n, y /= n, z /= n;
    return {1 - 2 * (y * y + z * z), 2 * (x * y + w * z),     2 * (x * z - w * y),     0,
            2 * (x * y - w * z),     1 - 2 * (x * x + z * z), 2 * (y * z + w * x),     0,
            2 * (x * z + w * y),     2 * (y * z - w * x),     1 - 2 * (x * x + y * y), 0,
            0,                       0,                       0,                       1};
}

class ObjectWalker {
public:
    explicit ObjectWalker(const BlendFile& f) : f_(f) {}

    Mat4 world(const Block& ob, int depth = 0) {
        const auto it = cache_.find(&ob);
        if (it != cache_.end()) return it->second;
        const StructDef* s = f_.structOf(ob);
        Mat4 m = identity();
        if (s && depth < 64) {
            auto vec = [&](const char* n, float def, int count, float* out) {
                const Field* f = s->find(n);
                for (int i = 0; i < count; ++i) out[i] = f ? f_.at<float>(ob, static_cast<std::size_t>(f->offset + 4 * i)) : def;
            };
            float loc[3], rot[3], size[3], quat[4];
            vec("loc", 0, 3, loc);
            vec("rot", 0, 3, rot);
            vec(s->find("size") ? "size" : "scale", 1, 3, size);
            vec("quat", 0, 4, quat);
            const Field* rm = s->find("rotmode");
            const int rotmode = rm ? f_.at<std::int16_t>(ob, static_cast<std::size_t>(rm->offset)) : 1;
            const Mat4 R = rotmode == 0 ? quatMatrix(quat[0], quat[1], quat[2], quat[3]) : eulerMatrix(rot[0], rot[1], rot[2], rotmode);
            Mat4 S = identity();
            S[0] = size[0], S[5] = size[1], S[10] = size[2];
            Mat4 T = identity();
            T[12] = loc[0], T[13] = loc[1], T[14] = loc[2];
            m = mul(T, mul(R, S));
            const Field* par = s->find("parent");
            const Field* pinv = s->find("parentinv");
            if (par && par->pointer) {
                if (const Block* pb = f_.resolve(f_.ptrAt(ob, static_cast<std::size_t>(par->offset)), -2); pb && pb != &ob) {
                    Mat4 inv = identity();
                    if (pinv)
                        for (int i = 0; i < 16; ++i) inv[static_cast<std::size_t>(i)] = f_.at<float>(ob, static_cast<std::size_t>(pinv->offset + 4 * i));
                    m = mul(world(*pb, depth + 1), mul(inv, m));
                }
            }
        }
        cache_[&ob] = m;
        return m;
    }

private:
    const BlendFile& f_;
    std::map<const Block*, Mat4> cache_;
};

}  // namespace

QByteArray gunzipBytes(const QByteArray& gz) {
    QByteArray out;
    return gzipDecompress(gz, out, nullptr) ? out : QByteArray();
}

QByteArray readBlendBytes(const std::wstring& path, std::string* err) {
    QFile f(QString::fromStdWString(platform::toExtendedPath(path)));
    if (!f.open(QIODevice::ReadOnly)) {
        if (err) *err = "Can't open the file.";
        return {};
    }
    if (f.size() > kMaxFileBytes) {
        if (err) *err = "The .blend is too large to preview.";
        return {};
    }
    QByteArray bytes = f.readAll();
    if (bytes.startsWith("\x28\xB5\x2F\xFD")) {
        QByteArray out;
        if (!zstdDecompress(bytes, out, err)) return {};
        bytes = std::move(out);
    } else if (bytes.startsWith("\x1F\x8B")) {
        QByteArray out;
        if (!gzipDecompress(bytes, out, err)) return {};
        bytes = std::move(out);
    }
    if (!bytes.startsWith("BLENDER")) {
        if (err) *err = "Not a Blender file.";
        return {};
    }
    return bytes;
}

QImage blendEmbeddedThumbnail(const std::wstring& path) {
    std::string err;
    BlendFile bf;
    if (!bf.open(readBlendBytes(path, &err), &err)) return {};
    for (const auto& b : bf.blocks()) {
        if (b.code != fourcc("TEST") || b.len < 8) continue;
        const auto w = bf.at<std::int32_t>(b, 0), h = bf.at<std::int32_t>(b, 4);
        if (w <= 0 || h <= 0 || w > 4096 || h > 4096 || b.len < 8 + static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4) return {};
        QImage img(reinterpret_cast<const uchar*>(bf.raw(b) + 8), w, h, w * 4, QImage::Format_RGBA8888);
        return img.mirrored(false, true).convertToFormat(QImage::Format_ARGB32);  // stored bottom row first
    }
    return {};
}

bool loadBlend(const std::wstring& path, ModelInfo* info, ModelGeometry* g, std::string* err) {
    BlendFile bf;
    if (!bf.open(readBlendBytes(path, err), err)) return false;
    MeshReader mr(bf);
    ObjectWalker ow(bf);
    std::map<const Block*, std::optional<MeshData>> meshes;
    auto meshFor = [&](const Block& me) -> const std::optional<MeshData>& {
        auto it = meshes.find(&me);
        if (it == meshes.end()) it = meshes.emplace(&me, mr.read(me)).first;
        return it->second;
    };
    std::uint32_t vertices = 0, triangles = 0, mesh_count = 0, material_count = 0, actions = 0;
    std::vector<std::string> action_names;
    bool any_object = false;
    auto addMesh = [&](const MeshData& m, const Mat4& w) {
        if (!g) return;
        const auto first = static_cast<std::uint32_t>(g->positions.size() / 3);
        for (std::size_t i = 0; i + 2 < m.pos.size(); i += 3) {
            const float x = m.pos[i], y = m.pos[i + 1], z = m.pos[i + 2];
            const float wx = w[0] * x + w[4] * y + w[8] * z + w[12];
            const float wy = w[1] * x + w[5] * y + w[9] * z + w[13];
            const float wz = w[2] * x + w[6] * y + w[10] * z + w[14];
            g->positions.insert(g->positions.end(), {wx, wz, -wy});  // Blender Z-up -> Y-up like glTF
        }
        for (std::size_t t = 0; t < m.tri_material.size(); ++t) {
            g->indices.insert(g->indices.end(), {first + m.tri[t * 3], first + m.tri[t * 3 + 1], first + m.tri[t * 3 + 2]});
            const int slot = m.tri_material[t];
            g->tri_rgb.push_back(slot >= 0 && static_cast<std::size_t>(slot) < m.slot_rgb.size() ? m.slot_rgb[static_cast<std::size_t>(slot)]
                                                                                                  : 0xB4B8C0u);
        }
    };
    for (const auto& b : bf.blocks()) {
        if (b.code == fourcc("MA\0\0")) ++material_count;
        if (b.code == fourcc("AC\0\0")) {
            ++actions;
            if (const StructDef* s = bf.structOf(b)) {
                if (const Field* idf = s->find("id")) {
                    const StructDef* ids = bf.structNamed("ID");
                    const Field* nm = ids ? ids->find("name") : nullptr;
                    if (nm) action_names.push_back(bf.cstr(b, static_cast<std::size_t>(idf->offset + nm->offset + 2), 256));
                }
            }
        }
        if (b.code != fourcc("OB\0\0")) continue;
        const StructDef* s = bf.structOf(b);
        const Field* type = s ? s->find("type") : nullptr;
        const Field* data = s ? s->find("data") : nullptr;
        if (!type || !data || bf.at<std::int16_t>(b, static_cast<std::size_t>(type->offset)) != 1) continue;  // OB_MESH
        const Block* me = bf.resolve(bf.ptrAt(b, static_cast<std::size_t>(data->offset)), -2);
        if (!me || me->code != fourcc("ME\0\0")) continue;
        const auto& m = meshFor(*me);
        if (!m) continue;
        any_object = true;
        addMesh(*m, ow.world(b));
        vertices += static_cast<std::uint32_t>(m->pos.size() / 3);
        triangles += static_cast<std::uint32_t>(m->tri_material.size());
    }
    // Library files without objects: show their meshes as they are.
    if (!any_object) {
        for (const auto& b : bf.blocks()) {
            if (b.code != fourcc("ME\0\0")) continue;
            const auto& m = meshFor(b);
            if (!m) continue;
            addMesh(*m, identity());
            vertices += static_cast<std::uint32_t>(m->pos.size() / 3);
            triangles += static_cast<std::uint32_t>(m->tri_material.size());
        }
    }
    for (const auto& [blk, m] : meshes) mesh_count += m ? 1 : 0;
    if (triangles == 0) {
        if (err) *err = "No mesh this preview can read (curves, metaballs or geometry nodes only?).";
        if (info) info->format = "Blender " + bf.version();
        return false;
    }
    if (info) {
        info->format = "Blender " + bf.version();
        info->vertices = vertices;
        info->triangles = triangles;
        info->meshes = mesh_count;
        info->materials = material_count;
        info->animations = actions;
        info->animation_names = std::move(action_names);
    }
    return true;
}

}  // namespace iao
