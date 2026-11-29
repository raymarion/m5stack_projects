#include "VoiceTodo.h"
#include "DeskPetNetwork.h"

#include <HTTPClient.h>
#include <M5Unified.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <esp_random.h>

namespace {
constexpr uint32_t kSampleRate = 16000;
constexpr size_t kBlockSamples = 640;
constexpr size_t kMaxSamples = kSampleRate * 12;
constexpr uint32_t kMinimumHoldMs = 300;
}

void VoiceTodo::press(bool discard) {
    if (capturing() || status_ == Status::Sending) return;
    if (status_ == Status::Retry || status_ == Status::NeedsService) {
        if (discard) {
            releaseClip();
            status_ = Status::Ready;
        } else {
            startSending();
        }
        return;
    }
    startRecording();
}

void VoiceTodo::startRecording() {
    if (!M5.Mic.isEnabled()) {
        status_ = Status::Unavailable;
        return;
    }
    samples_ = static_cast<int16_t*>(heap_caps_malloc(kMaxSamples * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!samples_) {
        status_ = Status::Unavailable;
        return;
    }
    uint8_t identifier[16];
    esp_fill_random(identifier, sizeof(identifier));
    constexpr char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(identifier); ++i) {
        recordingId_[2 * i] = hex[identifier[i] >> 4];
        recordingId_[2 * i + 1] = hex[identifier[i] & 0x0f];
    }
    // CoreS3 shares I2S between its microphone and speaker.
    M5.Speaker.end();
    startedAt_ = millis();
    status_ = Status::Recording;
    queueSamples();
}

void VoiceTodo::queueSamples() {
    if (count_ >= kMaxSamples || M5.Mic.isRecording() >= 2) return;
    if (!M5.Mic.record(samples_ + count_, kBlockSamples, kSampleRate, false)) {
        M5.Mic.end();
        releaseClip();
        status_ = Status::Unavailable;
        return;
    }
    count_ += kBlockSamples;
}

void VoiceTodo::update(bool held) {
    if (status_ == Status::Recording) {
        if (held) {
            queueSamples();
        } else {
            longEnough_ = millis() - startedAt_ >= kMinimumHoldMs;
            status_ = Status::Finishing;
        }
    }
    if (status_ == Status::Finishing && !M5.Mic.isRecording()) {
        M5.Mic.end();
        if (!longEnough_ || count_ < kSampleRate * kMinimumHoldMs / 1000) {
            releaseClip();
            status_ = Status::TooShort;
        } else {
            startSending();
        }
    }
    if (status_ == Status::Sending) {
        const Status result = uploadResult_.load();
        if (result != Status::Sending) {
            if (result != Status::Retry && result != Status::NeedsService) releaseClip();
            status_ = result;
        }
    }
}

void VoiceTodo::releaseClip() {
    heap_caps_free(samples_);
    samples_ = nullptr;
    count_ = 0;
}

void VoiceTodo::startSending() {
    uploadResult_.store(Status::Sending);
    status_ = Status::Sending;
    if (xTaskCreate(sendTask, "voice-upload", 8192, this, 1, nullptr) != pdPASS) {
        status_ = Status::Retry;
    }
}

void VoiceTodo::sendTask(void* context) {
    auto& voice = *static_cast<VoiceTodo*>(context);
    voice.uploadResult_.store(voice.sendClip());
    vTaskDelete(nullptr);
}

VoiceTodo::Status VoiceTodo::sendClip() {
    String url, token;
    if (WiFi.status() != WL_CONNECTED || !DeskPetNetwork::endpoint(url, token)) return Status::Retry;
    url.remove(url.length() - 7);
    url += "/voice";

    WiFiClient connection;
    HTTPClient http;
    http.setConnectTimeout(1500);
    http.setTimeout(45000);
    if (!http.begin(connection, url)) return Status::Retry;
    http.addHeader("Authorization", String("Bearer ") + token);
    http.addHeader("X-DeskPet-Device", DeskPetNetwork::deviceId());
    http.addHeader("Content-Type", "application/octet-stream");
    http.addHeader("X-DeskPet-Recording", recordingId_);
    const int code = http.POST(reinterpret_cast<uint8_t*>(samples_), count_ * sizeof(int16_t));
    const int length = http.getSize();
    if (length <= 0 || length > 64) return Status::Retry;
    const String response = http.getString();
    if (response.length() != static_cast<size_t>(length)) return Status::Retry;
    if (code == 200 && response == "DESKPET/1\tSAVED") return Status::Saved;
    if (code == 422 && response == "DESKPET/1\tNO_SPEECH") return Status::NoSpeech;
    if (code == 501 && response == "DESKPET/1\tNO_TRANSCRIBER") return Status::NeedsService;
    return Status::Retry;
}
