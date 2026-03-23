idf_component_register(
    SRCS "time_sync.c"
    INCLUDE_DIRS "."
    REQUIRES
        app_config
        display_status
        esp_event
        esp_netif)
