#ifndef UI_MENU_H
#define UI_MENU_H

#include "esp_err.h"
#include "key_manager.h"

esp_err_t ui_menu_init(void);
void ui_menu_handle_key_event(key_manager_key_id_t key, key_manager_event_t event);

#endif /* UI_MENU_H */
