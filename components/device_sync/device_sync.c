#include "device_sync.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "app_config.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_mac.h"

#define DEVICE_SYNC_QUEUE_LENGTH        1
#define DEVICE_SYNC_TASK_STACK_SIZE     6144
#define DEVICE_SYNC_TASK_PRIORITY       4
#define DEVICE_SYNC_RESPONSE_BUF_SIZE   256
#define DEVICE_SYNC_PUBLIC_IP_URL       "http://checkip.amazonaws.com/"
#define DEVICE_SYNC_PUBLIC_IP_BUF_SIZE  32
#define DEVICE_SYNC_PUBLIC_IP_RETRY_COUNT 5
#define DEVICE_SYNC_PUBLIC_IP_RETRY_DELAY_MS 5000

typedef struct
{
    bool initialized;
    QueueHandle_t queue;
    char public_ip[DEVICE_SYNC_PUBLIC_IP_BUF_SIZE];
} device_sync_context_t;

typedef struct
{
    char ip[16];
} device_sync_request_t;

static const char *TAG = "device_sync";
static device_sync_context_t s_device_sync = {0};


static esp_err_t device_sync_write_all(esp_http_client_handle_t client, const char *data, int len)
{
    int written_total = 0;

    while (written_total < len)
    {
        int written = esp_http_client_write(client, data + written_total, len - written_total);
        if (written < 0)
        {
            return ESP_FAIL;
        }
        written_total += written;
    }

    return ESP_OK;
}

static esp_err_t device_sync_parse_response(const char *response_json)
{
    cJSON *root = NULL;
    cJSON *code_item = NULL;
    cJSON *msg_item = NULL;
    int code = -1;
    const char *msg = "";
    esp_err_t ret = ESP_FAIL;

    if (response_json == NULL || response_json[0] == 0)
    {
        return ESP_FAIL;
    }

    root = cJSON_Parse(response_json);
    if (root == NULL)
    {
        ESP_LOGW(TAG, "device report json parse failed");
        return ESP_FAIL;
    }

    code_item = cJSON_GetObjectItem(root, "code");
    msg_item = cJSON_GetObjectItem(root, "msg");

    if (cJSON_IsNumber(code_item))
    {
        code = code_item->valueint;
    }

    if (cJSON_IsString(msg_item) && msg_item->valuestring != NULL)
    {
        msg = msg_item->valuestring;
    }

    ESP_LOGI(TAG, "device report business code: %d msg=%s", code, msg);
    ret = (code == 200) ? ESP_OK : ESP_FAIL;
    cJSON_Delete(root);
    return ret;
}

static void device_sync_cache_public_ip(const char *public_ip)
{
    if (public_ip == NULL || public_ip[0] == '\0')
    {
        s_device_sync.public_ip[0] = '\0';
        return;
    }

    snprintf(s_device_sync.public_ip, sizeof(s_device_sync.public_ip), "%s", public_ip);
}

static esp_err_t device_sync_fetch_public_ip(void)
{
    esp_http_client_config_t config = {0};
    esp_http_client_handle_t client = NULL;
    char response[DEVICE_SYNC_PUBLIC_IP_BUF_SIZE] = {0};
    const char *public_ip = response;
    esp_err_t ret;
    int status_code;
    int read_len;

    config.url = DEVICE_SYNC_PUBLIC_IP_URL;
    config.method = HTTP_METHOD_GET;
    config.timeout_ms = APP_CONFIG_ATTENDANCE_HTTP_TIMEOUT_MS;
    config.keep_alive_enable = false;
    client = esp_http_client_init(&config);
    if (client == NULL)
    {
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "request public ip: %s", DEVICE_SYNC_PUBLIC_IP_URL);
    ret = esp_http_client_open(client, 0);
    if (ret != ESP_OK)
    {
        ESP_LOGW(TAG, "open public ip request failed: %s", esp_err_to_name(ret));
        esp_http_client_cleanup(client);
        return ret;
    }

    if (esp_http_client_fetch_headers(client) < 0)
    {
        ESP_LOGW(TAG, "fetch public ip headers failed, continue reading body");
    }

    status_code = esp_http_client_get_status_code(client);
    read_len = esp_http_client_read_response(client, response, sizeof(response) - 1);
    if (read_len < 0)
    {
        read_len = 0;
    }
    response[read_len] = '\0';

    while (*public_ip == ' ' || *public_ip == '\r' || *public_ip == '\n' || *public_ip == '\t')
    {
        ++public_ip;
    }

    while (read_len > 0 &&
           (response[read_len - 1] == ' ' ||
            response[read_len - 1] == '\r' ||
            response[read_len - 1] == '\n' ||
            response[read_len - 1] == '\t'))
    {
        response[--read_len] = '\0';
    }

    ESP_LOGI(TAG, "public ip http status: %d", status_code);
    if (status_code >= 200 && status_code < 300 && public_ip[0] != '\0')
    {
        device_sync_cache_public_ip(public_ip);
        ESP_LOGI(TAG, "cached public ip: %s", s_device_sync.public_ip);
        ret = ESP_OK;
    }
    else
    {
        ESP_LOGW(TAG, "public ip response invalid: %s", response[0] != '\0' ? response : "<empty>");
        ret = ESP_FAIL;
    }

    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return ret;
}

static void device_sync_build_unique_code(char *buffer, size_t buffer_len)
{
    unsigned char mac[6] = {0};

    if (buffer == NULL || buffer_len < 18)
    {
        return;
    }

    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK)
    {
        buffer[0] = '\0';
        return;
    }

    snprintf(buffer,
             buffer_len,
             "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0],
             mac[1],
             mac[2],
             mac[3],
             mac[4],
             mac[5]);
}

static esp_err_t device_sync_post_request(const device_sync_request_t *request)
{
    esp_http_client_config_t config = {0};
    esp_http_client_handle_t client = NULL;
    cJSON *root = NULL;
    char *body = NULL;
    char unique_code[18] = {0};
    char response[DEVICE_SYNC_RESPONSE_BUF_SIZE] = {0};
    esp_err_t ret;
    int status_code;
    int read_len;
    int body_len;

    if (request == NULL || request->ip[0] == 0)
    {
        return ESP_ERR_INVALID_ARG;
    }

    if (APP_CONFIG_DEVICE_SAVE_URL[0] == 0)
    {
        ESP_LOGW(TAG, "device save url is empty, skip reporting");
        return ESP_ERR_INVALID_STATE;
    }

    device_sync_build_unique_code(unique_code, sizeof(unique_code));

    root = cJSON_CreateObject();
    if (root == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    cJSON_AddStringToObject(root, "id", APP_CONFIG_DEVICE_ID);
    cJSON_AddStringToObject(root, "deviceName", APP_CONFIG_DEVICE_NAME);
    cJSON_AddStringToObject(root, "deviceModel", APP_CONFIG_DEVICE_MODEL);
    cJSON_AddStringToObject(root, "ip", request->ip);
    cJSON_AddStringToObject(root, "uniqueCode", unique_code);

    body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    root = NULL;
    if (body == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    body_len = (int)strlen(body);
    config.url = APP_CONFIG_DEVICE_SAVE_URL;
    config.method = HTTP_METHOD_POST;
    config.timeout_ms = APP_CONFIG_ATTENDANCE_HTTP_TIMEOUT_MS;
    config.keep_alive_enable = false;

    client = esp_http_client_init(&config);
    if (client == NULL)
    {
        cJSON_free(body);
        return ESP_FAIL;
    }

    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "Accept", "application/json");

    ESP_LOGI(TAG, "report device info: %s", APP_CONFIG_DEVICE_SAVE_URL);
    ret = esp_http_client_open(client, body_len);
    if (ret != ESP_OK)
    {
        ESP_LOGW(TAG, "open device report failed: %s", esp_err_to_name(ret));
        esp_http_client_cleanup(client);
        cJSON_free(body);
        return ret;
    }

    ret = device_sync_write_all(client, body, body_len);
    if (ret != ESP_OK)
    {
        ESP_LOGW(TAG, "write device report failed: %s", esp_err_to_name(ret));
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        cJSON_free(body);
        return ret;
    }

    if (esp_http_client_fetch_headers(client) < 0)
    {
        ESP_LOGW(TAG, "fetch device report headers failed, continue reading body");
    }

    status_code = esp_http_client_get_status_code(client);
    read_len = esp_http_client_read_response(client, response, sizeof(response) - 1);
    if (read_len < 0)
    {
        read_len = 0;
    }
    response[read_len] = 0;

    ESP_LOGI(TAG, "device report status: %d", status_code);
    ESP_LOGI(TAG, "device report response: %s", response[0] != 0 ? response : "<empty>");

    ret = (status_code >= 200 && status_code < 300) ? device_sync_parse_response(response) : ESP_FAIL;

    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    cJSON_free(body);
    return ret;
}

static void device_sync_task(void *arg)
{
    device_sync_request_t request;
    int attempt;

    (void)arg;

    while (1)
    {
        if (xQueueReceive(s_device_sync.queue, &request, portMAX_DELAY) != pdTRUE)
        {
            continue;
        }

        (void)device_sync_post_request(&request);
        vTaskDelay(pdMS_TO_TICKS(5000));

        for (attempt = 0; attempt <= DEVICE_SYNC_PUBLIC_IP_RETRY_COUNT; ++attempt)
        {
            if (device_sync_fetch_public_ip() == ESP_OK)
            {
                break;
            }

            if (attempt >= DEVICE_SYNC_PUBLIC_IP_RETRY_COUNT)
            {
                break;
            }

            ESP_LOGW(TAG,
                     "public ip retry %d/%d after %d ms",
                     attempt + 1,
                     DEVICE_SYNC_PUBLIC_IP_RETRY_COUNT,
                     DEVICE_SYNC_PUBLIC_IP_RETRY_DELAY_MS);
            vTaskDelay(pdMS_TO_TICKS(DEVICE_SYNC_PUBLIC_IP_RETRY_DELAY_MS));
        }
    }
}

esp_err_t device_sync_init(void)
{
    if (s_device_sync.initialized)
    {
        return ESP_OK;
    }

    s_device_sync.queue = xQueueCreate(DEVICE_SYNC_QUEUE_LENGTH, sizeof(device_sync_request_t));
    if (s_device_sync.queue == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    if (xTaskCreate(device_sync_task,
                    "device_sync",
                    DEVICE_SYNC_TASK_STACK_SIZE,
                    NULL,
                    DEVICE_SYNC_TASK_PRIORITY,
                    NULL) != pdPASS)
    {
        vQueueDelete(s_device_sync.queue);
        s_device_sync.queue = NULL;
        return ESP_ERR_NO_MEM;
    }

    s_device_sync.initialized = true;
    return ESP_OK;
}

esp_err_t device_sync_notify_network_ready(const char *ip)
{
    device_sync_request_t request = {0};

    if (!s_device_sync.initialized || s_device_sync.queue == NULL)
    {
        return ESP_ERR_INVALID_STATE;
    }

    if (ip == NULL || ip[0] == '\0')
    {
        return ESP_ERR_INVALID_ARG;
    }

    snprintf(request.ip, sizeof(request.ip), "%s", ip);

    if (xQueueOverwrite(s_device_sync.queue, &request) != pdPASS)
    {
        return ESP_ERR_TIMEOUT;
    }

    return ESP_OK;
}

const char *device_sync_get_public_ip(void)
{
    return s_device_sync.public_ip;
}
