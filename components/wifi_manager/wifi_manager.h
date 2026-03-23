#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

#include <stdbool.h>
#include "esp_err.h"

#define WIFI_MANAGER_SSID_MAX_LEN      32
#define WIFI_MANAGER_PASSWORD_MAX_LEN  64
#define WIFI_MANAGER_IP_MAX_LEN        15

typedef struct
{
    bool connected;
    bool provisioning;
    char ssid[WIFI_MANAGER_SSID_MAX_LEN + 1];
    char ip[WIFI_MANAGER_IP_MAX_LEN + 1];
    char ap_ssid[WIFI_MANAGER_SSID_MAX_LEN + 1];
} wifi_manager_status_t;

esp_err_t wifi_manager_init(void);
esp_err_t wifi_manager_start(void);
esp_err_t wifi_manager_start_sta(const char *ssid, const char *password);
esp_err_t wifi_manager_start_ap_provision(void);
esp_err_t wifi_manager_get_status(wifi_manager_status_t *status);
esp_err_t wifi_manager_reset_config(void);

#endif /* WIFI_MANAGER_H */
