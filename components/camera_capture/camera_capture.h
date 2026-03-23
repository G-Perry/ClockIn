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
esp_err_t camera_capture_take(camera_frame_t *frame);
void camera_capture_release(camera_frame_t *frame);

#endif /* CAMERA_CAPTURE_H */
