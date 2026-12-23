#include "hivemq_bridge.h"
#include "mqtt_client.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "lwip/sockets.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "esp_timer.h"

#define ECHO_HISTORY_SIZE 6

typedef struct {
    char topic[128];
    char payload[128];
    int64_t time_us;
} echo_entry_t;

static echo_entry_t s_echo_hist[ECHO_HISTORY_SIZE] = {0};
static int s_echo_idx = 0;

static const char *TAG = "HIVEMQ_BRIDGE";
static esp_mqtt_client_handle_t s_client = NULL;
static const app_config_t *s_cfg = NULL;
static volatile bool s_connected = false;
static char *s_custom_cert = NULL;

static void inject_into_local_broker(const char *topic, int topic_len, const char *payload, int pay_len) {
    if (!s_cfg || topic_len <= 0) return;

    int sock = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (sock < 0) return;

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
        return;
    }

    uint8_t pkt[512];
    const char *cid = "hivemq_bridge";
    uint16_t cid_len = strlen(cid);
    uint16_t u_len = strlen(s_cfg->mqtt_user);
    uint16_t p_len = strlen(s_cfg->mqtt_pass);

    uint8_t flags = 0x02;
    if (u_len > 0) flags |= 0x80;
    if (p_len > 0) flags |= 0x40;

    uint32_t rem_len = 10 + (2 + cid_len) + (u_len > 0 ? 2 + u_len : 0) + (p_len > 0 ? 2 + p_len : 0);
    if (rem_len + 2 > sizeof(pkt)) { close(sock); return; }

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
        memcpy(&pkt[idx], s_cfg->mqtt_user, u_len); idx += u_len;
    }
    if (p_len > 0) {
        pkt[idx++] = p_len >> 8; pkt[idx++] = p_len & 0xFF;
        memcpy(&pkt[idx], s_cfg->mqtt_pass, p_len); idx += p_len;
    }

    send(sock, pkt, idx, 0);
    uint8_t connack[4] = {0};
    if (recv(sock, connack, 4, 0) < 4 || connack[0] != 0x20 || connack[3] != 0x00) {
        close(sock);
        return;
    }

    uint32_t pub_rem = 2 + topic_len + pay_len;
    idx = 0;
    pkt[idx++] = 0x30;
    if (pub_rem < 128) {
        pkt[idx++] = (uint8_t)pub_rem;
    } else if (pub_rem < 16384) {
        pkt[idx++] = (pub_rem % 128) | 0x80;
        pkt[idx++] = pub_rem / 128;
    } else {
        close(sock);
        return;
    }

    if (idx + 2 + topic_len + pay_len + 2 > (int)sizeof(pkt)) {
        close(sock);
        return;
    }

    pkt[idx++] = topic_len >> 8; pkt[idx++] = topic_len & 0xFF;
    memcpy(&pkt[idx], topic, topic_len); idx += topic_len;
    if (pay_len > 0 && payload != NULL) {
        memcpy(&pkt[idx], payload, pay_len); idx += pay_len;
    }
    pkt[idx++] = 0xE0;
    pkt[idx++] = 0x00;

    send(sock, pkt, idx, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    close(sock);
}

static const char *get_provider_name(void) {
    if (s_cfg && s_cfg->cloud_provider == CLOUD_PROVIDER_EMQX) {
        return "EMQX Cloud Serverless";
    }
    return "HiveMQ Cloud";
}

static void mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data) {
    esp_mqtt_event_handle_t event = event_data;

    switch ((esp_mqtt_event_id_t)event_id) {
        case MQTT_EVENT_CONNECTED:
            s_connected = true;
            ESP_LOGI(TAG, "Conectado ao %s!", get_provider_name());
            esp_mqtt_client_subscribe(s_client, "#", 0);
            break;

        case MQTT_EVENT_DISCONNECTED:
            s_connected = false;
            ESP_LOGW(TAG, "Desconectado do %s. Tentando reconectar...", get_provider_name());
            break;

        case MQTT_EVENT_DATA:
            if (event->topic_len > 0 && event->data_len >= 0) {
                int64_t now = esp_timer_get_time();
                bool is_echo = false;

                for (int i = 0; i < ECHO_HISTORY_SIZE; i++) {
                    if ((now - s_echo_hist[i].time_us) < 1500000 &&
                        event->topic_len == (int)strlen(s_echo_hist[i].topic) &&
                        strncmp(event->topic, s_echo_hist[i].topic, event->topic_len) == 0 &&
                        event->data_len == (int)strlen(s_echo_hist[i].payload) &&
                        strncmp(event->data, s_echo_hist[i].payload, event->data_len) == 0) {
                        is_echo = true;
                        break;
                    }
                }

                if (is_echo) {
                    ESP_LOGD(TAG, "Eco ignorado: %.*s", event->topic_len, event->topic);
                    break;
                }

                inject_into_local_broker(event->topic, event->topic_len, event->data, event->data_len);
            }
            break;

        case MQTT_EVENT_ERROR:
            ESP_LOGE(TAG, "Erro na conexão TLS/MQTT com o %s.", get_provider_name());
            break;

        default:
            break;
    }
}

void hivemq_bridge_start(const app_config_t *config) {
    s_cfg = config;
    if (!config || config->cloud_provider == CLOUD_PROVIDER_NONE || strlen(config->hivemq_host) == 0) {
        ESP_LOGI(TAG, "Integração Nuvem desativada.");
        return;
    }

    char broker_uri[160];
    snprintf(broker_uri, sizeof(broker_uri), "mqtts://%s:%u",
             config->hivemq_host, config->hivemq_port > 0 ? config->hivemq_port : 8883);

    if (s_custom_cert) {
        free(s_custom_cert);
        s_custom_cert = NULL;
    }
    s_custom_cert = nvs_storage_load_hivemq_cert();

    esp_mqtt_client_config_t mqtt_cfg = {
        .broker.address.uri = broker_uri,
        .credentials.username = config->hivemq_user,
        .credentials.authentication.password = config->hivemq_pass,
        .credentials.client_id = config->hivemq_client_id,
        .session.keepalive = 60,
        .outbox.limit = 4096,
    };

    if (s_custom_cert != NULL) {
        ESP_LOGI(TAG, "Usando certificado CA customizado carregado da NVS.");
        mqtt_cfg.broker.verification.certificate = s_custom_cert;
    } else {
        ESP_LOGI(TAG, "Usando bundle de certificados raiz padrão (ESP CRT Bundle).");
        mqtt_cfg.broker.verification.crt_bundle_attach = esp_crt_bundle_attach;
    }

    s_client = esp_mqtt_client_init(&mqtt_cfg);
    if (s_client) {
        esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
        esp_mqtt_client_start(s_client);
        ESP_LOGI(TAG, "Iniciando ponte (%s) com %s", get_provider_name(), broker_uri);
    }
}

void hivemq_bridge_publish_from_local(const char *client_id, const char *topic, const char *data, int len) {
    if (!s_connected || !s_client || !topic) return;

    if (client_id && strcmp(client_id, "hivemq_bridge") == 0) {
        return;
    }

    char clean_topic[128];
    int j = 0;
    for (int i = 0; topic[i] != '\0' && j < (int)(sizeof(clean_topic) - 1); i++) {
        if ((unsigned char)topic[i] > 0x20) {
            clean_topic[j++] = topic[i];
        } else {
            break;
        }
    }
    clean_topic[j] = '\0';

    if (j == 0) return;

    int qos = (s_cfg && s_cfg->hivemq_qos <= 2) ? s_cfg->hivemq_qos : 0;
    int retain = (s_cfg && s_cfg->hivemq_retain) ? 1 : 0;

    ESP_LOGI(TAG, "Replicando para %s (QoS %d, Retain %d) -> Tópico: '%s' | Payload: '%.*s'",
             get_provider_name(), qos, retain, clean_topic, len > 0 ? len : 0, data ? data : "");

    // Registra no histórico circular para filtrar eco mesmo em envios em rajada
    echo_entry_t *entry = &s_echo_hist[s_echo_idx];
    strncpy(entry->topic, clean_topic, sizeof(entry->topic) - 1);
    entry->topic[sizeof(entry->topic) - 1] = '\0';

    int copy_len = (len > 0 && data != NULL) ? (len < (int)sizeof(entry->payload) - 1 ? len : (int)sizeof(entry->payload) - 1) : 0;
    if (copy_len > 0) memcpy(entry->payload, data, copy_len);
    entry->payload[copy_len] = '\0';
    entry->time_us = esp_timer_get_time();

    s_echo_idx = (s_echo_idx + 1) % ECHO_HISTORY_SIZE;

    esp_mqtt_client_publish(s_client, clean_topic, data ? data : "", len, qos, retain);
}

bool hivemq_bridge_is_connected(void) {
    return s_connected;
}
