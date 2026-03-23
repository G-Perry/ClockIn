idf_component_register(
    SRCS "ui_pages.c"
    INCLUDE_DIRS "."
    REQUIRES
        app_config
        attendance_image_client
        display_status
        wifi_manager)
