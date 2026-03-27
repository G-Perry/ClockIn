#include "clockin_flow.h"

#include <stdbool.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "attendance_image_client.h"
#include "camera_capture.h"
#include "esp_log.h"
#include "startup_status.h"
#include "ui_pages.h"

#define CLOCKIN_FLOW_RESULT_HOLD_MS   3000
#define CLOCKIN_FLOW_COOLDOWN_MS      2000
#define CLOCKIN_FLOW_TASK_STACK_SIZE  6144
#define CLOCKIN_FLOW_TASK_PRIORITY    5
#define CLOCKIN_FLOW_CAPTURE_UI_SETTLE_MS       250
#define CLOCKIN_FLOW_CAPTURE_PROFILE_SETTLE_MS  300
#define CLOCKIN_FLOW_CAPTURE_DISCARD_COUNT      4
#define CLOCKIN_FLOW_CAPTURE_DISCARD_DELAY_MS   100
#define CLOCKIN_FLOW_CAPTURE_RETRY_COUNT        5
#define CLOCKIN_FLOW_CAPTURE_RETRY_DELAY_MS     150
#define CLOCKIN_FLOW_CAPTURE_REAPPLY_SETTLE_MS  400
#define CLOCKIN_FLOW_CAPTURE_REAPPLY_DISCARD_COUNT 3
#define CLOCKIN_FLOW_CAPTURE_REAPPLY_DISCARD_DELAY_MS 120

typedef enum
{
    CLOCKIN_FLOW_STATE_IDLE = 0,
    CLOCKIN_FLOW_STATE_CAPTURING,
    CLOCKIN_FLOW_STATE_UPLOADING,
    CLOCKIN_FLOW_STATE_RESULT_SUCCESS,
    CLOCKIN_FLOW_STATE_RESULT_FAILED,
    CLOCKIN_FLOW_STATE_RESULT_DUPLICATE,
    CLOCKIN_FLOW_STATE_RESULT_NOT_FOUND,
    CLOCKIN_FLOW_STATE_RESULT_NO_FACE,
    CLOCKIN_FLOW_STATE_RESULT_NET_ERROR,
    CLOCKIN_FLOW_STATE_COOLDOWN,
} clockin_flow_state_t;

typedef enum
{
    CLOCKIN_FLOW_CMD_TRIGGER = 0,
} clockin_flow_command_t;

typedef struct
{
    bool initialized;
    clockin_flow_state_t state;
    QueueHandle_t command_queue;
    SemaphoreHandle_t state_mutex;
} clockin_flow_context_t;

static const char *TAG = "clockin_flow";
static clockin_flow_context_t s_clockin_flow = {0};

static void clockin_flow_show_state(clockin_flow_state_t state, const attendance_image_client_info_t *info)
{
    if (state == CLOCKIN_FLOW_STATE_IDLE && startup_status_is_active())
    {
        return;
    }

    switch (state)
    {
        case CLOCKIN_FLOW_STATE_IDLE:
            ui_pages_show_view(UI_PAGES_VIEW_STANDBY, 0);
            break;
        case CLOCKIN_FLOW_STATE_CAPTURING:
            ui_pages_show_capturing();
            break;
        case CLOCKIN_FLOW_STATE_UPLOADING:
            ui_pages_show_uploading();
            break;
        case CLOCKIN_FLOW_STATE_RESULT_SUCCESS:
        case CLOCKIN_FLOW_STATE_RESULT_FAILED:
        case CLOCKIN_FLOW_STATE_RESULT_DUPLICATE:
        case CLOCKIN_FLOW_STATE_RESULT_NOT_FOUND:
        case CLOCKIN_FLOW_STATE_RESULT_NO_FACE:
        case CLOCKIN_FLOW_STATE_RESULT_NET_ERROR:
            ui_pages_show_result(info);
            break;
        case CLOCKIN_FLOW_STATE_COOLDOWN:
            ui_pages_show_cooldown();
            break;
        default:
            break;
    }
}

static void clockin_flow_set_state(clockin_flow_state_t state, const attendance_image_client_info_t *info)
{
    if (xSemaphoreTake(s_clockin_flow.state_mutex, portMAX_DELAY) == pdTRUE)
    {
        s_clockin_flow.state = state;
        xSemaphoreGive(s_clockin_flow.state_mutex);
    }

    clockin_flow_show_state(state, info);
}

static clockin_flow_state_t clockin_flow_map_result(attendance_image_result_t result)
{
    switch (result)
    {
        case ATTENDANCE_IMAGE_RESULT_SUCCESS:
            return CLOCKIN_FLOW_STATE_RESULT_SUCCESS;
        case ATTENDANCE_IMAGE_RESULT_DUPLICATE:
            return CLOCKIN_FLOW_STATE_RESULT_DUPLICATE;
        case ATTENDANCE_IMAGE_RESULT_NOT_FOUND:
            return CLOCKIN_FLOW_STATE_RESULT_NOT_FOUND;
        case ATTENDANCE_IMAGE_RESULT_NO_FACE:
            return CLOCKIN_FLOW_STATE_RESULT_NO_FACE;
        case ATTENDANCE_IMAGE_RESULT_NET_ERROR:
            return CLOCKIN_FLOW_STATE_RESULT_NET_ERROR;
        case ATTENDANCE_IMAGE_RESULT_UPLOAD_FAIL:
        case ATTENDANCE_IMAGE_RESULT_PARSE_ERROR:
        case ATTENDANCE_IMAGE_RESULT_FAILED:
        default:
            return CLOCKIN_FLOW_STATE_RESULT_FAILED;
    }
}

static void clockin_flow_task(void *arg)
{
    clockin_flow_command_t command;

    (void)arg;

    while (1)
    {
        camera_frame_t frame = {0};
        attendance_image_result_t upload_result = ATTENDANCE_IMAGE_RESULT_FAILED;
        attendance_image_client_info_t info = {
            .result = ATTENDANCE_IMAGE_RESULT_FAILED,
            .http_status = 0,
            .image_size = 0,
            .user = "",
            .type = "",
            .error = "",
        };
        clockin_flow_state_t result_state;
        esp_err_t ret;

        if (xQueueReceive(s_clockin_flow.command_queue, &command, portMAX_DELAY) != pdTRUE)
        {
            continue;
        }

        if (command != CLOCKIN_FLOW_CMD_TRIGGER)
        {
            continue;
        }

        clockin_flow_set_state(CLOCKIN_FLOW_STATE_CAPTURING, NULL);
        vTaskDelay(pdMS_TO_TICKS(CLOCKIN_FLOW_CAPTURE_UI_SETTLE_MS));

        ret = camera_capture_apply_upload_profile();
        if (ret == ESP_OK)
        {
            esp_err_t discard_ret;
            int capture_attempt;

            vTaskDelay(pdMS_TO_TICKS(CLOCKIN_FLOW_CAPTURE_PROFILE_SETTLE_MS));

            discard_ret = camera_capture_discard_frames(CLOCKIN_FLOW_CAPTURE_DISCARD_COUNT,
                                                        CLOCKIN_FLOW_CAPTURE_DISCARD_DELAY_MS);
            if (discard_ret != ESP_OK)
            {
                ESP_LOGW(TAG, "discard warmup failed: %s", esp_err_to_name(discard_ret));
                vTaskDelay(pdMS_TO_TICKS(CLOCKIN_FLOW_CAPTURE_RETRY_DELAY_MS));
            }

            ret = ESP_FAIL;
            for (capture_attempt = 0; capture_attempt < CLOCKIN_FLOW_CAPTURE_RETRY_COUNT; capture_attempt++)
            {
                ret = camera_capture_take(&frame);
                if (ret == ESP_OK)
                {
                    break;
                }

                ESP_LOGW(TAG,
                         "capture attempt %d/%d failed: %s",
                         capture_attempt + 1,
                         CLOCKIN_FLOW_CAPTURE_RETRY_COUNT,
                         esp_err_to_name(ret));
                vTaskDelay(pdMS_TO_TICKS(CLOCKIN_FLOW_CAPTURE_RETRY_DELAY_MS));
            }

            /* 第一轮仍失败，则重新 apply 一次 upload profile，再慢速暖机一次 */
            if (ret != ESP_OK)
            {
                ESP_LOGW(TAG, "capture still unstable, re-apply upload profile");

                ret = camera_capture_apply_upload_profile();
                if (ret == ESP_OK)
                {
                    vTaskDelay(pdMS_TO_TICKS(CLOCKIN_FLOW_CAPTURE_REAPPLY_SETTLE_MS));

                    discard_ret = camera_capture_discard_frames(
                        CLOCKIN_FLOW_CAPTURE_REAPPLY_DISCARD_COUNT,
                        CLOCKIN_FLOW_CAPTURE_REAPPLY_DISCARD_DELAY_MS);
                    if (discard_ret != ESP_OK)
                    {
                        ESP_LOGW(TAG, "reapply discard failed: %s", esp_err_to_name(discard_ret));
                        vTaskDelay(pdMS_TO_TICKS(CLOCKIN_FLOW_CAPTURE_RETRY_DELAY_MS));
                    }

                    ret = ESP_FAIL;
                    for (capture_attempt = 0; capture_attempt < 3; capture_attempt++)
                    {
                        ret = camera_capture_take(&frame);
                        if (ret == ESP_OK)
                        {
                            break;
                        }

                        ESP_LOGW(TAG,
                                 "capture retry after reapply %d/%d failed: %s",
                                 capture_attempt + 1,
                                 3,
                                 esp_err_to_name(ret));
                        vTaskDelay(pdMS_TO_TICKS(180));
                    }
                }
            }
        }
        if (ret != ESP_OK)
        {
            ESP_LOGE(TAG, "capture failed: %s", esp_err_to_name(ret));
            info.result = ATTENDANCE_IMAGE_RESULT_FAILED;
            strlcpy(info.error, esp_err_to_name(ret), sizeof(info.error));
            result_state = CLOCKIN_FLOW_STATE_RESULT_FAILED;
        }
        else
        {
            clockin_flow_set_state(CLOCKIN_FLOW_STATE_UPLOADING, NULL);
            ret = attendance_image_client_submit_frame(&frame, &upload_result);
            camera_capture_release(&frame);
            (void)attendance_image_client_get_last_info(&info);

            if (ret != ESP_OK)
            {
                ESP_LOGW(TAG,
                         "upload step returned: %s, result=%s",
                         esp_err_to_name(ret),
                         attendance_image_client_result_text(upload_result));
            }

            result_state = clockin_flow_map_result(upload_result);
        }

        clockin_flow_set_state(result_state, &info);
        vTaskDelay(pdMS_TO_TICKS(CLOCKIN_FLOW_RESULT_HOLD_MS));

        clockin_flow_set_state(CLOCKIN_FLOW_STATE_COOLDOWN, NULL);
        vTaskDelay(pdMS_TO_TICKS(CLOCKIN_FLOW_COOLDOWN_MS));

        clockin_flow_set_state(CLOCKIN_FLOW_STATE_IDLE, NULL);
    }
}

esp_err_t clockin_flow_init(void)
{
    esp_err_t ret;

    if (s_clockin_flow.initialized)
    {
        return ESP_OK;
    }

    startup_status_set_line(STARTUP_STATUS_ITEM_FLOW, "Flow: Init...");
    startup_status_set_ready(STARTUP_STATUS_ITEM_FLOW, false);
    startup_status_set_line(STARTUP_STATUS_ITEM_CAMERA, "Cam: On-Demand");
    startup_status_set_ready(STARTUP_STATUS_ITEM_CAMERA, true);

    s_clockin_flow.state_mutex = xSemaphoreCreateMutex();
    if (s_clockin_flow.state_mutex == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    s_clockin_flow.command_queue = xQueueCreate(1, sizeof(clockin_flow_command_t));
    if (s_clockin_flow.command_queue == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    if (xTaskCreate(clockin_flow_task,
                    "clockin_flow",
                    CLOCKIN_FLOW_TASK_STACK_SIZE,
                    NULL,
                    CLOCKIN_FLOW_TASK_PRIORITY,
                    NULL) != pdPASS)
    {
        return ESP_ERR_NO_MEM;
    }


    ret = attendance_image_client_init();
    if (ret != ESP_OK)
    {
        startup_status_set_line(STARTUP_STATUS_ITEM_FLOW, "Flow: Upload Err");
        return ret;
    }

    s_clockin_flow.state = CLOCKIN_FLOW_STATE_IDLE;
    s_clockin_flow.initialized = true;
    startup_status_set_line(STARTUP_STATUS_ITEM_FLOW, "Flow: Ready");
    startup_status_set_ready(STARTUP_STATUS_ITEM_FLOW, true);
    startup_status_try_finish();
    clockin_flow_show_state(CLOCKIN_FLOW_STATE_IDLE, NULL);
    ESP_LOGI(TAG, "clockin flow ready");
    return ESP_OK;
}

void clockin_flow_trigger(void)
{
    clockin_flow_command_t command = CLOCKIN_FLOW_CMD_TRIGGER;

    if (startup_status_is_active())
    {
        ESP_LOGI(TAG, "startup active, trigger ignored");
        return;
    }

    if (!s_clockin_flow.initialized)
    {
        ESP_LOGW(TAG, "flow not initialized");
        return;
    }

    if (xSemaphoreTake(s_clockin_flow.state_mutex, portMAX_DELAY) == pdTRUE)
    {
        if (s_clockin_flow.state != CLOCKIN_FLOW_STATE_IDLE)
        {
            ESP_LOGI(TAG, "busy, trigger ignored");
            xSemaphoreGive(s_clockin_flow.state_mutex);
            return;
        }

        s_clockin_flow.state = CLOCKIN_FLOW_STATE_CAPTURING;
        xSemaphoreGive(s_clockin_flow.state_mutex);
    }

    if (xQueueSend(s_clockin_flow.command_queue, &command, 0) != pdTRUE)
    {
        ESP_LOGW(TAG, "flow queue busy, trigger ignored");
        clockin_flow_set_state(CLOCKIN_FLOW_STATE_IDLE, NULL);
    }
}

bool clockin_flow_is_busy(void)
{
    bool busy = true;

    if (!s_clockin_flow.initialized)
    {
        return false;
    }

    if (xSemaphoreTake(s_clockin_flow.state_mutex, portMAX_DELAY) == pdTRUE)
    {
        busy = (s_clockin_flow.state != CLOCKIN_FLOW_STATE_IDLE);
        xSemaphoreGive(s_clockin_flow.state_mutex);
    }

    return busy;
}


