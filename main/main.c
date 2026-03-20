#include "nvs_flash.h"
#include "esp_err.h"
#include "app_clockin.h"

static esp_err_t clockin_nvs_init(void)
{
    esp_err_t ret = nvs_flash_init();

    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }

    return ret;
}

void app_main(void)
{
    ESP_ERROR_CHECK(clockin_nvs_init());
    clockin_app_start();
}
