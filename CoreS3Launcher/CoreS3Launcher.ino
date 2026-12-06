#include <CoreS3AppMenu.h>
#include <M5Unified.h>

namespace {
using CoreS3AppMenu::App;
constexpr uint32_t kBackground = 0x101C23;
constexpr int kLeft = 20;
constexpr int kWidth = 280;
constexpr int kHeight = 54;

struct Entry {
    App app;
    const char* title;
    int y;
};

constexpr Entry kEntries[] = {
    {App::DeskPet, "桌宠 / 语音待办", 62},
    {App::VideoCall, "视频通话", 130},
};

uint32_t startedAt;
bool armed = false;

void draw(const char* status) {
    auto& screen = M5.Display;
    screen.fillScreen(kBackground);
    screen.setTextSize(1);
    screen.setTextColor(0xE6F0FAU);
    screen.setFont(&fonts::efontCN_24);
    screen.drawCenterString("应用目录", 160, 16);
    for (const auto& entry : kEntries) {
        const bool available = CoreS3AppMenu::available(entry.app);
        screen.fillRoundRect(kLeft, entry.y, kWidth, kHeight, 10, available ? 0x28554EU : 0x22303AU);
        screen.setTextColor(available ? 0xE6F0FAU : 0x95A8B8U);
        screen.drawCenterString(entry.title, 160, entry.y + 15);
    }
    screen.setFont(&fonts::efontCN_16);
    screen.setTextColor(0xA7BDD1U);
    screen.drawCenterString(status, 160, 208);
}
}

void setup() {
    Serial.begin(115200);
    auto config = M5.config();
    config.internal_mic = false;
    config.internal_spk = false;
    M5.begin(config);
    if (M5.Display.width() < M5.Display.height()) M5.Display.setRotation(1);
    M5.Display.setBrightness(100);
    draw("");
    startedAt = millis();
}

void loop() {
    M5.update();
    const auto touch = M5.Touch.getDetail();
    // Wait for a fresh tap even if the user keeps holding the previous app's button.
    if (millis() - startedAt >= 300 && !touch.isPressed()) armed = true;
    if (armed && touch.wasPressed() && touch.x >= kLeft && touch.x < kLeft + kWidth) {
        for (const auto& entry : kEntries) {
            if (touch.y < entry.y || touch.y >= entry.y + kHeight) continue;
            const esp_err_t error = CoreS3AppMenu::open(entry.app);
            Serial.printf("Application launch: %s\n", esp_err_to_name(error));
            draw(error == ESP_ERR_NOT_FOUND ? "应用未安装" : "启动失败，请重试");
            break;
        }
    }
    delay(20);
}
