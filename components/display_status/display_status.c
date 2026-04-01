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
#include "xl9555.h"

#define DISPLAY_STATUS_SYSINFO_LEN      48
#define DISPLAY_STATUS_LINE_LEN         128
#define DISPLAY_STATUS_TOPBAR_HEIGHT    20
#define DISPLAY_STATUS_LCD_WIDTH        240
#define DISPLAY_STATUS_FOOTER_TEXT      "ClockIn"

#define DISPLAY_STATUS_STANDARD_LINE1_X      10
#define DISPLAY_STATUS_STANDARD_LINE1_Y      38
#define DISPLAY_STATUS_STANDARD_LINE1_FONT   24
#define DISPLAY_STATUS_STANDARD_LINE1_WIDTH  216
#define DISPLAY_STATUS_STANDARD_LINE2_X      10
#define DISPLAY_STATUS_STANDARD_LINE2_Y      82
#define DISPLAY_STATUS_STANDARD_LINE2_FONT   16
#define DISPLAY_STATUS_STANDARD_LINE2_WIDTH  216

#define DISPLAY_STATUS_DASHBOARD_TITLE_X      10
#define DISPLAY_STATUS_DASHBOARD_TITLE_Y      38
#define DISPLAY_STATUS_DASHBOARD_TITLE_FONT   24
#define DISPLAY_STATUS_DASHBOARD_TITLE_WIDTH  216
#define DISPLAY_STATUS_DASHBOARD_DETAIL_X     10
#define DISPLAY_STATUS_DASHBOARD_DETAIL_FONT  16
#define DISPLAY_STATUS_DASHBOARD_DETAIL_WIDTH 216
#define DISPLAY_STATUS_DASHBOARD_DETAIL1_Y    92
#define DISPLAY_STATUS_DASHBOARD_DETAIL2_Y    118
#define DISPLAY_STATUS_DASHBOARD_DETAIL3_Y    144

#define DISPLAY_STATUS_STARTUP_TITLE_X      10
#define DISPLAY_STATUS_STARTUP_TITLE_Y      30
#define DISPLAY_STATUS_STARTUP_TITLE_FONT   24
#define DISPLAY_STATUS_STARTUP_TITLE_WIDTH  216
#define DISPLAY_STATUS_STARTUP_LINE_X       10
#define DISPLAY_STATUS_STARTUP_LINE_FONT    16
#define DISPLAY_STATUS_STARTUP_LINE_WIDTH   220
#define DISPLAY_STATUS_STARTUP_LINE1_Y      72
#define DISPLAY_STATUS_STARTUP_LINE2_Y      98
#define DISPLAY_STATUS_STARTUP_LINE3_Y      124
#define DISPLAY_STATUS_STARTUP_LINE4_Y      150
#define DISPLAY_STATUS_STARTUP_LINE5_Y      176

#define DISPLAY_STATUS_FOOTER_X       10
#define DISPLAY_STATUS_FOOTER_Y       220
#define DISPLAY_STATUS_FOOTER_WIDTH   220
#define DISPLAY_STATUS_FOOTER_FONT    12

#define DISPLAY_STATUS_OVERLAY_W              176
#define DISPLAY_STATUS_OVERLAY_H              46
#define DISPLAY_STATUS_OVERLAY_PADDING_X      12
#define DISPLAY_STATUS_OVERLAY_BOTTOM_MARGIN  18
#define DISPLAY_STATUS_OVERLAY_TITLE_OFFSET_Y 8
#define DISPLAY_STATUS_OVERLAY_TITLE_FONT     16
#define DISPLAY_STATUS_OVERLAY_DETAIL_OFFSET_Y 27
#define DISPLAY_STATUS_OVERLAY_DETAIL_FONT    12

typedef enum
{
    DISPLAY_STATUS_LAYOUT_STANDARD = 0,
    DISPLAY_STATUS_LAYOUT_DASHBOARD,
    DISPLAY_STATUS_LAYOUT_STARTUP,
} display_status_layout_t;

typedef struct
{
    display_status_layout_t layout;
    char line1[DISPLAY_STATUS_LINE_LEN];
    char line2[DISPLAY_STATUS_LINE_LEN];
    char line3[DISPLAY_STATUS_LINE_LEN];
    char line4[DISPLAY_STATUS_LINE_LEN];
    char line5[DISPLAY_STATUS_LINE_LEN];
    char line6[DISPLAY_STATUS_LINE_LEN];
    char sysinfo[DISPLAY_STATUS_SYSINFO_LEN];
} display_status_state_t;

static const char *TAG = "display_status";
static SemaphoreHandle_t s_display_mutex = NULL;
static bool s_lcd_ready = false;
static bool s_lcd_init_attempted = false;
static bool s_sysinfo_task_started = false;
static i2c_obj_t s_i2c_master;
static uint8_t *s_screen_buffer = NULL;
static size_t s_screen_buffer_size = 0;
static display_status_state_t s_display_state = {0};
static display_status_state_t s_drawn_state = {0};
static bool s_raw_frame_active = false;
static bool s_text_updates_suspended = false;
static bool s_force_direct_render = false;
static bool s_screen_enabled = true;

extern const unsigned char asc2_1206[95][12];
extern const unsigned char asc2_1608[95][16];
extern const unsigned char asc2_2412[95][48];
extern const unsigned char asc2_3216[95][128];

static const char *display_status_translate_exact(const char *text)
{
    if (text == NULL)
    {
        return NULL;
    }

    if (strcmp(text, "?????") == 0) return "Booting";
    if (strcmp(text, "???") == 0) return "Please wait";
    if (strcmp(text, "???...") == 0) return "Please wait";
    if (strcmp(text, "??????") == 0) return "Load Config";
    if (strcmp(text, "?????????") == 0) return "Reset WiFi";
    if (strcmp(text, "?? WiFi ????") == 0) return "Reset failed";
    if (strcmp(text, "NVS????") == 0) return "NVS Error";

    return NULL;
}

static const char *display_status_detail_translation(const char *detail)
{
    if (detail == NULL || detail[0] == '\0')
    {
        return NULL;
    }

    if (strcmp(detail, "?????") == 0) return "Waiting";
    if (strcmp(detail, "?????") == 0) return "Init...";
    if (strcmp(detail, "?????") == 0) return "On-Demand";
    if (strcmp(detail, "??????") == 0) return "Load Config";
    if (strcmp(detail, "????????IP") == 0) return "Getting IP";
    if (strcmp(detail, "????????") == 0) return "Conn Fail";
    if (strcmp(detail, "????????") == 0) return "Retry Conn";
    if (strcmp(detail, "?????????2.4G") == 0) return "No AP 2.4G";
    if (strcmp(detail, "???") == 0) return "Syncing";
    if (strcmp(detail, "????") == 0) return "Synced";
    if (strcmp(detail, "????") == 0) return "Sync Fail";
    if (strcmp(detail, "?? ????") == 0) return "Upload Err";
    if (strcmp(detail, "ready") == 0) return "Ready";

    return NULL;
}

static bool display_status_format_module_line(const char *prefix,
                                              const char *detail,
                                              char *out,
                                              size_t out_len)
{
    const char *translated = NULL;

    if (prefix == NULL || out == NULL || out_len == 0)
    {
        return false;
    }

    if (detail == NULL)
    {
        snprintf(out, out_len, "%s", prefix);
        return true;
    }

    while (*detail == ' ')
    {
        detail++;
    }

    translated = display_status_detail_translation(detail);
    if (translated != NULL)
    {
        snprintf(out, out_len, "%s: %s", prefix, translated);
        return true;
    }

    if (strncmp(detail, "????WiFi ", strlen("????WiFi ")) == 0)
    {
        snprintf(out, out_len, "%s: Join %s", prefix, detail + strlen("????WiFi "));
        return true;
    }

    if (strncmp(detail, "???IP ", strlen("???IP ")) == 0)
    {
        snprintf(out, out_len, "%s: IP %s", prefix, detail + strlen("???IP "));
        return true;
    }

    if (strstr(detail, "JPEG QVGA") != NULL)
    {
        snprintf(out, out_len, "%s: JPEG QVGA", prefix);
        return true;
    }

    if (strstr(detail, "ready") != NULL)
    {
        snprintf(out, out_len, "%s: Ready", prefix);
        return true;
    }

    if (strstr(detail, "Manual") != NULL || strstr(detail, "Auto") != NULL || strstr(detail, "Face Detect") != NULL)
    {
        snprintf(out, out_len, "%s: %s", prefix, detail);
        return true;
    }

    snprintf(out, out_len, "%s", prefix);
    return true;
}

static bool display_status_translate_module_line(const char *text, char *out, size_t out_len)
{
    const char *detail = NULL;
    const char *sep = NULL;

    if (text == NULL || out == NULL || out_len == 0)
    {
        return false;
    }

    if (strncmp(text, "WiFi: ", 6) == 0 ||
        strncmp(text, "Cam: ", 5) == 0 ||
        strncmp(text, "Time: ", 6) == 0 ||
        strncmp(text, "Flow: ", 6) == 0 ||
        strncmp(text, "Trig: ", 6) == 0 ||
        strcmp(text, "Booting") == 0)
    {
        return false;
    }

    sep = strchr(text, ':');
    if (sep == NULL)
    {
        sep = strstr(text, "?");
    }
    if (sep != NULL)
    {
        detail = sep + ((*sep == ':') ? 1 : (int)strlen("?"));
    }

    if (strncmp(text, "WiFi??", strlen("WiFi??")) == 0)
    {
        return display_status_format_module_line("WiFi", detail, out, out_len);
    }

    if (strncmp(text, "Camera??", strlen("Camera??")) == 0)
    {
        return display_status_format_module_line("Cam", detail, out, out_len);
    }

    if (strncmp(text, "????", strlen("????")) == 0)
    {
        return display_status_format_module_line("Time", detail, out, out_len);
    }

    if (strncmp(text, "????", strlen("????")) == 0)
    {
        return display_status_format_module_line("Flow", detail, out, out_len);
    }

    if (strncmp(text, "????", strlen("????")) == 0)
    {
        return display_status_format_module_line("Trig", detail, out, out_len);
    }

    return false;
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

    if (display_status_translate_module_line(text, out, out_len))
    {
        return;
    }

    if (text == NULL)
    {
        out[0] = '\0';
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
            if (strstr(space + 1, "Click") != NULL)
            {
                snprintf(out, out_len, "%s Click", key_name);
                return;
            }
            if (strstr(space + 1, "Hold") != NULL)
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
static bool display_status_ensure_screen_buffer_locked(void)
{
    size_t required_size;

    if (!s_lcd_ready)
    {
        return false;
    }

    required_size = (size_t)lcd_self.width * lcd_self.height * 2U;
    if (s_screen_buffer != NULL && s_screen_buffer_size == required_size)
    {
        return true;
    }

    if (s_screen_buffer != NULL)
    {
        heap_caps_free(s_screen_buffer);
        s_screen_buffer = NULL;
        s_screen_buffer_size = 0;
    }

    s_screen_buffer = (uint8_t *)heap_caps_malloc(required_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_screen_buffer == NULL)
    {
        s_screen_buffer = (uint8_t *)heap_caps_malloc(required_size, MALLOC_CAP_8BIT);
    }

    if (s_screen_buffer == NULL)
    {
        ESP_LOGW(TAG, "display screen buffer alloc failed");
        return false;
    }

    s_screen_buffer_size = required_size;
    return true;
}

static void display_status_buffer_fill(uint8_t *buffer, size_t buffer_size, uint16_t color)
{
    size_t i;
    uint8_t hi = (uint8_t)(color >> 8);
    uint8_t lo = (uint8_t)(color & 0xFF);

    for (i = 0; i + 1 < buffer_size; i += 2)
    {
        buffer[i] = hi;
        buffer[i + 1] = lo;
    }
}

static void display_status_buffer_set_pixel(uint8_t *buffer, uint16_t width, uint16_t x, uint16_t y, uint16_t color)
{
    size_t index = ((size_t)y * width + x) * 2U;
    buffer[index] = (uint8_t)(color >> 8);
    buffer[index + 1] = (uint8_t)(color & 0xFF);
}

static void display_status_buffer_fill_rect(uint8_t *buffer,
                                            uint16_t width,
                                            uint16_t x0,
                                            uint16_t y0,
                                            uint16_t x1,
                                            uint16_t y1,
                                            uint16_t color)
{
    uint16_t x;
    uint16_t y;

    for (y = y0; y <= y1; y++)
    {
        for (x = x0; x <= x1; x++)
        {
            display_status_buffer_set_pixel(buffer, width, x, y, color);
        }
    }
}

static void display_status_buffer_draw_hline(uint8_t *buffer, uint16_t width, uint16_t x, uint16_t y, uint16_t line_width, uint16_t color)
{
    uint16_t px;
    for (px = x; px < (uint16_t)(x + line_width); px++)
    {
        display_status_buffer_set_pixel(buffer, width, px, y, color);
    }
}

static void display_status_buffer_flip_rect_horizontal(uint8_t *buffer,
                                                       uint16_t width,
                                                       uint16_t x0,
                                                       uint16_t y0,
                                                       uint16_t x1,
                                                       uint16_t y1)
{
    uint16_t y;

    if (buffer == NULL || x0 >= x1)
    {
        return;
    }

    for (y = y0; y <= y1; y++)
    {
        uint16_t left = x0;
        uint16_t right = x1;

        while (left < right)
        {
            size_t left_index = ((size_t)y * width + left) * 2U;
            size_t right_index = ((size_t)y * width + right) * 2U;
            uint8_t left_hi = buffer[left_index];
            uint8_t left_lo = buffer[left_index + 1U];

            buffer[left_index] = buffer[right_index];
            buffer[left_index + 1U] = buffer[right_index + 1U];
            buffer[right_index] = left_hi;
            buffer[right_index + 1U] = left_lo;
            left++;
            right--;
        }
    }
}
static void display_status_buffer_draw_char(uint8_t *buffer,
                                            uint16_t width,
                                            uint16_t height,
                                            uint16_t x,
                                            uint16_t y,
                                            uint8_t chr,
                                            uint8_t size,
                                            uint16_t color,
                                            uint16_t bg_color)
{
    const uint8_t *font = NULL;
    uint16_t char_width = size / 2U;
    uint16_t char_height = size;
    uint16_t pixel_index = 0;
    uint8_t temp = 0;
    uint8_t sta = 0;
    uint16_t t = 0;
    uint16_t csize = 0;

    if (chr < ' ' || chr > '~')
    {
        chr = ' ';
    }

    if (x + char_width > width || y + char_height > height)
    {
        return;
    }

    chr = (uint8_t)(chr - ' ');

    switch (size)
    {
        case 12:
            font = asc2_1206[chr];
            csize = 12;
            sta = 6;
            break;
        case 16:
            font = asc2_1608[chr];
            csize = 16;
            sta = 8;
            break;
        case 24:
            font = asc2_2412[chr];
            csize = 48;
            break;
        case 32:
            font = asc2_3216[chr];
            csize = 128;
            sta = 8;
            break;
        default:
            return;
    }

    if (size != 24)
    {
        for (t = 0; t < csize; t++)
        {
            uint8_t bit;
            temp = font[t];
            for (bit = 0; bit < sta; bit++)
            {
                uint16_t px = x + (pixel_index % char_width);
                uint16_t py = y + (pixel_index / char_width);
                uint16_t draw_color = (temp & 0x80U) ? color : bg_color;
                display_status_buffer_set_pixel(buffer, width, px, py, draw_color);
                temp <<= 1;
                pixel_index++;
            }
        }
    }
    else
    {
        for (t = 0; t < csize; t++)
        {
            uint8_t bit_count = (t % 2U == 0U) ? 8U : 4U;
            uint8_t bit;
            temp = font[t];
            for (bit = 0; bit < bit_count; bit++)
            {
                uint16_t px = x + (pixel_index % char_width);
                uint16_t py = y + (pixel_index / char_width);
                uint16_t draw_color = (temp & 0x80U) ? color : bg_color;
                display_status_buffer_set_pixel(buffer, width, px, py, draw_color);
                temp <<= 1;
                pixel_index++;
            }
        }
    }
}

static void display_status_buffer_draw_string(uint8_t *buffer,
                                              uint16_t width,
                                              uint16_t height,
                                              uint16_t x,
                                              uint16_t y,
                                              uint16_t area_width,
                                              uint16_t area_height,
                                              uint8_t size,
                                              const char *text,
                                              uint16_t color,
                                              uint16_t bg_color)
{
    uint16_t start_x = x;
    uint16_t cursor_x = x;
    uint16_t cursor_y = y;
    uint16_t char_width = size / 2U;

    if (text == NULL)
    {
        return;
    }

    while (*text >= ' ' && *text <= '~')
    {
        if (cursor_x + char_width > start_x + area_width)
        {
            cursor_x = start_x;
            cursor_y += size;
        }

        if (cursor_y + size > y + area_height)
        {
            break;
        }

        display_status_buffer_draw_char(buffer, width, height, cursor_x, cursor_y, (uint8_t)*text, size, color, bg_color);
        cursor_x += char_width;
        text++;
    }
}

static uint16_t display_status_centered_text_x(const char *text, uint8_t size, uint16_t box_x, uint16_t box_width)
{
    size_t text_len;
    uint16_t text_width;
    uint16_t min_x = (uint16_t)(box_x + DISPLAY_STATUS_OVERLAY_PADDING_X);
    uint16_t usable_width = (uint16_t)(box_width - DISPLAY_STATUS_OVERLAY_PADDING_X * 2U);

    if (text == NULL)
    {
        return min_x;
    }

    text_len = strnlen(text, 48);
    text_width = (uint16_t)(text_len * (size / 2U));
    if (text_width >= usable_width)
    {
        return min_x;
    }

    return (uint16_t)(box_x + ((box_width - text_width) / 2U));
}
static void display_status_flush_screen_buffer_locked(void)
{
    size_t offset = 0;

    lcd_set_window(0, 0, lcd_self.width - 1, lcd_self.height - 1);

    if (!s_raw_frame_active)
    {
        size_t row_bytes = (size_t)lcd_self.width * 2U;
        size_t rows_remaining = (size_t)lcd_self.height;
        size_t max_rows_per_chunk = LCD_BUF_SIZE / row_bytes;

        if (row_bytes == 0U)
        {
            return;
        }
        if (max_rows_per_chunk == 0U)
        {
            max_rows_per_chunk = 1U;
        }

        offset = 0;
        while (rows_remaining > 0U)
        {
            size_t rows_this_chunk = rows_remaining;
            size_t row_index = 0;
            size_t chunk_size;

            if (rows_this_chunk > max_rows_per_chunk)
            {
                rows_this_chunk = max_rows_per_chunk;
            }

            chunk_size = rows_this_chunk * row_bytes;
            while (row_index < rows_this_chunk)
            {
                size_t src_row_offset = offset + (row_index * row_bytes);
                size_t pixel_index = 0;

                while (pixel_index < (size_t)lcd_self.width)
                {
                    size_t dst_index = (row_index * row_bytes) + (pixel_index * 2U);
                    size_t src_index = src_row_offset + ((size_t)lcd_self.width - pixel_index - 1U) * 2U;
                    lcd_buf[dst_index] = s_screen_buffer[src_index];
                    lcd_buf[dst_index + 1U] = s_screen_buffer[src_index + 1U];
                    pixel_index++;
                }
                row_index++;
            }

            lcd_write_data(lcd_buf, (int)chunk_size);
            offset += chunk_size;
            rows_remaining -= rows_this_chunk;
        }
        return;
    }

    while (offset < s_screen_buffer_size)
    {
        size_t chunk = s_screen_buffer_size - offset;
        if (chunk > LCD_BUF_SIZE)
        {
            chunk = LCD_BUF_SIZE;
        }
        memcpy(lcd_buf, s_screen_buffer + offset, chunk);
        lcd_write_data(lcd_buf, (int)chunk);
        offset += chunk;
    }
}
static void display_status_pad_ascii(const char *src, char *dst, size_t dst_len)
{
    size_t copy_len;

    if (dst == NULL || dst_len == 0)
    {
        return;
    }

    memset(dst, ' ', dst_len - 1);
    dst[dst_len - 1] = '\0';

    if (src == NULL)
    {
        return;
    }

    copy_len = strnlen(src, dst_len - 1);
    memcpy(dst, src, copy_len);
}

static bool display_status_body_equals_locked(display_status_layout_t layout,
                                              const char *line1,
                                              const char *line2,
                                              const char *line3,
                                              const char *line4,
                                              const char *line5,
                                              const char *line6)
{
    return s_display_state.layout == layout &&
           strcmp(s_display_state.line1, line1) == 0 &&
           strcmp(s_display_state.line2, line2) == 0 &&
           strcmp(s_display_state.line3, line3) == 0 &&
           strcmp(s_display_state.line4, line4) == 0 &&
           strcmp(s_display_state.line5, line5) == 0 &&
           strcmp(s_display_state.line6, line6) == 0;
}

static void display_status_invalidate_drawn_locked(void)
{
    memset(&s_drawn_state, 0, sizeof(s_drawn_state));
    s_drawn_state.layout = (display_status_layout_t)0xFF;
}

static bool display_status_state_equals_locked(void)
{
    return s_drawn_state.layout == s_display_state.layout &&
           strcmp(s_drawn_state.line1, s_display_state.line1) == 0 &&
           strcmp(s_drawn_state.line2, s_display_state.line2) == 0 &&
           strcmp(s_drawn_state.line3, s_display_state.line3) == 0 &&
           strcmp(s_drawn_state.line4, s_display_state.line4) == 0 &&
           strcmp(s_drawn_state.line5, s_display_state.line5) == 0 &&
           strcmp(s_drawn_state.line6, s_display_state.line6) == 0 &&
           strcmp(s_drawn_state.sysinfo, s_display_state.sysinfo) == 0;
}
static void display_status_render_to_buffer_locked(void)
{
    char ascii1[48] = {0};
    char ascii2[48] = {0};
    char ascii3[48] = {0};
    char ascii4[48] = {0};
    char ascii5[48] = {0};
    char ascii6[48] = {0};
    char padded[64] = {0};

    display_status_buffer_fill(s_screen_buffer, s_screen_buffer_size, WHITE);

    if (APP_CONFIG_LCD_SHOW_SYSINFO)
    {
        char sysinfo_ascii[DISPLAY_STATUS_SYSINFO_LEN] = {0};
        display_status_ascii_fallback(s_display_state.sysinfo, sysinfo_ascii, sizeof(sysinfo_ascii));
        display_status_buffer_fill_rect(s_screen_buffer,
                                        lcd_self.width,
                                        0,
                                        0,
                                        lcd_self.width - 1,
                                        DISPLAY_STATUS_TOPBAR_HEIGHT - 1,
                                        LGRAY);
        display_status_buffer_draw_hline(s_screen_buffer,
                                         lcd_self.width,
                                         0,
                                         DISPLAY_STATUS_TOPBAR_HEIGHT,
                                         lcd_self.width,
                                         GRAY);
        display_status_buffer_draw_string(s_screen_buffer,
                                          lcd_self.width,
                                          lcd_self.height,
                                          4,
                                          4,
                                          DISPLAY_STATUS_LCD_WIDTH - 8,
                                          12,
                                          12,
                                          sysinfo_ascii,
                                          BLACK,
                                          LGRAY);
    }

    display_status_ascii_fallback(s_display_state.line1, ascii1, sizeof(ascii1));
    display_status_ascii_fallback(s_display_state.line2, ascii2, sizeof(ascii2));
    display_status_ascii_fallback(s_display_state.line3, ascii3, sizeof(ascii3));
    display_status_ascii_fallback(s_display_state.line4, ascii4, sizeof(ascii4));
    display_status_ascii_fallback(s_display_state.line5, ascii5, sizeof(ascii5));
    display_status_ascii_fallback(s_display_state.line6, ascii6, sizeof(ascii6));

    switch (s_display_state.layout)
    {
        case DISPLAY_STATUS_LAYOUT_DASHBOARD:
            display_status_pad_ascii(ascii1, padded, sizeof(padded));
            display_status_buffer_draw_string(s_screen_buffer, lcd_self.width, lcd_self.height, DISPLAY_STATUS_DASHBOARD_TITLE_X, DISPLAY_STATUS_DASHBOARD_TITLE_Y, DISPLAY_STATUS_DASHBOARD_TITLE_WIDTH, DISPLAY_STATUS_DASHBOARD_TITLE_FONT, DISPLAY_STATUS_DASHBOARD_TITLE_FONT, padded, RED, WHITE);
            display_status_pad_ascii(ascii2, padded, sizeof(padded));
            display_status_buffer_draw_string(s_screen_buffer, lcd_self.width, lcd_self.height, DISPLAY_STATUS_DASHBOARD_DETAIL_X, DISPLAY_STATUS_DASHBOARD_DETAIL1_Y, DISPLAY_STATUS_DASHBOARD_DETAIL_WIDTH, DISPLAY_STATUS_DASHBOARD_DETAIL_FONT, DISPLAY_STATUS_DASHBOARD_DETAIL_FONT, padded, BLUE, WHITE);
            display_status_pad_ascii(ascii3, padded, sizeof(padded));
            display_status_buffer_draw_string(s_screen_buffer, lcd_self.width, lcd_self.height, DISPLAY_STATUS_DASHBOARD_DETAIL_X, DISPLAY_STATUS_DASHBOARD_DETAIL2_Y, DISPLAY_STATUS_DASHBOARD_DETAIL_WIDTH, DISPLAY_STATUS_DASHBOARD_DETAIL_FONT, DISPLAY_STATUS_DASHBOARD_DETAIL_FONT, padded, BLUE, WHITE);
            display_status_pad_ascii(ascii4, padded, sizeof(padded));
            display_status_buffer_draw_string(s_screen_buffer, lcd_self.width, lcd_self.height, DISPLAY_STATUS_DASHBOARD_DETAIL_X, DISPLAY_STATUS_DASHBOARD_DETAIL3_Y, DISPLAY_STATUS_DASHBOARD_DETAIL_WIDTH, DISPLAY_STATUS_DASHBOARD_DETAIL_FONT, DISPLAY_STATUS_DASHBOARD_DETAIL_FONT, padded, BLUE, WHITE);
            break;

        case DISPLAY_STATUS_LAYOUT_STARTUP:
            display_status_pad_ascii(ascii1, padded, sizeof(padded));
            display_status_buffer_draw_string(s_screen_buffer, lcd_self.width, lcd_self.height, DISPLAY_STATUS_STARTUP_TITLE_X, DISPLAY_STATUS_STARTUP_TITLE_Y, DISPLAY_STATUS_STARTUP_TITLE_WIDTH, DISPLAY_STATUS_STARTUP_TITLE_FONT, DISPLAY_STATUS_STARTUP_TITLE_FONT, padded, RED, WHITE);
            display_status_pad_ascii(ascii2, padded, sizeof(padded));
            display_status_buffer_draw_string(s_screen_buffer, lcd_self.width, lcd_self.height, DISPLAY_STATUS_STARTUP_LINE_X, DISPLAY_STATUS_STARTUP_LINE1_Y, DISPLAY_STATUS_STARTUP_LINE_WIDTH, DISPLAY_STATUS_STARTUP_LINE_FONT, DISPLAY_STATUS_STARTUP_LINE_FONT, padded, BLUE, WHITE);
            display_status_pad_ascii(ascii3, padded, sizeof(padded));
            display_status_buffer_draw_string(s_screen_buffer, lcd_self.width, lcd_self.height, DISPLAY_STATUS_STARTUP_LINE_X, DISPLAY_STATUS_STARTUP_LINE2_Y, DISPLAY_STATUS_STARTUP_LINE_WIDTH, DISPLAY_STATUS_STARTUP_LINE_FONT, DISPLAY_STATUS_STARTUP_LINE_FONT, padded, BLUE, WHITE);
            display_status_pad_ascii(ascii4, padded, sizeof(padded));
            display_status_buffer_draw_string(s_screen_buffer, lcd_self.width, lcd_self.height, DISPLAY_STATUS_STARTUP_LINE_X, DISPLAY_STATUS_STARTUP_LINE3_Y, DISPLAY_STATUS_STARTUP_LINE_WIDTH, DISPLAY_STATUS_STARTUP_LINE_FONT, DISPLAY_STATUS_STARTUP_LINE_FONT, padded, BLUE, WHITE);
            display_status_pad_ascii(ascii5, padded, sizeof(padded));
            display_status_buffer_draw_string(s_screen_buffer, lcd_self.width, lcd_self.height, DISPLAY_STATUS_STARTUP_LINE_X, DISPLAY_STATUS_STARTUP_LINE4_Y, DISPLAY_STATUS_STARTUP_LINE_WIDTH, DISPLAY_STATUS_STARTUP_LINE_FONT, DISPLAY_STATUS_STARTUP_LINE_FONT, padded, BLUE, WHITE);
            display_status_pad_ascii(ascii6, padded, sizeof(padded));
            display_status_buffer_draw_string(s_screen_buffer, lcd_self.width, lcd_self.height, DISPLAY_STATUS_STARTUP_LINE_X, DISPLAY_STATUS_STARTUP_LINE5_Y, DISPLAY_STATUS_STARTUP_LINE_WIDTH, DISPLAY_STATUS_STARTUP_LINE_FONT, DISPLAY_STATUS_STARTUP_LINE_FONT, padded, BLUE, WHITE);
            break;

        case DISPLAY_STATUS_LAYOUT_STANDARD:
        default:
            display_status_pad_ascii(ascii1, padded, sizeof(padded));
            display_status_buffer_draw_string(s_screen_buffer, lcd_self.width, lcd_self.height, DISPLAY_STATUS_STANDARD_LINE1_X, DISPLAY_STATUS_STANDARD_LINE1_Y, DISPLAY_STATUS_STANDARD_LINE1_WIDTH, DISPLAY_STATUS_STANDARD_LINE1_FONT, DISPLAY_STATUS_STANDARD_LINE1_FONT, padded, RED, WHITE);
            display_status_pad_ascii(ascii2, padded, sizeof(padded));
            display_status_buffer_draw_string(s_screen_buffer, lcd_self.width, lcd_self.height, DISPLAY_STATUS_STANDARD_LINE2_X, DISPLAY_STATUS_STANDARD_LINE2_Y, DISPLAY_STATUS_STANDARD_LINE2_WIDTH, DISPLAY_STATUS_STANDARD_LINE2_FONT, DISPLAY_STATUS_STANDARD_LINE2_FONT, padded, BLUE, WHITE);
            break;
    }

    display_status_buffer_draw_string(s_screen_buffer,
                                      lcd_self.width,
                                      lcd_self.height,
                                      DISPLAY_STATUS_FOOTER_X,
                                      DISPLAY_STATUS_FOOTER_Y,
                                      DISPLAY_STATUS_FOOTER_WIDTH,
                                      DISPLAY_STATUS_FOOTER_FONT,
                                      DISPLAY_STATUS_FOOTER_FONT,
                                      DISPLAY_STATUS_FOOTER_TEXT,
                                      BLACK,
                                      WHITE);
}

void display_status_show_overlay(const char *title, const char *detail, uint16_t accent_color)
{
    char ascii_title[48] = {0};
    char ascii_detail[48] = {0};
    const char *detail_text = detail != NULL ? detail : "";
    bool fallback_to_text = false;

    if (s_display_mutex == NULL && display_status_init() != ESP_OK)
    {
        ESP_LOGE(TAG, "display module init failed");
        return;
    }

    if (!s_lcd_ready)
    {
        return;
    }

    if (xSemaphoreTake(s_display_mutex, portMAX_DELAY) != pdTRUE)
    {
        return;
    }

    if (!s_raw_frame_active || !display_status_ensure_screen_buffer_locked())
    {
        fallback_to_text = true;
    }
    else
    {
        uint16_t overlay_x = 0;
        uint16_t overlay_y = 0;
        uint16_t title_y = 0;
        uint16_t detail_y = 0;
        uint16_t title_x;
        uint16_t detail_x;
        uint16_t content_width = (uint16_t)(DISPLAY_STATUS_OVERLAY_W - DISPLAY_STATUS_OVERLAY_PADDING_X * 2U);

        display_status_ascii_fallback(title, ascii_title, sizeof(ascii_title));
        display_status_ascii_fallback(detail_text, ascii_detail, sizeof(ascii_detail));

        if (lcd_self.width > DISPLAY_STATUS_OVERLAY_W)
        {
            overlay_x = (uint16_t)((lcd_self.width - DISPLAY_STATUS_OVERLAY_W) / 2U);
        }

        if (lcd_self.height > (uint16_t)(DISPLAY_STATUS_OVERLAY_H + DISPLAY_STATUS_OVERLAY_BOTTOM_MARGIN))
        {
            overlay_y = (uint16_t)(lcd_self.height - DISPLAY_STATUS_OVERLAY_H - DISPLAY_STATUS_OVERLAY_BOTTOM_MARGIN);
        }

        title_y = (uint16_t)(overlay_y + DISPLAY_STATUS_OVERLAY_TITLE_OFFSET_Y);
        detail_y = (uint16_t)(overlay_y + DISPLAY_STATUS_OVERLAY_DETAIL_OFFSET_Y);
        title_x = display_status_centered_text_x(ascii_title, DISPLAY_STATUS_OVERLAY_TITLE_FONT, overlay_x, DISPLAY_STATUS_OVERLAY_W);
        detail_x = display_status_centered_text_x(ascii_detail, DISPLAY_STATUS_OVERLAY_DETAIL_FONT, overlay_x, DISPLAY_STATUS_OVERLAY_W);

        display_status_buffer_fill_rect(s_screen_buffer,
                                        lcd_self.width,
                                        overlay_x,
                                        overlay_y,
                                        (uint16_t)(overlay_x + DISPLAY_STATUS_OVERLAY_W - 1),
                                        (uint16_t)(overlay_y + DISPLAY_STATUS_OVERLAY_H - 1),
                                        WHITE);
        display_status_buffer_draw_hline(s_screen_buffer,
                                         lcd_self.width,
                                         overlay_x,
                                         overlay_y,
                                         DISPLAY_STATUS_OVERLAY_W,
                                         GRAY);
        display_status_buffer_draw_hline(s_screen_buffer,
                                         lcd_self.width,
                                         overlay_x,
                                         (uint16_t)(overlay_y + DISPLAY_STATUS_OVERLAY_H - 1),
                                         DISPLAY_STATUS_OVERLAY_W,
                                         GRAY);
        display_status_buffer_draw_string(s_screen_buffer,
                                          lcd_self.width,
                                          lcd_self.height,
                                          title_x,
                                          title_y,
                                          content_width,
                                          DISPLAY_STATUS_OVERLAY_TITLE_FONT,
                                          DISPLAY_STATUS_OVERLAY_TITLE_FONT,
                                          ascii_title,
                                          accent_color,
                                          WHITE);
        display_status_buffer_draw_string(s_screen_buffer,
                                          lcd_self.width,
                                          lcd_self.height,
                                          detail_x,
                                          detail_y,
                                          content_width,
                                          DISPLAY_STATUS_OVERLAY_DETAIL_FONT,
                                          DISPLAY_STATUS_OVERLAY_DETAIL_FONT,
                                          ascii_detail,
                                          BLUE,
                                          WHITE);
        display_status_buffer_flip_rect_horizontal(s_screen_buffer,
                                                   lcd_self.width,
                                                   overlay_x,
                                                   overlay_y,
                                                   (uint16_t)(overlay_x + DISPLAY_STATUS_OVERLAY_W - 1),
                                                   (uint16_t)(overlay_y + DISPLAY_STATUS_OVERLAY_H - 1));
        s_raw_frame_active = true;
        display_status_flush_screen_buffer_locked();
        display_status_invalidate_drawn_locked();
    }

    xSemaphoreGive(s_display_mutex);

    if (fallback_to_text)
    {
        display_status_show(title, detail_text);
        return;
    }

    ESP_LOGI(TAG, "%s | %s", title != NULL ? title : "", detail_text);
    printf("\r\n====================\r\n");
    printf("%s\r\n", title != NULL ? title : "");
    if (detail_text[0] != '\0')
    {
        printf("%s\r\n", detail_text);
    }
    printf("====================\r\n");
}
static void display_status_render_direct_locked(void)
{
    char ascii1[48] = {0};
    char ascii2[48] = {0};
    char ascii3[48] = {0};
    char ascii4[48] = {0};
    char ascii5[48] = {0};
    char ascii6[48] = {0};
    char sysinfo_ascii[DISPLAY_STATUS_SYSINFO_LEN] = {0};

    lcd_clear(WHITE);

    if (APP_CONFIG_LCD_SHOW_SYSINFO)
    {
        display_status_ascii_fallback(s_display_state.sysinfo, sysinfo_ascii, sizeof(sysinfo_ascii));
        lcd_fill(0, 0, lcd_self.width - 1, DISPLAY_STATUS_TOPBAR_HEIGHT - 1, LGRAY);
        lcd_draw_hline(0, DISPLAY_STATUS_TOPBAR_HEIGHT, lcd_self.width, GRAY);
        lcd_show_string(4, 4, DISPLAY_STATUS_LCD_WIDTH - 8, 12, 12, sysinfo_ascii, BLACK);
    }

    display_status_ascii_fallback(s_display_state.line1, ascii1, sizeof(ascii1));
    display_status_ascii_fallback(s_display_state.line2, ascii2, sizeof(ascii2));
    display_status_ascii_fallback(s_display_state.line3, ascii3, sizeof(ascii3));
    display_status_ascii_fallback(s_display_state.line4, ascii4, sizeof(ascii4));
    display_status_ascii_fallback(s_display_state.line5, ascii5, sizeof(ascii5));
    display_status_ascii_fallback(s_display_state.line6, ascii6, sizeof(ascii6));

    switch (s_display_state.layout)
    {
        case DISPLAY_STATUS_LAYOUT_DASHBOARD:
            lcd_show_string(DISPLAY_STATUS_DASHBOARD_TITLE_X, DISPLAY_STATUS_DASHBOARD_TITLE_Y, DISPLAY_STATUS_DASHBOARD_TITLE_WIDTH, DISPLAY_STATUS_DASHBOARD_TITLE_FONT, DISPLAY_STATUS_DASHBOARD_TITLE_FONT, ascii1, RED);
            lcd_show_string(DISPLAY_STATUS_DASHBOARD_DETAIL_X, DISPLAY_STATUS_DASHBOARD_DETAIL1_Y, DISPLAY_STATUS_DASHBOARD_DETAIL_WIDTH, DISPLAY_STATUS_DASHBOARD_DETAIL_FONT, DISPLAY_STATUS_DASHBOARD_DETAIL_FONT, ascii2, BLUE);
            lcd_show_string(DISPLAY_STATUS_DASHBOARD_DETAIL_X, DISPLAY_STATUS_DASHBOARD_DETAIL2_Y, DISPLAY_STATUS_DASHBOARD_DETAIL_WIDTH, DISPLAY_STATUS_DASHBOARD_DETAIL_FONT, DISPLAY_STATUS_DASHBOARD_DETAIL_FONT, ascii3, BLUE);
            lcd_show_string(DISPLAY_STATUS_DASHBOARD_DETAIL_X, DISPLAY_STATUS_DASHBOARD_DETAIL3_Y, DISPLAY_STATUS_DASHBOARD_DETAIL_WIDTH, DISPLAY_STATUS_DASHBOARD_DETAIL_FONT, DISPLAY_STATUS_DASHBOARD_DETAIL_FONT, ascii4, BLUE);
            break;

        case DISPLAY_STATUS_LAYOUT_STARTUP:
            lcd_show_string(DISPLAY_STATUS_STARTUP_TITLE_X, DISPLAY_STATUS_STARTUP_TITLE_Y, DISPLAY_STATUS_STARTUP_TITLE_WIDTH, DISPLAY_STATUS_STARTUP_TITLE_FONT, DISPLAY_STATUS_STARTUP_TITLE_FONT, ascii1, RED);
            lcd_show_string(DISPLAY_STATUS_STARTUP_LINE_X, DISPLAY_STATUS_STARTUP_LINE1_Y, DISPLAY_STATUS_STARTUP_LINE_WIDTH, DISPLAY_STATUS_STARTUP_LINE_FONT, DISPLAY_STATUS_STARTUP_LINE_FONT, ascii2, BLUE);
            lcd_show_string(DISPLAY_STATUS_STARTUP_LINE_X, DISPLAY_STATUS_STARTUP_LINE2_Y, DISPLAY_STATUS_STARTUP_LINE_WIDTH, DISPLAY_STATUS_STARTUP_LINE_FONT, DISPLAY_STATUS_STARTUP_LINE_FONT, ascii3, BLUE);
            lcd_show_string(DISPLAY_STATUS_STARTUP_LINE_X, DISPLAY_STATUS_STARTUP_LINE3_Y, DISPLAY_STATUS_STARTUP_LINE_WIDTH, DISPLAY_STATUS_STARTUP_LINE_FONT, DISPLAY_STATUS_STARTUP_LINE_FONT, ascii4, BLUE);
            lcd_show_string(DISPLAY_STATUS_STARTUP_LINE_X, DISPLAY_STATUS_STARTUP_LINE4_Y, DISPLAY_STATUS_STARTUP_LINE_WIDTH, DISPLAY_STATUS_STARTUP_LINE_FONT, DISPLAY_STATUS_STARTUP_LINE_FONT, ascii5, BLUE);
            lcd_show_string(DISPLAY_STATUS_STARTUP_LINE_X, DISPLAY_STATUS_STARTUP_LINE5_Y, DISPLAY_STATUS_STARTUP_LINE_WIDTH, DISPLAY_STATUS_STARTUP_LINE_FONT, DISPLAY_STATUS_STARTUP_LINE_FONT, ascii6, BLUE);
            break;

        case DISPLAY_STATUS_LAYOUT_STANDARD:
        default:
            lcd_show_string(DISPLAY_STATUS_STANDARD_LINE1_X, DISPLAY_STATUS_STANDARD_LINE1_Y, DISPLAY_STATUS_STANDARD_LINE1_WIDTH, DISPLAY_STATUS_STANDARD_LINE1_FONT, DISPLAY_STATUS_STANDARD_LINE1_FONT, ascii1, RED);
            lcd_show_string(DISPLAY_STATUS_STANDARD_LINE2_X, DISPLAY_STATUS_STANDARD_LINE2_Y, DISPLAY_STATUS_STANDARD_LINE2_WIDTH, DISPLAY_STATUS_STANDARD_LINE2_FONT, DISPLAY_STATUS_STANDARD_LINE2_FONT, ascii2, BLUE);
            break;
    }

    lcd_show_string(DISPLAY_STATUS_FOOTER_X, DISPLAY_STATUS_FOOTER_Y, DISPLAY_STATUS_FOOTER_WIDTH, DISPLAY_STATUS_FOOTER_FONT, DISPLAY_STATUS_FOOTER_FONT, DISPLAY_STATUS_FOOTER_TEXT, BLACK);
}

static void display_status_render_locked(void)
{
    if (!s_lcd_ready || s_raw_frame_active || s_text_updates_suspended || display_status_state_equals_locked())
    {
        return;
    }

    if (!s_force_direct_render && display_status_ensure_screen_buffer_locked())
    {
        display_status_render_to_buffer_locked();
        display_status_flush_screen_buffer_locked();
    }
    else
    {
        display_status_render_direct_locked();
    }

    s_drawn_state = s_display_state;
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
             cpu_usage,
             used_ram_kb,
             total_ram_kb,
             used_psram_mb_x10 / 10U,
             used_psram_mb_x10 % 10U,
             total_psram_mb_x10 / 10U,
             total_psram_mb_x10 % 10U);
}

static void display_status_monitor_task(void *arg)
{
    (void)arg;

    while (1)
    {
        if (xSemaphoreTake(s_display_mutex, portMAX_DELAY) == pdTRUE)
        {
            display_status_update_sysinfo_locked();
            display_status_render_locked();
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
        lcd_on();
        xl9555_pin_write(LCD_BL_IO, 1);
        s_screen_enabled = true;

        s_lcd_ready = true;
        ESP_LOGI(TAG, "LCD display init complete");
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
                ESP_LOGW(TAG, "display sysinfo task create failed");
            }
        }
    }

    return ESP_OK;
}

static void display_status_apply_locked(display_status_layout_t layout,
                                        const char *line1,
                                        const char *line2,
                                        const char *line3,
                                        const char *line4,
                                        const char *line5,
                                        const char *line6,
                                        bool print_all)
{
    if (s_raw_frame_active)
    {
        s_raw_frame_active = false;
        display_status_invalidate_drawn_locked();
    }

    bool body_changed = !display_status_body_equals_locked(layout,
                                                           line1 != NULL ? line1 : "",
                                                           line2 != NULL ? line2 : "",
                                                           line3 != NULL ? line3 : "",
                                                           line4 != NULL ? line4 : "",
                                                           line5 != NULL ? line5 : "",
                                                           line6 != NULL ? line6 : "");

    s_display_state.layout = layout;
    strlcpy(s_display_state.line1, line1 != NULL ? line1 : "", sizeof(s_display_state.line1));
    strlcpy(s_display_state.line2, line2 != NULL ? line2 : "", sizeof(s_display_state.line2));
    strlcpy(s_display_state.line3, line3 != NULL ? line3 : "", sizeof(s_display_state.line3));
    strlcpy(s_display_state.line4, line4 != NULL ? line4 : "", sizeof(s_display_state.line4));
    strlcpy(s_display_state.line5, line5 != NULL ? line5 : "", sizeof(s_display_state.line5));
    strlcpy(s_display_state.line6, line6 != NULL ? line6 : "", sizeof(s_display_state.line6));

    if (body_changed)
    {
        if (print_all)
        {
            ESP_LOGI(TAG, "%s | %s | %s | %s | %s | %s", s_display_state.line1, s_display_state.line2, s_display_state.line3, s_display_state.line4, s_display_state.line5, s_display_state.line6);
            printf("\r\n====================\r\n%s\r\n%s\r\n%s\r\n%s\r\n%s\r\n%s\r\n====================\r\n",
                   s_display_state.line1,
                   s_display_state.line2,
                   s_display_state.line3,
                   s_display_state.line4,
                   s_display_state.line5,
                   s_display_state.line6);
        }
        else
        {
            ESP_LOGI(TAG, "%s | %s", s_display_state.line1, s_display_state.line2);
            printf("\r\n====================\r\n%s\r\n%s\r\n====================\r\n", s_display_state.line1, s_display_state.line2);
        }
    }

    if (APP_CONFIG_LCD_SHOW_SYSINFO)
    {
        display_status_update_sysinfo_locked();
    }
    display_status_render_locked();
}

void display_status_show(const char *line1, const char *line2)
{
    if (s_display_mutex == NULL && display_status_init() != ESP_OK)
    {
        ESP_LOGE(TAG, "display module init failed");
        return;
    }

    if (xSemaphoreTake(s_display_mutex, portMAX_DELAY) == pdTRUE)
    {
        display_status_apply_locked(DISPLAY_STATUS_LAYOUT_STANDARD, line1, line2, "", "", "", "", false);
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

void display_status_show_dashboard(const char *title, const char *detail1, const char *detail2, const char *detail3)
{
    if (s_display_mutex == NULL && display_status_init() != ESP_OK)
    {
        ESP_LOGE(TAG, "display module init failed");
        return;
    }

    if (xSemaphoreTake(s_display_mutex, portMAX_DELAY) == pdTRUE)
    {
        display_status_apply_locked(DISPLAY_STATUS_LAYOUT_DASHBOARD, title, detail1, detail2, detail3, "", "", true);
        xSemaphoreGive(s_display_mutex);
    }
}

void display_status_show_startup(const char *title,
                                 const char *line1,
                                 const char *line2,
                                 const char *line3,
                                 const char *line4,
                                 const char *line5)
{
    if (s_display_mutex == NULL && display_status_init() != ESP_OK)
    {
        ESP_LOGE(TAG, "display module init failed");
        return;
    }

    if (xSemaphoreTake(s_display_mutex, portMAX_DELAY) == pdTRUE)
    {
        display_status_apply_locked(DISPLAY_STATUS_LAYOUT_STARTUP, title, line1, line2, line3, line4, line5, true);
        xSemaphoreGive(s_display_mutex);
    }
}

bool display_status_is_showing(const char *line1, const char *line2)
{
    bool is_showing = false;

    if (s_display_mutex == NULL)
    {
        return false;
    }

    if (xSemaphoreTake(s_display_mutex, portMAX_DELAY) == pdTRUE)
    {
        is_showing = (s_display_state.layout == DISPLAY_STATUS_LAYOUT_STANDARD) &&
                     (strcmp(s_display_state.line1, line1 != NULL ? line1 : "") == 0) &&
                     (strcmp(s_display_state.line2, line2 != NULL ? line2 : "") == 0);
        xSemaphoreGive(s_display_mutex);
    }

    return is_showing;
}

void display_status_show_rgb565_frame(const uint8_t *frame, size_t len)
{
    size_t required_size;

    if (frame == NULL)
    {
        return;
    }

    if (s_display_mutex == NULL && display_status_init() != ESP_OK)
    {
        ESP_LOGE(TAG, "display module init failed");
        return;
    }

    if (!s_lcd_ready)
    {
        return;
    }

    if (xSemaphoreTake(s_display_mutex, portMAX_DELAY) != pdTRUE)
    {
        return;
    }

    required_size = (size_t)lcd_self.width * (size_t)lcd_self.height * 2U;
    if (len < required_size)
    {
        xSemaphoreGive(s_display_mutex);
        return;
    }

    if (!display_status_ensure_screen_buffer_locked())
    {
        xSemaphoreGive(s_display_mutex);
        return;
    }

    memcpy(s_screen_buffer, frame, required_size);
    s_raw_frame_active = true;
    display_status_flush_screen_buffer_locked();
    display_status_invalidate_drawn_locked();
    xSemaphoreGive(s_display_mutex);
}

void display_status_set_text_updates_suspended(bool suspended)
{
    if (s_display_mutex == NULL && display_status_init() != ESP_OK)
    {
        return;
    }

    if (s_display_mutex == NULL)
    {
        return;
    }

    if (xSemaphoreTake(s_display_mutex, portMAX_DELAY) == pdTRUE)
    {
        s_text_updates_suspended = suspended;
        if (!suspended)
        {
            display_status_invalidate_drawn_locked();
            display_status_update_sysinfo_locked();
            display_status_render_locked();
        }
        xSemaphoreGive(s_display_mutex);
    }
}

void display_status_set_force_direct_render(bool enabled)
{
    if (s_display_mutex == NULL && display_status_init() != ESP_OK)
    {
        return;
    }

    if (s_display_mutex == NULL)
    {
        return;
    }

    if (xSemaphoreTake(s_display_mutex, portMAX_DELAY) == pdTRUE)
    {
        s_force_direct_render = enabled;
        if (enabled)
        {
            display_status_invalidate_drawn_locked();
        }
        xSemaphoreGive(s_display_mutex);
    }
}














bool display_status_is_screen_enabled(void)
{
    return s_screen_enabled;
}

void display_status_set_screen_enabled(bool enabled)
{
    if (s_display_mutex == NULL && display_status_init() != ESP_OK)
    {
        return;
    }

    if (xSemaphoreTake(s_display_mutex, portMAX_DELAY) != pdTRUE)
    {
        return;
    }

    if (s_screen_enabled != enabled)
    {
        if (enabled)
        {
            lcd_on();
            xl9555_pin_write(LCD_BL_IO, 1);
            s_screen_enabled = true;
            display_status_invalidate_drawn_locked();
            if (!s_raw_frame_active && !s_text_updates_suspended)
            {
                display_status_render_locked();
            }
        }
        else
        {
            xl9555_pin_write(LCD_BL_IO, 0);
            lcd_off();
            s_screen_enabled = false;
        }
        ESP_LOGI(TAG, "screen %s", enabled ? "on" : "off");
    }

    xSemaphoreGive(s_display_mutex);
}


