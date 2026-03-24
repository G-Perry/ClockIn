#ifndef STARTUP_STATUS_H
#define STARTUP_STATUS_H

#include <stdbool.h>
#include "esp_err.h"

typedef enum
{
    STARTUP_STATUS_ITEM_WIFI = 0,
    STARTUP_STATUS_ITEM_CAMERA,
    STARTUP_STATUS_ITEM_TIME,
    STARTUP_STATUS_ITEM_FLOW,
    STARTUP_STATUS_ITEM_TRIGGER,
    STARTUP_STATUS_ITEM_COUNT,
} startup_status_item_t;

esp_err_t startup_status_init(void);
bool startup_status_is_active(void);
void startup_status_set_title(const char *title);
void startup_status_set_line(startup_status_item_t item, const char *text);
void startup_status_set_ready(startup_status_item_t item, bool ready);
void startup_status_try_finish(void);

#endif /* STARTUP_STATUS_H */