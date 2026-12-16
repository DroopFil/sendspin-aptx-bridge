/*
 * Which connection is the audio connection (header only, host tested).
 *
 * The library's server port also serves other pages, so the local port
 * alone does not identify the audio connection, and a remote port alone
 * does not either: two hosts can use the same source port. The audio
 * connection is the one whose peer address and port are those of the
 * audio session, compared in full (IPv4 addresses that reach a dual-stack
 * socket as IPv4-mapped IPv6 addresses are compared as IPv4).
 *
 * The session is the newest WebSocket session that has sent a frame: a
 * session seen for the first time takes the audio connection over, one
 * seen before never takes it back while a newer one holds it, and a
 * session's close releases the audio connection only if that session
 * still holds it.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define SS_PEER_SESSIONS 16

typedef struct {
    uint8_t family;      /* 4, 6, or 0: none */
    uint8_t addr[16];    /* network order; IPv4 in the first four octets */
    uint16_t port;
} ss_peer_addr_t;

typedef struct {
    int owner;                       /* session (socket) holding the audio connection, -1: none */
    ss_peer_addr_t peer;             /* its peer */
    int seen[SS_PEER_SESSIONS];      /* sessions seen while open, -1: free */
    unsigned next;                   /* the slot replaced when all are taken */
} ss_audio_peer_t;

static inline void ss_audio_peer_init(ss_audio_peer_t *s)
{
    memset(s, 0, sizeof(*s));
    s->owner = -1;
    for (int i = 0; i < SS_PEER_SESSIONS; i++) {
        s->seen[i] = -1;
    }
}

static inline void ss_peer_addr_v4(ss_peer_addr_t *a, const uint8_t ip[4], uint16_t port)
{
    memset(a, 0, sizeof(*a));
    a->family = 4;
    memcpy(a->addr, ip, 4);
    a->port = port;
}

/* An IPv6 address; an IPv4-mapped one (::ffff:a.b.c.d) as IPv4. */
static inline void ss_peer_addr_v6(ss_peer_addr_t *a, const uint8_t ip[16], uint16_t port)
{
    static const uint8_t mapped[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff };
    if (memcmp(ip, mapped, sizeof(mapped)) == 0) {
        ss_peer_addr_v4(a, ip + 12, port);
        return;
    }
    memset(a, 0, sizeof(*a));
    a->family = 6;
    memcpy(a->addr, ip, 16);
    a->port = port;
}

/* The same peer: family, address and port; never true for "none". */
static inline bool ss_peer_addr_eq(const ss_peer_addr_t *a, const ss_peer_addr_t *b)
{
    if (a->family == 0 || a->family != b->family || a->port == 0 || a->port != b->port) {
        return false;
    }
    return memcmp(a->addr, b->addr, a->family == 4 ? 4u : 16u) == 0;
}

static inline bool ss_audio_peer_seen(const ss_audio_peer_t *s, int fd)
{
    for (int i = 0; i < SS_PEER_SESSIONS; i++) {
        if (s->seen[i] == fd) {
            return true;
        }
    }
    return false;
}

/*
 * A frame of session fd: true when the session has not been seen yet, so
 * that the caller looks its peer up and calls ss_audio_peer_take(). Cheap
 * for the frames of a known session.
 */
static inline bool ss_audio_peer_is_new(const ss_audio_peer_t *s, int fd)
{
    return fd >= 0 && fd != s->owner && !ss_audio_peer_seen(s, fd);
}

/* The new session fd, with its peer, takes the audio connection over. */
static inline void ss_audio_peer_take(ss_audio_peer_t *s, int fd, const ss_peer_addr_t *peer)
{
    if (fd < 0) {
        return;
    }
    if (!ss_audio_peer_seen(s, fd)) {
        int slot = -1;
        for (int i = 0; i < SS_PEER_SESSIONS && slot < 0; i++) {
            if (s->seen[i] == -1) {
                slot = i;
            }
        }
        if (slot < 0) {
            slot = (int)(s->next++ % SS_PEER_SESSIONS);
        }
        s->seen[slot] = fd;
    }
    s->owner = fd;
    s->peer = *peer;
}

/* Session fd closed; returns true when it held the audio connection (now held by none). */
static inline bool ss_audio_peer_close(ss_audio_peer_t *s, int fd)
{
    for (int i = 0; i < SS_PEER_SESSIONS; i++) {
        if (s->seen[i] == fd) {
            s->seen[i] = -1;
        }
    }
    if (fd < 0 || fd != s->owner) {
        return false;
    }
    s->owner = -1;
    memset(&s->peer, 0, sizeof(s->peer));
    return true;
}

/* Whether a connection on the server's port from `remote` is the audio connection. */
static inline bool ss_audio_peer_is_audio(const ss_peer_addr_t *owner_peer, uint16_t server_port, uint16_t local_port,
                                          const ss_peer_addr_t *remote)
{
    return server_port != 0 && local_port == server_port && ss_peer_addr_eq(owner_peer, remote);
}
