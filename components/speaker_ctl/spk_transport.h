/*
 * spk_transport: the interface of a control-channel transport (layer 5).
 * Pure C, no ESP-IDF headers. One control channel exists at a time, so the
 * table has no context pointer. Return values are 0 or an error code handed
 * through unchanged (esp_err_t values on the target).
 *
 * Only spk_link_send() (spk_link.c) calls send; see docs/SPEAKER_PROTOCOL.md.
 */

#ifndef SPK_TRANSPORT_H
#define SPK_TRANSPORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Called from the transport's own task (the Bluetooth stack's on the target). */
typedef struct {
    void (*opened)(void);
    void (*closed)(bool by_peer);
    void (*data)(const uint8_t *d, size_t n);
} spk_transport_events_t;

typedef struct {
    const uint8_t *service_uuid_be;   /* control service, network order; looked up at every open */
    uint8_t channel;                  /* non-zero: use this channel, no lookup */
} spk_locator_t;

typedef struct spk_transport {
    const char *name;
    /* Blocks until the channel is open or has failed. */
    int (*connect)(const uint8_t addr[6], const spk_locator_t *loc, const spk_transport_events_t *ev);
    int (*send)(const uint8_t *data, size_t len);
    /* Asks for the close; the closed event follows. */
    int (*close)(void);
    /* For diagnostics; 0 when closed. */
    unsigned (*channel)(void);
} spk_transport_t;

/* Transports built for the target. */
extern const spk_transport_t spk_tr_rfcomm;

#endif /* SPK_TRANSPORT_H */
