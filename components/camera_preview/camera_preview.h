#ifndef CAMERA_PREVIEW_H
#define CAMERA_PREVIEW_H

#include <stdbool.h>
#include "esp_err.h"

esp_err_t camera_preview_init(void);
esp_err_t camera_preview_start(void);
void camera_preview_stop(void);
bool camera_preview_is_active(void);

#endif /* CAMERA_PREVIEW_H */