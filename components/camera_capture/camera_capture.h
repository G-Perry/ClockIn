#ifndef CAMERA_CAPTURE_H
#define CAMERA_CAPTURE_H

#include <stddef.h>
#include <stdint.h>
#include "esp_camera.h"
#include "esp_err.h"

typedef struct {
    uint8_t *buf;
    size_t len;
    uint16_t width;
    uint16_t height;
    pixformat_t format;
    void *fb_handle;
} camera_frame_t;

esp_err_t camera_capture_init(void);
esp_err_t camera_capture_deinit(void);
esp_err_t camera_capture_init_preview_mode(void);
esp_err_t camera_capture_init_upload_mode(void);
esp_err_t camera_capture_apply_preview_profile(void);
esp_err_t camera_capture_apply_upload_profile(void);
esp_err_t camera_capture_discard_frames(size_t count, uint32_t delay_ms);
esp_err_t camera_capture_take(camera_frame_t *frame);
void camera_capture_release(camera_frame_t *frame);

#endif /* CAMERA_CAPTURE_H */
