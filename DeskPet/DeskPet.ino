#include <CoreS3AppMenu.h>
#include <M5Unified.h>
#include "DeskPetNetwork.h"
#include "VoiceRepeat.h"
#include "VoiceTodo.h"

namespace {

constexpr uint32_t kSleepAfterMs = 12000;
constexpr uint32_t kDisplayTimeoutMs = 30000;
constexpr uint8_t kDisplayBrightness = 100;
constexpr uint8_t kStandbyBrightness = 1;
constexpr uint32_t kBlinkMs = 140;
constexpr uint32_t kHappyMs = 650;
constexpr uint32_t kDizzyMs = 1800;
constexpr int kChirpChannel = 0;

// LTR-553ALS-WA proximity registers on the CoreS3 internal I2C bus.
constexpr uint8_t kProximityAddress = 0x23;
constexpr uint32_t kSensorBusHz = 100000;
constexpr uint8_t kPsControl = 0x81;
constexpr uint8_t kPsLed = 0x82;
constexpr uint8_t kPsPulses = 0x83;
constexpr uint8_t kPsRate = 0x84;
constexpr uint8_t kPsStatus = 0x8C;
constexpr uint8_t kPsData = 0x8D;
constexpr int kNearOnDelta = 35;
constexpr int kNearOffDelta = 18;
constexpr uint32_t kFaceColor = 0x142539U;
constexpr uint32_t kBackground = 0x0B1422U;
constexpr uint32_t kBatteryReadIntervalMs = 5000;
// AXP2101 PMU status 1 reports battery presence and USB input independently.
constexpr uint8_t kPowerAddress = 0x34;
constexpr uint8_t kPowerStatus = 0x00;
constexpr uint8_t kBatteryPresent = 1 << 3;
constexpr uint8_t kUsbInputGood = 1 << 5;
constexpr int kTabsY = 201;
constexpr int kPetTabEnd = 110;
constexpr int kVoiceTabEnd = 210;
constexpr uint32_t kWifiSetupHoldMs = 2500;
constexpr int kMenuX = 16;
constexpr int kMenuY = 12;
constexpr int kMenuWidth = 76;
constexpr int kMenuHeight = 32;

enum class Face { Awake, Blink, Asleep, Happy, Dizzy };
enum class App { Pet, Voice, Repeat };

M5Canvas canvas(&M5.Display);
VoiceTodo voiceTodo;
VoiceRepeat voiceRepeat;
App activeApp = App::Pet;
bool networkStarted = false;
bool hasCanvas = false;
bool displayDimmed = false;
bool displayNeedsRedraw = false;
bool ignoreWakeTouch = false;
bool menuAvailable = false;
bool menuFailed = false;
uint32_t wifiHoldStarted = 0;
uint32_t lastDisplayActivity = 0;
bool hasProximity = false;
bool hasImu = false;
int batteryLevel = -1;
bool batteryCharging = false;
bool batteryUsbOnly = false;
uint32_t lastBatteryRead = 0;
bool handNear = false;
uint8_t calibrationSamples = 0;
uint8_t proximityVotes = 0;
int proximityBaseline = 2047;
uint32_t lastProximityRead = 0;
uint32_t lastMotionRead = 0;
uint32_t lastShakePeak = 0;
bool shakePeakPending = false;

uint32_t lastActivity = 0;
uint32_t blinkStarted = 0;
uint32_t blinkAfter = 2400;
bool blinking = false;
bool happy = false;
bool dizzy = false;
uint32_t tappedAt = 0;
uint32_t dizzyAt = 0;
bool chirpPending = false;

bool beginProximity() {
    // Configure 40 kHz, 100% duty, 100 mA, four pulses, and a 50 ms sample period.
    auto& bus = M5.In_I2C;
    return bus.writeRegister8(kProximityAddress, kPsControl, 0, kSensorBusHz) &&
           bus.writeRegister8(kProximityAddress, kPsLed, 0x3C, kSensorBusHz) &&
           bus.writeRegister8(kProximityAddress, kPsPulses, 4, kSensorBusHz) &&
           bus.writeRegister8(kProximityAddress, kPsRate, 0, kSensorBusHz) &&
           bus.writeRegister8(kProximityAddress, kPsControl, 0x22, kSensorBusHz);
}

void updateProximity(uint32_t now) {
    if (!hasProximity || now - lastProximityRead < 55) return;
    lastProximityRead = now;

    auto& bus = M5.In_I2C;
    uint8_t status;
    uint8_t sample[2];
    if (!bus.readRegister(kProximityAddress, kPsStatus, &status, 1, kSensorBusHz)) {
        proximityVotes = 0;
        handNear = false;
        return;
    }
    if (!(status & 0x01)) return;
    if (!bus.readRegister(kProximityAddress, kPsData, sample, sizeof(sample), kSensorBusHz)) {
        proximityVotes = 0;
        return;
    }
    // Treat a saturated reading as the maximum reflected signal.
    const int raw = (sample[1] & 0x80) ? 2047 : ((sample[1] & 0x07) << 8) | sample[0];
    if (calibrationSamples < 12) {
        proximityBaseline = min(proximityBaseline, raw);
        if (++calibrationSamples == 12) {
            Serial.printf("Proximity baseline: %d\n", proximityBaseline);
        }
        return;
    }

    if (!handNear) proximityBaseline = min(proximityBaseline, raw);
    const int delta = raw - proximityBaseline;
    const bool nearNow = handNear ? delta >= kNearOffDelta : delta >= kNearOnDelta;
    if (nearNow == handNear) {
        proximityVotes = 0;
    } else if (++proximityVotes == 2) {
        handNear = nearNow;
        proximityVotes = 0;
        Serial.printf("Proximity: %s (raw %d, delta %d)\n", handNear ? "near" : "far", raw, delta);
    }
    if (handNear) lastActivity = now;
}

void updateMotion(uint32_t now) {
    if (!hasImu || now - lastMotionRead < 20) return;
    lastMotionRead = now;

    float x, y, z;
    if (!M5.Imu.getAccel(&x, &y, &z)) return;
    // Acceleration magnitude stays near 1 g when the board is slowly tilted.
    const float gSquared = x * x + y * y + z * z;
    if (gSquared >= 0.70f * 0.70f && gSquared <= 1.30f * 1.30f) return;
    if (shakePeakPending && now - lastShakePeak <= 160) {
        if (!dizzy) Serial.println("Shake detected");
        dizzy = true;
        dizzyAt = now;
        lastActivity = now;
        shakePeakPending = false;
    } else {
        lastShakePeak = now;
        shakePeakPending = true;
    }
}

bool voiceHasUnsavedRecording() {
    using Status = VoiceTodo::Status;
    const auto status = voiceTodo.status();
    return voiceTodo.capturing() || status == Status::Sending ||
           status == Status::Retry || status == Status::NeedsService;
}

bool audioBusy() {
    return voiceRepeat.busy() || voiceTodo.capturing() || voiceTodo.status() == VoiceTodo::Status::Sending;
}

void updateTouch(uint32_t now) {
    const auto& touch = M5.Touch.getDetail();
    if (menuAvailable && touch.wasPressed() &&
        touch.x >= kMenuX && touch.x < kMenuX + kMenuWidth &&
        touch.y >= kMenuY && touch.y < kMenuY + kMenuHeight) {
        if (!voiceHasUnsavedRecording() && !voiceRepeat.busy()) {
            const auto error = CoreS3AppMenu::open(CoreS3AppMenu::App::Menu);
            Serial.printf("Return to menu: %s\n", esp_err_to_name(error));
            menuFailed = true;
            displayNeedsRedraw = true;
        }
    } else if (touch.wasPressed() && touch.y >= kTabsY) {
        const App selected = touch.x < kPetTabEnd ? App::Pet : touch.x < kVoiceTabEnd ? App::Voice : App::Repeat;
        if (selected != activeApp && !voiceTodo.capturing() && !voiceRepeat.busy()) {
            activeApp = selected;
            lastActivity = now;
            blinkStarted = now;
            blinking = false;
        }
    } else if (touch.wasPressed() && activeApp == App::Voice && touch.y < kTabsY && networkStarted) {
        chirpPending = false;
        voiceTodo.press(touch.x >= 160);
    } else if (touch.wasPressed() && activeApp == App::Repeat) {
        chirpPending = false;
        voiceRepeat.press();
    } else if (touch.wasPressed() && activeApp == App::Pet) {
        lastActivity = now;
        tappedAt = now;
        happy = true;
        chirpPending = M5.Speaker.tone(940, 65, kChirpChannel);
    }
    if (chirpPending && now - tappedAt >= 75) {
        M5.Speaker.tone(1480, 105, kChirpChannel);
        chirpPending = false;
    }
    voiceTodo.update(activeApp == App::Voice && touch.isPressed());
    voiceRepeat.update(activeApp == App::Repeat && touch.isPressed());
}

void updateDisplayPower(uint32_t now, bool touchPressed, bool approached) {
    if (touchPressed || approached || audioBusy()) lastDisplayActivity = now;

    if (displayDimmed) {
        if (!touchPressed && !approached) return;
        M5.Display.setBrightness(kDisplayBrightness);
        displayDimmed = false;
        displayNeedsRedraw = true;
        ignoreWakeTouch = touchPressed;
        lastActivity = now;
        blinkStarted = now;
        blinking = false;
        Serial.println("Display: awake");
    } else if (now - lastDisplayActivity >= kDisplayTimeoutMs) {
        // CoreS3 brightness zero switches the LCD backlight rail off.
        M5.Display.setBrightness(kStandbyBrightness);
        displayDimmed = true;
        Serial.println("Display: dimmed");
    }
}

Face currentFace(uint32_t now) {
    if (dizzy && now - dizzyAt >= kDizzyMs) dizzy = false;
    if (happy && now - tappedAt >= kHappyMs) happy = false;
    const bool asleep = now - lastActivity >= kSleepAfterMs;
    if (dizzy || happy || asleep) {
        // Keep eyes open for a moment after an interaction or waking up.
        blinking = false;
        blinkStarted = now;
        if (dizzy) return Face::Dizzy;
        if (happy) return Face::Happy;
        return Face::Asleep;
    }

    const uint32_t sinceBlink = now - blinkStarted;
    if (blinking && sinceBlink >= kBlinkMs) blinking = false;
    if (sinceBlink >= blinkAfter) {
        blinking = true;
        blinkStarted = now;
        blinkAfter = random(2100, 4800);
    }
    return blinking ? Face::Blink : Face::Awake;
}

void drawEye(lgfx::LovyanGFX& screen, int x, int y, Face face, uint32_t color) {
    switch (face) {
        case Face::Asleep:
            screen.fillEllipse(x, y, 26, 13, color);
            screen.fillEllipse(x, y - 6, 26, 14, kFaceColor);
            break;
        case Face::Blink:
            screen.fillRoundRect(x - 24, y - 3, 48, 6, 3, color);
            break;
        case Face::Happy:
            screen.fillEllipse(x, y, 28, 21, color);
            screen.fillEllipse(x, y + 9, 26, 17, kFaceColor);
            screen.fillRect(x - 28, y + 3, 57, 22, kFaceColor);
            break;
        case Face::Dizzy:
            screen.fillEllipse(x, y, 26, 31, color);
            screen.drawLine(x - 10, y - 11, x + 10, y + 11, kFaceColor);
            screen.drawLine(x - 10, y + 11, x + 10, y - 11, kFaceColor);
            break;
        case Face::Awake:
            screen.fillRoundRect(x - 25, y - 35, 50, 70, 23, color);
            screen.fillCircle(x + 4, y + 3, 13, kFaceColor);
            screen.fillCircle(x + 8, y - 3, 4, 0xFFFFFFU);
            break;
    }
}

void drawFace(lgfx::LovyanGFX& screen, Face face, uint8_t phase) {
    uint32_t accent = 0x9CF2D2U;
    if (face == Face::Asleep) accent = 0x8399B4U;
    if (face == Face::Dizzy) accent = 0xFFD085U;

    screen.fillScreen(kBackground);
    screen.fillRoundRect(16, 12, 288, 178, 41, 0x27465AU);
    screen.fillRoundRect(19, 15, 282, 172, 38, kFaceColor);

    const int sway = face == Face::Dizzy ? (phase ? 8 : -8) : 0;
    drawEye(screen, 106 + sway, 104, face, accent);
    drawEye(screen, 214 + sway, 104, face, accent);

    if (face == Face::Dizzy) {
        const int x = 160 + sway;
        screen.fillTriangle(x, 46, x - 7, 58, x + 7, 58, accent);
        screen.fillTriangle(x, 70, x - 7, 58, x + 7, 58, accent);
        screen.drawEllipse(x, 153, 10, 12, accent);
    } else if (face == Face::Asleep) {
        screen.drawEllipse(160, 150, 5, 7, accent);
    } else {
        screen.fillEllipse(78, 144, 13, 5, 0xBD7185U);
        screen.fillEllipse(242, 144, 13, 5, 0xBD7185U);
        screen.fillEllipse(160, 151, 15, face == Face::Happy ? 13 : 8, accent);
        screen.fillRect(143, 135, 34, 16, kFaceColor);
    }
}

void drawTabs(lgfx::LovyanGFX& screen) {
    screen.setFont(&fonts::Font0);
    screen.setTextSize(2);
    screen.setTextColor(0xE6F0FAU);
    screen.fillRoundRect(16, kTabsY, 88, 32, 10, activeApp == App::Pet ? 0x28554EU : kFaceColor);
    screen.fillRoundRect(116, kTabsY, 88, 32, 10, activeApp == App::Voice ? 0x28554EU : kFaceColor);
    screen.fillRoundRect(216, kTabsY, 88, 32, 10, activeApp == App::Repeat ? 0x28554EU : kFaceColor);
    screen.drawCenterString("PET", 60, 209);
    screen.drawCenterString("VOICE", 160, 209);
    screen.drawCenterString("REPEAT", 260, 209);
}

void drawMenuButton(lgfx::LovyanGFX& screen, bool locked) {
    screen.setFont(&fonts::Font0);
    screen.setTextSize(1);
    screen.setTextColor(locked ? 0x95A8B8U : 0xE6F0FAU);
    screen.fillRoundRect(kMenuX, kMenuY, kMenuWidth, kMenuHeight, 8, locked ? kFaceColor : 0x27465AU);
    screen.drawCenterString(menuFailed ? "Menu error" : "Menu", kMenuX + kMenuWidth / 2, kMenuY + 12);
}

void readBattery(uint32_t now) {
    static bool reported = false;
    lastBatteryRead = now;
    uint8_t powerStatus = 0;
    const bool statusRead = M5.In_I2C.readRegister(kPowerAddress, kPowerStatus, &powerStatus, 1, kSensorBusHz);
    const bool present = statusRead ? (powerStatus & kBatteryPresent) != 0 : M5.Power.getBatteryVoltage() > 0;
    const int level = present ? M5.Power.getBatteryLevel() : -1;
    const int nextLevel = level >= 0 && level <= 100 ? level : -1;
    const bool charging = present && M5.Power.isCharging() == m5::Power_Class::is_charging;
    const bool usbOnly = statusRead && !present && (powerStatus & kUsbInputGood) != 0;
    if (!reported || nextLevel != batteryLevel || charging != batteryCharging || usbOnly != batteryUsbOnly) {
        Serial.printf("Battery: %d%%, charging: %s, source: %s\n", nextLevel, charging ? "yes" : "no",
                      usbOnly ? "USB only" : present ? "battery detected" : "unknown");
        reported = true;
    }
    batteryLevel = nextLevel;
    batteryCharging = charging;
    batteryUsbOnly = usbOnly;
}

void drawBattery(lgfx::LovyanGFX& screen) {
    const uint32_t color = batteryCharging ? 0x9CF2D2U : (batteryLevel >= 0 && batteryLevel <= 15 ? 0xFFA795U : 0xC2D5E5U);
    screen.fillRoundRect(246, 12, 62, 20, 6, kBackground);
    screen.drawRoundRect(251, 17, 16, 10, 2, color);
    screen.fillRect(267, 20, 2, 4, color);
    if (batteryLevel > 0) {
        const int width = (12 * batteryLevel + 99) / 100;
        screen.fillRect(253, 19, width, 6, color);
    }

    char text[6] = "--";
    if (batteryLevel >= 0) snprintf(text, sizeof(text), "%d%%", batteryLevel);
    screen.setFont(&fonts::Font0);
    screen.setTextDatum(lgfx::textdatum_t::top_left);
    screen.setTextSize(1);
    screen.setTextColor(color);
    screen.drawString(batteryUsbOnly ? "USB" : text, 273, 18);
}

void drawVoice(lgfx::LovyanGFX& screen, DeskPetNetwork::Link link) {
    using Link = DeskPetNetwork::Link;
    using Status = VoiceTodo::Status;
    const Status status = voiceTodo.status();
    const char* label = "Hold to speak";
    const char* hint = "Release to save a local todo";
    uint32_t accent = 0x9CF2D2U;
    switch (status) {
        case Status::Ready:
            if (!networkStarted) {
                label = "Wi-Fi unavailable";
                hint = "Restart CoreS3";
            } else if (link != Link::Online) {
                if (link == Link::Joining) label = "Joining Wi-Fi";
                else if (link == Link::MacUnavailable) label = "Finding Mac";
                else label = "Mac offline";
                hint = "Hold PET to set up Wi-Fi";
                accent = 0xFFD085U;
            }
            break;
        case Status::Recording: label = "Recording"; hint = "Release to send (12s max)"; accent = 0xFFA795U; break;
        case Status::Finishing: label = "Finishing recording"; hint = ""; break;
        case Status::Sending: label = "Saving on Mac"; hint = "Sending and transcribing"; break;
        case Status::Saved: label = "Saved"; hint = "Hold to record another todo"; break;
        case Status::Retry: label = "Could not save"; hint = "Retry or discard this recording"; accent = 0xFFA795U; break;
        case Status::NeedsService: label = "Start voice on Mac"; hint = "Retry or discard this recording"; accent = 0xFFA795U; break;
        case Status::NoSpeech: label = "No speech found"; hint = "Hold to try again"; accent = 0xFFA795U; break;
        case Status::TooShort: label = "Too short"; hint = "Hold while you speak"; accent = 0xFFA795U; break;
        case Status::Unavailable: label = "Mic unavailable"; hint = "Hold to try again"; accent = 0xFFA795U; break;
    }

    screen.fillScreen(kBackground);
    screen.fillRoundRect(12, 12, 296, 178, 16, kFaceColor);
    screen.setFont(&fonts::Font0);
    screen.setTextSize(1);
    screen.setTextColor(0xA7BDD1U);
    screen.drawCenterString("VOICE TODO", 160, 25);
    screen.fillRoundRect(151, 51, 18, 27, 8, accent);
    screen.drawLine(160, 79, 160, 88, accent);
    screen.drawLine(152, 88, 168, 88, accent);
    screen.setTextColor(accent);
    screen.setTextSize(2);
    screen.drawCenterString(label, 160, 103);
    screen.setTextSize(1);
    screen.drawCenterString(hint, 160, 132);
    if (status == Status::Retry || status == Status::NeedsService) {
        screen.fillRoundRect(24, 149, 128, 28, 8, 0x28554EU);
        screen.fillRoundRect(168, 149, 128, 28, 8, 0x27465AU);
        screen.setTextColor(0xE6F0FAU);
        screen.drawCenterString("Retry", 88, 159);
        screen.drawCenterString("Discard", 232, 159);
    }
}

void drawRepeat(lgfx::LovyanGFX& screen, VoiceRepeat::Status status) {
    using Status = VoiceRepeat::Status;
    const char* label = "Hold to speak";
    const char* hint = "Release to hear it back (8s max)";
    uint32_t accent = 0x9CF2D2U;
    switch (status) {
        case Status::Ready: break;
        case Status::Recording: label = "Recording"; hint = "Release to play"; accent = 0xFFA795U; break;
        case Status::Finishing: label = "Getting audio ready"; hint = ""; break;
        case Status::Playing: label = "Playing"; hint = ""; break;
        case Status::TooShort: label = "Too short"; hint = "Hold while you speak"; break;
        case Status::Unavailable: label = "Audio unavailable"; hint = "Hold to try again"; accent = 0xFFA795U; break;
    }
    screen.fillScreen(kBackground);
    screen.fillRoundRect(12, 12, 296, 178, 16, kFaceColor);
    screen.setFont(&fonts::Font0);
    screen.setTextSize(1);
    screen.setTextColor(0xA7BDD1U);
    screen.drawCenterString("VOICE REPEAT", 160, 25);
    screen.setTextSize(2);
    screen.setTextColor(accent);
    screen.drawCenterString(label, 160, 89);
    screen.setTextSize(1);
    screen.drawCenterString(hint, 160, 123);
}

void render(Face face, uint8_t phase) {
    static bool drawn = false;
    static App previousApp = App::Pet;
    static Face previousFace = Face::Awake;
    static uint8_t previousPhase = 0;
    static auto previousVoice = VoiceTodo::Status::Ready;
    static auto previousRepeat = VoiceRepeat::Status::Ready;
    static auto previousLink = DeskPetNetwork::Link::Joining;
    static int previousBatteryLevel = -1;
    static bool previousBatteryCharging = false;
    static bool previousUsbOnly = false;
    static bool previousMenuLocked = false;
    const auto voice = voiceTodo.status();
    const auto repeat = voiceRepeat.status();
    const auto link = DeskPetNetwork::link();
    const bool menuLocked = menuAvailable && (voiceHasUnsavedRecording() || voiceRepeat.busy());
    const bool voiceUnchanged = activeApp != App::Voice || (voice == previousVoice && link == previousLink);
    if (drawn && !displayNeedsRedraw && activeApp == previousApp && face == previousFace && phase == previousPhase &&
        voiceUnchanged && repeat == previousRepeat && previousMenuLocked == menuLocked &&
        batteryLevel == previousBatteryLevel && batteryCharging == previousBatteryCharging &&
        batteryUsbOnly == previousUsbOnly) return;

    auto& screen = hasCanvas ? static_cast<lgfx::LovyanGFX&>(canvas) : M5.Display;
    screen.startWrite();
    if (activeApp == App::Pet) drawFace(screen, face, phase);
    else if (activeApp == App::Voice) drawVoice(screen, link);
    else drawRepeat(screen, repeat);
    drawTabs(screen);
    drawBattery(screen);
    if (menuAvailable) drawMenuButton(screen, menuLocked);
    screen.endWrite();
    if (hasCanvas) canvas.pushSprite(0, 0);
    drawn = true;
    displayNeedsRedraw = false;
    previousApp = activeApp;
    previousFace = face;
    previousPhase = phase;
    previousVoice = voice;
    previousRepeat = repeat;
    previousLink = link;
    previousBatteryLevel = batteryLevel;
    previousBatteryCharging = batteryCharging;
    previousUsbOnly = batteryUsbOnly;
    previousMenuLocked = menuLocked;
}

bool handleWifiSetup(uint32_t now) {
    using DeskPetNetwork::Setup;
    const auto touch = M5.Touch.getDetail();
    static Setup previous = Setup::Closed;
    static bool mayClose = false;
    char password[11], ssid[23];
    const Setup state = DeskPetNetwork::setupInfo(password, ssid);
    if (state != Setup::Closed) {
        if (state != previous) {
            M5.Display.setBrightness(kDisplayBrightness);
            displayDimmed = false;
            M5.Display.fillScreen(kBackground);
            M5.Display.setFont(&fonts::Font0);
            M5.Display.setTextColor(0xE6F0FAU);
            M5.Display.setTextSize(2);
            M5.Display.drawCenterString("Wi-Fi setup", 160, 22);
            if (state == Setup::Ready) {
                M5.Display.drawCenterString(ssid, 160, 68);
                char key[24];
                snprintf(key, sizeof(key), "Password %s", password);
                M5.Display.drawCenterString(key, 160, 105);
                M5.Display.drawCenterString("http://192.168.4.1", 160, 144);
            } else {
                M5.Display.drawCenterString(state == Setup::Starting ? "Starting hotspot" : "Hotspot unavailable", 160, 100);
            }
            M5.Display.drawCenterString("Tap to exit", 160, 198);
        }
        if (!touch.isPressed()) mayClose = true;
        if (mayClose && touch.wasPressed()) DeskPetNetwork::closeSetup();
        previous = state;
        return true;
    }
    if (previous != Setup::Closed) {
        previous = Setup::Closed;
        mayClose = false;
        lastDisplayActivity = now;
        displayNeedsRedraw = true;
        ignoreWakeTouch = touch.isPressed();
    }
    const bool holdingPet = touch.isPressed() && touch.y >= kTabsY && touch.x < kPetTabEnd && !audioBusy() && networkStarted;
    if (!holdingPet) wifiHoldStarted = 0;
    else if (!wifiHoldStarted) wifiHoldStarted = now;
    else if (now - wifiHoldStarted >= kWifiSetupHoldMs) {
        wifiHoldStarted = 0;
        DeskPetNetwork::openSetup();
        return true;
    }
    return false;
}

}  // namespace

void setup() {
    Serial.begin(115200);
    M5.begin(M5.config());
    if (M5.Display.width() < M5.Display.height()) M5.Display.setRotation(1);
    M5.Display.setBrightness(kDisplayBrightness);
    M5.Speaker.setVolume(80);
    menuAvailable = CoreS3AppMenu::available(CoreS3AppMenu::App::Menu);

    canvas.setColorDepth(16);
    canvas.setPsram(true);
    hasCanvas = canvas.createSprite(320, 240) != nullptr;
    hasImu = M5.Imu.isEnabled();
    hasProximity = beginProximity();
    networkStarted = DeskPetNetwork::begin();
    Serial.printf("DeskPet ready | IMU %s | proximity %s | speaker %s\n",
                  hasImu ? "OK" : "unavailable", hasProximity ? "OK" : "unavailable",
                  M5.Speaker.isEnabled() ? "OK" : "unavailable");
    Serial.printf("Display: initialized %d x %d\n", static_cast<int>(M5.Display.width()),
                  static_cast<int>(M5.Display.height()));
    lastActivity = blinkStarted = lastProximityRead = millis();
    lastDisplayActivity = lastActivity;
    readBattery(lastActivity);
    render(Face::Awake, 0);
}

void loop() {
    M5.update();
    const uint32_t now = millis();
    if (handleWifiSetup(now)) {
        delay(20);
        return;
    }
    const bool wasNear = handNear;
    updateProximity(now);
    const bool touchPressed = M5.Touch.getDetail().isPressed();
    updateDisplayPower(now, touchPressed, !wasNear && handNear);
    if (displayDimmed) {
        delay(20);
        return;
    }

    if (!touchPressed) ignoreWakeTouch = false;
    if (!ignoreWakeTouch) updateTouch(now);
    if (now - lastBatteryRead >= kBatteryReadIntervalMs) readBattery(now);
    updateMotion(now);
    if (activeApp == App::Pet) {
        const Face face = currentFace(now);
        render(face, face == Face::Dizzy ? (now / 120) % 2 : 0);
    } else {
        render(Face::Awake, 0);
    }
    delay(5);
}
