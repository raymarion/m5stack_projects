#pragma once

#include <esp_err.h>

namespace CoreS3AppMenu {
enum class App { Menu, DeskPet, VideoCall };

bool available(App app);
// On success the board restarts. On failure the current firmware keeps running.
esp_err_t open(App app);
}
