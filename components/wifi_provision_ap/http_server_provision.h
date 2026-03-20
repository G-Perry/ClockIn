#ifndef HTTP_SERVER_PROVISION_H
#define HTTP_SERVER_PROVISION_H

#include "esp_err.h"

typedef esp_err_t (*http_server_provision_submit_cb_t)(const char *ssid, const char *password, void *user_ctx);

typedef struct
{
    const char *ap_ssid;
    const char *ap_password;
    http_server_provision_submit_cb_t submit_cb;
    void *user_ctx;
} http_server_provision_config_t;

esp_err_t http_server_provision_start(const http_server_provision_config_t *config);
void http_server_provision_stop(void);

#endif /* HTTP_SERVER_PROVISION_H */
