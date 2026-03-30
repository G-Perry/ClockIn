idf_component_register(
    SRCS "audio_prompt.c"
    INCLUDE_DIRS "."
    REQUIRES BSP driver
    EMBED_FILES
        "assets/clockin_success.wav"
        "assets/clockin_failed.wav")
