#ifndef WIFI_STORAGE_H
#define WIFI_STORAGE_H

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

esp_err_t wifi_storage_init(void);
esp_err_t wifi_storage_load(char *ssid, size_t ssid_len, char *password, size_t pwd_len, bool *configured);
esp_err_t wifi_storage_save(const char *ssid, const char *password);
esp_err_t wifi_storage_clear(void);

#endif /* WIFI_STORAGE_H */
