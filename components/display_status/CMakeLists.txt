idf_component_register(
    SRCS "display_status.c"
    INCLUDE_DIRS "."
    REQUIRES BSP app_config esp_system freertos heap log)
