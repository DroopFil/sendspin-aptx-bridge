/*
 * cfg_restart: the one way to restart on purpose.
 *
 * A deliberate restart (console "reboot" and "factory-reset", the restart
 * after a Sendspin unpair, a settings change that needs one) must not throw
 * away a freshly installed image that is still on probation: the
 * bootloader treats any restart before the image has confirmed itself as a
 * failed start and goes back to the recovery image.
 * Components that restart cannot depend on the update component, which
 * itself depends on the settings, so the update side registers a guard
 * here and every deliberate restart goes through cfg_restart().
 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Runs before a deliberate restart. force: the caller restarts whatever
 * the guard answers (the guard may still prepare). Returns ESP_OK to allow
 * the restart, or an error (ESP_ERR_INVALID_STATE: "not confirmed yet")
 * to refuse a restart that is not forced.
 */
typedef esp_err_t (*cfg_restart_guard_t)(bool force);

/* At most two guards; ESP_ERR_NO_MEM beyond. */
esp_err_t cfg_restart_add_guard(cfg_restart_guard_t guard);

/*
 * Runs the guards, then lets the console output drain and restarts. Returns
 * only when a guard refused and force is false, with the guard's error.
 */
esp_err_t cfg_restart(bool force);

#ifdef __cplusplus
}
#endif
