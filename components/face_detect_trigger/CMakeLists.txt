idf_component_register(
    SRCS "face_detect_trigger.c"
    INCLUDE_DIRS "."
    REQUIRES
        app_config
        camera_capture
        clockin_flow
        display_status
        esp32-camera
        startup_status
        ui_menu
        ui_pages
        human_face_detect)

set_source_files_properties(face_detect_trigger.c PROPERTIES LANGUAGE CXX)
