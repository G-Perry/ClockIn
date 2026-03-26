#include "attendance_image_client.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "cJSON.h"
#include "app_config.h"
#include "camera_capture.h"
#include "display_status.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "time_sync.h"

#define ATTENDANCE_IMAGE_CLIENT_TASK_STACK_SIZE       9216
#define ATTENDANCE_IMAGE_CLIENT_TASK_PRIORITY         5
#define ATTENDANCE_IMAGE_CLIENT_RESPONSE_BUFFER_SIZE  1024
#define ATTENDANCE_IMAGE_CLIENT_BOUNDARY_LEN          48

typedef struct
{
    bool initialized;
    QueueHandle_t request_queue;
    SemaphoreHandle_t info_mutex;
} attendance_image_client_context_t;

typedef struct
{
    char payload[ATTENDANCE_IMAGE_CLIENT_RESPONSE_BUFFER_SIZE];
    size_t length;
    bool overflow;
} attendance_image_client_response_t;

static const char *TAG = "attendance_img";
static attendance_image_client_context_t s_attendance_image_client = {0};
static attendance_image_client_info_t s_last_info = {
    .result = ATTENDANCE_IMAGE_RESULT_FAILED,
    .http_status = 0,
    .image_size = 0,
    .user = "",
    .type = "",
    .error = "No record",
};

static bool attendance_image_client_contains_keyword(const char *text, const char *keyword)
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

static void attendance_image_client_store_last_info(const attendance_image_client_info_t *info)
{
    if (info == NULL || s_attendance_image_client.info_mutex == NULL)
    {
        return;
    }

    if (xSemaphoreTake(s_attendance_image_client.info_mutex, portMAX_DELAY) == pdTRUE)
    {
        s_last_info = *info;
        xSemaphoreGive(s_attendance_image_client.info_mutex);
    }
}

static void attendance_image_client_set_error(attendance_image_client_info_t *info, attendance_image_result_t result, const char *error_text)
{
    if (info == NULL)
    {
        return;
    }

    info->result = result;
    if (error_text == NULL)
    {
        info->error[0] = '\0';
        return;
    }

    strlcpy(info->error, error_text, sizeof(info->error));
}

const char *attendance_image_client_result_text(attendance_image_result_t result)
{
    switch (result)
    {
        case ATTENDANCE_IMAGE_RESULT_SUCCESS:
            return "Success";
        case ATTENDANCE_IMAGE_RESULT_FAILED:
            return "Failed";
        case ATTENDANCE_IMAGE_RESULT_DUPLICATE:
            return "Duplicate";
        case ATTENDANCE_IMAGE_RESULT_NOT_FOUND:
            return "Not Found";
        case ATTENDANCE_IMAGE_RESULT_NO_FACE:
            return "No Face";
        case ATTENDANCE_IMAGE_RESULT_NET_ERROR:
            return "Net Error";
        case ATTENDANCE_IMAGE_RESULT_UPLOAD_FAIL:
            return "Upload Fail";
        case ATTENDANCE_IMAGE_RESULT_PARSE_ERROR:
            return "Parse Error";
        default:
            return "Failed";
    }
}

static esp_err_t attendance_image_client_write_all(esp_http_client_handle_t client, const char *data, int len)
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

static attendance_image_result_t attendance_image_client_map_result_text(const char *result_text)
{
    if (result_text == NULL)
    {
        return ATTENDANCE_IMAGE_RESULT_FAILED;
    }

    if (strcmp(result_text, "SUCCESS") == 0 || attendance_image_client_contains_keyword(result_text, "success"))
    {
        return ATTENDANCE_IMAGE_RESULT_SUCCESS;
    }

    if (strcmp(result_text, "FAIL") == 0 || attendance_image_client_contains_keyword(result_text, "fail"))
    {
        return ATTENDANCE_IMAGE_RESULT_FAILED;
    }

    if (strcmp(result_text, "DUPLICATE") == 0 || attendance_image_client_contains_keyword(result_text, "duplicate"))
    {
        return ATTENDANCE_IMAGE_RESULT_DUPLICATE;
    }

    if (strcmp(result_text, "NOT_FOUND") == 0 || attendance_image_client_contains_keyword(result_text, "not found"))
    {
        return ATTENDANCE_IMAGE_RESULT_NOT_FOUND;
    }

    if (strcmp(result_text, "NO_FACE") == 0 || attendance_image_client_contains_keyword(result_text, "no face"))
    {
        return ATTENDANCE_IMAGE_RESULT_NO_FACE;
    }

    return ATTENDANCE_IMAGE_RESULT_FAILED;
}

static esp_err_t attendance_image_client_parse_response(const char *response_json, attendance_image_client_info_t *info)
{
    cJSON *root = NULL;
    cJSON *data = NULL;
    cJSON *result_item = NULL;
    cJSON *code_item = NULL;
    cJSON *msg_item = NULL;
    cJSON *user_item = NULL;
    cJSON *type_item = NULL;
    const char *result_text = NULL;

    if (info == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    attendance_image_client_set_error(info, ATTENDANCE_IMAGE_RESULT_PARSE_ERROR, "Parse Error");

    if (response_json == NULL || response_json[0] == '\0')
    {
        return ESP_FAIL;
    }

    root = cJSON_Parse(response_json);
    if (root == NULL)
    {
        ESP_LOGE(TAG, "response json parse failed");
        return ESP_FAIL;
    }

    code_item = cJSON_GetObjectItem(root, "code");
    msg_item = cJSON_GetObjectItem(root, "msg");
    data = cJSON_GetObjectItem(root, "data");
    if (cJSON_IsObject(data))
    {
        result_item = cJSON_GetObjectItem(data, "result");
        user_item = cJSON_GetObjectItem(data, "user");
        type_item = cJSON_GetObjectItem(data, "type");
    }

    if (!cJSON_IsString(result_item) || result_item->valuestring == NULL)
    {
        ESP_LOGE(TAG, "response missing data.result");
        cJSON_Delete(root);
        return ESP_FAIL;
    }

    result_text = result_item->valuestring;
    info->result = attendance_image_client_map_result_text(result_text);
    info->error[0] = '\0';

    if (cJSON_IsString(user_item) && user_item->valuestring != NULL)
    {
        strlcpy(info->user, user_item->valuestring, sizeof(info->user));
    }

    if (cJSON_IsString(type_item) && type_item->valuestring != NULL)
    {
        strlcpy(info->type, type_item->valuestring, sizeof(info->type));
    }

    ESP_LOGI(TAG,
             "upload result: code=%s msg=%s result=%s user=%s type=%s",
             cJSON_IsString(code_item) ? code_item->valuestring : (cJSON_IsNumber(code_item) ? "<number>" : ""),
             cJSON_IsString(msg_item) && msg_item->valuestring != NULL ? msg_item->valuestring : "",
             result_text,
             info->user,
             info->type);
    cJSON_Delete(root);
    return ESP_OK;
}

esp_err_t attendance_image_client_submit_frame(const camera_frame_t *frame, attendance_image_result_t *result)
{
    esp_http_client_config_t config = {0};
    esp_http_client_handle_t client = NULL;
    attendance_image_client_response_t response = {0};
    attendance_image_client_info_t info = {
        .result = ATTENDANCE_IMAGE_RESULT_FAILED,
        .http_status = 0,
        .image_size = 0,
        .user = "",
        .type = "",
        .error = "",
    };
    char boundary[ATTENDANCE_IMAGE_CLIENT_BOUNDARY_LEN] = {0};
    char timestamp_text[32] = {0};
    char content_type[96] = {0};
    char part_device[160] = {0};
    char part_timestamp[160] = {0};
    char part_file_header[256] = {0};
    char part_end[64] = {0};
    int prefix_len_1;
    int prefix_len_2;
    int prefix_len_3;
    int suffix_len;
    int total_len;
    int read_len;
    int64_t timestamp_ms = time_sync_get_timestamp_ms();
    esp_err_t ret = ESP_OK;

    if (result == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    *result = ATTENDANCE_IMAGE_RESULT_FAILED;

    if (frame == NULL || frame->buf == NULL || frame->len == 0)
    {
        attendance_image_client_set_error(&info, ATTENDANCE_IMAGE_RESULT_UPLOAD_FAIL, "Invalid frame");
        attendance_image_client_store_last_info(&info);
        *result = info.result;
        return ESP_ERR_INVALID_ARG;
    }

    info.image_size = frame->len;

    if (frame->format != PIXFORMAT_JPEG)
    {
        ESP_LOGE(TAG, "frame is not jpeg, format=%d", frame->format);
        attendance_image_client_set_error(&info, ATTENDANCE_IMAGE_RESULT_UPLOAD_FAIL, "Not JPEG");
        attendance_image_client_store_last_info(&info);
        *result = info.result;
        return ESP_FAIL;
    }

    snprintf(boundary, sizeof(boundary), "----ClockInBoundary%lld", esp_timer_get_time());
    snprintf(timestamp_text, sizeof(timestamp_text), "%lld", timestamp_ms);
    snprintf(content_type, sizeof(content_type), "multipart/form-data; boundary=%s", boundary);

    prefix_len_1 = snprintf(part_device,
                            sizeof(part_device),
                            "--%s\r\n"
                            "Content-Disposition: form-data; name=\"deviceId\"\r\n\r\n"
                            "%s\r\n",
                            boundary,
                            APP_CONFIG_ATTENDANCE_DEVICE_ID);
    prefix_len_2 = snprintf(part_timestamp,
                            sizeof(part_timestamp),
                            "--%s\r\n"
                            "Content-Disposition: form-data; name=\"timestamp\"\r\n\r\n"
                            "%s\r\n",
                            boundary,
                            timestamp_text);
    prefix_len_3 = snprintf(part_file_header,
                            sizeof(part_file_header),
                            "--%s\r\n"
                            "Content-Disposition: form-data; name=\"image\"; filename=\"image.jpg\"\r\n"
                            "Content-Type: image/jpeg\r\n\r\n",
                            boundary);
    suffix_len = snprintf(part_end, sizeof(part_end), "\r\n--%s--\r\n", boundary);

    if (prefix_len_1 <= 0 || prefix_len_2 <= 0 || prefix_len_3 <= 0 || suffix_len <= 0)
    {
        attendance_image_client_set_error(&info, ATTENDANCE_IMAGE_RESULT_UPLOAD_FAIL, "Boundary build fail");
        attendance_image_client_store_last_info(&info);
        *result = info.result;
        return ESP_FAIL;
    }

    total_len = prefix_len_1 + prefix_len_2 + prefix_len_3 + (int)frame->len + suffix_len;

    ESP_LOGI(TAG, "image frame: %ux%u len=%u bytes",
             frame->width,
             frame->height,
             (unsigned int)frame->len);
    ESP_LOGI(TAG, "upload url: %s", APP_CONFIG_ATTENDANCE_IMAGE_URL);

    config.url = APP_CONFIG_ATTENDANCE_IMAGE_URL;
    config.method = HTTP_METHOD_POST;
    config.timeout_ms = APP_CONFIG_ATTENDANCE_IMAGE_HTTP_TIMEOUT_MS;
    config.keep_alive_enable = false;

    client = esp_http_client_init(&config);
    if (client == NULL)
    {
        ESP_LOGE(TAG, "http client init failed");
        attendance_image_client_set_error(&info, ATTENDANCE_IMAGE_RESULT_NET_ERROR, "Client init fail");
        attendance_image_client_store_last_info(&info);
        *result = info.result;
        return ESP_FAIL;
    }

    esp_http_client_set_header(client, "Content-Type", content_type);
    esp_http_client_set_header(client, "Accept", "application/json");

    ret = esp_http_client_open(client, total_len);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "open http connection failed: %s", esp_err_to_name(ret));
        attendance_image_client_set_error(&info, ATTENDANCE_IMAGE_RESULT_NET_ERROR, esp_err_to_name(ret));
        esp_http_client_cleanup(client);
        attendance_image_client_store_last_info(&info);
        *result = info.result;
        return ret;
    }

    ret = attendance_image_client_write_all(client, part_device, prefix_len_1);
    if (ret == ESP_OK)
    {
        ret = attendance_image_client_write_all(client, part_timestamp, prefix_len_2);
    }
    if (ret == ESP_OK)
    {
        ret = attendance_image_client_write_all(client, part_file_header, prefix_len_3);
    }
    if (ret == ESP_OK)
    {
        ret = attendance_image_client_write_all(client, (const char *)frame->buf, (int)frame->len);
    }
    if (ret == ESP_OK)
    {
        ret = attendance_image_client_write_all(client, part_end, suffix_len);
    }
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "write multipart request failed");
        attendance_image_client_set_error(&info, ATTENDANCE_IMAGE_RESULT_UPLOAD_FAIL, "Write request fail");
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        attendance_image_client_store_last_info(&info);
        *result = info.result;
        return ret;
    }

    if (esp_http_client_fetch_headers(client) < 0)
    {
        ESP_LOGW(TAG, "fetch response headers failed, continue reading body");
    }

    info.http_status = esp_http_client_get_status_code(client);
    read_len = esp_http_client_read_response(client, response.payload, sizeof(response.payload) - 1);
    if (read_len < 0)
    {
        ESP_LOGE(TAG, "read response body failed");
        attendance_image_client_set_error(&info, ATTENDANCE_IMAGE_RESULT_NET_ERROR, "Read response fail");
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        attendance_image_client_store_last_info(&info);
        *result = info.result;
        return ESP_FAIL;
    }

    response.length = (size_t)read_len;
    response.payload[response.length] = '\0';
    response.overflow = (read_len >= (int)(sizeof(response.payload) - 1));

    ESP_LOGI(TAG, "http status: %d", info.http_status);
    ESP_LOGI(TAG, "response json: %s", response.payload[0] != '\0' ? response.payload : "<empty>");

    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    if (info.http_status < 200 || info.http_status >= 300)
    {
        attendance_image_client_set_error(&info, ATTENDANCE_IMAGE_RESULT_UPLOAD_FAIL, "HTTP status fail");
        attendance_image_client_store_last_info(&info);
        *result = info.result;
        return ESP_FAIL;
    }

    ret = attendance_image_client_parse_response(response.payload, &info);
    if (ret != ESP_OK)
    {
        attendance_image_client_set_error(&info, ATTENDANCE_IMAGE_RESULT_PARSE_ERROR, "Parse Error");
    }

    attendance_image_client_store_last_info(&info);
    *result = info.result;
    return ret;
}

static void attendance_image_client_task(void *arg)
{
    uint8_t request_token = 0;

    (void)arg;

    while (1)
    {
        camera_frame_t frame = {0};
        attendance_image_result_t result = ATTENDANCE_IMAGE_RESULT_FAILED;
        esp_err_t ret;

        if (xQueueReceive(s_attendance_image_client.request_queue, &request_token, portMAX_DELAY) != pdTRUE)
        {
            continue;
        }

        display_status_show("Capturing...", "Please wait");
        ret = camera_capture_apply_upload_profile();
        if (ret == ESP_OK)
        {
            ret = camera_capture_discard_frames(3, 40);
        }
        if (ret == ESP_OK)
        {
            ret = camera_capture_take(&frame);
        }
        if (ret != ESP_OK)
        {
            attendance_image_client_info_t info = {
                .result = ATTENDANCE_IMAGE_RESULT_UPLOAD_FAIL,
                .http_status = 0,
                .image_size = 0,
                .user = "",
                .type = "",
                .error = "Capture fail",
            };

            ESP_LOGE(TAG, "capture failed: %s", esp_err_to_name(ret));
            attendance_image_client_store_last_info(&info);
            display_status_show("Upload Fail", "");
            continue;
        }

        display_status_show("Uploading...", "Please wait");
        ret = attendance_image_client_submit_frame(&frame, &result);
        camera_capture_release(&frame);

        if (ret != ESP_OK)
        {
            ESP_LOGW(TAG, "capture upload flow failed: %s", esp_err_to_name(ret));
        }

        display_status_show(attendance_image_client_result_text(result), "");
    }
}

esp_err_t attendance_image_client_init(void)
{
    if (s_attendance_image_client.initialized)
    {
        return ESP_OK;
    }

    s_attendance_image_client.request_queue = xQueueCreate(APP_CONFIG_ATTENDANCE_IMAGE_QUEUE_LENGTH, sizeof(uint8_t));
    if (s_attendance_image_client.request_queue == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    s_attendance_image_client.info_mutex = xSemaphoreCreateMutex();
    if (s_attendance_image_client.info_mutex == NULL)
    {
        vQueueDelete(s_attendance_image_client.request_queue);
        s_attendance_image_client.request_queue = NULL;
        return ESP_ERR_NO_MEM;
    }

    if (xTaskCreate(attendance_image_client_task,
                    "att_img",
                    ATTENDANCE_IMAGE_CLIENT_TASK_STACK_SIZE,
                    NULL,
                    ATTENDANCE_IMAGE_CLIENT_TASK_PRIORITY,
                    NULL) != pdPASS)
    {
        vSemaphoreDelete(s_attendance_image_client.info_mutex);
        vQueueDelete(s_attendance_image_client.request_queue);
        s_attendance_image_client.info_mutex = NULL;
        s_attendance_image_client.request_queue = NULL;
        return ESP_ERR_NO_MEM;
    }

    s_attendance_image_client.initialized = true;
    ESP_LOGI(TAG, "attendance image client initialized");
    return ESP_OK;
}

esp_err_t attendance_image_client_request(void)
{
    uint8_t request_token = 1;

    if (!s_attendance_image_client.initialized)
    {
        esp_err_t ret = attendance_image_client_init();
        if (ret != ESP_OK)
        {
            return ret;
        }
    }

    if (xQueueSend(s_attendance_image_client.request_queue, &request_token, 0) != pdTRUE)
    {
        ESP_LOGW(TAG, "attendance image request queue full");
        return ESP_ERR_TIMEOUT;
    }

    return ESP_OK;
}

esp_err_t attendance_image_client_get_last_info(attendance_image_client_info_t *info)
{
    if (info == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    if (s_attendance_image_client.info_mutex == NULL)
    {
        *info = s_last_info;
        return ESP_OK;
    }

    if (xSemaphoreTake(s_attendance_image_client.info_mutex, portMAX_DELAY) == pdTRUE)
    {
        *info = s_last_info;
        xSemaphoreGive(s_attendance_image_client.info_mutex);
        return ESP_OK;
    }

    return ESP_FAIL;
}


