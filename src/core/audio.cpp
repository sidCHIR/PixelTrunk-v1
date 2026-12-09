#include <new>
#include "core/audio.hpp"
#include "platform/windows_platform.hpp"

#include <QFile>
#include <QPainter>

#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#else
#include <atomic>
#include <dlfcn.h>
#include <thread>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

extern "C" {
#include "dr_flac.h"
#include "dr_mp3.h"
#include "dr_wav.h"
#define STB_VORBIS_HEADER_ONLY
#include "stb_vorbis.c"
#undef STB_VORBIS_HEADER_ONLY
}

namespace iao {

bool isAudioExtension(std::wstring_view ext) noexcept {
    std::wstring e(ext);
    std::transform(e.begin(), e.end(), e.begin(), ::towlower);
    return e == L".wav" || e == L".ogg" || e == L".mp3" || e == L".flac";
}

static bool decodeAudioUnguarded(const std::wstring& path, AudioClip* out, std::string* err, double max_seconds);
// Entry point used from worker threads: an exception escaping a thread ends the whole app, so a damaged or enormous
// file must turn into an ordinary failure here.
bool decodeAudio(const std::wstring& path, AudioClip* out, std::string* err, double max_seconds) {
    try {
        return decodeAudioUnguarded(path, out, err, max_seconds);
    } catch (const std::bad_alloc&) {
        if (out) out->pcm.clear();
        if (err) *err = "Not enough memory to open this file (it may be damaged or extremely large).";
        return false;
    } catch (const std::exception& ex) {
        if (out) out->pcm.clear();
        if (err) *err = std::string("Could not read this file: ") + ex.what();
        return false;
    } catch (...) {
        if (out) out->pcm.clear();
        if (err) *err = "Could not read this file.";
        return false;
    }
}
static bool decodeAudioUnguarded(const std::wstring& path, AudioClip* out, std::string* err, double max_seconds) {
    QFile f(QString::fromStdWString(platform::toExtendedPath(path)));
    if (!f.open(QIODevice::ReadOnly)) {
        if (err) *err = "Cannot open the audio file.";
        return false;
    }
    if (f.size() > 512LL * 1024 * 1024) {
        if (err) *err = "Audio file is larger than 512 MB.";
        return false;
    }
    const QByteArray bytes = f.readAll();
    const auto* data = reinterpret_cast<const unsigned char*>(bytes.constData());
    const std::size_t n = static_cast<std::size_t>(bytes.size());
    std::wstring ext;
    if (auto dot = path.find_last_of(L'.'); dot != std::wstring::npos) ext = path.substr(dot);
    std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
    *out = AudioClip{};
    auto cap = [&](std::uint64_t frames, unsigned rate) {
        return static_cast<std::uint64_t>(std::min<double>(static_cast<double>(frames), max_seconds * rate));
    };
    if (ext == L".wav") {
        drwav wav;
        if (!drwav_init_memory(&wav, data, n, nullptr)) {
            if (err) *err = "Not a valid WAV file.";
            return false;
        }
        const std::uint64_t frames = cap(wav.totalPCMFrameCount, wav.sampleRate);
        out->sample_rate = static_cast<int>(wav.sampleRate);
        out->channels = static_cast<int>(wav.channels);
        out->pcm.resize(static_cast<std::size_t>(frames * wav.channels));
        const auto got = drwav_read_pcm_frames_s16(&wav, frames, out->pcm.data());
        out->pcm.resize(static_cast<std::size_t>(got * wav.channels));
        out->format = "WAV " + std::to_string(wav.bitsPerSample) + "-bit";
        drwav_uninit(&wav);
    } else if (ext == L".mp3") {
        drmp3 mp3;
        if (!drmp3_init_memory(&mp3, data, n, nullptr)) {
            if (err) *err = "Not a valid MP3 file.";
            return false;
        }
        out->sample_rate = static_cast<int>(mp3.sampleRate);
        out->channels = static_cast<int>(mp3.channels);
        const std::uint64_t frames = static_cast<std::uint64_t>(max_seconds * mp3.sampleRate);
        std::vector<std::int16_t> buf(4096 * mp3.channels);
        std::uint64_t total = 0;
        while (total < frames) {
            const auto got = drmp3_read_pcm_frames_s16(&mp3, 4096, buf.data());
            if (got == 0) break;
            out->pcm.insert(out->pcm.end(), buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(got * mp3.channels));
            total += got;
        }
        out->format = "MP3";
        drmp3_uninit(&mp3);
    } else if (ext == L".flac") {
        drflac* fl = drflac_open_memory(data, n, nullptr);
        if (!fl) {
            if (err) *err = "Not a valid FLAC file.";
            return false;
        }
        const std::uint64_t frames = cap(fl->totalPCMFrameCount, fl->sampleRate);
        out->sample_rate = static_cast<int>(fl->sampleRate);
        out->channels = static_cast<int>(fl->channels);
        out->pcm.resize(static_cast<std::size_t>(frames * fl->channels));
        const auto got = drflac_read_pcm_frames_s16(fl, frames, out->pcm.data());
        out->pcm.resize(static_cast<std::size_t>(got * fl->channels));
        out->format = "FLAC " + std::to_string(fl->bitsPerSample) + "-bit";
        drflac_close(fl);
    } else if (ext == L".ogg") {
        // Decoded with a fixed working arena and only up to max_seconds: a damaged header can otherwise ask for
        // gigabytes, and a long track would be decoded whole just to draw a preview.
        std::vector<char> arena(16u << 20);
        stb_vorbis_alloc alloc{arena.data(), static_cast<int>(arena.size())};
        int verr = 0;
        stb_vorbis* v = stb_vorbis_open_memory(data, static_cast<int>(n), &verr, &alloc);
        if (!v) {
            if (err) *err = "Not a valid Ogg Vorbis file.";
            return false;
        }
        const stb_vorbis_info vi = stb_vorbis_get_info(v);
        if (vi.channels <= 0 || vi.channels > 8 || vi.sample_rate == 0 || vi.sample_rate > 384000) {
            stb_vorbis_close(v);
            if (err) *err = "Not a valid Ogg Vorbis file.";
            return false;
        }
        const std::size_t max_frames = static_cast<std::size_t>(std::max(0.0, max_seconds) * vi.sample_rate);
        out->sample_rate = static_cast<int>(vi.sample_rate);
        out->channels = vi.channels;
        std::vector<short> chunk(4096u * static_cast<std::size_t>(vi.channels));
        while (out->pcm.size() / static_cast<std::size_t>(vi.channels) < max_frames) {
            const int got = stb_vorbis_get_samples_short_interleaved(v, vi.channels, chunk.data(), static_cast<int>(chunk.size()));
            if (got <= 0) break;
            const std::size_t room = max_frames - out->pcm.size() / static_cast<std::size_t>(vi.channels);
            const std::size_t take = std::min<std::size_t>(static_cast<std::size_t>(got), room) * static_cast<std::size_t>(vi.channels);
            out->pcm.insert(out->pcm.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(take));
        }
        stb_vorbis_close(v);
        out->format = "Ogg Vorbis";
    } else {
        if (err) *err = "Not a supported audio format.";
        return false;
    }
    if (out->sample_rate <= 0 || out->channels <= 0 || out->channels > 8 || out->pcm.empty()) {
        if (err) *err = "The audio file has no samples.";
        return false;
    }
    return true;
}

QImage renderWaveform(const AudioClip& clip, int width, int height, QColor color) {
    QImage img(std::max(8, width), std::max(8, height), QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    const std::size_t frames = clip.channels > 0 ? clip.pcm.size() / static_cast<std::size_t>(clip.channels) : 0;
    if (frames == 0) return img;
    QPainter p(&img);
    p.setPen(Qt::NoPen);
    p.setBrush(color);
    const int W = img.width(), H = img.height();
    const double mid = H / 2.0;
    for (int x = 0; x < W; ++x) {
        const std::size_t a = frames * static_cast<std::size_t>(x) / static_cast<std::size_t>(W);
        const std::size_t b = std::max(a + 1, frames * static_cast<std::size_t>(x + 1) / static_cast<std::size_t>(W));
        int peak = 0;
        const std::size_t step = std::max<std::size_t>(1, (b - a) / 256);  // sample long columns
        for (std::size_t f = a; f < b && f < frames; f += step)
            for (int c = 0; c < clip.channels; ++c) peak = std::max(peak, std::abs(static_cast<int>(clip.pcm[f * static_cast<std::size_t>(clip.channels) + static_cast<std::size_t>(c)])));
        const double h = std::max(1.0, (peak / 32768.0) * (H * 0.46));
        p.drawRect(QRectF(x, mid - h, 1.0, 2 * h));
    }
    return img;
}

// ---------------------------------------------------------------- player
#ifdef _WIN32
struct AudioPlayer::Impl {
    HWAVEOUT dev = nullptr;
    WAVEHDR hdr{};
    std::shared_ptr<const AudioClip> clip;
    std::vector<std::int16_t> buffer;
    double start = 0.0;
    bool loop = false;
    mutable std::mutex m;

    void close() {
        if (dev) {
            waveOutReset(dev);
            if (hdr.dwFlags & WHDR_PREPARED) waveOutUnprepareHeader(dev, &hdr, sizeof(hdr));
            waveOutClose(dev);
            dev = nullptr;
        }
        hdr = WAVEHDR{};
    }
};

AudioPlayer::AudioPlayer() : d_(std::make_unique<Impl>()) {}
AudioPlayer::~AudioPlayer() { stop(); }

bool AudioPlayer::play(std::shared_ptr<const AudioClip> clip, double start_seconds, bool loop) {
    std::lock_guard lk(d_->m);
    d_->close();
    if (!clip || clip->pcm.empty()) return false;
    d_->clip = std::move(clip);
    d_->loop = loop;
    const auto& c = *d_->clip;
    const std::size_t frames = c.pcm.size() / static_cast<std::size_t>(c.channels);
    std::size_t first = static_cast<std::size_t>(std::max(0.0, start_seconds) * c.sample_rate);
    if (first >= frames || loop) first = 0;  // a loop always plays the whole clip
    d_->start = static_cast<double>(first) / c.sample_rate;
    d_->buffer.assign(c.pcm.begin() + static_cast<std::ptrdiff_t>(first * static_cast<std::size_t>(c.channels)), c.pcm.end());
    WAVEFORMATEX fmt{};
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = static_cast<WORD>(std::min(c.channels, 2));
    fmt.nSamplesPerSec = static_cast<DWORD>(c.sample_rate);
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = static_cast<WORD>(fmt.nChannels * 2);
    fmt.nAvgBytesPerSec = fmt.nSamplesPerSec * fmt.nBlockAlign;
    if (c.channels > 2) {  // down-mix surround to stereo by taking the first two channels
        std::vector<std::int16_t> st;
        st.reserve(d_->buffer.size() / static_cast<std::size_t>(c.channels) * 2);
        for (std::size_t i = 0; i + 1 < d_->buffer.size(); i += static_cast<std::size_t>(c.channels)) {
            st.push_back(d_->buffer[i]);
            st.push_back(d_->buffer[i + 1]);
        }
        d_->buffer.swap(st);
    }
    if (waveOutOpen(&d_->dev, WAVE_MAPPER, &fmt, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
        d_->dev = nullptr;
        return false;
    }
    d_->hdr.lpData = reinterpret_cast<LPSTR>(d_->buffer.data());
    d_->hdr.dwBufferLength = static_cast<DWORD>(d_->buffer.size() * sizeof(std::int16_t));
    if (loop) {
        d_->hdr.dwFlags = WHDR_BEGINLOOP | WHDR_ENDLOOP;
        d_->hdr.dwLoops = 0xFFFFFFFF;
    }
    if (waveOutPrepareHeader(d_->dev, &d_->hdr, sizeof(d_->hdr)) != MMSYSERR_NOERROR ||
        waveOutWrite(d_->dev, &d_->hdr, sizeof(d_->hdr)) != MMSYSERR_NOERROR) {
        d_->close();
        return false;
    }
    return true;
}

void AudioPlayer::stop() {
    std::lock_guard lk(d_->m);
    d_->close();
}

bool AudioPlayer::isPlaying() const {
    std::lock_guard lk(d_->m);
    return d_->dev != nullptr && !(d_->hdr.dwFlags & WHDR_DONE);
}

double AudioPlayer::positionSeconds() const {
    std::lock_guard lk(d_->m);
    if (!d_->dev || !d_->clip) return 0.0;
    MMTIME t{};
    t.wType = TIME_SAMPLES;
    if (waveOutGetPosition(d_->dev, &t, sizeof(t)) != MMSYSERR_NOERROR) return d_->start;
    const double dur = d_->clip->seconds();
    double pos = d_->start + static_cast<double>(t.u.sample) / d_->clip->sample_rate;
    if (d_->loop && dur > 0) pos = std::fmod(pos, dur);
    return std::min(pos, dur);
}

#else
// Linux: PulseAudio's "simple" API, loaded at run time so PixelTrunk still starts (silently, without previews) on a
// system without it. PipeWire desktops and SteamOS provide it through pipewire-pulse.
namespace {
struct PaSampleSpec {
    int format;  // PA_SAMPLE_S16LE = 3
    std::uint32_t rate;
    std::uint8_t channels;
};
struct PulseApi {
    using NewFn = void* (*)(const char*, const char*, int, const char*, const char*, const PaSampleSpec*, const void*, const void*, int*);
    using WriteFn = int (*)(void*, const void*, std::size_t, int*);
    using DrainFn = int (*)(void*, int*);
    using FlushFn = int (*)(void*, int*);
    using FreeFn = void (*)(void*);
    using LatencyFn = std::uint64_t (*)(void*, int*);
    NewFn create = nullptr;
    WriteFn write = nullptr;
    DrainFn drain = nullptr;
    FlushFn flush = nullptr;
    FreeFn free = nullptr;
    LatencyFn latency = nullptr;
    bool ok = false;
};
const PulseApi& pulse() {
    static const PulseApi api = [] {
        PulseApi a;
        void* lib = dlopen("libpulse-simple.so.0", RTLD_NOW | RTLD_LOCAL);
        if (!lib) return a;
        a.create = reinterpret_cast<PulseApi::NewFn>(dlsym(lib, "pa_simple_new"));
        a.write = reinterpret_cast<PulseApi::WriteFn>(dlsym(lib, "pa_simple_write"));
        a.drain = reinterpret_cast<PulseApi::DrainFn>(dlsym(lib, "pa_simple_drain"));
        a.flush = reinterpret_cast<PulseApi::FlushFn>(dlsym(lib, "pa_simple_flush"));
        a.free = reinterpret_cast<PulseApi::FreeFn>(dlsym(lib, "pa_simple_free"));
        a.latency = reinterpret_cast<PulseApi::LatencyFn>(dlsym(lib, "pa_simple_get_latency"));
        a.ok = a.create && a.write && a.drain && a.flush && a.free && a.latency;
        return a;
    }();
    return api;
}
}  // namespace

struct AudioPlayer::Impl {
    std::shared_ptr<const AudioClip> clip;
    std::vector<std::int16_t> buffer;
    int channels = 2;
    double start = 0.0;
    bool loop = false;
    std::thread worker;
    std::atomic<bool> stop_flag{false};
    std::atomic<bool> playing{false};
    std::atomic<std::uint64_t> frames_written{0};
    std::atomic<std::uint64_t> latency_us{0};
    mutable std::mutex m;

    void close() {
        stop_flag = true;
        if (worker.joinable()) worker.join();
        stop_flag = false;
        playing = false;
    }
};

AudioPlayer::AudioPlayer() : d_(std::make_unique<Impl>()) {}
AudioPlayer::~AudioPlayer() { stop(); }

bool AudioPlayer::play(std::shared_ptr<const AudioClip> clip, double start_seconds, bool loop) {
    std::lock_guard lk(d_->m);
    d_->close();
    if (!clip || clip->pcm.empty() || !pulse().ok) return false;
    d_->clip = std::move(clip);
    d_->loop = loop;
    const auto& c = *d_->clip;
    const std::size_t frames = c.pcm.size() / static_cast<std::size_t>(c.channels);
    std::size_t first = static_cast<std::size_t>(std::max(0.0, start_seconds) * c.sample_rate);
    if (first >= frames || loop) first = 0;
    d_->start = static_cast<double>(first) / c.sample_rate;
    d_->buffer.assign(c.pcm.begin() + static_cast<std::ptrdiff_t>(first * static_cast<std::size_t>(c.channels)), c.pcm.end());
    d_->channels = std::min(c.channels, 2);
    if (c.channels > 2) {
        std::vector<std::int16_t> st;
        st.reserve(d_->buffer.size() / static_cast<std::size_t>(c.channels) * 2);
        for (std::size_t i = 0; i + 1 < d_->buffer.size(); i += static_cast<std::size_t>(c.channels)) {
            st.push_back(d_->buffer[i]);
            st.push_back(d_->buffer[i + 1]);
        }
        d_->buffer.swap(st);
    }
    const PaSampleSpec spec{3, static_cast<std::uint32_t>(c.sample_rate), static_cast<std::uint8_t>(d_->channels)};
    int err = 0;
    void* stream = pulse().create(nullptr, "PixelTrunk", 1 /*PA_STREAM_PLAYBACK*/, nullptr, "Asset preview", &spec, nullptr, nullptr, &err);
    if (!stream) return false;
    d_->frames_written = 0;
    d_->latency_us = 0;
    d_->playing = true;
    Impl* d = d_.get();
    d_->worker = std::thread([d, stream, rate = c.sample_rate]() {
        const std::size_t chunk = static_cast<std::size_t>(rate / 20) * static_cast<std::size_t>(d->channels);  // 50 ms
        std::size_t pos = 0;
        int e = 0;
        while (!d->stop_flag) {
            if (pos >= d->buffer.size()) {
                if (!d->loop) break;
                pos = 0;
            }
            const std::size_t n = std::min(chunk, d->buffer.size() - pos);
            if (pulse().write(stream, d->buffer.data() + pos, n * sizeof(std::int16_t), &e) < 0) break;
            pos += n;
            d->frames_written += n / static_cast<std::size_t>(d->channels);
            d->latency_us = pulse().latency(stream, &e);
        }
        if (d->stop_flag) pulse().flush(stream, &e);
        else pulse().drain(stream, &e);
        pulse().free(stream);
        d->playing = false;
    });
    return true;
}

void AudioPlayer::stop() {
    std::lock_guard lk(d_->m);
    d_->close();
}

bool AudioPlayer::isPlaying() const { return d_->playing; }

double AudioPlayer::positionSeconds() const {
    std::lock_guard lk(d_->m);
    if (!d_->clip) return 0.0;
    const double dur = d_->clip->seconds();
    const double played = static_cast<double>(d_->frames_written) / d_->clip->sample_rate - static_cast<double>(d_->latency_us) / 1e6;
    double pos = d_->start + std::max(0.0, played);
    if (d_->loop && dur > 0) pos = std::fmod(pos, dur);
    return std::min(pos, dur);
}
#endif

}  // namespace iao
