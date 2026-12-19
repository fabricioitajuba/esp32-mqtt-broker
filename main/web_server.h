#ifndef WEB_SERVER_H
#define WEB_SERVER_H

#include "nvs_storage.h"
#include <stdbool.h>

// is_sta_mode = false -> Tela /config (AP inicial)
// is_sta_mode = true  -> Tela /dashboard (Operação normal)
void web_server_start(app_config_t *current_config, bool is_sta_mode);

// Adiciona uma mensagem ao buffer circular em RAM para exibir no terminal web
void web_server_push_mqtt_log(const char *client_id, const char *topic, const char *data, int len);

#endif
