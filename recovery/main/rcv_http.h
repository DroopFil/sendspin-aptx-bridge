/*
 * rcv_http.h - the HTTP server of the recovery image: GET / (the page with its status block and forms), GET /api/status
 * (JSON, rcv_status_json()), and the write endpoints
 *   POST /api/update      raw image body, Content-Length required, optional
 *                         X-SHA256 (sha256sum of the file); written into the
 *                         application slot as it arrives (rcv_update.h)
 *   POST /api/boot-app    start the application
 *   POST /api/wifi        form: ssid, password
 * which need X-OTA-Key except on the access point; after a wrong key every
 * key is refused (429) for a window that doubles with each wrong key. Plain HTTP on port 80, on every interface.
 * The server has one task: while an upload runs, other requests wait.
 */

#ifndef RCV_HTTP_H
#define RCV_HTTP_H

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Call once, after the network has been started. */
esp_err_t rcv_http_start(void);

#ifdef __cplusplus
}
#endif

#endif /* RCV_HTTP_H */
