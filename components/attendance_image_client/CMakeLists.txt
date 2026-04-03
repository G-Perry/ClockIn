idf_component_register(
    SRCS "attendance_image_client.c"
    INCLUDE_DIRS "."
    REQUIRES
        app_config
        camera_capture
        device_sync
        display_status
        esp_http_client
        json
        mbedtls
        time_sync)