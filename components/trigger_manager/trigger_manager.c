#include "trigger_manager.h"

#include <stdbool.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "clockin_flow.h"
#include "esp_log.h"
#include "face_detect_trigger.h"
#include "nvs.h"
#include "startup_status.h"
#include "ui_menu.h"

#define TRIGGER_MANAGER_NAMESPACE          "trigger_cfg"
#define TRIGGER_MANAGER_MODE_KEY           "mode"
#define TRIGGER_MANAGER_AUTO_PERIOD_MS     5000
#define TRIGGER_MANAGER_QUEUE_LENGTH       4
#define TRIGGER_MANAGER_TASK_STACK_SIZE    4096
#define TRIGGER_MANAGER_TASK_PRIORITY      4

typedef enum
{
    TRIGGER_MANAGER_EVENT_AUTO_TICK = 0,
} trigger_manager_event_t;

typedef struct
{
    bool initialized;
    trigger_mode_t mode;
    SemaphoreHandle_t mutex;
    TimerHandle_t auto_timer;
    QueueHandle_t event_queue;
} trigger_manager_context_t;

static const char *TAG = "trigger_manager";
static trigger_manager_context_t s_trigger_manager = {0};

static const char *trigger_manager_mode_text(trigger_mode_t mode)
{
    switch (mode)
    {
        case TRIGGER_MODE_AUTO:
            return "Auto";
        case TRIGGER_MODE_FACE_DETECT:
            return "Face Detect";
        case TRIGGER_MODE_MANUAL:
        default:
            return "Manual";
    }
}

static esp_err_t trigger_manager_load_mode(trigger_mode_t *mode)
{
    nvs_handle_t nvs_handle = 0;
    uint8_t raw_mode = (uint8_t)TRIGGER_MODE_MANUAL;
    esp_err_t ret;

    if (mode == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    ret = nvs_open(TRIGGER_MANAGER_NAMESPACE, NVS_READONLY, &nvs_handle);
    if (ret == ESP_ERR_NVS_NOT_FOUND)
    {
        *mode = TRIGGER_MODE_MANUAL;
        return ESP_OK;
    }
    if (ret != ESP_OK)
    {
        return ret;
    }

    ret = nvs_get_u8(nvs_handle, TRIGGER_MANAGER_MODE_KEY, &raw_mode);
    nvs_close(nvs_handle);
    if (ret == ESP_ERR_NVS_NOT_FOUND)
    {
        *mode = TRIGGER_MODE_MANUAL;
        return ESP_OK;
    }
    if (ret != ESP_OK)
    {
        return ret;
    }

    switch ((trigger_mode_t)raw_mode)
    {
        case TRIGGER_MODE_AUTO:
        case TRIGGER_MODE_FACE_DETECT:
            *mode = (trigger_mode_t)raw_mode;
            break;
        case TRIGGER_MODE_MANUAL:
        default:
            *mode = TRIGGER_MODE_MANUAL;
            break;
    }

    return ESP_OK;
}

static esp_err_t trigger_manager_save_mode(trigger_mode_t mode)
{
    nvs_handle_t nvs_handle = 0;
    esp_err_t ret = nvs_open(TRIGGER_MANAGER_NAMESPACE, NVS_READWRITE, &nvs_handle);

    if (ret != ESP_OK)
    {
        return ret;
    }

    ret = nvs_set_u8(nvs_handle, TRIGGER_MANAGER_MODE_KEY, (uint8_t)mode);
    if (ret == ESP_OK)
    {
        ret = nvs_commit(nvs_handle);
    }

    nvs_close(nvs_handle);
    return ret;
}

static trigger_mode_t trigger_manager_sanitize_boot_mode(trigger_mode_t mode)
{
    if (mode == TRIGGER_MODE_FACE_DETECT)
    {
        ESP_LOGW(TAG, "face detect mode is downgraded to manual on boot");
        return TRIGGER_MODE_MANUAL;
    }

    return mode;
}

static void trigger_manager_apply_mode_locked(trigger_mode_t mode)
{
    s_trigger_manager.mode = mode;

    if (s_trigger_manager.auto_timer != NULL)
    {
        if (mode == TRIGGER_MODE_AUTO)
        {
            xTimerStart(s_trigger_manager.auto_timer, 0);
        }
        else
        {
            xTimerStop(s_trigger_manager.auto_timer, 0);
        }
    }
}

static esp_err_t trigger_manager_apply_mode_runtime(trigger_mode_t mode)
{
    switch (mode)
    {
        case TRIGGER_MODE_FACE_DETECT:
            return face_detect_trigger_start();
        case TRIGGER_MODE_MANUAL:
        case TRIGGER_MODE_AUTO:
        default:
            return face_detect_trigger_stop();
    }
}

static void trigger_manager_task(void *arg)
{
    trigger_manager_event_t event;

    (void)arg;

    while (1)
    {
        if (xQueueReceive(s_trigger_manager.event_queue, &event, portMAX_DELAY) != pdTRUE)
        {
            continue;
        }

        switch (event)
        {
            case TRIGGER_MANAGER_EVENT_AUTO_TICK:
                if (startup_status_is_active())
                {
                    ESP_LOGI(TAG, "startup active, auto trigger skipped");
                    break;
                }

                if (!ui_menu_is_standby_active())
                {
                    ESP_LOGI(TAG, "auto trigger skipped, menu active");
                    break;
                }

                if (clockin_flow_is_busy())
                {
                    ESP_LOGI(TAG, "busy, auto trigger skipped");
                    break;
                }

                clockin_flow_trigger();
                break;

            default:
                break;
        }
    }
}

static void trigger_manager_auto_timer_callback(TimerHandle_t timer)
{
    trigger_manager_event_t event = TRIGGER_MANAGER_EVENT_AUTO_TICK;
    trigger_mode_t mode;

    (void)timer;

    if (s_trigger_manager.mutex == NULL || s_trigger_manager.event_queue == NULL)
    {
        return;
    }

    if (xSemaphoreTake(s_trigger_manager.mutex, 0) != pdTRUE)
    {
        return;
    }

    mode = s_trigger_manager.mode;
    xSemaphoreGive(s_trigger_manager.mutex);

    if (mode != TRIGGER_MODE_AUTO)
    {
        return;
    }

    (void)xQueueSend(s_trigger_manager.event_queue, &event, 0);
}

esp_err_t trigger_manager_init(void)
{
    esp_err_t ret;
    trigger_mode_t loaded_mode = TRIGGER_MODE_MANUAL;
    char line[48] = {0};

    if (s_trigger_manager.initialized)
    {
        return ESP_OK;
    }

    startup_status_set_line(STARTUP_STATUS_ITEM_TRIGGER, "Trig: Init...");
    startup_status_set_ready(STARTUP_STATUS_ITEM_TRIGGER, false);

    ret = face_detect_trigger_init();
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "face detect init failed: %s", esp_err_to_name(ret));
        return ret;
    }

    s_trigger_manager.mutex = xSemaphoreCreateMutex();
    if (s_trigger_manager.mutex == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    s_trigger_manager.event_queue = xQueueCreate(TRIGGER_MANAGER_QUEUE_LENGTH, sizeof(trigger_manager_event_t));
    if (s_trigger_manager.event_queue == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    s_trigger_manager.auto_timer = xTimerCreate("trig_auto",
                                                pdMS_TO_TICKS(TRIGGER_MANAGER_AUTO_PERIOD_MS),
                                                pdTRUE,
                                                NULL,
                                                trigger_manager_auto_timer_callback);
    if (s_trigger_manager.auto_timer == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    if (xTaskCreate(trigger_manager_task,
                    "trigger_mgr",
                    TRIGGER_MANAGER_TASK_STACK_SIZE,
                    NULL,
                    TRIGGER_MANAGER_TASK_PRIORITY,
                    NULL) != pdPASS)
    {
        return ESP_ERR_NO_MEM;
    }

    ret = trigger_manager_load_mode(&loaded_mode);
    if (ret != ESP_OK)
    {
        ESP_LOGW(TAG, "load trigger mode failed: %s", esp_err_to_name(ret));
        loaded_mode = TRIGGER_MODE_MANUAL;
    }

    {
        trigger_mode_t boot_mode = trigger_manager_sanitize_boot_mode(loaded_mode);
        if (boot_mode != loaded_mode)
        {
            loaded_mode = boot_mode;
            ret = trigger_manager_save_mode(loaded_mode);
            if (ret != ESP_OK)
            {
                ESP_LOGW(TAG, "save downgraded trigger mode failed: %s", esp_err_to_name(ret));
            }
        }
    }

    if (xSemaphoreTake(s_trigger_manager.mutex, portMAX_DELAY) == pdTRUE)
    {
        trigger_manager_apply_mode_locked(loaded_mode);
        xSemaphoreGive(s_trigger_manager.mutex);
    }

    ret = trigger_manager_apply_mode_runtime(loaded_mode);
    if (ret != ESP_OK)
    {
        ESP_LOGW(TAG, "apply trigger mode runtime failed: %s", esp_err_to_name(ret));
        loaded_mode = TRIGGER_MODE_MANUAL;
        if (xSemaphoreTake(s_trigger_manager.mutex, portMAX_DELAY) == pdTRUE)
        {
            trigger_manager_apply_mode_locked(loaded_mode);
            xSemaphoreGive(s_trigger_manager.mutex);
        }
        (void)trigger_manager_apply_mode_runtime(loaded_mode);
    }

    s_trigger_manager.initialized = true;
    snprintf(line, sizeof(line), "Trig: %s", trigger_manager_mode_text(loaded_mode));
    startup_status_set_line(STARTUP_STATUS_ITEM_TRIGGER, line);
    startup_status_set_ready(STARTUP_STATUS_ITEM_TRIGGER, true);
    startup_status_try_finish();
    ESP_LOGI(TAG, "trigger manager ready, mode=%s", trigger_manager_mode_text(loaded_mode));
    return ESP_OK;
}

void trigger_manager_set_mode(trigger_mode_t mode)
{
    esp_err_t ret;
    char line[48] = {0};
    trigger_mode_t previous_mode;

    if (!s_trigger_manager.initialized)
    {
        return;
    }

    if (mode != TRIGGER_MODE_MANUAL && mode != TRIGGER_MODE_AUTO && mode != TRIGGER_MODE_FACE_DETECT)
    {
        return;
    }

    previous_mode = trigger_manager_get_mode();

    ret = trigger_manager_save_mode(mode);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "save trigger mode failed: %s", esp_err_to_name(ret));
    }

    if (xSemaphoreTake(s_trigger_manager.mutex, portMAX_DELAY) == pdTRUE)
    {
        trigger_manager_apply_mode_locked(mode);
        xSemaphoreGive(s_trigger_manager.mutex);
    }

    ret = trigger_manager_apply_mode_runtime(mode);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "switch trigger mode failed: %s", esp_err_to_name(ret));
        if (xSemaphoreTake(s_trigger_manager.mutex, portMAX_DELAY) == pdTRUE)
        {
            trigger_manager_apply_mode_locked(previous_mode);
            xSemaphoreGive(s_trigger_manager.mutex);
        }
        (void)trigger_manager_apply_mode_runtime(previous_mode);
        return;
    }

    if (startup_status_is_active())
    {
        snprintf(line, sizeof(line), "Trig: %s", trigger_manager_mode_text(mode));
        startup_status_set_line(STARTUP_STATUS_ITEM_TRIGGER, line);
    }

    ESP_LOGI(TAG, "trigger mode switched to %s", trigger_manager_mode_text(mode));
}

trigger_mode_t trigger_manager_get_mode(void)
{
    trigger_mode_t mode = TRIGGER_MODE_MANUAL;

    if (!s_trigger_manager.initialized)
    {
        return mode;
    }

    if (xSemaphoreTake(s_trigger_manager.mutex, portMAX_DELAY) == pdTRUE)
    {
        mode = s_trigger_manager.mode;
        xSemaphoreGive(s_trigger_manager.mutex);
    }

    return mode;
}

void trigger_manager_notify_key_trigger(void)
{
    trigger_mode_t mode;

    if (startup_status_is_active())
    {
        ESP_LOGI(TAG, "startup active, manual trigger ignored");
        return;
    }

    mode = trigger_manager_get_mode();
    if (mode != TRIGGER_MODE_MANUAL)
    {
        ESP_LOGI(TAG, "manual key trigger ignored in mode=%s", trigger_manager_mode_text(mode));
        return;
    }

    clockin_flow_trigger();
}
