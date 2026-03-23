#include "app_clockin.h"

#include <stdio.h>
#include "attendance_client.h"
#include "attendance_image_client.h"
#include "camera_capture.h"
#include "display_status.h"
#include "esp_err.h"
#include "esp_log.h"
#include "key_manager.h"
#include "time_sync.h"
#include "wifi_manager.h"

static const char *TAG = "app_clockin";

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

    if (key == KEY_MANAGER_KEY1 && event == KEY_MANAGER_EVENT_CLICK)
    {
        esp_err_t ret = attendance_image_client_request();
        if (ret != ESP_OK)
        {
            ESP_LOGE(TAG, "发起抓拍上传失败: %s", esp_err_to_name(ret));
            display_status_show("Upload Fail", "");
        }
        return;
    }

    if (key == KEY_MANAGER_KEY1 && event == KEY_MANAGER_EVENT_LONG_PRESS)
    {
        esp_err_t ret = attendance_client_request();
        if (ret != ESP_OK)
        {
            ESP_LOGE(TAG, "发起打卡请求失败: %s", esp_err_to_name(ret));
            display_status_show("Net Error", "");
        }
        return;
    }

    snprintf(line2, sizeof(line2), "%s %s", clockin_key_name(key), event_text);
    display_status_show("按键事件", line2);
}

void clockin_app_start(void)
{
    ESP_ERROR_CHECK(display_status_init());
    display_status_show("系统启动中", "正在初始化WiFi模块");

    ESP_ERROR_CHECK(camera_capture_init());
    ESP_ERROR_CHECK(key_manager_init());
    key_manager_set_event_callback(clockin_key_event_handler, NULL);

    ESP_ERROR_CHECK(wifi_manager_init());
    ESP_ERROR_CHECK(time_sync_init());
    ESP_ERROR_CHECK(attendance_client_init());
    ESP_ERROR_CHECK(attendance_image_client_init());
    ESP_ERROR_CHECK(wifi_manager_start());
}
