#include "DeskPetBuildStatus.h"

#include <HTTPClient.h>
#include <WiFi.h>

#include <cstring>
#include <string_view>

namespace {
constexpr std::string_view kPrefix = "DESKPET/1\t";
constexpr size_t kMaxResponse = kPrefix.size() + sizeof("FAILED\t") - 1 + BuildMonitor::kReasonLength;
constexpr uint32_t kPollMs = 1000;
constexpr uint32_t kOfflineMs = 4000;
constexpr uint32_t kReconnectMs = 10000;
constexpr uint16_t kHttpTimeoutMs = 1000;
}

void BuildMonitor::begin(const char* ssid, const char* password, const char* url, const char* token) {
    if (inbox_ || !*ssid || !*url || !*token) return;

    ssid_ = ssid;
    password_ = password;
    url_ = url;
    token_ = token;
    start();
}

void BuildMonitor::begin(Endpoint endpoint, const char* deviceId) {
    if (!endpoint || inbox_) return;
    endpoint_ = endpoint;
    deviceId_ = deviceId;
    start();
}

void BuildMonitor::start() {
    inbox_ = xQueueCreate(1, sizeof(Snapshot));
    if (!inbox_ || xTaskCreate(pollTask, "build-status", 8192, this, 1, nullptr) != pdPASS) {
        if (inbox_) vQueueDelete(inbox_);
        inbox_ = nullptr;
        show(Status::Offline);
        return;
    }
    lastContact_ = millis();
    show(Status::Connecting);
}

void BuildMonitor::update() {
    if (!inbox_) return;

    Snapshot latest;
    if (xQueueReceive(inbox_, &latest, 0) == pdPASS) {
        lastContact_ = latest.receivedAt;
        if (millis() - lastContact_ < kOfflineMs) show(latest.status, latest.reason);
    }
    if (millis() - lastContact_ >= kOfflineMs) show(Status::Offline);
}

void BuildMonitor::pollTask(void* context) {
    auto& monitor = *static_cast<BuildMonitor*>(context);
    if (!monitor.endpoint_) {
        WiFi.persistent(false);
        WiFi.mode(WIFI_STA);
        WiFi.setAutoReconnect(true);
        WiFi.begin(monitor.ssid_, monitor.password_);
    }
    uint32_t lastReconnect = millis();

    for (;;) {
        if (WiFi.status() == WL_CONNECTED) {
            Snapshot snapshot{};
            if (monitor.fetchSnapshot(snapshot)) {
                snapshot.receivedAt = millis();
                xQueueOverwrite(monitor.inbox_, &snapshot);
            }
        } else if (!monitor.endpoint_ && millis() - lastReconnect >= kReconnectMs) {
            lastReconnect = millis();
            WiFi.reconnect();
        }
        vTaskDelay(pdMS_TO_TICKS(kPollMs));
    }
}

bool BuildMonitor::fetchSnapshot(Snapshot& snapshot) const {
    String url, token;
    if (endpoint_) {
        if (!endpoint_(url, token)) return false;
    } else {
        url = url_;
        token = token_;
    }
    WiFiClient connection;
    HTTPClient http;
    http.setConnectTimeout(kHttpTimeoutMs);
    http.setTimeout(kHttpTimeoutMs);
    if (!http.begin(connection, url)) return false;

    http.addHeader("Authorization", String("Bearer ") + token);
    if (deviceId_) http.addHeader("X-DeskPet-Device", deviceId_);
    if (http.GET() != HTTP_CODE_OK) return false;
    const int length = http.getSize();
    if (length <= 0 || static_cast<size_t>(length) > kMaxResponse) return false;

    const String payload = http.getString();
    return payload.length() == static_cast<size_t>(length) &&
           parseSnapshot(payload.c_str(), payload.length(), snapshot);
}

bool BuildMonitor::parseSnapshot(const char* data, size_t length, Snapshot& snapshot) {
    std::string_view message(data, length);
    if (message.substr(0, kPrefix.size()) != kPrefix) return false;
    message.remove_prefix(kPrefix.size());

    if (message == "WAITING") {
        snapshot.status = Status::Waiting;
    } else if (message == "RUNNING") {
        snapshot.status = Status::Running;
    } else if (message == "SUCCESS") {
        snapshot.status = Status::Succeeded;
    } else if (message.substr(0, 7) == "FAILED\t") {
        const auto reason = message.substr(7);
        if (reason.empty() || reason.size() > kReasonLength) return false;
        for (unsigned char byte : reason) {
            if (byte < 32 || byte > 126) return false;
        }
        snapshot.status = Status::Failed;
        std::memcpy(snapshot.reason, reason.data(), reason.size());
        snapshot.reason[reason.size()] = '\0';
        return true;
    } else {
        return false;
    }
    snapshot.reason[0] = '\0';
    return true;
}

void BuildMonitor::show(Status next, const char* reason) {
    if (status_ == next && std::strcmp(reason_, reason) == 0) return;
    status_ = next;
    std::strcpy(reason_, reason);
    ++revision_;
}
