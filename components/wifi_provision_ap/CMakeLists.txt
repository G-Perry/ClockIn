idf_component_register(
    SRCS "wifi_provision_ap.c" "http_server_provision.c"
    INCLUDE_DIRS "."
    REQUIRES esp_http_server esp_wifi esp_netif esp_hw_support)
