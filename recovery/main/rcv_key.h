/*
 * rcv_key.h - the access key of the recovery image (setting ota_key): the
 * key of the requests that change anything. It is set in the application
 * (its page, or "ota key <key>" on its console); recovery does not make
 * one up, since a module without a serial port could never read it.
 */

#ifndef RCV_KEY_H
#define RCV_KEY_H

#ifdef __cplusplus
extern "C" {
#endif

#define RCV_KEY_MAX 64      /* buffer size, terminating NUL included */

/* The stored key (NVS namespace and key of cfg_nvs_keys.h) when it is 8..63
 * printable characters; NULL when none is stored. Read once and cached. */
const char *rcv_key_get(void);

#ifdef __cplusplus
}
#endif

#endif /* RCV_KEY_H */
