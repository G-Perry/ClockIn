idf_component_register(
    SRCS "attendance_client.c"
    INCLUDE_DIRS "."
    REQUIRES
        app_config
        display_status
        esp_http_client
        json
        time_sync)
