#ifndef UI_PAGES_H
#define UI_PAGES_H

#include <stdint.h>
#include "esp_err.h"
#include "attendance_image_client.h"

typedef enum
{
    UI_PAGES_VIEW_STANDBY = 0,
    UI_PAGES_VIEW_WIFI_INFO,
    UI_PAGES_VIEW_DEVICE_INFO,
    UI_PAGES_VIEW_LAST_RESULT,
    UI_PAGES_VIEW_DEBUG,
} ui_pages_view_t;

esp_err_t ui_pages_init(void);
uint8_t ui_pages_get_phase_count(ui_pages_view_t view);
void ui_pages_show_view(ui_pages_view_t view, uint8_t phase);
void ui_pages_show_menu(uint8_t index, uint8_t total, const char *item);
void ui_pages_show_reset_confirm(void);
void ui_pages_show_capturing(void);
void ui_pages_show_uploading(void);
void ui_pages_show_result(const attendance_image_client_info_t *info);
void ui_pages_show_cooldown(void);

#endif /* UI_PAGES_H */
