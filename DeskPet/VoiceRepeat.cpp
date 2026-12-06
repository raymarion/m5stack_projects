#include "VoiceRepeat.h"

#include <M5Unified.h>
#include <esp_heap_caps.h>

namespace {
constexpr uint32_t kSampleRate = 16000;
constexpr size_t kBlockSamples = 640;
constexpr size_t kMaxSamples = kSampleRate * 8;
constexpr size_t kMinimumSamples = kSampleRate * 300 / 1000;
constexpr uint8_t kPlaybackChannel = 1;
constexpr uint8_t kPlaybackVolume = 175;
constexpr int32_t kTargetPeak = 21000;
constexpr int32_t kNoiseFloor = 80;
constexpr int32_t kMaximumGain = 4;
}

void VoiceRepeat::press() {
    if (busy()) return;
    if (M5.Mic.isEnabled() && M5.Speaker.isEnabled()) {
        samples_ = static_cast<int16_t*>(heap_caps_malloc(kMaxSamples * sizeof(int16_t), MALLOC_CAP_SPIRAM));
    }
    if (!samples_) {
        status_ = Status::Unavailable;
        return;
    }
    M5.Speaker.end();
    status_ = Status::Recording;
}

void VoiceRepeat::update(bool held) {
    if (status_ == Status::Recording) {
        if (!held || count_ >= kMaxSamples) {
            status_ = Status::Finishing;
        } else if (M5.Mic.isRecording() < 2) {
            if (!M5.Mic.record(samples_ + count_, kBlockSamples, kSampleRate)) {
                M5.Mic.end();
                releaseClip(Status::Unavailable);
                return;
            }
            count_ += kBlockSamples;
        }
    }

    if (status_ == Status::Finishing && !M5.Mic.isRecording()) {
        M5.Mic.end();
        if (count_ < kMinimumSamples) {
            releaseClip(Status::TooShort);
        } else {
            playClip();
        }
    }

    // Only one request uses this channel. Keep its PCM alive until the slot is released.
    if (status_ == Status::Playing && !M5.Speaker.isPlaying(kPlaybackChannel)) {
        M5.Speaker.setVolume(previousVolume_);
        releaseClip(Status::Ready);
    }
}

void VoiceRepeat::playClip() {
    int32_t peak = 0;
    for (size_t i = 0; i < count_; ++i) {
        const int32_t sample = samples_[i];
        const int32_t amplitude = sample < 0 ? -sample : sample;
        if (amplitude > peak) peak = amplitude;
    }
    if (peak >= kNoiseFloor && peak < kTargetPeak) {
        const int32_t outputPeak = peak * kMaximumGain < kTargetPeak ? peak * kMaximumGain : kTargetPeak;
        for (size_t i = 0; i < count_; ++i) samples_[i] = int32_t(samples_[i]) * outputPeak / peak;
    }

    previousVolume_ = M5.Speaker.getVolume();
    if (previousVolume_ < kPlaybackVolume) M5.Speaker.setVolume(kPlaybackVolume);
    if (M5.Speaker.playRaw(samples_, count_, kSampleRate, false, 1, kPlaybackChannel)) {
        status_ = Status::Playing;
    } else {
        M5.Speaker.setVolume(previousVolume_);
        releaseClip(Status::Unavailable);
    }
}

void VoiceRepeat::releaseClip(Status next) {
    heap_caps_free(samples_);
    samples_ = nullptr;
    count_ = 0;
    status_ = next;
}
