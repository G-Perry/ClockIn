#ifndef ATTENDANCE_CLIENT_H
#define ATTENDANCE_CLIENT_H

#include "esp_err.h"

esp_err_t attendance_client_init(void);
esp_err_t attendance_client_request(void);

#endif /* ATTENDANCE_CLIENT_H */
