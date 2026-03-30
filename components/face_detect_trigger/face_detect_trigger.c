#include "face_detect_trigger.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <list>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
extern "C" {
#include "app_config.h"
#include "camera_preview.h"
#include "clockin_flow.h"
#include "display_status.h"
#include "esp_camera.h"
#include "startup_status.h"
#include "ui_menu.h"
#include "ui_pages.h"
}
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "human_face_detect.hpp"

#define FACE_DETECT_TASK_STACK_SIZE          12288
#define FACE_DETECT_TASK_PRIORITY            4
#define FACE_DETECT_LOOP_INTERVAL_MS         APP_CONFIG_FACE_DETECT_INTERVAL_MS
#define FACE_DETECT_FOUND_HOLD_MS            1200
#define FACE_DETECT_PAUSE_AFTER_FOUND_MS     APP_CONFIG_FACE_DETECT_PAUSE_AFTER_FOUND_MS
#define FACE_DETECT_CONSECUTIVE_THRESHOLD    APP_CONFIG_FACE_DETECT_CONSECUTIVE_FRAMES
#define FACE_DETECT_RGB_BUFFER_PREALLOC      (320U * 240U * 3U)
#define FACE_DETECT_MISS_TOLERANCE           1
#define FACE_DETECT_SCREEN_IDLE_OFF_MS       10000
#define FACE_DETECT_MOTION_SAMPLE_COLS       16
#define FACE_DETECT_MOTION_SAMPLE_ROWS       12
#define FACE_DETECT_MOTION_SAMPLE_COUNT      (FACE_DETECT_MOTION_SAMPLE_COLS * FACE_DETECT_MOTION_SAMPLE_ROWS)
#define FACE_DETECT_MOTION_PIXEL_THRESHOLD   20
#define FACE_DETECT_MOTION_DIFF_THRESHOLD    12
#define FACE_DETECT_MOTION_CHANGED_THRESHOLD 12
#define FACE_DETECT_MOTION_TRIGGER_FRAMES    2

typedef enum {
    FACE_DETECT_BANNER_NONE = 0,
    FACE_DETECT_BANNER_INIT,
    FACE_DETECT_BANNER_READY,
    FACE_DETECT_BANNER_DETECTING,
    FACE_DETECT_BANNER_FOUND,
    FACE_DETECT_BANNER_PAUSED,
    FACE_DETECT_BANNER_RESUME,
    FACE_DETECT_BANNER_ERROR,
} face_detect_banner_t;

typedef struct {
    bool initialized;
    face_detect_state_t state;
    SemaphoreHandle_t mutex;
    TaskHandle_t task_handle;
    HumanFaceDetect *detector;
    uint8_t *rgb_buffer;
    size_t rgb_buffer_size;
    uint8_t consecutive_hits;
    uint8_t consecutive_misses;
    bool detecting_banner_shown;
    TickType_t auto_resume_tick;
    TickType_t detect_ready_tick;
    uint32_t loop_counter;
    uint32_t last_frame_sequence;
    TickType_t no_face_tick;
    bool screen_sleeping;
    bool motion_reference_valid;
    uint8_t motion_consecutive_hits;
    uint8_t motion_reference[FACE_DETECT_MOTION_SAMPLE_COUNT];
    face_detect_banner_t pending_banner;
    char pending_detail[64];
} face_detect_context_t;

static const char *TAG = "face_detect";
static face_detect_context_t s_face_detect = {
    .initialized = false,
    .state = FACE_DETECT_IDLE,
    .mutex = NULL,
    .task_handle = NULL,
    .detector = NULL,
    .rgb_buffer = NULL,
    .rgb_buffer_size = 0,
    .consecutive_hits = 0,
    .consecutive_misses = 0,
    .detecting_banner_shown = false,
    .auto_resume_tick = 0,
    .detect_ready_tick = 0,
    .loop_counter = 0,
    .last_frame_sequence = 0,
    .no_face_tick = 0,
    .screen_sleeping = false,
    .motion_reference_valid = false,
    .motion_consecutive_hits = 0,
    .motion_reference = {0},
    .pending_banner = FACE_DETECT_BANNER_NONE,
    .pending_detail = "",
};

static void face_detect_trigger_set_banner_locked(face_detect_banner_t banner, const char *detail)
{
    s_face_detect.pending_banner = banner;
    if (detail != NULL) {
        strlcpy(s_face_detect.pending_detail, detail, sizeof(s_face_detect.pending_detail));
    } else {
        s_face_detect.pending_detail[0] = '\0';
    }
}

static void face_detect_trigger_post_banner(face_detect_banner_t banner, const char *detail)
{
    if (s_face_detect.mutex == NULL) {
        return;
    }

    if (xSemaphoreTake(s_face_detect.mutex, portMAX_DELAY) == pdTRUE) {
        face_detect_trigger_set_banner_locked(banner, detail);
        xSemaphoreGive(s_face_detect.mutex);
    }
}

static void face_detect_trigger_restore_standby_page(void)
{
    if (!startup_status_is_active() && ui_menu_is_standby_active() && !clockin_flow_is_busy() && !camera_preview_is_active()) {
        ui_pages_show_view(UI_PAGES_VIEW_STANDBY, 0);
    }
}

static void face_detect_trigger_show_banner(face_detect_banner_t banner, const char *detail)
{
    const char *title = NULL;
    const char *line2 = detail != NULL ? detail : "";
    uint32_t hold_ms = 600;

    if (startup_status_is_active() || !ui_menu_is_standby_active() || clockin_flow_is_busy()) {
        return;
    }

    switch (banner) {
        case FACE_DETECT_BANNER_FOUND:
            title = "Face Found";
            if (line2[0] == '\0') {
                line2 = "Detection OK";
            }
            hold_ms = FACE_DETECT_FOUND_HOLD_MS;
            break;
        case FACE_DETECT_BANNER_ERROR:
            title = "Detect Error";
            if (line2[0] == '\0') {
                line2 = "Check camera";
            }
            hold_ms = 1000;
            break;
        default:
            return;
    }

    display_status_set_text_updates_suspended(false);
    display_status_set_force_direct_render(true);
    display_status_show(title, line2);
    if (hold_ms > 0) {
        vTaskDelay(pdMS_TO_TICKS(hold_ms));
    }
    display_status_set_force_direct_render(false);
    if (face_detect_trigger_get_state() != FACE_DETECT_IDLE && ui_menu_is_standby_active() && !clockin_flow_is_busy()) {
        display_status_set_text_updates_suspended(true);
    } else {
        face_detect_trigger_restore_standby_page();
    }
}

static void face_detect_trigger_drain_banner(void)
{
    face_detect_banner_t banner = FACE_DETECT_BANNER_NONE;
    char detail[64] = {0};

    if (s_face_detect.mutex == NULL) {
        return;
    }

    if (xSemaphoreTake(s_face_detect.mutex, portMAX_DELAY) != pdTRUE) {
        return;
    }

    banner = s_face_detect.pending_banner;
    if (banner != FACE_DETECT_BANNER_NONE) {
        strlcpy(detail, s_face_detect.pending_detail, sizeof(detail));
        s_face_detect.pending_banner = FACE_DETECT_BANNER_NONE;
        s_face_detect.pending_detail[0] = '\0';
    }

    xSemaphoreGive(s_face_detect.mutex);

    if (banner != FACE_DETECT_BANNER_NONE) {
        face_detect_trigger_show_banner(banner, detail);
    }
}

static esp_err_t face_detect_trigger_ensure_detector(void)
{
    if (s_face_detect.detector == NULL) {
        ESP_LOGI(TAG,
                 "loading face detect model, internal=%uKB psram=%uKB",
                 (unsigned int)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024U),
                 (unsigned int)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024U));
        s_face_detect.detector = new HumanFaceDetect(HumanFaceDetect::MSRMNP_S8_V1, false);
        if (s_face_detect.detector == NULL) {
            return ESP_ERR_NO_MEM;
        }
        ESP_LOGI(TAG,
                 "face detect model ready, internal=%uKB psram=%uKB",
                 (unsigned int)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024U),
                 (unsigned int)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024U));
    }

    return ESP_OK;
}

static esp_err_t face_detect_trigger_ensure_rgb_buffer(size_t required_size)
{
    if (s_face_detect.rgb_buffer_size >= required_size && s_face_detect.rgb_buffer != NULL) {
        return ESP_OK;
    }

    if (s_face_detect.rgb_buffer != NULL) {
        heap_caps_free(s_face_detect.rgb_buffer);
        s_face_detect.rgb_buffer = NULL;
        s_face_detect.rgb_buffer_size = 0;
    }

    s_face_detect.rgb_buffer = (uint8_t *)heap_caps_malloc(required_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_face_detect.rgb_buffer == NULL) {
        s_face_detect.rgb_buffer = (uint8_t *)heap_caps_malloc(required_size, MALLOC_CAP_8BIT);
    }

    if (s_face_detect.rgb_buffer == NULL) {
        return ESP_ERR_NO_MEM;
    }

    s_face_detect.rgb_buffer_size = required_size;
    return ESP_OK;
}


static uint8_t face_detect_trigger_rgb_to_luma(const uint8_t *pixel)
{
    return (uint8_t)(((uint16_t)pixel[0] + ((uint16_t)pixel[1] << 1) + (uint16_t)pixel[2]) >> 2);
}

static void face_detect_trigger_sample_motion_frame(const uint8_t *rgb,
                                                    uint16_t width,
                                                    uint16_t height,
                                                    uint8_t *samples)
{
    for (uint32_t row = 0; row < FACE_DETECT_MOTION_SAMPLE_ROWS; ++row) {
        uint32_t src_y = ((row * 2U + 1U) * height) / (FACE_DETECT_MOTION_SAMPLE_ROWS * 2U);
        if (src_y >= height) {
            src_y = height - 1U;
        }

        for (uint32_t col = 0; col < FACE_DETECT_MOTION_SAMPLE_COLS; ++col) {
            uint32_t src_x = ((col * 2U + 1U) * width) / (FACE_DETECT_MOTION_SAMPLE_COLS * 2U);
            if (src_x >= width) {
                src_x = width - 1U;
            }

            const uint8_t *pixel = rgb + (((src_y * width) + src_x) * 3U);
            samples[row * FACE_DETECT_MOTION_SAMPLE_COLS + col] = face_detect_trigger_rgb_to_luma(pixel);
        }
    }
}

static bool face_detect_trigger_detect_motion(const uint8_t *rgb,
                                              uint16_t width,
                                              uint16_t height,
                                              uint16_t *avg_diff,
                                              uint16_t *changed_count)
{
    uint8_t current_samples[FACE_DETECT_MOTION_SAMPLE_COUNT];
    uint32_t diff_sum = 0;
    uint16_t changed = 0;

    face_detect_trigger_sample_motion_frame(rgb, width, height, current_samples);

    if (!s_face_detect.motion_reference_valid) {
        memcpy(s_face_detect.motion_reference, current_samples, sizeof(current_samples));
        s_face_detect.motion_reference_valid = true;
        s_face_detect.motion_consecutive_hits = 0;
        if (avg_diff != NULL) {
            *avg_diff = 0;
        }
        if (changed_count != NULL) {
            *changed_count = 0;
        }
        return false;
    }

    for (uint32_t i = 0; i < FACE_DETECT_MOTION_SAMPLE_COUNT; ++i) {
        uint8_t current = current_samples[i];
        uint8_t previous = s_face_detect.motion_reference[i];
        uint8_t diff = (uint8_t)(current > previous ? (current - previous) : (previous - current));
        diff_sum += diff;
        if (diff >= FACE_DETECT_MOTION_PIXEL_THRESHOLD) {
            changed++;
        }
    }

    memcpy(s_face_detect.motion_reference, current_samples, sizeof(current_samples));

    uint16_t average = (uint16_t)(diff_sum / FACE_DETECT_MOTION_SAMPLE_COUNT);
    if (avg_diff != NULL) {
        *avg_diff = average;
    }
    if (changed_count != NULL) {
        *changed_count = changed;
    }

    if (average >= FACE_DETECT_MOTION_DIFF_THRESHOLD || changed >= FACE_DETECT_MOTION_CHANGED_THRESHOLD) {
        if (s_face_detect.motion_consecutive_hits < UINT8_MAX) {
            s_face_detect.motion_consecutive_hits++;
        }
    } else {
        s_face_detect.motion_consecutive_hits = 0;
    }

    return s_face_detect.motion_consecutive_hits >= FACE_DETECT_MOTION_TRIGGER_FRAMES;
}

static face_detect_state_t face_detect_trigger_get_state_locked(void)
{
    return s_face_detect.state;
}

static esp_err_t face_detect_trigger_pause_locked(const char *detail, TickType_t auto_resume_tick)
{
    if (s_face_detect.state == FACE_DETECT_IDLE) {
        return ESP_ERR_INVALID_STATE;
    }

    s_face_detect.state = FACE_DETECT_PAUSED;
    s_face_detect.consecutive_hits = 0;
    s_face_detect.consecutive_misses = 0;
    s_face_detect.detecting_banner_shown = false;
    s_face_detect.auto_resume_tick = auto_resume_tick;
    s_face_detect.detect_ready_tick = 0;
    s_face_detect.loop_counter = 0;
    s_face_detect.last_frame_sequence = 0;
    s_face_detect.no_face_tick = 0;
    s_face_detect.screen_sleeping = false;
    s_face_detect.motion_reference_valid = false;
    s_face_detect.motion_consecutive_hits = 0;
    face_detect_trigger_set_banner_locked(FACE_DETECT_BANNER_PAUSED, detail);
    ESP_LOGI(TAG,
             "detect paused: %s, auto_resume_ms=%u",
             detail != NULL ? detail : "",
             (unsigned int)(auto_resume_tick == 0 ? 0 : pdTICKS_TO_MS(auto_resume_tick - xTaskGetTickCount())));
    return ESP_OK;
}

static esp_err_t face_detect_trigger_resume_locked(const char *detail)
{
    esp_err_t ret;

    if (s_face_detect.state == FACE_DETECT_IDLE) {
        return ESP_ERR_INVALID_STATE;
    }

    ret = face_detect_trigger_ensure_detector();
    if (ret != ESP_OK) {
        return ret;
    }

    s_face_detect.state = FACE_DETECT_RUNNING;
    s_face_detect.consecutive_hits = 0;
    s_face_detect.consecutive_misses = 0;
    s_face_detect.detecting_banner_shown = false;
    s_face_detect.auto_resume_tick = 0;
    s_face_detect.detect_ready_tick = xTaskGetTickCount() + pdMS_TO_TICKS(80);
    s_face_detect.loop_counter = 0;
    s_face_detect.last_frame_sequence = 0;
    s_face_detect.no_face_tick = 0;
    s_face_detect.screen_sleeping = false;
    s_face_detect.motion_reference_valid = false;
    s_face_detect.motion_consecutive_hits = 0;
    face_detect_trigger_set_banner_locked(FACE_DETECT_BANNER_RESUME, detail);
    ESP_LOGI(TAG, "detect resumed: %s", detail != NULL ? detail : "");
    return ESP_OK;
}

static void face_detect_trigger_task(void *arg)
{
    (void)arg;

    while (true) {
        face_detect_state_t state;
        TickType_t auto_resume_tick = 0;

        face_detect_trigger_drain_banner();

        if (xSemaphoreTake(s_face_detect.mutex, portMAX_DELAY) != pdTRUE) {
            vTaskDelay(pdMS_TO_TICKS(FACE_DETECT_LOOP_INTERVAL_MS));
            continue;
        }

        state = face_detect_trigger_get_state_locked();
        auto_resume_tick = s_face_detect.auto_resume_tick;

        if (state == FACE_DETECT_IDLE) {
            xSemaphoreGive(s_face_detect.mutex);
            vTaskDelay(pdMS_TO_TICKS(FACE_DETECT_LOOP_INTERVAL_MS));
            continue;
        }

        if (state == FACE_DETECT_PAUSED) {
            if (auto_resume_tick != 0) {
                if (xTaskGetTickCount() >= auto_resume_tick) {
                    (void)face_detect_trigger_resume_locked("Auto resume");
                }
            } else if (!clockin_flow_is_busy() && ui_menu_is_standby_active() && camera_preview_is_active()) {
                (void)face_detect_trigger_resume_locked("Flow done");
            }
            xSemaphoreGive(s_face_detect.mutex);
            vTaskDelay(pdMS_TO_TICKS(FACE_DETECT_LOOP_INTERVAL_MS));
            continue;
        }

        xSemaphoreGive(s_face_detect.mutex);

        if (startup_status_is_active() || !ui_menu_is_standby_active()) {
            bool wake_screen = false;
            if (xSemaphoreTake(s_face_detect.mutex, portMAX_DELAY) == pdTRUE) {
                wake_screen = s_face_detect.screen_sleeping;
                s_face_detect.screen_sleeping = false;
                s_face_detect.no_face_tick = 0;
                s_face_detect.motion_reference_valid = false;
                s_face_detect.motion_consecutive_hits = 0;
                xSemaphoreGive(s_face_detect.mutex);
            }
            if (wake_screen) {
                display_status_set_screen_enabled(true);
            }
            display_status_set_text_updates_suspended(false);
            vTaskDelay(pdMS_TO_TICKS(FACE_DETECT_LOOP_INTERVAL_MS));
            continue;
        }

        if (xSemaphoreTake(s_face_detect.mutex, portMAX_DELAY) == pdTRUE) {
            TickType_t detect_ready_tick = s_face_detect.detect_ready_tick;
            xSemaphoreGive(s_face_detect.mutex);
            if (detect_ready_tick != 0 && xTaskGetTickCount() < detect_ready_tick) {
                vTaskDelay(pdMS_TO_TICKS(FACE_DETECT_LOOP_INTERVAL_MS));
                continue;
            }
        }

        if (clockin_flow_is_busy()) {
            bool wake_screen = false;
            if (xSemaphoreTake(s_face_detect.mutex, portMAX_DELAY) == pdTRUE) {
                wake_screen = s_face_detect.screen_sleeping;
                s_face_detect.screen_sleeping = false;
                s_face_detect.no_face_tick = 0;
                s_face_detect.motion_reference_valid = false;
                s_face_detect.motion_consecutive_hits = 0;
                xSemaphoreGive(s_face_detect.mutex);
            }
            if (wake_screen) {
                display_status_set_screen_enabled(true);
            }
            display_status_set_text_updates_suspended(false);
            ESP_LOGI(TAG, "busy, face detect skipped");
            vTaskDelay(pdMS_TO_TICKS(FACE_DETECT_LOOP_INTERVAL_MS));
            continue;
        }

        if (!camera_preview_is_active()) {
            vTaskDelay(pdMS_TO_TICKS(FACE_DETECT_LOOP_INTERVAL_MS));
            continue;
        }

        display_status_set_text_updates_suspended(true);

        esp_err_t ret = face_detect_trigger_ensure_detector();
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "ensure detector failed: %s", esp_err_to_name(ret));
            face_detect_trigger_post_banner(FACE_DETECT_BANNER_ERROR, "Model load fail");
            vTaskDelay(pdMS_TO_TICKS(FACE_DETECT_LOOP_INTERVAL_MS));
            continue;
        }

        if (xSemaphoreTake(s_face_detect.mutex, portMAX_DELAY) == pdTRUE) {
            if (!s_face_detect.detecting_banner_shown) {
                s_face_detect.detecting_banner_shown = true;
                s_face_detect.pending_banner = FACE_DETECT_BANNER_DETECTING;
                s_face_detect.pending_detail[0] = '\0';
            }
            xSemaphoreGive(s_face_detect.mutex);
        }

        face_detect_trigger_drain_banner();

        camera_preview_frame_info_t frame_info = {};
        ret = camera_preview_copy_latest_rgb888(s_face_detect.rgb_buffer, s_face_detect.rgb_buffer_size, &frame_info);
        if (ret == ESP_ERR_INVALID_SIZE) {
            ret = face_detect_trigger_ensure_rgb_buffer(frame_info.len);
            if (ret != ESP_OK) {
                ESP_LOGE(TAG, "alloc rgb buffer failed: %s", esp_err_to_name(ret));
                face_detect_trigger_post_banner(FACE_DETECT_BANNER_ERROR, "No memory");
                vTaskDelay(pdMS_TO_TICKS(FACE_DETECT_LOOP_INTERVAL_MS));
                continue;
            }

            ret = camera_preview_copy_latest_rgb888(s_face_detect.rgb_buffer, s_face_detect.rgb_buffer_size, &frame_info);
        }
        if (ret == ESP_ERR_NOT_FOUND || ret == ESP_ERR_INVALID_STATE) {
            vTaskDelay(pdMS_TO_TICKS(FACE_DETECT_LOOP_INTERVAL_MS));
            continue;
        }

        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "copy preview frame failed: %s", esp_err_to_name(ret));
            face_detect_trigger_post_banner(FACE_DETECT_BANNER_ERROR, esp_err_to_name(ret));
            vTaskDelay(pdMS_TO_TICKS(FACE_DETECT_LOOP_INTERVAL_MS));
            continue;
        }

        if (frame_info.sequence == 0) {
            vTaskDelay(pdMS_TO_TICKS(FACE_DETECT_LOOP_INTERVAL_MS));
            continue;
        }

        if (xSemaphoreTake(s_face_detect.mutex, portMAX_DELAY) == pdTRUE) {
            if (frame_info.sequence == s_face_detect.last_frame_sequence) {
                xSemaphoreGive(s_face_detect.mutex);
                vTaskDelay(pdMS_TO_TICKS(FACE_DETECT_LOOP_INTERVAL_MS));
                continue;
            }
            s_face_detect.last_frame_sequence = frame_info.sequence;
            xSemaphoreGive(s_face_detect.mutex);
        }
        if (xSemaphoreTake(s_face_detect.mutex, portMAX_DELAY) == pdTRUE) {
            bool screen_sleeping = s_face_detect.screen_sleeping;
            xSemaphoreGive(s_face_detect.mutex);

            if (screen_sleeping) {
                bool wake_screen = false;
                uint16_t avg_diff = 0;
                uint16_t changed_count = 0;

                if (xSemaphoreTake(s_face_detect.mutex, portMAX_DELAY) == pdTRUE) {
                    wake_screen = face_detect_trigger_detect_motion(s_face_detect.rgb_buffer,
                                                                    frame_info.width,
                                                                    frame_info.height,
                                                                    &avg_diff,
                                                                    &changed_count);
                    if (wake_screen) {
                        s_face_detect.screen_sleeping = false;
                        s_face_detect.no_face_tick = 0;
                        s_face_detect.motion_reference_valid = false;
                        s_face_detect.motion_consecutive_hits = 0;
                    }
                    xSemaphoreGive(s_face_detect.mutex);
                }

                if (wake_screen) {
                    ESP_LOGI(TAG,
                             "motion wake detected: avg_diff=%u changed=%u frame=%ux%u",
                             (unsigned int)avg_diff,
                             (unsigned int)changed_count,
                             frame_info.width,
                             frame_info.height);
                    display_status_set_screen_enabled(true);
                }

                vTaskDelay(pdMS_TO_TICKS(FACE_DETECT_LOOP_INTERVAL_MS));
                continue;
            }
        }

        dl::image::img_t img = {
            .data = s_face_detect.rgb_buffer,
            .width = frame_info.width,
            .height = frame_info.height,
            .pix_type = dl::image::DL_IMAGE_PIX_TYPE_RGB888,
        };

        auto &results = s_face_detect.detector->run(img);
        if (!results.empty()) {
            bool wake_screen = false;
            const auto &first_result = results.front();
            if (first_result.box.size() >= 4U) {
                camera_preview_set_face_box(first_result.box[0],
                                            first_result.box[1],
                                            first_result.box[2],
                                            first_result.box[3]);
            }
            if (xSemaphoreTake(s_face_detect.mutex, portMAX_DELAY) == pdTRUE) {
                s_face_detect.loop_counter = 0;
                s_face_detect.consecutive_misses = 0;
                s_face_detect.no_face_tick = 0;
                wake_screen = s_face_detect.screen_sleeping;
                s_face_detect.screen_sleeping = false;
                s_face_detect.consecutive_hits++;
                ESP_LOGI(TAG,
                         "face detected, consecutive=%u size=%ux%u count=%u",
                         (unsigned int)s_face_detect.consecutive_hits,
                         frame_info.width,
                         frame_info.height,
                         (unsigned int)results.size());

                if (s_face_detect.consecutive_hits >= FACE_DETECT_CONSECUTIVE_THRESHOLD) {
                    s_face_detect.consecutive_hits = 0;
                    s_face_detect.consecutive_misses = 0;
                    s_face_detect.detecting_banner_shown = false;
                    xSemaphoreGive(s_face_detect.mutex);

                    if (wake_screen) {
                        display_status_set_screen_enabled(true);
                    }

                    ESP_LOGI(TAG, "face detect confirmed");
                    face_detect_trigger_post_banner(FACE_DETECT_BANNER_FOUND, "Local detect");
#if APP_CONFIG_FACE_DETECT_TRIGGER_FLOW
                    if (!clockin_flow_is_busy()) {
                        ESP_LOGI(TAG, "trigger clockin flow from face detect");
                        ESP_LOGI(TAG, "pause detect before clockin flow");
                        (void)face_detect_trigger_pause();
                        ui_menu_suspend_preview_restart(500);
                        camera_preview_stop();
                        vTaskDelay(pdMS_TO_TICKS(300));
                        display_status_set_text_updates_suspended(false);
                        ESP_LOGI(TAG, "pause detect finished, trigger flow now");
                        clockin_flow_trigger();
                    } else {
                        ESP_LOGI(TAG, "busy, trigger skipped");
                    }
#else
                    ESP_LOGI(TAG, "pause detect after face found");
                    (void)face_detect_trigger_pause();
                    ESP_LOGI(TAG, "pause detect finished");
#endif
                } else {
                    xSemaphoreGive(s_face_detect.mutex);
                    if (wake_screen) {
                        display_status_set_screen_enabled(true);
                    }
                }
            }
        } else {
            bool sleep_screen = false;
            TickType_t now = xTaskGetTickCount();
            if (xSemaphoreTake(s_face_detect.mutex, portMAX_DELAY) == pdTRUE) {
                s_face_detect.loop_counter++;
                if (s_face_detect.consecutive_hits != 0) {
                    s_face_detect.consecutive_misses++;
                    if (s_face_detect.consecutive_misses > FACE_DETECT_MISS_TOLERANCE) {
                        ESP_LOGI(TAG, "face streak reset");
                        s_face_detect.consecutive_hits = 0;
                        s_face_detect.consecutive_misses = 0;
                    }
                }
                if (s_face_detect.no_face_tick == 0) {
                    s_face_detect.no_face_tick = now;
                } else if (!s_face_detect.screen_sleeping &&
                           (now - s_face_detect.no_face_tick) >= pdMS_TO_TICKS(FACE_DETECT_SCREEN_IDLE_OFF_MS)) {
                    s_face_detect.screen_sleeping = true;
                    sleep_screen = true;
                }
                if ((s_face_detect.loop_counter % 10U) == 0U) {
                    ESP_LOGI(TAG, "detect loop alive, no face, frame=%ux%u", frame_info.width, frame_info.height);
                }
                xSemaphoreGive(s_face_detect.mutex);
            }
            if (sleep_screen) {
                display_status_set_screen_enabled(false);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(FACE_DETECT_LOOP_INTERVAL_MS));
    }
}

extern "C" esp_err_t face_detect_trigger_init(void)
{
    if (s_face_detect.initialized) {
        return ESP_OK;
    }

    s_face_detect.mutex = xSemaphoreCreateMutex();
    if (s_face_detect.mutex == NULL) {
        return ESP_ERR_NO_MEM;
    }

    if (xTaskCreate(face_detect_trigger_task,
                    "face_detect",
                    FACE_DETECT_TASK_STACK_SIZE,
                    NULL,
                    FACE_DETECT_TASK_PRIORITY,
                    &s_face_detect.task_handle) != pdPASS) {
        vSemaphoreDelete(s_face_detect.mutex);
        s_face_detect.mutex = NULL;
        return ESP_ERR_NO_MEM;
    }

    s_face_detect.initialized = true;
    ESP_LOGI(TAG, "face detect module initialized");
    return ESP_OK;
}

extern "C" esp_err_t face_detect_trigger_start(void)
{
    esp_err_t ret;

    if (!s_face_detect.initialized) {
        ret = face_detect_trigger_init();
        if (ret != ESP_OK) {
            return ret;
        }
    }

    face_detect_trigger_post_banner(FACE_DETECT_BANNER_INIT, "Loading model");
    ret = face_detect_trigger_ensure_detector();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "face detect start failed: %s", esp_err_to_name(ret));
        face_detect_trigger_post_banner(FACE_DETECT_BANNER_ERROR, esp_err_to_name(ret));
        return ret;
    }

    ret = face_detect_trigger_ensure_rgb_buffer(FACE_DETECT_RGB_BUFFER_PREALLOC);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "prealloc rgb buffer failed: %s", esp_err_to_name(ret));
        face_detect_trigger_post_banner(FACE_DETECT_BANNER_ERROR, "No memory");
        return ret;
    }

    ESP_LOGI(TAG,
             "face detect preloaded, internal=%uKB psram=%uKB",
             (unsigned int)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024U),
             (unsigned int)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024U));

    if (xSemaphoreTake(s_face_detect.mutex, portMAX_DELAY) == pdTRUE) {
        s_face_detect.state = FACE_DETECT_RUNNING;
        s_face_detect.consecutive_hits = 0;
        s_face_detect.consecutive_misses = 0;
        s_face_detect.detecting_banner_shown = false;
        s_face_detect.auto_resume_tick = 0;
        s_face_detect.detect_ready_tick = xTaskGetTickCount() + pdMS_TO_TICKS(APP_CONFIG_FACE_DETECT_START_DELAY_MS);
        s_face_detect.loop_counter = 0;
        s_face_detect.last_frame_sequence = 0;
        s_face_detect.no_face_tick = 0;
        s_face_detect.screen_sleeping = false;
        s_face_detect.motion_reference_valid = false;
        s_face_detect.motion_consecutive_hits = 0;
        xSemaphoreGive(s_face_detect.mutex);
    }

    display_status_set_screen_enabled(true);
    display_status_set_text_updates_suspended(true);
    face_detect_trigger_post_banner(FACE_DETECT_BANNER_READY, "Face detect mode");
    ESP_LOGI(TAG, "face detect task started");
    return ESP_OK;
}
extern "C" esp_err_t face_detect_trigger_stop(void)
{
    if (!s_face_detect.initialized || s_face_detect.mutex == NULL) {
        return ESP_OK;
    }

    if (xSemaphoreTake(s_face_detect.mutex, portMAX_DELAY) == pdTRUE) {
        s_face_detect.state = FACE_DETECT_IDLE;
        s_face_detect.consecutive_hits = 0;
        s_face_detect.consecutive_misses = 0;
        s_face_detect.detecting_banner_shown = false;
        s_face_detect.auto_resume_tick = 0;
        s_face_detect.detect_ready_tick = 0;
        s_face_detect.loop_counter = 0;
        s_face_detect.last_frame_sequence = 0;
        s_face_detect.no_face_tick = 0;
        s_face_detect.screen_sleeping = false;
        s_face_detect.motion_reference_valid = false;
        s_face_detect.motion_consecutive_hits = 0;
        s_face_detect.pending_banner = FACE_DETECT_BANNER_NONE;
        s_face_detect.pending_detail[0] = '\0';
        xSemaphoreGive(s_face_detect.mutex);
    }

    display_status_set_screen_enabled(true);
    display_status_set_text_updates_suspended(false);
    face_detect_trigger_restore_standby_page();
    ESP_LOGI(TAG, "face detect task stopped");
    return ESP_OK;
}
extern "C" esp_err_t face_detect_trigger_pause(void)
{
    if (!s_face_detect.initialized || s_face_detect.mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    if (xSemaphoreTake(s_face_detect.mutex, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

#if APP_CONFIG_FACE_DETECT_TRIGGER_FLOW
    esp_err_t ret = face_detect_trigger_pause_locked("Flow busy", 0);
#else
    esp_err_t ret = face_detect_trigger_pause_locked("Face found", xTaskGetTickCount() + pdMS_TO_TICKS(FACE_DETECT_PAUSE_AFTER_FOUND_MS));
#endif
    xSemaphoreGive(s_face_detect.mutex);
    return ret;
}

extern "C" esp_err_t face_detect_trigger_resume(void)
{
    if (!s_face_detect.initialized || s_face_detect.mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    if (xSemaphoreTake(s_face_detect.mutex, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    esp_err_t ret = face_detect_trigger_resume_locked("Manual resume");
    xSemaphoreGive(s_face_detect.mutex);
    return ret;
}

extern "C" face_detect_state_t face_detect_trigger_get_state(void)
{
    face_detect_state_t state = FACE_DETECT_IDLE;

    if (!s_face_detect.initialized || s_face_detect.mutex == NULL) {
        return FACE_DETECT_IDLE;
    }

    if (xSemaphoreTake(s_face_detect.mutex, portMAX_DELAY) == pdTRUE) {
        state = s_face_detect.state;
        xSemaphoreGive(s_face_detect.mutex);
    }

    return state;
}



















