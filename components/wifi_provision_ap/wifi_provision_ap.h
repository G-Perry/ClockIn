#ifndef WIFI_PROVISION_AP_H
#define WIFI_PROVISION_AP_H

#include <stddef.h>
#include "esp_err.h"

typedef esp_err_t (*wifi_provision_submit_cb_t)(const char *ssid, const char *password, void *user_ctx);

typedef struct
{
    const char *ap_ssid;
    const char *ap_password;
    wifi_provision_submit_cb_t submit_cb;
    void *user_ctx;
} wifi_provision_ap_config_t;

esp_err_t wifi_provision_ap_generate_ssid(char *ssid, size_t ssid_len);
esp_err_t wifi_provision_ap_start(const wifi_provision_ap_config_t *config);
void wifi_provision_ap_stop(void);

#endif /* WIFI_PROVISION_AP_H */
