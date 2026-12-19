#include "nvs_storage.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_mac.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define NVS_NAMESPACE "broker_cfg"

esp_err_t nvs_storage_init(void) {
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    return ret;
}

void nvs_storage_load(app_config_t *config) {
    memset(config, 0, sizeof(app_config_t));
    
    strcpy(config->admin_user, "admin");
    strcpy(config->admin_pass, "pass");
    strcpy(config->mqtt_user, "user");
    strcpy(config->mqtt_pass, "pass");
    strcpy(config->static_mask, "255.255.255.0");
    strcpy(config->static_dns, "8.8.8.8");

    uint8_t base_mac[6] = {0};
    esp_read_mac(base_mac, ESP_MAC_WIFI_STA);
    snprintf(config->hostname, sizeof(config->hostname), "ES32-BROKER-%02X:%02X:%02X",
             base_mac[3], base_mac[4], base_mac[5]);
    snprintf(config->hivemq_client_id, sizeof(config->hivemq_client_id), "ES32-HMQ-%02X%02X%02X",
             base_mac[3], base_mac[4], base_mac[5]);

    config->configured = false;
    config->has_custom_mac = false;
    config->use_static_ip = false;
    config->cloud_provider = CLOUD_PROVIDER_NONE;
    config->hivemq_enabled = false;
    config->hivemq_port = 8883;
    config->hivemq_qos = 0;
    config->hivemq_retain = false;

    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return;
    }

    uint8_t cfg_flag = 0;
    if (nvs_get_u8(handle, "configured", &cfg_flag) == ESP_OK && cfg_flag == 1) {
        config->configured = true;
    }

    uint8_t static_flag = 0;
    if (nvs_get_u8(handle, "use_static", &static_flag) == ESP_OK && static_flag == 1) {
        config->use_static_ip = true;
    }

    uint8_t hive_flag = 0;
    if (nvs_get_u8(handle, "hive_en", &hive_flag) == ESP_OK && hive_flag == 1) {
        config->hivemq_enabled = true;
        config->cloud_provider = CLOUD_PROVIDER_HIVEMQ;
    }

    uint8_t provider = 0;
    if (nvs_get_u8(handle, "cloud_prov", &provider) == ESP_OK) {
        config->cloud_provider = provider;
        config->hivemq_enabled = (provider != CLOUD_PROVIDER_NONE);
    }

    uint16_t hive_port = 8883;
    if (nvs_get_u16(handle, "hive_port", &hive_port) == ESP_OK && hive_port > 0) {
        config->hivemq_port = hive_port;
    }

    uint8_t hive_qos = 0;
    if (nvs_get_u8(handle, "hive_qos", &hive_qos) == ESP_OK && hive_qos <= 2) {
        config->hivemq_qos = hive_qos;
    }

    uint8_t hive_ret = 0;
    if (nvs_get_u8(handle, "hive_ret", &hive_ret) == ESP_OK && hive_ret == 1) {
        config->hivemq_retain = true;
    }

    size_t len = sizeof(config->ssid);
    nvs_get_str(handle, "ssid", config->ssid, &len);

    len = sizeof(config->wifi_pass);
    nvs_get_str(handle, "wifi_pass", config->wifi_pass, &len);

    len = sizeof(config->admin_user);
    nvs_get_str(handle, "admin_user", config->admin_user, &len);

    len = sizeof(config->admin_pass);
    nvs_get_str(handle, "admin_pass", config->admin_pass, &len);

    len = sizeof(config->mqtt_user);
    nvs_get_str(handle, "mqtt_user", config->mqtt_user, &len);

    len = sizeof(config->mqtt_pass);
    nvs_get_str(handle, "mqtt_pass", config->mqtt_pass, &len);

    len = sizeof(config->static_ip);
    nvs_get_str(handle, "static_ip", config->static_ip, &len);

    len = sizeof(config->static_gw);
    nvs_get_str(handle, "static_gw", config->static_gw, &len);

    len = sizeof(config->static_mask);
    nvs_get_str(handle, "static_mask", config->static_mask, &len);

    len = sizeof(config->static_dns);
    nvs_get_str(handle, "static_dns", config->static_dns, &len);

    len = sizeof(config->hivemq_host);
    nvs_get_str(handle, "hive_host", config->hivemq_host, &len);

    len = sizeof(config->hivemq_user);
    nvs_get_str(handle, "hive_user", config->hivemq_user, &len);

    len = sizeof(config->hivemq_pass);
    nvs_get_str(handle, "hive_pass", config->hivemq_pass, &len);

    const char *cid_prefix = (config->cloud_provider == CLOUD_PROVIDER_EMQX) ? "ES32-EMQX-" : "ES32-HMQ-";
    snprintf(config->hivemq_client_id, sizeof(config->hivemq_client_id), "%s%02X%02X%02X",
             cid_prefix, base_mac[3], base_mac[4], base_mac[5]);

    size_t mac_len = 6;
    if (nvs_get_blob(handle, "custom_mac", config->custom_mac, &mac_len) == ESP_OK && mac_len == 6) {
        config->has_custom_mac = true;
        snprintf(config->hostname, sizeof(config->hostname), "ES32-BROKER-%02X:%02X:%02X",
                 config->custom_mac[3], config->custom_mac[4], config->custom_mac[5]);
        snprintf(config->hivemq_client_id, sizeof(config->hivemq_client_id), "%s%02X%02X%02X",
                 cid_prefix, config->custom_mac[3], config->custom_mac[4], config->custom_mac[5]);
    }

    len = sizeof(config->hostname);
    char saved_host[32] = {0};
    if (nvs_get_str(handle, "hostname", saved_host, &len) == ESP_OK && strlen(saved_host) > 0) {
        strncpy(config->hostname, saved_host, sizeof(config->hostname) - 1);
        config->hostname[sizeof(config->hostname) - 1] = '\0';
    }

    len = sizeof(config->hivemq_client_id);
    char saved_cid[32] = {0};
    if (nvs_get_str(handle, "hive_cid", saved_cid, &len) == ESP_OK && strlen(saved_cid) > 0) {
        strncpy(config->hivemq_client_id, saved_cid, sizeof(config->hivemq_client_id) - 1);
        config->hivemq_client_id[sizeof(config->hivemq_client_id) - 1] = '\0';
    }

    nvs_close(handle);
}

esp_err_t nvs_storage_save(const app_config_t *config) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;

    nvs_set_u8(handle, "configured", 1);
    nvs_set_u8(handle, "use_static", config->use_static_ip ? 1 : 0);
    nvs_set_str(handle, "ssid", config->ssid);
    nvs_set_str(handle, "wifi_pass", config->wifi_pass);
    nvs_set_str(handle, "admin_user", config->admin_user);
    nvs_set_str(handle, "admin_pass", config->admin_pass);
    nvs_set_str(handle, "mqtt_user", config->mqtt_user);
    nvs_set_str(handle, "mqtt_pass", config->mqtt_pass);
    nvs_set_str(handle, "hostname", config->hostname);
    nvs_set_str(handle, "static_ip", config->static_ip);
    nvs_set_str(handle, "static_gw", config->static_gw);
    nvs_set_str(handle, "static_mask", config->static_mask);
    nvs_set_str(handle, "static_dns", config->static_dns);
    nvs_set_u8(handle, "cloud_prov", config->cloud_provider);
    nvs_set_u8(handle, "hive_en", config->cloud_provider != CLOUD_PROVIDER_NONE ? 1 : 0);
    nvs_set_u16(handle, "hive_port", config->hivemq_port);
    nvs_set_str(handle, "hive_host", config->hivemq_host);
    nvs_set_str(handle, "hive_cid", config->hivemq_client_id);
    nvs_set_str(handle, "hive_user", config->hivemq_user);
    nvs_set_str(handle, "hive_pass", config->hivemq_pass);
    nvs_set_u8(handle, "hive_qos", config->hivemq_qos);
    nvs_set_u8(handle, "hive_ret", config->hivemq_retain ? 1 : 0);

    if (config->has_custom_mac) {
        nvs_set_blob(handle, "custom_mac", config->custom_mac, 6);
    }

    err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}

esp_err_t nvs_storage_erase(void) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_erase_all(handle);
    nvs_commit(handle);
    nvs_close(handle);
    return err;
}

esp_err_t nvs_storage_save_hivemq_cert(const char *cert_pem, size_t len) {
    if (!cert_pem || len == 0) return ESP_ERR_INVALID_ARG;
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;

    char *buf = malloc(len + 1);
    if (!buf) {
        nvs_close(handle);
        return ESP_ERR_NO_MEM;
    }
    memcpy(buf, cert_pem, len);
    buf[len] = '\0';

    err = nvs_set_str(handle, "hive_cert", buf);
    free(buf);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

char *nvs_storage_load_hivemq_cert(void) {
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return NULL;
    }

    size_t req_len = 0;
    if (nvs_get_str(handle, "hive_cert", NULL, &req_len) != ESP_OK || req_len <= 1) {
        nvs_close(handle);
        return NULL;
    }

    char *cert = malloc(req_len);
    if (cert) {
        if (nvs_get_str(handle, "hive_cert", cert, &req_len) != ESP_OK) {
            free(cert);
            cert = NULL;
        }
    }
    nvs_close(handle);
    return cert;
}

bool nvs_storage_has_hivemq_cert(void) {
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return false;
    }
    size_t req_len = 0;
    bool has = (nvs_get_str(handle, "hive_cert", NULL, &req_len) == ESP_OK && req_len > 1);
    nvs_close(handle);
    return has;
}

esp_err_t nvs_storage_erase_hivemq_cert(void) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_erase_key(handle, "hive_cert");
    nvs_commit(handle);
    nvs_close(handle);
    return err;
}
