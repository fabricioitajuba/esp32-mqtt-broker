#ifndef NVS_STORAGE_H
#define NVS_STORAGE_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#define CLOUD_PROVIDER_NONE   0
#define CLOUD_PROVIDER_HIVEMQ 1
#define CLOUD_PROVIDER_EMQX   2

typedef struct {
    bool configured;
    char ssid[33];
    char wifi_pass[65];
    char admin_user[32];
    char admin_pass[32];
    char mqtt_user[32];
    char mqtt_pass[32];
    char hostname[32];
    bool has_custom_mac;
    uint8_t custom_mac[6];
    bool use_static_ip;
    char static_ip[16];
    char static_gw[16];
    char static_mask[16];
    char static_dns[16];

    // Configurações da Integração Nuvem (HiveMQ Cloud / EMQX Cloud Serverless)
    uint8_t cloud_provider;
    bool hivemq_enabled;
    char hivemq_host[96];
    uint16_t hivemq_port;
    char hivemq_client_id[32];
    char hivemq_user[48];
    char hivemq_pass[64];
    uint8_t hivemq_qos;
    bool hivemq_retain;
} app_config_t;

esp_err_t nvs_storage_init(void);
void nvs_storage_load(app_config_t *config);
esp_err_t nvs_storage_save(const app_config_t *config);
esp_err_t nvs_storage_erase(void);

// Funções para o certificado CA customizado (.pem / .crt) do Broker TLS
esp_err_t nvs_storage_save_hivemq_cert(const char *cert_pem, size_t len);
char *nvs_storage_load_hivemq_cert(void);
bool nvs_storage_has_hivemq_cert(void);
esp_err_t nvs_storage_erase_hivemq_cert(void);

#endif
