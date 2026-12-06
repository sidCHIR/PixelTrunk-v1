#pragma once

#include "core/onnx_runtime.hpp"

#include <QImage>
#include <QString>

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace iao {

// H11 — offline visual and text search ("blue potion bottle with a cork", or "more like this picture").
//
// A CLIP model (OpenAI ViT-B/32, the ONNX export published as Xenova/clip-vit-base-patch32) turns images and short
// texts into vectors in the same space; the closest images to a text or a reference picture are the answer.
// Everything runs on this PC: the model is a one-time optional download, then no network is used.
//
// Pixel art: CLIP was trained on photos at 224×224. Small sprites are enlarged with whole-pixel (nearest) scaling,
// never cropped (the whole asset is padded into the square) and drawn over a plain light background, and text
// queries are averaged over a few prompt templates — together these help a lot on 16–64 px sprites.

// ---------------------------------------------------------------- tokenizer
// CLIP's byte-level BPE tokenizer (vocabulary bpe_simple_vocab_16e6, bundled in the program).
class ClipTokenizer {
public:
    static const ClipTokenizer* instance(std::string* error_out = nullptr);  // loads the bundled vocabulary once
    bool loadFromGzip(const QByteArray& gz, std::string* error_out);
    std::vector<std::int32_t> encode(const QString& text) const;  // without start/end tokens
    // [start, tokens…, end, pad…] of exactly `length` ids (truncated if needed); mask has 1 for real tokens.
    std::vector<std::int64_t> encodeForModel(const QString& text, int length, std::vector<std::int64_t>* mask = nullptr) const;
    static constexpr std::int32_t kStart = 49406;
    static constexpr std::int32_t kEnd = 49407;

private:
    std::string bpe(const std::string& token) const;
    std::unordered_map<std::string, std::int32_t> encoder_;
    std::map<std::pair<std::string, std::string>, int> ranks_;
    std::string byte_to_unicode_[256];
    mutable std::mutex cache_mutex_;
    mutable std::unordered_map<std::string, std::string> cache_;
};

// ---------------------------------------------------------------- model files
struct ClipModelFiles {
    std::wstring vision;  // image encoder .onnx
    std::wstring text;    // text encoder .onnx
};
// Where the downloaded model lives: <data>/models/clip-vit-b32/{vision,text}_model_quantized.onnx
ClipModelFiles clipModelFiles(const std::wstring& data_dir);
bool clipModelInstalled(const std::wstring& data_dir);
// Download sources (Hugging Face, ~88 MB + ~64 MB, int8-quantized for fast CPU inference).
struct ClipDownload {
    QString url;
    std::wstring target;
    qint64 approx_bytes = 0;
};
std::vector<ClipDownload> clipDownloads(const std::wstring& data_dir);

// ---------------------------------------------------------------- encoder
class ClipEncoder {
public:
    // Loads both sessions. Fails cleanly (with a reason) when the runtime or the model is missing.
    static std::unique_ptr<ClipEncoder> open(const ClipModelFiles& files, int threads, std::string* error_out);

    // Unit-length embeddings. Empty on failure.
    std::vector<float> encodeImage(const QImage& image, std::string* error_out = nullptr);
    std::vector<float> encodeText(const QString& query, std::string* error_out = nullptr);  // averaged over prompts
    int dimension() const { return dim_; }

    // Exposed for tests: the 224×224 picture the model sees.
    static QImage prepareImage(const QImage& image, int size = 224);

private:
    std::vector<float> encodeTextRaw(const QString& text, std::string* error_out);
    std::unique_ptr<OnnxRuntime::Session> vision_;
    std::unique_ptr<OnnxRuntime::Session> text_;
    std::string vision_in_, vision_out_, text_in_, text_mask_, text_out_;
    int seq_len_ = 77;
    int dim_ = 0;
    std::mutex mutex_;  // ORT sessions are thread-safe for Run, but keep encoding simple and bounded
};

// ---------------------------------------------------------------- vector store
// One file per project: for each asset path its size/mtime (to notice edits) and an 8-bit quantised unit vector.
class EmbeddingStore {
public:
    explicit EmbeddingStore(std::wstring file) : file_(std::move(file)) { load(); }
    struct Entry {
        std::wstring path;  // as on disk (keys are case-folded)
        std::uint64_t size = 0;
        std::int64_t mtime = 0;
        float scale = 1.0f;
        std::vector<std::int8_t> q;  // quantised components
    };
    bool has(const std::wstring& path_cf, std::uint64_t size, std::int64_t mtime) const;
    void put(const std::wstring& path, std::uint64_t size, std::int64_t mtime, const std::vector<float>& unit_vec);
    void prune(const std::vector<std::wstring>& keep_path_cf);  // drop files that left the project
    std::size_t count() const;
    int dimension() const;
    bool save(std::string* error_out = nullptr) const;
    // Cosine similarity of every stored vector with `query` (unit), best first, at most `limit`. Returns real paths.
    std::vector<std::pair<std::wstring, float>> rank(const std::vector<float>& query, std::size_t limit) const;
    std::optional<std::vector<float>> vectorOf(const std::wstring& path_cf) const;

private:
    void load();
    std::wstring file_;
    mutable std::mutex mutex_;
    std::unordered_map<std::wstring, Entry> entries_;
    int dim_ = 0;
};

// Relative score: CLIP similarities sit in a narrow band (≈0.15–0.35), so results are shown relative to the best
// one and filtered with a margin rather than an absolute threshold.
std::vector<std::pair<std::wstring, float>> keepRelevant(std::vector<std::pair<std::wstring, float>> ranked, float margin,
                                                         std::size_t min_keep, std::size_t max_keep);

}  // namespace iao
