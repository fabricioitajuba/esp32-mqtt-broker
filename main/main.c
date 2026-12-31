#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "mosq_broker.h"
#include "nvs.h"

#include "nvs_storage.h"
#include "wifi_manager.h"
#include "web_server.h"
#include "hivemq_bridge.h"

static const char *TAG = "MAIN";
#define LED_STATUS_GPIO  GPIO_NUM_2 // LED azul interno da placa DevKit

#define FAST_BOOT_WINDOW_MS      5000
#define FAST_BOOT_AP_THRESHOLD   5   // Entra em AP ao ultrapassar 5 ciclos rápidos (6º boot)

static app_config_t app_cfg;

// Estados possíveis para o LED de status
typedef enum {
    LED_STATE_OFF = 0,
    LED_STATE_CONFIG_AP,    // Pisca a cada 3 segundos
    LED_STATE_CONNECTED_3X, // Pisca 3 vezes a 0,5 Hz (1s ON, 1s OFF)
    LED_STATE_MQTT_IDLE     // Apagado, aguardando pulsos rápidos de tráfego MQTT
} led_state_t;

static volatile led_state_t s_led_state = LED_STATE_OFF;
static TaskHandle_t s_led_task_handle = NULL;

// Tarefa dedicada do FreeRTOS para controlar o LED sem bloquear o sistema
void tarefa_led_status(void *parametro) {
    gpio_reset_pin(LED_STATUS_GPIO);
    gpio_set_direction(LED_STATUS_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_level(LED_STATUS_GPIO, 0);

    while (1) {
        switch (s_led_state) {
            case LED_STATE_CONFIG_AP:
                gpio_set_level(LED_STATUS_GPIO, 1);
                vTaskDelay(pdMS_TO_TICKS(150));
                gpio_set_level(LED_STATUS_GPIO, 0);
                vTaskDelay(pdMS_TO_TICKS(2850));
                break;

            case LED_STATE_CONNECTED_3X:
                for (int i = 0; i < 3; i++) {
                    gpio_set_level(LED_STATUS_GPIO, 1);
                    vTaskDelay(pdMS_TO_TICKS(1000));
                    gpio_set_level(LED_STATUS_GPIO, 0);
                    vTaskDelay(pdMS_TO_TICKS(1000));
                }
                s_led_state = LED_STATE_MQTT_IDLE;
                break;

            case LED_STATE_MQTT_IDLE:
                if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500)) > 0) {
                    gpio_set_level(LED_STATUS_GPIO, 1);
                    vTaskDelay(pdMS_TO_TICKS(50));
                    gpio_set_level(LED_STATUS_GPIO, 0);
                    vTaskDelay(pdMS_TO_TICKS(30));
                }
                break;

            default:
                gpio_set_level(LED_STATUS_GPIO, 0);
                vTaskDelay(pdMS_TO_TICKS(200));
                break;
        }
    }
}

// Callback de autenticação MQTT
static int mqtt_auth_callback(const char *client_id, const char *username, const char *password, int password_len) {
    if (username == NULL || password == NULL) {
        ESP_LOGW(TAG, "Conexão MQTT recusada (cliente '%s' sem credenciais).", client_id ? client_id : "desconhecido");
        return 1;
    }

    if (strcmp(username, app_cfg.mqtt_user) == 0 &&
        (int)strlen(app_cfg.mqtt_pass) == password_len &&
        strncmp(password, app_cfg.mqtt_pass, password_len) == 0) {
        ESP_LOGI(TAG, "Cliente MQTT '%s' autenticado!", client_id ? client_id : "sem_id");
        return 0;
    }

    ESP_LOGW(TAG, "Conexão MQTT recusada: credenciais inválidas.");
    return 1;
}

// Callback chamado pelo Mosquitto sempre que uma mensagem é publicada/transmitida
static void mqtt_message_callback(char *client_id, char *topic, char *data, int len, int qos, int retain) {
    if (s_led_task_handle != NULL && s_led_state == LED_STATE_MQTT_IDLE) {
        xTaskNotifyGive(s_led_task_handle);
    }
    web_server_push_mqtt_log(client_id, topic, data, len);
    
    // Replicação automática para o HiveMQ Cloud
    hivemq_bridge_publish_from_local(client_id, topic, data, len);
}

// Tarefa do Broker MQTT Mosquitto
void tarefa_broker_mqtt(void *parametro) {
    ESP_LOGI(TAG, "Iniciando Broker MQTT Mosquitto na porta 1883...");
    struct mosq_broker_config config = {
        .host = "0.0.0.0",
        .port = 1883,
        .tls_cfg = NULL,
        .handle_connect_cb = mqtt_auth_callback,
        .handle_message_cb = mqtt_message_callback
    };
    mosq_broker_run(&config);
    vTaskDelete(NULL);
}

static bool avaliar_e_armar_ap_por_ciclos(void) {
    nvs_handle_t handle;
    if (nvs_open("boot_ctrl", NVS_READWRITE, &handle) != ESP_OK) {
        return false;
    }

    uint8_t boot_cnt = 0;
    nvs_get_u8(handle, "boot_cnt", &boot_cnt);

    bool entrar_ap_por_ciclo = (boot_cnt >= FAST_BOOT_AP_THRESHOLD);
    if (entrar_ap_por_ciclo) {
        ESP_LOGW(TAG, "Detectados %u desligamentos rápidos (<5s). Entrando em Modo AP sem apagar config.",
                 (unsigned)boot_cnt);
        boot_cnt = 0; // Evita prender em AP após o próximo boot normal
    } else {
        boot_cnt++;
    }

    nvs_set_u8(handle, "boot_cnt", boot_cnt);
    nvs_commit(handle);
    nvs_close(handle);
    return entrar_ap_por_ciclo;
}

static void tarefa_confirmar_boot_normal(void *parametro) {
    (void)parametro;
    vTaskDelay(pdMS_TO_TICKS(FAST_BOOT_WINDOW_MS));

    nvs_handle_t handle;
    if (nvs_open("boot_ctrl", NVS_READWRITE, &handle) == ESP_OK) {
        nvs_set_u8(handle, "boot_cnt", 0);
        nvs_commit(handle);
        nvs_close(handle);
        ESP_LOGI(TAG, "Janela de %d ms concluída: contador de boot rápido zerado.", FAST_BOOT_WINDOW_MS);
    }
    vTaskDelete(NULL);
}

void app_main(void) {
    
    ESP_ERROR_CHECK(nvs_storage_init());

    bool force_ap_mode = avaliar_e_armar_ap_por_ciclos();
    xTaskCreate(tarefa_confirmar_boot_normal, "BootConfirm", 2048, NULL, 1, NULL);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    xTaskCreate(tarefa_led_status, "LedStatus", 1024, NULL, 2, &s_led_task_handle);

    nvs_storage_load(&app_cfg);

    // Verifica se o usuário solicitou entrar no Modo AP de configuração mantendo os dados
    
    nvs_handle_t cfg_handle;
    if (nvs_open("boot_ctrl", NVS_READWRITE, &cfg_handle) == ESP_OK) {
        uint8_t flag = 0;
        if (nvs_get_u8(cfg_handle, "force_ap", &flag) == ESP_OK && flag == 1) {
            force_ap_mode = true;
            nvs_set_u8(cfg_handle, "force_ap", 0); // Reseta a flag para o próximo boot
            nvs_commit(cfg_handle);
        }
        nvs_close(cfg_handle);
    }

    if (!app_cfg.configured || force_ap_mode) {
        s_led_state = LED_STATE_CONFIG_AP;
        wifi_manager_start_ap_config();
        web_server_start(&app_cfg, false);
    } 
    else {
        bool conectado = wifi_manager_start_sta(&app_cfg);

        if (conectado) {
            s_led_state = LED_STATE_CONNECTED_3X;
            web_server_start(&app_cfg, true);
            xTaskCreate(tarefa_broker_mqtt, "MosquittoBroker", 8192, NULL, 5, NULL);
            
            // Inicia a ponte com o HiveMQ Cloud se estiver habilitada na NVS
            hivemq_bridge_start(&app_cfg);
        } 
        else {
            ESP_LOGE(TAG, "Falha ao conectar no Wi-Fi salvo. Voltando ao modo AP mantendo dados...");
            nvs_handle_t err_handle;
            if (nvs_open("boot_ctrl", NVS_READWRITE, &err_handle) == ESP_OK) {
                nvs_set_u8(err_handle, "force_ap", 1);
                nvs_commit(err_handle);
                nvs_close(err_handle);
            }
            vTaskDelay(pdMS_TO_TICKS(1000));
            esp_restart();
        }
    }
}

