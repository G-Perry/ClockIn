#ifndef KEY_MANAGER_H
#define KEY_MANAGER_H

#include "esp_err.h"

typedef enum
{
    KEY_MANAGER_KEY0 = 0,
    KEY_MANAGER_KEY1,
    KEY_MANAGER_KEY2,
    KEY_MANAGER_KEY3,
    KEY_MANAGER_KEY_MAX,
} key_manager_key_id_t;

typedef enum
{
    KEY_MANAGER_EVENT_CLICK = 0,
    KEY_MANAGER_EVENT_LONG_PRESS,
} key_manager_event_t;

typedef void (*key_manager_event_cb_t)(key_manager_key_id_t key, key_manager_event_t event, void *user_ctx);

esp_err_t key_manager_init(void);
void key_manager_set_event_callback(key_manager_event_cb_t callback, void *user_ctx);

#endif /* KEY_MANAGER_H */
