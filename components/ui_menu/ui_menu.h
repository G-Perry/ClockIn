#ifndef UI_MENU_H
#define UI_MENU_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "key_manager.h"

esp_err_t ui_menu_init(void);
void ui_menu_handle_key_event(key_manager_key_id_t key, key_manager_event_t event);
bool ui_menu_is_standby_active(void);
bool ui_menu_is_preview_active(void);
void ui_menu_suspend_preview_restart(uint32_t holdoff_ms);

#endif /* UI_MENU_H */
