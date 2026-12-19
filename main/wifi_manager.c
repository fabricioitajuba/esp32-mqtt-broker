#include "wifi_manager.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_wifi.h"
#include "esp_mac.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "lwip/ip4_addr.h"
#include <string.h>
#include <stdio.h>

static const char *TAG = "WIFI_MGR";
static EventGroupHandle_t s_wifi_event_group;
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1

static int s_retry_num = 0;
#define MAX_RETRY 5

static void event_handler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data) {
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t* disconn = (wifi_event_sta_disconnected_t*) event_data;
        if (s_retry_num < MAX_RETRY) {
            esp_wifi_connect();
            s_retry_num++;
            ESP_LOGW(TAG, "Tentando reconectar ao Wi-Fi (%d/%d)... Motivo: %d",
                     s_retry_num, MAX_RETRY, disconn ? disconn->reason : -1);
        } else {
            ESP_LOGE(TAG, "Falha definitiva no Wi-Fi. Ultimo motivo: %d", disconn ? disconn->reason : -1);
            xEventGroupSetBits(s_wifi_event_group, WIFI_FAIL_BIT);
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t* event = (ip_event_got_ip_t*) event_data;
        ESP_LOGI(TAG, "Conectado! IP do Broker MQTT: " IPSTR, IP2STR(&event->ip_info.ip));

        printf("\n==================================================\n");
        printf(" [WIFI] CONECTADO COM SUCESSO!\n");
        printf(" [WIFI] IP do Broker MQTT: http://" IPSTR "\n", IP2STR(&event->ip_info.ip));
        printf(" [WIFI] Gateway: " IPSTR " | Mascara: " IPSTR "\n",
               IP2STR(&event->ip_info.gw), IP2STR(&event->ip_info.netmask));
        printf("==================================================\n\n");
        fflush(stdout);

        s_retry_num = 0;
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
    }
}

void wifi_manager_start_ap_config(void) {
    esp_netif_t *ap_netif = esp_netif_create_default_wifi_ap();
    esp_netif_create_default_wifi_sta(); // Necessário para permitir o scan de redes

    // Configura o IP estático 192.168.7.1 no modo AP
    esp_netif_dhcps_stop(ap_netif);
    esp_netif_ip_info_t ip_info;
    IP4_ADDR(&ip_info.ip, 192, 168, 7, 1);
    IP4_ADDR(&ip_info.gw, 192, 168, 7, 1);
    IP4_ADDR(&ip_info.netmask, 255, 255, 255, 0);
    esp_netif_set_ip_info(ap_netif, &ip_info);
    esp_netif_dhcps_start(ap_netif);

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    // Lê os últimos 3 bytes do MAC para montar "Broker mqtt XX:YY:ZZ"
    uint8_t mac[6];
    esp_wifi_get_mac(WIFI_IF_AP, mac);
    char ssid_ap[32];
    snprintf(ssid_ap, sizeof(ssid_ap), "Broker mqtt %02X:%02X:%02X", mac[3], mac[4], mac[5]);

    wifi_config_t wifi_config = {
        .ap = {
            .max_connection = 4,
            .authmode = WIFI_AUTH_OPEN
        },
    };
    strcpy((char *)wifi_config.ap.ssid, ssid_ap);
    wifi_config.ap.ssid_len = strlen(ssid_ap);

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "Modo Configuracao AP ativo! Rede: '%s' | Acesse http://192.168.7.1", ssid_ap);

    // Destaque visual no Monitor Serial (Modo AP Config)
    printf("\n==================================================\n");
    printf(" [WIFI AP] MODO DE CONFIGURACAO ATIVO!\n");
    printf(" [WIFI AP] Rede Wi-Fi: %s\n", ssid_ap);
    printf(" [WIFI AP] Painel Config: http://192.168.7.1");
    printf("\n==================================================\n\n");
    fflush(stdout);
}

bool wifi_manager_start_sta(const app_config_t *config) {
    s_wifi_event_group = xEventGroupCreate();
    esp_netif_t *sta_netif = esp_netif_create_default_wifi_sta();

    // Configura IP Estático se habilitado pelo usuário
    if (config->use_static_ip && strlen(config->static_ip) > 0) {
        esp_netif_ip_info_t ip_info = {0};
        if (esp_netif_str_to_ip4(config->static_ip, &ip_info.ip) == ESP_OK &&
            esp_netif_str_to_ip4(config->static_gw, &ip_info.gw) == ESP_OK &&
            esp_netif_str_to_ip4(config->static_mask, &ip_info.netmask) == ESP_OK) {

            esp_netif_dhcpc_stop(sta_netif);
            esp_netif_set_ip_info(sta_netif, &ip_info);

            // Configura DNS (necessário caso use OTA via URL externa)
            const char *dns_str = (strlen(config->static_dns) > 0) ? config->static_dns : "8.8.8.8";
            esp_netif_dns_info_t dns_info = {0};
            if (esp_netif_str_to_ip4(dns_str, &dns_info.ip.u_addr.ip4) == ESP_OK) {
                dns_info.ip.type = ESP_IPADDR_TYPE_V4;
                esp_netif_set_dns_info(sta_netif, ESP_NETIF_DNS_MAIN, &dns_info);
            }
            ESP_LOGI(TAG, "IP Estatico configurado: %s (GW: %s | Mask: %s)",
                     config->static_ip, config->static_gw, config->static_mask);
        } else {
            ESP_LOGE(TAG, "IP Estatico invalido na NVS. Usando DHCP automatico.");
        }
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    // Aplica o MAC customizado antes de iniciar o Wi-Fi
    if (config->has_custom_mac) {
        esp_err_t mac_err = esp_wifi_set_mac(WIFI_IF_STA, config->custom_mac);
        if (mac_err == ESP_OK) {
            ESP_LOGI(TAG, "MAC customizado aplicado: %02X:%02X:%02X:%02X:%02X:%02X",
                     config->custom_mac[0], config->custom_mac[1], config->custom_mac[2],
                     config->custom_mac[3], config->custom_mac[4], config->custom_mac[5]);
        } else {
            ESP_LOGE(TAG, "Falha ao aplicar MAC customizado (usando padrao de fabrica).");
        }
    }

    // Define o hostname (configurado pelo usuário ou padrão ES32-BROKER-XX:YY:ZZ)
    char hostname[32] = {0};
    if (strlen(config->hostname) > 0) {
        strncpy(hostname, config->hostname, sizeof(hostname) - 1);
    } else {
        uint8_t mac[6];
        ESP_ERROR_CHECK(esp_wifi_get_mac(WIFI_IF_STA, mac));
        snprintf(hostname, sizeof(hostname), "ES32-BROKER-%02X:%02X:%02X", mac[3], mac[4], mac[5]);
    }

    esp_err_t host_err = esp_netif_set_hostname(sta_netif, hostname);
    if (host_err == ESP_OK) {
        ESP_LOGI(TAG, "Hostname na rede definido como: %s", hostname);
    } else {
        ESP_LOGE(TAG, "Falha ao definir hostname: %s", esp_err_to_name(host_err));
    }

    esp_event_handler_instance_t instance_any_id;
    esp_event_handler_instance_t instance_got_ip;
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &event_handler, NULL, &instance_any_id));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &event_handler, NULL, &instance_got_ip));

    wifi_config_t wifi_config = {0};
    strncpy((char *)wifi_config.sta.ssid, config->ssid, sizeof(wifi_config.sta.ssid) - 1);
    strncpy((char *)wifi_config.sta.password, config->wifi_pass, sizeof(wifi_config.sta.password) - 1);
    wifi_config.sta.threshold.authmode = (strlen(config->wifi_pass) > 0) ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wifi_config.sta.pmf_cfg.capable = true;
    wifi_config.sta.pmf_cfg.required = false;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "Conectando na rede '%s' (tam senha: %d)...", config->ssid, (int)strlen(config->wifi_pass));

    EventBits_t bits = xEventGroupWaitBits(s_wifi_event_group,
            WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
            pdFALSE, pdFALSE, portMAX_DELAY);

    return (bits & WIFI_CONNECTED_BIT) != 0;
}
