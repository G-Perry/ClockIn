idf_component_register(
    SRCS "camera_capture.c"
    INCLUDE_DIRS "."
    REQUIRES
        BSP
        esp_psram
        esp32-camera
        startup_status)