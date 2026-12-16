/* rcv_key.c - see rcv_key.h. */

#include "rcv_key.h"

#include <stdbool.h>
#include <string.h>

#include "nvs.h"

#include "cfg_nvs_keys.h"
#include "cfg_values.h"

static char s_key[RCV_KEY_MAX];
static bool s_read, s_have;

const char *rcv_key_get(void)
{
    if (!s_read) {
        s_read = true;
        nvs_handle_t h;
        if (nvs_open(CFG_NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
            size_t n = sizeof(s_key);
            s_have = nvs_get_str(h, CFG_NVS_KEY_OTA_KEY, s_key, &n) == ESP_OK && strlen(s_key) >= 8 &&
                     cfg_password_valid(s_key);
            nvs_close(h);
        }
    }
    return s_have ? s_key : NULL;
}
