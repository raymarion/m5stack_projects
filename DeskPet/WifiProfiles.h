#pragma once

#include <cstddef>
#include <cstring>

struct WifiProfile {
    char ssid[33];
    char password[65];
};

// The namespace and key in NVS identify the format version.
struct WifiProfiles {
    static constexpr size_t kCapacity = 5;
    WifiProfile networks[kCapacity]{};
    char token[129]{};

    size_t size() const {
        size_t count = 0;
        while (count < kCapacity && networks[count].ssid[0]) ++count;
        return count;
    }

    void remember(const char* ssid, const char* password) {
        if (!*ssid || std::strlen(ssid) > 32 || std::strlen(password) > 64) return;
        const size_t count = size();
        size_t match = 0;
        while (match < count && std::strcmp(networks[match].ssid, ssid) != 0) ++match;
        // The last selected network comes first. Adding a sixth evicts the oldest.
        if (match == kCapacity) --match;
        for (size_t i = match; i > 0; --i) networks[i] = networks[i - 1];
        std::strcpy(networks[0].ssid, ssid);
        std::strcpy(networks[0].password, password);
    }
};
