#include "ui_pages.h"

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "app_config.h"
#include "display_status.h"
#include "esp_heap_caps.h"
#include "wifi_manager.h"
#include "lcd.h"

#define UI_PAGES_LINE_LEN  64

static void ui_pages_show_text(const char *line1, const char *line2)
{
    display_status_show(line1, line2 != NULL ? line2 : "");
}

static void ui_pages_show_overlay(const char *line1, const char *line2, uint16_t accent_color)
{
    display_status_show_overlay(line1, line2 != NULL ? line2 : "", accent_color);
}

static void ui_pages_get_debug_snapshot(char *line1, size_t line1_len, char *line2, size_t line2_len)
{
    unsigned int cpu_usage = 0;
    unsigned int idle_percent = 0;
    size_t total_ram = 0;
    size_t free_ram = 0;
    size_t used_ram = 0;
    size_t total_psram = 0;
    size_t free_psram = 0;
    size_t used_psram = 0;
    unsigned int used_psram_mb_x10 = 0;
    unsigned int total_psram_mb_x10 = 0;

#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
    idle_percent = (unsigned int)ulTaskGetIdleRunTimePercent();
    cpu_usage = (idle_percent <= 100U) ? (100U - idle_percent) : 0U;
#endif

    total_ram = heap_caps_get_total_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    free_ram = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (total_ram > 0 && free_ram <= total_ram)
    {
        used_ram = total_ram - free_ram;
    }

    total_psram = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    free_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    if (total_psram > 0 && free_psram <= total_psram)
    {
        used_psram = total_psram - free_psram;
        used_psram_mb_x10 = (unsigned int)((used_psram * 10U) / (1024U * 1024U));
        total_psram_mb_x10 = (unsigned int)((total_psram * 10U) / (1024U * 1024U));
    }

    snprintf(line1, line1_len, "CPU:%u%% RAM:%u/%uK", cpu_usage, (unsigned int)(used_ram / 1024U), (unsigned int)(total_ram / 1024U));
    snprintf(line2,
             line2_len,
             "PS:%u.%u/%u.%uM",
             used_psram_mb_x10 / 10U,
             used_psram_mb_x10 % 10U,
             total_psram_mb_x10 / 10U,
             total_psram_mb_x10 % 10U);
}

esp_err_t ui_pages_init(void)
{
    return ESP_OK;
}

uint8_t ui_pages_get_phase_count(ui_pages_view_t view)
{
    switch (view)
    {
        case UI_PAGES_VIEW_STANDBY:
            return 1;
        case UI_PAGES_VIEW_WIFI_INFO:
            return 1;
        case UI_PAGES_VIEW_DEVICE_INFO:
            return 1;
        case UI_PAGES_VIEW_LAST_RESULT:
            return 3;
        case UI_PAGES_VIEW_DEBUG:
            return 3;
        default:
            return 1;
    }
}

void ui_pages_show_view(ui_pages_view_t view, uint8_t phase)
{
    wifi_manager_status_t wifi_status = {0};
    attendance_image_client_info_t last_info = {0};
    char line1[UI_PAGES_LINE_LEN] = {0};
    char line2[UI_PAGES_LINE_LEN] = {0};
    uint8_t phase_count = ui_pages_get_phase_count(view);

    if (phase_count == 0)
    {
        phase_count = 1;
    }
    phase %= phase_count;

    (void)wifi_manager_get_status(&wifi_status);
    (void)attendance_image_client_get_last_info(&last_info);

    switch (view)
    {
        case UI_PAGES_VIEW_STANDBY:
            break;

        case UI_PAGES_VIEW_WIFI_INFO:
        {
            char detail1[UI_PAGES_LINE_LEN] = {0};
            char detail2[UI_PAGES_LINE_LEN] = {0};
            char detail3[UI_PAGES_LINE_LEN] = {0};

            snprintf(detail1,
                     sizeof(detail1),
                     "State: %s",
                     wifi_status.connected ? "Connected" : (wifi_status.provisioning ? "Provisioning" : "Disconnected"));
            snprintf(detail2,
                     sizeof(detail2),
                     "%s: %s",
                     wifi_status.connected ? "SSID" : "AP",
                     wifi_status.connected ? (wifi_status.ssid[0] != '\0' ? wifi_status.ssid : "--")
                                          : (wifi_status.ap_ssid[0] != '\0' ? wifi_status.ap_ssid : "--"));
            if (wifi_status.connected)
            {
                snprintf(detail3, sizeof(detail3), "IP: %s", wifi_status.ip[0] != '\0' ? wifi_status.ip : "--");
            }
            else
            {
                snprintf(detail3, sizeof(detail3), "Mode: %s", wifi_status.provisioning ? "AP" : "STA");
            }

            display_status_show_dashboard("WiFi Info", detail1, detail2, detail3);
            break;
        }

        case UI_PAGES_VIEW_DEVICE_INFO:
        {
            char detail1[UI_PAGES_LINE_LEN] = {0};
            char detail2[UI_PAGES_LINE_LEN] = {0};
            char detail3[UI_PAGES_LINE_LEN] = {0};

            snprintf(detail1, sizeof(detail1), "Device: %s", APP_CONFIG_ATTENDANCE_DEVICE_ID);
            snprintf(detail2, sizeof(detail2), "Board: DNESP32S3");
            snprintf(detail3, sizeof(detail3), "App: ClockIn");
            display_status_show_dashboard("Device Info", detail1, detail2, detail3);
            break;
        }

        case UI_PAGES_VIEW_LAST_RESULT:
            switch (phase)
            {
                case 0:
                    if (last_info.user[0] != '\0' && last_info.type[0] != '\0')
                    {
                        snprintf(line2, sizeof(line2), "%s %s", last_info.user, last_info.type);
                    }
                    else if (last_info.user[0] != '\0')
                    {
                        strlcpy(line2, last_info.user, sizeof(line2));
                    }
                    else if (last_info.type[0] != '\0')
                    {
                        strlcpy(line2, last_info.type, sizeof(line2));
                    }
                    else
                    {
                        strlcpy(line2, "No detail", sizeof(line2));
                    }
                    ui_pages_show_text(attendance_image_client_result_text(last_info.result), line2);
                    break;
                case 1:
                    snprintf(line2, sizeof(line2), "%d", last_info.http_status);
                    ui_pages_show_text("Last HTTP", line2);
                    break;
                default:
                    ui_pages_show_text("Last Error", last_info.error[0] != '\0' ? last_info.error : "None");
                    break;
            }
            break;

        case UI_PAGES_VIEW_DEBUG:
            switch (phase)
            {
                case 0:
                    ui_pages_get_debug_snapshot(line1, sizeof(line1), line2, sizeof(line2));
                    ui_pages_show_text(line1, line2);
                    break;
                case 1:
                    snprintf(line1, sizeof(line1), "Img: %uB", (unsigned int)last_info.image_size);
                    snprintf(line2, sizeof(line2), "HTTP: %d", last_info.http_status);
                    ui_pages_show_text(line1, line2);
                    break;
                default:
                    ui_pages_show_text("Last Error", last_info.error[0] != '\0' ? last_info.error : "None");
                    break;
            }
            break;

        default:
            break;
    }
}

void ui_pages_show_menu(uint8_t index, uint8_t total, const char *item)
{
    char line1[32] = {0};
    char line2[48] = {0};

    snprintf(line1, sizeof(line1), "Menu %u/%u", (unsigned int)(index + 1), (unsigned int)total);
    snprintf(line2, sizeof(line2), "> %s", item != NULL ? item : "");
    ui_pages_show_text(line1, line2);
}

void ui_pages_show_reset_confirm(void)
{
    ui_pages_show_text("Reset WiFi?", "KEY1 Yes KEY3 No");
}

void ui_pages_show_capturing(void)
{
    ui_pages_show_overlay("Capturing...", "Please wait", YELLOW);
}

void ui_pages_show_uploading(void)
{
    ui_pages_show_overlay("Uploading...", "Please wait", BLUE);
}

void ui_pages_show_result(const attendance_image_client_info_t *info)
{
    char detail[UI_PAGES_LINE_LEN] = {0};

    if (info == NULL)
    {
        ui_pages_show_overlay("Failed", "", RED);
        return;
    }

    if (info->user[0] != '\0' && info->type[0] != '\0')
    {
        snprintf(detail, sizeof(detail), "%s %s", info->user, info->type);
    }
    else if (info->user[0] != '\0')
    {
        strlcpy(detail, info->user, sizeof(detail));
    }
    else if (info->type[0] != '\0')
    {
        strlcpy(detail, info->type, sizeof(detail));
    }
    else if (info->error[0] != '\0')
    {
        strlcpy(detail, info->error, sizeof(detail));
    }

    {
        uint16_t accent = RED;
        switch (info->result)
        {
            case ATTENDANCE_IMAGE_RESULT_SUCCESS:
                accent = GREEN;
                break;
            case ATTENDANCE_IMAGE_RESULT_DUPLICATE:
                accent = YELLOW;
                break;
            case ATTENDANCE_IMAGE_RESULT_NOT_FOUND:
            case ATTENDANCE_IMAGE_RESULT_NO_FACE:
            case ATTENDANCE_IMAGE_RESULT_NET_ERROR:
            case ATTENDANCE_IMAGE_RESULT_UPLOAD_FAIL:
            case ATTENDANCE_IMAGE_RESULT_PARSE_ERROR:
            case ATTENDANCE_IMAGE_RESULT_FAILED:
            default:
                accent = RED;
                break;
        }
        ui_pages_show_overlay(attendance_image_client_result_text(info->result), detail, accent);
    }
}

void ui_pages_show_cooldown(void)
{
    ui_pages_show_overlay("Cooling...", "Please wait", GRAY);
}
