#pragma once

#include <stddef.h>
#include <stdint.h>

namespace CallMedia {
constexpr size_t kAudioSamples = 320;  // 20 ms of mono PCM at 16 kHz.
constexpr size_t kAudioPacket = 5 * kAudioSamples * sizeof(int16_t);
constexpr size_t kJpegLimit = 48 * 1024;

bool begin();
void updateBoard();
void setActive(bool active);
const char* cameraStatus();
size_t readAudio(uint8_t* buffer);
void writeAudio(const uint8_t* data, size_t bytes);
size_t readVideo(uint8_t* buffer);
bool writeVideo(const uint8_t* data, size_t bytes);
void showRemoteVideo();
void logStats();
}
