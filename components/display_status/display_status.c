#include "display_status.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "iic.h"
#include "lcd.h"

static const char *TAG = "display_status";
static SemaphoreHandle_t s_display_mutex = NULL;
static bool s_lcd_ready = false;
static bool s_lcd_init_attempted = false;
static i2c_obj_t s_i2c_master;

static const char *display_status_translate_exact(const char *text)
{
    if (text == NULL)
    {
        return "";
    }

    if (strcmp(text, "系统启动中") == 0) return "System Boot";
    if (strcmp(text, "正在初始化WiFi模块") == 0) return "Init WiFi";
    if (strcmp(text, "正在读取配置") == 0) return "Load Config";
    if (strcmp(text, "请稍候") == 0) return "Please wait";
    if (strcmp(text, "未找到WiFi配置") == 0) return "No WiFi Config";
    if (strcmp(text, "准备进入配网模式") == 0) return "Start AP Setup";
    if (strcmp(text, "正在连接WiFi") == 0) return "Connecting";
    if (strcmp(text, "WiFi已连接") == 0) return "WiFi Connected";
    if (strcmp(text, "获取IP成功") == 0) return "IP Ready";
    if (strcmp(text, "WiFi连接失败") == 0) return "WiFi Failed";
    if (strcmp(text, "进入配网模式") == 0) return "AP Provision";
    if (strcmp(text, "配网网页已启动") == 0) return "Portal Ready";
    if (strcmp(text, "请连接热点后访问 192.168.4.1") == 0) return "Open 192.168.4.1";
    if (strcmp(text, "收到新的WiFi配置") == 0) return "New WiFi";
    if (strcmp(text, "配网成功，正在重连") == 0) return "Saved, Retry";
    if (strcmp(text, "NVS读取失败") == 0) return "NVS Load Fail";
    if (strcmp(text, "NVS保存失败") == 0) return "NVS Save Fail";
    if (strcmp(text, "请重新提交配网信息") == 0) return "Submit again";
    if (strcmp(text, "配置已清除，重启中") == 0) return "Config Cleared";
    if (strcmp(text, "请稍候...") == 0) return "Restarting";
    if (strcmp(text, "清除 WiFi 配置失败") == 0) return "Clear Fail";
    if (strcmp(text, "正在获取IP") == 0) return "Getting IP";
    if (strcmp(text, "按键事件") == 0) return "Key Event";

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

static void display_status_draw_lcd(const char *line1, const char *line2)
{
    char lcd_line1[32] = {0};
    char lcd_line2[32] = {0};

    if (!s_lcd_ready)
    {
        return;
    }

    display_status_ascii_fallback(line1, lcd_line1, sizeof(lcd_line1));
    display_status_ascii_fallback(line2, lcd_line2, sizeof(lcd_line2));

    lcd_clear(WHITE);
    lcd_show_string(10, 30, 220, 24, 24, lcd_line1, RED);
    lcd_show_string(10, 70, 220, 16, 16, lcd_line2, BLUE);
    lcd_show_string(10, 220, 220, 12, 12, "ClockIn", BLACK);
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
        ESP_LOGI(TAG, "%s | %s", safe_line1, safe_line2);
        printf("\r\n====================\r\n%s\r\n%s\r\n====================\r\n", safe_line1, safe_line2);
        display_status_draw_lcd(safe_line1, safe_line2);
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

