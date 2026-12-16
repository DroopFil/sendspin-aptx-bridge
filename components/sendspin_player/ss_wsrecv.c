/*
 * WebSocket payload receive with word-wise unmasking (ss_ws_unmask.h).
 *
 * The library reads each frame with two calls of httpd_ws_recv_frame():
 * one with max_len 0 that parses the header (and keeps the frame's mask key
 * in the request), then one that reads the payload into the library's
 * buffer. The second call of a binary frame that fits the buffer whole is
 * done here: the payload is received as esp_http_server receives it and
 * unmasked a word at a time; every other call (headers, text and control
 * frames, partial reads) goes to esp_http_server unchanged. The wrapper is
 * applied at link time (CMakeLists.txt).
 *
 * This relies on esp_http_server's private request data (the mask key of
 * the frame in progress) and on its receive call, both from its private
 * header; the checks below stop the build when they no longer match what
 * this code assumes.
 */

#include <stddef.h>
#include <string.h>

#include "esp_http_server.h"
#include "esp_httpd_priv.h"
#include "sdkconfig.h"
#include "ss_threads.h"
#include "ss_ws_unmask.h"

#if !CONFIG_HTTPD_WS_SUPPORT
#error "word-wise unmasking needs esp_http_server's WebSocket support"
#endif
#if CONFIG_HTTPD_WS_STRICTER_RFC6455
/* The stricter mode fails the connection on a short read and validates
 * frames after unmasking; this path does neither. */
#error "word-wise unmasking does not implement CONFIG_HTTPD_WS_STRICTER_RFC6455"
#endif
_Static_assert(sizeof(((struct httpd_req_aux *)0)->mask_key) == 4, "httpd_req_aux.mask_key is the 4-byte key");
_Static_assert(_Generic(((struct httpd_req_aux *)0)->mask_key[0], uint8_t: 1, default: 0),
               "httpd_req_aux.mask_key holds bytes");

esp_err_t __real_httpd_ws_recv_frame(httpd_req_t *req, httpd_ws_frame_t *frame, size_t max_len);

esp_err_t ss_ws_recv_frame(httpd_req_t *req, httpd_ws_frame_t *frame, size_t max_len)
{
    if (req == NULL || req->aux == NULL || frame == NULL || frame->payload == NULL || max_len == 0 ||
        frame->len == 0 || frame->left_len != frame->len || frame->len > max_len ||
        frame->type != HTTPD_WS_TYPE_BINARY) {
        return __real_httpd_ws_recv_frame(req, frame, max_len);
    }
    const struct httpd_req_aux *aux = req->aux;
    size_t off = 0;
    while (off < frame->len) {
        int r = httpd_recv_with_opt(req, (char *)frame->payload + off, frame->len - off, HTTPD_RECV_OPT_NONE);
        if (r <= 0) {
            return ESP_FAIL;   /* as esp_http_server answers a short read without the stricter mode */
        }
        off += (size_t)r;
    }
    frame->left_len = 0;
    ss_ws_unmask(frame->payload, off, aux->mask_key, 0);
    return ESP_OK;
}

esp_err_t __wrap_httpd_ws_recv_frame(httpd_req_t *req, httpd_ws_frame_t *frame, size_t max_len)
{
    if (max_len == 0 && req != NULL) {
        /* A frame's header call: this session is the audio connection (one
         * compare unless the session changed). */
        ss_audio_peer_note(httpd_req_to_sockfd(req));
    }
    return ss_ws_recv_frame(req, frame, max_len);
}
