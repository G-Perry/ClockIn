#include "app_clockin.h"

#include "display_status.h"
#include "esp_err.h"
#include "wifi_manager.h"

void clockin_app_start(void)
{
    ESP_ERROR_CHECK(display_status_init());
    display_status_show("系统启动中", "正在初始化WiFi模块");

    ESP_ERROR_CHECK(wifi_manager_init());
    ESP_ERROR_CHECK(wifi_manager_start());
}
