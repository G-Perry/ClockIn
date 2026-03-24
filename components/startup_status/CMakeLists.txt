idf_component_register(
    SRCS "startup_status.c"
    INCLUDE_DIRS "."
    REQUIRES
        display_status
        ui_pages)