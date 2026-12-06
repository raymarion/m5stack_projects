#include <CoreS3AppMenu.h>
#include <M5Unified.h>
#include <WiFi.h>
#include <esp_https_server.h>
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <cstring>
#include <mutex>
#include "CallMedia.h"
#include "CallPage.h"

#if __has_include("CallSettings.h")
#include "CallSettings.h"
#else
#include "CallSettings.example.h"
#endif
#if __has_include("TLSCredentials.h")
#include "TLSCredentials.h"
#else
constexpr char kCallCertificate[] = "";
constexpr char kCallKey[] = "";
#endif

namespace {
constexpr uint32_t kRingingTimeout = 30000;
constexpr uint32_t kPeerTimeout = 8000;
constexpr int kControlsY = 208;
constexpr int kMenuX = 84;
constexpr int kMenuY = 194;
constexpr int kMenuWidth = 152;
constexpr int kMenuHeight = 36;
enum class Phase { Idle, Ringing, Active };
std::mutex callLock;
Phase phase = Phase::Idle;
char pin[7]{};
char token[33]{};
uint32_t ringAt = 0, lastPeer = 0;
uint8_t* requestBuffer = nullptr;
uint8_t* replyBuffer = nullptr;
httpd_handle_t server = nullptr;
bool menuAvailable = false;
bool menuFailed = false;

void renewPin() {
    snprintf(pin, sizeof(pin), "%06lu", static_cast<unsigned long>(esp_random() % 1000000));
}

void resetCall() {
    if (phase == Phase::Active) CallMedia::setActive(false);
    phase = Phase::Idle;
    token[0] = 0;
    renewPin();
}

esp_err_t error(httpd_req_t* req, const char* status, const char* message) {
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_sendstr(req, message);
}

esp_err_t empty(httpd_req_t* req) {
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, nullptr, 0);
}

bool authorized(httpd_req_t* req) {
    char presented[33];
    return phase != Phase::Idle && httpd_req_get_hdr_value_str(req, "X-Call-Token", presented, sizeof(presented)) == ESP_OK &&
           std::strcmp(token, presented) == 0;
}

esp_err_t webpage(httpd_req_t* req) {
    const bool script = std::strcmp(req->uri, "/pcm.js") == 0;
    httpd_resp_set_type(req, script ? "application/javascript" : "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, script ? kPcmWorklet : kCallPage);
}

esp_err_t control(httpd_req_t* req) {
    std::lock_guard<std::mutex> guard(callLock);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (std::strcmp(req->uri, "/call") == 0) {
        if (phase != Phase::Idle) return error(req, "409 Conflict", "CoreS3 正忙");
        char presented[7];
        if (httpd_req_get_hdr_value_str(req, "X-Call-PIN", presented, sizeof(presented)) != ESP_OK ||
            std::strcmp(pin, presented) != 0) return error(req, "403 Forbidden", "通话码不正确");
        uint8_t secret[16];
        esp_fill_random(secret, sizeof(secret));
        for (size_t i = 0; i < sizeof(secret); ++i) snprintf(token + 2 * i, 3, "%02x", unsigned(secret[i]));
        lastPeer = ringAt = millis();
        phase = Phase::Ringing;
        return httpd_resp_sendstr(req, token);
    }
    if (!authorized(req)) return error(req, "403 Forbidden", "通话已结束或未授权");
    lastPeer = millis();
    if (std::strcmp(req->uri, "/hangup") == 0) {
        resetCall();
        return empty(req);
    }
    httpd_resp_set_type(req, "application/json");
    char body[100];
    snprintf(body, sizeof(body), "{\"state\":\"%s\",\"camera\":\"%s\"}",
             phase == Phase::Active ? "active" : "ringing", CallMedia::cameraStatus());
    return httpd_resp_sendstr(req, body);
}

esp_err_t exchange(httpd_req_t* req) {
    {
        std::lock_guard<std::mutex> guard(callLock);
        if (!authorized(req) || phase != Phase::Active) return error(req, "403 Forbidden", "请先在 CoreS3 接听");
    }
    const bool video = std::strcmp(req->uri, "/video") == 0;
    const size_t length = req->content_len;
    if (length > (video ? CallMedia::kJpegLimit : CallMedia::kAudioPacket) ||
        (!video && length % (CallMedia::kAudioSamples * sizeof(int16_t)))) {
        return error(req, "400 Bad Request", "媒体数据格式不正确");
    }
    for (size_t received = 0; received < length;) {
        int count = httpd_req_recv(req, reinterpret_cast<char*>(requestBuffer + received), length - received);
        if (count <= 0) return ESP_FAIL;
        received += count;
    }
    size_t reply;
    {
        std::lock_guard<std::mutex> guard(callLock);
        if (!authorized(req) || phase != Phase::Active) return error(req, "403 Forbidden", "通话已结束");
        lastPeer = millis();
        if (video) {
            if (length && !CallMedia::writeVideo(requestBuffer, length))
                return error(req, "400 Bad Request", "需要 320×208 以内的 JPEG");
            reply = CallMedia::readVideo(replyBuffer);
        } else {
            CallMedia::writeAudio(requestBuffer, length);
            reply = CallMedia::readAudio(replyBuffer);
        }
    }
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (!reply) return empty(req);
    httpd_resp_set_type(req, video ? "image/jpeg" : "application/octet-stream");
    return httpd_resp_send(req, reinterpret_cast<const char*>(replyBuffer), reply);
}

bool startServer() {
    requestBuffer = static_cast<uint8_t*>(heap_caps_malloc(CallMedia::kJpegLimit, MALLOC_CAP_SPIRAM));
    replyBuffer = static_cast<uint8_t*>(heap_caps_malloc(CallMedia::kJpegLimit, MALLOC_CAP_SPIRAM));
    if (!requestBuffer || !replyBuffer) return false;
    httpd_ssl_config_t config = HTTPD_SSL_CONFIG_DEFAULT();
    config.httpd.max_uri_handlers = 7;
    config.httpd.stack_size = 12288;
    config.httpd.recv_wait_timeout = 2;
    config.httpd.send_wait_timeout = 2;
    config.httpd.lru_purge_enable = true;
    config.servercert = reinterpret_cast<const uint8_t*>(kCallCertificate);
    config.servercert_len = sizeof(kCallCertificate);
    config.prvtkey_pem = reinterpret_cast<const uint8_t*>(kCallKey);
    config.prvtkey_len = sizeof(kCallKey);
    if (httpd_ssl_start(&server, &config) != ESP_OK) return false;
    const httpd_uri_t endpoints[] = {
        {"/", HTTP_GET, webpage, nullptr},
        {"/pcm.js", HTTP_GET, webpage, nullptr},
        {"/call", HTTP_POST, control, nullptr},
        {"/state", HTTP_GET, control, nullptr},
        {"/hangup", HTTP_POST, control, nullptr},
        {"/video", HTTP_POST, exchange, nullptr},
        {"/audio", HTTP_POST, exchange, nullptr},
    };
    for (const auto& endpoint : endpoints) {
        if (httpd_register_uri_handler(server, &endpoint) != ESP_OK) {
            httpd_ssl_stop(server);
            server = nullptr;
            return false;
        }
    }
    return true;
}

void line(const char* text, int y) {
    M5.Display.drawCenterString(text, 160, y);
}

void drawMenuButton() {
    if (!menuAvailable) return;
    M5.Display.fillRoundRect(kMenuX, kMenuY, kMenuWidth, kMenuHeight, 8, 0x27465AU);
    line(menuFailed ? "Menu error" : "Menu", kMenuY + 10);
}

void handleMenuTap(const m5::Touch_Class::touch_detail_t& touch) {
    if (!menuAvailable || !touch.wasPressed() ||
        touch.x < kMenuX || touch.x >= kMenuX + kMenuWidth ||
        touch.y < kMenuY || touch.y >= kMenuY + kMenuHeight) return;

    const auto error = CoreS3AppMenu::open(CoreS3AppMenu::App::Menu);
    Serial.printf("Return to menu: %s\n", esp_err_to_name(error));
    menuFailed = true;
    drawMenuButton();
}

void draw(Phase current, const char* code, IPAddress ip) {
    auto& screen = M5.Display;
    screen.fillScreen(0x101c23);
    if (current == Phase::Active) {
        line("Waiting for phone video", 84);
        screen.fillRect(0, kControlsY, 320, 32, 0x592b2b);
        line("Hang up", 216);
    } else if (current == Phase::Ringing) {
        line("Incoming call", 65);
        screen.fillRect(0, 174, 160, 66, 0x27664f);
        screen.fillRect(160, 174, 160, 66, 0x592b2b);
        screen.drawCenterString("Accept", 80, 195);
        screen.drawCenterString("Decline", 240, 195);
    } else {
        line("CoreS3 video call", 35);
        if (ip == IPAddress()) {
            line("Joining Wi-Fi", 96);
        } else {
            line(("https://" + ip.toString()).c_str(), 96);
            char label[24];
            snprintf(label, sizeof(label), "Call PIN: %s", code);
            line(label, 143);
        }
        drawMenuButton();
    }
}

bool ready = false;
}

void setup() {
    Serial.begin(115200);
    auto config = M5.config();
    config.internal_mic = false;
    config.internal_spk = false;
    M5.begin(config);
    if (M5.Display.width() < M5.Display.height()) M5.Display.setRotation(1);
    M5.Display.setBrightness(100);
    M5.Display.setFont(&fonts::Font0);
    M5.Display.setTextSize(2);
    M5.Display.setTextColor(TFT_WHITE);
    M5.Display.fillScreen(0x101c23);
    menuAvailable = CoreS3AppMenu::available(CoreS3AppMenu::App::Menu);
    drawMenuButton();
    if (!*kCallWifiSsid || !*kCallCertificate || !*kCallKey) {
        line("Set Wi-Fi and TLS", 100);
        Serial.println("Add local CallSettings.h and TLSCredentials.h; see README.");
        return;
    }
    if (!CallMedia::begin()) {
        line("Audio setup failed", 100);
        Serial.println("CoreS3 call media initialization failed.");
        return;
    }
    WiFi.persistent(false);
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(kCallWifiSsid, kCallWifiPassword);
    renewPin();
    if (!startServer()) {
        line("HTTPS setup failed", 100);
        return;
    }
    ready = true;
}

void loop() {
    CallMedia::updateBoard();
    const auto touch = M5.Touch.getDetail();
    if (!ready) {
        handleMenuTap(touch);
        delay(45);
        return;
    }
    const IPAddress ip = WiFi.status() == WL_CONNECTED ? WiFi.localIP() : IPAddress();
    static Phase previous = Phase::Active;
    Phase current;
    char code[7];
    {
        std::lock_guard<std::mutex> guard(callLock);
        const uint32_t now = millis();
        if (phase != Phase::Idle && (ip == IPAddress() || now - lastPeer >= kPeerTimeout ||
            (phase == Phase::Ringing && now - ringAt >= kRingingTimeout))) resetCall();
        if (touch.wasPressed() && phase == Phase::Ringing && touch.y >= 174) {
            if (touch.x < 160) {
                CallMedia::setActive(true);
                phase = Phase::Active;
                lastPeer = now;
            } else {
                resetCall();
            }
        } else if (touch.wasPressed() && phase == Phase::Active && touch.y >= kControlsY) {
            resetCall();
        } else if (phase == Phase::Idle && previous == Phase::Idle) {
            handleMenuTap(touch);
        }
        current = phase;
        std::memcpy(code, pin, sizeof(code));
    }
    static IPAddress previousIp;
    static char previousCode[7]{};
    if (current != previous || ip != previousIp || std::strcmp(code, previousCode)) {
        draw(current, code, ip);
        if (ip != previousIp && ip != IPAddress()) Serial.println("Call URL: https://" + ip.toString());
        previous = current;
        previousIp = ip;
        std::memcpy(previousCode, code, sizeof(code));
    }
    if (current == Phase::Active) {
        CallMedia::showRemoteVideo();
        CallMedia::logStats();
    }
    delay(18);
}
