/*
 * Network console; see include/netcon.h.
 *
 * Where the text comes from:
 * - Console output (log lines from the log writer task, statistics lines,
 *   replies to serial commands) leaves through stdout's buffered writer,
 *   whose write function is replaced here by one that copies the bytes to
 *   the tap and then calls the original. The tap cuts them into lines,
 *   applies the log filter and puts them into the ring without waiting.
 *   Writers of stdout are serialised by stdout's lock, so the tap has one
 *   producer at a time; the network task is the one consumer.
 * - While the network task runs a client's command, bytes that the network
 *   task itself writes to stdout are kept in the capture buffer instead
 *   (and not written to the serial port); afterwards they go to the client.
 * - esp_console_run() is wrapped with a mutex: its argument buffer is
 *   shared, and the serial console and the network task may both run a
 *   command at the same time.
 *
 * Memory: ring, capture buffer and line buffers are one block in external
 * RAM. Internal RAM holds the task stack (commands write NVS, which needs a
 * stack in internal RAM), the control block below and lwIP's socket state.
 */

#include "netcon.h"

#include <errno.h>
#include <stdio.h>
#include <stdio-bufio.h>
#include <string.h>

#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "sdkconfig.h"

#include "cfg_ap.h"
#include "cfg_console.h"
#include "cfg_settings.h"
#include "cfg_wifi.h"
#include "netcon_text.h"

static const char *TAG = "netcon";

#define RING_BYTES      8192u     /* log lines waiting for the client; power of two */
#define CAPTURE_BYTES   12288u    /* output of one command ("help" included) */
#define TAP_LINE_BYTES  1024u     /* longest output line kept in one piece */
#define RX_LINE_BYTES   512u      /* longest command line, as on the serial console */
#define CHUNK_BYTES     256u      /* bytes taken from the ring per send */
#define TASK_STACK      4096u     /* internal: commands write NVS; under 2.8 KB used */
#define TASK_PRIO       1
#define TASK_CORE       1
#define SEND_TIMEOUT_S  3         /* a client that takes nothing for this long is dropped */
#define KEEP_IDLE_S     15
#define KEEP_INTVL_S    5
#define KEEP_CNT        3

typedef enum {
    ST_OFF = 0,     /* not started, or no memory */
    ST_WAIT_WIFI,
    ST_LISTEN,
    ST_CLIENT,
    ST_ERROR,       /* the listener could not be opened; retried */
} nc_state_t;

typedef ssize_t (*write_fn_t)(int fd, const void *buf, size_t count);

/* Control block (internal RAM). */
static struct {
    TaskHandle_t task;
    volatile nc_state_t state;
    volatile bool ip_up;
    volatile bool restart;          /* reopen the listener (port change, Wi-Fi lost) */
    volatile bool streaming;
    volatile nc_log_mode_t mode;
    volatile bool tap_on;           /* a client is connected: copy output lines */
    TaskHandle_t volatile capture_task;
    uint16_t port;
    int last_errno;
    uint32_t peer_ip;               /* network byte order */
    uint32_t clients;
    uint32_t refused;
    write_fn_t orig_write;
    SemaphoreHandle_t run_lock;
    StaticSemaphore_t run_lock_buf;
    nc_ring_t ring;
    nc_tap_t tap;
    nc_line_t rx;
    char *cap;
    size_t cap_len;
    bool cap_cut;
} s;

/* ------------------------------------------------------------------------ */
/* stdout hook */

static void capture_append(const void *buf, size_t n)
{
    size_t room = CAPTURE_BYTES - s.cap_len;
    if (n > room) {
        n = room;
        s.cap_cut = true;
    }
    memcpy(s.cap + s.cap_len, buf, n);
    s.cap_len += n;
}

static ssize_t out_write(int fd, const void *buf, size_t count)
{
    if (s.capture_task != NULL && xTaskGetCurrentTaskHandle() == s.capture_task) {
        capture_append(buf, count);
        return (ssize_t)count;
    }
    if (s.tap_on && !xPortInIsrContext()) {
        nc_tap_feed(&s.tap, buf, count, &s.ring, s.mode, s.streaming);
    }
    return s.orig_write(fd, buf, count);
}

static bool hook_stdout(void)
{
    if (stdout == NULL || (stdout->flags & __SBUF) == 0) {
        return false;
    }
    struct __file_bufio *b = (struct __file_bufio *)stdout;
    if ((b->bflags & __BFPTR) != 0 || b->write_int == NULL) {
        return false;
    }
    flockfile(stdout);
    s.orig_write = b->write_int;
    b->write_int = out_write;
    funlockfile(stdout);
    return true;
}

/* ------------------------------------------------------------------------ */
/* One dispatcher for both consoles */

esp_err_t __real_esp_console_run(const char *cmdline, int *cmd_ret);

esp_err_t __wrap_esp_console_run(const char *cmdline, int *cmd_ret)
{
    SemaphoreHandle_t m = s.run_lock;
    if (m == NULL) {
        return __real_esp_console_run(cmdline, cmd_ret);
    }
    xSemaphoreTake(m, portMAX_DELAY);
    esp_err_t err = __real_esp_console_run(cmdline, cmd_ret);
    xSemaphoreGive(m);
    return err;
}

/* ------------------------------------------------------------------------ */
/* Socket helpers */

/* Sends text with LF turned into CRLF; false when the client is gone or
 * took nothing within the send timeout. */
static bool send_text(int fd, const char *text, size_t n)
{
    char out[2 * CHUNK_BYTES];
    bool cr = false;
    while (n > 0) {
        size_t used = 0;
        size_t o = nc_crlf(text, n, out, sizeof(out), &used, &cr);
        text += used;
        n -= used;
        size_t off = 0;
        while (off < o) {
            int r = send(fd, out + off, o - off, 0);
            if (r <= 0) {
                return false;
            }
            off += (size_t)r;
        }
    }
    return true;
}

static int open_listener(uint16_t port)
{
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (fd < 0) {
        return -1;
    }
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a = {
        .sin_family = AF_INET,
        .sin_port = htons(port),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(fd, 1) != 0) {
        int e = errno;
        close(fd);
        errno = e;
        return -1;
    }
    return fd;
}

static void setup_client(int fd)
{
    int on = 1, idle = KEEP_IDLE_S, intvl = KEEP_INTVL_S, cnt = KEEP_CNT;
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof(intvl));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof(cnt));
    struct timeval tv = { .tv_sec = SEND_TIMEOUT_S, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

static uint16_t wanted_port(void)
{
    uint32_t p = cfg_get_netcon_port();
    return (uint16_t)(p != 0 ? p : CONFIG_NETCON_PORT);
}

/* ------------------------------------------------------------------------ */
/* Commands from the client */

/* Runs one line through the console dispatcher; false when the client is
 * to be closed. */
static bool run_line(int fd, char *line)
{
    while (*line == ' ') {
        line++;
    }
    size_t n = strlen(line);
    while (n > 0 && line[n - 1] == ' ') {
        line[--n] = '\0';
    }
    if (n == 0) {
        return true;
    }
    if (strcmp(line, "quit") == 0 || strcmp(line, "exit") == 0) {
        send_text(fd, "OK bye\n", 7);
        return false;
    }

    /* Output still buffered from other tasks goes out first, to the serial
     * port; from here on what this task writes is the command's answer. */
    fflush(stdout);
    s.cap_len = 0;
    s.cap_cut = false;
    s.capture_task = xTaskGetCurrentTaskHandle();
    int ret = 0;
    esp_err_t err = esp_console_run(line, &ret);
    fflush(stdout);
    s.capture_task = NULL;

    char note[96];
    int nl = 0;
    if (err == ESP_ERR_NOT_FOUND) {
        nl = snprintf(note, sizeof(note), "ERR unknown command; 'help' lists them\n");
    } else if (err != ESP_OK && err != ESP_ERR_INVALID_ARG) {
        nl = snprintf(note, sizeof(note), "ERR console: %s\n", esp_err_to_name(err));
    } else if (err == ESP_OK && ret != 0) {
        nl = snprintf(note, sizeof(note), "ERR command returned %d\n", ret);
    }
    if (s.cap_cut) {
        nl += snprintf(note + nl, sizeof(note) - (size_t)nl, "W netcon: output cut at %u bytes\n",
                       (unsigned)CAPTURE_BYTES);
    }
    bool ok = send_text(fd, s.cap, s.cap_len);
    if (ok && nl > 0) {
        ok = send_text(fd, note, (size_t)nl);
    }
    return ok;
}

/* ------------------------------------------------------------------------ */
/* Task */

static void close_client(int *cfd, const char *why)
{
    if (*cfd < 0) {
        return;
    }
    s.tap_on = false;
    close(*cfd);
    *cfd = -1;
    s.peer_ip = 0;
    if (s.state == ST_CLIENT) {
        s.state = ST_LISTEN;
    }
    ESP_LOGI(TAG, "client closed (%s)", why);
}

static void accept_client(int lfd, int *cfd)
{
    struct sockaddr_in peer;
    socklen_t pl = sizeof(peer);
    int a = accept(lfd, (struct sockaddr *)&peer, &pl);
    if (a < 0) {
        return;
    }
    if (*cfd >= 0) {
        static const char busy[] = "ERR netcon: another client is connected; try again later\r\n";
        send(a, busy, sizeof(busy) - 1, MSG_DONTWAIT);
        close(a);
        s.refused++;
        return;
    }
    setup_client(a);
    *cfd = a;
    s.peer_ip = peer.sin_addr.s_addr;
    s.clients++;
    nc_line_init(&s.rx, s.rx.buf, RX_LINE_BYTES);
    nc_ring_discard(&s.ring);
    s.state = ST_CLIENT;
    s.tap_on = true;
    char ip[16];
    inet_ntoa_r(peer.sin_addr, ip, sizeof(ip));
    ESP_LOGI(TAG, "client %s connected", ip);
    char banner[160];
    int n = snprintf(banner, sizeof(banner),
                     "OK netcon: bridge console, one command per line; 'help' lists them, 'quit' closes; "
                     "log=%s\n", nc_log_mode_name(s.mode));
    if (!send_text(a, banner, (size_t)n)) {
        close_client(cfd, "send failed");
    }
}

/* Sends what the ring holds, in small pieces; false when the client is gone. */
static bool drain_ring(int cfd)
{
    char chunk[CHUNK_BYTES];
    for (int i = 0; i < 16; i++) {
        size_t n = nc_ring_read(&s.ring, chunk, sizeof(chunk));
        if (n == 0) {
            break;
        }
        if (!send_text(cfd, chunk, n)) {
            return false;
        }
    }
    return true;
}

/* The listener binds every interface: the station's address and, while the
 * set-up access point runs (cfg_ap.h), 192.168.4.1. */
static bool net_up(void)
{
    return s.ip_up || cfg_ap_running();
}

static void serve(int lfd)
{
    int cfd = -1;
    uint8_t rx[128];
    while (net_up() && !s.restart) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(lfd, &rd);
        int maxfd = lfd;
        if (cfd >= 0) {
            FD_SET(cfd, &rd);
            maxfd = cfd > maxfd ? cfd : maxfd;
        }
        /* With a client the ring is looked at ten times a second. */
        struct timeval tv = { .tv_sec = cfd >= 0 ? 0 : 1, .tv_usec = cfd >= 0 ? 100000 : 0 };
        int n = select(maxfd + 1, &rd, NULL, NULL, &tv);
        if (n < 0) {
            s.last_errno = errno;
            break;
        }
        if (n > 0 && FD_ISSET(lfd, &rd)) {
            accept_client(lfd, &cfd);
        }
        if (cfd >= 0 && n > 0 && FD_ISSET(cfd, &rd)) {
            int r = recv(cfd, rx, sizeof(rx), 0);
            if (r <= 0) {
                close_client(&cfd, r == 0 ? "by the client" : "connection lost");
                continue;
            }
            for (int i = 0; i < r && cfd >= 0; i++) {
                nc_line_ev_t ev = nc_line_feed(&s.rx, rx[i]);
                if (ev == NC_LINE_READY) {
                    if (!run_line(cfd, (char *)nc_line_text(&s.rx))) {
                        close_client(&cfd, "quit or send failed");
                    }
                } else if (ev == NC_LINE_TOO_LONG) {
                    char m[64];
                    int ml = snprintf(m, sizeof(m), "ERR line too long (at most %u bytes)\n",
                                      (unsigned)(RX_LINE_BYTES - 1));
                    if (!send_text(cfd, m, (size_t)ml)) {
                        close_client(&cfd, "send failed");
                    }
                }
            }
        }
        if (cfd >= 0 && !drain_ring(cfd)) {
            close_client(&cfd, "send timeout or connection lost");
        }
    }
    close_client(&cfd, net_up() ? "listener restarts" : "Wi-Fi down");
}

static void task(void *arg)
{
    (void)arg;
    for (;;) {
        if (!net_up()) {
            s.state = ST_WAIT_WIFI;
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
            continue;
        }
        s.restart = false;
        s.port = wanted_port();
        int lfd = open_listener(s.port);
        if (lfd < 0) {
            s.last_errno = errno;
            s.state = ST_ERROR;
            ESP_LOGW(TAG, "cannot listen on port %u (errno %d); retrying", (unsigned)s.port, s.last_errno);
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5000));
            continue;
        }
        s.state = ST_LISTEN;
        ESP_LOGI(TAG, "listening on TCP port %u (development console: full access, no password)",
                 (unsigned)s.port);
        serve(lfd);
        close(lfd);
    }
}

/* ------------------------------------------------------------------------ */
/* Listeners, status, command */

static void on_wifi(bool up, void *ctx)
{
    (void)ctx;
    s.ip_up = up;
    if (!up && !cfg_ap_running()) {
        s.restart = true;
    }
    if (s.task != NULL) {
        xTaskNotifyGive(s.task);
    }
}

static void on_cfg(cfg_key_t key, void *ctx)
{
    (void)ctx;
    if ((key == CFG_KEY_NETCON_PORT || key == CFG_KEY_ALL) && wanted_port() != s.port) {
        s.restart = true;
        if (s.task != NULL) {
            xTaskNotifyGive(s.task);
        }
    }
}

static void state_text(char *buf, size_t len)
{
    switch (s.state) {
    case ST_OFF:
        snprintf(buf, len, "off");
        break;
    case ST_WAIT_WIFI:
        snprintf(buf, len, "wait-wifi");
        break;
    case ST_LISTEN:
        snprintf(buf, len, "listening:%u", (unsigned)s.port);
        break;
    case ST_CLIENT: {
        struct in_addr a = { .s_addr = s.peer_ip };
        char ip[16];
        inet_ntoa_r(a, ip, sizeof(ip));
        snprintf(buf, len, "client:%s@%u", ip, (unsigned)s.port);
        break;
    }
    case ST_ERROR:
        snprintf(buf, len, "error:%u/errno%d", (unsigned)s.port, s.last_errno);
        break;
    }
}

static void status_field(char *buf, size_t len, void *ctx)
{
    (void)ctx;
    char st[48];
    state_text(st, sizeof(st));
    snprintf(buf, len, "netcon=%s netcon_log=%s netcon_drop=%lu", st, nc_log_mode_name(s.mode),
             (unsigned long)nc_ring_dropped(&s.ring));
}

static int cmd_netcon(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "log") == 0) {
        nc_log_mode_t m;
        if (!nc_log_mode_parse(argv[2], &m)) {
            cfg_console_reply(false, "usage: netcon log all|summary|off|auto");
            return 0;
        }
        s.mode = m;
        cfg_console_reply(true, "netcon_log=%s (not stored)", nc_log_mode_name(m));
        return 0;
    }
    if (argc != 1) {
        cfg_console_reply(false, "usage: netcon [log all|summary|off|auto]");
        return 0;
    }
    char st[48];
    state_text(st, sizeof(st));
    cfg_console_reply(true, "netcon=%s netcon_log=%s netcon_drop=%lu clients=%lu refused=%lu streaming=%s",
                      st, nc_log_mode_name(s.mode), (unsigned long)nc_ring_dropped(&s.ring),
                      (unsigned long)s.clients, (unsigned long)s.refused, s.streaming ? "yes" : "no");
    return 0;
}

static const esp_console_cmd_t s_cmd = {
    .command = "netcon",
    .help = "Network console (development images: full access, no password): state, or the log lines sent "
            "to the client: auto (all while idle, the summary while a stream plays), all, summary "
            "(warnings, errors, periodic lines), off",
    .hint = "[log all|summary|off|auto]",
    .func = cmd_netcon,
};

void netcon_set_streaming(bool on)
{
    s.streaming = on;
}

esp_err_t netcon_start(void)
{
    if (s.task != NULL || s.cap != NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    const size_t total = RING_BYTES + CAPTURE_BYTES + TAP_LINE_BYTES + RX_LINE_BYTES;
    char *mem = heap_caps_malloc(total, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (mem == NULL) {
        ESP_LOGE(TAG, "no external RAM for the buffers (%u bytes)", (unsigned)total);
        return ESP_ERR_NO_MEM;
    }
    s.cap = mem + RING_BYTES;
    nc_ring_init(&s.ring, mem, RING_BYTES);
    nc_tap_init(&s.tap, mem + RING_BYTES + CAPTURE_BYTES, TAP_LINE_BYTES);
    nc_line_init(&s.rx, mem + RING_BYTES + CAPTURE_BYTES + TAP_LINE_BYTES, RX_LINE_BYTES);
    s.mode = NC_LOG_AUTO;
    s.port = wanted_port();

    if (!hook_stdout()) {
        ESP_LOGE(TAG, "stdout is not the buffered writer this console hooks into; not started");
        return ESP_ERR_NOT_SUPPORTED;
    }
    s.run_lock = xSemaphoreCreateMutexStatic(&s.run_lock_buf);

    cfg_status_register(status_field, NULL);
    cfg_console_register(&s_cmd);
    cfg_on_change(on_cfg, NULL);
    wifi_register_state_cb(on_wifi, NULL);
    s.ip_up = wifi_is_ready();
    s.state = ST_WAIT_WIFI;

    TaskHandle_t h = NULL;
    if (xTaskCreatePinnedToCore(task, "netcon", TASK_STACK, NULL, TASK_PRIO, &h, TASK_CORE) != pdPASS) {
        s.state = ST_OFF;
        ESP_LOGE(TAG, "no memory for the task");
        return ESP_ERR_NO_MEM;
    }
    s.task = h;
    return ESP_OK;
}
