/* The station's channel pin; see include/cfg_wifi_pin.h. */

#include "cfg_wifi_pin.h"

#include <stddef.h>

int cfg_wifi_pin_pick(const uint8_t *chans, const int8_t *rssi, unsigned n, uint8_t ch)
{
    int best = -1;
    for (unsigned i = 0; i < n; i++) {
        if (ch != 0 && chans[i] != ch) {
            continue;
        }
        if (best < 0 || rssi[i] > rssi[best]) {
            best = (int)i;
        }
    }
    return best;
}

bool cfg_wifi_pin_miss(cfg_wifi_pin_t *p)
{
    if (p->gave_way) {
        return false;
    }
    if (p->misses < UINT8_MAX) {
        p->misses++;
    }
    if (p->misses >= CFG_WIFI_PIN_SCANS) {
        p->gave_way = true;
        return true;
    }
    return false;
}

void cfg_wifi_pin_reset(cfg_wifi_pin_t *p)
{
    p->misses = 0;
    p->gave_way = false;
}

bool cfg_wifi_pin_active(const cfg_wifi_pin_t *p, uint8_t ch)
{
    return ch != 0 && !p->gave_way;
}
