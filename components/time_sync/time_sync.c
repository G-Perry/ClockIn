#include "time_sync.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "app_config.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "startup_status.h"

#define TIME_SYNC_TASK_STACK_SIZE 4096
#define TIME_SYNC_TASK_PRIORITY   4

typedef enum
{
    TIME_SYNC_CMD_START = 0,
} time_sync_command_t;

typedef struct
{
    bool initialized;
    bool synchronized;
    bool sync_in_progress;
    QueueHandle_t command_queue;
    esp_event_handler_instance_t ip_event_handler;
} time_sync_context_t;

static const char *TAG = "time_sync";
static time_sync_context_t s_time_sync = {0};

static bool time_sync_has_valid_time(void)
{
    time_t now = 0;
    struct tm timeinfo = {0};

    time(&now);
    localtime_r(&now, &timeinfo);
    return timeinfo.tm_year >= (APP_CONFIG_TIME_SYNC_VALID_YEAR - 1900);
}

static void time_sync_log_local_time(void)
{
    time_t now = 0;
    struct tm timeinfo = {0};
    char time_text[48] = {0};

    time(&now);
    localtime_r(&now, &timeinfo);
    strftime(time_text, sizeof(time_text), "%Y-%m-%d %H:%M:%S", &timeinfo);
    ESP_LOGI(TAG, "当前本地时间: %s", time_text);
}

static void time_sync_notification_cb(struct timeval *tv)
{
    (void)tv;
    s_time_sync.synchronized = true;
    s_time_sync.sync_in_progress = false;
    ESP_LOGI(TAG, "SNTP 时间同步成功");
    time_sync_log_local_time();

    if (startup_status_is_active())
    {
        startup_status_set_line(STARTUP_STATUS_ITEM_TIME, "Time: Synced");
    }
}

static void time_sync_post_start(void)
{
    time_sync_command_t command = TIME_SYNC_CMD_START;

    if (s_time_sync.command_queue != NULL)
    {
        xQueueOverwrite(s_time_sync.command_queue, &command);
    }
}

static void time_sync_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    (void)arg;
    (void)event_data;

    if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP)
    {
        ESP_LOGI(TAG, "检测到 STA 获取 IP，准备启动 SNTP 同步");
        if (startup_status_is_active())
        {
            startup_status_set_line(STARTUP_STATUS_ITEM_TIME, "Time: Syncing");
        }
        time_sync_post_start();
    }
}

static void time_sync_task(void *arg)
{
    time_sync_command_t command;

    (void)arg;

    while (1)
    {
        if (xQueueReceive(s_time_sync.command_queue, &command, portMAX_DELAY) != pdTRUE)
        {
            continue;
        }

        if (command != TIME_SYNC_CMD_START)
        {
            continue;
        }

        s_time_sync.sync_in_progress = true;
        s_time_sync.synchronized = time_sync_has_valid_time();
        ESP_LOGI(TAG, "启动 SNTP，同步服务器: %s", APP_CONFIG_TIME_SYNC_SERVER);
        ESP_ERROR_CHECK_WITHOUT_ABORT(esp_netif_sntp_start());

        for (int retry = 1; retry <= APP_CONFIG_TIME_SYNC_RETRY_COUNT; retry++)
        {
            esp_err_t ret = esp_netif_sntp_sync_wait(pdMS_TO_TICKS(APP_CONFIG_TIME_SYNC_WAIT_MS));

            if (ret == ESP_OK || time_sync_has_valid_time())
            {
                s_time_sync.synchronized = true;
                s_time_sync.sync_in_progress = false;
                ESP_LOGI(TAG, "SNTP 同步完成，耗时轮次: %d", retry);
                time_sync_log_local_time();
                if (startup_status_is_active())
                {
                    startup_status_set_line(STARTUP_STATUS_ITEM_TIME, "Time: Synced");
                }
                break;
            }

            ESP_LOGI(TAG, "等待时间同步... (%d/%d)", retry, APP_CONFIG_TIME_SYNC_RETRY_COUNT);

            if (retry == APP_CONFIG_TIME_SYNC_RETRY_COUNT)
            {
                s_time_sync.sync_in_progress = false;
                ESP_LOGW(TAG, "SNTP 同步超时，当前继续使用已有系统时间");
                if (startup_status_is_active())
                {
                    startup_status_set_line(STARTUP_STATUS_ITEM_TIME, "Time: Sync Fail");
                }
            }
        }
    }
}

esp_err_t time_sync_init(void)
{
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG(APP_CONFIG_TIME_SYNC_SERVER);
    esp_err_t ret;

    if (s_time_sync.initialized)
    {
        return ESP_OK;
    }

    startup_status_set_line(STARTUP_STATUS_ITEM_TIME, "Time: Init...");
    startup_status_set_ready(STARTUP_STATUS_ITEM_TIME, false);
    setenv("TZ", APP_CONFIG_TIME_SYNC_TIMEZONE, 1);
    tzset();

    config.start = false;
    config.sync_cb = time_sync_notification_cb;
    config.wait_for_sync = true;

    ret = esp_netif_sntp_init(&config);
    if (ret != ESP_OK)
    {
        startup_status_set_line(STARTUP_STATUS_ITEM_TIME, "Time: Sync Fail");
        return ret;
    }

    s_time_sync.command_queue = xQueueCreate(1, sizeof(time_sync_command_t));
    if (s_time_sync.command_queue == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    if (xTaskCreate(time_sync_task, "time_sync", TIME_SYNC_TASK_STACK_SIZE, NULL, TIME_SYNC_TASK_PRIORITY, NULL) != pdPASS)
    {
        vQueueDelete(s_time_sync.command_queue);
        s_time_sync.command_queue = NULL;
        return ESP_ERR_NO_MEM;
    }

    ret = esp_event_handler_instance_register(IP_EVENT,
                                              IP_EVENT_STA_GOT_IP,
                                              &time_sync_event_handler,
                                              NULL,
                                              &s_time_sync.ip_event_handler);
    if (ret != ESP_OK)
    {
        return ret;
    }

    s_time_sync.synchronized = time_sync_has_valid_time();
    s_time_sync.initialized = true;
    startup_status_set_line(STARTUP_STATUS_ITEM_TIME, "Time: Ready");
    startup_status_set_ready(STARTUP_STATUS_ITEM_TIME, true);
    startup_status_try_finish();
    ESP_LOGI(TAG, "时间同步模块已初始化，时区: %s", APP_CONFIG_TIME_SYNC_TIMEZONE);
    return ESP_OK;
}

bool time_sync_is_synchronized(void)
{
    return s_time_sync.synchronized || time_sync_has_valid_time();
}

int64_t time_sync_get_timestamp_ms(void)
{
    struct timeval now = {0};
    int64_t timestamp_ms;

    gettimeofday(&now, NULL);
    timestamp_ms = ((int64_t)now.tv_sec * 1000LL) + (now.tv_usec / 1000LL);

    if (!time_sync_has_valid_time())
    {
        timestamp_ms = esp_timer_get_time() / 1000LL;
        ESP_LOGW(TAG, "系统时间尚未同步，回退为开机毫秒时间戳: %lld", timestamp_ms);
    }

    return timestamp_ms;
}
