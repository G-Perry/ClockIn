idf_component_register(
    SRCS "ui_menu.c"
    INCLUDE_DIRS "."
    REQUIRES
        clockin_flow
        key_manager
        ui_pages
        wifi_manager)
