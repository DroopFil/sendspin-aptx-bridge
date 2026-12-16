/*
 * Core and priority of the Sendspin library's own threads (ss_threads.h).
 *
 * The library starts its decode thread (SsSync) and its protocol thread
 * (SsProto) as std::threads after esp_pthread_set_cfg(), with a priority
 * from its configuration and no core affinity. Unpinned, the decoder runs
 * wherever a core is free and competes on both cores with the radio stacks
 * and the Bluetooth stream task; when both cores are busy it falls behind
 * the audio and the player loses sync. A link-time wrapper of
 * esp_pthread_set_cfg() (-Wl,--wrap, see CMakeLists.txt) applies the core
 * and priority chosen here to a thread by its name before it is created, so
 * a layout can be set without changing the library. The library's
 * WebSocket server (esp_http_server's task, "httpd") is placed the same way
 * through a wrapper of httpd_start(), which also lets other components add
 * pages to that server and follows which session is the audio connection
 * (ss_threads.h).
 */
#include "ss_threads.h"
#include "sendspin_player.h"
#include "ss_audio_peer.h"

#include <stdatomic.h>
#include <string.h>

#include "lwip/sockets.h"

#include "esp_http_server.h"
#include "esp_pthread.h"
#include "sdkconfig.h"
#include "ss_decmem_alloc.h"
#include "ss_tcp_pace.h"

static ss_thread_layout_t s_layout = {
    .sync = { CONFIG_SENDSPIN_PLAYER_SYNC_TASK_CORE, CONFIG_SENDSPIN_PLAYER_SYNC_TASK_PRIO },
    .proto = { CONFIG_SENDSPIN_PLAYER_PROTO_TASK_CORE, CONFIG_SENDSPIN_PLAYER_PROTO_TASK_PRIO },
    .httpd_core = CONFIG_SENDSPIN_PLAYER_HTTPD_TASK_CORE,
    .httpd_prio = CONFIG_SENDSPIN_PLAYER_HTTPD_TASK_PRIO,
};

void ss_threads_get(ss_thread_layout_t *out)
{
    *out = s_layout;
}

bool ss_threads_set(const ss_thread_layout_t *in)
{
    if (!ss_thread_place_valid(&in->sync) || !ss_thread_place_valid(&in->proto) ||
        !ss_thread_core_valid(in->httpd_core) || in->httpd_prio < 0 || in->httpd_prio > SS_THREAD_PRIO_MAX) {
        return false;
    }
    s_layout = *in;
    return true;
}

esp_err_t __real_esp_pthread_set_cfg(const esp_pthread_cfg_t *cfg);

esp_err_t __wrap_esp_pthread_set_cfg(const esp_pthread_cfg_t *cfg)
{
    if (cfg == NULL || cfg->thread_name == NULL) {
        return __real_esp_pthread_set_cfg(cfg);
    }
    if (strcmp(cfg->thread_name, "SsSync") == 0) {
        ss_decmem_decoder_task_new();   /* the decoder task of an earlier client is gone */
    }
    esp_pthread_cfg_t c = *cfg;
    int core = c.pin_to_core;
    int prio = (int)c.prio;
    if (!ss_thread_apply(&s_layout, c.thread_name, &core, &prio)) {
        return __real_esp_pthread_set_cfg(cfg);
    }
    c.pin_to_core = core;
    c.prio = (size_t)prio;
    return __real_esp_pthread_set_cfg(&c);
}

/* --- The audio connection's peer (ss_threads.h, ss_audio_peer.h) --- */

static ss_audio_peer_t s_ap;               /* httpd task only */
static ss_peer_addr_t s_pub;               /* the holder's peer, read by the tcpip thread */
static portMUX_TYPE s_pub_mux = portMUX_INITIALIZER_UNLOCKED;
static httpd_close_func_t s_lib_close_fn;  /* the library's close callback */
static sendspin_player_httpd_cb_t s_httpd_cb;
#define SS_HTTPD_URI_HANDLERS 16

static void publish(const ss_peer_addr_t *p)
{
    portENTER_CRITICAL(&s_pub_mux);
    s_pub = *p;
    portEXIT_CRITICAL(&s_pub_mux);
}

void ss_audio_peer_note(int sockfd)
{
    if (!ss_audio_peer_is_new(&s_ap, sockfd)) {
        return;   /* the holder, or an older session that does not take it back */
    }
    struct sockaddr_storage a;
    socklen_t al = sizeof(a);
    ss_peer_addr_t peer;
    memset(&peer, 0, sizeof(peer));
    if (getpeername(sockfd, (struct sockaddr *)&a, &al) == 0) {
        if (a.ss_family == AF_INET) {
            const struct sockaddr_in *v4 = (const struct sockaddr_in *)&a;
            ss_peer_addr_v4(&peer, (const uint8_t *)&v4->sin_addr.s_addr, ntohs(v4->sin_port));
#if LWIP_IPV6
        } else if (a.ss_family == AF_INET6) {
            const struct sockaddr_in6 *v6 = (const struct sockaddr_in6 *)&a;
            ss_peer_addr_v6(&peer, (const uint8_t *)&v6->sin6_addr, ntohs(v6->sin6_port));
#endif
        }
    }
    ss_audio_peer_take(&s_ap, sockfd, &peer);
    publish(&peer);
}

bool ss_audio_peer_get(ss_peer_addr_t *out)
{
    portENTER_CRITICAL(&s_pub_mux);
    *out = s_pub;
    portEXIT_CRITICAL(&s_pub_mux);
    return out->family != 0;
}

bool sendspin_player_audio_peer_v4(uint32_t *addr, uint16_t *port)
{
    ss_peer_addr_t p;
    if (!ss_audio_peer_get(&p) || p.family != 4 || p.port == 0) {
        return false;
    }
    memcpy(addr, p.addr, 4);
    *port = p.port;
    return true;
}

void ss_peer_addr_of(ss_peer_addr_t *out, const ip_addr_t *ip, uint16_t port)
{
    memset(out, 0, sizeof(*out));
    if (ip == NULL) {
        return;
    }
#if LWIP_IPV6
    if (IP_IS_V6(ip)) {
        ss_peer_addr_v6(out, (const uint8_t *)ip_2_ip6(ip)->addr, port);
        return;
    }
#endif
    ss_peer_addr_v4(out, (const uint8_t *)&ip_2_ip4(ip)->addr, port);
}

bool ss_audio_is_peer(uint16_t server_port, uint16_t local_port, const ip_addr_t *remote_ip, uint16_t remote_port)
{
    ss_peer_addr_t holder, remote;
    if (server_port == 0 || local_port != server_port || !ss_audio_peer_get(&holder)) {
        return false;
    }
    ss_peer_addr_of(&remote, remote_ip, remote_port);
    return ss_audio_peer_is_audio(&holder, server_port, local_port, &remote);
}

static void close_wrap(httpd_handle_t hd, int sockfd)
{
    if (ss_audio_peer_close(&s_ap, sockfd)) {
        ss_peer_addr_t none;
        memset(&none, 0, sizeof(none));
        publish(&none);
    }
    if (s_lib_close_fn != NULL) {
        s_lib_close_fn(hd, sockfd);
    }
}

void sendspin_player_set_httpd_cb(sendspin_player_httpd_cb_t cb)
{
    s_httpd_cb = cb;
}

esp_err_t __real_httpd_start(httpd_handle_t *handle, const httpd_config_t *config);

esp_err_t __wrap_httpd_start(httpd_handle_t *handle, const httpd_config_t *config)
{
#if CONFIG_SENDSPIN_PLAYER_TCP_PACING
    // The TCP pacing looks only at connections on the library's server
    // port; the peer tells the audio connection apart (ss_audio_peer.h).
    if (config != NULL) {
        ss_tcp_pace_set_port(config->server_port);
    }
#endif
    if (config == NULL) {
        return __real_httpd_start(handle, config);
    }
    httpd_config_t c = *config;
    int core = (int)c.core_id;
    unsigned prio = c.task_priority;
    if (ss_thread_httpd_apply(&s_layout, &core, &prio)) {
        c.core_id = (BaseType_t)core;
        c.task_priority = prio;
    }
    /* Every session's close passes here first, so a closed audio session's
     * peer is forgotten before its descriptor can be reused. */
    s_lib_close_fn = c.close_fn;
    ss_audio_peer_init(&s_ap);
    {
        ss_peer_addr_t none;
        memset(&none, 0, sizeof(none));
        publish(&none);
    }
    c.close_fn = close_wrap;
    /* The callback registers its handlers before the library registers its
     * WebSocket handler: room for both, so the audio's is never the one
     * refused (each slot is one pointer). */
    if (s_httpd_cb != NULL && c.max_uri_handlers < SS_HTTPD_URI_HANDLERS) {
        c.max_uri_handlers = SS_HTTPD_URI_HANDLERS;
    }
    esp_err_t err = __real_httpd_start(handle, &c);
    if (err == ESP_OK && s_httpd_cb != NULL && handle != NULL && *handle != NULL) {
        s_httpd_cb(*handle);
    }
    return err;
}
