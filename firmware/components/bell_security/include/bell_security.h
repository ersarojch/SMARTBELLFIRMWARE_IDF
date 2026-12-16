#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

/** Load and validate security data before initializing the Bluetooth stack. */
esp_err_t bell_security_init(void);

/** If a change is pending at boot, revoke bonds and commit the PIN before advertising. */
esp_err_t bell_security_apply_pending(esp_err_t (*revoke_bonds)(void));
bool bell_security_is_ready(void);
bool bell_security_pin_change_required(void);

/** Called by the command handler only after authenticating the current BLE link. */
const char *bell_security_stage_pin_change(const char *current, const char *requested);
/** Wait another six seconds after making the reply available to the current peer. */
void bell_security_pin_reply_ready(bool cached, int64_t now_ms);
bool bell_security_restart_pending(void);

/** Start independent button monitoring and reboot timing before starting BLE advertising. */
esp_err_t bell_security_start_monitor(void (*before_restart)(void));

/** Used by the native stack adapter. Never print or serialize the returned value. */
esp_err_t bell_security_get_passkey(uint32_t *passkey);

/** Clear bonds and verify the reloaded bond table. Call on the enabled host before advertising. */
esp_err_t bell_security_revoke_bluedroid_bonds(void);
/** Call after Bluedroid is enabled and before advertising or initiating security. */
esp_err_t bell_security_configure_bluedroid(void);
bool bell_security_accepts_auth_mode(uint8_t mode);
