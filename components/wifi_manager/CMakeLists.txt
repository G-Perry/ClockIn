idf_component_register(
    SRCS "wifi_manager.c"
    INCLUDE_DIRS "."
    REQUIRES display_status driver esp_event esp_netif esp_timer esp_wifi freertos wifi_provision_ap wifi_storage)
