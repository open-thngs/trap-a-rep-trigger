/* BLE control (NimBLE peripheral, service 0x7017). */
#pragma once

#include <stdbool.h>
#include "esp_err.h"

esp_err_t ble_start(void);
bool ble_is_connected(void);
/* Send the status characteristic to a subscribed client (no-op otherwise). */
void ble_notify_status(void);
