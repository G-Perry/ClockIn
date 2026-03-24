#ifndef TRIGGER_MANAGER_H
#define TRIGGER_MANAGER_H

#include "esp_err.h"

typedef enum
{
    TRIGGER_MODE_MANUAL = 0,
    TRIGGER_MODE_AUTO,
    TRIGGER_MODE_FACE_DETECT,
} trigger_mode_t;

esp_err_t trigger_manager_init(void);
void trigger_manager_set_mode(trigger_mode_t mode);
trigger_mode_t trigger_manager_get_mode(void);
void trigger_manager_notify_key_trigger(void);

#endif /* TRIGGER_MANAGER_H */
