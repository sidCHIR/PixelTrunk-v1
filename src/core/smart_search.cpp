#include "core/smart_search.hpp"

#include "core/blend_loader.hpp"
#include "platform/windows_platform.hpp"

#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPainter>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_set>

namespace iao {

namespace {

void normalize(std::vector<float>& v) {
    double n = 0;
    for (float x : v) n += static_cast<double>(x) * x;
    n = std::sqrt(n);
    if (n < 1e-12) return;
    for (float& x : v) x = static_cast<float>(x / n);
}

std::string codepointUtf8(char32_t c) {
    std::string s;
    if (c < 0x80) s.push_back(static_cast<char>(c));
    else if (c < 0x800) {
        s.push_back(static_cast<char>(0xC0 | (c >> 6)));
        s.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    } else {
        s.push_back(static_cast<char>(0xE0 | (c >> 12)));
        s.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
        s.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    }
    return s;
}

// Splits a UTF-8 string into code points (each as its own UTF-8 string).
std::vector<std::string> utf8Chars(const std::string& s) {
    std::vector<std::string> out;
    for (std::size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        const std::size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
        out.push_back(s.substr(i, len));
        i += len;
    }
    return out;
}

}  // namespace

// ------------------------------------------------------------------ tokenizer
const ClipTokenizer* ClipTokenizer::instance(std::string* err) {
    static std::once_flag once;
    static std::unique_ptr<ClipTokenizer> tok;
    static std::string error;
    std::call_once(once, []() {
        QFile f(QStringLiteral(":/clip/bpe_simple_vocab_16e6.txt.gz"));
        auto t = std::make_unique<ClipTokenizer>();
        if (f.open(QIODevice::ReadOnly) && t->loadFromGzip(f.readAll(), &error)) tok = std::move(t);
        else if (error.empty()) error = "The CLIP vocabulary is missing from this build.";
    });
    if (!tok && err) *err = error;
    return tok.get();
}

bool ClipTokenizer::loadFromGzip(const QByteArray& gz, std::string* err) {
    // bytes_to_unicode(): printable bytes map to themselves, the rest to code points 256+.
    std::vector<int> bs;
    for (int b = '!'; b <= '~'; ++b) bs.push_back(b);
    for (int b = 0xA1; b <= 0xAC; ++b) bs.push_back(b);
    for (int b = 0xAE; b <= 0xFF; ++b) bs.push_back(b);
    std::vector<char32_t> cs(bs.begin(), bs.end());
    int n = 0;
    for (int b = 0; b < 256; ++b) {
        if (std::find(bs.begin(), bs.end(), b) == bs.end()) {
            bs.push_back(b);
            cs.push_back(static_cast<char32_t>(256 + n++));
        }
    }
    std::vector<std::string> vocab;
    for (std::size_t i = 0; i < bs.size(); ++i) byte_to_unicode_[bs[i]] = codepointUtf8(cs[i]);
    for (std::size_t i = 0; i < bs.size(); ++i) vocab.push_back(codepointUtf8(cs[i]));
    for (std::size_t i = 0; i < bs.size(); ++i) vocab.push_back(codepointUtf8(cs[i]) + "</w>");

    const QByteArray text = gunzipBytes(gz);
    if (text.isEmpty()) {
        if (err) *err = "The CLIP vocabulary is damaged.";
        return false;
    }
    const QList<QByteArray> lines = text.split('\n');
    const int merges = 49152 - 256 - 2;
    for (int i = 1; i <= merges && i < lines.size(); ++i) {
        const QList<QByteArray> parts = lines[i].split(' ');
        if (parts.size() != 2) continue;
        const std::string a = parts[0].toStdString(), b = parts[1].toStdString();
        ranks_[{a, b}] = i - 1;
        vocab.push_back(a + b);
    }
    vocab.emplace_back("<|startoftext|>");
    vocab.emplace_back("<|endoftext|>");
    for (std::size_t i = 0; i < vocab.size(); ++i) encoder_.emplace(vocab[i], static_cast<std::int32_t>(i));
    if (encoder_.size() != 49408) {
        if (err) *err = "Unexpected CLIP vocabulary size.";
        return false;
    }
    return true;
}

std::string ClipTokenizer::bpe(const std::string& token) const {
    {
        std::lock_guard lk(cache_mutex_);
        if (auto it = cache_.find(token); it != cache_.end()) return it->second;
    }
    std::vector<std::string> word = utf8Chars(token);
    if (word.empty()) return {};
    word.back() += "</w>";
    while (word.size() > 1) {
        int best = std::numeric_limits<int>::max();
        std::size_t at = 0;
        for (std::size_t i = 0; i + 1 < word.size(); ++i) {
            const auto it = ranks_.find({word[i], word[i + 1]});
            if (it != ranks_.end() && it->second < best) best = it->second, at = i;
        }
        if (best == std::numeric_limits<int>::max()) break;
        const std::string first = word[at], second = word[at + 1];
        std::vector<std::string> merged;
        for (std::size_t i = 0; i < word.size();) {
            if (i + 1 < word.size() && word[i] == first && word[i + 1] == second) {
                merged.push_back(first + second);
                i += 2;
            } else {
                merged.push_back(word[i++]);
            }
        }
        word.swap(merged);
    }
    std::string out;
    for (std::size_t i = 0; i < word.size(); ++i) out += (i ? " " : "") + word[i];
    std::lock_guard lk(cache_mutex_);
    if (cache_.size() > 20000) cache_.clear();
    cache_[token] = out;
    return out;
}

std::vector<std::int32_t> ClipTokenizer::encode(const QString& raw) const {
    static const QRegularExpression ws(QStringLiteral("\\s+"));
    static const QRegularExpression pat(QStringLiteral("<\\|startoftext\\|>|<\\|endoftext\\|>|'s|'t|'re|'ve|'m|'ll|'d|[\\p{L}]+|[\\p{N}]|[^\\s\\p{L}\\p{N}]+"),
                                        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    QString text = raw;
    text.replace(QStringLiteral("&amp;"), QStringLiteral("&")).replace(QStringLiteral("&quot;"), QStringLiteral("\"")).replace(QStringLiteral("&#39;"), QStringLiteral("'"));
    text = text.replace(ws, QStringLiteral(" ")).trimmed().toLower();
    std::vector<std::int32_t> ids;
    auto it = pat.globalMatch(text);
    while (it.hasNext()) {
        const QByteArray utf8 = it.next().captured(0).toUtf8();
        std::string mapped;
        for (char c : utf8) mapped += byte_to_unicode_[static_cast<unsigned char>(c)];
        const std::string pieces = bpe(mapped);
        std::size_t start = 0;
        while (start <= pieces.size()) {
            const std::size_t sp = pieces.find(' ', start);
            const std::string piece = pieces.substr(start, sp == std::string::npos ? std::string::npos : sp - start);
            if (const auto e = encoder_.find(piece); e != encoder_.end()) ids.push_back(e->second);
            if (sp == std::string::npos) break;
            start = sp + 1;
        }
    }
    return ids;
}

std::vector<std::int64_t> ClipTokenizer::encodeForModel(const QString& text, int length, std::vector<std::int64_t>* mask) const {
    std::vector<std::int32_t> toks = encode(text);
    if (static_cast<int>(toks.size()) > length - 2) toks.resize(static_cast<std::size_t>(length - 2));
    std::vector<std::int64_t> ids;
    ids.push_back(kStart);
    ids.insert(ids.end(), toks.begin(), toks.end());
    ids.push_back(kEnd);
    if (mask) mask->assign(ids.size(), 1);
    while (static_cast<int>(ids.size()) < length) {
        ids.push_back(kEnd);
        if (mask) mask->push_back(0);
    }
    return ids;
}

// ------------------------------------------------------------------ model files
ClipModelFiles clipModelFiles(const std::wstring& data_dir) {
    const QDir d(QString::fromStdWString(data_dir) + QStringLiteral("/models/clip-vit-b32"));
    return {QDir::toNativeSeparators(d.filePath(QStringLiteral("vision_model_quantized.onnx"))).toStdWString(),
            QDir::toNativeSeparators(d.filePath(QStringLiteral("text_model_quantized.onnx"))).toStdWString()};
}

bool clipModelInstalled(const std::wstring& data_dir) {
    const auto f = clipModelFiles(data_dir);
    return QFileInfo(QString::fromStdWString(f.vision)).size() > 0 && QFileInfo(QString::fromStdWString(f.text)).size() > 0;
}

std::vector<ClipDownload> clipDownloads(const std::wstring& data_dir) {
    const auto f = clipModelFiles(data_dir);
    const QString base = QStringLiteral("https://huggingface.co/Xenova/clip-vit-base-patch32/resolve/main/onnx/");
    return {{base + QStringLiteral("vision_model_quantized.onnx"), f.vision, 88'000'000},
            {base + QStringLiteral("text_model_quantized.onnx"), f.text, 64'000'000}};
}

// ------------------------------------------------------------------ encoder
std::unique_ptr<ClipEncoder> ClipEncoder::open(const ClipModelFiles& files, int threads, std::string* err) {
    std::string e;
    OnnxRuntime* rt = OnnxRuntime::instance(&e);
    if (!rt) {
        if (err) *err = e;
        return nullptr;
    }
    if (!ClipTokenizer::instance(&e)) {
        if (err) *err = e;
        return nullptr;
    }
    std::unique_ptr<ClipEncoder> enc(new ClipEncoder());
    enc->vision_ = rt->openSession(files.vision, threads, &e);
    if (!enc->vision_) {
        if (err) *err = "Image model: " + e;
        return nullptr;
    }
    enc->text_ = rt->openSession(files.text, std::max(1, threads / 2), &e);
    if (!enc->text_) {
        if (err) *err = "Text model: " + e;
        return nullptr;
    }
    auto pick = [](const std::vector<std::string>& names, const char* want, bool required) -> std::string {
        for (const auto& n : names)
            if (n.find(want) != std::string::npos) return n;
        return required && !names.empty() ? names.front() : std::string();
    };
    enc->vision_in_ = pick(enc->vision_->inputNames(), "pixel_values", true);
    enc->vision_out_ = pick(enc->vision_->outputNames(), "image_embeds", true);
    enc->text_in_ = pick(enc->text_->inputNames(), "input_ids", true);
    enc->text_mask_ = pick(enc->text_->inputNames(), "attention_mask", false);
    enc->text_out_ = pick(enc->text_->outputNames(), "text_embeds", true);
    // Probe once: dimension and a working setup.
    QImage probe(8, 8, QImage::Format_ARGB32);
    probe.fill(Qt::gray);
    const auto v = enc->encodeImage(probe, &e);
    if (v.empty()) {
        if (err) *err = "Image model: " + e;
        return nullptr;
    }
    enc->dim_ = static_cast<int>(v.size());
    const auto t = enc->encodeTextRaw(QStringLiteral("a sprite"), &e);
    if (t.size() != v.size()) {
        if (err) *err = t.empty() ? "Text model: " + e : "The image and text models don't match.";
        return nullptr;
    }
    return enc;
}

QImage ClipEncoder::prepareImage(const QImage& image, int size) {
    QImage canvas(size, size, QImage::Format_ARGB32);
    canvas.fill(QColor(0xF2, 0xF2, 0xF2));  // light, neutral: transparent sprite backgrounds become this
    if (image.isNull()) return canvas;
    const QImage src = image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    const int longest = std::max(src.width(), src.height());
    QImage scaled;
    if (longest <= size / 2) {
        const int k = std::max(1, size / longest);  // pixel art: whole-pixel enlargement keeps edges crisp
        scaled = src.scaled(src.width() * k, src.height() * k, Qt::IgnoreAspectRatio, Qt::FastTransformation);
    } else if (longest != size) {
        scaled = src.scaled(size, size, Qt::KeepAspectRatio, longest < size ? Qt::FastTransformation : Qt::SmoothTransformation);
    } else {
        scaled = src;
    }
    QPainter p(&canvas);
    p.drawImage((size - scaled.width()) / 2, (size - scaled.height()) / 2, scaled);  // padded, never cropped
    p.end();
    return canvas;
}

std::vector<float> ClipEncoder::encodeImage(const QImage& image, std::string* err) {
    const QImage img = prepareImage(image);
    static constexpr float mean[3] = {0.48145466f, 0.4578275f, 0.40821073f};
    static constexpr float stdv[3] = {0.26862954f, 0.26130258f, 0.27577711f};
    OnnxRuntime::Tensor t;
    t.shape = {1, 3, 224, 224};
    t.f32.resize(3 * 224 * 224);
    for (int y = 0; y < 224; ++y) {
        const QRgb* row = reinterpret_cast<const QRgb*>(img.constScanLine(y));
        for (int x = 0; x < 224; ++x) {
            const float c[3] = {qRed(row[x]) / 255.0f, qGreen(row[x]) / 255.0f, qBlue(row[x]) / 255.0f};
            for (int k = 0; k < 3; ++k) t.f32[static_cast<std::size_t>(k * 224 * 224 + y * 224 + x)] = (c[k] - mean[k]) / stdv[k];
        }
    }
    std::vector<OnnxRuntime::Tensor> out;
    std::lock_guard lk(mutex_);
    if (!vision_->run({{vision_in_, &t}}, {vision_out_}, out, err) || out.empty() || out[0].f32.empty()) {
        if (err && err->empty()) *err = "The image model returned nothing.";
        return {};
    }
    std::vector<float> v = std::move(out[0].f32);
    if (out[0].shape.size() == 3) v.resize(static_cast<std::size_t>(out[0].shape.back()));  // [1, tokens, dim]: take the first token
    normalize(v);
    return v;
}

std::vector<float> ClipEncoder::encodeTextRaw(const QString& text, std::string* err) {
    const ClipTokenizer* tok = ClipTokenizer::instance(err);
    if (!tok) return {};
    std::vector<std::int64_t> mask;
    OnnxRuntime::Tensor ids, m;
    ids.i64 = tok->encodeForModel(text, seq_len_, &mask);
    ids.shape = {1, seq_len_};
    m.i64 = mask;
    m.shape = {1, seq_len_};
    std::vector<std::pair<std::string, const OnnxRuntime::Tensor*>> in{{text_in_, &ids}};
    if (!text_mask_.empty()) in.emplace_back(text_mask_, &m);
    std::vector<OnnxRuntime::Tensor> out;
    std::lock_guard lk(mutex_);
    if (!text_->run(in, {text_out_}, out, err) || out.empty() || out[0].f32.empty()) {
        if (err && err->empty()) *err = "The text model returned nothing.";
        return {};
    }
    std::vector<float> v = std::move(out[0].f32);
    normalize(v);
    return v;
}

std::vector<float> ClipEncoder::encodeText(const QString& query, std::string* err) {
    const QString q = query.simplified();
    if (q.isEmpty()) return {};
    // Prompt ensemble: the plain words plus two phrasings that suit game art.
    const QStringList prompts = {q, QStringLiteral("a picture of %1").arg(q), QStringLiteral("a game sprite of %1").arg(q)};
    std::vector<float> sum;
    for (const QString& p : prompts) {
        const auto v = encodeTextRaw(p, err);
        if (v.empty()) return {};
        if (sum.empty()) sum.assign(v.size(), 0.0f);
        for (std::size_t i = 0; i < v.size(); ++i) sum[i] += v[i];
    }
    normalize(sum);
    return sum;
}

// ------------------------------------------------------------------ store
namespace {
constexpr char kMagic[8] = {'P', 'T', 'E', 'M', 'B', '0', '0', '1'};
}

void EmbeddingStore::load() {
    std::lock_guard lk(mutex_);
    entries_.clear();
    QFile f(QString::fromStdWString(file_));
    if (!f.open(QIODevice::ReadOnly)) return;
    const QByteArray all = f.readAll();
    if (all.size() < 16 || std::memcmp(all.constData(), kMagic, 8) != 0) return;
    QDataStream in(all);
    in.setByteOrder(QDataStream::LittleEndian);
    in.skipRawData(8);
    qint32 dim = 0, count = 0;
    in >> dim >> count;
    if (dim <= 0 || dim > 4096 || count < 0 || count > 5'000'000) return;
    for (qint32 i = 0; i < count && in.status() == QDataStream::Ok; ++i) {
        quint16 len = 0;
        in >> len;
        QByteArray path(len, Qt::Uninitialized);
        in.readRawData(path.data(), len);
        Entry e;
        quint64 size = 0;
        qint64 mtime = 0;
        float scale = 0;
        in >> size >> mtime;
        in.readRawData(reinterpret_cast<char*>(&scale), 4);
        e.size = size;
        e.mtime = mtime;
        e.scale = scale;
        e.q.resize(static_cast<std::size_t>(dim));
        in.readRawData(reinterpret_cast<char*>(e.q.data()), dim);
        if (in.status() != QDataStream::Ok) break;
        e.path = QString::fromUtf8(path).toStdWString();
        const std::wstring key = platform::caseFold(e.path);
        entries_[key] = std::move(e);
    }
    dim_ = dim;
}

bool EmbeddingStore::save(std::string* err) const {
    QByteArray out;
    {
        std::lock_guard lk(mutex_);
        QDataStream s(&out, QIODevice::WriteOnly);
        s.setByteOrder(QDataStream::LittleEndian);
        s.writeRawData(kMagic, 8);
        s << qint32(dim_) << qint32(entries_.size());
        for (const auto& [key, e] : entries_) {
            const QByteArray p = QString::fromStdWString(e.path).toUtf8().left(65535);
            s << quint16(p.size());
            s.writeRawData(p.constData(), static_cast<int>(p.size()));
            s << quint64(e.size) << qint64(e.mtime);
            s.writeRawData(reinterpret_cast<const char*>(&e.scale), 4);
            s.writeRawData(reinterpret_cast<const char*>(e.q.data()), static_cast<int>(e.q.size()));
        }
    }
    QDir().mkpath(QFileInfo(QString::fromStdWString(file_)).absolutePath());
    return platform::atomicWriteFile(file_, std::string_view(out.constData(), static_cast<std::size_t>(out.size())), err);
}

bool EmbeddingStore::has(const std::wstring& path_cf, std::uint64_t size, std::int64_t mtime) const {
    std::lock_guard lk(mutex_);
    const auto it = entries_.find(path_cf);
    return it != entries_.end() && it->second.size == size && it->second.mtime == mtime;
}

void EmbeddingStore::put(const std::wstring& path, std::uint64_t size, std::int64_t mtime, const std::vector<float>& v) {
    if (v.empty()) return;
    std::lock_guard lk(mutex_);
    if (dim_ != static_cast<int>(v.size())) {  // a different model: start over
        entries_.clear();
        dim_ = static_cast<int>(v.size());
    }
    float mx = 0;
    for (float x : v) mx = std::max(mx, std::abs(x));
    Entry e;
    e.path = path;
    e.size = size;
    e.mtime = mtime;
    e.scale = mx > 0 ? mx / 127.0f : 1.0f;
    e.q.resize(v.size());
    for (std::size_t i = 0; i < v.size(); ++i) e.q[i] = static_cast<std::int8_t>(std::lround(v[i] / e.scale));
    entries_[platform::caseFold(path)] = std::move(e);
}

void EmbeddingStore::prune(const std::vector<std::wstring>& keep) {
    std::unordered_set<std::wstring> k(keep.begin(), keep.end());
    std::lock_guard lk(mutex_);
    for (auto it = entries_.begin(); it != entries_.end();) it = k.contains(it->first) ? std::next(it) : entries_.erase(it);
}

std::size_t EmbeddingStore::count() const {
    std::lock_guard lk(mutex_);
    return entries_.size();
}

int EmbeddingStore::dimension() const {
    std::lock_guard lk(mutex_);
    return dim_;
}

std::optional<std::vector<float>> EmbeddingStore::vectorOf(const std::wstring& path_cf) const {
    std::lock_guard lk(mutex_);
    const auto it = entries_.find(path_cf);
    if (it == entries_.end()) return std::nullopt;
    std::vector<float> v(it->second.q.size());
    for (std::size_t i = 0; i < v.size(); ++i) v[i] = it->second.q[i] * it->second.scale;
    normalize(v);
    return v;
}

std::vector<std::pair<std::wstring, float>> EmbeddingStore::rank(const std::vector<float>& query, std::size_t limit) const {
    std::vector<std::pair<std::wstring, float>> out;
    std::lock_guard lk(mutex_);
    if (static_cast<int>(query.size()) != dim_) return out;
    out.reserve(entries_.size());
    for (const auto& [key, e] : entries_) {
        float dot = 0;
        for (std::size_t i = 0; i < query.size(); ++i) dot += query[i] * e.q[i];
        out.emplace_back(e.path, dot * e.scale);
    }
    const std::size_t n = std::min(limit, out.size());
    std::partial_sort(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(n), out.end(),
                      [](const auto& a, const auto& b) { return a.second > b.second; });
    out.resize(n);
    return out;
}

std::vector<std::pair<std::wstring, float>> keepRelevant(std::vector<std::pair<std::wstring, float>> ranked, float margin, std::size_t min_keep,
                                                         std::size_t max_keep) {
    if (ranked.empty()) return ranked;
    const float best = ranked.front().second;
    std::size_t n = 0;
    while (n < ranked.size() && n < max_keep && (n < min_keep || ranked[n].second >= best - margin)) ++n;
    ranked.resize(n);
    return ranked;
}

}  // namespace iao
