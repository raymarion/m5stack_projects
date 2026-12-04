#include "CallMedia.h"

#include <M5Unified.h>
#include <driver/i2c_master.h>
#include <driver/i2s_std.h>
#include <esp_camera.h>
#include <esp_heap_caps.h>
#include <img_converters.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace {
using namespace CallMedia;
constexpr int kRate = 16000;
constexpr uint8_t kExpander = 0x58;
constexpr uint8_t kMicrophone = 0x40;
constexpr uint8_t kSpeaker = 0x36;
constexpr uint32_t kBusClock = 400000;
constexpr uint32_t kCameraBusClock = 100000;
constexpr uint8_t kCameraAddress = 0x21;
constexpr uint8_t kCameraReset = 0x01;

struct AudioBlock { int16_t samples[kAudioSamples]; };
struct VideoFrame { uint8_t* data = nullptr; size_t length = 0; };

std::mutex videoLock;
// M5GFX and the ESP-IDF camera driver share the touch bus and require serial access.
std::mutex busLock;
std::atomic<uint32_t> session{0};  // Odd values mean the call is active.
std::atomic<const char*> cameraState{"idle"};
std::atomic<uint32_t> capturedFrames{0}, receivedFrames{0}, capturedAudio{0}, receivedAudio{0};
std::atomic<int> microphonePeak{0};
i2s_chan_handle_t tx = nullptr, rx = nullptr;
QueueHandle_t microphone = nullptr, speaker = nullptr;
VideoFrame outgoing, incoming;
uint8_t* displayFrame = nullptr;

bool speakerRegister(uint8_t reg, uint16_t value) {
    uint8_t data[] = {uint8_t(value >> 8), uint8_t(value)};
    return M5.In_I2C.writeRegister(kSpeaker, reg, data, sizeof(data), kBusClock);
}

bool beginAudio() {
    auto& bus = M5.In_I2C;
    if (!bus.bitOn(kExpander, 0x02, 0x04, kBusClock)) return false;
    delay(4);
    // CoreS3 codec setup follows M5Unified's CoreS3 initialization (MIT).
    const uint8_t micRegisters[][2] = {
        {0x00,0xff}, {0x00,0x41}, {0x01,0x1f}, {0x06,0x00}, {0x07,0x20},
        {0x08,0x10}, {0x09,0x30}, {0x0a,0x30}, {0x20,0x0a}, {0x21,0x2a},
        {0x22,0x0a}, {0x23,0x2a}, {0x02,0xc1}, {0x04,0x01}, {0x05,0x00},
        {0x11,0x60}, {0x40,0x42}, {0x41,0x70}, {0x42,0x70}, {0x43,0x1b},
        {0x44,0x1b}, {0x45,0x00}, {0x46,0x00}, {0x47,0x00}, {0x48,0x00},
        {0x49,0x00}, {0x4a,0x00}, {0x4b,0x00}, {0x4c,0xff}, {0x01,0x14},
    };
    for (const auto& item : micRegisters) {
        if (!bus.writeRegister8(kMicrophone, item[0], item[1], kBusClock)) return false;
    }
    // 16 kHz is index 3 in the amplifier's sample-rate table.
    if (!speakerRegister(0x61, 0x0673) || !speakerRegister(0x04, 0x4040) ||
        !speakerRegister(0x05, 0x0008) || !speakerRegister(0x06, 0x14c3) ||
        !speakerRegister(0x0c, 0x0064)) return false;

    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channel.dma_desc_num = 4;
    channel.dma_frame_num = kAudioSamples;
    channel.auto_clear = true;
    i2s_std_config_t config{};
    config.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(kRate);
    config.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
    config.gpio_cfg.mclk = GPIO_NUM_0;
    config.gpio_cfg.bclk = GPIO_NUM_34;
    config.gpio_cfg.ws = GPIO_NUM_33;
    config.gpio_cfg.dout = GPIO_NUM_13;
    config.gpio_cfg.din = GPIO_NUM_14;
    return i2s_new_channel(&channel, &tx, &rx) == ESP_OK &&
           i2s_channel_init_std_mode(tx, &config) == ESP_OK &&
           i2s_channel_init_std_mode(rx, &config) == ESP_OK &&
           i2s_channel_enable(rx) == ESP_OK && i2s_channel_enable(tx) == ESP_OK;
}

void audioTask(void*) {
    for (;;) {
        AudioBlock mono{};
        int16_t stereo[kAudioSamples * 2]{};
        const uint32_t epoch = session.load();
        if ((epoch & 1) && xQueueReceive(speaker, &mono, 0) == pdTRUE) {
            ++receivedAudio;
            for (size_t i = 0; i < kAudioSamples; ++i) {
                stereo[2 * i] = stereo[2 * i + 1] = mono.samples[i] / 4;
            }
        }
        size_t transferred;
        i2s_channel_write(tx, stereo, sizeof(stereo), &transferred, 35);
        if (i2s_channel_read(rx, stereo, sizeof(stereo), &transferred, 35) == ESP_OK &&
            transferred == sizeof(stereo) && (epoch & 1) && session.load() == epoch) {
            int peak = 0;
            for (size_t i = 0; i < kAudioSamples; ++i) {
                mono.samples[i] = (int32_t(stereo[2 * i]) + stereo[2 * i + 1]) / 2;
                peak = std::max(peak, std::abs(int(mono.samples[i])));
            }
            microphonePeak = peak;
            if (xQueueSend(microphone, &mono, 0) == pdTRUE) ++capturedAudio;
        }
    }
}

void logCameraProbe(const char* phase) {
    auto& bus = M5.In_I2C;
    i2c_master_bus_handle_t handle = nullptr;
    const esp_err_t result = i2c_master_get_bus_handle(bus.getPort(), &handle);
    const esp_err_t probe = result == ESP_OK && handle
        ? i2c_master_probe(handle, kCameraAddress, 50) : ESP_ERR_INVALID_STATE;
    Serial.printf("Camera probe %s: board=%d port=%d id=0x%02x proximity=%d rail=0x%02x/0x%02x reset=0x%02x dir=0x%02x bus=%s sccb=%s\n",
                  phase, int(M5.getBoard()), int(bus.getPort()),
                  bus.readRegister8(kCameraAddress, 0x00, kCameraBusClock),
                  bus.scanID(0x23, kCameraBusClock),
                  bus.readRegister8(0x34, 0x90, kCameraBusClock),
                  bus.readRegister8(0x34, 0x94, kCameraBusClock),
                  bus.readRegister8(kExpander, 0x03, kCameraBusClock),
                  bus.readRegister8(kExpander, 0x05, kCameraBusClock),
                  esp_err_to_name(result), esp_err_to_name(probe));
}

bool beginCamera() {
    std::lock_guard<std::mutex> guard(busLock);
    auto& bus = M5.In_I2C;
    if (!bus.bitOff(kExpander, 0x03, kCameraReset, kCameraBusClock) ||
        !bus.bitOff(kExpander, 0x05, kCameraReset, kCameraBusClock)) {
        Serial.println("Camera init: reset assertion failed");
        return false;
    }
    M5.Power.Axp2101.setALDO3(3300);
    delay(20);
    if (!bus.bitOn(kExpander, 0x03, kCameraReset, kCameraBusClock)) {
        Serial.println("Camera init: reset release failed");
        return false;
    }
    delay(40);
    logCameraProbe("after reset");
    camera_config_t c{};
    c.pin_pwdn = c.pin_reset = c.pin_xclk = -1;
    c.pin_sccb_sda = c.pin_sccb_scl = -1;
    c.sccb_i2c_port = bus.getPort();
    c.pin_d0 = 39; c.pin_d1 = 40; c.pin_d2 = 41; c.pin_d3 = 42;
    c.pin_d4 = 15; c.pin_d5 = 16; c.pin_d6 = 48; c.pin_d7 = 47;
    c.pin_vsync = 46; c.pin_href = 38; c.pin_pclk = 45;
    c.xclk_freq_hz = 20000000;
    c.ledc_timer = LEDC_TIMER_0;
    c.ledc_channel = LEDC_CHANNEL_0;
    c.pixel_format = PIXFORMAT_RGB565;
    c.frame_size = FRAMESIZE_QVGA;
    c.fb_count = 1;
    c.fb_location = CAMERA_FB_IN_PSRAM;
    c.grab_mode = CAMERA_GRAB_WHEN_EMPTY;
    const esp_err_t result = esp_camera_init(&c);
    Serial.printf("Camera init: %s\n", esp_err_to_name(result));
    return result == ESP_OK;
}

void endCamera(bool initialized) {
    std::lock_guard<std::mutex> guard(busLock);
    if (initialized) esp_camera_deinit();
    M5.In_I2C.bitOff(kExpander, 0x03, kCameraReset, kCameraBusClock);
    cameraState = "idle";
}

void cameraTask(void*) {
    for (;;) {
        const uint32_t epoch = session.load();
        if (!(epoch & 1)) {
            delay(40);
            continue;
        }
        cameraState = "starting";
        if (!beginCamera()) {
            cameraState = "camera unavailable";
            while (session.load() == epoch) delay(50);
            endCamera(false);
            continue;
        }
        cameraState = "ready";
        while (session.load() == epoch) {
            camera_fb_t* frame = esp_camera_fb_get();
            if (frame) {
                uint8_t* jpeg = nullptr;
                size_t bytes = 0;
                if (frame2jpg(frame, 58, &jpeg, &bytes) && bytes && bytes <= kJpegLimit) {
                    std::lock_guard<std::mutex> guard(videoLock);
                    if (session.load() == epoch) {
                        std::memcpy(outgoing.data, jpeg, bytes);
                        outgoing.length = bytes;
                        ++capturedFrames;
                    }
                }
                free(jpeg);
                esp_camera_fb_return(frame);
            }
            delay(180);
        }
        endCamera(true);
    }
}

// Reject oversized or unsupported image dimensions before calling the LCD decoder.
bool validJpeg(const uint8_t* data, size_t bytes) {
    if (bytes < 4 || data[0] != 0xff || data[1] != 0xd8 ||
        data[bytes - 2] != 0xff || data[bytes - 1] != 0xd9) return false;
    size_t pos = 2;
    while (pos + 4 <= bytes && data[pos++] == 0xff) {
        uint8_t marker = data[pos++];
        if (marker == 0xff) { --pos; continue; }
        if (marker == 0xda || marker == 0xd9) return false;
        size_t length = (size_t(data[pos]) << 8) | data[pos + 1];
        if (length < 2 || length > bytes - pos) return false;
        if (marker == 0xc0 && length >= 8) {
            const int height = (int(data[pos + 3]) << 8) | data[pos + 4];
            const int width = (int(data[pos + 5]) << 8) | data[pos + 6];
            return width > 0 && width <= 320 && height > 0 && height <= 208;
        }
        pos += length;
    }
    return false;
}
}

namespace CallMedia {
bool begin() {
    logCameraProbe("at boot");
    outgoing.data = static_cast<uint8_t*>(heap_caps_malloc(kJpegLimit, MALLOC_CAP_SPIRAM));
    incoming.data = static_cast<uint8_t*>(heap_caps_malloc(kJpegLimit, MALLOC_CAP_SPIRAM));
    displayFrame = static_cast<uint8_t*>(heap_caps_malloc(kJpegLimit, MALLOC_CAP_SPIRAM));
    microphone = xQueueCreate(6, sizeof(AudioBlock));
    speaker = xQueueCreate(6, sizeof(AudioBlock));
    return outgoing.data && incoming.data && displayFrame && microphone && speaker && beginAudio() &&
           xTaskCreate(audioTask, "call-audio", 4096, nullptr, 3, nullptr) == pdPASS &&
           xTaskCreate(cameraTask, "call-camera", 8192, nullptr, 1, nullptr) == pdPASS;
}

void updateBoard() {
    std::lock_guard<std::mutex> guard(busLock);
    M5.update();
}

void setActive(bool active) {
    std::lock_guard<std::mutex> guard(videoLock);
    if (bool(session.load() & 1) != active) ++session;
    xQueueReset(microphone);
    xQueueReset(speaker);
    outgoing.length = incoming.length = 0;
    capturedFrames = receivedFrames = capturedAudio = receivedAudio = 0;
    microphonePeak = 0;
}

const char* cameraStatus() { return cameraState.load(); }

size_t readAudio(uint8_t* buffer) {
    AudioBlock block;
    size_t size = 0;
    while (size < kAudioPacket && xQueueReceive(microphone, &block, 0) == pdTRUE) {
        std::memcpy(buffer + size, &block, sizeof(block));
        size += sizeof(block);
    }
    return size;
}

void writeAudio(const uint8_t* data, size_t bytes) {
    for (size_t i = 0; i + sizeof(AudioBlock) <= bytes; i += sizeof(AudioBlock)) {
        xQueueSend(speaker, data + i, 0);
    }
}

size_t readVideo(uint8_t* buffer) {
    std::lock_guard<std::mutex> guard(videoLock);
    std::memcpy(buffer, outgoing.data, outgoing.length);
    return outgoing.length;
}

bool writeVideo(const uint8_t* data, size_t bytes) {
    if (bytes > kJpegLimit || !validJpeg(data, bytes)) return false;
    std::lock_guard<std::mutex> guard(videoLock);
    std::memcpy(incoming.data, data, bytes);
    incoming.length = bytes;
    ++receivedFrames;
    return true;
}

void showRemoteVideo() {
    size_t bytes;
    {
        std::lock_guard<std::mutex> guard(videoLock);
        bytes = incoming.length;
        if (bytes) std::memcpy(displayFrame, incoming.data, bytes);
        incoming.length = 0;
    }
    if (bytes) M5.Display.drawJpg(displayFrame, bytes, 0, 0, 320, 208);
}

void logStats() {
    static uint32_t lastReport = 0;
    if (millis() - lastReport < 2000) return;
    lastReport = millis();
    Serial.printf("Call media: camera=%lu phone_video=%lu mic=%lu speaker=%lu mic_peak=%d\n",
                  static_cast<unsigned long>(capturedFrames.load()),
                  static_cast<unsigned long>(receivedFrames.load()),
                  static_cast<unsigned long>(capturedAudio.load()),
                  static_cast<unsigned long>(receivedAudio.load()), microphonePeak.load());
}
}
