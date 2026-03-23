#include "display_status.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "app_config.h"
#include "iic.h"
#include "lcd.h"

#define DISPLAY_STATUS_SYSINFO_LEN 48
#define DISPLAY_STATUS_LINE_LEN 128
#define DISPLAY_STATUS_TOPBAR_HEIGHT 20
#define DISPLAY_STATUS_LCD_WIDTH 240

typedef struct
{
    char line1[DISPLAY_STATUS_LINE_LEN];
    char line2[DISPLAY_STATUS_LINE_LEN];
    char sysinfo[DISPLAY_STATUS_SYSINFO_LEN];
} display_status_state_t;

static const char *TAG = "display_status";
static SemaphoreHandle_t s_display_mutex = NULL;
static bool s_lcd_ready = false;
static bool s_lcd_init_attempted = false;
static bool s_sysinfo_task_started = false;
static i2c_obj_t s_i2c_master;
static display_status_state_t s_display_state = {0};

static const char *display_status_translate_exact(const char *text)
{
    if (text == NULL)
    {
        return "";
    }

    if (strcmp(text, "系统启动中") == 0)
        return "System Boot";
    if (strcmp(text, "正在初始化WiFi模块") == 0)
        return "Init WiFi";
    if (strcmp(text, "正在读取配置") == 0)
        return "Load Config";
    if (strcmp(text, "请稍候") == 0)
        return "Please wait";
    if (strcmp(text, "未找到WiFi配置") == 0)
        return "No WiFi Config";
    if (strcmp(text, "准备进入配网模式") == 0)
        return "Start AP Setup";
    if (strcmp(text, "正在连接WiFi") == 0)
        return "Connecting";
    if (strcmp(text, "WiFi已连接") == 0)
        return "WiFi Connected";
    if (strcmp(text, "获取IP成功") == 0)
        return "IP Ready";
    if (strcmp(text, "WiFi连接失败") == 0)
        return "WiFi Failed";
    if (strcmp(text, "进入配网模式") == 0)
        return "AP Provision";
    if (strcmp(text, "配网网页已启动") == 0)
        return "Portal Ready";
    if (strcmp(text, "请连接热点后访问 192.168.4.1") == 0)
        return "Open 192.168.4.1";
    if (strcmp(text, "收到新的WiFi配置") == 0)
        return "New WiFi";
    if (strcmp(text, "配网成功，正在重连") == 0)
        return "Saved, Retry";
    if (strcmp(text, "NVS读取失败") == 0)
        return "NVS Load Fail";
    if (strcmp(text, "NVS保存失败") == 0)
        return "NVS Save Fail";
    if (strcmp(text, "请重新提交配网信息") == 0)
        return "Submit again";
    if (strcmp(text, "配置已清除，重启中") == 0)
        return "Config Cleared";
    if (strcmp(text, "请稍候...") == 0)
        return "Restarting";
    if (strcmp(text, "清除 WiFi 配置失败") == 0)
        return "Clear Fail";
    if (strcmp(text, "正在获取IP") == 0)
        return "Getting IP";
    if (strcmp(text, "按键事件") == 0)
        return "Key Event";

    return NULL;
}

static void display_status_ascii_fallback(const char *text, char *out, size_t out_len)
{
    size_t in_index = 0;
    size_t out_index = 0;
    const char *translated = display_status_translate_exact(text);

    if (out == NULL || out_len == 0)
    {
        return;
    }

    if (translated != NULL)
    {
        strlcpy(out, translated, out_len);
        return;
    }

    if (text == NULL)
    {
        out[0] = '\0';
        return;
    }

    if (strncmp(text, "热点: ", strlen("热点: ")) == 0)
    {
        snprintf(out, out_len, "AP: %s", text + strlen("热点: "));
        return;
    }

    if (strncmp(text, "重试 ", strlen("重试 ")) == 0)
    {
        snprintf(out, out_len, "Retry %s", text + strlen("重试 "));
        return;
    }

    if (strncmp(text, "KEY", strlen("KEY")) == 0)
    {
        const char *space = strchr(text, ' ');
        if (space != NULL)
        {
            char key_name[8] = {0};
            size_t key_len = (size_t)(space - text);

            if (key_len >= sizeof(key_name))
            {
                key_len = sizeof(key_name) - 1;
            }

            memcpy(key_name, text, key_len);
            key_name[key_len] = '\0';

            if (strstr(space + 1, "点按") != NULL)
            {
                snprintf(out, out_len, "%s Click", key_name);
                return;
            }

            if (strstr(space + 1, "长按") != NULL)
            {
                snprintf(out, out_len, "%s Hold", key_name);
                return;
            }
        }
    }

    while (text[in_index] != '\0' && out_index + 1 < out_len)
    {
        unsigned char ch = (unsigned char)text[in_index];
        if (ch >= 32 && ch <= 126)
        {
            out[out_index++] = (char)ch;
            in_index++;
        }
        else if (ch < 128)
        {
            out[out_index++] = ' ';
            in_index++;
        }
        else
        {
            out[out_index++] = '?';
            while ((text[in_index] & 0xC0) == 0x80)
            {
                in_index++;
            }
            in_index++;
        }
    }

    out[out_index] = '\0';
}

static void display_status_draw_topbar_locked(void)
{
    char sysinfo_ascii[DISPLAY_STATUS_SYSINFO_LEN] = {0};

    if (!s_lcd_ready || !APP_CONFIG_LCD_SHOW_SYSINFO)
    {
        return;
    }

    display_status_ascii_fallback(s_display_state.sysinfo, sysinfo_ascii, sizeof(sysinfo_ascii));
    lcd_fill(0, 0, lcd_self.width - 1, DISPLAY_STATUS_TOPBAR_HEIGHT - 1, LGRAY);
    lcd_draw_hline(0, DISPLAY_STATUS_TOPBAR_HEIGHT, lcd_self.width, GRAY);
    lcd_show_string(4, 4, DISPLAY_STATUS_LCD_WIDTH - 8, 12, 12, sysinfo_ascii, BLACK);
}

static void display_status_draw_body_locked(void)
{
    char lcd_line1[32] = {0};
    char lcd_line2[32] = {0};
    uint16_t body_start_y = APP_CONFIG_LCD_SHOW_SYSINFO ? (DISPLAY_STATUS_TOPBAR_HEIGHT + 1) : 0;
    uint16_t line1_y = APP_CONFIG_LCD_SHOW_SYSINFO ? 38 : 30;
    uint16_t line2_y = APP_CONFIG_LCD_SHOW_SYSINFO ? 82 : 70;

    if (!s_lcd_ready)
    {
        return;
    }

    display_status_ascii_fallback(s_display_state.line1, lcd_line1, sizeof(lcd_line1));
    display_status_ascii_fallback(s_display_state.line2, lcd_line2, sizeof(lcd_line2));

    lcd_fill(0, body_start_y, lcd_self.width - 1, lcd_self.height - 1, WHITE);
    lcd_show_string(10, line1_y, 220, 24, 24, lcd_line1, RED);
    lcd_show_string(10, line2_y, 220, 16, 16, lcd_line2, BLUE);
    lcd_show_string(10, 220, 220, 12, 12, "ClockIn", BLACK);
}

static void display_status_draw_lcd_locked(bool full_redraw)
{
    if (!s_lcd_ready)
    {
        return;
    }

    if (full_redraw)
    {
        lcd_clear(WHITE);
        display_status_draw_topbar_locked();
        display_status_draw_body_locked();
    }
    else
    {
        display_status_draw_topbar_locked();
    }
}

static void display_status_update_sysinfo_locked(void)
{
    unsigned int cpu_usage = 0;
    unsigned int idle_percent = 0;
    size_t total_ram = 0;
    size_t free_ram = 0;
    size_t used_ram = 0;
    size_t total_psram = 0;
    size_t free_psram = 0;
    size_t used_psram = 0;
    unsigned int used_ram_kb = 0;
    unsigned int total_ram_kb = 0;
    unsigned int used_psram_mb_x10 = 0;
    unsigned int total_psram_mb_x10 = 0;

    if (!APP_CONFIG_LCD_SHOW_SYSINFO)
    {
        s_display_state.sysinfo[0] = '\0';
        return;
    }

#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
    idle_percent = (unsigned int)ulTaskGetIdleRunTimePercent();
    cpu_usage = (idle_percent <= 100U) ? (100U - idle_percent) : 0U;
#endif

    total_ram = heap_caps_get_total_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    free_ram = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (total_ram > 0 && free_ram <= total_ram)
    {
        used_ram = total_ram - free_ram;
        used_ram_kb = (unsigned int)(used_ram / 1024U);
        total_ram_kb = (unsigned int)(total_ram / 1024U);
    }

    total_psram = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    free_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    if (total_psram > 0 && free_psram <= total_psram)
    {
        used_psram = total_psram - free_psram;
        used_psram_mb_x10 = (unsigned int)((used_psram * 10U) / (1024U * 1024U));
        total_psram_mb_x10 = (unsigned int)((total_psram * 10U) / (1024U * 1024U));
    }

    snprintf(s_display_state.sysinfo,
             sizeof(s_display_state.sysinfo),
             "CPU:%02u%% R:%u/%uKB P:%u.%u/%u.%uMB",
             (unsigned int)cpu_usage,
             (unsigned int)used_ram_kb,
             (unsigned int)total_ram_kb,
             (unsigned int)(used_psram_mb_x10 / 10U),
             (unsigned int)(used_psram_mb_x10 % 10U),
             (unsigned int)(total_psram_mb_x10 / 10U),
             (unsigned int)(total_psram_mb_x10 % 10U));
}

static void display_status_monitor_task(void *arg)
{
    (void)arg;

    while (1)
    {
        if (xSemaphoreTake(s_display_mutex, portMAX_DELAY) == pdTRUE)
        {
            display_status_update_sysinfo_locked();
            display_status_draw_lcd_locked(false);
            xSemaphoreGive(s_display_mutex);
        }

        vTaskDelay(pdMS_TO_TICKS(APP_CONFIG_LCD_SYSINFO_REFRESH_MS));
    }
}

esp_err_t display_status_init(void)
{
    if (s_display_mutex != NULL)
    {
        return ESP_OK;
    }

    s_display_mutex = xSemaphoreCreateMutex();
    if (s_display_mutex == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    if (!s_lcd_init_attempted)
    {
        s_lcd_init_attempted = true;
        s_i2c_master = iic_init(I2C_NUM_0);
        spi2_init();
        xl9555_init(s_i2c_master);
        lcd_init();
        s_lcd_ready = true;
        ESP_LOGI(TAG, "LCD 显示初始化完成");
    }

    if (APP_CONFIG_LCD_SHOW_SYSINFO)
    {
        display_status_update_sysinfo_locked();

        if (!s_sysinfo_task_started)
        {
            if (xTaskCreate(display_status_monitor_task, "disp_mon", 4096, NULL, 3, NULL) == pdPASS)
            {
                s_sysinfo_task_started = true;
            }
            else
            {
                ESP_LOGW(TAG, "系统信息刷新任务创建失败");
            }
        }
    }

    return ESP_OK;
}

void display_status_show(const char *line1, const char *line2)
{
    const char *safe_line1 = (line1 != NULL) ? line1 : "";
    const char *safe_line2 = (line2 != NULL) ? line2 : "";

    if (s_display_mutex == NULL)
    {
        if (display_status_init() != ESP_OK)
        {
            ESP_LOGE(TAG, "显示模块初始化失败");
            return;
        }
    }

    if (xSemaphoreTake(s_display_mutex, portMAX_DELAY) == pdTRUE)
    {
        strlcpy(s_display_state.line1, safe_line1, sizeof(s_display_state.line1));
        strlcpy(s_display_state.line2, safe_line2, sizeof(s_display_state.line2));

        ESP_LOGI(TAG, "%s | %s", safe_line1, safe_line2);
        printf("\r\n====================\r\n%s\r\n%s\r\n====================\r\n", safe_line1, safe_line2);

        if (APP_CONFIG_LCD_SHOW_SYSINFO)
        {
            display_status_update_sysinfo_locked();
        }
        display_status_draw_lcd_locked(true);
        xSemaphoreGive(s_display_mutex);
    }
}

void display_status_showf(const char *line1, const char *format, ...)
{
    char line2[128] = {0};
    va_list args;

    if (format == NULL)
    {
        display_status_show(line1, "");
        return;
    }

    va_start(args, format);
    vsnprintf(line2, sizeof(line2), format, args);
    va_end(args);

    display_status_show(line1, line2);
}
