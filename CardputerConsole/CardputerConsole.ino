#include <M5Cardputer.h>
#include <DeskPetBuildStatus.h>

#if __has_include("WifiSettings.h")
#include "WifiSettings.h"
#endif

namespace {

BuildMonitor monitor;
bool enterWasDown = false;
bool showingDetails = false;
constexpr uint32_t kBackground = 0x0C1624U;
constexpr uint32_t kPanel = 0x182738U;
constexpr uint32_t kMuted = 0xA8BDD2U;

void drawFrame() {
    auto& screen = M5Cardputer.Display;
    screen.fillScreen(kBackground);
    screen.setFont(&fonts::Font0);
    screen.setTextDatum(lgfx::textdatum_t::top_left);
    screen.setTextSize(1);
    screen.setTextColor(kMuted);
    screen.drawString("MAC BUILD", 12, 11);
    screen.fillRoundRect(8, 28, 224, 78, 8, kPanel);
}

void drawSummary() {
    using Status = BuildMonitor::Status;
    const char* label = "No build yet";
    const char* hint = "Run a build on the Mac";
    uint32_t accent = kMuted;
    switch (monitor.status()) {
        case Status::NotConfigured:
            label = "Set up Wi-Fi";
            hint = "See Wi-Fi setup in README";
            break;
        case Status::Connecting:
            label = "Connecting...";
            hint = "Checking the local service";
            break;
        case Status::Offline:
            label = "Mac offline";
            hint = "Reconnecting automatically";
            accent = 0xFFA795U;
            break;
        case Status::Waiting:
            break;
        case Status::Running:
            label = "Building";
            hint = "Waiting for the build result";
            accent = 0xFFD085U;
            break;
        case Status::Succeeded:
            label = "Build passed";
            hint = "Latest build succeeded";
            accent = 0x9CF2D2U;
            break;
        case Status::Failed:
            label = "Build failed";
            hint = "Enter: failure details";
            accent = 0xFFA795U;
            break;
    }

    auto& screen = M5Cardputer.Display;
    screen.fillCircle(23, 65, 4, accent);
    screen.setTextColor(accent);
    screen.setTextSize(2);
    screen.drawString(label, 34, 58);
    screen.setTextSize(1);
    screen.setTextColor(kMuted);
    screen.drawString(hint, 12, 117);
}

void drawDetails() {
    auto& screen = M5Cardputer.Display;
    screen.setTextColor(0xE8F0F8U);
    constexpr size_t columns = 36;  // Five rows fit the server's 176-byte diagnostic.
    const char* reason = monitor.reason();
    for (int y = 36; *reason; y += 13) {
        char row[columns + 1];
        size_t i = 0;
        while (i < columns && *reason) row[i++] = *reason++;
        row[i] = '\0';
        screen.drawString(row, 12, y);
    }
    screen.setTextColor(kMuted);
    screen.drawString("Enter: back", 12, 117);
}

void render() {
    auto& screen = M5Cardputer.Display;
    screen.startWrite();
    drawFrame();
    if (showingDetails) drawDetails();
    else drawSummary();
    screen.endWrite();
}

}  // namespace

void setup() {
    auto config = M5.config();
    config.internal_mic = false;
    config.internal_spk = false;
    M5Cardputer.begin(config, true);
    M5Cardputer.Display.setRotation(1);
    M5Cardputer.Display.setBrightness(100);
#if __has_include("WifiSettings.h")
    monitor.begin(kWifiSsid, kWifiPassword, kBuildStatusUrl, kBuildStatusToken);
#endif
    render();
}

void loop() {
    M5Cardputer.update();
    const uint32_t previousRevision = monitor.revision();
    monitor.update();
    const bool changed = previousRevision != monitor.revision();
    if (changed) showingDetails = false;

    const bool enterDown = M5Cardputer.Keyboard.keysState().enter;
    const bool toggle = enterDown && !enterWasDown && monitor.status() == BuildMonitor::Status::Failed;
    enterWasDown = enterDown;
    if (toggle) showingDetails = !showingDetails;
    if (changed || toggle) render();
    delay(5);
}
