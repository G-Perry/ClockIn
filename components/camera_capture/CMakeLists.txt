idf_component_register(
    SRCS "camera_capture.c"
    INCLUDE_DIRS "."
    REQUIRES
        BSP
        display_status
        esp_psram
        esp32-camera)
