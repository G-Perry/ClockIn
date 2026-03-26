#ifndef DEVICE_SYNC_H
#define DEVICE_SYNC_H

#include "esp_err.h"

esp_err_t device_sync_init(void);
esp_err_t device_sync_notify_network_ready(const char *ip);

#endif /* DEVICE_SYNC_H */
