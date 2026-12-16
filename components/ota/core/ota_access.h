/*
 * ota_access.h - who may change anything over the network, and the small
 * text helpers the HTTP handlers need. Pure logic without ESP-IDF.
 *
 * The access key (setting ota_key) is 8 to 63 printable ASCII characters,
 * the WPA2 passphrase rule. Requests that change anything carry it in the
 * header X-OTA-Key. A request that arrives on the device's own access
 * point may need none: see ota_access_ap_trusted(). The access point has a
 * key of its own (setting ap_key).
 */

#ifndef OTA_ACCESS_H
#define OTA_ACCESS_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OTA_KEY_MIN 8
#define OTA_KEY_MAX 63

/* 8..63 characters, each 0x20..0x7E. */
bool ota_key_valid(const char *key);

/* Comparison whose duration depends only on the length of the stored key,
 * not on how many leading characters of a guess are right. */
bool ota_key_equal(const char *given, const char *stored);

typedef enum {
    OTA_ACCESS_OK = 0,
    OTA_ACCESS_NO_KEY,       /* no X-OTA-Key header */
    OTA_ACCESS_WRONG_KEY,    /* header present, key differs (or no usable key is stored) */
} ota_access_t;

/* via_ap: the request arrived on the access point interface.
 * header: X-OTA-Key value or NULL. stored: the device's key or NULL. */
ota_access_t ota_access_check(bool via_ap, const char *header, const char *stored);

/* The same with the comparison done by `matches` (true: header is the
 * stored key), for callers that keep only a digest of the key. */
ota_access_t ota_access_check_by(bool via_ap, const char *header, bool (*matches)(const char *given));

/*
 * Whether a request that arrived on the device's own access point needs no
 * key (the via_ap of ota_access_check()): through a protected access point
 * its password is the credential; through an open one only as long as no
 * key is stored (a new module: nothing to protect yet). The recovery page
 * and the application's page apply the same rule.
 */
bool ota_access_ap_trusted(bool via_ap, bool ap_protected, bool key_stored);

/*
 * One field of an application/x-www-form-urlencoded body ("a=1&b=x%20y"):
 * decodes '+' and %XX into out (NUL-terminated). False when the field is
 * missing, does not fit cap, or holds a bad escape or a NUL.
 */
bool ota_form_get(const char *body, size_t len, const char *name, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* OTA_ACCESS_H */
