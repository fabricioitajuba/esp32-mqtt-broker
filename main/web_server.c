#include "web_server.h"
#include "hivemq_bridge.h"
#include "nvs.h"
#include "esp_http_server.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_ota_ops.h"
#include "esp_https_ota.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "lwip/tcp.h"
#include "lwip/priv/tcp_priv.h"
#include "lwip/sockets.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include <unistd.h>

#define CURRENT_FW_VERSION "1.0.0"
#define MAX_LOG_LINES 8

static const char *TAG = "WEB_SRV";
static app_config_t *s_cfg;
static bool s_is_sta_mode = false;
static bool s_authenticated = false;

static volatile int s_ota_progress = 0;
static volatile int s_ota_status = 0;

extern const uint8_t login_html_start[]     asm("_binary_login_html_start");
extern const uint8_t login_html_end[]       asm("_binary_login_html_end");
extern const uint8_t config_html_start[]    asm("_binary_config_html_start");
extern const uint8_t config_html_end[]      asm("_binary_config_html_end");
extern const uint8_t dashboard_html_start[] asm("_binary_dashboard_html_start");
extern const uint8_t dashboard_html_end[]   asm("_binary_dashboard_html_end");

typedef struct {
    uint32_t id;
    char client[24];
    char topic[48];
    char payload[64];
} mqtt_log_entry_t;

static mqtt_log_entry_t s_log_ring[MAX_LOG_LINES];
static uint32_t s_log_counter = 0;
static SemaphoreHandle_t s_log_mutex = NULL;
static volatile bool s_log_enabled = false;

static int get_active_client_count(void) {
    int count = 0;
    struct tcp_pcb *pcb;
    for (pcb = tcp_active_pcbs; pcb != NULL; pcb = pcb->next) {
        if (pcb->local_port == 1883 && pcb->state == ESTABLISHED) {
            count++;
        }
    }
    return count;
}

void web_server_push_mqtt_log(const char *client_id, const char *topic, const char *data, int len) {
    if (!s_log_enabled || !s_log_mutex) return;

    if (xSemaphoreTake(s_log_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        s_log_counter++;
        int idx = (s_log_counter - 1) % MAX_LOG_LINES;
        s_log_ring[idx].id = s_log_counter;

        snprintf(s_log_ring[idx].client, sizeof(s_log_ring[idx].client), "%s", client_id ? client_id : "anon");

        int j = 0;
        if (topic) {
            for (int i = 0; topic[i] != '\0' && j < (int)(sizeof(s_log_ring[idx].topic) - 1); i++) {
                if ((unsigned char)topic[i] > 0x20) {
                    s_log_ring[idx].topic[j++] = topic[i];
                }
            }
        }
        s_log_ring[idx].topic[j] = '\0';

        int copy_len = len < (int)(sizeof(s_log_ring[idx].payload) - 1) ? len : (int)(sizeof(s_log_ring[idx].payload) - 1);
        if (data && copy_len > 0) {
            memcpy(s_log_ring[idx].payload, data, copy_len);
            s_log_ring[idx].payload[copy_len] = '\0';
        } else {
            s_log_ring[idx].payload[0] = '\0';
        }
        xSemaphoreGive(s_log_mutex);
    }
}

static void url_decode(char *dst, const char *src) {
    char a, b;
    while (*src) {
        if ((*src == '%') && ((a = src[1]) && (b = src[2])) && (isxdigit((unsigned char)a) && isxdigit((unsigned char)b))) {
            if (a >= 'a') a -= 'a' - 'A';
            if (a >= 'A') a -= ('A' - 10); else a -= '0';
            if (b >= 'a') b -= 'a' - 'A';
            if (b >= 'A') b -= ('A' - 10); else b -= '0';
            *dst++ = 16 * a + b;
            src += 3;
        } else if (*src == '+') {
            *dst++ = ' ';
            src++;
        } else {
            *dst++ = *src++;
        }
    }
    *dst++ = '\0';
}

static bool get_form_field(const char *body, const char *key, char *out_val, size_t max_len) {
    char search_key[64];
    snprintf(search_key, sizeof(search_key), "%s=", key);
    char *start = strstr(body, search_key);
    if (!start) return false;
    if (start != body && *(start - 1) != '&') return false;

    start += strlen(search_key);
    char *end = strchr(start, '&');
    size_t len = end ? (size_t)(end - start) : strlen(start);

    char encoded[256];
    if (len >= sizeof(encoded)) len = sizeof(encoded) - 1;
    strncpy(encoded, start, len);
    encoded[len] = '\0';

    char decoded[256];
    url_decode(decoded, encoded);
    strncpy(out_val, decoded, max_len - 1);
    out_val[max_len - 1] = '\0';
    return true;
}

static esp_err_t get_login_handler(httpd_req_t *req) {
    httpd_resp_set_type(req, "text/html");
    httpd_resp_send(req, (const char *)login_html_start, login_html_end - login_html_start);
    return ESP_OK;
}

static esp_err_t post_login_handler(httpd_req_t *req) {
    char buf[256];
    int ret = httpd_req_recv(req, buf, sizeof(buf) - 1);
    if (ret <= 0) return ESP_FAIL;
    buf[ret] = '\0';

    char user[32] = {0}, pass[32] = {0};
    get_form_field(buf, "user", user, sizeof(user));
    get_form_field(buf, "pass", pass, sizeof(pass));

    if (strcmp(user, s_cfg->admin_user) == 0 && strcmp(pass, s_cfg->admin_pass) == 0) {
        s_authenticated = true;
        httpd_resp_set_type(req, "text/plain");
        httpd_resp_send(req, s_is_sta_mode ? "/dashboard" : "/config", HTTPD_RESP_USE_STRLEN);
    } else {
        httpd_resp_set_status(req, "401 Unauthorized");
        httpd_resp_send(req, "Invalid", HTTPD_RESP_USE_STRLEN);
    }
    return ESP_OK;
}

static esp_err_t get_logout_handler(httpd_req_t *req) {
    s_authenticated = false;
    s_log_enabled = false;
    httpd_resp_set_status(req, "303 See Other");
    httpd_resp_set_hdr(req, "Location", "/");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t get_config_handler(httpd_req_t *req) {
    if (!s_authenticated) {
        httpd_resp_set_status(req, "303 See Other");
        httpd_resp_set_hdr(req, "Location", "/");
        httpd_resp_send(req, NULL, 0);
        return ESP_OK;
    }
    httpd_resp_set_type(req, "text/html");
    httpd_resp_send(req, (const char *)config_html_start, config_html_end - config_html_start);
    return ESP_OK;
}

static esp_err_t get_api_info_handler(httpd_req_t *req) {
    if (!s_authenticated) return ESP_FAIL;

    uint8_t mac[6];
    if (s_cfg->has_custom_mac) memcpy(mac, s_cfg->custom_mac, 6);
    else esp_wifi_get_mac(WIFI_IF_STA, mac);

    char default_host[32];
    if (strlen(s_cfg->hostname) > 0) {
        strncpy(default_host, s_cfg->hostname, sizeof(default_host) - 1);
        default_host[sizeof(default_host) - 1] = '\0';
    } else {
        snprintf(default_host, sizeof(default_host), "ES32-BROKER-%02X:%02X:%02X", mac[3], mac[4], mac[5]);
    }

    wifi_scan_config_t scan_cfg = { .show_hidden = false };
    esp_wifi_scan_start(&scan_cfg, true);

    uint16_t ap_count = 15;
    wifi_ap_record_t ap_list[15];
    esp_wifi_scan_get_ap_records(&ap_count, ap_list);

    char *cert_pem = nvs_storage_load_hivemq_cert();
    size_t cert_len = cert_pem ? strlen(cert_pem) : 0;
    size_t buf_size = 1650 + (cert_len * 2);

    char *json = malloc(buf_size);
    if (!json) {
        if (cert_pem) free(cert_pem);
        return ESP_ERR_NO_MEM;
    }

    int off = snprintf(json, buf_size,
     "{\"mac\":\"%02X:%02X:%02X:%02X:%02X:%02X\",\"hostname\":\"%s\",\"ssid\":\"%s\",\"wifi_pass\":\"%s\",\"use_static\":%s,\"static_ip\":\"%s\",\"static_gw\":\"%s\",\"static_mask\":\"%s\",\"static_dns\":\"%s\",\"user\":\"%s\",\"pass\":\"%s\",\"mqtt_user\":\"%s\",\"mqtt_pass\":\"%s\",\"cloud_provider\":%u,\"hivemq_enabled\":%s,\"hivemq_host\":\"%s\",\"hivemq_port\":%u,\"hivemq_client_id\":\"%s\",\"hivemq_user\":\"%s\",\"hivemq_pass\":\"%s\",\"hivemq_qos\":%u,\"hivemq_retain\":%s,\"hivemq_has_cert\":%s,\"hivemq_cert\":\"",
     mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
     default_host, s_cfg->ssid, s_cfg->wifi_pass,
     s_cfg->use_static_ip ? "true" : "false",
     s_cfg->static_ip, s_cfg->static_gw, s_cfg->static_mask, s_cfg->static_dns,
     s_cfg->admin_user, s_cfg->admin_pass, s_cfg->mqtt_user, s_cfg->mqtt_pass,
     s_cfg->cloud_provider,
     s_cfg->hivemq_enabled ? "true" : "false",
     s_cfg->hivemq_host,
     s_cfg->hivemq_port > 0 ? s_cfg->hivemq_port : 8883,
     s_cfg->hivemq_client_id,
     s_cfg->hivemq_user,
     s_cfg->hivemq_pass,
     s_cfg->hivemq_qos,
     s_cfg->hivemq_retain ? "true" : "false",
     cert_pem ? "true" : "false");

    // Escapa quebras de linha (\n e \r) do certificado PEM para não quebrar o JSON
    if (cert_pem) {
        for (size_t i = 0; i < cert_len && off < (int)(buf_size - 600); i++) {
            if (cert_pem[i] == '\n') {
                json[off++] = '\\';
                json[off++] = 'n';
            } else if (cert_pem[i] == '\r') {
                continue;
            } else if (cert_pem[i] == '"' || cert_pem[i] == '\\') {
                json[off++] = '\\';
                json[off++] = cert_pem[i];
            } else {
                json[off++] = cert_pem[i];
            }
        }
        free(cert_pem);
    }

    off += snprintf(json + off, buf_size - off, "\",\"networks\":[");

    bool first = true;
    for (int i = 0; i < ap_count; i++) {
        if (strlen((char *)ap_list[i].ssid) == 0) continue;
        off += snprintf(json + off, buf_size - off, "%s{\"ssid\":\"%s\",\"rssi\":%d}",
            first ? "" : ",", (char *)ap_list[i].ssid, ap_list[i].rssi);
        first = false;
        if (off > (int)(buf_size - 120)) break;
    }
    snprintf(json + off, buf_size - off, "]}");

    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    free(json);
    return ESP_OK;
}

static esp_err_t post_hivemq_cert_handler(httpd_req_t *req) {
    if (!s_authenticated) {
        httpd_resp_set_status(req, "401 Unauthorized");
        httpd_resp_send(req, NULL, 0);
        return ESP_OK;
    }

    int total_len = req->content_len;
    if (total_len <= 0 || total_len > 4096) {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_send(req, "Tamanho inválido (máx 4KB)", HTTPD_RESP_USE_STRLEN);
        return ESP_OK;
    }

    char *buf = malloc(total_len + 1);
    if (!buf) return ESP_ERR_NO_MEM;

    int received = 0;
    while (received < total_len) {
        int r = httpd_req_recv(req, buf + received, total_len - received);
        if (r <= 0) {
            free(buf);
            return ESP_FAIL;
        }
        received += r;
    }
    buf[received] = '\0';

    if (strstr(buf, "-----BEGIN ") == NULL) {
        free(buf);
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_send(req, "Arquivo inválido: esperado formato PEM", HTTPD_RESP_USE_STRLEN);
        return ESP_OK;
    }

    esp_err_t err = nvs_storage_save_hivemq_cert(buf, received);
    free(buf);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Certificado CA customizado salvo na NVS (%d bytes).", received);
        httpd_resp_send(req, "OK", HTTPD_RESP_USE_STRLEN);
    } else {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_send(req, "Erro ao gravar na NVS", HTTPD_RESP_USE_STRLEN);
    }
    return ESP_OK;
}

static esp_err_t delete_hivemq_cert_handler(httpd_req_t *req) {
    if (!s_authenticated) return ESP_FAIL;
    nvs_storage_erase_hivemq_cert();
    ESP_LOGI(TAG, "Certificado CA customizado removido da NVS.");
    httpd_resp_send(req, "OK", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t post_save_handler(httpd_req_t *req) {
    if (!s_authenticated) return ESP_FAIL;

    char *buf = malloc(2048);
    if (!buf) return ESP_ERR_NO_MEM;

    int total_len = req->content_len;
    if (total_len >= 2048) total_len = 2047;
    int received = 0;
    while (received < total_len) {
        int r = httpd_req_recv(req, buf + received, total_len - received);
        if (r <= 0) break;
        received += r;
    }
    if (received <= 0) {
        free(buf);
        return ESP_FAIL;
    }
    buf[received] = '\0';

    char mac_str[24] = {0};
    char use_static_str[8] = {0};
    char cloud_prov_str[8] = {0};
    char hivemq_port_str[8] = {0};
    char hivemq_qos_str[8] = {0};
    char hivemq_ret_str[8] = {0};

    get_form_field(buf, "mac", mac_str, sizeof(mac_str));
    get_form_field(buf, "hostname", s_cfg->hostname, sizeof(s_cfg->hostname));
    get_form_field(buf, "ssid", s_cfg->ssid, sizeof(s_cfg->ssid));
    get_form_field(buf, "wifi_pass", s_cfg->wifi_pass, sizeof(s_cfg->wifi_pass));
    get_form_field(buf, "new_user", s_cfg->admin_user, sizeof(s_cfg->admin_user));
    get_form_field(buf, "new_pass", s_cfg->admin_pass, sizeof(s_cfg->admin_pass));
    get_form_field(buf, "mqtt_user", s_cfg->mqtt_user, sizeof(s_cfg->mqtt_user));
    get_form_field(buf, "mqtt_pass", s_cfg->mqtt_pass, sizeof(s_cfg->mqtt_pass));

    // Captura configuração de IP Estático
    s_cfg->use_static_ip = get_form_field(buf, "use_static", use_static_str, sizeof(use_static_str));
    get_form_field(buf, "static_ip", s_cfg->static_ip, sizeof(s_cfg->static_ip));
    get_form_field(buf, "static_gw", s_cfg->static_gw, sizeof(s_cfg->static_gw));
    get_form_field(buf, "static_mask", s_cfg->static_mask, sizeof(s_cfg->static_mask));
    get_form_field(buf, "static_dns", s_cfg->static_dns, sizeof(s_cfg->static_dns));

    // Captura configuração da Ponte Nuvem (HiveMQ Cloud / EMQX Cloud Serverless)
    if (get_form_field(buf, "cloud_provider", cloud_prov_str, sizeof(cloud_prov_str))) {
        s_cfg->cloud_provider = (uint8_t)atoi(cloud_prov_str);
    } else {
        s_cfg->cloud_provider = CLOUD_PROVIDER_NONE;
    }
    s_cfg->hivemq_enabled = (s_cfg->cloud_provider != CLOUD_PROVIDER_NONE);


    get_form_field(buf, "hivemq_host", s_cfg->hivemq_host, sizeof(s_cfg->hivemq_host));
    get_form_field(buf, "hivemq_client_id", s_cfg->hivemq_client_id, sizeof(s_cfg->hivemq_client_id));
    if (get_form_field(buf, "hivemq_port", hivemq_port_str, sizeof(hivemq_port_str)) && atoi(hivemq_port_str) > 0) {
        s_cfg->hivemq_port = (uint16_t)atoi(hivemq_port_str);
    } else {
        s_cfg->hivemq_port = 8883;
    }
    get_form_field(buf, "hivemq_user", s_cfg->hivemq_user, sizeof(s_cfg->hivemq_user));
    get_form_field(buf, "hivemq_pass", s_cfg->hivemq_pass, sizeof(s_cfg->hivemq_pass));

    if (get_form_field(buf, "hivemq_qos", hivemq_qos_str, sizeof(hivemq_qos_str))) {
        int q = atoi(hivemq_qos_str);
        s_cfg->hivemq_qos = (q >= 0 && q <= 2) ? (uint8_t)q : 0;
    } else {
        s_cfg->hivemq_qos = 0;
    }
    s_cfg->hivemq_retain = get_form_field(buf, "hivemq_retain", hivemq_ret_str, sizeof(hivemq_ret_str));

    // Libera a memória somente após ler todos os campos do formulário
    free(buf);

    unsigned int m[6];
    if (sscanf(mac_str, "%x:%x:%x:%x:%x:%x", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]) == 6) {
        for (int i = 0; i < 6; i++) s_cfg->custom_mac[i] = (uint8_t)m[i];
        s_cfg->has_custom_mac = true;
    }

    uint8_t active_mac[6];
    if (s_cfg->has_custom_mac) memcpy(active_mac, s_cfg->custom_mac, 6);
    else esp_wifi_get_mac(WIFI_IF_STA, active_mac);

    if (strlen(s_cfg->hostname) == 0) {
        snprintf(s_cfg->hostname, sizeof(s_cfg->hostname), "ES32-BROKER-%02X:%02X:%02X",
                 active_mac[3], active_mac[4], active_mac[5]);
    }

    if (strlen(s_cfg->hivemq_client_id) == 0) {
        const char *cid_prefix = (s_cfg->cloud_provider == CLOUD_PROVIDER_EMQX) ? "ES32-EMQX-" : "ES32-HMQ-";
        snprintf(s_cfg->hivemq_client_id, sizeof(s_cfg->hivemq_client_id), "%s%02X%02X%02X",
                 cid_prefix, active_mac[3], active_mac[4], active_mac[5]);
    }

    nvs_storage_save(s_cfg);

    // Zera a flag force_ap para garantir boot no modo Station normal
    nvs_handle_t ctrl_handle;
    if (nvs_open("boot_ctrl", NVS_READWRITE, &ctrl_handle) == ESP_OK) {
        nvs_set_u8(ctrl_handle, "force_ap", 0);
        nvs_commit(ctrl_handle);
        nvs_close(ctrl_handle);
    }

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_send(req, "<h2>Salvo! Reiniciando na nova rede...</h2>", HTTPD_RESP_USE_STRLEN);
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
    return ESP_OK;
}

static esp_err_t get_dashboard_handler(httpd_req_t *req) {
    if (!s_authenticated) {
        httpd_resp_set_status(req, "303 See Other");
        httpd_resp_set_hdr(req, "Location", "/");
        httpd_resp_send(req, NULL, 0);
        return ESP_OK;
    }
    httpd_resp_set_type(req, "text/html");
    httpd_resp_send(req, (const char *)dashboard_html_start, dashboard_html_end - dashboard_html_start);
    return ESP_OK;
}

static esp_err_t get_api_status_handler(httpd_req_t *req) {
    if (!s_authenticated) return ESP_FAIL;

    uint8_t mac[6];
    esp_wifi_get_mac(WIFI_IF_STA, mac);

    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ip_info = {0};
    const char *netif_hostname = NULL;
    if (netif) {
        esp_netif_get_ip_info(netif, &ip_info);
        esp_netif_get_hostname(netif, &netif_hostname);
    }

    char active_hostname[32];
    if (netif_hostname && strlen(netif_hostname) > 0) {
        strncpy(active_hostname, netif_hostname, sizeof(active_hostname) - 1);
        active_hostname[sizeof(active_hostname) - 1] = '\0';
    } else if (strlen(s_cfg->hostname) > 0) {
        strncpy(active_hostname, s_cfg->hostname, sizeof(active_hostname) - 1);
        active_hostname[sizeof(active_hostname) - 1] = '\0';
    } else {
        snprintf(active_hostname, sizeof(active_hostname), "ES32-BROKER-%02X:%02X:%02X", mac[3], mac[4], mac[5]);
    }

    uint32_t free_kb = esp_get_free_heap_size() / 1024;
    uint32_t total_kb = heap_caps_get_total_size(MALLOC_CAP_8BIT) / 1024;
    uint32_t used_kb = (total_kb > free_kb) ? (total_kb - free_kb) : 0;

    char json[650];
    snprintf(json, sizeof(json),
         "{\"ip\":\"" IPSTR "\",\"mac\":\"%02X:%02X:%02X:%02X:%02X:%02X\",\"hostname\":\"%s\",\"version\":\"%s\",\"clients\":%d,\"heap_free\":%lu,\"heap_used\":%lu,\"admin_user\":\"%s\",\"admin_pass\":\"%s\",\"mqtt_user\":\"%s\",\"mqtt_pass\":\"%s\",\"cloud_provider\":%u,\"hivemq_enabled\":%s,\"hivemq_connected\":%s,\"hivemq_host\":\"%s\",\"hivemq_client_id\":\"%s\"}",
         IP2STR(&ip_info.ip), mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], active_hostname,
         CURRENT_FW_VERSION, get_active_client_count(), (unsigned long)free_kb, (unsigned long)used_kb,
         s_cfg->admin_user, s_cfg->admin_pass, s_cfg->mqtt_user, s_cfg->mqtt_pass,
         s_cfg->cloud_provider,
         s_cfg->hivemq_enabled ? "true" : "false",
         hivemq_bridge_is_connected() ? "true" : "false",
         s_cfg->hivemq_host,
         s_cfg->hivemq_client_id);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t get_api_logs_handler(httpd_req_t *req) {
    if (!s_authenticated) {
        httpd_resp_set_status(req, "401 Unauthorized");
        httpd_resp_send(req, NULL, 0);
        return ESP_OK;
    }

    uint32_t since_id = 0;
    char query[32];

    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        char val[16];
        if (httpd_query_key_value(query, "since", val, sizeof(val)) == ESP_OK) {
            since_id = (uint32_t)atoi(val);
        }
    }

    char *json = malloc(1400);
    if (!json) return ESP_ERR_NO_MEM;
    int off = snprintf(json, 1400, "{\"logs\":[");

    if (xSemaphoreTake(s_log_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        bool first = true;
        uint32_t start = (s_log_counter > MAX_LOG_LINES) ? (s_log_counter - MAX_LOG_LINES + 1) : 1;
        for (uint32_t id = start; id <= s_log_counter; id++) {
            if (id <= since_id) continue;
            int idx = (id - 1) % MAX_LOG_LINES;
            if (s_log_ring[idx].id == 0) continue;
            off += snprintf(json + off, 1400 - off,
                "%s{\"id\":%lu,\"client\":\"%s\",\"topic\":\"%s\",\"payload\":\"%s\"}",
                first ? "" : ",", (unsigned long)s_log_ring[idx].id,
                s_log_ring[idx].client, s_log_ring[idx].topic, s_log_ring[idx].payload);
            first = false;
            if (off > 1200) break;
        }
        xSemaphoreGive(s_log_mutex);
    }

    snprintf(json + off, 1400 - off, "]}");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    free(json);
    return ESP_OK;
}

static esp_err_t post_api_logs_toggle_handler(httpd_req_t *req) {
    if (!s_authenticated) {
        httpd_resp_set_status(req, "401 Unauthorized");
        httpd_resp_send(req, NULL, 0);
        return ESP_OK;
    }

    char buf[32] = {0};
    int ret = httpd_req_recv(req, buf, sizeof(buf) - 1);
    if (ret > 0) {
        buf[ret] = '\0';
        char state[8] = {0};
        if (get_form_field(buf, "enabled", state, sizeof(state))) {
            s_log_enabled = (strcmp(state, "1") == 0);
            if (!s_log_enabled && s_log_mutex && xSemaphoreTake(s_log_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
                memset(s_log_ring, 0, sizeof(s_log_ring));
                s_log_counter = 0;
                xSemaphoreGive(s_log_mutex);
            }
        }
    }

    httpd_resp_send(req, "OK", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static bool mqtt_local_publish(const char *user, const char *pass, const char *topic, const char *payload) {
    int sock = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (sock < 0) return false;
    struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_in dest_addr = {
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
        .sin_family = AF_INET,
        .sin_port = htons(1883)
    };
    if (connect(sock, (struct sockaddr *)&dest_addr, sizeof(dest_addr)) != 0) {
        close(sock);
        return false;
    }
    uint8_t pkt[256];
    const char *cid = "painel_web";
    uint16_t cid_len = strlen(cid);
    uint16_t u_len = strlen(user);
    uint16_t p_len = strlen(pass);
    uint8_t flags = 0x02;
    if (u_len > 0) flags |= 0x80;
    if (p_len > 0) flags |= 0x40;
    uint32_t rem_len = 10 + (2 + cid_len) + (u_len > 0 ? 2 + u_len : 0) + (p_len > 0 ? 2 + p_len : 0);
    if (rem_len + 2 > sizeof(pkt)) { close(sock); return false; }
    int idx = 0;
    pkt[idx++] = 0x10;
    pkt[idx++] = (uint8_t)rem_len;
    pkt[idx++] = 0x00; pkt[idx++] = 0x04;
    memcpy(&pkt[idx], "MQTT", 4); idx += 4;
    pkt[idx++] = 0x04;
    pkt[idx++] = flags;
    pkt[idx++] = 0x00; pkt[idx++] = 0x0A;
    pkt[idx++] = cid_len >> 8; pkt[idx++] = cid_len & 0xFF;
    memcpy(&pkt[idx], cid, cid_len); idx += cid_len;
    if (u_len > 0) {
        pkt[idx++] = u_len >> 8; pkt[idx++] = u_len & 0xFF;
        memcpy(&pkt[idx], user, u_len); idx += u_len;
    }
    if (p_len > 0) {
        pkt[idx++] = p_len >> 8; pkt[idx++] = p_len & 0xFF;
        memcpy(&pkt[idx], pass, p_len); idx += p_len;
    }
    send(sock, pkt, idx, 0);
    uint8_t connack[4] = {0};
    if (recv(sock, connack, 4, 0) < 4 || connack[0] != 0x20 || connack[3] != 0x00) {
        close(sock);
        return false;
    }
    uint16_t t_len = strlen(topic);
    uint16_t pay_len = strlen(payload);
    uint32_t pub_rem = 2 + t_len + pay_len;
    idx = 0;
    pkt[idx++] = 0x30;
    if (pub_rem < 128) {
        pkt[idx++] = (uint8_t)pub_rem;
    } else {
        pkt[idx++] = (pub_rem % 128) | 0x80;
        pkt[idx++] = pub_rem / 128;
    }
    if (idx + 2 + t_len + pay_len + 2 > sizeof(pkt)) { close(sock); return false; }
    pkt[idx++] = t_len >> 8; pkt[idx++] = t_len & 0xFF;
    memcpy(&pkt[idx], topic, t_len); idx += t_len;
    memcpy(&pkt[idx], payload, pay_len); idx += pay_len;
    pkt[idx++] = 0xE0;
    pkt[idx++] = 0x00;
    send(sock, pkt, idx, 0);
    vTaskDelay(pdMS_TO_TICKS(30));
    close(sock);
    return true;
}

static esp_err_t post_api_publish_handler(httpd_req_t *req) {
    if (!s_authenticated) return ESP_FAIL;
    char buf[512] = {0};
    int ret = httpd_req_recv(req, buf, sizeof(buf) - 1);
    if (ret <= 0) return ESP_FAIL;
    buf[ret] = '\0';
    char topic[64] = {0};
    char payload[128] = {0};
    get_form_field(buf, "topic", topic, sizeof(topic));
    get_form_field(buf, "payload", payload, sizeof(payload));
    int j = 0;
    for (int i = 0; topic[i] != '\0'; i++) {
        if ((unsigned char)topic[i] > 0x20) {
            topic[j++] = topic[i];
        }
    }
    topic[j] = '\0';
    if (strlen(topic) == 0) {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_send(req, "Tópico vazio", HTTPD_RESP_USE_STRLEN);
        return ESP_OK;
    }
    if (mqtt_local_publish(s_cfg->mqtt_user, s_cfg->mqtt_pass, topic, payload)) {
        httpd_resp_send(req, "OK", HTTPD_RESP_USE_STRLEN);
    } else {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_send(req, "Falha ao publicar", HTTPD_RESP_USE_STRLEN);
    }
    return ESP_OK;
}

static esp_err_t post_api_web_auth_handler(httpd_req_t *req) {
    if (!s_authenticated) return ESP_FAIL;
    char buf[256];
    int ret = httpd_req_recv(req, buf, sizeof(buf) - 1);
    if (ret <= 0) return ESP_FAIL;
    buf[ret] = '\0';
    get_form_field(buf, "admin_user", s_cfg->admin_user, sizeof(s_cfg->admin_user));
    get_form_field(buf, "admin_pass", s_cfg->admin_pass, sizeof(s_cfg->admin_pass));
    nvs_storage_save(s_cfg);
    httpd_resp_send(req, "OK", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t post_api_reset_handler(httpd_req_t *req) {
    if (!s_authenticated) return ESP_FAIL;
    httpd_resp_send(req, "OK", HTTPD_RESP_USE_STRLEN);
    nvs_storage_erase();
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
    return ESP_OK;
}

static esp_err_t post_api_restart_handler(httpd_req_t *req) {
    if (!s_authenticated) return ESP_FAIL;
    httpd_resp_send(req, "OK", HTTPD_RESP_USE_STRLEN);
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
    return ESP_OK;
}

static esp_err_t post_api_reconfig_handler(httpd_req_t *req) {
    if (!s_authenticated) return ESP_FAIL;

    nvs_handle_t handle;
    if (nvs_open("boot_ctrl", NVS_READWRITE, &handle) == ESP_OK) {
        nvs_set_u8(handle, "force_ap", 1);
        nvs_commit(handle);
        nvs_close(handle);
    }

    httpd_resp_send(req, "OK", HTTPD_RESP_USE_STRLEN);
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
    return ESP_OK;
}

static esp_err_t post_ota_upload_handler(httpd_req_t *req) {
    if (!s_authenticated) return ESP_FAIL;
    esp_ota_handle_t ota_handle = 0;
    const esp_partition_t *update_partition = esp_ota_get_next_update_partition(NULL);
    if (!update_partition) {
        httpd_resp_send(req, "Erro: Partição OTA não encontrada.", HTTPD_RESP_USE_STRLEN);
        return ESP_FAIL;
    }
    if (esp_ota_begin(update_partition, OTA_WITH_SEQUENTIAL_WRITES, &ota_handle) != ESP_OK) {
        httpd_resp_send(req, "Erro ao iniciar gravação OTA.", HTTPD_RESP_USE_STRLEN);
        return ESP_FAIL;
    }
    char *buf = malloc(1024);
    int remaining = req->content_len;
    while (remaining > 0) {
        int recv_len = httpd_req_recv(req, buf, remaining < 1024 ? remaining : 1024);
        if (recv_len <= 0) {
            free(buf);
            esp_ota_abort(ota_handle);
            return ESP_FAIL;
        }
        esp_ota_write(ota_handle, buf, recv_len);
        remaining -= recv_len;
    }
    free(buf);
    if (esp_ota_end(ota_handle) == ESP_OK && esp_ota_set_boot_partition(update_partition) == ESP_OK) {
        httpd_resp_send(req, "Firmware atualizado com sucesso! Reiniciando...", HTTPD_RESP_USE_STRLEN);
        vTaskDelay(pdMS_TO_TICKS(1500));
        esp_restart();
    } else {
        httpd_resp_send(req, "Falha na validação do arquivo .bin.", HTTPD_RESP_USE_STRLEN);
    }
    return ESP_OK;
}

static void task_ota_url(void *param) {
    char *url = (char *)param;
    s_ota_progress = 0;
    s_ota_status = 0;
    esp_http_client_config_t http_cfg = {
        .url = url,
        .timeout_ms = 10000,
        .keep_alive_enable = true,
    };
    esp_https_ota_config_t ota_cfg = {
        .http_config = &http_cfg,
    };
    esp_https_ota_handle_t https_ota_handle = NULL;
    if (esp_https_ota_begin(&ota_cfg, &https_ota_handle) != ESP_OK) {
        ESP_LOGE(TAG, "Falha ao conectar na URL OTA.");
        s_ota_status = -1;
        free(url);
        vTaskDelete(NULL);
        return;
    }
    int total_size = esp_https_ota_get_image_size(https_ota_handle);
    esp_err_t err;
    while ((err = esp_https_ota_perform(https_ota_handle)) == ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
        int read_len = esp_https_ota_get_image_len_read(https_ota_handle);
        if (total_size > 0) {
            s_ota_progress = (read_len * 100) / total_size;
            if (s_ota_progress > 99) s_ota_progress = 99;
        }
    }
    if (err == ESP_OK && esp_https_ota_finish(https_ota_handle) == ESP_OK) {
        s_ota_progress = 100;
        ESP_LOGI(TAG, "OTA via URL concluído (100%%)! Reiniciando...");
        vTaskDelay(pdMS_TO_TICKS(1500));
        esp_restart();
    } else {
        ESP_LOGE(TAG, "Falha durante o download OTA.");
        esp_https_ota_abort(https_ota_handle);
        s_ota_status = -1;
    }
    free(url);
    vTaskDelete(NULL);
}

static esp_err_t post_ota_url_handler(httpd_req_t *req) {
    if (!s_authenticated) return ESP_FAIL;
    char *url = malloc(256);
    int ret = httpd_req_recv(req, url, 255);
    if (ret <= 0) {
        free(url);
        return ESP_FAIL;
    }
    url[ret] = '\0';
    s_ota_progress = 0;
    s_ota_status = 0;
    xTaskCreate(task_ota_url, "OtaUrlTask", 8192, url, 5, NULL);
    httpd_resp_send(req, "OK", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t get_ota_progress_handler(httpd_req_t *req) {
    if (!s_authenticated) return ESP_FAIL;
    char json[64];
    snprintf(json, sizeof(json), "{\"progress\":%d,\"status\":%d}", s_ota_progress, s_ota_status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

void web_server_start(app_config_t *current_config, bool is_sta_mode) {
    s_cfg = current_config;
    s_is_sta_mode = is_sta_mode;
    s_authenticated = false;
    if (!s_log_mutex) s_log_mutex = xSemaphoreCreateMutex();
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192;
    config.max_uri_handlers = 20;
    httpd_handle_t server = NULL;
    if (httpd_start(&server, &config) == ESP_OK) {
        httpd_uri_t uris[] = {
            { .uri = "/",                 .method = HTTP_GET,    .handler = get_login_handler },
            { .uri = "/login",            .method = HTTP_POST,   .handler = post_login_handler },
            { .uri = "/logout",           .method = HTTP_GET,    .handler = get_logout_handler },
            { .uri = "/config",           .method = HTTP_GET,    .handler = get_config_handler },
            { .uri = "/api/info",         .method = HTTP_GET,    .handler = get_api_info_handler },
            { .uri = "/api/hivemq-cert",  .method = HTTP_POST,   .handler = post_hivemq_cert_handler },
            { .uri = "/api/hivemq-cert",  .method = HTTP_DELETE, .handler = delete_hivemq_cert_handler },
            { .uri = "/save",             .method = HTTP_POST,   .handler = post_save_handler },
            { .uri = "/dashboard",        .method = HTTP_GET,    .handler = get_dashboard_handler },
            { .uri = "/api/status",       .method = HTTP_GET,    .handler = get_api_status_handler },
            { .uri = "/api/logs",         .method = HTTP_GET,    .handler = get_api_logs_handler },
            { .uri = "/api/logs/toggle",  .method = HTTP_POST,   .handler = post_api_logs_toggle_handler },
            { .uri = "/api/web-auth",     .method = HTTP_POST,   .handler = post_api_web_auth_handler },
            { .uri = "/api/reset",        .method = HTTP_POST,   .handler = post_api_reset_handler },
            { .uri = "/api/publish",      .method = HTTP_POST,   .handler = post_api_publish_handler },
            { .uri = "/api/reconfig",     .method = HTTP_POST,   .handler = post_api_reconfig_handler },
            { .uri = "/api/restart",      .method = HTTP_POST,   .handler = post_api_restart_handler },
            { .uri = "/api/ota/upload",   .method = HTTP_POST,   .handler = post_ota_upload_handler },
            { .uri = "/api/ota/url",      .method = HTTP_POST,   .handler = post_ota_url_handler },
            { .uri = "/api/ota/progress", .method = HTTP_GET,    .handler = get_ota_progress_handler }
        };
        for (int i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
            httpd_register_uri_handler(server, &uris[i]);
        }
    }
}