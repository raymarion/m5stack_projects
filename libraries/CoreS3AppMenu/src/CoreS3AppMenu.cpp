#include "CoreS3AppMenu.h"

#include <esp_ota_ops.h>
#include <esp_system.h>

namespace {
using CoreS3AppMenu::App;

const esp_partition_t* findApp(App app) {
    switch (app) {
        case App::Menu:
            return esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, "app_menu");
        case App::DeskPet:
            return esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, "deskpet");
        case App::VideoCall:
            return esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, "video_call");
    }
    return nullptr;
}
}

namespace CoreS3AppMenu {
bool available(App app) {
    const esp_partition_t* partition = findApp(app);
    if (!partition) return false;
    const esp_partition_t* running = esp_ota_get_running_partition();
    return running && running->address != partition->address;
}

esp_err_t open(App app) {
    const esp_partition_t* partition = findApp(app);
    if (!partition) return ESP_ERR_NOT_FOUND;
    const esp_partition_t* running = esp_ota_get_running_partition();
    if (!running || running->address == partition->address) return ESP_ERR_INVALID_STATE;

    const esp_err_t result = esp_ota_set_boot_partition(partition);
    if (result == ESP_OK) esp_restart();
    return result;
}
}
