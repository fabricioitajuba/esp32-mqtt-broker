idf_component_register(
    SRCS "main.c"
         "nvs_storage.c"
         "wifi_manager.c"
         "web_server.c"
         "hivemq_bridge.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES "web/login.html"
                   "web/config.html"
                   "web/dashboard.html"
    REQUIRES esp_wifi esp_http_server nvs_flash esp_netif lwip esp_driver_gpio app_update esp_https_ota espressif__mosquitto espressif__mqtt mbedtls
)
