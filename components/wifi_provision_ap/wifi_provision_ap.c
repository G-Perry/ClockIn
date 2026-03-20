#include "wifi_provision_ap.h"

#include <stdio.h>
#include <string.h>
#include "esp_mac.h"
#include "http_server_provision.h"

static wifi_provision_ap_config_t s_provision_config = {0};
static char s_ap_ssid[33] = {0};
static char s_ap_password[65] = {0};

esp_err_t wifi_provision_ap_generate_ssid(char *ssid, size_t ssid_len)
{
    uint8_t mac[6] = {0};
    esp_err_t ret;

    if (ssid == NULL || ssid_len < 20)
    {
        return ESP_ERR_INVALID_ARG;
    }

    ret = esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    if (ret != ESP_OK)
    {
        return ret;
    }

    snprintf(ssid, ssid_len, "ClockIn-Setup-%02X%02X", mac[4], mac[5]);
    return ESP_OK;
}

esp_err_t wifi_provision_ap_start(const wifi_provision_ap_config_t *config)
{
    http_server_provision_config_t server_config;

    if (config == NULL || config->ap_ssid == NULL || config->ap_password == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    strlcpy(s_ap_ssid, config->ap_ssid, sizeof(s_ap_ssid));
    strlcpy(s_ap_password, config->ap_password, sizeof(s_ap_password));
    s_provision_config = *config;
    s_provision_config.ap_ssid = s_ap_ssid;
    s_provision_config.ap_password = s_ap_password;

    server_config.ap_ssid = s_provision_config.ap_ssid;
    server_config.ap_password = s_provision_config.ap_password;
    server_config.submit_cb = s_provision_config.submit_cb;
    server_config.user_ctx = s_provision_config.user_ctx;

    return http_server_provision_start(&server_config);
}

void wifi_provision_ap_stop(void)
{
    http_server_provision_stop();
}
