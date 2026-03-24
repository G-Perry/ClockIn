#include "camera_preview.h"

#include <stdbool.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "app_config.h"
#include "camera_capture.h"
#include "display_status.h"
#include "esp_camera.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "face_detect_trigger.h"
#include "img_converters.h"

#define CAMERA_PREVIEW_WIDTH             320
#define CAMERA_PREVIEW_HEIGHT            240
#define CAMERA_PREVIEW_BUFFER_SIZE       (CAMERA_PREVIEW_WIDTH * CAMERA_PREVIEW_HEIGHT * 2)
#define CAMERA_PREVIEW_TASK_STACK_SIZE   6144
#define CAMERA_PREVIEW_TASK_PRIORITY     4

typedef struct
{
    bool initialized;
    bool active;
    bool resume_face_detect;
    SemaphoreHandle_t mutex;
    TaskHandle_t task_handle;
    uint8_t *rgb565_buffer;
    size_t rgb565_buffer_size;
} camera_preview_context_t;

static const char *TAG = "camera_preview";
static camera_preview_context_t s_camera_preview = {0};

static void camera_preview_swap_rgb565_bytes(uint8_t *buffer, size_t len)
{
    size_t index;

    for (index = 0; index + 1 < len; index += 2)
    {
        uint8_t temp = buffer[index];
        buffer[index] = buffer[index + 1];
        buffer[index + 1] = temp;
    }
}

static esp_err_t camera_preview_apply_profile(void)
{
    sensor_t *sensor = esp_camera_sensor_get();

    if (sensor == NULL)
    {
        return ESP_ERR_INVALID_STATE;
    }

    sensor->set_framesize(sensor, FRAMESIZE_QVGA);
    sensor->set_quality(sensor, 12);
    return ESP_OK;
}

static esp_err_t camera_preview_ensure_buffer(void)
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

static void camera_preview_task(void *arg)
{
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
            vTaskDelay(pdMS_TO_TICKS(60));
            continue;
        }

        camera_frame_t frame = {0};
        esp_err_t ret = camera_capture_take(&frame);
        if (ret != ESP_OK)
        {
            ESP_LOGW(TAG, "preview capture failed: %s", esp_err_to_name(ret));
            vTaskDelay(pdMS_TO_TICKS(150));
            continue;
        }

        if (frame.format != PIXFORMAT_JPEG)
        {
            ESP_LOGW(TAG, "preview frame format unsupported: %d", (int)frame.format);
            camera_capture_release(&frame);
            vTaskDelay(pdMS_TO_TICKS(150));
            continue;
        }

        if (frame.width != CAMERA_PREVIEW_WIDTH || frame.height != CAMERA_PREVIEW_HEIGHT)
        {
            ESP_LOGW(TAG, "preview frame size unexpected: %ux%u", frame.width, frame.height);
        }

        if (!jpg2rgb565(frame.buf, frame.len, s_camera_preview.rgb565_buffer, JPG_SCALE_NONE))
        {
            ESP_LOGW(TAG, "preview decode failed");
            camera_capture_release(&frame);
            vTaskDelay(pdMS_TO_TICKS(150));
            continue;
        }

        camera_capture_release(&frame);
        camera_preview_swap_rgb565_bytes(s_camera_preview.rgb565_buffer, CAMERA_PREVIEW_BUFFER_SIZE);
        display_status_show_rgb565_frame(s_camera_preview.rgb565_buffer, CAMERA_PREVIEW_BUFFER_SIZE);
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

    if (!s_camera_preview.initialized)
    {
        ret = camera_preview_init();
        if (ret != ESP_OK)
        {
            return ret;
        }
    }

    ret = camera_capture_init();
    if (ret != ESP_OK)
    {
        return ret;
    }

    ret = camera_preview_ensure_buffer();
    if (ret != ESP_OK)
    {
        return ret;
    }

    ret = camera_preview_apply_profile();
    if (ret != ESP_OK)
    {
        return ret;
    }

    if (face_detect_trigger_get_state() == FACE_DETECT_RUNNING)
    {
        if (face_detect_trigger_pause() == ESP_OK)
        {
            s_camera_preview.resume_face_detect = true;
        }
    }
    else
    {
        s_camera_preview.resume_face_detect = false;
    }

    if (xSemaphoreTake(s_camera_preview.mutex, portMAX_DELAY) == pdTRUE)
    {
        s_camera_preview.active = true;
        xSemaphoreGive(s_camera_preview.mutex);
    }

    ESP_LOGI(TAG, "camera preview started");
    return ESP_OK;
}

void camera_preview_stop(void)
{
    bool should_resume = false;

    if (!s_camera_preview.initialized || s_camera_preview.mutex == NULL)
    {
        return;
    }

    if (xSemaphoreTake(s_camera_preview.mutex, portMAX_DELAY) == pdTRUE)
    {
        s_camera_preview.active = false;
        should_resume = s_camera_preview.resume_face_detect;
        s_camera_preview.resume_face_detect = false;
        xSemaphoreGive(s_camera_preview.mutex);
    }

    if (should_resume)
    {
        (void)face_detect_trigger_resume();
    }

    ESP_LOGI(TAG, "camera preview stopped");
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