#ifndef HIVEMQ_BRIDGE_H
#define HIVEMQ_BRIDGE_H

#include <stdbool.h>
#include "nvs_storage.h"

void hivemq_bridge_start(const app_config_t *config);
void hivemq_bridge_publish_from_local(const char *client_id, const char *topic, const char *data, int len);
bool hivemq_bridge_is_connected(void);

#endif

