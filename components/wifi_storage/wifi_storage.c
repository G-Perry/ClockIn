#include "wifi_storage.h"

#include <string.h>
#include "nvs.h"
#include "nvs_flash.h"

#define WIFI_STORAGE_NAMESPACE "wifi_cfg"
#define WIFI_STORAGE_KEY_SSID "ssid"
#define WIFI_STORAGE_KEY_PASSWORD "password"
#define WIFI_STORAGE_KEY_CONFIGURED "configured"

esp_err_t wifi_storage_init(void)
{
    nvs_handle_t nvs_handle;
    esp_err_t ret = nvs_open(WIFI_STORAGE_NAMESPACE, NVS_READWRITE, &nvs_handle);

    if (ret == ESP_OK)
    {
        nvs_close(nvs_handle);
    }

    return ret;
}

esp_err_t wifi_storage_load(char *ssid, size_t ssid_len, char *password, size_t pwd_len, bool *configured)
{
    nvs_handle_t nvs_handle;
    esp_err_t ret;
    size_t required_len;
    uint8_t configured_flag = 0;

    if (ssid == NULL || password == NULL || configured == NULL || ssid_len == 0 || pwd_len == 0)
    {
        return ESP_ERR_INVALID_ARG;
    }

    ssid[0] = '\0';
    password[0] = '\0';
    *configured = false;

    ret = nvs_open(WIFI_STORAGE_NAMESPACE, NVS_READONLY, &nvs_handle);
    if (ret == ESP_ERR_NVS_NOT_FOUND)
    {
        return ESP_OK;
    }
    if (ret != ESP_OK)
    {
        return ret;
    }

    required_len = ssid_len;
    ret = nvs_get_str(nvs_handle, WIFI_STORAGE_KEY_SSID, ssid, &required_len);
    if (ret != ESP_OK && ret != ESP_ERR_NVS_NOT_FOUND)
    {
        nvs_close(nvs_handle);
        return ret;
    }
    if (ret == ESP_ERR_NVS_NOT_FOUND)
    {
        ssid[0] = '\0';
    }

    required_len = pwd_len;
    ret = nvs_get_str(nvs_handle, WIFI_STORAGE_KEY_PASSWORD, password, &required_len);
    if (ret != ESP_OK && ret != ESP_ERR_NVS_NOT_FOUND)
    {
        nvs_close(nvs_handle);
        return ret;
    }
    if (ret == ESP_ERR_NVS_NOT_FOUND)
    {
        password[0] = '\0';
    }

    ret = nvs_get_u8(nvs_handle, WIFI_STORAGE_KEY_CONFIGURED, &configured_flag);
    if (ret != ESP_OK && ret != ESP_ERR_NVS_NOT_FOUND)
    {
        nvs_close(nvs_handle);
        return ret;
    }

    *configured = (configured_flag == 1U) && (ssid[0] != '\0');
    nvs_close(nvs_handle);
    return ESP_OK;
}

esp_err_t wifi_storage_save(const char *ssid, const char *password)
{
    nvs_handle_t nvs_handle;
    esp_err_t ret;

    if (ssid == NULL || password == NULL || ssid[0] == '\0')
    {
        return ESP_ERR_INVALID_ARG;
    }

    ret = nvs_open(WIFI_STORAGE_NAMESPACE, NVS_READWRITE, &nvs_handle);
    if (ret != ESP_OK)
    {
        return ret;
    }

    ret = nvs_set_str(nvs_handle, WIFI_STORAGE_KEY_SSID, ssid);
    if (ret == ESP_OK)
    {
        ret = nvs_set_str(nvs_handle, WIFI_STORAGE_KEY_PASSWORD, password);
    }
    if (ret == ESP_OK)
    {
        ret = nvs_set_u8(nvs_handle, WIFI_STORAGE_KEY_CONFIGURED, 1U);
    }
    if (ret == ESP_OK)
    {
        ret = nvs_commit(nvs_handle);
    }

    nvs_close(nvs_handle);
    return ret;
}

esp_err_t wifi_storage_clear(void)
{
    nvs_handle_t nvs_handle;
    esp_err_t ret = nvs_open(WIFI_STORAGE_NAMESPACE, NVS_READWRITE, &nvs_handle);

    if (ret != ESP_OK)
    {
        return ret;
    }

    ret = nvs_erase_all(nvs_handle);
    if (ret == ESP_OK)
    {
        ret = nvs_commit(nvs_handle);
    }

    nvs_close(nvs_handle);
    return ret;
}
