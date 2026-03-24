idf_component_register(
    SRCS "ui_menu.c"
    INCLUDE_DIRS "."
    REQUIRES
        camera_preview
        clockin_flow
        key_manager
        startup_status
        trigger_manager
        ui_pages
        wifi_manager)