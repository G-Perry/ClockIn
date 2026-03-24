#include "startup_status.h"

#include <stdbool.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "display_status.h"
#include "esp_log.h"
#include "ui_pages.h"

#define STARTUP_STATUS_QUEUE_LEN        4
#define STARTUP_STATUS_TASK_STACK_SIZE  4096
#define STARTUP_STATUS_TASK_PRIORITY    4

typedef enum
{
    STARTUP_STATUS_CMD_RENDER = 0,
    STARTUP_STATUS_CMD_TRY_FINISH,
} startup_status_cmd_t;

typedef struct
{
    bool initialized;
    bool active;
    bool ready[STARTUP_STATUS_ITEM_COUNT];
    char title[64];
    char lines[STARTUP_STATUS_ITEM_COUNT][96];
    SemaphoreHandle_t mutex;
    QueueHandle_t command_queue;
} startup_status_context_t;

static const char *TAG = "startup_status";
static startup_status_context_t s_startup_status = {0};

static void startup_status_post_command(startup_status_cmd_t command)
{
    if (s_startup_status.command_queue == NULL)
    {
        return;
    }

    (void)xQueueSend(s_startup_status.command_queue, &command, 0);
}

static void startup_status_task(void *arg)
{
    startup_status_cmd_t command;

    (void)arg;

    while (1)
    {
        char title[64] = {0};
        char line1[96] = {0};
        char line2[96] = {0};
        char line3[96] = {0};
        char line4[96] = {0};
        char line5[96] = {0};
        bool active = false;
        bool can_finish = true;
        int item;

        if (xQueueReceive(s_startup_status.command_queue, &command, portMAX_DELAY) != pdTRUE)
        {
            continue;
        }

        if (xSemaphoreTake(s_startup_status.mutex, portMAX_DELAY) != pdTRUE)
        {
            continue;
        }

        active = s_startup_status.active;
        strlcpy(title, s_startup_status.title, sizeof(title));
        strlcpy(line1, s_startup_status.lines[STARTUP_STATUS_ITEM_WIFI], sizeof(line1));
        strlcpy(line2, s_startup_status.lines[STARTUP_STATUS_ITEM_CAMERA], sizeof(line2));
        strlcpy(line3, s_startup_status.lines[STARTUP_STATUS_ITEM_TIME], sizeof(line3));
        strlcpy(line4, s_startup_status.lines[STARTUP_STATUS_ITEM_FLOW], sizeof(line4));
        strlcpy(line5, s_startup_status.lines[STARTUP_STATUS_ITEM_TRIGGER], sizeof(line5));

        if (command == STARTUP_STATUS_CMD_TRY_FINISH && s_startup_status.active)
        {
            for (item = 0; item < STARTUP_STATUS_ITEM_COUNT; item++)
            {
                if (!s_startup_status.ready[item])
                {
                    can_finish = false;
                    break;
                }
            }

            if (can_finish)
            {
                s_startup_status.active = false;
                active = false;
            }
        }

        xSemaphoreGive(s_startup_status.mutex);

        if (command == STARTUP_STATUS_CMD_TRY_FINISH && !active && can_finish)
        {
            ESP_LOGI(TAG, "startup complete, hold startup page for 2s");
            vTaskDelay(pdMS_TO_TICKS(2000));
            ESP_LOGI(TAG, "enter standby page");
            ui_pages_show_view(UI_PAGES_VIEW_STANDBY, 0);
            continue;
        }

        if (active)
        {
            display_status_show_startup(title, line1, line2, line3, line4, line5);
        }
    }
}

esp_err_t startup_status_init(void)
{
    startup_status_cmd_t command = STARTUP_STATUS_CMD_RENDER;

    if (s_startup_status.initialized)
    {
        return ESP_OK;
    }

    s_startup_status.mutex = xSemaphoreCreateMutex();
    if (s_startup_status.mutex == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    s_startup_status.command_queue = xQueueCreate(STARTUP_STATUS_QUEUE_LEN, sizeof(startup_status_cmd_t));
    if (s_startup_status.command_queue == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    s_startup_status.active = true;
    strlcpy(s_startup_status.title, "Booting", sizeof(s_startup_status.title));
    strlcpy(s_startup_status.lines[STARTUP_STATUS_ITEM_WIFI], "WiFi: Waiting", sizeof(s_startup_status.lines[STARTUP_STATUS_ITEM_WIFI]));
    strlcpy(s_startup_status.lines[STARTUP_STATUS_ITEM_CAMERA], "Cam: Waiting", sizeof(s_startup_status.lines[STARTUP_STATUS_ITEM_CAMERA]));
    strlcpy(s_startup_status.lines[STARTUP_STATUS_ITEM_TIME], "Time: Waiting", sizeof(s_startup_status.lines[STARTUP_STATUS_ITEM_TIME]));
    strlcpy(s_startup_status.lines[STARTUP_STATUS_ITEM_FLOW], "Flow: Waiting", sizeof(s_startup_status.lines[STARTUP_STATUS_ITEM_FLOW]));
    strlcpy(s_startup_status.lines[STARTUP_STATUS_ITEM_TRIGGER], "Trig: Waiting", sizeof(s_startup_status.lines[STARTUP_STATUS_ITEM_TRIGGER]));

    if (xTaskCreate(startup_status_task,
                    "startup_ui",
                    STARTUP_STATUS_TASK_STACK_SIZE,
                    NULL,
                    STARTUP_STATUS_TASK_PRIORITY,
                    NULL) != pdPASS)
    {
        return ESP_ERR_NO_MEM;
    }

    s_startup_status.initialized = true;
    (void)xQueueSend(s_startup_status.command_queue, &command, 0);
    ESP_LOGI(TAG, "startup status ready");
    return ESP_OK;
}

bool startup_status_is_active(void)
{
    bool active = false;

    if (!s_startup_status.initialized || s_startup_status.mutex == NULL)
    {
        return false;
    }

    if (xSemaphoreTake(s_startup_status.mutex, portMAX_DELAY) == pdTRUE)
    {
        active = s_startup_status.active;
        xSemaphoreGive(s_startup_status.mutex);
    }

    return active;
}

void startup_status_set_title(const char *title)
{
    if (!s_startup_status.initialized || title == NULL)
    {
        return;
    }

    if (xSemaphoreTake(s_startup_status.mutex, portMAX_DELAY) == pdTRUE)
    {
        strlcpy(s_startup_status.title, title, sizeof(s_startup_status.title));
        xSemaphoreGive(s_startup_status.mutex);
    }

    startup_status_post_command(STARTUP_STATUS_CMD_RENDER);
}

void startup_status_set_line(startup_status_item_t item, const char *text)
{
    if (!s_startup_status.initialized || item >= STARTUP_STATUS_ITEM_COUNT || text == NULL)
    {
        return;
    }

    if (xSemaphoreTake(s_startup_status.mutex, portMAX_DELAY) == pdTRUE)
    {
        strlcpy(s_startup_status.lines[item], text, sizeof(s_startup_status.lines[item]));
        xSemaphoreGive(s_startup_status.mutex);
    }

    startup_status_post_command(STARTUP_STATUS_CMD_RENDER);
}

void startup_status_set_ready(startup_status_item_t item, bool ready)
{
    if (!s_startup_status.initialized || item >= STARTUP_STATUS_ITEM_COUNT)
    {
        return;
    }

    if (xSemaphoreTake(s_startup_status.mutex, portMAX_DELAY) == pdTRUE)
    {
        s_startup_status.ready[item] = ready;
        xSemaphoreGive(s_startup_status.mutex);
    }
}

void startup_status_try_finish(void)
{
    if (!s_startup_status.initialized)
    {
        return;
    }

    startup_status_post_command(STARTUP_STATUS_CMD_TRY_FINISH);
}
