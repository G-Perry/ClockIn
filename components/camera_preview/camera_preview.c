#include "camera_preview.h"

#include <stdbool.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "app_config.h"
#include "camera_capture.h"
#include "clockin_flow.h"
#include "display_status.h"
#include "esp_camera.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "img_converters.h"
#include "lcd.h"
#include "startup_status.h"
#include "ui_menu.h"

#define CAMERA_PREVIEW_WIDTH                 320
#define CAMERA_PREVIEW_HEIGHT                240
#define CAMERA_PREVIEW_BUFFER_SIZE           (CAMERA_PREVIEW_WIDTH * CAMERA_PREVIEW_HEIGHT * 2)
#define CAMERA_PREVIEW_RGB888_BUFFER_SIZE    (CAMERA_PREVIEW_WIDTH * CAMERA_PREVIEW_HEIGHT * 3)
#define CAMERA_PREVIEW_TASK_STACK_SIZE       6144
#define CAMERA_PREVIEW_TASK_PRIORITY         4
#define CAMERA_PREVIEW_FACE_BOX_HOLD_MS      600
#define CAMERA_PREVIEW_FACE_BOX_COLOR        GREEN
#define CAMERA_PREVIEW_FACE_BOX_THICKNESS    2

typedef struct
{
    bool initialized;
    bool active;
    bool starting;
    bool busy;
    SemaphoreHandle_t mutex;
    TaskHandle_t task_handle;
    uint8_t *rgb565_buffer;
    size_t rgb565_buffer_size;
    uint8_t *rgb888_work_buffer;
    size_t rgb888_work_buffer_size;
    uint8_t *latest_rgb888_buffer;
    size_t latest_rgb888_capacity;
    size_t latest_rgb888_len;
    uint16_t latest_width;
    uint16_t latest_height;
    pixformat_t latest_format;
    uint32_t latest_sequence;
    bool face_box_valid;
    int face_box_x0;
    int face_box_y0;
    int face_box_x1;
    int face_box_y1;
    TickType_t face_box_expire_tick;
} camera_preview_context_t;

static const char *TAG = "camera_preview";
static camera_preview_context_t s_camera_preview = {0};
static void camera_preview_set_busy(bool busy)
{
    if (!s_camera_preview.initialized || s_camera_preview.mutex == NULL)
    {
        return;
    }

    if (xSemaphoreTake(s_camera_preview.mutex, portMAX_DELAY) == pdTRUE)
    {
        s_camera_preview.busy = busy;
        xSemaphoreGive(s_camera_preview.mutex);
    }
}

static void camera_preview_rgb888_to_rgb565_be(const uint8_t *src, uint8_t *dst, size_t pixel_count)
{
    size_t index;

    for (index = 0; index < pixel_count; ++index)
    {
        uint8_t b = src[index * 3U + 0U];
        uint8_t g = src[index * 3U + 1U];
        uint8_t r = src[index * 3U + 2U];
        uint16_t value = (uint16_t)(((uint16_t)(r & 0xF8U) << 8) |
                                    ((uint16_t)(g & 0xFCU) << 3) |
                                    ((uint16_t)b >> 3));
        dst[index * 2U + 0U] = (uint8_t)(value >> 8);
        dst[index * 2U + 1U] = (uint8_t)(value & 0xFFU);
    }
}

static void camera_preview_rgb565_set_pixel(uint8_t *buffer, uint16_t width, uint16_t x, uint16_t y, uint16_t color)
{
    size_t offset = ((size_t)y * width + x) * 2U;
    buffer[offset] = (uint8_t)(color >> 8);
    buffer[offset + 1U] = (uint8_t)(color & 0xFFU);
}

static void camera_preview_rgb565_draw_hline(uint8_t *buffer,
                                             uint16_t width,
                                             uint16_t height,
                                             int x0,
                                             int x1,
                                             int y,
                                             uint16_t color)
{
    int x;

    if (y < 0 || y >= (int)height)
    {
        return;
    }

    if (x0 > x1)
    {
        int tmp = x0;
        x0 = x1;
        x1 = tmp;
    }

    if (x0 < 0)
    {
        x0 = 0;
    }
    if (x1 >= (int)width)
    {
        x1 = (int)width - 1;
    }

    for (x = x0; x <= x1; ++x)
    {
        camera_preview_rgb565_set_pixel(buffer, width, (uint16_t)x, (uint16_t)y, color);
    }
}

static void camera_preview_rgb565_draw_vline(uint8_t *buffer,
                                             uint16_t width,
                                             uint16_t height,
                                             int x,
                                             int y0,
                                             int y1,
                                             uint16_t color)
{
    int y;

    if (x < 0 || x >= (int)width)
    {
        return;
    }

    if (y0 > y1)
    {
        int tmp = y0;
        y0 = y1;
        y1 = tmp;
    }

    if (y0 < 0)
    {
        y0 = 0;
    }
    if (y1 >= (int)height)
    {
        y1 = (int)height - 1;
    }

    for (y = y0; y <= y1; ++y)
    {
        camera_preview_rgb565_set_pixel(buffer, width, (uint16_t)x, (uint16_t)y, color);
    }
}

static void camera_preview_draw_face_box(uint8_t *buffer,
                                         uint16_t width,
                                         uint16_t height,
                                         int x0,
                                         int y0,
                                         int x1,
                                         int y1)
{
    int i;

    if (buffer == NULL || x1 <= x0 || y1 <= y0)
    {
        return;
    }

    for (i = 0; i < CAMERA_PREVIEW_FACE_BOX_THICKNESS; ++i)
    {
        camera_preview_rgb565_draw_hline(buffer, width, height, x0, x1, y0 + i, CAMERA_PREVIEW_FACE_BOX_COLOR);
        camera_preview_rgb565_draw_hline(buffer, width, height, x0, x1, y1 - i, CAMERA_PREVIEW_FACE_BOX_COLOR);
        camera_preview_rgb565_draw_vline(buffer, width, height, x0 + i, y0, y1, CAMERA_PREVIEW_FACE_BOX_COLOR);
        camera_preview_rgb565_draw_vline(buffer, width, height, x1 - i, y0, y1, CAMERA_PREVIEW_FACE_BOX_COLOR);
    }
}

static bool camera_preview_get_face_box_snapshot(int *x0, int *y0, int *x1, int *y1)
{
    bool valid = false;

    if (xSemaphoreTake(s_camera_preview.mutex, portMAX_DELAY) != pdTRUE)
    {
        return false;
    }

    if (s_camera_preview.face_box_valid)
    {
        TickType_t now = xTaskGetTickCount();
        if (s_camera_preview.face_box_expire_tick == 0 || now < s_camera_preview.face_box_expire_tick)
        {
            *x0 = s_camera_preview.face_box_x0;
            *y0 = s_camera_preview.face_box_y0;
            *x1 = s_camera_preview.face_box_x1;
            *y1 = s_camera_preview.face_box_y1;
            valid = true;
        }
        else
        {
            s_camera_preview.face_box_valid = false;
        }
    }

    xSemaphoreGive(s_camera_preview.mutex);
    return valid;
}

static esp_err_t camera_preview_apply_profile(void)
{
    return camera_capture_init_preview_mode();
}

static esp_err_t camera_preview_ensure_rgb565_buffer(void)
{
    if (s_camera_preview.rgb565_buffer != NULL && s_camera_preview.rgb565_buffer_size >= CAMERA_PREVIEW_BUFFER_SIZE)
    {
        return ESP_OK;
    }

    if (s_camera_preview.rgb565_buffer != NULL)
    {
        heap_caps_free(s_camera_preview.rgb565_buffer);
        s_camera_preview.rgb565_buffer = NULL;
        s_camera_preview.rgb565_buffer_size = 0;
    }

    s_camera_preview.rgb565_buffer = (uint8_t *)heap_caps_malloc(CAMERA_PREVIEW_BUFFER_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_camera_preview.rgb565_buffer == NULL)
    {
        s_camera_preview.rgb565_buffer = (uint8_t *)heap_caps_malloc(CAMERA_PREVIEW_BUFFER_SIZE, MALLOC_CAP_8BIT);
    }

    if (s_camera_preview.rgb565_buffer == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    s_camera_preview.rgb565_buffer_size = CAMERA_PREVIEW_BUFFER_SIZE;
    return ESP_OK;
}

static esp_err_t camera_preview_ensure_rgb888_work_buffer(void)
{
    if (s_camera_preview.rgb888_work_buffer != NULL && s_camera_preview.rgb888_work_buffer_size >= CAMERA_PREVIEW_RGB888_BUFFER_SIZE)
    {
        return ESP_OK;
    }

    if (s_camera_preview.rgb888_work_buffer != NULL)
    {
        heap_caps_free(s_camera_preview.rgb888_work_buffer);
        s_camera_preview.rgb888_work_buffer = NULL;
        s_camera_preview.rgb888_work_buffer_size = 0;
    }

    s_camera_preview.rgb888_work_buffer = (uint8_t *)heap_caps_malloc(CAMERA_PREVIEW_RGB888_BUFFER_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_camera_preview.rgb888_work_buffer == NULL)
    {
        s_camera_preview.rgb888_work_buffer = (uint8_t *)heap_caps_malloc(CAMERA_PREVIEW_RGB888_BUFFER_SIZE, MALLOC_CAP_8BIT);
    }

    if (s_camera_preview.rgb888_work_buffer == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    s_camera_preview.rgb888_work_buffer_size = CAMERA_PREVIEW_RGB888_BUFFER_SIZE;
    return ESP_OK;
}

static esp_err_t camera_preview_ensure_latest_rgb888_buffer(size_t required_size)
{
    if (s_camera_preview.latest_rgb888_buffer != NULL && s_camera_preview.latest_rgb888_capacity >= required_size)
    {
        return ESP_OK;
    }

    if (s_camera_preview.latest_rgb888_buffer != NULL)
    {
        heap_caps_free(s_camera_preview.latest_rgb888_buffer);
        s_camera_preview.latest_rgb888_buffer = NULL;
        s_camera_preview.latest_rgb888_capacity = 0;
        s_camera_preview.latest_rgb888_len = 0;
    }

    s_camera_preview.latest_rgb888_buffer = (uint8_t *)heap_caps_malloc(required_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_camera_preview.latest_rgb888_buffer == NULL)
    {
        s_camera_preview.latest_rgb888_buffer = (uint8_t *)heap_caps_malloc(required_size, MALLOC_CAP_8BIT);
    }

    if (s_camera_preview.latest_rgb888_buffer == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    s_camera_preview.latest_rgb888_capacity = required_size;
    return ESP_OK;
}

static bool camera_preview_should_render(void)
{
    return !startup_status_is_active() && !clockin_flow_is_busy() && ui_menu_is_standby_active();
}

static bool camera_preview_frame_is_valid_jpeg(const camera_frame_t *frame)
{
    if (frame == NULL || frame->buf == NULL || frame->len < 4)
    {
        return false;
    }

    return frame->buf[0] == 0xFF &&
           frame->buf[1] == 0xD8 &&
           frame->buf[frame->len - 2] == 0xFF &&
           frame->buf[frame->len - 1] == 0xD9;
}

static esp_err_t camera_preview_store_latest_rgb888(const uint8_t *buffer, size_t len, uint16_t width, uint16_t height)
{
    esp_err_t ret = ESP_OK;

    if (buffer == NULL || len == 0)
    {
        return ESP_ERR_INVALID_ARG;
    }

    if (xSemaphoreTake(s_camera_preview.mutex, portMAX_DELAY) != pdTRUE)
    {
        return ESP_ERR_TIMEOUT;
    }

    ret = camera_preview_ensure_latest_rgb888_buffer(len);
    if (ret == ESP_OK)
    {
        memcpy(s_camera_preview.latest_rgb888_buffer, buffer, len);
        s_camera_preview.latest_rgb888_len = len;
        s_camera_preview.latest_width = width;
        s_camera_preview.latest_height = height;
        s_camera_preview.latest_format = PIXFORMAT_RGB888;
        s_camera_preview.latest_sequence++;
        if (s_camera_preview.latest_sequence == 0)
        {
            s_camera_preview.latest_sequence = 1;
        }
    }

    xSemaphoreGive(s_camera_preview.mutex);
    return ret;
}

static void camera_preview_task(void *arg)
{
    uint32_t decode_fail_count = 0;

    (void)arg;

    while (1)
    {
        bool active = false;

        if (xSemaphoreTake(s_camera_preview.mutex, portMAX_DELAY) == pdTRUE)
        {
            active = s_camera_preview.active;
            xSemaphoreGive(s_camera_preview.mutex);
        }

        if (!active)
        {
            decode_fail_count = 0;
            vTaskDelay(pdMS_TO_TICKS(60));
            continue;
        }

        camera_frame_t frame = {0};
        camera_preview_set_busy(true);
        esp_err_t ret = camera_capture_take(&frame);
        if (ret != ESP_OK)
        {
            camera_preview_set_busy(false);
            ESP_LOGW(TAG, "preview capture failed: %s", esp_err_to_name(ret));
            vTaskDelay(pdMS_TO_TICKS(150));
            continue;
        }

        if (frame.format != PIXFORMAT_JPEG)
        {
            camera_preview_set_busy(false);
            ESP_LOGW(TAG, "preview frame format unsupported: %d", (int)frame.format);
            camera_capture_release(&frame);
            camera_preview_set_busy(false);
            vTaskDelay(pdMS_TO_TICKS(150));
            continue;
        }

        if (!camera_preview_frame_is_valid_jpeg(&frame))
        {
            decode_fail_count++;
            if (decode_fail_count == 1U || (decode_fail_count % 10U) == 0U)
            {
                ESP_LOGW(TAG, "skip invalid jpeg frame, len=%u fail_count=%u", (unsigned int)frame.len, (unsigned int)decode_fail_count);
            }
            camera_capture_release(&frame);
            camera_preview_set_busy(false);
            vTaskDelay(pdMS_TO_TICKS(80));
            continue;
        }

        if (frame.width != CAMERA_PREVIEW_WIDTH || frame.height != CAMERA_PREVIEW_HEIGHT)
        {
            ESP_LOGW(TAG, "preview frame size unexpected: %ux%u", frame.width, frame.height);
        }

        if (!fmt2rgb888(frame.buf, frame.len, frame.format, s_camera_preview.rgb888_work_buffer))
        {
            decode_fail_count++;
            if (decode_fail_count == 1U || (decode_fail_count % 10U) == 0U)
            {
                ESP_LOGW(TAG, "preview decode failed, fail_count=%u", (unsigned int)decode_fail_count);
            }
            camera_capture_release(&frame);
            camera_preview_set_busy(false);
            vTaskDelay(pdMS_TO_TICKS(80));
            continue;
        }

        decode_fail_count = 0;
        camera_preview_rgb888_to_rgb565_be(s_camera_preview.rgb888_work_buffer,
                                           s_camera_preview.rgb565_buffer,
                                           (size_t)frame.width * (size_t)frame.height);

        {
            int box_x0 = 0;
            int box_y0 = 0;
            int box_x1 = 0;
            int box_y1 = 0;
            if (camera_preview_get_face_box_snapshot(&box_x0, &box_y0, &box_x1, &box_y1))
            {
                camera_preview_draw_face_box(s_camera_preview.rgb565_buffer,
                                             frame.width,
                                             frame.height,
                                             box_x0,
                                             box_y0,
                                             box_x1,
                                             box_y1);
            }
        }

        ret = camera_preview_store_latest_rgb888(s_camera_preview.rgb888_work_buffer,
                                                 (size_t)frame.width * (size_t)frame.height * 3U,
                                                 frame.width,
                                                 frame.height);
        if (ret != ESP_OK)
        {
            ESP_LOGW(TAG, "store latest frame failed: %s", esp_err_to_name(ret));
        }

        if (camera_preview_should_render())
        {
            display_status_show_rgb565_frame(s_camera_preview.rgb565_buffer,
                                             (size_t)frame.width * (size_t)frame.height * 2U);
        }

        camera_capture_release(&frame);
            camera_preview_set_busy(false);
        vTaskDelay(pdMS_TO_TICKS(APP_CONFIG_CAMERA_PREVIEW_INTERVAL_MS));
    }
}

esp_err_t camera_preview_init(void)
{
    if (s_camera_preview.initialized)
    {
        return ESP_OK;
    }

    s_camera_preview.mutex = xSemaphoreCreateMutex();
    if (s_camera_preview.mutex == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    if (xTaskCreate(camera_preview_task,
                    "cam_preview",
                    CAMERA_PREVIEW_TASK_STACK_SIZE,
                    NULL,
                    CAMERA_PREVIEW_TASK_PRIORITY,
                    &s_camera_preview.task_handle) != pdPASS)
    {
        vSemaphoreDelete(s_camera_preview.mutex);
        s_camera_preview.mutex = NULL;
        return ESP_ERR_NO_MEM;
    }

    s_camera_preview.initialized = true;
    ESP_LOGI(TAG, "camera preview ready");
    return ESP_OK;
}

esp_err_t camera_preview_start(void)
{
    esp_err_t ret;
    bool already_active = false;

    if (!s_camera_preview.initialized)
    {
        ret = camera_preview_init();
        if (ret != ESP_OK)
        {
            return ret;
        }
    }

    if (xSemaphoreTake(s_camera_preview.mutex, portMAX_DELAY) == pdTRUE)
    {
        already_active = s_camera_preview.active || s_camera_preview.starting;
        if (!already_active)
        {
            s_camera_preview.starting = true;
        }
        xSemaphoreGive(s_camera_preview.mutex);
    }

    if (already_active)
    {
        return ESP_OK;
    }

    ret = camera_capture_init_preview_mode();
    if (ret != ESP_OK)
    {
        if (xSemaphoreTake(s_camera_preview.mutex, portMAX_DELAY) == pdTRUE)
        {
            s_camera_preview.starting = false;
            xSemaphoreGive(s_camera_preview.mutex);
        }
        return ret;
    }

    ret = camera_preview_ensure_rgb565_buffer();
    if (ret != ESP_OK)
    {
        if (xSemaphoreTake(s_camera_preview.mutex, portMAX_DELAY) == pdTRUE)
        {
            s_camera_preview.starting = false;
            xSemaphoreGive(s_camera_preview.mutex);
        }
        return ret;
    }

    ret = camera_preview_ensure_rgb888_work_buffer();
    if (ret != ESP_OK)
    {
        if (xSemaphoreTake(s_camera_preview.mutex, portMAX_DELAY) == pdTRUE)
        {
            s_camera_preview.starting = false;
            xSemaphoreGive(s_camera_preview.mutex);
        }
        return ret;
    }

    ret = camera_preview_ensure_latest_rgb888_buffer(CAMERA_PREVIEW_RGB888_BUFFER_SIZE);
    if (ret != ESP_OK)
    {
        if (xSemaphoreTake(s_camera_preview.mutex, portMAX_DELAY) == pdTRUE)
        {
            s_camera_preview.starting = false;
            xSemaphoreGive(s_camera_preview.mutex);
        }
        return ret;
    }

    ret = camera_preview_apply_profile();
    if (ret == ESP_OK)
    {
        ret = camera_capture_discard_frames(1, 20);
    }
    if (ret != ESP_OK)
    {
        if (xSemaphoreTake(s_camera_preview.mutex, portMAX_DELAY) == pdTRUE)
        {
            s_camera_preview.starting = false;
            xSemaphoreGive(s_camera_preview.mutex);
        }
        return ret;
    }

    if (xSemaphoreTake(s_camera_preview.mutex, portMAX_DELAY) == pdTRUE)
    {
        s_camera_preview.active = true;
        s_camera_preview.starting = false;
        xSemaphoreGive(s_camera_preview.mutex);
    }

    ESP_LOGI(TAG, "camera preview started");
    return ESP_OK;
}

void camera_preview_stop(void)
{
    bool was_active = false;

    if (!s_camera_preview.initialized || s_camera_preview.mutex == NULL)
    {
        return;
    }

    if (xSemaphoreTake(s_camera_preview.mutex, portMAX_DELAY) == pdTRUE)
    {
        was_active = s_camera_preview.active;
        s_camera_preview.active = false;
        s_camera_preview.starting = false;
        s_camera_preview.face_box_valid = false;
        s_camera_preview.face_box_expire_tick = 0;
        xSemaphoreGive(s_camera_preview.mutex);
    }

    if (was_active)
    {
        ESP_LOGI(TAG, "camera preview stopped");
    }
}

esp_err_t camera_preview_stop_and_wait(uint32_t timeout_ms)
{
    TickType_t start_tick = xTaskGetTickCount();

    camera_preview_stop();

    while (1)
    {
        bool busy = false;

        if (!s_camera_preview.initialized || s_camera_preview.mutex == NULL)
        {
            return ESP_OK;
        }

        if (xSemaphoreTake(s_camera_preview.mutex, portMAX_DELAY) == pdTRUE)
        {
            busy = s_camera_preview.busy;
            xSemaphoreGive(s_camera_preview.mutex);
        }

        if (!busy)
        {
            return ESP_OK;
        }

        if (timeout_ms != 0 &&
            pdTICKS_TO_MS(xTaskGetTickCount() - start_tick) >= timeout_ms)
        {
            return ESP_ERR_TIMEOUT;
        }

        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

bool camera_preview_is_active(void)
{
    bool active = false;

    if (!s_camera_preview.initialized || s_camera_preview.mutex == NULL)
    {
        return false;
    }

    if (xSemaphoreTake(s_camera_preview.mutex, portMAX_DELAY) == pdTRUE)
    {
        active = s_camera_preview.active;
        xSemaphoreGive(s_camera_preview.mutex);
    }

    return active;
}

void camera_preview_set_face_box(int x0, int y0, int x1, int y1)
{
    if (!s_camera_preview.initialized || s_camera_preview.mutex == NULL)
    {
        return;
    }

    if (xSemaphoreTake(s_camera_preview.mutex, portMAX_DELAY) != pdTRUE)
    {
        return;
    }

    s_camera_preview.face_box_x0 = x0;
    s_camera_preview.face_box_y0 = y0;
    s_camera_preview.face_box_x1 = x1;
    s_camera_preview.face_box_y1 = y1;
    s_camera_preview.face_box_valid = true;
    s_camera_preview.face_box_expire_tick = xTaskGetTickCount() + pdMS_TO_TICKS(CAMERA_PREVIEW_FACE_BOX_HOLD_MS);

    xSemaphoreGive(s_camera_preview.mutex);
}

void camera_preview_clear_face_box(void)
{
    if (!s_camera_preview.initialized || s_camera_preview.mutex == NULL)
    {
        return;
    }

    if (xSemaphoreTake(s_camera_preview.mutex, portMAX_DELAY) != pdTRUE)
    {
        return;
    }

    s_camera_preview.face_box_valid = false;
    s_camera_preview.face_box_expire_tick = 0;
    xSemaphoreGive(s_camera_preview.mutex);
}

esp_err_t camera_preview_copy_latest_rgb888(uint8_t *buffer, size_t capacity, camera_preview_frame_info_t *info)
{
    esp_err_t ret = ESP_OK;

    if (buffer == NULL || info == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    if (!s_camera_preview.initialized || s_camera_preview.mutex == NULL)
    {
        return ESP_ERR_INVALID_STATE;
    }

    if (xSemaphoreTake(s_camera_preview.mutex, portMAX_DELAY) != pdTRUE)
    {
        return ESP_ERR_TIMEOUT;
    }

    if (s_camera_preview.latest_rgb888_buffer == NULL || s_camera_preview.latest_rgb888_len == 0)
    {
        ret = ESP_ERR_NOT_FOUND;
        memset(info, 0, sizeof(*info));
    }
    else
    {
        info->width = s_camera_preview.latest_width;
        info->height = s_camera_preview.latest_height;
        info->format = s_camera_preview.latest_format;
        info->len = s_camera_preview.latest_rgb888_len;
        info->sequence = s_camera_preview.latest_sequence;

        if (capacity < s_camera_preview.latest_rgb888_len)
        {
            ret = ESP_ERR_INVALID_SIZE;
        }
        else
        {
            memcpy(buffer, s_camera_preview.latest_rgb888_buffer, s_camera_preview.latest_rgb888_len);
        }
    }

    xSemaphoreGive(s_camera_preview.mutex);
    return ret;
}













