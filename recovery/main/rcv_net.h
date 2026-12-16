/*
 * rcv_net.h - the network of the recovery image: station with the stored
 * credentials, and the set-up access point of cfg_ap.h, the same name, key
 * and rule as the application's (one device never shows two networks).
 */

#ifndef RCV_NET_H
#define RCV_NET_H

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Requires cfg_init() and the default event loop. Starts the station and
 * the access point check. Call once. */
esp_err_t rcv_net_start(void);

#ifdef __cplusplus
}
#endif

#endif /* RCV_NET_H */
