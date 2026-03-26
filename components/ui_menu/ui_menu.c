#include "ui_menu.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "camera_preview.h"
#include "clockin_flow.h"
#include "esp_log.h"
#include "startup_status.h"
#include "trigger_manager.h"
#include "ui_pages.h"
#include "wifi_manager.h"

typedef enum
{
    UI_MENU_PAGE_STANDBY = 0,
    UI_MENU_PAGE_MENU,
    UI_MENU_PAGE_WIFI_INFO,
    UI_MENU_PAGE_DEVICE_INFO,
    UI_MENU_PAGE_LAST_RESULT,
    UI_MENU_PAGE_DEBUG,
    UI_MENU_PAGE_RESET_CONFIRM,
} ui_menu_page_t;

typedef enum
{
    UI_MENU_ITEM_WIFI_INFO = 0,
    UI_MENU_ITEM_DEVICE_INFO,
    UI_MENU_ITEM_LAST_RESULT,
    UI_MENU_ITEM_TRIGGER_MODE,
    UI_MENU_ITEM_TEST_UPLOAD,
    UI_MENU_ITEM_RESET_WIFI,
    UI_MENU_ITEM_MAX,
} ui_menu_item_t;

typedef struct
{
    bool initialized;
    ui_menu_page_t current_page;
    uint8_t menu_index;
    uint8_t phase;
    uint8_t rotate_ticks;
    TickType_t preview_restart_holdoff_until;
    SemaphoreHandle_t mutex;
} ui_menu_context_t;

#define UI_MENU_REFRESH_MS   200
#define UI_MENU_ROTATE_TICKS 25

static const char *TAG = "ui_menu";
static ui_menu_context_t s_ui_menu = {0};

static bool ui_menu_should_run_preview_locked(void);

static const char *ui_menu_trigger_mode_text(void)
{
    switch (trigger_manager_get_mode())
    {
        case TRIGGER_MODE_AUTO:
            return "Trigger Mode: Auto";
        case TRIGGER_MODE_FACE_DETECT:
            return "Trigger Mode: Face Detect";
        case TRIGGER_MODE_MANUAL:
        default:
            return "Trigger Mode: Manual";
    }
}

static trigger_mode_t ui_menu_next_trigger_mode(trigger_mode_t mode)
{
    switch (mode)
    {
        case TRIGGER_MODE_MANUAL:
            return TRIGGER_MODE_AUTO;
        case TRIGGER_MODE_AUTO:
            return TRIGGER_MODE_FACE_DETECT;
        case TRIGGER_MODE_FACE_DETECT:
        default:
            return TRIGGER_MODE_MANUAL;
    }
}

static const char *ui_menu_item_text(ui_menu_item_t item)
{
    switch (item)
    {
        case UI_MENU_ITEM_WIFI_INFO:
            return "WiFi Info";
        case UI_MENU_ITEM_DEVICE_INFO:
            return "Device Info";
        case UI_MENU_ITEM_LAST_RESULT:
            return "Last Result";
        case UI_MENU_ITEM_TRIGGER_MODE:
            return ui_menu_trigger_mode_text();
        case UI_MENU_ITEM_TEST_UPLOAD:
            return "Test Upload";
        case UI_MENU_ITEM_RESET_WIFI:
            return "Reset WiFi";
        default:
            return "";
    }
}

static uint8_t ui_menu_phase_count(ui_menu_page_t page)
{
    switch (page)
    {
        case UI_MENU_PAGE_STANDBY:
            return ui_pages_get_phase_count(UI_PAGES_VIEW_STANDBY);
        case UI_MENU_PAGE_WIFI_INFO:
            return ui_pages_get_phase_count(UI_PAGES_VIEW_WIFI_INFO);
        case UI_MENU_PAGE_DEVICE_INFO:
            return ui_pages_get_phase_count(UI_PAGES_VIEW_DEVICE_INFO);
        case UI_MENU_PAGE_LAST_RESULT:
            return ui_pages_get_phase_count(UI_PAGES_VIEW_LAST_RESULT);
        case UI_MENU_PAGE_DEBUG:
            return ui_pages_get_phase_count(UI_PAGES_VIEW_DEBUG);
        default:
            return 1;
    }
}

static void ui_menu_render_locked(void)
{
    switch (s_ui_menu.current_page)
    {
        case UI_MENU_PAGE_STANDBY:
            if (!ui_menu_should_run_preview_locked())
            {
                ui_pages_show_view(UI_PAGES_VIEW_STANDBY, s_ui_menu.phase);
            }
            break;
        case UI_MENU_PAGE_MENU:
            ui_pages_show_menu(s_ui_menu.menu_index, UI_MENU_ITEM_MAX, ui_menu_item_text((ui_menu_item_t)s_ui_menu.menu_index));
            break;
        case UI_MENU_PAGE_WIFI_INFO:
            ui_pages_show_view(UI_PAGES_VIEW_WIFI_INFO, s_ui_menu.phase);
            break;
        case UI_MENU_PAGE_DEVICE_INFO:
            ui_pages_show_view(UI_PAGES_VIEW_DEVICE_INFO, s_ui_menu.phase);
            break;
        case UI_MENU_PAGE_LAST_RESULT:
            ui_pages_show_view(UI_PAGES_VIEW_LAST_RESULT, s_ui_menu.phase);
            break;
        case UI_MENU_PAGE_DEBUG:
            ui_pages_show_view(UI_PAGES_VIEW_DEBUG, s_ui_menu.phase);
            break;
        case UI_MENU_PAGE_RESET_CONFIRM:
            ui_pages_show_reset_confirm();
            break;
        default:
            break;
    }
}

static void ui_menu_set_page_locked(ui_menu_page_t page)
{
    s_ui_menu.current_page = page;
    s_ui_menu.phase = 0;
    s_ui_menu.rotate_ticks = 0;
    ui_menu_render_locked();
}

static void ui_menu_step_phase_locked(int step)
{
    uint8_t count = ui_menu_phase_count(s_ui_menu.current_page);

    if (count <= 1)
    {
        return;
    }

    if (step > 0)
    {
        s_ui_menu.phase = (uint8_t)((s_ui_menu.phase + 1U) % count);
    }
    else
    {
        s_ui_menu.phase = (uint8_t)((s_ui_menu.phase + count - 1U) % count);
    }

    s_ui_menu.rotate_ticks = 0;
    ui_menu_render_locked();
}

static bool ui_menu_should_run_preview_locked(void)
{
    if (!s_ui_menu.initialized)
    {
        return false;
    }

    if (startup_status_is_active() || clockin_flow_is_busy())
    {
        return false;
    }

    if (s_ui_menu.preview_restart_holdoff_until != 0 &&
        xTaskGetTickCount() < s_ui_menu.preview_restart_holdoff_until)
    {
        return false;
    }

    if (s_ui_menu.current_page != UI_MENU_PAGE_STANDBY)
    {
        return false;
    }

    return true;
}

static void ui_menu_sync_preview(void)
{
    bool should_run = false;
    bool is_running;

    if (!s_ui_menu.initialized || s_ui_menu.mutex == NULL)
    {
        return;
    }

    is_running = camera_preview_is_active();

    if (xSemaphoreTake(s_ui_menu.mutex, portMAX_DELAY) == pdTRUE)
    {
        should_run = ui_menu_should_run_preview_locked();
        xSemaphoreGive(s_ui_menu.mutex);
    }

    if (should_run == is_running)
    {
        return;
    }

    if (should_run)
    {
        esp_err_t ret = camera_preview_start();
        if (ret != ESP_OK)
        {
            ESP_LOGW(TAG, "standby preview start failed: %s", esp_err_to_name(ret));
        }
    }
    else
    {
        camera_preview_stop();
    }
}

static void ui_menu_task(void *arg)
{
    (void)arg;

    while (1)
    {
        if (xSemaphoreTake(s_ui_menu.mutex, portMAX_DELAY) == pdTRUE)
        {
            if (!startup_status_is_active() && !clockin_flow_is_busy())
            {
                switch (s_ui_menu.current_page)
                {
                    case UI_MENU_PAGE_STANDBY:
                        if (!ui_menu_should_run_preview_locked())
                        {
                            s_ui_menu.rotate_ticks++;
                            if (s_ui_menu.rotate_ticks >= UI_MENU_ROTATE_TICKS)
                            {
                                s_ui_menu.rotate_ticks = 0;
                                s_ui_menu.phase = (uint8_t)((s_ui_menu.phase + 1U) % ui_menu_phase_count(s_ui_menu.current_page));
                                ui_menu_render_locked();
                            }
                        }
                        break;
                    case UI_MENU_PAGE_WIFI_INFO:
                    case UI_MENU_PAGE_DEVICE_INFO:
                    case UI_MENU_PAGE_LAST_RESULT:
                    case UI_MENU_PAGE_DEBUG:
                        s_ui_menu.rotate_ticks++;
                        if (s_ui_menu.rotate_ticks >= UI_MENU_ROTATE_TICKS)
                        {
                            s_ui_menu.rotate_ticks = 0;
                            s_ui_menu.phase = (uint8_t)((s_ui_menu.phase + 1U) % ui_menu_phase_count(s_ui_menu.current_page));
                            ui_menu_render_locked();
                        }
                        break;
                    default:
                        break;
                }
            }

            xSemaphoreGive(s_ui_menu.mutex);
        }

        ui_menu_sync_preview();
        vTaskDelay(pdMS_TO_TICKS(UI_MENU_REFRESH_MS));
    }
}

esp_err_t ui_menu_init(void)
{
    if (s_ui_menu.initialized)
    {
        return ESP_OK;
    }

    ESP_ERROR_CHECK(ui_pages_init());
    ESP_ERROR_CHECK(camera_preview_init());

    s_ui_menu.mutex = xSemaphoreCreateMutex();
    if (s_ui_menu.mutex == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    s_ui_menu.current_page = UI_MENU_PAGE_STANDBY;
    s_ui_menu.menu_index = UI_MENU_ITEM_WIFI_INFO;
    s_ui_menu.phase = 0;
    s_ui_menu.rotate_ticks = 0;

    if (xTaskCreate(ui_menu_task, "ui_menu", 4096, NULL, 4, NULL) != pdPASS)
    {
        return ESP_ERR_NO_MEM;
    }

    s_ui_menu.initialized = true;

    if (!startup_status_is_active() && xSemaphoreTake(s_ui_menu.mutex, portMAX_DELAY) == pdTRUE)
    {
        ui_menu_render_locked();
        xSemaphoreGive(s_ui_menu.mutex);
    }

    ui_menu_sync_preview();

    ESP_LOGI(TAG, "ui menu ready");
    return ESP_OK;
}

void ui_menu_handle_key_event(key_manager_key_id_t key, key_manager_event_t event)
{
    if (!s_ui_menu.initialized || event != KEY_MANAGER_EVENT_CLICK)
    {
        return;
    }

    if (startup_status_is_active())
    {
        ESP_LOGI(TAG, "startup active, ui key ignored");
        return;
    }

    if (clockin_flow_is_busy())
    {
        ESP_LOGI(TAG, "busy, ui key ignored");
        return;
    }

    if (xSemaphoreTake(s_ui_menu.mutex, portMAX_DELAY) != pdTRUE)
    {
        return;
    }

    switch (s_ui_menu.current_page)
    {
        case UI_MENU_PAGE_STANDBY:
            if (key == KEY_MANAGER_KEY3)
            {
                ui_menu_set_page_locked(UI_MENU_PAGE_MENU);
            }
            else if (key == KEY_MANAGER_KEY1)
            {
                ui_menu_set_page_locked(UI_MENU_PAGE_STANDBY);
                xSemaphoreGive(s_ui_menu.mutex);
                trigger_manager_notify_key_trigger();
                return;
            }
            break;

        case UI_MENU_PAGE_MENU:
            if (key == KEY_MANAGER_KEY2)
            {
                s_ui_menu.menu_index = (uint8_t)((s_ui_menu.menu_index + UI_MENU_ITEM_MAX - 1U) % UI_MENU_ITEM_MAX);
                ui_menu_render_locked();
            }
            else if (key == KEY_MANAGER_KEY0)
            {
                s_ui_menu.menu_index = (uint8_t)((s_ui_menu.menu_index + 1U) % UI_MENU_ITEM_MAX);
                ui_menu_render_locked();
            }
            else if (key == KEY_MANAGER_KEY3)
            {
                ui_menu_set_page_locked(UI_MENU_PAGE_STANDBY);
            }
            else if (key == KEY_MANAGER_KEY1)
            {
                switch ((ui_menu_item_t)s_ui_menu.menu_index)
                {
                    case UI_MENU_ITEM_WIFI_INFO:
                        ui_menu_set_page_locked(UI_MENU_PAGE_WIFI_INFO);
                        break;
                    case UI_MENU_ITEM_DEVICE_INFO:
                        ui_menu_set_page_locked(UI_MENU_PAGE_DEVICE_INFO);
                        break;
                    case UI_MENU_ITEM_LAST_RESULT:
                        ui_menu_set_page_locked(UI_MENU_PAGE_LAST_RESULT);
                        break;
                    case UI_MENU_ITEM_TRIGGER_MODE:
                    {
                        trigger_mode_t next_mode = ui_menu_next_trigger_mode(trigger_manager_get_mode());
                        xSemaphoreGive(s_ui_menu.mutex);
                        trigger_manager_set_mode(next_mode);
                        return;
                    }
                    case UI_MENU_ITEM_TEST_UPLOAD:
                        ui_menu_set_page_locked(UI_MENU_PAGE_STANDBY);
                        xSemaphoreGive(s_ui_menu.mutex);
                        clockin_flow_trigger();
                        return;
                    case UI_MENU_ITEM_RESET_WIFI:
                        ui_menu_set_page_locked(UI_MENU_PAGE_RESET_CONFIRM);
                        break;
                    default:
                        break;
                }
            }
            break;

        case UI_MENU_PAGE_WIFI_INFO:
        case UI_MENU_PAGE_LAST_RESULT:
            if (key == KEY_MANAGER_KEY3)
            {
                ui_menu_set_page_locked(UI_MENU_PAGE_MENU);
            }
            else if (key == KEY_MANAGER_KEY2)
            {
                ui_menu_step_phase_locked(-1);
            }
            else if (key == KEY_MANAGER_KEY0)
            {
                ui_menu_step_phase_locked(1);
            }
            break;

        case UI_MENU_PAGE_DEVICE_INFO:
            if (key == KEY_MANAGER_KEY3)
            {
                ui_menu_set_page_locked(UI_MENU_PAGE_MENU);
            }
            else if (key == KEY_MANAGER_KEY2)
            {
                ui_menu_step_phase_locked(-1);
            }
            else if (key == KEY_MANAGER_KEY0)
            {
                ui_menu_step_phase_locked(1);
            }
            else if (key == KEY_MANAGER_KEY1)
            {
                ui_menu_set_page_locked(UI_MENU_PAGE_DEBUG);
            }
            break;

        case UI_MENU_PAGE_DEBUG:
            if (key == KEY_MANAGER_KEY3)
            {
                ui_menu_set_page_locked(UI_MENU_PAGE_MENU);
            }
            else if (key == KEY_MANAGER_KEY2)
            {
                ui_menu_step_phase_locked(-1);
            }
            else if (key == KEY_MANAGER_KEY0)
            {
                ui_menu_step_phase_locked(1);
            }
            else if (key == KEY_MANAGER_KEY1)
            {
                ui_menu_set_page_locked(UI_MENU_PAGE_DEVICE_INFO);
            }
            break;

        case UI_MENU_PAGE_RESET_CONFIRM:
            if (key == KEY_MANAGER_KEY3)
            {
                ui_menu_set_page_locked(UI_MENU_PAGE_MENU);
            }
            else if (key == KEY_MANAGER_KEY1)
            {
                xSemaphoreGive(s_ui_menu.mutex);
                wifi_manager_reset_config();
                return;
            }
            break;

        default:
            break;
    }

    xSemaphoreGive(s_ui_menu.mutex);
    ui_menu_sync_preview();
}

void ui_menu_suspend_preview_restart(uint32_t holdoff_ms)
{
    if (!s_ui_menu.initialized || s_ui_menu.mutex == NULL)
    {
        return;
    }

    if (xSemaphoreTake(s_ui_menu.mutex, portMAX_DELAY) == pdTRUE)
    {
        s_ui_menu.preview_restart_holdoff_until = xTaskGetTickCount() + pdMS_TO_TICKS(holdoff_ms);
        xSemaphoreGive(s_ui_menu.mutex);
    }
}

bool ui_menu_is_standby_active(void)
{
    bool is_standby = false;

    if (!s_ui_menu.initialized || startup_status_is_active())
    {
        return false;
    }

    if (xSemaphoreTake(s_ui_menu.mutex, portMAX_DELAY) == pdTRUE)
    {
        is_standby = (s_ui_menu.current_page == UI_MENU_PAGE_STANDBY);
        xSemaphoreGive(s_ui_menu.mutex);
    }

    return is_standby;
}

bool ui_menu_is_preview_active(void)
{
    return camera_preview_is_active();
}

