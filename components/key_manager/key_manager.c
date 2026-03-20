#include "key_manager.h"

#include <stdbool.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "app_config.h"
#include "xl9555.h"

#define KEY_MANAGER_SCAN_INTERVAL_MS 20
#define KEY_MANAGER_DEBOUNCE_MS 40
#define KEY_MANAGER_LONG_PRESS_MS APP_CONFIG_KEY_LONG_PRESS_MS

typedef struct
{
    bool pressed;
    bool long_reported;
    int64_t pressed_at_ms;
} key_manager_key_state_t;

typedef struct
{
    bool initialized;
    key_manager_event_cb_t callback;
    void *user_ctx;
    key_manager_key_state_t key_state[KEY_MANAGER_KEY_MAX];
} key_manager_context_t;

static const char *TAG = "key_manager";
static key_manager_context_t s_key_manager = {0};

static int key_manager_read_level(key_manager_key_id_t key)
{
    switch (key)
    {
        case KEY_MANAGER_KEY0:
            return KEY0;
        case KEY_MANAGER_KEY1:
            return KEY1;
        case KEY_MANAGER_KEY2:
            return KEY2;
        case KEY_MANAGER_KEY3:
            return KEY3;
        default:
            return 1;
    }
}

static void key_manager_dispatch_event(key_manager_key_id_t key, key_manager_event_t event)
{
    if (s_key_manager.callback != NULL)
    {
        s_key_manager.callback(key, event, s_key_manager.user_ctx);
    }
}

static void key_manager_task(void *arg)
{
    (void)arg;

    while (1)
    {
        int64_t now_ms = esp_timer_get_time() / 1000;

        for (int key = 0; key < KEY_MANAGER_KEY_MAX; key++)
        {
            bool is_pressed = (key_manager_read_level((key_manager_key_id_t)key) == 0);
            key_manager_key_state_t *state = &s_key_manager.key_state[key];

            if (is_pressed && !state->pressed)
            {
                state->pressed = true;
                state->long_reported = false;
                state->pressed_at_ms = now_ms;
            }
            else if (is_pressed && state->pressed)
            {
                if (!state->long_reported && (now_ms - state->pressed_at_ms >= KEY_MANAGER_LONG_PRESS_MS))
                {
                    state->long_reported = true;
                    key_manager_dispatch_event((key_manager_key_id_t)key, KEY_MANAGER_EVENT_LONG_PRESS);
                }
            }
            else if (!is_pressed && state->pressed)
            {
                int64_t press_duration_ms = now_ms - state->pressed_at_ms;

                state->pressed = false;
                state->pressed_at_ms = 0;

                if (!state->long_reported && press_duration_ms >= KEY_MANAGER_DEBOUNCE_MS)
                {
                    key_manager_dispatch_event((key_manager_key_id_t)key, KEY_MANAGER_EVENT_CLICK);
                }

                state->long_reported = false;
            }
        }

        vTaskDelay(pdMS_TO_TICKS(KEY_MANAGER_SCAN_INTERVAL_MS));
    }
}

esp_err_t key_manager_init(void)
{
    if (s_key_manager.initialized)
    {
        return ESP_OK;
    }

    /* 依赖 XL9555，需在显示/BSP 初始化完成后调用。 */
    if (xTaskCreate(key_manager_task, "key_mgr", 4096, NULL, 4, NULL) != pdPASS)
    {
        ESP_LOGE(TAG, "按键任务创建失败");
        return ESP_ERR_NO_MEM;
    }

    s_key_manager.initialized = true;
    ESP_LOGI(TAG, "KEY0~KEY3 按键管理已启动");
    return ESP_OK;
}

void key_manager_set_event_callback(key_manager_event_cb_t callback, void *user_ctx)
{
    s_key_manager.callback = callback;
    s_key_manager.user_ctx = user_ctx;
}

