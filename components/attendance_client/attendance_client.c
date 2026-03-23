#include "attendance_client.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "cJSON.h"
#include "app_config.h"
#include "display_status.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "time_sync.h"

#define ATTENDANCE_CLIENT_TASK_STACK_SIZE         8192
#define ATTENDANCE_CLIENT_TASK_PRIORITY           5
#define ATTENDANCE_CLIENT_RESPONSE_BUFFER_SIZE    1024

typedef struct
{
    char payload[ATTENDANCE_CLIENT_RESPONSE_BUFFER_SIZE];
    size_t length;
    bool overflow;
} attendance_client_response_t;

typedef struct
{
    bool initialized;
    QueueHandle_t request_queue;
} attendance_client_context_t;

static const char *TAG = "attendance_client";
static attendance_client_context_t s_attendance_client = {0};

static bool attendance_client_contains_keyword(const char *text, const char *keyword)
{
    char text_lower[128] = {0};
    char keyword_lower[32] = {0};
    size_t i = 0;

    if (text == NULL || keyword == NULL)
    {
        return false;
    }

    for (i = 0; text[i] != '\0' && i < sizeof(text_lower) - 1; i++)
    {
        text_lower[i] = (char)tolower((unsigned char)text[i]);
    }

    for (i = 0; keyword[i] != '\0' && i < sizeof(keyword_lower) - 1; i++)
    {
        keyword_lower[i] = (char)tolower((unsigned char)keyword[i]);
    }

    return strstr(text_lower, keyword_lower) != NULL;
}

static esp_err_t attendance_client_http_event_handler(esp_http_client_event_t *evt)
{
    attendance_client_response_t *response = (attendance_client_response_t *)evt->user_data;

    if (evt == NULL || response == NULL)
    {
        return ESP_OK;
    }

    if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data != NULL && evt->data_len > 0)
    {
        size_t available = sizeof(response->payload) - response->length - 1;
        size_t copy_len = (evt->data_len < (int)available) ? (size_t)evt->data_len : available;

        if (copy_len > 0)
        {
            memcpy(response->payload + response->length, evt->data, copy_len);
            response->length += copy_len;
            response->payload[response->length] = '\0';
        }

        if (copy_len < (size_t)evt->data_len)
        {
            response->overflow = true;
        }
    }

    return ESP_OK;
}

static const char *attendance_client_map_result(int code, const char *msg, const cJSON *result_item)
{
    const char *result_text = NULL;

    if (cJSON_IsString(result_item) && result_item->valuestring != NULL)
    {
        result_text = result_item->valuestring;
    }
    else if (cJSON_IsBool(result_item))
    {
        return cJSON_IsTrue(result_item) ? "Success" : "Failed";
    }
    else if (cJSON_IsNumber(result_item))
    {
        if (result_item->valueint == 1)
        {
            return "Success";
        }
        if (result_item->valueint == 0)
        {
            return "Failed";
        }
    }

    if (attendance_client_contains_keyword(result_text, "duplicate") ||
        attendance_client_contains_keyword(msg, "duplicate") ||
        attendance_client_contains_keyword(result_text, "repeat") ||
        attendance_client_contains_keyword(msg, "repeat"))
    {
        return "Duplicate";
    }

    if (attendance_client_contains_keyword(result_text, "not found") ||
        attendance_client_contains_keyword(msg, "not found") ||
        attendance_client_contains_keyword(result_text, "unregistered") ||
        attendance_client_contains_keyword(msg, "unregistered"))
    {
        return "Not Found";
    }

    if (attendance_client_contains_keyword(result_text, "success") ||
        attendance_client_contains_keyword(msg, "success") ||
        attendance_client_contains_keyword(result_text, "ok") ||
        attendance_client_contains_keyword(msg, "ok"))
    {
        return "Success";
    }

    if (attendance_client_contains_keyword(result_text, "fail") ||
        attendance_client_contains_keyword(msg, "fail") ||
        attendance_client_contains_keyword(result_text, "error") ||
        attendance_client_contains_keyword(msg, "error"))
    {
        return "Failed";
    }

    switch (code)
    {
        case 0:
        case 200:
            return "Success";

        case 404:
            return "Not Found";

        case 409:
            return "Duplicate";

        default:
            return "Failed";
    }
}

static void attendance_client_handle_response_json(const char *response_json)
{
    cJSON *root = NULL;
    cJSON *data = NULL;
    cJSON *code_item = NULL;
    cJSON *msg_item = NULL;
    cJSON *result_item = NULL;
    int code = -1;
    const char *msg = NULL;
    const char *result_text = "Failed";

    if (response_json == NULL || response_json[0] == '\0')
    {
        display_status_show("Attendance", "Failed");
        return;
    }

    root = cJSON_Parse(response_json);
    if (root == NULL)
    {
        ESP_LOGE(TAG, "JSON解析失败");
        display_status_show("Attendance", "Failed");
        return;
    }

    code_item = cJSON_GetObjectItem(root, "code");
    msg_item = cJSON_GetObjectItem(root, "msg");
    data = cJSON_GetObjectItem(root, "data");
    if (cJSON_IsObject(data))
    {
        result_item = cJSON_GetObjectItem(data, "result");
    }

    if (cJSON_IsNumber(code_item))
    {
        code = code_item->valueint;
    }
    else if (cJSON_IsString(code_item) && code_item->valuestring != NULL)
    {
        code = atoi(code_item->valuestring);
    }

    if (cJSON_IsString(msg_item) && msg_item->valuestring != NULL)
    {
        msg = msg_item->valuestring;
    }

    result_text = attendance_client_map_result(code, msg, result_item);

    ESP_LOGI(TAG,
             "打卡结果: code=%d msg=%s result=%s",
             code,
             msg != NULL ? msg : "",
             (cJSON_IsString(result_item) && result_item->valuestring != NULL) ? result_item->valuestring : "");
    display_status_show("Attendance", result_text);
    cJSON_Delete(root);
}

static esp_err_t attendance_client_perform_request(void)
{
    esp_http_client_config_t config = {0};
    esp_http_client_handle_t client = NULL;
    attendance_client_response_t response = {0};
    char post_data[192] = {0};
    int http_status = 0;
    int64_t timestamp_ms = time_sync_get_timestamp_ms();
    esp_err_t ret;

    if (!time_sync_is_synchronized())
    {
        ESP_LOGW(TAG, "系统时间尚未同步，本次打卡可能使用回退时间戳");
    }

    snprintf(post_data,
             sizeof(post_data),
             "{\"deviceId\":\"%s\",\"timestamp\":%lld}",
             APP_CONFIG_ATTENDANCE_DEVICE_ID,
             timestamp_ms);

    ESP_LOGI(TAG, "请求URL: %s", APP_CONFIG_ATTENDANCE_URL);
    ESP_LOGI(TAG, "请求Body: %s", post_data);
    display_status_show("Attendance", "Processing...");

    config.url = APP_CONFIG_ATTENDANCE_URL;
    config.method = HTTP_METHOD_POST;
    config.timeout_ms = APP_CONFIG_ATTENDANCE_HTTP_TIMEOUT_MS;
    config.event_handler = attendance_client_http_event_handler;
    config.user_data = &response;
    config.keep_alive_enable = false;

    client = esp_http_client_init(&config);
    if (client == NULL)
    {
        ESP_LOGE(TAG, "HTTP客户端初始化失败");
        display_status_show("Attendance", "Net Error");
        return ESP_FAIL;
    }

    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "Accept", "application/json");
    esp_http_client_set_post_field(client, post_data, (int)strlen(post_data));

    ret = esp_http_client_perform(client);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "HTTP请求失败: %s", esp_err_to_name(ret));
        display_status_show("Attendance", "Net Error");
        esp_http_client_cleanup(client);
        return ret;
    }

    http_status = esp_http_client_get_status_code(client);
    ESP_LOGI(TAG, "HTTP状态码: %d", http_status);
    if (response.overflow)
    {
        ESP_LOGW(TAG, "响应数据过长，已截断到 %d 字节", ATTENDANCE_CLIENT_RESPONSE_BUFFER_SIZE - 1);
    }
    ESP_LOGI(TAG, "返回JSON: %s", response.payload[0] != '\0' ? response.payload : "<empty>");

    if (http_status < 200 || http_status >= 300)
    {
        if (response.payload[0] != '\0')
        {
            attendance_client_handle_response_json(response.payload);
        }
        else
        {
            display_status_show("Attendance", "Failed");
        }
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }

    attendance_client_handle_response_json(response.payload);
    esp_http_client_cleanup(client);
    return ESP_OK;
}

static void attendance_client_task(void *arg)
{
    uint8_t request_token = 0;

    (void)arg;

    while (1)
    {
        if (xQueueReceive(s_attendance_client.request_queue, &request_token, portMAX_DELAY) == pdTRUE)
        {
            attendance_client_perform_request();
        }
    }
}

esp_err_t attendance_client_init(void)
{
    if (s_attendance_client.initialized)
    {
        return ESP_OK;
    }

    s_attendance_client.request_queue = xQueueCreate(APP_CONFIG_ATTENDANCE_QUEUE_LENGTH, sizeof(uint8_t));
    if (s_attendance_client.request_queue == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    if (xTaskCreate(attendance_client_task,
                    "attendance",
                    ATTENDANCE_CLIENT_TASK_STACK_SIZE,
                    NULL,
                    ATTENDANCE_CLIENT_TASK_PRIORITY,
                    NULL) != pdPASS)
    {
        vQueueDelete(s_attendance_client.request_queue);
        s_attendance_client.request_queue = NULL;
        return ESP_ERR_NO_MEM;
    }

    s_attendance_client.initialized = true;
    ESP_LOGI(TAG, "打卡HTTP客户端已初始化");
    return ESP_OK;
}

esp_err_t attendance_client_request(void)
{
    uint8_t request_token = 1;

    if (!s_attendance_client.initialized)
    {
        esp_err_t ret = attendance_client_init();
        if (ret != ESP_OK)
        {
            return ret;
        }
    }

    if (xQueueSend(s_attendance_client.request_queue, &request_token, 0) != pdTRUE)
    {
        ESP_LOGW(TAG, "打卡请求队列已满");
        return ESP_ERR_TIMEOUT;
    }

    return ESP_OK;
}
