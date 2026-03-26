idf_component_register(
    SRCS "wifi_manager.c"
    INCLUDE_DIRS "."
    REQUIRES
        device_sync
        display_status
        driver
        esp_event
        esp_netif
        esp_timer
        esp_wifi
        freertos
        startup_status
        wifi_provision_ap
        wifi_storage)