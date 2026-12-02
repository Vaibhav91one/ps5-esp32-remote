idf_component_register(SRCS "main.c" "esp_hid_gap.c" INCLUDE_DIRS "."
    REQUIRES bt nvs_flash esp_wifi esp_http_client esp-tls mbedtls json esp_netif esp_event driver esp_hid
    PRIV_REQUIRES esp_hid)
