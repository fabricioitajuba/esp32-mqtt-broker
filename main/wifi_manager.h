#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

#include "nvs_storage.h"
#include <stdbool.h>

// Inicia o modo AP ("Broker mqtt XXYYZZ") com IP 192.168.7.1 para configuração
void wifi_manager_start_ap_config(void);

// Inicia o modo Station conectando na rede salva e aplicando o MAC customizado
bool wifi_manager_start_sta(const app_config_t *config);

#endif
