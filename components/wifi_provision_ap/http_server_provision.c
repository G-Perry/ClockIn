#include "http_server_provision.h"

#include <stdbool.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_err.h"
#include "esp_http_server.h"

#define PROVISION_BODY_MAX_LEN 256
#define PROVISION_SSID_MAX_LEN 32
#define PROVISION_PASSWORD_MAX_LEN 64
#define PROVISION_SERVER_STACK_SIZE 5120

static httpd_handle_t s_server = NULL;
static http_server_provision_config_t s_server_config = {0};
static char s_ap_ssid[33] = {0};
static char s_ap_password[65] = {0};

static const char *PROVISION_PAGE_HEAD =
    "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>ClockIn 配网</title>"
    "<style>body{font-family:Arial,sans-serif;background:#f4f7fb;padding:24px;}"
    ".card{max-width:420px;margin:0 auto;background:#fff;border-radius:16px;padding:24px;box-shadow:0 10px 30px rgba(0,0,0,.08);}"
    "h1{margin:0 0 12px;font-size:24px;}p{color:#4b5563;line-height:1.6;}label{display:block;margin-top:12px;font-weight:600;}"
    "input{width:100%;padding:12px;margin-top:6px;border:1px solid #d0d7e2;border-radius:10px;box-sizing:border-box;}"
    "button{width:100%;margin-top:18px;padding:12px;background:#1677ff;color:#fff;border:none;border-radius:10px;font-size:16px;}"
    "small{display:block;margin-top:12px;color:#6b7280;}</style></head><body><div class=\"card\">"
    "<h1>ClockIn Wi-Fi 配网</h1><p>当前热点：<strong>";

static const char *PROVISION_PAGE_MIDDLE =
    "</strong><br>热点密码：<strong>";

static const char *PROVISION_PAGE_TAIL =
    "</strong></p><form method=\"POST\" action=\"/configure\">"
    "<label>Wi-Fi SSID</label><input name=\"ssid\" maxlength=\"32\" placeholder=\"请输入路由器名称\" required>"
    "<label>Wi-Fi Password</label><input name=\"password\" maxlength=\"64\" type=\"password\" placeholder=\"请输入路由器密码\">"
    "<button type=\"submit\">保存并连接</button></form>"
    "<small>提交后设备会自动保存配置并切换到 STA 模式。</small></div></body></html>";

static void http_server_provision_send_page(httpd_req_t *req, const char *html)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_sendstr(req, html);
}

static esp_err_t http_server_provision_send_root_page(httpd_req_t *req)
{
    esp_err_t ret;

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    ret = httpd_resp_sendstr_chunk(req, PROVISION_PAGE_HEAD);
    if (ret != ESP_OK) return ret;

    ret = httpd_resp_sendstr_chunk(req, s_ap_ssid);
    if (ret != ESP_OK) return ret;

    ret = httpd_resp_sendstr_chunk(req, PROVISION_PAGE_MIDDLE);
    if (ret != ESP_OK) return ret;

    ret = httpd_resp_sendstr_chunk(req, s_ap_password);
    if (ret != ESP_OK) return ret;

    ret = httpd_resp_sendstr_chunk(req, PROVISION_PAGE_TAIL);
    if (ret != ESP_OK) return ret;

    return httpd_resp_sendstr_chunk(req, NULL);
}

static int http_server_provision_hex_to_int(char value)
{
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    return -1;
}

static void http_server_provision_url_decode(char *dst, size_t dst_len, const char *src)
{
    size_t dst_index = 0;
    size_t src_index = 0;

    if (dst == NULL || dst_len == 0)
    {
        return;
    }

    while (src[src_index] != '\0' && dst_index + 1 < dst_len)
    {
        if (src[src_index] == '+')
        {
            dst[dst_index++] = ' ';
            src_index++;
        }
        else if (src[src_index] == '%' && isxdigit((unsigned char)src[src_index + 1]) && isxdigit((unsigned char)src[src_index + 2]))
        {
            int high = http_server_provision_hex_to_int(src[src_index + 1]);
            int low = http_server_provision_hex_to_int(src[src_index + 2]);

            if (high >= 0 && low >= 0)
            {
                dst[dst_index++] = (char)((high << 4) | low);
                src_index += 3;
            }
            else
            {
                dst[dst_index++] = src[src_index++];
            }
        }
        else
        {
            dst[dst_index++] = src[src_index++];
        }
    }

    dst[dst_index] = '\0';
}

static bool http_server_provision_get_form_value(const char *body, const char *key, char *value, size_t value_len)
{
    char *match = NULL;
    char key_prefix[32] = {0};
    char encoded[PROVISION_BODY_MAX_LEN + 1] = {0};
    size_t raw_len;

    if (body == NULL || key == NULL || value == NULL || value_len == 0)
    {
        return false;
    }

    snprintf(key_prefix, sizeof(key_prefix), "%s=", key);
    match = strstr((char *)body, key_prefix);
    if (match == NULL)
    {
        value[0] = '\0';
        return false;
    }

    match += strlen(key_prefix);
    raw_len = strcspn(match, "&");
    if (raw_len >= sizeof(encoded))
    {
        raw_len = sizeof(encoded) - 1;
    }

    memcpy(encoded, match, raw_len);
    encoded[raw_len] = '\0';
    http_server_provision_url_decode(value, value_len, encoded);
    return true;
}

static esp_err_t http_server_provision_root_get_handler(httpd_req_t *req)
{
    return http_server_provision_send_root_page(req);
}

static esp_err_t http_server_provision_fallback_get_handler(httpd_req_t *req)
{
    return http_server_provision_send_root_page(req);
}

static esp_err_t http_server_provision_configure_post_handler(httpd_req_t *req)
{
    char body[PROVISION_BODY_MAX_LEN + 1] = {0};
    char ssid[PROVISION_SSID_MAX_LEN + 1] = {0};
    char password[PROVISION_PASSWORD_MAX_LEN + 1] = {0};
    int remaining = req->content_len;
    int offset = 0;
    esp_err_t ret = ESP_OK;

    if (remaining <= 0 || remaining > PROVISION_BODY_MAX_LEN)
    {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "请求体过大");
        return ESP_FAIL;
    }

    while (remaining > 0)
    {
        int received = httpd_req_recv(req, body + offset, remaining);
        if (received <= 0)
        {
            if (received == HTTPD_SOCK_ERR_TIMEOUT)
            {
                continue;
            }
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "读取请求失败");
            return ESP_FAIL;
        }

        offset += received;
        remaining -= received;
    }
    body[offset] = '\0';

    http_server_provision_get_form_value(body, "ssid", ssid, sizeof(ssid));
    http_server_provision_get_form_value(body, "password", password, sizeof(password));

    if (ssid[0] == '\0')
    {
        http_server_provision_send_page(req, "<html><body><h3>SSID 不能为空，请返回重试。</h3></body></html>");
        return ESP_FAIL;
    }

    if (s_server_config.submit_cb != NULL)
    {
        ret = s_server_config.submit_cb(ssid, password, s_server_config.user_ctx);
        if (ret != ESP_OK)
        {
            http_server_provision_send_page(req, "<html><body><h3>保存失败，请返回后重试。</h3></body></html>");
            return ret;
        }
    }

    http_server_provision_send_page(req, "<html><body><h3>配网成功，设备正在连接 Wi-Fi，请返回屏幕查看状态。</h3></body></html>");
    return ESP_OK;
}

esp_err_t http_server_provision_start(const http_server_provision_config_t *config)
{
    httpd_config_t server_config = HTTPD_DEFAULT_CONFIG();
    httpd_uri_t root_uri = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = http_server_provision_root_get_handler,
        .user_ctx = NULL,
    };
    httpd_uri_t configure_uri = {
        .uri = "/configure",
        .method = HTTP_POST,
        .handler = http_server_provision_configure_post_handler,
        .user_ctx = NULL,
    };
    httpd_uri_t fallback_uri = {
        .uri = "/*",
        .method = HTTP_GET,
        .handler = http_server_provision_fallback_get_handler,
        .user_ctx = NULL,
    };
    esp_err_t ret;

    if (config == NULL || config->ap_ssid == NULL || config->ap_password == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    if (s_server != NULL)
    {
        http_server_provision_stop();
    }

    strlcpy(s_ap_ssid, config->ap_ssid, sizeof(s_ap_ssid));
    strlcpy(s_ap_password, config->ap_password, sizeof(s_ap_password));
    s_server_config = *config;
    s_server_config.ap_ssid = s_ap_ssid;
    s_server_config.ap_password = s_ap_password;

    server_config.server_port = 80;
    server_config.max_open_sockets = 4;
    server_config.stack_size = PROVISION_SERVER_STACK_SIZE;
    server_config.uri_match_fn = httpd_uri_match_wildcard;

    ret = httpd_start(&s_server, &server_config);
    if (ret != ESP_OK)
    {
        return ret;
    }

    ret = httpd_register_uri_handler(s_server, &root_uri);
    if (ret == ESP_OK)
    {
        ret = httpd_register_uri_handler(s_server, &configure_uri);
    }
    if (ret == ESP_OK)
    {
        ret = httpd_register_uri_handler(s_server, &fallback_uri);
    }
    if (ret != ESP_OK)
    {
        http_server_provision_stop();
    }

    return ret;
}

void http_server_provision_stop(void)
{
    if (s_server != NULL)
    {
        httpd_stop(s_server);
        s_server = NULL;
    }
}
