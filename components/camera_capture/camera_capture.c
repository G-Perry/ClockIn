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
#define CAMERA_CAPTURE_PREVIEW_JPEG_QUALITY     12
#define CAMERA_CAPTURE_UPLOAD_FRAMESIZE         FRAMESIZE_VGA
#define CAMERA_CAPTURE_UPLOAD_JPEG_QUALITY      15
#define CAMERA_CAPTURE_PREVIEW_CONTRAST         1
#define CAMERA_CAPTURE_UPLOAD_CONTRAST          0
#define CAMERA_CAPTURE_PREVIEW_BRIGHTNESS       1
#define CAMERA_CAPTURE_PREVIEW_AE_LEVEL         1
#define CAMERA_CAPTURE_UPLOAD_BRIGHTNESS        0
#define CAMERA_CAPTURE_UPLOAD_AE_LEVEL          0
#define CAMERA_CAPTURE_FB_COUNT_PSRAM           1
#define CAMERA_CAPTURE_FB_COUNT_DRAM            1

typedef enum
{
    CAMERA_CAPTURE_MODE_NONE = 0,
    CAMERA_CAPTURE_MODE_PREVIEW,
    CAMERA_CAPTURE_MODE_UPLOAD,
} camera_capture_mode_t;

static const char *TAG = "camera_capture";
static SemaphoreHandle_t s_camera_mutex = NULL;
static bool s_camera_initialized = false;
static bool s_frame_outstanding = false;
static camera_capture_mode_t s_camera_mode = CAMERA_CAPTURE_MODE_NONE;

static int camera_capture_get_brightness(bool upload_profile)
{
    return upload_profile ? CAMERA_CAPTURE_UPLOAD_BRIGHTNESS : CAMERA_CAPTURE_PREVIEW_BRIGHTNESS;
}

static int camera_capture_get_ae_level(bool upload_profile)
{
    return upload_profile ? CAMERA_CAPTURE_UPLOAD_AE_LEVEL : CAMERA_CAPTURE_PREVIEW_AE_LEVEL;
}

static int camera_capture_get_contrast(bool upload_profile)
{
    return upload_profile ? CAMERA_CAPTURE_UPLOAD_CONTRAST : CAMERA_CAPTURE_PREVIEW_CONTRAST;
}

static void camera_capture_apply_sensor_tuning_locked(sensor_t *sensor, bool upload_profile)
{
    int brightness = camera_capture_get_brightness(upload_profile);
    int ae_level = camera_capture_get_ae_level(upload_profile);
    int contrast = camera_capture_get_contrast(upload_profile);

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
    if (sensor->set_contrast != NULL)
    {
        sensor->set_contrast(sensor, contrast);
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

static const char *camera_capture_mode_name(camera_capture_mode_t mode)
{
    switch (mode)
    {
        case CAMERA_CAPTURE_MODE_PREVIEW:
            return "preview";
        case CAMERA_CAPTURE_MODE_UPLOAD:
            return "upload";
        case CAMERA_CAPTURE_MODE_NONE:
        default:
            return "none";
    }
}

static bool camera_capture_has_psram(void)
{
#if CONFIG_SPIRAM
    return true;
#else
    return false;
#endif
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

static esp_err_t camera_capture_deinit_locked(void)
{
    esp_err_t ret;

    if (!s_camera_initialized)
    {
        s_camera_mode = CAMERA_CAPTURE_MODE_NONE;
        return ESP_OK;
    }

    if (s_frame_outstanding)
    {
        return ESP_ERR_INVALID_STATE;
    }

    ret = esp_camera_deinit();
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "camera deinit failed: %s", esp_err_to_name(ret));
        return ret;
    }

    s_camera_initialized = false;
    s_camera_mode = CAMERA_CAPTURE_MODE_NONE;
    ESP_LOGI(TAG, "camera deinitialized");
    return ESP_OK;
}

static esp_err_t camera_capture_init_mode_locked(camera_capture_mode_t mode,
                                                 framesize_t frame_size,
                                                 int jpeg_quality,
                                                 const char *profile_name)
{
    camera_config_t config = {0};
    sensor_t *sensor = NULL;
    esp_err_t ret;
    bool upload_profile = (mode == CAMERA_CAPTURE_MODE_UPLOAD);

    if (s_frame_outstanding)
    {
        return ESP_ERR_INVALID_STATE;
    }

    if (s_camera_initialized && s_camera_mode == mode)
    {
        return ESP_OK;
    }

    if (s_camera_initialized)
    {
        ret = camera_capture_deinit_locked();
        if (ret != ESP_OK)
        {
            return ret;
        }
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
    config.frame_size = frame_size;
    config.jpeg_quality = jpeg_quality;
    config.fb_location = camera_capture_has_psram() ? CAMERA_FB_IN_PSRAM : CAMERA_FB_IN_DRAM;
    config.fb_count = camera_capture_has_psram() ? CAMERA_CAPTURE_FB_COUNT_PSRAM : CAMERA_CAPTURE_FB_COUNT_DRAM;
    config.grab_mode = CAMERA_GRAB_WHEN_EMPTY;

    ret = esp_camera_init(&config);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "camera init failed: mode=%s err=%s", camera_capture_mode_name(mode), esp_err_to_name(ret));
        startup_status_set_line(STARTUP_STATUS_ITEM_CAMERA, "Cam: Init Fail");
        return ret;
    }

    sensor = esp_camera_sensor_get();
    camera_capture_apply_sensor_tuning_locked(sensor, upload_profile);

    ESP_LOGI(TAG,
             "camera initialized: mode=%s framesize=%s quality=%d fb_count=%d fb_location=%s format=%s brightness=%d ae_level=%d",
             profile_name,
             camera_capture_profile_name(frame_size),
             jpeg_quality,
             config.fb_count,
             config.fb_location == CAMERA_FB_IN_PSRAM ? "PSRAM" : "DRAM",
             camera_capture_pixformat_name(config.pixel_format),
             camera_capture_get_brightness(upload_profile),
             camera_capture_get_ae_level(upload_profile));

    s_camera_initialized = true;
    s_camera_mode = mode;
    startup_status_set_line(STARTUP_STATUS_ITEM_CAMERA, "Cam: Ready JPEG");
    startup_status_set_ready(STARTUP_STATUS_ITEM_CAMERA, true);
    if (startup_status_is_active())
    {
        startup_status_try_finish();
    }
    return ESP_OK;
}

static esp_err_t camera_capture_init_mode(camera_capture_mode_t mode,
                                          framesize_t frame_size,
                                          int jpeg_quality,
                                          const char *profile_name)
{
    esp_err_t ret;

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

    ret = camera_capture_init_mode_locked(mode, frame_size, jpeg_quality, profile_name);
    xSemaphoreGive(s_camera_mutex);
    return ret;
}

esp_err_t camera_capture_init(void)
{
    return camera_capture_init_preview_mode();
}

esp_err_t camera_capture_deinit(void)
{
    esp_err_t ret;

    if (s_camera_mutex == NULL)
    {
        return ESP_OK;
    }

    if (xSemaphoreTake(s_camera_mutex, portMAX_DELAY) != pdTRUE)
    {
        return ESP_ERR_TIMEOUT;
    }

    ret = camera_capture_deinit_locked();
    xSemaphoreGive(s_camera_mutex);
    return ret;
}

esp_err_t camera_capture_init_preview_mode(void)
{
    return camera_capture_init_mode(CAMERA_CAPTURE_MODE_PREVIEW,
                                    CAMERA_CAPTURE_PREVIEW_FRAMESIZE,
                                    CAMERA_CAPTURE_PREVIEW_JPEG_QUALITY,
                                    "preview");
}

esp_err_t camera_capture_init_upload_mode(void)
{
    return camera_capture_init_mode(CAMERA_CAPTURE_MODE_UPLOAD,
                                    CAMERA_CAPTURE_UPLOAD_FRAMESIZE,
                                    CAMERA_CAPTURE_UPLOAD_JPEG_QUALITY,
                                    "upload");
}

esp_err_t camera_capture_apply_preview_profile(void)
{
    return camera_capture_init_preview_mode();
}

esp_err_t camera_capture_apply_upload_profile(void)
{
    return camera_capture_init_upload_mode();
}

esp_err_t camera_capture_discard_frames(size_t count, uint32_t delay_ms)
{
    size_t index;

    if (!s_camera_initialized)
    {
        return ESP_ERR_INVALID_STATE;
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
        return ESP_ERR_INVALID_STATE;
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


