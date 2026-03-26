idf_component_register(
    SRCS "device_sync.c"
    INCLUDE_DIRS "."
    REQUIRES
        app_config
        esp_http_client
        esp_hw_support
        freertos
        json)
