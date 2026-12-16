/*
 * Coexistence policy: the task, its queue, the Wi-Fi and IP event handlers,
 * the setting, the console command and the status field around the glue
 * core (coex_policy_core.c). See include/coex_policy.h and README.md.
 *
 * Threads: one task "coex" on core 0 below the network work of the
 * application, woken once per second and by events. Every call into the
 * logic and every installation happens there; the callers (bt_source's
 * task, the event loop, the console) only post. A mutex guards the core
 * against the readers of the status field and the CX line.
 *
 * Text: the task formats nothing and never waits on console output. The
 * core hands over numbers (notes of what happened, snapshots of the state);
 * the readers (the console handler, the status field, the statistics
 * printer) take them under the mutex and format them into their own buffer
 * after releasing it (coex_policy_show.h). The notes wait in a small ring
 * for the next statistics line or console command.
 *
 * Console command "coex" (one answer line, OK or ERR; details as log lines):
 *   coex                     the CX line now, the candidates of the last
 *                            decision for every level from the best the
 *                            setting and the link allow down to the one in
 *                            force (a refused level with its reason and
 *                            inputs), the record of the speaker
 *   coex auto|stock          the setting "coex" (stored)
 *   coex hold N PCT [s] [LEVEL]
 *                            diagnostics, not stored: an own table of period
 *                            N beacon intervals with PCT % Wi-Fi for s
 *                            seconds (default 60, at most 600) while a
 *                            stream runs in place of the decision; guards
 *                            active.
 *                            LEVEL (hq|sq|q0|q1|mq, test builds only) forces
 *                            the LDAC level limit with it; a level above the
 *                            user's setting or the link ceiling is refused
 *                            (raise the setting first). A stream that had
 *                            a hold writes no record of the speaker
 *   coex hold off            end it (the stream settles again)
 *   coex lead on|off         diagnostics, not stored: use the shortened
 *                            phase-end lead with an own table (default on)
 *   coex trace on|off        one CXT line per second and the CXE events, for
 *                            tools/coex_replay.py (CONFIG_BRIDGE_COEX_POLICY_TRACE)
 *   coex trace               the trace's records kept so far, as lines now
 *                            (the statistics line logs them otherwise)
 *   coex force NAME|none     test builds (CONFIG_BRIDGE_COEX_POLICY_TEST_GUARDS):
 *                            make one guard see a failing reading
 *   coex recheck             test builds: run the self-check again now
 *   coex valve               the proven table's valve (coex_policy_valve.h):
 *                            its state, shares, marks and counters
 *   coex valve on|off|PCT|heavy PCT|switch MS|LOW_MS UP_MS DROP_MS
 *                            development builds (CONFIG_BRIDGE_DEV_COMMANDS),
 *                            not stored: the valve on or off, its wide share,
 *                            its share while no audio is due, or its marks
 *   coex dropg               the drop guard (coex_policy_dropg.h): its
 *                            state, thresholds and counters
 *   coex dropg on|off|N SECS HOLD_S HOLD_MAX_S QUIET_S QUICK_S START_S
 *                            development builds, not stored: the guard on or
 *                            off, or its thresholds
 *   coex tight               the tight state (coex_policy_tight.h): its
 *                            state, thresholds and counters
 *   coex tight on|off|OVF_N CLEAR_S MAX_S REST_S
 *                            development builds, not stored: the tight
 *                            state on or off, or its thresholds
 *   coex ticktock          builds with tick-tock (CONFIG_BRIDGE_COEX_POLICY_TICKTOCK,
 *                            coex_policy_tt.c): its state and counters; it
 *                            is active while the proven table of a
 *                            high-rate link is in force
 *   coex ticktock on|off|auto
 *                            development builds (CONFIG_BRIDGE_DEV_COMMANDS),
 *                            not stored: forced on or off, or following the
 *                            policy (auto, the default)
 */

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "cfg_console.h"
#include "cfg_settings.h"
#include "cfg_values.h"
#include "cfg_wifi.h"
#include "coex_policy.h"
#include "coex_policy_core.h"
#include "coex_policy_show.h"
#include "coex_policy_text.h"

#ifndef CXP_TT
#define CXP_TT 0
#endif
#if CXP_TT
#include "coex_policy_tt.h"
#endif

static const char *TAG = "coex";

/* Internal RAM for the whole run. The task's deepest path is a console
 * command or a trace line; their text buffers are in external RAM, so the
 * stack holds only the calls and a few snapshots, and this size leaves a
 * wide margin above that path. */
#define COEX_TASK_STACK    3072
#define COEX_TASK_PRIO     3
#define COEX_TASK_CORE     0
#define COEX_QUEUE_LEN     16
#define COEX_CMD_WAIT_MS   3000
#define COEX_HOLD_DEFAULT_S 60u
#define COEX_HOLD_MAX_S    600u
#define COEX_LINE_LEN      512
/* Notes kept until a reader logs them. */
#define COEX_NOTES         4u

#ifndef CONFIG_BRIDGE_COEX_POLICY_TABLE
#define CONFIG_BRIDGE_COEX_POLICY_TABLE 0
#endif
#ifndef CONFIG_BRIDGE_COEX_POLICY_LEAD
#define CONFIG_BRIDGE_COEX_POLICY_LEAD 0
#endif
#ifndef CONFIG_BRIDGE_COEX_POLICY_TRACE
#define CONFIG_BRIDGE_COEX_POLICY_TRACE 0
#endif
#ifndef CONFIG_BRIDGE_COEX_POLICY_TRACE_BOOT
#define CONFIG_BRIDGE_COEX_POLICY_TRACE_BOOT 0
#endif
#if !CONFIG_BRIDGE_COEX_POLICY_TRACE
#undef CONFIG_BRIDGE_COEX_POLICY_TRACE_RECORDS
#define CONFIG_BRIDGE_COEX_POLICY_TRACE_RECORDS 0
#endif
#ifndef CONFIG_BRIDGE_COEX_POLICY_TRACE_RECORDS
#define CONFIG_BRIDGE_COEX_POLICY_TRACE_RECORDS 0
#endif
#define COEX_TRACE (CONFIG_BRIDGE_COEX_POLICY_TRACE_RECORDS > 0)
#ifndef CONFIG_BRIDGE_COEX_POLICY_TEST_GUARDS
#define CONFIG_BRIDGE_COEX_POLICY_TEST_GUARDS 0
#endif
#ifndef CONFIG_BRIDGE_COEX_POLICY_TCPIP_PRIO
#define CONFIG_BRIDGE_COEX_POLICY_TCPIP_PRIO 0
#endif
#ifndef CONFIG_BRIDGE_DEV_COMMANDS
#define CONFIG_BRIDGE_DEV_COMMANDS 0
#endif

/* lwIP's network task: its name (TCPIP_THREAD_NAME of the port) and the
 * priority it runs at while an own table is in force, one below the Wi-Fi
 * task and the Bluetooth controller (configMAX_PRIORITIES - 2). */
#define COEX_TCPIP_TASK_NAME "tcpip"
#define COEX_TCPIP_PRIO_OWN  (configMAX_PRIORITIES - 3)
#if CONFIG_BRIDGE_COEX_POLICY_TCPIP_PRIO
_Static_assert(COEX_TCPIP_PRIO_OWN > CONFIG_LWIP_TCPIP_TASK_PRIO,
               "the raised priority of the network task must be above its configured one");
#endif

typedef enum {
    EV_START,
    EV_PLAN,
    EV_STOP,
    EV_DOWN,
    EV_WIFI_ASSOC,
    EV_WIFI_LOST,
    EV_WIFI_IP,
    EV_STOCK,
    EV_CMD,
    EV_COUNT,
} ev_id_t;

typedef struct {
    uint8_t id;
    uint32_t seq;               /* order of posting */
    coex_link_t link;
} ev_t;

typedef enum {
    CMD_HOLD,
    CMD_LEAD,
    CMD_TRACE,
    CMD_RECHECK,
    CMD_VALVE,
    CMD_DROPG,
    CMD_TIGHT,
    CMD_TICKTOCK,
} cmd_id_t;

/* The forms of the development switches `coex valve`, `coex dropg` and
 * `coex tight`. */
typedef enum {
    TUNE_ON_OFF,                /* v[0]: on (1) or off (0) */
    TUNE_VALVE_PCT,             /* v[0]: the wide share */
    TUNE_VALVE_HEAVY,           /* v[0]: the share while no audio is due */
    TUNE_VALVE_SWITCH,          /* v[0]: switch_ms */
    TUNE_VALVE_MARKS,           /* v[0..2]: low_ms, up_ms, drop_ms */
    TUNE_DROPG_CFG,             /* v[0..6]: the guard's thresholds */
    TUNE_TIGHT_CFG,             /* v[0..3]: the tight state's thresholds */
} tune_form_t;

#define COEX_TUNE_ARGS 7u

static struct {
    cmd_id_t id;
    uint8_t n, pct, level;
    uint32_t secs;
    bool on;
    uint8_t res;                /* cxg_hold_res_t of CMD_HOLD */
} s_cmd;

/*
 * The policy's state: the core (the logic's state with it) and the notes
 * it gave, oldest first, until a reader logs them. Used once a second and
 * on events by the policy's task, and by the readers, never by a hook or
 * with the flash cache off: allocated at start from external RAM, so that
 * internal RAM holds only the hooks' counters (coex_policy_radio.c) and
 * the handles below.
 */
typedef struct {
    cxg_t g;
    struct {
        cxg_note_t n[COEX_NOTES];
        uint8_t head, count;
        uint16_t lost;
    } notes;
    /* arguments of CMD_VALVE, CMD_DROPG, CMD_TIGHT and CMD_TICKTOCK, beside s_cmd
     * (under s_cmd_mx) */
    struct {
        uint8_t form;               /* tune_form_t */
        int32_t v[COEX_TUNE_ARGS];  /* the values, or the tick-tock switch */
    } tune;
} coex_state_t;

static coex_state_t *s_m;
/* The trace's records (storage in external RAM, allocated at start), under
 * s_mx like the core that writes them. */
static cxt_ring_t s_ring;
static QueueHandle_t s_q;
static SemaphoreHandle_t s_mx;
static SemaphoreHandle_t s_cmd_mx;
static SemaphoreHandle_t s_cmd_done;
static bool s_started;

/* Events that must not be lost when the queue is full: the ones that take
 * the own table out (stream stop, link down, every Wi-Fi event) and the
 * setting. Each kind keeps the sequence number of its latest unqueued
 * occurrence; the task handles it in posting order, before the first
 * queued event posted after it. They carry no data, so the latest
 * occurrence of a kind stands for all of its earlier ones. */
static uint32_t s_seq;
static portMUX_TYPE s_kept_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_kept_seq[EV_COUNT];
static uint32_t s_kept_mask;

/* The station has an address but the policy holds none (an event of the
 * address came before the policy started, or the association was kept
 * across a beacon timeout): taken as the address after this many seconds. */
#define COEX_WIFI_REUP_S 5u
static uint8_t s_reup_s;

static TaskHandle_t s_tcpip;
static bool s_tcpip_raised;

/* The network task's priority now; 0 when the task is not found. */
static unsigned tcpip_prio(void)
{
    if (s_tcpip == NULL) {
        s_tcpip = xTaskGetHandle(COEX_TCPIP_TASK_NAME);
    }
    return s_tcpip != NULL ? (unsigned)uxTaskPriorityGet(s_tcpip) : 0u;
}

/* The start lead the player announces follows the proven table: raised
 * while it is in force, lowered once a stream runs on another decision, and
 * kept while no stream runs, so that the next start or track change of the
 * same link finds it. Called with s_mx held. */
static int8_t s_start_lead = -1;

static void start_lead_follow(void)
{
    const cxp_t *q = &s_m->g.p;
    int8_t want = s_start_lead;
    if (cxg_own_in_force(&s_m->g) && cxp_proven_in_force(q)) {
        want = 1;
    } else if (q->stream && (q->st == CXP_ST_WINDOW || q->st == CXP_ST_STOCK)) {
        want = 0;
    }
    if (want != s_start_lead && want >= 0) {
        s_start_lead = want;
        if (s_m->g.io.apply_start_lead != NULL) {
            s_m->g.io.apply_start_lead(want == 1, s_m->g.io.ctx);
        }
    }
}

/*
 * After every call into the core, with s_mx held: what follows the policy's
 * state outside the core. The start lead and tick-tock follow the proven
 * table; the network task runs at COEX_TCPIP_PRIO_OWN exactly while an own
 * table is in force and the task is pinned to core 0, at its configured
 * priority otherwise (CONFIG_BRIDGE_COEX_POLICY_TCPIP_PRIO,
 * cxp_tcpip_raise()). The configured value is restored, not a value read
 * back, so a priority the task inherited for a moment is never kept.
 */
static void follow_policy(void)
{
    start_lead_follow();
#if CXP_TT
    /* Tick-tock exactly while the proven table is in force; it moves the
     * network task's core first, the priority below follows the core. */
    ctt_follow(cxg_own_in_force(&s_m->g) && cxp_proven_in_force(&s_m->g.p));
#endif
    if (!CONFIG_BRIDGE_COEX_POLICY_TCPIP_PRIO) {
        return;
    }
    bool own = cxg_own_in_force(&s_m->g);
    if (tcpip_prio() == 0) {
        return; /* no network task (yet) */
    }
    /* The core is read every time: tick-tock moves the task at run time. */
    BaseType_t core = xTaskGetCoreID(s_tcpip);
    bool want = cxp_tcpip_raise(true, own, core == tskNO_AFFINITY ? -1 : (int)core);
    if (want == s_tcpip_raised) {
        return;
    }
    vTaskPrioritySet(s_tcpip, want ? COEX_TCPIP_PRIO_OWN : CONFIG_LWIP_TCPIP_TASK_PRIO);
    s_tcpip_raised = want;
}

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* A note of the core, in the task under s_mx: kept for a reader. */
static void note(const cxg_note_t *n, void *ctx)
{
    (void)ctx;
    if (s_m->notes.count == COEX_NOTES) {
        s_m->notes.head = (uint8_t)((s_m->notes.head + 1u) % COEX_NOTES);
        s_m->notes.count--;
        if (s_m->notes.lost < UINT16_MAX) {
            s_m->notes.lost++;
        }
    }
    s_m->notes.n[(s_m->notes.head + s_m->notes.count) % COEX_NOTES] = *n;
    s_m->notes.count++;
}

/* A reader: logs the notes kept so far, one at a time, each formatted
 * outside the mutex into buf. */
static void log_notes(char *buf, size_t len)
{
    for (;;) {
        xSemaphoreTake(s_mx, portMAX_DELAY);
        bool have = s_m->notes.count > 0;
        cxg_note_t n;
        uint16_t lost = s_m->notes.lost;
        s_m->notes.lost = 0;
        if (have) {
            n = s_m->notes.n[s_m->notes.head];
            s_m->notes.head = (uint8_t)((s_m->notes.head + 1u) % COEX_NOTES);
            s_m->notes.count--;
        }
        xSemaphoreGive(s_mx);
        if (lost > 0) {
            ESP_LOGW(TAG, "%u older notes lost", (unsigned)lost);
        }
        if (!have) {
            return;
        }
        cxg_note_text(&n, buf, len);
        if (cxg_note_warn(&n)) {
            ESP_LOGW(TAG, "%s", buf);
        } else {
            ESP_LOGI(TAG, "%s", buf);
        }
    }
}

/* A reader: logs the trace's records kept so far as CXE / CXT lines, one
 * record at a time, each taken under the mutex and formatted outside it.
 * Returns the number of records logged. */
static unsigned log_trace(void)
{
    if (!COEX_TRACE) {
        return 0;
    }
    struct trace_buf {
        cxt_rec_t rec;
        char line[CXT_LINE_MAX];
    } *b = NULL;
    unsigned n = 0;
    for (;;) {
        xSemaphoreTake(s_mx, portMAX_DELAY);
        bool have = s_ring.count > 0;
        if (have && b == NULL) {
            xSemaphoreGive(s_mx);
            b = heap_caps_malloc(sizeof(*b), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (b == NULL) {
                ESP_LOGW(TAG, "trace: no memory for the lines; records kept");
                return n;
            }
            continue;
        }
        uint32_t lost = 0;
        if (have) {
            have = cxt_ring_take(&s_ring, &b->rec, &lost);
        } else {
            lost = s_ring.lost;
            s_ring.lost = 0;
        }
        xSemaphoreGive(s_mx);
        if (lost > 0) {
            ESP_LOGW(TAG, "trace: %" PRIu32 " records lost before a reader took them", lost);
        }
        if (!have) {
            break;
        }
        cxt_rec_text(&b->rec, b->line, sizeof(b->line));
        ESP_LOGI(TAG, "%s", b->line);
        n++;
    }
    free(b);
    return n;
}

static bool kept_kind(uint8_t id)
{
    return id == EV_STOP || id == EV_DOWN || id == EV_WIFI_ASSOC || id == EV_WIFI_LOST || id == EV_WIFI_IP ||
           id == EV_STOCK;
}

static void post(ev_t *e)
{
    if (s_q == NULL) {
        return;
    }
    e->seq = __atomic_add_fetch(&s_seq, 1u, __ATOMIC_RELAXED);
    if (xQueueSend(s_q, e, 0) == pdTRUE) {
        return;
    }
    if (kept_kind(e->id)) {
        portENTER_CRITICAL(&s_kept_mux);
        s_kept_seq[e->id] = e->seq;
        s_kept_mask |= 1u << e->id;
        portEXIT_CRITICAL(&s_kept_mux);
        ESP_LOGW(TAG, "queue full; event %u kept for later", e->id);
    } else {
        ESP_LOGW(TAG, "queue full; event %u dropped", e->id);
    }
}

static void post_id(ev_id_t id)
{
    ev_t e;
    memset(&e, 0, sizeof(e));
    e.id = (uint8_t)id;
    post(&e);
}

/* --- Events from the application --------------------------------------------- */

void coex_policy_stream_started(const coex_link_t *link)
{
    ev_t e = { .id = EV_START, .link = *link };
    post(&e);
}

void coex_policy_plan_changed(const coex_link_t *link)
{
    ev_t e = { .id = EV_PLAN, .link = *link };
    post(&e);
}

void coex_policy_stream_stopped(void)
{
    post_id(EV_STOP);
}

void coex_policy_link_down(void)
{
    post_id(EV_DOWN);
}

/* --- Wi-Fi, IP and the setting ------------------------------------------------- */

static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)data;
    if (base == WIFI_EVENT) {
        switch (id) {
        case WIFI_EVENT_STA_CONNECTED:
            post_id(EV_WIFI_ASSOC);
            break;
        case WIFI_EVENT_STA_DISCONNECTED:
        case WIFI_EVENT_STA_BEACON_TIMEOUT:
        case WIFI_EVENT_STA_STOP:
            post_id(EV_WIFI_LOST);
            break;
        default:
            break;
        }
    } else if (base == IP_EVENT) {
        if (id == IP_EVENT_STA_GOT_IP) {
            post_id(EV_WIFI_IP);
        } else if (id == IP_EVENT_STA_LOST_IP) {
            post_id(EV_WIFI_LOST);
        }
    }
}

static void on_cfg(cfg_key_t key, void *ctx)
{
    (void)ctx;
    if (key == CFG_KEY_COEX || key == CFG_KEY_ALL) {
        post_id(EV_STOCK);
    }
}

/* --- Task ------------------------------------------------------------------------ */

/* The development switches of the valve, the drop guard and the tight
 * state, until the next restart; the console handler has checked the
 * values. */
static void run_tune(cxp_t *q)
{
    const int32_t *v = s_m->tune.v;
    switch ((tune_form_t)s_m->tune.form) {
    case TUNE_ON_OFF:
        if (s_cmd.id == CMD_VALVE) {
            cxp_valve_set(q, v[0] != 0, 0u);
        } else if (s_cmd.id == CMD_TIGHT) {
            cxp_tight_set(q, v[0] != 0);
        } else {
            cxp_dropg_set(q, v[0] != 0);
        }
        break;
    case TUNE_VALVE_PCT:
        cxp_valve_set(q, q->valve_on, (uint8_t)v[0]);
        break;
    case TUNE_VALVE_HEAVY:
        q->valve_heavy_pct = (uint8_t)v[0];
        break;
    case TUNE_VALVE_SWITCH:
        q->valve_cfg.switch_ms = v[0];
        break;
    case TUNE_VALVE_MARKS:
        q->valve_cfg.low_ms = v[0];
        q->valve_cfg.up_ms = v[1];
        q->valve_cfg.drop_ms = v[2];
        break;
    case TUNE_DROPG_CFG:
        q->dropg_cfg = (cxd_cfg_t){ (uint8_t)v[0], (uint8_t)v[1], (uint16_t)v[2], (uint16_t)v[3],
                                    (uint8_t)v[4], (uint8_t)v[5], (uint8_t)v[6] };
        break;
    case TUNE_TIGHT_CFG:
        q->tight_cfg = (cxk_cfg_t){ (uint16_t)v[0], (uint8_t)v[1], (uint16_t)v[2], (uint16_t)v[3] };
        break;
    }
}

static void run_cmd(uint32_t t)
{
    s_cmd.res = CXG_HOLD_OK;
    switch (s_cmd.id) {
    case CMD_HOLD:
        s_cmd.res = (uint8_t)cxg_hold(&s_m->g, t, s_cmd.n, s_cmd.pct, s_cmd.secs, s_cmd.level);
        break;
    case CMD_LEAD:
        cxg_set_lead(&s_m->g, t, s_cmd.on);
        break;
    case CMD_TRACE:
        cxg_set_trace(&s_m->g, s_cmd.on);
        break;
    case CMD_RECHECK:
        cxg_recheck(&s_m->g, t);
        break;
    case CMD_VALVE:
    case CMD_DROPG:
    case CMD_TIGHT:
        run_tune(&s_m->g.p);
        break;
    case CMD_TICKTOCK:
#if CXP_TT
        ctt_force((int)s_m->tune.v[0]);
#endif
        break;
    }
}

static void handle(const ev_t *e)
{
    uint32_t t = now_ms();
    switch ((ev_id_t)e->id) {
    case EV_START:
        cxg_stream_started(&s_m->g, t, &e->link);
        break;
    case EV_PLAN:
        cxg_plan_changed(&s_m->g, t, &e->link);
        break;
    case EV_STOP:
        cxg_stream_stopped(&s_m->g, t);
        break;
    case EV_DOWN:
        cxg_link_down(&s_m->g, t);
        break;
    case EV_WIFI_ASSOC:
        cxg_wifi_assoc(&s_m->g, t);
        break;
    case EV_WIFI_LOST:
        cxg_wifi_lost(&s_m->g, t);
        break;
    case EV_WIFI_IP:
        cxg_wifi_ip(&s_m->g, t);
        break;
    case EV_STOCK:
        cxg_set_stock(&s_m->g, t, cfg_get_coex_stock());
        break;
    case EV_CMD:
        run_cmd(t);
        xSemaphoreGive(s_cmd_done);
        break;
    case EV_COUNT:
        break;
    }
}

/* Takes the oldest kept event posted before `before` (any when all). */
static bool take_kept(uint32_t before, bool all, ev_t *e)
{
    bool found = false;
    portENTER_CRITICAL(&s_kept_mux);
    uint8_t best = 0;
    for (uint8_t id = 0; id < EV_COUNT; id++) {
        if (!(s_kept_mask & (1u << id))) {
            continue;
        }
        uint32_t q = s_kept_seq[id];
        if (!all && (int32_t)(q - before) >= 0) {
            continue;
        }
        if (!found || (int32_t)(q - s_kept_seq[best]) < 0) {
            best = id;
            found = true;
        }
    }
    if (found) {
        s_kept_mask &= ~(1u << best);
        memset(e, 0, sizeof(*e));
        e->id = best;
        e->seq = s_kept_seq[best];
    }
    portEXIT_CRITICAL(&s_kept_mux);
    return found;
}

static void handle_kept(uint32_t before, bool all)
{
    ev_t k;
    while (take_kept(before, all, &k)) {
        xSemaphoreTake(s_mx, portMAX_DELAY);
        handle(&k);
        follow_policy();
        xSemaphoreGive(s_mx);
    }
}

/* Once per second, before the core's step. */
static void wifi_reup(void)
{
    if (s_m->g.have_ip || !wifi_is_ready()) {
        s_reup_s = 0;
        return;
    }
    if (++s_reup_s < COEX_WIFI_REUP_S) {
        return;
    }
    s_reup_s = 0;
    ESP_LOGI(TAG, "the station has an address the policy did not see: taken now");
    cxg_wifi_ip(&s_m->g, now_ms());
}

static void coex_task(void *arg)
{
    (void)arg;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    cxg_start(&s_m->g, now_ms());
    follow_policy();
    xSemaphoreGive(s_mx);
    int64_t next = esp_timer_get_time() + 1000000;
    for (;;) {
        int64_t now = esp_timer_get_time();
        TickType_t wait = 0;
        if (next > now) {
            wait = pdMS_TO_TICKS((uint32_t)((next - now) / 1000)) + 1;
        }
        ev_t e;
        if (xQueueReceive(s_q, &e, wait) == pdTRUE) {
            handle_kept(e.seq, false);
            xSemaphoreTake(s_mx, portMAX_DELAY);
            handle(&e);
            follow_policy();
            xSemaphoreGive(s_mx);
            continue;
        }
        handle_kept(0, true);
        now = esp_timer_get_time();
        if (now < next) {
            continue;
        }
        next += 1000000;
        if (next <= now) {
            next = now + 1000000; /* fell behind: no burst of ticks */
        }
        xSemaphoreTake(s_mx, portMAX_DELAY);
        wifi_reup();
        cxg_tick(&s_m->g, now_ms());
        follow_policy();
        xSemaphoreGive(s_mx);
    }
}

/* --- Status, statistics ---------------------------------------------------------- */

static void status_field(char *buf, size_t len, void *ctx)
{
    (void)ctx;
    cxg_snap_t snap;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    cxg_snapshot(&s_m->g, &snap, false);
    bool raised = s_tcpip_raised;
    xSemaphoreGive(s_mx);
    char st[64];
    cxg_status_text(&snap, st, sizeof(st));
    if (raised) {
        snprintf(buf, len, "coex=%s tcpip=%u", st, (unsigned)COEX_TCPIP_PRIO_OWN);
    } else {
        snprintf(buf, len, "coex=%s", st);
    }
}

void coex_policy_get_status(coex_status_t *out_st)
{
    if (!s_started) {
        memset(out_st, 0, sizeof(*out_st));
        out_st->level = 0xffu;
        snprintf(out_st->text, sizeof(out_st->text), "off");
        return;
    }
    cxg_snap_t snap;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    cxg_snapshot(&s_m->g, &snap, false);
    xSemaphoreGive(s_mx);
    memset(out_st, 0, sizeof(*out_st));
    out_st->state = (cxp_state_t)snap.st;
    out_st->table_on = snap.table_on;
    out_st->n = snap.n;
    out_st->pct = snap.pct;
    out_st->level = snap.level_set ? snap.level : 0xffu;
    out_st->reason = snap.level_set ? (coex_reason_t)snap.level_reason : COEX_R_NONE;
    cxg_status_text(&snap, out_st->text, sizeof(out_st->text));
}

/* The audio connection's peer for the receive tap (see coex_policy.h). */
void coex_policy_audio_peer(uint32_t addr, uint16_t port)
{
    cxr_audio_peer(addr, port);
}

/* A line buffer of a reader, for as long as it formats: from external RAM
 * where there is some, the readers' stacks stay small. */
static char *line_alloc(void)
{
    char *b = heap_caps_malloc(COEX_LINE_LEN, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return b != NULL ? b : malloc(COEX_LINE_LEN);
}

void coex_policy_log_stats(void)
{
    if (!s_started) {
        return;
    }
    char *line = line_alloc();
    if (line == NULL) {
        ESP_LOGW(TAG, "CX: no memory for the line");
        return;
    }
    log_notes(line, COEX_LINE_LEN);
    (void)log_trace();
    cxg_snap_t snap;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    cxg_snapshot(&s_m->g, &snap, true);
    unsigned prio = tcpip_prio();
    xSemaphoreGive(s_mx);
    cxg_cx_text(&snap, line, COEX_LINE_LEN);
    ESP_LOGI(TAG, "CX %s tcpip=%u", line, prio);
#if CXP_TT
    if (ctt_ever()) {
        ctt_text(line, COEX_LINE_LEN);
        ESP_LOGI(TAG, "TT %s", line);
    }
#endif
    free(line);
}

const char *coex_policy_reason_name(coex_reason_t r)
{
    return cxp_reason_name(r);
}

/* --- Console ------------------------------------------------------------------------ */

/* Hands the command in s_cmd (the caller holds s_cmd_mx) to the policy's
 * task and waits for it; false when the task did not answer in time. */
static bool post_cmd(void)
{
    xSemaphoreTake(s_cmd_done, 0); /* a late answer of an earlier timeout */
    post_id(EV_CMD);
    return xSemaphoreTake(s_cmd_done, pdMS_TO_TICKS(COEX_CMD_WAIT_MS)) == pdTRUE;
}

/* Runs a development switch (CMD_VALVE, CMD_DROPG, CMD_TIGHT, CMD_TICKTOCK) in the
 * policy's task; false, after answering, when the task did not answer. */
static bool run_switch(const char *what, cmd_id_t id, tune_form_t form, const int32_t *v, unsigned nv)
{
    xSemaphoreTake(s_cmd_mx, portMAX_DELAY);
    s_cmd.id = id;
    s_m->tune.form = (uint8_t)form;
    memset(s_m->tune.v, 0, sizeof(s_m->tune.v));
    memcpy(s_m->tune.v, v, nv * sizeof(*v));
    bool done = post_cmd();
    xSemaphoreGive(s_cmd_mx);
    if (!done) {
        cfg_console_reply(false, "coex %s: the policy's task did not answer", what);
    }
    return done;
}

/* Runs a command in the policy's task and answers with its result. */
static void run_in_task(const char *what, cmd_id_t id, uint8_t n, uint8_t pct, uint32_t secs, bool on, uint8_t level)
{
    xSemaphoreTake(s_cmd_mx, portMAX_DELAY);
    s_cmd.id = id;
    s_cmd.n = n;
    s_cmd.pct = pct;
    s_cmd.level = level;
    s_cmd.secs = secs;
    s_cmd.on = on;
    bool done = post_cmd();
    cxg_hold_res_t res = (cxg_hold_res_t)s_cmd.res;
    xSemaphoreGive(s_cmd_mx);
    if (!done) {
        cfg_console_reply(false, "coex %s: the policy's task did not answer", what);
        return;
    }
    (void)log_trace();
    cxg_snap_t snap;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    cxg_snapshot(&s_m->g, &snap, false);
    xSemaphoreGive(s_mx);
    char text[160];
    if (res == CXG_HOLD_OK) {
        cxg_status_text(&snap, text, sizeof(text));
        cfg_console_reply(true, "coex %s: coex=%s", what, text);
    } else {
        cxg_hold_text(res, &snap, level, text, sizeof(text));
        cfg_console_reply(false, "coex %s refused: %s", what, text);
    }
}

static void show(void)
{
    /* The details and the line from external RAM while they are formatted:
     * the console task's stack stays small. */
    struct show_buf {
        cxg_snap_t snap;
        cxg_detail_t det;
        char line[COEX_LINE_LEN];
    } *b = heap_caps_malloc(sizeof(struct show_buf), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (b == NULL) {
        b = malloc(sizeof(*b));
    }
    if (b == NULL) {
        cfg_console_reply(false, "coex: no memory");
        return;
    }
    log_notes(b->line, sizeof(b->line));
    (void)log_trace();
    xSemaphoreTake(s_mx, portMAX_DELAY);
    cxg_snapshot(&s_m->g, &b->snap, false);
    cxg_detail(&s_m->g, &b->det);
    unsigned prio = tcpip_prio();
    xSemaphoreGive(s_mx);
    cxg_cx_text(&b->snap, b->line, sizeof(b->line));
    ESP_LOGI(TAG, "CX %s tcpip=%u", b->line, prio);
    /* Every level from the best the setting and the link allow down to the
     * one in force: a refused level with its reason, the inputs and its
     * candidates. */
    unsigned refused = cxg_refused_levels(&b->det);
    for (unsigned k = 0; k <= refused; k++) {
        for (int i = -1; i < (int)CXP_N_MAX; i++) {
            if (cxg_level_line(&b->det, k, i, b->line, sizeof(b->line)) > 0) {
                ESP_LOGI(TAG, "CXD %s", b->line);
            }
        }
    }
    cxg_record_line(&b->det, b->line, sizeof(b->line));
    ESP_LOGI(TAG, "CXD %s", b->line);
    char st[64];
    cxg_status_text(&b->snap, st, sizeof(st));
    free(b);
    cfg_console_reply(true, "coex=%s setting=%s", st, cfg_get_coex_stock() ? "stock" : "auto");
}

#if CONFIG_BRIDGE_COEX_POLICY_TEST_GUARDS
#define COEX_TEST_USAGE "|force NAME|none|recheck"
#else
#define COEX_TEST_USAGE ""
#endif
#if CONFIG_BRIDGE_DEV_COMMANDS
#define COEX_DEV_USAGE                                                                                           \
    "|valve [on|off|PCT|heavy PCT|switch MS|LOW UP DROP]|dropg [on|off|N SECS HOLD MAX QUIET QUICK START]"        \
    "|tight [on|off|OVF CLEAR MAX REST]"
#define COEX_TT_USAGE  "|ticktock [on|off|auto]"
#else
#define COEX_DEV_USAGE "|valve|dropg|tight"
#define COEX_TT_USAGE  "|ticktock"
#endif
#if !CXP_TT
#undef COEX_TT_USAGE
#define COEX_TT_USAGE ""
#endif
#define COEX_USAGE                                                                                                   \
    "usage: coex [auto|stock|hold N PCT [s] [LEVEL]|hold off|lead on|off|trace [on|off]" COEX_TEST_USAGE          \
    COEX_DEV_USAGE COEX_TT_USAGE "]"

/* LDAC level by name for `coex hold`; false for anything else. */
static bool parse_level(const char *s, uint8_t *out)
{
    static const char *const names[] = { "hq", "sq", "q0", "q1", "mq" };
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strcasecmp(s, names[i]) == 0) {
            *out = (uint8_t)i;
            return true;
        }
    }
    return false;
}

static int cmd_coex(int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "";
    if (argc == 1) {
        show();
        return 0;
    }
    if (argc == 2 && (strcasecmp(sub, "auto") == 0 || strcasecmp(sub, "stock") == 0)) {
        bool stock = strcasecmp(sub, "stock") == 0;
        esp_err_t err = cfg_set_coex_stock(stock);
        cfg_console_reply(err == ESP_OK, "coex=%s%s", err == ESP_OK ? (stock ? "stock" : "auto") : esp_err_to_name(err),
                          err == ESP_OK ? " (stored)" : "");
        return 0;
    }
    if (strcmp(sub, "hold") == 0 && argc >= 3 && argc <= 6) {
        uint32_t n = 0, pct = 0, secs = COEX_HOLD_DEFAULT_S;
        uint8_t level = CXP_HOLD_LEVEL_KEEP;
        bool off = argc == 3 && strcmp(argv[2], "off") == 0;
        bool ok = off;
        if (!off && argc >= 4 && cfg_parse_uint(argv[2], CXP_N_MIN, CXP_N_MAX, &n) &&
            cfg_parse_uint(argv[3], CXP_PCT_MIN, CXP_PCT_MAX, &pct)) {
            ok = true;
            int i = 4;
            if (i < argc && !parse_level(argv[i], &level)) {
                ok = cfg_parse_uint(argv[i], 1, COEX_HOLD_MAX_S, &secs);
                i++;
            } else if (i < argc) {
                i++;
            }
            if (ok && i < argc) {
                ok = level == CXP_HOLD_LEVEL_KEEP && parse_level(argv[i], &level);
                i++;
            }
            ok = ok && i == argc;
        }
        if (!ok) {
            cfg_console_reply(false, "usage: coex hold N(%u..%u) PCT(%u..%u) [seconds 1..%u] [hq|sq|q0|q1|mq] | hold off",
                              CXP_N_MIN, CXP_N_MAX, CXP_PCT_MIN, CXP_PCT_MAX, COEX_HOLD_MAX_S);
            return 0;
        }
        if (level != CXP_HOLD_LEVEL_KEEP && !CONFIG_BRIDGE_COEX_POLICY_TEST_GUARDS) {
            cfg_console_reply(false, "coex hold: a forced level is for test builds only "
                                     "(CONFIG_BRIDGE_COEX_POLICY_TEST_GUARDS)");
            return 0;
        }
        run_in_task("hold", CMD_HOLD, (uint8_t)n, (uint8_t)pct, secs, false, level);
        return 0;
    }
    if (argc == 2 && strcmp(sub, "trace") == 0) {
        if (!COEX_TRACE) {
            cfg_console_reply(false, "coex trace: not in this build (CONFIG_BRIDGE_COEX_POLICY_TRACE_RECORDS)");
            return 0;
        }
        unsigned n = log_trace();
        cfg_console_reply(true, "coex trace: %u records", n);
        return 0;
    }
    if (argc == 3 && (strcmp(sub, "lead") == 0 || strcmp(sub, "trace") == 0) &&
        (strcmp(argv[2], "on") == 0 || strcmp(argv[2], "off") == 0)) {
        if (sub[0] == 't' && !COEX_TRACE) {
            cfg_console_reply(false, "coex trace: not in this build (CONFIG_BRIDGE_COEX_POLICY_TRACE_RECORDS)");
            return 0;
        }
        run_in_task(sub, sub[0] == 'l' ? CMD_LEAD : CMD_TRACE, 0, 0, 0, strcmp(argv[2], "on") == 0, CXP_HOLD_LEVEL_KEEP);
        return 0;
    }
    if (CONFIG_BRIDGE_COEX_POLICY_TEST_GUARDS && argc == 3 && strcmp(sub, "force") == 0) {
        cxr_force_t f = CXR_FORCE_COUNT;
        for (unsigned i = 0; i < CXR_FORCE_COUNT; i++) {
            if (strcmp(argv[2], cxr_force_name((cxr_force_t)i)) == 0) {
                f = (cxr_force_t)i;
            }
        }
        if (f == CXR_FORCE_COUNT) {
            cfg_console_reply(false, "coex force: unknown guard %s", argv[2]);
            return 0;
        }
        bool ok = f == CXR_FORCE_NONE ? cxr_test_force(CXR_FORCE_NONE, false) : cxr_test_force(f, true);
        cfg_console_reply(ok, "coex force %s", argv[2]);
        return 0;
    }
    if (strcmp(sub, "dropg") == 0 && (argc == 2 || argc == 3 || argc == 9)) {
        /* The drop guard (coex_policy_dropg.h): its state in every build;
         * on, off or its thresholds until the next restart in development
         * builds. */
        if (argc > 2 && !CONFIG_BRIDGE_DEV_COMMANDS) {
            cfg_console_reply(false, "coex dropg: the switches are in development builds only "
                                     "(CONFIG_BRIDGE_DEV_COMMANDS)");
            return 0;
        }
        if (argc == 3) {
            bool on_arg = strcmp(argv[2], "on") == 0;
            if (!on_arg && strcmp(argv[2], "off") != 0) {
                cfg_console_reply(false, "usage: coex dropg [on|off | N SECS HOLD_S HOLD_MAX_S QUIET_S QUICK_S START_S]");
                return 0;
            }
            int32_t v = on_arg;
            if (!run_switch("dropg", CMD_DROPG, TUNE_ON_OFF, &v, 1)) {
                return 0;
            }
        } else if (argc == 9) {
            static const uint16_t lo[COEX_TUNE_ARGS] = { 1, 1, 1, 1, 0, 0, 0 };
            static const uint16_t hi[COEX_TUNE_ARGS] = { 255, 60, 3600, 3600, 255, 255, 255 };
            int32_t v[COEX_TUNE_ARGS];
            bool ok = true;
            for (unsigned i = 0; i < COEX_TUNE_ARGS && ok; i++) {
                uint32_t u;
                ok = cfg_parse_uint(argv[2 + i], lo[i], hi[i], &u);
                v[i] = (int32_t)u;
            }
            if (!ok || v[3] < v[2]) {
                cfg_console_reply(false, "usage: coex dropg N(1..255) SECS(1..60) HOLD_S(1..3600) "
                                         "HOLD_MAX_S(HOLD_S..3600) QUIET_S QUICK_S START_S(0..255)");
                return 0;
            }
            if (!run_switch("dropg", CMD_DROPG, TUNE_DROPG_CFG, v, COEX_TUNE_ARGS)) {
                return 0;
            }
        }
        xSemaphoreTake(s_mx, portMAX_DELAY);
        const cxd_cfg_t c = s_m->g.p.dropg_cfg;
        const cxd_t d = s_m->g.p.dropg;
        const bool on = s_m->g.p.dropg_on;
        xSemaphoreGive(s_mx);
        cfg_console_reply(true,
                          "coex dropg %s state=%s n=%u secs=%u hold=%u/%u max=%u quiet=%u quick=%u start=%u falls=%" PRIu32
                          " returns=%" PRIu32 " drops=%" PRIu32 "/%" PRIu32,
                          on ? "on" : "off", d.down ? "down" : "top", (unsigned)c.n, (unsigned)c.secs, (unsigned)d.hold,
                          (unsigned)c.hold_s, (unsigned)c.hold_max_s, (unsigned)c.quiet_s, (unsigned)c.quick_s,
                          (unsigned)c.start_s, d.falls, d.returns, d.drops_top, d.drops_low);
        return 0;
    }
    if (strcmp(sub, "tight") == 0 && (argc == 2 || argc == 3 || argc == 6)) {
        /* The tight state (coex_policy_tight.h): its state in every build;
         * on, off or its thresholds until the next restart in development
         * builds. */
        if (argc > 2 && !CONFIG_BRIDGE_DEV_COMMANDS) {
            cfg_console_reply(false, "coex tight: the switches are in development builds only "
                                     "(CONFIG_BRIDGE_DEV_COMMANDS)");
            return 0;
        }
        if (argc == 3) {
            bool on_arg = strcmp(argv[2], "on") == 0;
            if (!on_arg && strcmp(argv[2], "off") != 0) {
                cfg_console_reply(false, "usage: coex tight [on|off | OVF_N CLEAR_S MAX_S REST_S]");
                return 0;
            }
            int32_t v = on_arg;
            if (!run_switch("tight", CMD_TIGHT, TUNE_ON_OFF, &v, 1)) {
                return 0;
            }
        } else if (argc == 6) {
            static const uint16_t lo[4] = { 1, 1, 1, 1 };
            static const uint16_t hi[4] = { 1000, 60, 600, 600 };
            int32_t v[4];
            bool ok = true;
            for (unsigned i = 0; i < 4 && ok; i++) {
                uint32_t u;
                ok = cfg_parse_uint(argv[2 + i], lo[i], hi[i], &u);
                v[i] = (int32_t)u;
            }
            if (!ok) {
                cfg_console_reply(false, "usage: coex tight OVF_N(1..1000) CLEAR_S(1..60) MAX_S(1..600) REST_S(1..600)");
                return 0;
            }
            if (!run_switch("tight", CMD_TIGHT, TUNE_TIGHT_CFG, v, 4)) {
                return 0;
            }
        }
        xSemaphoreTake(s_mx, portMAX_DELAY);
        const cxk_cfg_t c = s_m->g.p.tight_cfg;
        const cxk_t k = s_m->g.p.tight;
        const bool on = s_m->g.p.tight_on;
        xSemaphoreGive(s_mx);
        cfg_console_reply(true,
                          "coex tight %s state=%s pct=%u ovf_n=%u clear=%u max=%u rest=%u credit=%u entries=%" PRIu32
                          " secs=%" PRIu32 " bounded=%" PRIu32 " yields=%" PRIu32 " behind_s=%" PRIu32
                          " last_in=%" PRIu32 "s ovf=%" PRIu32,
                          on ? "on" : "off", cxk_state_name((cxk_state_t)k.st), (unsigned)CXP_TIGHT_PCT,
                          (unsigned)c.ovf_n, (unsigned)c.clear_s, (unsigned)c.max_s, (unsigned)c.rest_s,
                          (unsigned)k.credit, k.entries, k.secs, k.bounded, k.yields, k.behind_s, k.last_in_s, k.ovf);
        return 0;
    }
    if (strcmp(sub, "valve") == 0 && argc <= 5) {
        /* The proven table's valve (coex_policy_valve.h): its state in
         * every build; on, off, the wide share or its marks until the next
         * restart in development builds. */
        if (argc > 2 && !CONFIG_BRIDGE_DEV_COMMANDS) {
            cfg_console_reply(false, "coex valve: the switches are in development builds only "
                                     "(CONFIG_BRIDGE_DEV_COMMANDS)");
            return 0;
        }
        int32_t v[3] = { 0 };
        uint32_t u[3] = { 0 };
        tune_form_t form = TUNE_ON_OFF;
        bool ok = true;
        if (argc == 3) {
            if (strcmp(argv[2], "on") == 0 || strcmp(argv[2], "off") == 0) {
                v[0] = strcmp(argv[2], "on") == 0;
            } else {
                form = TUNE_VALVE_PCT;
                ok = cfg_parse_uint(argv[2], CXP_PCT_MIN, CXP_PCT_MAX, &u[0]);
                v[0] = (int32_t)u[0];
            }
        } else if (argc == 4) {
            /* "heavy PCT" (the share while no audio is due) or "switch MS"
             * (HEAVY ends this long before the first play time; 0: off). */
            if (strcmp(argv[2], "heavy") == 0) {
                form = TUNE_VALVE_HEAVY;
                ok = cfg_parse_uint(argv[3], CXP_PCT_MIN, CXP_IMAGE_PCT_MAX, &u[0]);
            } else {
                form = TUNE_VALVE_SWITCH;
                ok = strcmp(argv[2], "switch") == 0 && cfg_parse_uint(argv[3], 0, 10000, &u[0]);
            }
            v[0] = (int32_t)u[0];
        } else if (argc == 5) {
            form = TUNE_VALVE_MARKS;
            for (unsigned i = 0; i < 3 && ok; i++) {
                ok = cfg_parse_uint(argv[2 + i], i == 0 ? 0 : 1, 30000, &u[i]);
                v[i] = (int32_t)u[i];
            }
            ok = ok && v[1] > v[0];
        }
        if (!ok) {
            cfg_console_reply(false, "usage: coex valve [on|off | PCT(%u..%u) | heavy PCT(%u..%u) | switch MS(0..10000) | "
                                     "LOW_MS UP_MS DROP_MS (LOW < UP)]",
                              (unsigned)CXP_PCT_MIN, (unsigned)CXP_PCT_MAX, (unsigned)CXP_PCT_MIN,
                              (unsigned)CXP_IMAGE_PCT_MAX);
            return 0;
        }
        if (argc > 2 && !run_switch("valve", CMD_VALVE, form, v, 3)) {
            return 0;
        }
        xSemaphoreTake(s_mx, portMAX_DELAY);
        const cxp_t *q = &s_m->g.p;
        const cxv_t vs = q->valve;
        const cxv_cfg_t vc = q->valve_cfg;
        bool on = q->valve_on;
        uint8_t pct = q->valve_pct;
        uint8_t hpct = q->valve_heavy_pct;
        int32_t held = q->prev.ss_lead_ms;
        bool held_ok = q->prev.ss_lead_valid;
        xSemaphoreGive(s_mx);
        cfg_console_reply(true,
                          "coex valve %s state=%s wide=%u%% held=%" PRId32 "ms%s low=%" PRId32 " up=%" PRId32
                          " drop=%" PRId32 " heavy=%u%% switch=%" PRId32 "ms hold=%us starts=%" PRIu32
                          " ups=%" PRIu32 " falls=%" PRIu32 " wide_s=%" PRIu32 " last_up=%" PRIu32 "s max_up=%" PRIu32 "s heavy=%" PRIu32 "/%" PRIu32 "/%" PRIu32
                          " heavy_s=%" PRIu32 " sw_lead=%" PRId32 "ms",
                          on ? "on" : "off", cxv_state_name(vs.st), (unsigned)pct, held, held_ok ? "" : "(unknown)",
                          vc.low_ms, vc.up_ms, vc.drop_ms, (unsigned)hpct, vc.switch_ms, (unsigned)vs.hold_s, vs.starts, vs.ups, vs.falls, vs.wide_s, vs.last_up_s, vs.max_up_s, vs.heavies, vs.direct, vs.shorts, vs.heavy_s,
                          vs.last_switch_lead_ms == INT32_MIN ? -1 : vs.last_switch_lead_ms);
        return 0;
    }
#if CXP_TT
    if (strcmp(sub, "ticktock") == 0 && argc <= 3) {
        if (argc == 3) {
            int32_t f = strcmp(argv[2], "on") == 0 ? 1 : strcmp(argv[2], "off") == 0 ? 0 : strcmp(argv[2], "auto") == 0 ? -1 : 2;
            if (!CONFIG_BRIDGE_DEV_COMMANDS) {
                cfg_console_reply(false, "coex ticktock: follows the policy (switch in development builds only)");
                return 0;
            }
            if (f == 2) {
                cfg_console_reply(false, "usage: coex ticktock [on|off|auto]");
                return 0;
            }
            if (!run_switch("ticktock", CMD_TICKTOCK, TUNE_ON_OFF, &f, 1)) {
                return 0;
            }
        }
        char line[256];
        ctt_text(line, sizeof(line));
        cfg_console_reply(true, "coex ticktock %s", line);
        return 0;
    }
#endif
    if (CONFIG_BRIDGE_COEX_POLICY_TEST_GUARDS && argc == 2 && strcmp(sub, "recheck") == 0) {
        run_in_task("recheck", CMD_RECHECK, 0, 0, 0, false, CXP_HOLD_LEVEL_KEEP);
        return 0;
    }
    cfg_console_reply(false, COEX_USAGE);
    return 0;
}

static const esp_console_cmd_t s_coex_cmd = {
    .command = "coex",
    .help = "Coexistence policy: state, candidates and the speaker's record; the setting auto|stock; "
            "diagnostics (hold an own table, lead write, trace)",
    .hint = "[auto|stock|hold N PCT [s] [LEVEL]|hold off|lead on|off|trace [on|off]]",
    .func = cmd_coex,
};

/* --- Start ---------------------------------------------------------------------------- */

esp_err_t coex_policy_init(const coex_policy_io_t *io)
{
    if (s_started) {
        return ESP_ERR_INVALID_STATE;
    }
    cxg_cfg_t cfg = {
        .mss = CONFIG_LWIP_TCP_MSS,
        .wnd = CONFIG_LWIP_TCP_WND_DEFAULT,
        .table_cfg = CONFIG_BRIDGE_COEX_POLICY_TABLE,
        .lead_cfg = CONFIG_BRIDGE_COEX_POLICY_LEAD,
        .stock = cfg_get_coex_stock(),
        .trace = COEX_TRACE && CONFIG_BRIDGE_COEX_POLICY_TRACE_BOOT,
    };
    s_m = heap_caps_calloc(1, sizeof(*s_m), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_m == NULL) {
        s_m = calloc(1, sizeof(*s_m));
        if (s_m == NULL) {
            return ESP_ERR_NO_MEM;
        }
        ESP_LOGW(TAG, "no external memory for the policy's state: %u bytes of internal RAM taken",
                 (unsigned)sizeof(*s_m));
    }
    cxt_ring_t *ring = NULL;
    if (COEX_TRACE) {
        cxt_rec_t *rec = heap_caps_calloc(CONFIG_BRIDGE_COEX_POLICY_TRACE_RECORDS, sizeof(cxt_rec_t),
                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (rec != NULL) {
            cxt_ring_init(&s_ring, rec, CONFIG_BRIDGE_COEX_POLICY_TRACE_RECORDS);
            ring = &s_ring;
        } else {
            ESP_LOGW(TAG, "trace: no external memory for %u records; no trace", CONFIG_BRIDGE_COEX_POLICY_TRACE_RECORDS);
        }
    }
    cxg_init(&s_m->g, &cfg, io, note, NULL, ring);
    s_mx = xSemaphoreCreateMutex();
    s_cmd_mx = xSemaphoreCreateMutex();
    s_cmd_done = xSemaphoreCreateBinary();
    s_q = xQueueCreate(COEX_QUEUE_LEN, sizeof(ev_t));
    if (s_mx == NULL || s_cmd_mx == NULL || s_cmd_done == NULL || s_q == NULL) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, NULL);
    if (err == ESP_OK) {
        err = esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, NULL);
    }
    if (err != ESP_OK) {
        return err;
    }
    if (wifi_is_ready()) {
        /* The station associated and got its address before the handlers
         * were registered: those events are not repeated. */
        post_id(EV_WIFI_ASSOC);
        post_id(EV_WIFI_IP);
    }
    err = cfg_on_change(on_cfg, NULL);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "setting listener: %s; coex auto|stock applies after a restart", esp_err_to_name(err));
    }
    cfg_console_register(&s_coex_cmd);
    cfg_status_register(status_field, NULL);
    if (xTaskCreatePinnedToCore(coex_task, "coex", COEX_TASK_STACK, NULL, COEX_TASK_PRIO, NULL, COEX_TASK_CORE) !=
        pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    s_started = true;
    ESP_LOGI(TAG, "policy started: table %s, lead %s, setting %s, network task priority %u (%u with an own table)",
             CONFIG_BRIDGE_COEX_POLICY_TABLE && cxr_present() ? "on" : "off",
             CONFIG_BRIDGE_COEX_POLICY_LEAD ? "on" : "off",
             cfg.stock ? "stock" : "auto", (unsigned)CONFIG_LWIP_TCPIP_TASK_PRIO,
             (unsigned)(CONFIG_BRIDGE_COEX_POLICY_TCPIP_PRIO ? COEX_TCPIP_PRIO_OWN : CONFIG_LWIP_TCPIP_TASK_PRIO));
    return ESP_OK;
}
