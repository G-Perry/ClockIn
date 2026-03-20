#ifndef DISPLAY_STATUS_H
#define DISPLAY_STATUS_H

#include "esp_err.h"

esp_err_t display_status_init(void);
void display_status_show(const char *line1, const char *line2);
void display_status_showf(const char *line1, const char *format, ...);

#endif /* DISPLAY_STATUS_H */
