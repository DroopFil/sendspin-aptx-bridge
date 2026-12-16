/*
 * The station's channel pin (setting wifi_ch), the pure part: which access
 * point of a scan is a candidate, and when the pin gives way.
 *
 * With a channel set, only access points of the network on that channel are
 * candidates; the strongest is joined. When CFG_WIFI_PIN_SCANS scans in a
 * row found none, the pin gives way: the station joins on any channel (the
 * normal scan picks the strongest), so a module cannot shut itself off the
 * network with a wrong channel. The pin applies again after a successful
 * join on its channel, a change of the setting or a restart.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define CFG_WIFI_PIN_SCANS 3u

/* Index of the strongest record on channel `ch` (any channel when ch is 0),
 * or -1. chans and rssi describe n records of the network. */
int cfg_wifi_pin_pick(const uint8_t *chans, const int8_t *rssi, unsigned n, uint8_t ch);

typedef struct {
    uint8_t misses;   /* scans in a row without a candidate */
    bool gave_way;    /* joining on any channel until the pin applies again */
} cfg_wifi_pin_t;

/* A scan found no candidate; true when the pin gives way with this one. */
bool cfg_wifi_pin_miss(cfg_wifi_pin_t *p);
/* Joined on the pinned channel, or the setting changed: the pin applies. */
void cfg_wifi_pin_reset(cfg_wifi_pin_t *p);
/* Whether the next connection attempt scans the pinned channel only. */
bool cfg_wifi_pin_active(const cfg_wifi_pin_t *p, uint8_t ch);
