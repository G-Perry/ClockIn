#ifndef ATTENDANCE_IMAGE_CLIENT_H
#define ATTENDANCE_IMAGE_CLIENT_H

#include "esp_err.h"

esp_err_t attendance_image_client_init(void);
esp_err_t attendance_image_client_request(void);

#endif /* ATTENDANCE_IMAGE_CLIENT_H */
