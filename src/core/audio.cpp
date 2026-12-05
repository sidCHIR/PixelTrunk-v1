#include "core/audio.hpp"
#include "platform/windows_platform.hpp"

#include <QFile>
#include <QPainter>

#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

extern "C" {
#include "dr_flac.h"
#include "dr_mp3.h"
#include "dr_wav.h"
int stb_vorbis_decode_memory(const unsigned char* mem, int len, int* channels, int* sample_rate, short** output);
}

namespace iao {

bool isAudioExtension(std::wstring_view ext) noexcept {
    std::wstring e(ext);
    std::transform(e.begin(), e.end(), e.begin(), ::towlower);
    return e == L".wav" || e == L".ogg" || e == L".mp3" || e == L".flac";
}

bool decodeAudio(const std::wstring& path, AudioClip* out, std::string* err, double max_seconds) {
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
        int ch = 0, rate = 0;
        short* pcm = nullptr;
        const int frames = stb_vorbis_decode_memory(data, static_cast<int>(n), &ch, &rate, &pcm);
        if (frames <= 0 || !pcm) {
            if (err) *err = "Not a valid Ogg Vorbis file.";
            return false;
        }
        const std::size_t keep = static_cast<std::size_t>(std::min<double>(frames, max_seconds * rate)) * static_cast<std::size_t>(ch);
        out->sample_rate = rate;
        out->channels = ch;
        out->pcm.assign(pcm, pcm + keep);
        std::free(pcm);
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

}  // namespace iao
