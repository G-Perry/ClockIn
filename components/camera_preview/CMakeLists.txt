idf_component_register(
    SRCS "camera_preview.c"
    INCLUDE_DIRS "."
    REQUIRES
        app_config
        camera_capture
        display_status
        esp32-camera
        face_detect_trigger)