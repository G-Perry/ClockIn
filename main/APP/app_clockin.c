#include "app_clockin.h"

#include <stdio.h>
#include "display_status.h"
#include "esp_err.h"
#include "key_manager.h"
#include "wifi_manager.h"

static const char *clockin_key_name(key_manager_key_id_t key)
{
    switch (key)
    {
        case KEY_MANAGER_KEY0:
            return "KEY0";
        case KEY_MANAGER_KEY1:
            return "KEY1";
        case KEY_MANAGER_KEY2:
            return "KEY2";
        case KEY_MANAGER_KEY3:
            return "KEY3";
        default:
            return "KEY?";
    }
}

static void clockin_key_event_handler(key_manager_key_id_t key, key_manager_event_t event, void *user_ctx)
{
    char line2[32] = {0};
    const char *event_text = (event == KEY_MANAGER_EVENT_LONG_PRESS) ? "长按" : "点按";

    (void)user_ctx;

    snprintf(line2, sizeof(line2), "%s %s", clockin_key_name(key), event_text);
    display_status_show("按键事件", line2);
}

void clockin_app_start(void)
{
    ESP_ERROR_CHECK(display_status_init());
    display_status_show("系统启动中", "正在初始化WiFi模块");

    ESP_ERROR_CHECK(key_manager_init());
    key_manager_set_event_callback(clockin_key_event_handler, NULL);

    ESP_ERROR_CHECK(wifi_manager_init());
    ESP_ERROR_CHECK(wifi_manager_start());
}
