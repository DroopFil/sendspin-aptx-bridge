/*
 * Network part of the lock-up watch: the decision logic, free of the
 * platform (host-tested). The device side (panic_watch.c) feeds it once a
 * second and carries out what it returns.
 *
 * A state in which every task runs but the station has no network ends
 * neither in the task watchdog nor in the TCP/IP check: the device then
 * stays without network and console until it is power cycled. Two signals
 * mark it, both read from counters the device keeps anyway:
 *
 *   - no address: the station is configured but has had no IPv4 address
 *     and has received no frame for NW_NOADDR_LIMIT_S;
 *   - silent: it has an address, has received no frame for
 *     NW_SILENT_LIMIT_S, and its own transmissions failed meanwhile.
 *
 * The remedy comes in steps: first the Wi-Fi driver is stopped and started
 * again; when no frame arrives within NW_RECOVER_S after that, the watch
 * asks for a recorded restart. Restarts are spaced: the n-th restart in a
 * row needs at least nw_backoff_s(n) of uptime, so an access point that
 * is simply away does not turn into a restart loop; the count (kept by the
 * caller across restarts) is cleared after NW_STABLE_S with network. Nothing
 * is done while the device's own access point serves a client or an
 * update runs, and the driver restart is skipped while the own access
 * point is up (it would take the access point down with it). While the
 * station is stopped on purpose the watch rests as without a network, and
 * its limits count from the station's start.
 */
#ifndef NET_WATCH_H
#define NET_WATCH_H

#include <stdbool.h>
#include <stdint.h>

/* Longer than a normal reconnect, including an access point's own restart. */
#define NW_NOADDR_LIMIT_S 180
/* Any network delivers broadcasts and the device's own connections' replies
 * well within this; the failed transmissions rule out a merely quiet link. */
#define NW_SILENT_LIMIT_S 300
/* Association and address after a driver restart take seconds; this leaves
 * room for a slow access point. */
#define NW_RECOVER_S 90
/* Network for this long clears the count of restarts in a row. */
#define NW_STABLE_S 600
/* Uptime the first restart in a row needs; doubled for each further one. */
#define NW_BACKOFF_BASE_S 600
/* Upper bound of that spacing. */
#define NW_BACKOFF_MAX_S 14400

typedef enum {
    NW_ACT_NONE = 0,
    NW_ACT_WIFI_RESTART,   /* stop and start the Wi-Fi driver */
    NW_ACT_RESTART,        /* recorded abort and restart */
} nw_action_t;

typedef enum {
    NW_CAUSE_NONE = 0,
    NW_CAUSE_NOADDR,       /* configured, no address and no frame */
    NW_CAUSE_SILENT,       /* address, no frame, transmissions failing */
} nw_cause_t;

typedef enum {
    NW_ST_OK = 0,          /* network, or not yet long without it */
    NW_ST_RECOVERING,      /* driver restarted, waiting for a frame */
    NW_ST_WAITING,         /* remedy due, held or spaced */
} nw_state_t;

typedef struct {
    bool configured;       /* a station network is stored */
    bool has_addr;         /* the station has an IPv4 address */
    uint32_t rx;           /* frames received by the station, running count */
    uint32_t tx_fail;      /* station transmissions that failed, running count */
    bool ap_up;            /* the device's own access point runs */
    bool ap_clients;       /* ... and serves at least one client */
    bool update;           /* an update is in progress */
    uint32_t uptime_s;
} nw_in_t;

typedef struct {
    nw_state_t st;
    nw_cause_t cause;      /* of the current episode */
    nw_cause_t last_cause; /* of the last remedy taken */
    uint32_t rx, tx_fail;  /* counters at the last step */
    uint32_t rx_seen_s;    /* uptime of the last frame or address gain */
    uint32_t tx_fail_s;    /* uptime of the last failed transmission */
    uint32_t net_since_s;  /* uptime since which the network has been up; UINT32_MAX: not up */
    uint32_t recover_s;    /* uptime of the driver restart */
    uint32_t wifi_restarts;
    bool primed;
} nw_watch_t;

void nw_init(nw_watch_t *w, uint32_t uptime_s);
/* One step; *restarts_in_row is the persistent count (read, cleared when stable; the caller adds one when it restarts). */
nw_action_t nw_step(nw_watch_t *w, const nw_in_t *in, uint32_t *restarts_in_row);
uint32_t nw_backoff_s(uint32_t restarts_in_row);
const char *nw_state_name(nw_state_t s);
const char *nw_cause_name(nw_cause_t c);

#endif /* NET_WATCH_H */
