#include "attendance_image_client.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "cJSON.h"
#include "app_config.h"
#include "device_sync.h"
#include "camera_capture.h"
#include "display_status.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"

#define ATTENDANCE_IMAGE_CLIENT_TASK_STACK_SIZE       9216
#define ATTENDANCE_IMAGE_CLIENT_TASK_PRIORITY         5
#define ATTENDANCE_IMAGE_CLIENT_RESPONSE_BUFFER_SIZE  1024
#define ATTENDANCE_IMAGE_CLIENT_BOUNDARY_LEN          48
#define ATTENDANCE_IMAGE_CLIENT_DEVICE_CODE_LEN       64
#define ATTENDANCE_IMAGE_CLIENT_SM4_BLOCK_SIZE        16
#define ATTENDANCE_IMAGE_CLIENT_SM4_ROUND_COUNT       32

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

static const uint8_t s_sm4_sbox[256] = {
    0xd6, 0x90, 0xe9, 0xfe, 0xcc, 0xe1, 0x3d, 0xb7, 0x16, 0xb6, 0x14, 0xc2, 0x28, 0xfb, 0x2c, 0x05,
    0x2b, 0x67, 0x9a, 0x76, 0x2a, 0xbe, 0x04, 0xc3, 0xaa, 0x44, 0x13, 0x26, 0x49, 0x86, 0x06, 0x99,
    0x9c, 0x42, 0x50, 0xf4, 0x91, 0xef, 0x98, 0x7a, 0x33, 0x54, 0x0b, 0x43, 0xed, 0xcf, 0xac, 0x62,
    0xe4, 0xb3, 0x1c, 0xa9, 0xc9, 0x08, 0xe8, 0x95, 0x80, 0xdf, 0x94, 0xfa, 0x75, 0x8f, 0x3f, 0xa6,
    0x47, 0x07, 0xa7, 0xfc, 0xf3, 0x73, 0x17, 0xba, 0x83, 0x59, 0x3c, 0x19, 0xe6, 0x85, 0x4f, 0xa8,
    0x68, 0x6b, 0x81, 0xb2, 0x71, 0x64, 0xda, 0x8b, 0xf8, 0xeb, 0x0f, 0x4b, 0x70, 0x56, 0x9d, 0x35,
    0x1e, 0x24, 0x0e, 0x5e, 0x63, 0x58, 0xd1, 0xa2, 0x25, 0x22, 0x7c, 0x3b, 0x01, 0x21, 0x78, 0x87,
    0xd4, 0x00, 0x46, 0x57, 0x9f, 0xd3, 0x27, 0x52, 0x4c, 0x36, 0x02, 0xe7, 0xa0, 0xc4, 0xc8, 0x9e,
    0xea, 0xbf, 0x8a, 0xd2, 0x40, 0xc7, 0x38, 0xb5, 0xa3, 0xf7, 0xf2, 0xce, 0xf9, 0x61, 0x15, 0xa1,
    0xe0, 0xae, 0x5d, 0xa4, 0x9b, 0x34, 0x1a, 0x55, 0xad, 0x93, 0x32, 0x30, 0xf5, 0x8c, 0xb1, 0xe3,
    0x1d, 0xf6, 0xe2, 0x2e, 0x82, 0x66, 0xca, 0x60, 0xc0, 0x29, 0x23, 0xab, 0x0d, 0x53, 0x4e, 0x6f,
    0xd5, 0xdb, 0x37, 0x45, 0xde, 0xfd, 0x8e, 0x2f, 0x03, 0xff, 0x6a, 0x72, 0x6d, 0x6c, 0x5b, 0x51,
    0x8d, 0x1b, 0xaf, 0x92, 0xbb, 0xdd, 0xbc, 0x7f, 0x11, 0xd9, 0x5c, 0x41, 0x1f, 0x10, 0x5a, 0xd8,
    0x0a, 0xc1, 0x31, 0x88, 0xa5, 0xcd, 0x7b, 0xbd, 0x2d, 0x74, 0xd0, 0x12, 0xb8, 0xe5, 0xb4, 0xb0,
    0x89, 0x69, 0x97, 0x4a, 0x0c, 0x96, 0x77, 0x7e, 0x65, 0xb9, 0xf1, 0x09, 0xc5, 0x6e, 0xc6, 0x84,
    0x18, 0xf0, 0x7d, 0xec, 0x3a, 0xdc, 0x4d, 0x20, 0x79, 0xee, 0x5f, 0x3e, 0xd7, 0xcb, 0x39, 0x48,
};

static const uint32_t s_sm4_fk[4] = {
    0xa3b1bac6U, 0x56aa3350U, 0x677d9197U, 0xb27022dcU,
};

static const uint32_t s_sm4_ck[ATTENDANCE_IMAGE_CLIENT_SM4_ROUND_COUNT] = {
    0x00070e15U, 0x1c232a31U, 0x383f464dU, 0x545b6269U,
    0x70777e85U, 0x8c939aa1U, 0xa8afb6bdU, 0xc4cbd2d9U,
    0xe0e7eef5U, 0xfc030a11U, 0x181f262dU, 0x343b4249U,
    0x50575e65U, 0x6c737a81U, 0x888f969dU, 0xa4abb2b9U,
    0xc0c7ced5U, 0xdce3eaf1U, 0xf8ff060dU, 0x141b2229U,
    0x30373e45U, 0x4c535a61U, 0x686f767dU, 0x848b9299U,
    0xa0a7aeb5U, 0xbcc3cad1U, 0xd8dfe6edU, 0xf4fb0209U,
    0x10171e25U, 0x2c333a41U, 0x484f565dU, 0x646b7279U,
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

static uint32_t attendance_image_client_rotl32(uint32_t value, uint32_t bits)
{
    return (value << bits) | (value >> (32U - bits));
}

static uint32_t attendance_image_client_load_be32(const uint8_t *src)
{
    return ((uint32_t)src[0] << 24) |
           ((uint32_t)src[1] << 16) |
           ((uint32_t)src[2] << 8) |
           (uint32_t)src[3];
}

static void attendance_image_client_store_be32(uint32_t value, uint8_t *dst)
{
    dst[0] = (uint8_t)(value >> 24);
    dst[1] = (uint8_t)(value >> 16);
    dst[2] = (uint8_t)(value >> 8);
    dst[3] = (uint8_t)value;
}

static uint32_t attendance_image_client_sm4_tau(uint32_t input)
{
    uint8_t a0 = s_sm4_sbox[(input >> 24) & 0xFFU];
    uint8_t a1 = s_sm4_sbox[(input >> 16) & 0xFFU];
    uint8_t a2 = s_sm4_sbox[(input >> 8) & 0xFFU];
    uint8_t a3 = s_sm4_sbox[input & 0xFFU];

    return ((uint32_t)a0 << 24) |
           ((uint32_t)a1 << 16) |
           ((uint32_t)a2 << 8) |
           (uint32_t)a3;
}

static uint32_t attendance_image_client_sm4_l(uint32_t input)
{
    return input ^
           attendance_image_client_rotl32(input, 2U) ^
           attendance_image_client_rotl32(input, 10U) ^
           attendance_image_client_rotl32(input, 18U) ^
           attendance_image_client_rotl32(input, 24U);
}

static uint32_t attendance_image_client_sm4_l_prime(uint32_t input)
{
    return input ^
           attendance_image_client_rotl32(input, 13U) ^
           attendance_image_client_rotl32(input, 23U);
}

static void attendance_image_client_sm4_setkey(const uint8_t key[ATTENDANCE_IMAGE_CLIENT_SM4_BLOCK_SIZE],
                                               uint32_t round_keys[ATTENDANCE_IMAGE_CLIENT_SM4_ROUND_COUNT])
{
    uint32_t k[36] = {0};
    int i;

    for (i = 0; i < 4; ++i)
    {
        k[i] = attendance_image_client_load_be32(key + (i * 4)) ^ s_sm4_fk[i];
    }

    for (i = 0; i < ATTENDANCE_IMAGE_CLIENT_SM4_ROUND_COUNT; ++i)
    {
        uint32_t mix = k[i + 1] ^ k[i + 2] ^ k[i + 3] ^ s_sm4_ck[i];
        uint32_t transformed = attendance_image_client_sm4_tau(mix);
        k[i + 4] = k[i] ^ attendance_image_client_sm4_l_prime(transformed);
        round_keys[i] = k[i + 4];
    }
}

static void attendance_image_client_sm4_encrypt_block(const uint8_t in[ATTENDANCE_IMAGE_CLIENT_SM4_BLOCK_SIZE],
                                                      uint8_t out[ATTENDANCE_IMAGE_CLIENT_SM4_BLOCK_SIZE],
                                                      const uint32_t round_keys[ATTENDANCE_IMAGE_CLIENT_SM4_ROUND_COUNT])
{
    uint32_t x[36] = {0};
    int i;

    for (i = 0; i < 4; ++i)
    {
        x[i] = attendance_image_client_load_be32(in + (i * 4));
    }

    for (i = 0; i < ATTENDANCE_IMAGE_CLIENT_SM4_ROUND_COUNT; ++i)
    {
        uint32_t mix = x[i + 1] ^ x[i + 2] ^ x[i + 3] ^ round_keys[i];
        uint32_t transformed = attendance_image_client_sm4_tau(mix);
        x[i + 4] = x[i] ^ attendance_image_client_sm4_l(transformed);
    }

    for (i = 0; i < 4; ++i)
    {
        attendance_image_client_store_be32(x[35 - i], out + (i * 4));
    }
}

static void attendance_image_client_hex_encode_upper(const uint8_t *src, size_t src_len, char *dst)
{
    static const char *hex = "0123456789ABCDEF";
    size_t i;

    for (i = 0; i < src_len; ++i)
    {
        dst[i * 2U] = hex[(src[i] >> 4) & 0x0FU];
        dst[i * 2U + 1U] = hex[src[i] & 0x0FU];
    }
    dst[src_len * 2U] = '\0';
}

static esp_err_t attendance_image_client_get_device_mac_string(char *mac_text, size_t mac_text_size)
{
    uint8_t mac[6] = {0};
    int written;

    if (mac_text == NULL || mac_text_size < 18U)
    {
        return ESP_ERR_INVALID_ARG;
    }

    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK)
    {
        return ESP_FAIL;
    }

    written = snprintf(mac_text,
                       mac_text_size,
                       "%02X:%02X:%02X:%02X:%02X:%02X",
                       mac[0],
                       mac[1],
                       mac[2],
                       mac[3],
                       mac[4],
                       mac[5]);
    if (written <= 0 || (size_t)written >= mac_text_size)
    {
        return ESP_FAIL;
    }

    return ESP_OK;
}

static esp_err_t attendance_image_client_build_device_code(char *device_code, size_t device_code_size)
{
    uint32_t round_keys[ATTENDANCE_IMAGE_CLIENT_SM4_ROUND_COUNT] = {0};
    uint8_t key[ATTENDANCE_IMAGE_CLIENT_SM4_BLOCK_SIZE] = {0};
    uint8_t plain[32] = {0};
    uint8_t cipher[32] = {0};
    char mac_text[18] = {0};
    size_t mac_len;
    size_t padded_len;
    size_t padding_len;
    size_t offset;
    size_t key_len = strlen(APP_CONFIG_DEVICE_CODE_SM4_KEY);

    if (device_code == NULL || device_code_size < (ATTENDANCE_IMAGE_CLIENT_DEVICE_CODE_LEN + 1U))
    {
        return ESP_ERR_INVALID_ARG;
    }

    if (key_len != ATTENDANCE_IMAGE_CLIENT_SM4_BLOCK_SIZE)
    {
        ESP_LOGE(TAG, "invalid SM4 key length: %u", (unsigned int)key_len);
        return ESP_ERR_INVALID_SIZE;
    }

    if (attendance_image_client_get_device_mac_string(mac_text, sizeof(mac_text)) != ESP_OK)
    {
        return ESP_FAIL;
    }

    mac_len = strlen(mac_text);
    padded_len = ((mac_len / ATTENDANCE_IMAGE_CLIENT_SM4_BLOCK_SIZE) + 1U) * ATTENDANCE_IMAGE_CLIENT_SM4_BLOCK_SIZE;
    if (padded_len > sizeof(plain))
    {
        return ESP_ERR_INVALID_SIZE;
    }

    memcpy(key, APP_CONFIG_DEVICE_CODE_SM4_KEY, ATTENDANCE_IMAGE_CLIENT_SM4_BLOCK_SIZE);
    memcpy(plain, mac_text, mac_len);
    padding_len = padded_len - mac_len;
    memset(plain + mac_len, (int)padding_len, padding_len);

    attendance_image_client_sm4_setkey(key, round_keys);
    for (offset = 0; offset < padded_len; offset += ATTENDANCE_IMAGE_CLIENT_SM4_BLOCK_SIZE)
    {
        attendance_image_client_sm4_encrypt_block(plain + offset, cipher + offset, round_keys);
    }

    attendance_image_client_hex_encode_upper(cipher, padded_len, device_code);
    return ESP_OK;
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
    const char *msg_text = NULL;
    int business_code = 0;
    bool has_business_code = false;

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

    if (cJSON_IsNumber(code_item))
    {
        business_code = code_item->valueint;
        has_business_code = true;
    }
    else if (cJSON_IsString(code_item) && code_item->valuestring != NULL)
    {
        business_code = atoi(code_item->valuestring);
        has_business_code = true;
    }

    if (cJSON_IsString(msg_item) && msg_item->valuestring != NULL)
    {
        msg_text = msg_item->valuestring;
    }

    if (cJSON_IsString(result_item) && result_item->valuestring != NULL)
    {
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
                 "upload result: code=%d msg=%s result=%s user=%s type=%s",
                 has_business_code ? business_code : 0,
                 msg_text != NULL ? msg_text : "",
                 result_text,
                 info->user,
                 info->type);
        cJSON_Delete(root);
        return ESP_OK;
    }

    if (has_business_code)
    {
        info->result = (business_code == 200) ? ATTENDANCE_IMAGE_RESULT_SUCCESS : ATTENDANCE_IMAGE_RESULT_FAILED;
        if (msg_text != NULL && business_code != 200)
        {
            strlcpy(info->error, msg_text, sizeof(info->error));
        }
        else
        {
            info->error[0] = '\0';
        }

        ESP_LOGI(TAG,
                 "upload result: code=%d msg=%s",
                 business_code,
                 msg_text != NULL ? msg_text : "");
        cJSON_Delete(root);
        return ESP_OK;
    }

    ESP_LOGE(TAG, "response missing data.result and code");
    cJSON_Delete(root);
    return ESP_FAIL;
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
    char content_type[96] = {0};
    char device_code[ATTENDANCE_IMAGE_CLIENT_DEVICE_CODE_LEN + 1] = {0};
    char outbound_ip[32] = {0};
    char part_device_code[224] = {0};
    char part_outbound_ip[160] = {0};
    char part_file_header[256] = {0};
    char part_end[64] = {0};
    int prefix_len_1;
    int prefix_len_ip;
    int prefix_len_2;
    int suffix_len;
    int total_len;
    int read_len;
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

    ret = attendance_image_client_build_device_code(device_code, sizeof(device_code));
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "build deviceCode failed: %s", esp_err_to_name(ret));
        attendance_image_client_set_error(&info, ATTENDANCE_IMAGE_RESULT_UPLOAD_FAIL, "Device code fail");
        attendance_image_client_store_last_info(&info);
        *result = info.result;
        return ret;
    }

    snprintf(boundary, sizeof(boundary), "----ClockInBoundary%lld", esp_timer_get_time());
    snprintf(outbound_ip, sizeof(outbound_ip), "%s", device_sync_get_public_ip() != NULL ? device_sync_get_public_ip() : "");
    snprintf(content_type, sizeof(content_type), "multipart/form-data; boundary=%s", boundary);

    prefix_len_1 = snprintf(part_device_code,
                            sizeof(part_device_code),
                            "--%s\r\n"
                            "Content-Disposition: form-data; name=\"deviceCode\"\r\n\r\n"
                            "%s\r\n",
                            boundary,
                            device_code);
    prefix_len_ip = snprintf(part_outbound_ip,
                             sizeof(part_outbound_ip),
                             "--%s\r\n"
                             "Content-Disposition: form-data; name=\"outboundIP\"\r\n\r\n"
                             "%s\r\n",
                             boundary,
                             outbound_ip);
    prefix_len_2 = snprintf(part_file_header,
                            sizeof(part_file_header),
                            "--%s\r\n"
                            "Content-Disposition: form-data; name=\"image\"; filename=\"image.jpg\"\r\n"
                            "Content-Type: image/jpeg\r\n\r\n",
                            boundary);
    suffix_len = snprintf(part_end, sizeof(part_end), "\r\n--%s--\r\n", boundary);

    if (prefix_len_1 <= 0 || prefix_len_ip <= 0 || prefix_len_2 <= 0 || suffix_len <= 0)
    {
        attendance_image_client_set_error(&info, ATTENDANCE_IMAGE_RESULT_UPLOAD_FAIL, "Boundary build fail");
        attendance_image_client_store_last_info(&info);
        *result = info.result;
        return ESP_FAIL;
    }

    total_len = prefix_len_1 + prefix_len_ip + prefix_len_2 + (int)frame->len + suffix_len;

    ESP_LOGI(TAG, "image frame: %ux%u len=%u bytes",
             frame->width,
             frame->height,
             (unsigned int)frame->len);
    ESP_LOGI(TAG, "deviceCode len: %u", (unsigned int)strlen(device_code));
    ESP_LOGI(TAG, "outboundIP: %s", outbound_ip[0] != '\0' ? outbound_ip : "<empty>");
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

    ret = attendance_image_client_write_all(client, part_device_code, prefix_len_1);
    if (ret == ESP_OK)
    {
        ret = attendance_image_client_write_all(client, part_outbound_ip, prefix_len_ip);
    }
    if (ret == ESP_OK)
    {
        ret = attendance_image_client_write_all(client, part_file_header, prefix_len_2);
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
