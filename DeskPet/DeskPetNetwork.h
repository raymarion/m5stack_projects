#pragma once

#include <Arduino.h>

namespace DeskPetNetwork {
enum class Link { Joining, MacUnavailable, MacOffline, Online };
enum class Setup { Closed, Starting, Ready, Failed };

bool begin();
const char* deviceId();
bool endpoint(String& url, String& token);
Link link();
void openSetup();
void closeSetup();
Setup setupInfo(char (&password)[11], char (&ssid)[23]);
}
