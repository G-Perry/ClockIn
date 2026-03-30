idf_component_register(
    SRCS "clockin_flow.c"
    INCLUDE_DIRS "."
    REQUIRES
        audio_prompt
        attendance_image_client
        camera_capture
        startup_status
        ui_pages)
