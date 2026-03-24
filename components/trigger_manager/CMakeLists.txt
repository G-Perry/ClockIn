idf_component_register(
    SRCS "trigger_manager.c"
    INCLUDE_DIRS "."
    REQUIRES
        clockin_flow
        face_detect_trigger
        nvs_flash
        startup_status
        ui_menu)
