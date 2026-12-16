/*
 * Core and priority of the Sendspin library's decode thread (SsSync) and
 * protocol thread (SsProto), and the core of its WebSocket server task
 * (httpd); see ss_threads.c. The values take effect when
 * the library creates the threads, i.e. at the next client start.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* No core affinity (FreeRTOS tskNO_AFFINITY as esp_pthread takes it). */
#define SS_THREAD_ANY_CORE (-1)
/* Highest priority accepted here: below the radio stacks' tasks. */
#define SS_THREAD_PRIO_MAX 19

typedef struct {
    int core; /* SS_THREAD_ANY_CORE, 0 or 1 */
    int prio; /* 0: as the library asks; else 1..SS_THREAD_PRIO_MAX */
} ss_thread_place_t;

typedef struct {
    ss_thread_place_t sync;  /* SsSync: decode and output timing */
    ss_thread_place_t proto; /* SsProto: decryption and message handling */
    int httpd_core;          /* the library's WebSocket server task (httpd): core */
    int httpd_prio;          /* and priority: 0 as the library asks; else 1..SS_THREAD_PRIO_MAX */
} ss_thread_layout_t;

static inline bool ss_thread_place_valid(const ss_thread_place_t *p)
{
    return p->core >= SS_THREAD_ANY_CORE && p->core <= 1 && p->prio >= 0 && p->prio <= SS_THREAD_PRIO_MAX;
}

static inline bool ss_thread_core_valid(int core)
{
    return core >= SS_THREAD_ANY_CORE && core <= 1;
}

/* Applies the layout to a thread about to be created under `name`: sets
 * *core and *prio when the layout names that thread (SS_THREAD_ANY_CORE
 * keeps *core, which then holds the caller's own "no affinity" value; a
 * priority of 0 keeps *prio). Returns whether the thread is one of the two. */
static inline bool ss_thread_apply(const ss_thread_layout_t *l, const char *name, int *core, int *prio)
{
    const ss_thread_place_t *p;
    if (strcmp(name, "SsSync") == 0) {
        p = &l->sync;
    } else if (strcmp(name, "SsProto") == 0) {
        p = &l->proto;
    } else {
        return false;
    }
    if (p->core != SS_THREAD_ANY_CORE) {
        *core = p->core;
    }
    if (p->prio != 0) {
        *prio = p->prio;
    }
    return true;
}

/* Applies the layout to the WebSocket server task about to be started:
 * sets *core and *prio unless the layout keeps them (SS_THREAD_ANY_CORE,
 * priority 0). Returns whether anything differs from the caller's values. */
static inline bool ss_thread_httpd_apply(const ss_thread_layout_t *l, int *core, unsigned *prio)
{
    bool changed = false;
    if (l->httpd_core != SS_THREAD_ANY_CORE && l->httpd_core != *core) {
        *core = l->httpd_core;
        changed = true;
    }
    if (l->httpd_prio != 0 && (unsigned)l->httpd_prio != *prio) {
        *prio = (unsigned)l->httpd_prio;
        changed = true;
    }
    return changed;
}

void ss_threads_get(ss_thread_layout_t *out);

/*
 * The audio connection's peer (ss_audio_peer.h). The library's server port
 * also serves other pages (sendspin_player_set_httpd_cb()), so the local
 * port alone does not identify the audio connection: the TCP pacing
 * (ss_tcp_pace.c) takes a connection on that port for the audio one only
 * when its peer address and port are those of the audio session. ss_audio_peer_note() is called
 * on the httpd task for each WebSocket frame (ss_wsrecv.c); a session seen
 * for the first time takes the audio connection over and its peer is
 * looked up once. The holder's close releases it; an older session's
 * close does not. ss_audio_is_peer() is false while no session holds it.
 */
#include "ss_audio_peer.h"

void ss_audio_peer_note(int sockfd);
/* The holder's peer; false while there is none. */
bool ss_audio_peer_get(ss_peer_addr_t *out);
#ifdef ESP_PLATFORM
#include "lwip/ip_addr.h"
/* An lwIP address and port in the form compared. */
void ss_peer_addr_of(ss_peer_addr_t *out, const ip_addr_t *ip, uint16_t port);
/* A connection on local_port from remote_ip:remote_port is the audio connection on the server's port. */
bool ss_audio_is_peer(uint16_t server_port, uint16_t local_port, const ip_addr_t *remote_ip, uint16_t remote_port);
#endif
/* Returns false (and changes nothing) when a value is out of range. */
bool ss_threads_set(const ss_thread_layout_t *in);

#ifdef __cplusplus
}
#endif
