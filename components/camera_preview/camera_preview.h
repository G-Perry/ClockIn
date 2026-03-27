#ifndef CAMERA_PREVIEW_H
#define CAMERA_PREVIEW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_camera.h"
#include "esp_err.h"

typedef struct
{
    uint16_t width;
    uint16_t height;
    pixformat_t format;
    size_t len;
    uint32_t sequence;
} camera_preview_frame_info_t;

esp_err_t camera_preview_init(void);
esp_err_t camera_preview_start(void);
void camera_preview_stop(void);
esp_err_t camera_preview_stop_and_wait(uint32_t timeout_ms);
bool camera_preview_is_active(void);
esp_err_t camera_preview_copy_latest_rgb888(uint8_t *buffer, size_t capacity, camera_preview_frame_info_t *info);
void camera_preview_set_face_box(int x0, int y0, int x1, int y1);
void camera_preview_clear_face_box(void);

#endif /* CAMERA_PREVIEW_H */
