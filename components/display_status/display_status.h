#ifndef DISPLAY_STATUS_H
#define DISPLAY_STATUS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

esp_err_t display_status_init(void);
void display_status_show(const char *line1, const char *line2);
void display_status_showf(const char *line1, const char *format, ...);
void display_status_show_dashboard(const char *title, const char *detail1, const char *detail2, const char *detail3);
void display_status_show_startup(const char *title,
                                 const char *line1,
                                 const char *line2,
                                 const char *line3,
                                 const char *line4,
                                 const char *line5);
bool display_status_is_showing(const char *line1, const char *line2);
void display_status_show_rgb565_frame(const uint8_t *frame, size_t len);
void display_status_show_overlay(const char *title, const char *detail, uint16_t accent_color);
void display_status_set_text_updates_suspended(bool suspended);
void display_status_set_force_direct_render(bool enabled);
void display_status_set_screen_enabled(bool enabled);
bool display_status_is_screen_enabled(void);

#endif /* DISPLAY_STATUS_H */

