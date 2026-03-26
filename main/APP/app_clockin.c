#include "app_clockin.h"

#include "clockin_flow.h"
#include "device_sync.h"
#include "display_status.h"
#include "esp_err.h"
#include "key_manager.h"
#include "startup_status.h"
#include "time_sync.h"
#include "trigger_manager.h"
#include "ui_menu.h"
#include "wifi_manager.h"

static void clockin_key_event_handler(key_manager_key_id_t key, key_manager_event_t event, void *user_ctx)
{
    (void)user_ctx;
    ui_menu_handle_key_event(key, event);
}

void clockin_app_start(void)
{
    ESP_ERROR_CHECK(display_status_init());
    ESP_ERROR_CHECK(startup_status_init());

    ESP_ERROR_CHECK(key_manager_init());
    key_manager_set_event_callback(clockin_key_event_handler, NULL);

    ESP_ERROR_CHECK(wifi_manager_init());
    ESP_ERROR_CHECK(time_sync_init());
    ESP_ERROR_CHECK(device_sync_init());
    ESP_ERROR_CHECK(clockin_flow_init());
    ESP_ERROR_CHECK(trigger_manager_init());
    ESP_ERROR_CHECK(ui_menu_init());
    ESP_ERROR_CHECK(wifi_manager_start());
}