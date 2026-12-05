#pragma once

#include <QColor>
#include <QImage>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace iao {

struct AudioClip {
    int sample_rate = 0;
    int channels = 0;
    std::vector<std::int16_t> pcm;  // interleaved 16-bit
    std::string format;             // "WAV 16-bit", "Ogg Vorbis", "MP3", "FLAC"
    double seconds() const noexcept {
        return (sample_rate > 0 && channels > 0) ? static_cast<double>(pcm.size()) / channels / sample_rate : 0.0;
    }
};

bool isAudioExtension(std::wstring_view ext_lower_with_dot) noexcept;

// Decodes WAV / OGG / MP3 / FLAC into 16-bit PCM (at most `max_seconds`).
bool decodeAudio(const std::wstring& path, AudioClip* out, std::string* error_out = nullptr, double max_seconds = 600.0);

// Waveform picture (peak envelope per column), transparent background.
QImage renderWaveform(const AudioClip& clip, int width, int height, QColor color);

// Plays PCM through the Windows audio device (waveOut). One clip at a time; non-blocking.
class AudioPlayer {
public:
    AudioPlayer();
    ~AudioPlayer();
    AudioPlayer(const AudioPlayer&) = delete;
    AudioPlayer& operator=(const AudioPlayer&) = delete;

    bool play(std::shared_ptr<const AudioClip> clip, double start_seconds = 0.0, bool loop = false);
    void stop();
    bool isPlaying() const;
    double positionSeconds() const;  // within the clip, wraps when looping

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

}  // namespace iao
