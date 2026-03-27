#include "camera_capture.h"

#include <stdbool.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "esp_camera.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "startup_status.h"
#include "xl9555.h"

#define CAMERA_CAPTURE_PIN_PWDN                 GPIO_NUM_NC
#define CAMERA_CAPTURE_PIN_RESET                GPIO_NUM_NC
#define CAMERA_CAPTURE_PIN_XCLK                 GPIO_NUM_NC
#define CAMERA_CAPTURE_PIN_SIOD                 GPIO_NUM_39
#define CAMERA_CAPTURE_PIN_SIOC                 GPIO_NUM_38
#define CAMERA_CAPTURE_PIN_D7                   GPIO_NUM_18
#define CAMERA_CAPTURE_PIN_D6                   GPIO_NUM_17
#define CAMERA_CAPTURE_PIN_D5                   GPIO_NUM_16
#define CAMERA_CAPTURE_PIN_D4                   GPIO_NUM_15
#define CAMERA_CAPTURE_PIN_D3                   GPIO_NUM_7
#define CAMERA_CAPTURE_PIN_D2                   GPIO_NUM_6
#define CAMERA_CAPTURE_PIN_D1                   GPIO_NUM_5
#define CAMERA_CAPTURE_PIN_D0                   GPIO_NUM_4
#define CAMERA_CAPTURE_PIN_VSYNC                GPIO_NUM_47
#define CAMERA_CAPTURE_PIN_HREF                 GPIO_NUM_48
#define CAMERA_CAPTURE_PIN_PCLK                 GPIO_NUM_45

#define CAMERA_CAPTURE_XCLK_HZ                  20000000
#define CAMERA_CAPTURE_PREVIEW_FRAMESIZE        FRAMESIZE_QVGA
#define CAMERA_CAPTURE_PREVIEW_JPEG_QUALITY     15
#define CAMERA_CAPTURE_UPLOAD_FRAMESIZE         FRAMESIZE_VGA
#define CAMERA_CAPTURE_UPLOAD_JPEG_QUALITY      15
#define CAMERA_CAPTURE_FB_COUNT_PSRAM           1
#define CAMERA_CAPTURE_FB_COUNT_DRAM            1

static const char *TAG = "camera_capture";
static SemaphoreHandle_t s_camera_mutex = NULL;
static bool s_camera_initialized = false;
static bool s_frame_outstanding = false;

static void camera_capture_apply_sensor_tuning_locked(sensor_t *sensor, bool upload_profile)
{
    // int brightness = upload_profile ? 2 : 0;
    // int ae_level = upload_profile ? 1 : 0;
    int brightness = 0;
    int ae_level = 0;
    if (sensor == NULL)
    {
        return;
    }
    if (sensor->set_whitebal != NULL)
    {
        sensor->set_whitebal(sensor, 1);
    }
    if (sensor->set_awb_gain != NULL)
    {
        sensor->set_awb_gain(sensor, 1);
    }
    if (sensor->set_gain_ctrl != NULL)
    {
        sensor->set_gain_ctrl(sensor, 1);
    }
    if (sensor->set_exposure_ctrl != NULL)
    {
        sensor->set_exposure_ctrl(sensor, 1);
    }
    if (sensor->set_aec2 != NULL)
    {
        sensor->set_aec2(sensor, 1);
    }
    if (sensor->set_brightness != NULL)
    {
        sensor->set_brightness(sensor, brightness);
    }
    if (sensor->set_ae_level != NULL)
    {
        sensor->set_ae_level(sensor, ae_level);
    }
}

static const char *camera_capture_pixformat_name(pixformat_t format)
{
    switch (format)
    {
        case PIXFORMAT_JPEG:
            return "JPEG";
        case PIXFORMAT_RGB565:
            return "RGB565";
        case PIXFORMAT_YUV422:
            return "YUV422";
        case PIXFORMAT_GRAYSCALE:
            return "GRAYSCALE";
        default:
            return "UNKNOWN";
    }
}

static const char *camera_capture_profile_name(framesize_t frame_size)
{
    switch (frame_size)
    {
        case FRAMESIZE_QVGA:
            return "QVGA";
        case FRAMESIZE_VGA:
            return "VGA";
        case FRAMESIZE_SVGA:
            return "SVGA";
        default:
            return "CUSTOM";
    }
}

static void camera_capture_prepare_power(void)
{
    xl9555_pin_write(OV_PWDN_IO, 0);
    vTaskDelay(pdMS_TO_TICKS(30));
    xl9555_pin_write(OV_RESET_IO, 0);
    vTaskDelay(pdMS_TO_TICKS(50));
    xl9555_pin_write(OV_RESET_IO, 1);
    vTaskDelay(pdMS_TO_TICKS(50));
}

static esp_err_t camera_capture_apply_profile_locked(framesize_t frame_size, int jpeg_quality, const char *profile_name)
{
    sensor_t *sensor = esp_camera_sensor_get();
    bool upload_profile = frame_size != CAMERA_CAPTURE_PREVIEW_FRAMESIZE;

    if (sensor == NULL)
    {
        return ESP_ERR_INVALID_STATE;
    }

    if (s_frame_outstanding)
    {
        return ESP_ERR_INVALID_STATE;
    }
    sensor->set_framesize(sensor, frame_size);
    sensor->set_quality(sensor, jpeg_quality);
    camera_capture_apply_sensor_tuning_locked(sensor, upload_profile);
    ESP_LOGI(TAG,
             "camera profile applied: %s framesize=%s quality=%d brightness=%d ae_level=%d",
             profile_name,
             camera_capture_profile_name(frame_size),
             jpeg_quality,
             upload_profile ? 2 : 0,
             upload_profile ? 1 : 0);
    return ESP_OK;
}

esp_err_t camera_capture_init(void)
{
    camera_config_t config = {0};
    esp_err_t ret;

    if (s_camera_initialized)
    {
        return ESP_OK;
    }

    if (s_camera_mutex == NULL)
    {
        s_camera_mutex = xSemaphoreCreateMutex();
        if (s_camera_mutex == NULL)
        {
            return ESP_ERR_NO_MEM;
        }
    }

    if (xSemaphoreTake(s_camera_mutex, portMAX_DELAY) != pdTRUE)
    {
        return ESP_ERR_TIMEOUT;
    }

    if (s_camera_initialized)
    {
        xSemaphoreGive(s_camera_mutex);
        return ESP_OK;
    }

    startup_status_set_line(STARTUP_STATUS_ITEM_CAMERA, "Cam: Init...");
    startup_status_set_ready(STARTUP_STATUS_ITEM_CAMERA, false);
    camera_capture_prepare_power();

    config.pin_pwdn = CAMERA_CAPTURE_PIN_PWDN;
    config.pin_reset = CAMERA_CAPTURE_PIN_RESET;
    config.pin_xclk = CAMERA_CAPTURE_PIN_XCLK;
    config.pin_sccb_sda = CAMERA_CAPTURE_PIN_SIOD;
    config.pin_sccb_scl = CAMERA_CAPTURE_PIN_SIOC;
    config.pin_d7 = CAMERA_CAPTURE_PIN_D7;
    config.pin_d6 = CAMERA_CAPTURE_PIN_D6;
    config.pin_d5 = CAMERA_CAPTURE_PIN_D5;
    config.pin_d4 = CAMERA_CAPTURE_PIN_D4;
    config.pin_d3 = CAMERA_CAPTURE_PIN_D3;
    config.pin_d2 = CAMERA_CAPTURE_PIN_D2;
    config.pin_d1 = CAMERA_CAPTURE_PIN_D1;
    config.pin_d0 = CAMERA_CAPTURE_PIN_D0;
    config.pin_vsync = CAMERA_CAPTURE_PIN_VSYNC;
    config.pin_href = CAMERA_CAPTURE_PIN_HREF;
    config.pin_pclk = CAMERA_CAPTURE_PIN_PCLK;
    config.xclk_freq_hz = CAMERA_CAPTURE_XCLK_HZ;
    config.ledc_timer = LEDC_TIMER_0;
    config.ledc_channel = LEDC_CHANNEL_0;
    config.pixel_format = PIXFORMAT_JPEG;
    config.frame_size = CAMERA_CAPTURE_PREVIEW_FRAMESIZE;
    config.jpeg_quality = CAMERA_CAPTURE_PREVIEW_JPEG_QUALITY;
    config.fb_location = esp_psram_is_initialized() ? CAMERA_FB_IN_PSRAM : CAMERA_FB_IN_DRAM;
    config.fb_count = esp_psram_is_initialized() ? CAMERA_CAPTURE_FB_COUNT_PSRAM : CAMERA_CAPTURE_FB_COUNT_DRAM;
    config.grab_mode = CAMERA_GRAB_WHEN_EMPTY;

    ret = esp_camera_init(&config);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "camera init failed: %s", esp_err_to_name(ret));
        startup_status_set_line(STARTUP_STATUS_ITEM_CAMERA, "Cam: Init Fail");
        xSemaphoreGive(s_camera_mutex);
        return ret;
    }

    ESP_LOGI(TAG,
             "Camera ready: framesize=%d format=%s fb_count=%d fb_location=%s",
             config.frame_size,
             camera_capture_pixformat_name(config.pixel_format),
             config.fb_count,
             config.fb_location == CAMERA_FB_IN_PSRAM ? "PSRAM" : "DRAM");

    s_camera_initialized = true;
    startup_status_set_line(STARTUP_STATUS_ITEM_CAMERA, "Cam: Ready JPEG");
    startup_status_set_ready(STARTUP_STATUS_ITEM_CAMERA, true);
    if (startup_status_is_active()) {
        startup_status_try_finish();
    }
    xSemaphoreGive(s_camera_mutex);
    return ESP_OK;
}

esp_err_t camera_capture_apply_preview_profile(void)
{
    esp_err_t ret;

    if (!s_camera_initialized)
    {
        ret = camera_capture_init();
        if (ret != ESP_OK)
        {
            return ret;
        }
    }

    if (xSemaphoreTake(s_camera_mutex, portMAX_DELAY) != pdTRUE)
    {
        return ESP_ERR_TIMEOUT;
    }

    ret = camera_capture_apply_profile_locked(CAMERA_CAPTURE_PREVIEW_FRAMESIZE,
                                              CAMERA_CAPTURE_PREVIEW_JPEG_QUALITY,
                                              "preview");
    xSemaphoreGive(s_camera_mutex);
    return ret;
}

esp_err_t camera_capture_apply_upload_profile(void)
{
    esp_err_t ret;

    if (!s_camera_initialized)
    {
        ret = camera_capture_init();
        if (ret != ESP_OK)
        {
            return ret;
        }
    }

    if (xSemaphoreTake(s_camera_mutex, portMAX_DELAY) != pdTRUE)
    {
        return ESP_ERR_TIMEOUT;
    }

    ret = camera_capture_apply_profile_locked(CAMERA_CAPTURE_UPLOAD_FRAMESIZE,
                                              CAMERA_CAPTURE_UPLOAD_JPEG_QUALITY,
                                              "upload");
    xSemaphoreGive(s_camera_mutex);
    return ret;
}

esp_err_t camera_capture_discard_frames(size_t count, uint32_t delay_ms)
{
    size_t index;

    if (!s_camera_initialized)
    {
        esp_err_t ret = camera_capture_init();
        if (ret != ESP_OK)
        {
            return ret;
        }
    }

    for (index = 0; index < count; ++index)
    {
        camera_frame_t warmup = {0};
        esp_err_t ret = camera_capture_take(&warmup);
        if (ret == ESP_OK)
        {
            camera_capture_release(&warmup);
        }
        else
        {
            ESP_LOGW(TAG, "discard frame %u failed: %s",
                     (unsigned int)(index + 1U),
                     esp_err_to_name(ret));
            return ret;
        }

        if (delay_ms != 0)
        {
            vTaskDelay(pdMS_TO_TICKS(delay_ms));
        }
    }

    return ESP_OK;
}

esp_err_t camera_capture_take(camera_frame_t *frame)
{
    camera_fb_t *fb = NULL;

    if (frame == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    memset(frame, 0, sizeof(*frame));

    if (!s_camera_initialized)
    {
        esp_err_t ret = camera_capture_init();
        if (ret != ESP_OK)
        {
            return ret;
        }
    }

    if (xSemaphoreTake(s_camera_mutex, portMAX_DELAY) != pdTRUE)
    {
        return ESP_ERR_TIMEOUT;
    }

    if (s_frame_outstanding)
    {
        xSemaphoreGive(s_camera_mutex);
        return ESP_ERR_INVALID_STATE;
    }

    fb = esp_camera_fb_get();
    if (fb == NULL)
    {
        xSemaphoreGive(s_camera_mutex);
        return ESP_FAIL;
    }

    frame->buf = fb->buf;
    frame->len = fb->len;
    frame->width = fb->width;
    frame->height = fb->height;
    frame->format = fb->format;
    frame->fb_handle = fb;
    s_frame_outstanding = true;

    xSemaphoreGive(s_camera_mutex);
    return ESP_OK;
}

void camera_capture_release(camera_frame_t *frame)
{
    if (frame == NULL)
    {
        return;
    }

    if (s_camera_mutex != NULL && xSemaphoreTake(s_camera_mutex, portMAX_DELAY) == pdTRUE)
    {
        if (frame->fb_handle != NULL)
        {
            esp_camera_fb_return((camera_fb_t *)frame->fb_handle);
            s_frame_outstanding = false;
        }

        memset(frame, 0, sizeof(*frame));
        xSemaphoreGive(s_camera_mutex);
    }
    else
    {
        memset(frame, 0, sizeof(*frame));
    }
}


