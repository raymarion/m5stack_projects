#include "DeskPetNetwork.h"
#include "NetworkSettings.h"
#include "WifiProfiles.h"

#include <HTTPClient.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <atomic>
#include <esp_random.h>
#include <lwip/sockets.h>
#include <mbedtls/md.h>
#include <mutex>

namespace {
constexpr uint16_t kPort = 8765;
constexpr uint32_t kJoinTimeout = 10000;
constexpr uint32_t kProbeInterval = 3000;
constexpr uint32_t kHostTimeout = 12000;
constexpr uint32_t kPresenceInterval = 2000;
constexpr uint16_t kPresenceTimeout = 800;
constexpr uint32_t kSetupTimeout = 300000;
constexpr char kDiscover[] = "DESKPET-DISCOVER/1 ";
constexpr char kHost[] = "DESKPET-HOST/1 ";
constexpr char kHex[] = "0123456789abcdef";

using DeskPetNetwork::Link;
using DeskPetNetwork::Setup;

std::mutex connectionMutex;
String endpointUrl;
char endpointToken[129]{};
char boardId[20]{};
char setupSSID[23]{};
char setupPassword[11]{};
Setup setupState = Setup::Closed;
std::atomic<Link> linkState{Link::Joining};
enum class SetupCommand { None, Open, Close };
std::atomic<SetupCommand> setupCommand{SetupCommand::None};

void randomHex(char* output, size_t bytes) {
    for (size_t i = 0; i < bytes; ++i) {
        const uint8_t value = static_cast<uint8_t>(esp_random());
        output[2 * i] = kHex[value >> 4];
        output[2 * i + 1] = kHex[value & 15];
    }
    output[2 * bytes] = 0;
}

bool validToken(const char* token) {
    const size_t length = strlen(token);
    if (length < 16 || length > 128) return false;
    return strspn(token, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == length;
}

bool textFits(const String& value, size_t minLength, size_t maxLength) {
    return value.length() >= minLength && value.length() <= maxLength &&
           strlen(value.c_str()) == value.length();
}

bool validPassword(const String& password) {
    if (password.isEmpty()) return true;
    if (textFits(password, 8, 63)) return true;
    return textFits(password, 64, 64) &&
           strspn(password.c_str(), "0123456789abcdefABCDEF") == 64;
}

void publishEndpoint(const String& url, const char* token) {
    const std::lock_guard<std::mutex> lock(connectionMutex);
    endpointUrl = url;
    strcpy(endpointToken, token);
}

void displaySetup(Setup state) {
    const std::lock_guard<std::mutex> lock(connectionMutex);
    setupState = state;
}

void saveProfile(WebServer& web, Preferences& prefs, WifiProfiles& profiles, uint32_t& applyAt) {
    if (applyAt) {
        web.send(409, "text/plain", "Settings already saved");
        return;
    }
    const String ssid = web.arg("ssid");
    const String password = web.arg("password");
    const String token = web.arg("token");
    if (!textFits(ssid, 1, 32) || !validPassword(password) ||
        (!token.isEmpty() && (!textFits(token, 16, 128) || !validToken(token.c_str())))) {
        web.send(400, "text/plain; charset=utf-8", "网络名需为 1–32 字节。密码留空表示开放网络，配对码留空保留原值。");
        return;
    }
    WifiProfiles candidate = profiles;
    candidate.remember(ssid.c_str(), password.c_str());
    if (!token.isEmpty()) strcpy(candidate.token, token.c_str());
    if (!validToken(candidate.token)) {
        web.send(400, "text/plain; charset=utf-8", "首次配对请输入 Mac 服务的配对码。");
        return;
    }
    if (prefs.putBytes("profiles-v1", &candidate, sizeof(candidate)) != sizeof(candidate)) {
        web.send(500, "text/plain; charset=utf-8", "保存失败，请重试。");
        return;
    }
    profiles = candidate;
    web.send(200, "text/plain; charset=utf-8", "已保存。CoreS3 将退出配网并尝试连接。");
    applyAt = millis() + 1200;
}

constexpr char kPortal[] = R"html(<!doctype html><html lang="zh-CN"><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1"><title>CoreS3 Wi-Fi</title>
<style>body{font:1rem system-ui,sans-serif;max-width:28rem;margin:3rem auto;padding:0 1.25rem;color:#172c2a}
label,input,button{display:block;width:100%;box-sizing:border-box}input,button{font:inherit;padding:.65rem;margin:.35rem 0 1rem}
button{background:#176056;color:white;border:0;border-radius:.4rem}</style>
<h1>CoreS3 Wi-Fi</h1><p>最多记住 5 个网络。再次保存同名网络会更新密码。</p>
<form method="post" action="/save"><label>Wi-Fi 名称<input name="ssid" required maxlength="32" autocapitalize="none"></label>
<label>Wi-Fi 密码（开放网络留空）<input name="password" type="password" maxlength="64"></label>
<label>Mac 配对码（已经配对可留空）<input name="token" type="password" maxlength="128"></label>
<button>保存并连接</button></form></html>)html";

int openDiscovery() {
    const int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) return -1;
    const int enabled = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &enabled, sizeof(enabled)) == 0) return fd;
    close(fd);
    return -1;
}

bool receiveHost(int fd, const char* nonce, const char* token, IPAddress& host) {
    char message[sizeof(kHost) + 32 + 64 + 1];
    sockaddr_in from{};
    socklen_t fromSize = sizeof(from);
    const int length = recvfrom(fd, message, sizeof(message), MSG_DONTWAIT,
                                reinterpret_cast<sockaddr*>(&from), &fromSize);
    if (length != int(sizeof(message) - 1) || from.sin_port != htons(kPort)) return false;
    char challenge[sizeof(kHost) + 32 + 1 + 15];
    const size_t prefixLength = sizeof(kHost) - 1 + 32;
    const IPAddress source(from.sin_addr.s_addr);
    const int challengeLength = snprintf(challenge, sizeof(challenge), "%s%s %s", kHost, nonce,
                                         source.toString().c_str());
    if (strncmp(message, challenge, prefixLength) || message[prefixLength] != ' ') return false;

    uint8_t digest[32];
    if (mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),
                       reinterpret_cast<const uint8_t*>(token), strlen(token),
                       reinterpret_cast<const uint8_t*>(challenge), challengeLength, digest) != 0) return false;
    uint8_t mismatch = 0;
    const char* signature = message + prefixLength + 1;
    for (size_t i = 0; i < sizeof(digest); ++i) {
        mismatch |= signature[2 * i] ^ kHex[digest[i] >> 4];
        mismatch |= signature[2 * i + 1] ^ kHex[digest[i] & 15];
    }
    if (mismatch) return false;
    host = source;
    return true;
}

void findHost(int fd, const IPAddress& local, const IPAddress& mask, char* nonce) {
    randomHex(nonce, 16);
    sockaddr_in destination{};
    destination.sin_family = AF_INET;
    destination.sin_port = htons(kPort);
    destination.sin_addr.s_addr = uint32_t(local) | ~uint32_t(mask);
    char request[sizeof(kDiscover) + 32];
    const int length = snprintf(request, sizeof(request), "%s%s", kDiscover, nonce);
    sendto(fd, request, length, 0, reinterpret_cast<sockaddr*>(&destination), sizeof(destination));
}

bool reportPresence(const String& baseUrl, const char* token) {
    WiFiClient connection;
    HTTPClient http;
    http.setConnectTimeout(kPresenceTimeout);
    http.setTimeout(kPresenceTimeout);
    if (!http.begin(connection, baseUrl + "/presence")) return false;
    http.addHeader("Authorization", String("Bearer ") + token);
    http.addHeader("X-DeskPet-Device", boardId);
    return http.GET() == HTTP_CODE_NO_CONTENT;
}

void runNetwork(void*) {
    WifiProfiles profiles;
    Preferences prefs;
    prefs.begin("deskpet-wifi", false);
    if (prefs.getBytesLength("profiles-v1") == sizeof(profiles)) {
        prefs.getBytes("profiles-v1", &profiles, sizeof(profiles));
    }
    if (!profiles.size() && *kWifiSsid) profiles.remember(kWifiSsid, kWifiPassword);
    if (!*profiles.token && validToken(kBuildStatusToken)) strcpy(profiles.token, kBuildStatusToken);
    if (!profiles.size() || !*profiles.token) DeskPetNetwork::openSetup();

    WiFi.persistent(false);
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(false);
    WebServer web(80);
    int discovery = -1;
    uint32_t applyAt = 0;
    uint32_t setupStarted = 0, nextJoin = 0, nextProbe = 0, lastHost = 0, nextPresence = 0;
    size_t nextProfile = 0, lastTried = 0;
    bool portalOpen = false;
    IPAddress ownAddress;
    String macUrl;
    char nonce[33]{};

    web.on("/", HTTP_GET, [&] {
        if (web.hostHeader() != "192.168.4.1") {
            web.send(400, "text/plain", "Open http://192.168.4.1");
            return;
        }
        web.sendHeader("Cache-Control", "no-store");
        web.send(200, "text/html; charset=utf-8", kPortal);
    });
    const char* headers[] = {"Origin"};
    web.collectHeaders(headers, 1);
    web.on("/save", HTTP_POST, [&] {
        if (web.hostHeader() != "192.168.4.1" ||
            web.header("Origin") != "http://192.168.4.1") {
            web.send(403, "text/plain", "Open http://192.168.4.1 before saving");
            return;
        }
        saveProfile(web, prefs, profiles, applyAt);
    });

    for (;;) {
        const uint32_t now = millis();
        const auto command = setupCommand.exchange(SetupCommand::None);
        if (command == SetupCommand::Open && !portalOpen) {
            publishEndpoint("", "");
            macUrl = "";
            if (discovery >= 0) close(discovery);
            discovery = -1;
            ownAddress = IPAddress();
            nonce[0] = 0;
            linkState = Link::Joining;
            WiFi.mode(WIFI_AP);
            {
                const std::lock_guard<std::mutex> lock(connectionMutex);
                snprintf(setupPassword, sizeof(setupPassword), "%010lu", static_cast<unsigned long>(esp_random()));
            }
            portalOpen = WiFi.softAP(setupSSID, setupPassword, 1, false, 1);
            if (portalOpen) {
                web.begin();
                setupStarted = now;
            } else {
                WiFi.mode(WIFI_STA);
                nextJoin = now;
            }
            displaySetup(portalOpen ? Setup::Ready : Setup::Failed);
        }

        if (portalOpen) {
            web.handleClient();
            if (command == SetupCommand::Close || now - setupStarted >= kSetupTimeout ||
                (applyAt && static_cast<int32_t>(now - applyAt) >= 0)) {
                web.stop();
                WiFi.mode(WIFI_STA);
                portalOpen = false;
                applyAt = 0;
                nextProfile = 0;
                nextJoin = now;
                displaySetup(Setup::Closed);
            }
        } else if (command == SetupCommand::Close) {
            displaySetup(Setup::Closed);
        } else if (WiFi.status() != WL_CONNECTED || WiFi.localIP() == IPAddress()) {
            if (ownAddress != IPAddress()) {
                publishEndpoint("", "");
                macUrl = "";
                if (discovery >= 0) close(discovery);
                discovery = -1;
                ownAddress = IPAddress();
                nonce[0] = 0;
                nextJoin = now;
            }
            linkState = Link::Joining;
            const size_t count = profiles.size();
            if (count && static_cast<int32_t>(now - nextJoin) >= 0) {
                if (nextProfile >= count) nextProfile = 0;
                lastTried = nextProfile++;
                const WifiProfile& profile = profiles.networks[lastTried];
                WiFi.disconnect();
                WiFi.begin(profile.ssid, profile.password);
                nextJoin = now + kJoinTimeout;
            }
        } else {
            const IPAddress local = WiFi.localIP();
            if (local != ownAddress) {
                nextProfile = lastTried;
                publishEndpoint("", "");
                macUrl = "";
                if (discovery >= 0) close(discovery);
                discovery = -1;
                ownAddress = local;
                nonce[0] = 0;
                nextProbe = now;
                lastHost = now - kHostTimeout;
                linkState = Link::MacUnavailable;
            }
            if (*profiles.token) {
                IPAddress host;
                if (discovery >= 0 && *nonce && receiveHost(discovery, nonce, profiles.token, host)) {
                    const String foundUrl = "http://" + host.toString() + ":8765";
                    if (macUrl != foundUrl) {
                        macUrl = foundUrl;
                        publishEndpoint(macUrl, profiles.token);
                        nextPresence = now;
                    }
                    lastHost = now;
                    nonce[0] = 0;
                }
                if (!macUrl.isEmpty() && now - lastHost >= kHostTimeout) {
                    macUrl = "";
                    publishEndpoint("", "");
                    linkState = Link::MacUnavailable;
                }
                if (static_cast<int32_t>(now - nextProbe) >= 0) {
                    if (discovery < 0) discovery = openDiscovery();
                    if (discovery >= 0) findHost(discovery, local, WiFi.subnetMask(), nonce);
                    nextProbe = now + kProbeInterval;
                }
                if (!macUrl.isEmpty() && static_cast<int32_t>(now - nextPresence) >= 0) {
                    linkState = reportPresence(macUrl, profiles.token) ? Link::Online : Link::MacOffline;
                    nextPresence = millis() + kPresenceInterval;
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(25));
    }
}
}

namespace DeskPetNetwork {
bool begin() {
    const auto id = static_cast<unsigned long long>(ESP.getEfuseMac() & 0xFFFFFFFFFFFFULL);
    snprintf(boardId, sizeof(boardId), "cores3-%012llx", id);
    snprintf(setupSSID, sizeof(setupSSID), "DeskPet-%06llX", id & 0xFFFFFF);
    return xTaskCreate(runNetwork, "deskpet-network", 12288, nullptr, 1, nullptr) == pdPASS;
}

const char* deviceId() { return boardId; }
Link link() { return linkState.load(); }

bool endpoint(String& url, String& token) {
    const std::lock_guard<std::mutex> lock(connectionMutex);
    url = endpointUrl;
    token = endpointToken;
    return !url.isEmpty();
}

void openSetup() {
    displaySetup(Setup::Starting);
    setupCommand = SetupCommand::Open;
}

void closeSetup() { setupCommand = SetupCommand::Close; }

Setup setupInfo(char (&password)[11], char (&ssid)[23]) {
    const std::lock_guard<std::mutex> lock(connectionMutex);
    strcpy(password, setupPassword);
    strcpy(ssid, setupSSID);
    return setupState;
}
}
