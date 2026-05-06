#include "wifi_manager.h"

#include <stdbool.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "device_sync.h"
#include "display_status.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "lwip/inet.h"
#include "startup_status.h"
#include "wifi_provision_ap.h"
#include "wifi_storage.h"

#define WIFI_MANAGER_MAX_RETRY_COUNT       5
#define WIFI_MANAGER_COMMAND_QUEUE_LENGTH  8
#define WIFI_MANAGER_AP_PASSWORD           "12345678"
#define WIFI_MANAGER_RESET_GPIO            GPIO_NUM_0
#define WIFI_MANAGER_RESET_HOLD_MS         5000
#define WIFI_MANAGER_PROVISION_RESTART_MS  1500

typedef enum
{
    WIFI_MANAGER_MODE_IDLE = 0,
    WIFI_MANAGER_MODE_STA,
    WIFI_MANAGER_MODE_AP,
    WIFI_MANAGER_MODE_TRANSITION,
} wifi_manager_mode_t;

typedef enum
{
    WIFI_MANAGER_CMD_START = 0,
    WIFI_MANAGER_CMD_START_STA,
    WIFI_MANAGER_CMD_START_AP,
    WIFI_MANAGER_CMD_APPLY_NEW_CONFIG,
    WIFI_MANAGER_CMD_RESTART_AFTER_PROVISION,
} wifi_manager_command_type_t;

typedef struct
{
    wifi_manager_command_type_t type;
    char ssid[WIFI_MANAGER_SSID_MAX_LEN + 1];
    char password[WIFI_MANAGER_PASSWORD_MAX_LEN + 1];
} wifi_manager_command_t;

typedef struct
{
    bool initialized;
    bool wifi_started;
    uint8_t retry_count;
    wifi_manager_mode_t mode;
    QueueHandle_t command_queue;
    SemaphoreHandle_t status_mutex;
    esp_netif_t *sta_netif;
    esp_netif_t *ap_netif;
    esp_event_handler_instance_t wifi_event_handler;
    esp_event_handler_instance_t ip_event_handler;
    char current_ssid[WIFI_MANAGER_SSID_MAX_LEN + 1];
    char current_ip[WIFI_MANAGER_IP_MAX_LEN + 1];
    char ap_ssid[33];
    bool sta_connected;
} wifi_manager_context_t;

static const char *TAG = "wifi_manager";
static wifi_manager_context_t s_manager = {0};

static void wifi_manager_lock(void)
{
    if (s_manager.status_mutex != NULL)
    {
        xSemaphoreTake(s_manager.status_mutex, portMAX_DELAY);
    }
}

static void wifi_manager_unlock(void)
{
    if (s_manager.status_mutex != NULL)
    {
        xSemaphoreGive(s_manager.status_mutex);
    }
}

static void wifi_manager_startup_status(const char *text)
{
    if (startup_status_is_active() && text != NULL)
    {
        startup_status_set_line(STARTUP_STATUS_ITEM_WIFI, text);
    }
}

static void wifi_manager_startup_statusf(const char *format, ...)
{
    char text[96] = {0};
    va_list args;

    if (!startup_status_is_active() || format == NULL)
    {
        return;
    }

    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    startup_status_set_line(STARTUP_STATUS_ITEM_WIFI, text);
}

static const char *wifi_manager_disconnect_reason_to_string(uint8_t reason)
{
    switch (reason)
    {
        case WIFI_REASON_BEACON_TIMEOUT:
            return "BEACON_TIMEOUT";
        case WIFI_REASON_NO_AP_FOUND:
            return "NO_AP_FOUND";
        case WIFI_REASON_AUTH_FAIL:
            return "AUTH_FAIL";
        case WIFI_REASON_ASSOC_FAIL:
            return "ASSOC_FAIL";
        case WIFI_REASON_HANDSHAKE_TIMEOUT:
            return "HANDSHAKE_TIMEOUT";
        case WIFI_REASON_CONNECTION_FAIL:
            return "CONNECTION_FAIL";
        case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
            return "NO_AP_FOUND_W_COMPATIBLE_SECURITY";
        case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
            return "NO_AP_FOUND_IN_AUTHMODE_THRESHOLD";
        case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
            return "NO_AP_FOUND_IN_RSSI_THRESHOLD";
        case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
            return "4WAY_HANDSHAKE_TIMEOUT";
        case WIFI_REASON_802_1X_AUTH_FAILED:
            return "802_1X_AUTH_FAILED";
        case WIFI_REASON_TIMEOUT:
            return "TIMEOUT";
        default:
            return "UNKNOWN";
    }
}

static const char *wifi_manager_disconnect_hint(uint8_t reason)
{
    switch (reason)
    {
        case WIFI_REASON_NO_AP_FOUND:
        case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
        case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
        case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
            return "未找到热点，请确认2.4G";

        case WIFI_REASON_AUTH_FAIL:
        case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
        case WIFI_REASON_HANDSHAKE_TIMEOUT:
            return "认证失败，请检查密码";

        case WIFI_REASON_ASSOC_FAIL:
        case WIFI_REASON_CONNECTION_FAIL:
        case WIFI_REASON_BEACON_TIMEOUT:
        case WIFI_REASON_TIMEOUT:
            return "连接异常，请重试";

        default:
            return "连接失败，请重试";
    }
}

static esp_err_t wifi_manager_post_command(wifi_manager_command_type_t type, const char *ssid, const char *password)
{
    wifi_manager_command_t command = {0};

    if (!s_manager.initialized || s_manager.command_queue == NULL)
    {
        return ESP_ERR_INVALID_STATE;
    }

    command.type = type;
    if (ssid != NULL)
    {
        strlcpy(command.ssid, ssid, sizeof(command.ssid));
    }
    if (password != NULL)
    {
        strlcpy(command.password, password, sizeof(command.password));
    }

    if (xQueueSend(s_manager.command_queue, &command, pdMS_TO_TICKS(100)) != pdTRUE)
    {
        return ESP_ERR_TIMEOUT;
    }

    return ESP_OK;
}

static void wifi_manager_update_sta_status(bool connected, const char *ip_text)
{
    wifi_manager_lock();
    s_manager.sta_connected = connected;
    if (ip_text != NULL)
    {
        strlcpy(s_manager.current_ip, ip_text, sizeof(s_manager.current_ip));
    }
    else
    {
        s_manager.current_ip[0] = '\0';
    }
    wifi_manager_unlock();
}

static void wifi_manager_shutdown_active_mode(void)
{
    esp_err_t ret;

    wifi_provision_ap_stop();
    s_manager.mode = WIFI_MANAGER_MODE_IDLE;
    s_manager.retry_count = 0;

    wifi_manager_lock();
    s_manager.current_ssid[0] = '\0';
    s_manager.current_ip[0] = '\0';
    s_manager.sta_connected = false;
    wifi_manager_unlock();

    ret = esp_wifi_disconnect();
    if (ret != ESP_OK && ret != ESP_ERR_WIFI_NOT_STARTED && ret != ESP_ERR_WIFI_MODE)
    {
        ESP_LOGW(TAG, "停止 STA 连接失败: %s", esp_err_to_name(ret));
    }

    ret = esp_wifi_stop();
    if (ret != ESP_OK && ret != ESP_ERR_WIFI_NOT_INIT && ret != ESP_ERR_WIFI_NOT_STARTED)
    {
        ESP_LOGW(TAG, "停止 Wi-Fi 失败: %s", esp_err_to_name(ret));
    }

    s_manager.wifi_started = false;
}

static esp_err_t wifi_manager_start_sta_internal(const char *ssid, const char *password)
{
    wifi_config_t wifi_config = {0};
    esp_err_t ret;

    if (ssid == NULL || password == NULL || ssid[0] == '\0')
    {
        return ESP_ERR_INVALID_ARG;
    }

    wifi_manager_shutdown_active_mode();
    startup_status_set_ready(STARTUP_STATUS_ITEM_WIFI, false);

    wifi_manager_lock();
    strlcpy(s_manager.current_ssid, ssid, sizeof(s_manager.current_ssid));
    s_manager.current_ip[0] = '\0';
    s_manager.sta_connected = false;
    wifi_manager_unlock();

    memcpy(wifi_config.sta.ssid, ssid, strlen(ssid));
    memcpy(wifi_config.sta.password, password, strlen(password));
    wifi_config.sta.threshold.authmode = WIFI_AUTH_OPEN;
    wifi_config.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wifi_config.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    wifi_config.sta.pmf_cfg.capable = true;
    wifi_config.sta.pmf_cfg.required = false;
    wifi_config.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;

    wifi_manager_startup_statusf("WiFi: Join %s", ssid);

    ret = esp_wifi_set_mode(WIFI_MODE_STA);
    if (ret != ESP_OK)
    {
        return ret;
    }

    ret = esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    if (ret != ESP_OK)
    {
        return ret;
    }

    ret = esp_wifi_start();
    if (ret != ESP_OK)
    {
        return ret;
    }

    ret = esp_wifi_set_ps(WIFI_PS_NONE);
    if (ret != ESP_OK)
    {
        return ret;
    }

    s_manager.mode = WIFI_MANAGER_MODE_STA;
    s_manager.wifi_started = true;
    return ESP_OK;
}

static esp_err_t wifi_manager_handle_provision_submit(const char *ssid, const char *password, void *user_ctx)
{
    esp_err_t ret;
    (void)user_ctx;

    if (ssid == NULL || password == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    wifi_manager_startup_statusf("WiFi: New Cfg %s", ssid);

    ret = wifi_storage_save(ssid, password);
    if (ret != ESP_OK)
    {
        wifi_manager_startup_status("WiFi: Save Err");
        return ret;
    }

    return wifi_manager_post_command(WIFI_MANAGER_CMD_APPLY_NEW_CONFIG, ssid, password);
}

static esp_err_t wifi_manager_start_ap_internal(void)
{
    wifi_config_t wifi_config = {0};
    wifi_provision_ap_config_t provision_config = {0};
    esp_err_t ret;

    ret = wifi_provision_ap_generate_ssid(s_manager.ap_ssid, sizeof(s_manager.ap_ssid));
    if (ret != ESP_OK)
    {
        return ret;
    }

    wifi_manager_shutdown_active_mode();
    startup_status_set_ready(STARTUP_STATUS_ITEM_WIFI, false);

    memcpy(wifi_config.ap.ssid, s_manager.ap_ssid, strlen(s_manager.ap_ssid));
    memcpy(wifi_config.ap.password, WIFI_MANAGER_AP_PASSWORD, strlen(WIFI_MANAGER_AP_PASSWORD));
    wifi_config.ap.ssid_len = strlen(s_manager.ap_ssid);
    wifi_config.ap.channel = 1;
    wifi_config.ap.max_connection = 4;
    wifi_config.ap.authmode = WIFI_AUTH_WPA_WPA2_PSK;
    wifi_config.ap.pmf_cfg.required = false;

    wifi_manager_startup_statusf("WiFi: AP %s", s_manager.ap_ssid);

    ret = esp_wifi_set_mode(WIFI_MODE_AP);
    if (ret != ESP_OK)
    {
        return ret;
    }

    ret = esp_wifi_set_config(WIFI_IF_AP, &wifi_config);
    if (ret != ESP_OK)
    {
        return ret;
    }

    ret = esp_wifi_start();
    if (ret != ESP_OK)
    {
        return ret;
    }

    s_manager.mode = WIFI_MANAGER_MODE_AP;
    s_manager.wifi_started = true;

    provision_config.ap_ssid = s_manager.ap_ssid;
    provision_config.ap_password = WIFI_MANAGER_AP_PASSWORD;
    provision_config.submit_cb = wifi_manager_handle_provision_submit;
    provision_config.user_ctx = NULL;

    ret = wifi_provision_ap_start(&provision_config);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "配网页面启动失败: %s", esp_err_to_name(ret));
        wifi_manager_startup_status("WiFi: Portal Err");
        return ret;
    }

    wifi_manager_startup_status("WiFi: Portal Ready");
    return ESP_OK;
}

static void wifi_manager_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    (void)arg;

    if (event_base == WIFI_EVENT)
    {
        switch (event_id)
        {
            case WIFI_EVENT_STA_START:
                wifi_manager_startup_statusf("WiFi: Join %s", s_manager.current_ssid);
                esp_wifi_connect();
                break;

            case WIFI_EVENT_STA_CONNECTED:
                wifi_manager_startup_status("WiFi: Getting IP");
                break;

            case WIFI_EVENT_STA_DISCONNECTED:
            {
                wifi_event_sta_disconnected_t *disconnected_event = (wifi_event_sta_disconnected_t *)event_data;
                char disconnected_ssid[WIFI_MANAGER_SSID_MAX_LEN + 1] = {0};
                uint8_t ssid_len = 0;

                wifi_manager_update_sta_status(false, NULL);
                if (startup_status_is_active())
                {
                    startup_status_set_ready(STARTUP_STATUS_ITEM_WIFI, false);
                }

                if (disconnected_event != NULL)
                {
                    ssid_len = disconnected_event->ssid_len;
                    if (ssid_len > WIFI_MANAGER_SSID_MAX_LEN)
                    {
                        ssid_len = WIFI_MANAGER_SSID_MAX_LEN;
                    }

                    memcpy(disconnected_ssid, disconnected_event->ssid, ssid_len);
                    disconnected_ssid[ssid_len] = '\0';
                    ESP_LOGW(TAG,
                             "STA 断开: ssid=%s reason=%u(%s) rssi=%d",
                             disconnected_ssid[0] != '\0' ? disconnected_ssid : s_manager.current_ssid,
                             disconnected_event->reason,
                             wifi_manager_disconnect_reason_to_string(disconnected_event->reason),
                             disconnected_event->rssi);
                }

                if (s_manager.mode != WIFI_MANAGER_MODE_STA)
                {
                    break;
                }

                s_manager.retry_count++;
                if (s_manager.retry_count <= WIFI_MANAGER_MAX_RETRY_COUNT)
                {
                    const char *hint = "连接失败，请重试";

                    if (disconnected_event != NULL)
                    {
                        hint = wifi_manager_disconnect_hint(disconnected_event->reason);
                    }

                    wifi_manager_startup_statusf("WiFi: %s", hint);
                    esp_wifi_connect();
                }
                else
                {
                    const char *hint = "连接异常，请重试";

                    if (disconnected_event != NULL)
                    {
                        hint = wifi_manager_disconnect_hint(disconnected_event->reason);
                    }

                    wifi_manager_startup_statusf("WiFi: %s", hint);
                    s_manager.mode = WIFI_MANAGER_MODE_TRANSITION;
                    s_manager.retry_count = 0;
                    wifi_manager_post_command(WIFI_MANAGER_CMD_START_AP, NULL, NULL);
                }
                break;
            }

            default:
                break;
        }
    }
    else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP)
    {
        ip_event_got_ip_t *got_ip_event = (ip_event_got_ip_t *)event_data;
        char ip_only[WIFI_MANAGER_IP_MAX_LEN + 1] = {0};

        if (s_manager.mode != WIFI_MANAGER_MODE_STA)
        {
            return;
        }

        s_manager.retry_count = 0;
        snprintf(ip_only, sizeof(ip_only), IPSTR, IP2STR(&got_ip_event->ip_info.ip));
        wifi_manager_update_sta_status(true, ip_only);
        wifi_manager_startup_statusf("WiFi: IP %s", ip_only);
        startup_status_set_ready(STARTUP_STATUS_ITEM_WIFI, true);
        startup_status_try_finish();
        (void)device_sync_notify_network_ready(ip_only);
    }
}

static void wifi_manager_command_task(void *arg)
{
    wifi_manager_command_t command;
    char ssid[WIFI_MANAGER_SSID_MAX_LEN + 1] = {0};
    char password[WIFI_MANAGER_PASSWORD_MAX_LEN + 1] = {0};
    bool configured = false;
    esp_err_t ret;

    (void)arg;

    while (1)
    {
        if (xQueueReceive(s_manager.command_queue, &command, portMAX_DELAY) != pdTRUE)
        {
            continue;
        }

        switch (command.type)
        {
            case WIFI_MANAGER_CMD_START:
                wifi_manager_startup_status("WiFi: Load Config");
                ret = wifi_storage_load(ssid, sizeof(ssid), password, sizeof(password), &configured);
                if (ret != ESP_OK)
                {
                    wifi_manager_startup_status("WiFi: Read Err");
                    ret = wifi_manager_start_ap_internal();
                    if (ret != ESP_OK)
                    {
                        wifi_manager_startup_status("WiFi: Enter AP Err");
                    }
                    break;
                }

                if (!configured)
                {
                    wifi_manager_startup_status("WiFi: Wait Config");
                    ret = wifi_manager_start_ap_internal();
                    if (ret != ESP_OK)
                    {
                        wifi_manager_startup_status("WiFi: Enter AP Err");
                    }
                    break;
                }

                ret = wifi_manager_start_sta_internal(ssid, password);
                if (ret != ESP_OK)
                {
                    wifi_manager_startup_status("WiFi: Start Conn Err");
                }
                break;

            case WIFI_MANAGER_CMD_START_STA:
                ret = wifi_manager_start_sta_internal(command.ssid, command.password);
                if (ret != ESP_OK)
                {
                    wifi_manager_startup_status("WiFi: Start Conn Err");
                }
                break;

            case WIFI_MANAGER_CMD_START_AP:
                ret = wifi_manager_start_ap_internal();
                if (ret != ESP_OK)
                {
                    wifi_manager_startup_status("WiFi: Enter AP Err");
                }
                break;

            case WIFI_MANAGER_CMD_APPLY_NEW_CONFIG:
                wifi_manager_startup_status("WiFi: Saved, rebooting");
                wifi_manager_post_command(WIFI_MANAGER_CMD_RESTART_AFTER_PROVISION, NULL, NULL);
                break;

            case WIFI_MANAGER_CMD_RESTART_AFTER_PROVISION:
                wifi_manager_shutdown_active_mode();
                wifi_manager_startup_status("WiFi: Rebooting");
                vTaskDelay(pdMS_TO_TICKS(WIFI_MANAGER_PROVISION_RESTART_MS));
                esp_restart();
                break;

            default:
                break;
        }
    }
}

static void wifi_manager_reset_button_task(void *arg)
{
    gpio_config_t gpio_config_data = {0};
    int64_t pressed_at_ms = 0;
    bool reset_triggered = false;

    (void)arg;

    gpio_config_data.intr_type = GPIO_INTR_DISABLE;
    gpio_config_data.mode = GPIO_MODE_INPUT;
    gpio_config_data.pull_up_en = GPIO_PULLUP_ENABLE;
    gpio_config_data.pull_down_en = GPIO_PULLDOWN_DISABLE;
    gpio_config_data.pin_bit_mask = 1ULL << WIFI_MANAGER_RESET_GPIO;
    gpio_config(&gpio_config_data);

    while (1)
    {
        if (gpio_get_level(WIFI_MANAGER_RESET_GPIO) == 0)
        {
            if (pressed_at_ms == 0)
            {
                pressed_at_ms = esp_timer_get_time() / 1000;
                reset_triggered = false;
            }
            else if (!reset_triggered && ((esp_timer_get_time() / 1000) - pressed_at_ms >= WIFI_MANAGER_RESET_HOLD_MS))
            {
                reset_triggered = true;
                wifi_manager_reset_config();
            }
        }
        else
        {
            pressed_at_ms = 0;
            reset_triggered = false;
        }

        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

esp_err_t wifi_manager_init(void)
{
    wifi_init_config_t wifi_init_config = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t ret;

    if (s_manager.initialized)
    {
        return ESP_OK;
    }

    startup_status_set_line(STARTUP_STATUS_ITEM_WIFI, "WiFi: Init...");
    startup_status_set_ready(STARTUP_STATUS_ITEM_WIFI, false);

    ret = wifi_storage_init();
    if (ret != ESP_OK)
    {
        wifi_manager_startup_status("WiFi: Store Err");
        return ret;
    }

    ret = esp_netif_init();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE)
    {
        wifi_manager_startup_status("WiFi: Netif Err");
        return ret;
    }

    ret = esp_event_loop_create_default();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE)
    {
        wifi_manager_startup_status("WiFi: Event Err");
        return ret;
    }

    s_manager.sta_netif = esp_netif_create_default_wifi_sta();
    s_manager.ap_netif = esp_netif_create_default_wifi_ap();
    if (s_manager.sta_netif == NULL || s_manager.ap_netif == NULL)
    {
        wifi_manager_startup_status("WiFi: Netif Create Err");
        return ESP_FAIL;
    }

    s_manager.status_mutex = xSemaphoreCreateMutex();
    if (s_manager.status_mutex == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    ret = esp_wifi_init(&wifi_init_config);
    if (ret != ESP_OK)
    {
        wifi_manager_startup_status("WiFi: Init Fail");
        return ret;
    }

    ret = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (ret != ESP_OK)
    {
        return ret;
    }

    ret = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_manager_event_handler, NULL, &s_manager.wifi_event_handler);
    if (ret != ESP_OK)
    {
        return ret;
    }

    ret = esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_manager_event_handler, NULL, &s_manager.ip_event_handler);
    if (ret != ESP_OK)
    {
        return ret;
    }

    s_manager.command_queue = xQueueCreate(WIFI_MANAGER_COMMAND_QUEUE_LENGTH, sizeof(wifi_manager_command_t));
    if (s_manager.command_queue == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    if (xTaskCreate(wifi_manager_command_task, "wifi_mgr_cmd", 6144, NULL, 5, NULL) != pdPASS)
    {
        return ESP_ERR_NO_MEM;
    }

    if (xTaskCreate(wifi_manager_reset_button_task, "wifi_rst_btn", 3072, NULL, 4, NULL) != pdPASS)
    {
        return ESP_ERR_NO_MEM;
    }

    s_manager.initialized = true;
    wifi_manager_startup_status("WiFi: Ready");
    return ESP_OK;
}

esp_err_t wifi_manager_start(void)
{
    return wifi_manager_post_command(WIFI_MANAGER_CMD_START, NULL, NULL);
}

esp_err_t wifi_manager_start_sta(const char *ssid, const char *password)
{
    return wifi_manager_post_command(WIFI_MANAGER_CMD_START_STA, ssid, password);
}

esp_err_t wifi_manager_start_ap_provision(void)
{
    return wifi_manager_post_command(WIFI_MANAGER_CMD_START_AP, NULL, NULL);
}

esp_err_t wifi_manager_get_status(wifi_manager_status_t *status)
{
    if (status == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    memset(status, 0, sizeof(*status));

    wifi_manager_lock();
    status->connected = s_manager.sta_connected;
    status->provisioning = (s_manager.mode == WIFI_MANAGER_MODE_AP);
    strlcpy(status->ssid, s_manager.current_ssid, sizeof(status->ssid));
    strlcpy(status->ip, s_manager.current_ip, sizeof(status->ip));
    strlcpy(status->ap_ssid, s_manager.ap_ssid, sizeof(status->ap_ssid));
    wifi_manager_unlock();
    return ESP_OK;
}

esp_err_t wifi_manager_reset_config(void)
{
    esp_err_t ret = wifi_storage_clear();

    if (ret != ESP_OK)
    {
        display_status_show("NVS保存失败", "清除 WiFi 配置失败");
        return ret;
    }

    display_status_show("配置已清除，重启中", "请稍候...");
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
    return ESP_OK;
}
