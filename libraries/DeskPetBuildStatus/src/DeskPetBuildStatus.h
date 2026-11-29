#pragma once

#include <Arduino.h>
#include <freertos/queue.h>

class BuildMonitor {
public:
    enum class Status { NotConfigured, Connecting, Offline, Waiting, Running, Succeeded, Failed };
    static constexpr size_t kReasonLength = 176;

    // The network task uses these strings for the lifetime of the monitor.
    void begin(const char* ssid, const char* password, const char* url, const char* token);
    using Endpoint = bool (*)(String& url, String& token);
    void begin(Endpoint endpoint, const char* deviceId);
    void update();
    Status status() const { return status_; }
    const char* reason() const { return reason_; }
    uint32_t revision() const { return revision_; }

private:
    struct Snapshot {
        Status status;
        char reason[kReasonLength + 1];
        uint32_t receivedAt;
    };

    static void pollTask(void* context);
    void start();
    bool fetchSnapshot(Snapshot& snapshot) const;
    static bool parseSnapshot(const char* data, size_t length, Snapshot& snapshot);
    void show(Status next, const char* reason = "");

    Status status_ = Status::NotConfigured;
    char reason_[kReasonLength + 1] = {};
    uint32_t revision_ = 0;
    uint32_t lastContact_ = 0;
    QueueHandle_t inbox_ = nullptr;
    const char* ssid_ = nullptr;
    const char* password_ = nullptr;
    const char* url_ = nullptr;
    const char* token_ = nullptr;
    const char* deviceId_ = nullptr;
    Endpoint endpoint_ = nullptr;
};
