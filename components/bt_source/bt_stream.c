/*
 * Stream task: one encoded packet per deadline.
 *
 * External codec mode leaves all pacing to the application: the stack sends
 * every buffer at once. The task keeps absolute deadlines on the esp_timer
 * clock, advanced by the codec's packet plan (codec_plan_next() carries its
 * rounding remainder, so the long-run rate is exactly the stream's rate).
 *
 * PCM comes from the pipe in its own format. 24-bit samples go to the
 * encoder unchanged when the codec carries them (aptX HD, encode_s24);
 * for any other codec they are reduced to 16 bits in the PCM buffer first
 * (codec_pcm_s24_to_s16(): rounded, not dithered). A pipe at another rate
 * than the negotiated configuration is not read at all (silence is sent):
 * its audio would play at the wrong speed. The rates are compared per
 * packet: after a rate change of the link the application retunes the pipe
 * to the new rate, and its audio flows from the next packet on.
 *
 * Each packet is prepared (PCM read, encoded, put in a stack buffer) right
 * after the previous one was sent, and sent when its deadline comes. Sending
 * happens at the deadline itself, independent of how long the encoder takes,
 * as long as preparing a packet takes less than one packet interval.
 *
 * Waiting: an esp_timer one-shot at the deadline notifies the task. Nothing
 * busy-waits, so the idle task of this core keeps running and its watchdog
 * stays fed. The timer is dispatched from the timer interrupt, which only
 * interrupt-masked sections can delay: dispatched by the esp_timer task,
 * which sits on core 0 below the Wi-Fi and Bluetooth controller tasks, the
 * wake-up would be delayed for as long as those run.
 *
 * Instrumentation: per statistics window the maxima of the timer callback's
 * lateness and of each part of the work (pipe read, encode, buffer
 * allocation, send), so a late or slow packet can be attributed.
 *
 * Lateness: a wake-up after the deadline is counted (histogram, maximum).
 * When it is so late that catching up would mean sending a run of packets
 * back to back, the deadline base is moved to now instead: such a run
 * overflows the stack's queue and the speaker's buffer, and both drop
 * packets without notice. The speaker hears one gap rather than repeated
 * losses, and the progress timeline moves with the new base.
 *
 * Sending: the stream task hands each packet to the sender task at its
 * deadline and never waits for the stack. A packet the stack refuses
 * because its queue is full is held by the sender and offered again (see
 * the sender task below), so the schedule is never stretched to wait for
 * room.
 *
 * Stand-in stream (CONFIG_BT_SOURCE_STANDIN, no link): every packet is
 * prepared as usual (its buffer from the heap, see buff_alloc()) and, at
 * its deadline, counted and freed instead of sent; it counts as sent in
 * the statistics.
 *
 * Codecs with levels (LDAC): before every packet plan_refresh() brings the
 * encoder and the plan to the level wanted (set by the bt_source task at
 * any time); the frames per packet change with the level, the buffers are
 * sized for the largest plan at the start of the stream.
 *
 * PCM buffer: sized for the stream's plan at its start, given back and
 * allocated again when a stream needs another size or memory kind, so a
 * large LDAC buffer does not stay allocated during an aptX stream.
 */

#include <limits.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "bt_pcm_own.h"
#include "bt_pcm_place.h"
#include "bt_tx_hold.h"
#include "bt_source_priv.h"

static const char *TAG = "bt_stream";

#if !CONFIG_ESP_TIMER_SUPPORTS_ISR_DISPATCH_METHOD
#error "the stream task's deadline timer needs CONFIG_ESP_TIMER_SUPPORTS_ISR_DISPATCH_METHOD (see bt_stream.c)"
#endif

/*
 * Beyond this lateness the deadline base is moved instead of catching up.
 * Moving it shifts the stream's timeline, which the Sendspin player sees as
 * a loss of sync; catching up sends the packets that are due at once, a
 * run that overflows the stack's queue and the speaker's buffer.
 */
#define RESYNC_US        50000

/*
 * Sender task. The stack's send call takes the lock of its transmit queue,
 * which the stack's own task also takes. That task runs on the radio core
 * below the Wi-Fi and controller tasks, so it can be preempted while it
 * holds the lock, for tens of milliseconds when Wi-Fi is busy, and a stream
 * task that waited there would miss its schedule: the sink's clock then
 * moves, which the player sees as a loss of sync. The stream task
 * therefore only queues each packet; a task of its own, one priority lower
 * on the same core, makes the stack call and accounts its refusals. The
 * task is created at the first stream start.
 */
#define TXQ_CAP          64      /* the queue's size, above TX_WAIT_DEPTH */
#define TX_STACK         2560    /* under 1.2 KB used */

/*
 * Wait instead of drop. Freeing a packet the stack refuses because its
 * audio queue is full would turn a short absence of the sink, or a stretch
 * in which the radio gives Wi-Fi the air, into lost audio although the
 * average air time carries every packet. The sender keeps the refused
 * packet instead and offers it again as soon as the stack's data path
 * takes a packet from its queue (link-time hook below, plus a backstop
 * timeout), while the stream task goes on queueing: the absence turns into
 * delay in the sender's queue. When the deficit lasts and the sender's
 * queue reaches TX_WAIT_DEPTH packets, the packet held is dropped whole
 * and counted; the stream task never blocks. The depth bounds the added
 * delay (one packet interval each) against the length of the gaps it
 * bridges.
 */
#define TX_WAIT_DEPTH    24
#define TX_WAIT_BACKSTOP_MS 20
#define STOP_LIMIT_MS 10000   /* bt_stream_stop(): longest wait for the stream task */
_Static_assert(TX_WAIT_DEPTH > 0 && TX_WAIT_DEPTH <= TXQ_CAP - 4, "the sender's queue holds the wait depth");
static volatile bool s_tx_waiting;
static struct {
    uint32_t waits, wakes, wait_max_us, hwm, overflow, saved;
} s_txw;
static struct {
    QueueHandle_t q;
    TaskHandle_t task;
    SemaphoreHandle_t drained;
    esp_a2d_conn_hdl_t conn;
    volatile bool refused;       /* the stack has no started stream any more */
    uint32_t send_max_us;        /* longest stack call, since the last read */
    uint32_t qfull;              /* packets dropped on a full queue */
    uint32_t depth_max;          /* deepest queue seen, since the last read */
} s_tx;
/* The AAC library's calls, whose stack need is several times this, run on
 * a helper task of their own (codec_aac.c). */
#define STACK_SIZE       4096
#define NOTIFY_TIMER     (1u << 0)
#define NOTIFY_CMD       (1u << 1)

const uint32_t bt_source_late_hist_edges_us[BT_SOURCE_LATE_HIST_BINS - 1] = {
    250, 500, 1000, 2000, 5000, 10000, 15000,
};

enum { CMD_NONE = 0, CMD_START, CMD_STOP };

typedef struct {
    esp_a2d_audio_buff_t *buf;  /* NULL: nothing to send for this slot */
    uint32_t frames;            /* PCM frames the slot covers */
    uint32_t real;              /* of which read from the pipe */
    uint32_t inc_us;            /* slot duration */
} pkt_t;

static struct {
    TaskHandle_t task;
    esp_timer_handle_t timer;      /* dispatched from the interrupt */
    bool armed;                    /* started at least once */
    volatile int64_t fired_us;     /* when a timer callback last ran */
    SemaphoreHandle_t stopped;
    portMUX_TYPE lock;

    int cmd;                       /* under lock */
    bt_stream_params_t params;     /* written by bt_stream_start() before CMD_START */
    volatile bool running;
    bt_pcm_own_t pcm_own;          /* who may free s.pcm (bt_pcm_own.h), under s.lock */
    volatile bool stalled;

    audio_pipe_t *pipe;            /* under lock */
    bt_source_progress_cb_t progress_cb;
    void *progress_ctx;

    void *pcm;
    size_t pcm_cap_bytes;
    bool pcm_ext;                  /* pcm is in external RAM */
    volatile bool pcm_fallback;    /* pcm is in external RAM because internal RAM had no room */
    bool pull;                     /* the running stream's encoder fetches its frames itself (no pcm) */
    unsigned level;                /* codecs with levels: level in force; UINT_MAX before the first refresh */
    volatile uint32_t cur_fpp;     /* codecs with levels: frames per packet of the plan in force */
    audio_pipe_t *run_pipe;        /* pipe of the running stream, or NULL (silence) */
    unsigned run_bits;             /* its sample width, 16 or 24 */
    uint32_t rtp_ts;
    int64_t enc_delay_us;          /* the encoder's look-ahead of the running stream (codec_ops_t delay_frames) */

    bt_source_progress_t progress; /* under lock */
    bt_source_stats_t st;          /* stream fields only, under lock */
    uint64_t win_work_sum;
    uint64_t win_enc_sum;
#if CONFIG_BT_SOURCE_STANDIN
    uint32_t standin_packets;      /* under lock */
    uint64_t standin_octets;
#endif
} s = {
    .lock = portMUX_INITIALIZER_UNLOCKED,
};

static void tx_task(void *arg);

/*
 * Packets prepared ahead of their release. Normally one: a packet is
 * prepared right after the previous one went out and released at its own
 * slot. With the coexistence policy's tick-tock (coex_tt_enc(),
 * coex_policy_tt.h; a weak reference, absent in images without it) a
 * stream above 48 kHz prepares more ahead before the Wi-Fi window and none
 * inside it while the proven own table is in force, so the encoder leaves
 * the processor to the reception while the window is open. Every packet is
 * still released at its slot by this task's clock: the schedule, the
 * timestamps and the progress reported to the player do not move. A
 * stream at 44.1 or 48 kHz keeps the single packet and does not ask.
 */
#define AHEAD_CAP 16u
extern int coex_tt_enc(int64_t now_us, uint32_t have, uint32_t pkt_us, uint32_t cap, uint32_t *target)
    __attribute__((weak));
static volatile uint32_t s_ahead_n;   /* packets prepared, not yet released (for diagnostics) */

static bool tx_ready(void)
{
    if (s_tx.task != NULL) {
        return true;
    }
    if (s_tx.q == NULL) {
        s_tx.q = xQueueCreate(TXQ_CAP, sizeof(esp_a2d_audio_buff_t *));
    }
    if (s_tx.drained == NULL) {
        s_tx.drained = xSemaphoreCreateBinary();
    }
    if (s_tx.q == NULL || s_tx.drained == NULL ||
        xTaskCreatePinnedToCore(tx_task, "bt_send", TX_STACK, NULL, uxTaskPriorityGet(s.task) - 1, &s_tx.task,
                                xTaskGetCoreID(s.task)) != pdPASS) {
        ESP_LOGE(TAG, "no memory for the sender task");
        return false;
    }
    return true;
}

static void IRAM_ATTR on_timer(void *arg)
{
    (void)arg;
    s.fired_us = esp_timer_get_time();
    BaseType_t woken = pdFALSE;
    xTaskNotifyFromISR(s.task, NOTIFY_TIMER, eSetBits, &woken);
    if (woken == pdTRUE) {
        esp_timer_isr_dispatch_need_yield();
    }
}

static int peek_cmd(void)
{
    portENTER_CRITICAL(&s.lock);
    int c = s.cmd;
    portEXIT_CRITICAL(&s.lock);
    return c;
}

/*
 * The next command. A start is taken together with the PCM buffer
 * (bt_pcm_own.h): while a release frees the buffer, the start stays
 * pending and CMD_NONE is returned with *retry set.
 */
static int take_cmd(bool *retry)
{
    *retry = false;
    portENTER_CRITICAL(&s.lock);
    int c = s.cmd;
    if (c == CMD_START && !bt_pcm_own_stream_begin(&s.pcm_own)) {
        c = CMD_NONE;
        *retry = true;
    } else {
        s.cmd = CMD_NONE;
    }
    portEXIT_CRITICAL(&s.lock);
    return c;
}

static void post_cmd(int c)
{
    portENTER_CRITICAL(&s.lock);
    s.cmd = c;
    portEXIT_CRITICAL(&s.lock);
    xTaskNotify(s.task, NOTIFY_CMD, eSetBits);
}

/* Sleep until `deadline`; false if a command arrived first. */
static bool wait_until(int64_t deadline)
{
    for (;;) {
        if (peek_cmd() != CMD_NONE) {
            return false;
        }
        int64_t now = esp_timer_get_time();
        if (now >= deadline) {
            return true;
        }
        if (s.armed) {
            esp_timer_stop(s.timer);
        }
        s.armed = true;
        s.fired_us = 0;
        esp_timer_start_once(s.timer, (uint64_t)(deadline - now));
        uint32_t bits;
        /* The timeout only guards against a lost notification. */
        xTaskNotifyWait(0, UINT32_MAX, &bits, pdMS_TO_TICKS(100));
    }
}

typedef struct {
    uint32_t read_us, enc_us, alloc_us;
} prep_times_t;

/* Codecs with levels: bring encoder and plan to the level wanted. */
static void refresh_level(bt_stream_params_t *p)
{
    unsigned level;
    uint32_t bps;
    if (p->ops->plan_refresh == NULL || !p->ops->plan_refresh(p->enc, &p->plan, &level, &bps)) {
        return;
    }
    s.cur_fpp = p->plan.pattern[0];
    portENTER_CRITICAL(&s.lock);
    if (s.level != UINT_MAX && level > s.level) {
        s.st.level_down++;
    } else if (s.level != UINT_MAX && level < s.level) {
        s.st.level_up++;
    }
    s.level = level;
    s.st.ldac_level = (uint8_t)level;
    s.st.ldac_kbps = (uint16_t)((bps + 500u) / 1000u);
    portEXIT_CRITICAL(&s.lock);
}

/* Largest packet of the plan in force, in PCM frames. */
static uint32_t plan_frames_in_force(const codec_plan_t *plan)
{
    uint32_t f = 0;
    for (unsigned i = 0; i < plan->len; i++) {
        if (plan->pattern[i] > f) {
            f = plan->pattern[i];
        }
    }
    return f;
}

/*
 * The PCM buffer holds one packet; a stream whose encoder fetches its
 * frames itself (pull_choose()) has none. A codec with levels (LDAC) packs more
 * frames into a packet at a lower level. At the start of a stream the
 * buffer is sized for the next lower level as well when internal RAM has
 * room for it with the radio stacks' reserve kept (bt_pcm_place.h), so the
 * usual first drop of the level needs no growth; without that room it is
 * sized for the level in force. It grows between two packets when a lower
 * level needs more, and is not shrunk while the stream runs, so a link
 * that moves back and forth does not reallocate each time. At the start
 * and on a growth alike, the buffer goes to internal RAM when a block of
 * its size exists and the reserve stays free after it; otherwise to PSRAM,
 * at a higher cost per packet, which the statistics show. A stream that
 * starts at a low level (large packets) on a tight heap thus plays from
 * PSRAM instead of leaving the radio stacks too little internal heap.
 */
static bool pcm_fit(const bt_stream_params_t *p, bool at_start)
{
    const size_t fb = audio_pipe_frame_bytes_for(s.run_bits);
    const size_t in_force = (size_t)plan_frames_in_force(&p->plan) * fb;
    /* While the stream runs, a buffer that holds the level in force is kept
     * where it is (also one that went to external RAM for want of internal
     * room); a stream start places it again. */
    if (!at_start && s.pcm != NULL && s.pcm_cap_bytes >= in_force) {
        return true;
    }
    if (in_force == 0) {
        return false;
    }
    heap_caps_free(s.pcm);
    s.pcm_cap_bytes = 0;
    s.pcm = NULL;
    size_t need = in_force;
    const size_t free_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (at_start) {
        need = bt_pcm_start_bytes(in_force, (size_t)p->plan.max_frames * fb, free_int, largest, BT_PCM_INT_RESERVE);
    }
    if (bt_pcm_fits_internal(need, free_int, largest, BT_PCM_INT_RESERVE)) {
        s.pcm = heap_caps_malloc(need, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    /*
     * Without room inside, the stream still plays with the buffer in
     * external RAM, at a higher cost per packet; the statistics show it.
     */
    s.pcm_ext = s.pcm_fallback = false;
    if (s.pcm == NULL) {
        s.pcm = heap_caps_malloc(need, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        s.pcm_ext = s.pcm_fallback = s.pcm != NULL;
        if (s.pcm != NULL) {
            ESP_LOGW(TAG, "PCM buffer (%u B) in external RAM: no room in internal RAM (largest block %u B)",
                     (unsigned)need, (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        }
    }
    if (s.pcm == NULL) {
        ESP_LOGE(TAG, "no memory for the PCM buffer (%u B)", (unsigned)need);
        return false;
    }
    s.pcm_cap_bytes = need;
    ESP_LOGI(TAG, "PCM buffer %s %u B in %s (level in force %u B)", at_start ? "of" : "grown to", (unsigned)need,
             s.pcm_ext ? "external RAM" : "internal RAM", (unsigned)in_force);
    return true;
}

/*
 * Packet buffers. Without a started stream the stack gives none (it sizes
 * the header in front of the payload from that stream), so a stand-in
 * packet takes one of the same payload size from the heap the stack's
 * allocator prefers (external RAM first, then internal), zeroed as the
 * stack's is.
 */
static esp_a2d_audio_buff_t *buff_alloc(const bt_stream_params_t *p, uint16_t size)
{
#if CONFIG_BT_SOURCE_STANDIN
    if (p->standin) {
        esp_a2d_audio_buff_t *b = heap_caps_calloc_prefer(1, sizeof(*b) + size, 2, MALLOC_CAP_DEFAULT | MALLOC_CAP_SPIRAM,
                                                          MALLOC_CAP_DEFAULT | MALLOC_CAP_INTERNAL);
        if (b != NULL) {
            b->buff_size = size;
            b->data = (uint8_t *)(b + 1);
        }
        return b;
    }
#endif
    (void)p;
    return esp_a2d_audio_buff_alloc(size);
}

static void buff_free(const bt_stream_params_t *p, esp_a2d_audio_buff_t *b)
{
#if CONFIG_BT_SOURCE_STANDIN
    if (p->standin) {
        heap_caps_free(b);
        return;
    }
#endif
    (void)p;
    esp_a2d_audio_buff_free(b);
}

/*
 * Frame source of an encoder that fetches its frames itself
 * (codec_ops_t encode_pull_s24): the pipe of the packet, or silence when
 * there is none or it runs at another rate, as prepare() reads it for a
 * packet-sized buffer. The time spent reading is summed for the
 * statistics.
 */
typedef struct {
    audio_pipe_t *pipe;
    uint32_t us;
} pull_ctx_t;

static uint32_t pull_frames(void *arg, int32_t *pcm, uint32_t n)
{
    pull_ctx_t *pc = arg;
    const int64_t t0 = esp_timer_get_time();
    uint32_t real = 0;
    if (pc->pipe != NULL) {
        real = (uint32_t)audio_pipe_read(pc->pipe, pcm, n);
    } else {
        memset(pcm, 0, (size_t)n * AUDIO_PIPE_CHANNELS * sizeof(int32_t));
    }
    pc->us += (uint32_t)(esp_timer_get_time() - t0);
    return real;
}

/*
 * Whether the stream's encoder fetches its frames itself: a back end that
 * can, with 24-bit samples (the only width it takes that way). The
 * packet-sized PCM buffer is then not needed, and is released.
 */
static bool pull_choose(const bt_stream_params_t *p)
{
    return s.run_bits == 24 && p->ops->encode_pull_s24 != NULL && p->ops->pull_ready != NULL &&
           p->ops->pull_ready(p->enc);
}

static void prepare(bt_stream_params_t *p, pkt_t *pkt, prep_times_t *tm)
{
    refresh_level(p);
    if (!s.pull && !pcm_fit(p, false)) {
        /* No memory at all for the level in force: the packet is not sent. */
        pkt->frames = codec_plan_next(&p->plan, &pkt->inc_us);
        pkt->buf = NULL;
        *tm = (prep_times_t){ 0 };
        s.rtp_ts += pkt->frames;
        return;
    }
    pkt->frames = codec_plan_next(&p->plan, &pkt->inc_us);
    pkt->buf = NULL;
    *tm = (prep_times_t){ 0 };
    int64_t t0 = esp_timer_get_time();

    audio_pipe_t *pipe = s.run_pipe;
    /*
     * A pipe at another rate than the link's is not read: its audio would
     * play at the wrong speed. Checked per packet, so a pipe retuned to the
     * link's rate after the stream started (a rate change of the link
     * finishes before the application retunes the pipe) is read from the
     * next packet on, without a new stream start.
     */
    if (pipe != NULL && audio_pipe_rate(pipe) != p->plan.rate_hz) {
        pipe = NULL;
    }
    pull_ctx_t pc = { .pipe = pipe, .us = 0 };
    if (s.pull) {
        pkt->real = 0;   /* counted as the encoder fetches the frames */
    } else if (pipe != NULL) {
        pkt->real = (uint32_t)audio_pipe_read(pipe, s.pcm, pkt->frames);
    } else {
        memset(s.pcm, 0, (size_t)pkt->frames * audio_pipe_frame_bytes_for(s.run_bits));
        pkt->real = 0;
    }

    uint32_t ts = s.rtp_ts;
    s.rtp_ts += pkt->frames;

    int64_t t1 = esp_timer_get_time();
    tm->read_us = (uint32_t)(t1 - t0);
    /*
     * A codec whose packets must be allocated at their exact length (the
     * stack sizes the header in front of an AAC unit from the buffer) is
     * encoded first and allocated after; the others are allocated first and
     * encoded straight into the buffer.
     */
    const bool after = p->ops->alloc_after_encode;
    esp_a2d_audio_buff_t *buf = NULL;
    if (!after) {
        buf = buff_alloc(p, p->plan.max_payload);
    }
    int64_t t2 = esp_timer_get_time();
    tm->alloc_us = (uint32_t)(t2 - t1);
    if (!after && buf == NULL) {
        portENTER_CRITICAL(&s.lock);
        s.st.alloc_fail++;
        portEXIT_CRITICAL(&s.lock);
        return;
    }
    uint8_t *out = after ? NULL : buf->data;
    size_t out_cap = after ? 0 : buf->buff_size;
    uint32_t consumed = 0;
    uint16_t nf = 0;
    int n;
    if (s.pull) {
        uint32_t real = 0;
        n = p->ops->encode_pull_s24(p->enc, pull_frames, &pc, pkt->frames, out, out_cap, &consumed, &nf, &real);
        pkt->real = real;
    } else if (s.run_bits == 24 && p->ops->encode_s24 != NULL) {
        n = p->ops->encode_s24(p->enc, (const int32_t *)s.pcm, pkt->frames, out, out_cap, &consumed, &nf);
    } else {
        if (s.run_bits == 24) {
            codec_pcm_s24_to_s16(s.pcm, (size_t)pkt->frames * AUDIO_PIPE_CHANNELS);
        }
        n = p->ops->encode(p->enc, (const int16_t *)s.pcm, pkt->frames, out, out_cap, &consumed, &nf);
    }
    tm->enc_us = (uint32_t)(esp_timer_get_time() - t2);
    if (s.pull) {
        /* The reading happened inside the encoder call: count it as reading, as for the other path. */
        tm->read_us += pc.us;
        tm->enc_us = tm->enc_us > pc.us ? tm->enc_us - pc.us : 0;
    }
    if (n <= 0 || consumed != pkt->frames) {
        if (buf != NULL) {
            buff_free(p, buf);
        }
        portENTER_CRITICAL(&s.lock);
        s.st.encode_fail++;
        portEXIT_CRITICAL(&s.lock);
        return;
    }
    if (after) {
        int64_t t3 = esp_timer_get_time();
        buf = buff_alloc(p, (uint16_t)n);
        if (buf != NULL && p->ops->take(p->enc, buf->data, buf->buff_size) != n) {
            buff_free(p, buf);
            buf = NULL;
            portENTER_CRITICAL(&s.lock);
            s.st.encode_fail++;
            portEXIT_CRITICAL(&s.lock);
            return;
        }
        tm->alloc_us += (uint32_t)(esp_timer_get_time() - t3);
        if (buf == NULL) {
            portENTER_CRITICAL(&s.lock);
            s.st.alloc_fail++;
            portEXIT_CRITICAL(&s.lock);
            return;
        }
    }
    buf->data_len = (uint16_t)n;
    buf->number_frame = nf;
    buf->timestamp = ts;
    pkt->buf = buf;
}

static unsigned late_bin(int64_t late_us)
{
    unsigned i = 0;
    while (i < BT_SOURCE_LATE_HIST_BINS - 1 && late_us > (int64_t)bt_source_late_hist_edges_us[i]) {
        i++;
    }
    return i;
}

static void run_stream(void)
{
    bt_stream_params_t p = s.params;

    /* The pipe is only replaced while no stream runs (bt_source stops it first). */
    portENTER_CRITICAL(&s.lock);
    audio_pipe_t *pipe = s.pipe;
    portEXIT_CRITICAL(&s.lock);
    s.run_pipe = pipe;
    s.run_bits = pipe != NULL ? audio_pipe_bits(pipe) : 16;
    if (pipe != NULL && audio_pipe_rate(pipe) != p.plan.rate_hz) {
        ESP_LOGW(TAG, "pipe at %u Hz, link at %u Hz: silence until the pipe runs at the link's rate",
                 (unsigned)audio_pipe_rate(pipe), (unsigned)p.plan.rate_hz);
    }

    p.ops->reset(p.enc);
    codec_plan_restart(&p.plan);
    s.rtp_ts = 0;
    /* A frame leaves an encoder with look-ahead that much later: the progress times include it. */
    s.enc_delay_us = p.ops->delay_frames != NULL && p.plan.rate_hz != 0
                         ? (int64_t)(((uint64_t)p.ops->delay_frames(p.enc) * 1000000u + p.plan.rate_hz / 2) /
                                     p.plan.rate_hz)
                         : 0;
    s.stalled = false;
    s.level = UINT_MAX;
    s.cur_fpp = 0;
    portENTER_CRITICAL(&s.lock);
    s.st.ldac_level = 0xff;
    s.st.ldac_kbps = 0;
    portEXIT_CRITICAL(&s.lock);
    if (p.ops->plan_refresh != NULL) {
        refresh_level(&p);  /* the level the stream starts at: sizes the PCM buffer */
    }
    s.pull = pull_choose(&p);
    if (s.pull) {
        heap_caps_free(s.pcm);
        s.pcm = NULL;
        s.pcm_cap_bytes = 0;
        s.pcm_ext = false;
        s.pcm_fallback = false;
    } else if (!pcm_fit(&p, true)) {
        s.stalled = true;
        return;
    }

    bool use_tx = true;
#if CONFIG_BT_SOURCE_STANDIN
    use_tx = !p.standin;
#endif
    if (use_tx) {
        if (!tx_ready()) {
            s.stalled = true;   /* as without a PCM buffer: no packet could reach the stack */
            return;
        }
        s_tx.conn = p.conn;
        s_tx.refused = false;
    }

    portENTER_CRITICAL(&s.lock);
    s.st.stream_starts++;
    s.progress.stream_id++;
    s.progress.real_frames = 0;
    s.progress.silence_frames = 0;
    s.progress.real_end_us = 0;
    s.progress.end_us = 0;
    portEXIT_CRITICAL(&s.lock);

    ESP_LOGI(TAG, "stream started: %s, %u Hz, %u-bit samples to the encoder, %u frames per packet, %u octets max%s",
             p.ops->name, (unsigned)p.plan.rate_hz, bt_stream_enc_bits(p.ops, s.run_bits), p.plan.pattern[0],
             p.plan.max_payload,
             s.pull ? ", frames fetched by the encoder" : s.pcm_ext ? ", PCM buffer in external RAM" : "");

    /* Packets prepared ahead: a ring in internal RAM for a stream above
     * 48 kHz with tick-tock present, otherwise the single one. */
    pkt_t one;
    pkt_t *ring = &one;
    uint32_t cap = 1, rh = 0, rn = 0;
    const bool tt = coex_tt_enc != NULL && p.plan.rate_hz > 48000u;
    if (tt) {
        pkt_t *r = heap_caps_malloc(AHEAD_CAP * sizeof(pkt_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (r != NULL) {
            ring = r;
            cap = AHEAD_CAP;
        }
    }
    pkt_t pkt;
    prep_times_t tm;
    prepare(&p, &ring[0], &tm);
    rn = 1;
    s_ahead_n = rn;
    uint32_t prep_us = tm.read_us + tm.enc_us + tm.alloc_us;
    int64_t deadline = esp_timer_get_time() + 1000;

    for (;;) {
        if (!wait_until(deadline)) {
            break;
        }
        int64_t wake = esp_timer_get_time();
        int64_t late = wake - deadline;
        int64_t fired = s.fired_us;
        int64_t timer_late = fired != 0 ? fired - deadline : late;
        bool resync = false;
        if (late > (int64_t)RESYNC_US) {
            resync = true;
            deadline = wake;
        }

        pkt = ring[rh];
        rh = (rh + 1u) % cap;
        rn--;
        s_ahead_n = rn;

        esp_err_t err = ESP_OK;
        int64_t ts0 = esp_timer_get_time();
        if (pkt.buf != NULL) {
#if CONFIG_BT_SOURCE_SBC_SELFTEST
            bt_sbctest_capture(pkt.buf->data, pkt.buf->data_len, pkt.buf->number_frame, pkt.buf->timestamp);
#endif
#if CONFIG_BT_SOURCE_STANDIN
            if (p.standin) {
                /* No link: the packet is counted where the stack would take it. */
                portENTER_CRITICAL(&s.lock);
                s.standin_packets++;
                s.standin_octets += pkt.buf->data_len;
                portEXIT_CRITICAL(&s.lock);
                buff_free(&p, pkt.buf);
            } else
#endif
            if (s_tx.refused) {
                esp_a2d_audio_buff_free(pkt.buf);
                err = ESP_ERR_INVALID_STATE;
            } else if (xQueueSend(s_tx.q, &pkt.buf, 0) != pdTRUE) {
                esp_a2d_audio_buff_free(pkt.buf);
                s_tx.qfull++;
                err = ESP_FAIL;
            } else {
                UBaseType_t d = uxQueueMessagesWaiting(s_tx.q);
                if (d > s_tx.depth_max) {
                    s_tx.depth_max = d;
                }
            }
            pkt.buf = NULL;
        }
        uint32_t send_us = (uint32_t)(esp_timer_get_time() - ts0);

        int64_t end = deadline + pkt.inc_us + s.enc_delay_us;
        int64_t real_end = 0;
        if (pkt.real > 0) {
            real_end = deadline + s.enc_delay_us + (int64_t)(((uint64_t)pkt.real * 1000000u + p.plan.rate_hz / 2) /
                                            p.plan.rate_hz);
        }

        portENTER_CRITICAL(&s.lock);
        if (err == ESP_OK) {
            s.st.packets_sent++;
        } else if (err == ESP_FAIL) {
            s.st.send_fail_full++;
        } else {
            s.st.send_fail_other++;
        }
        s.st.late_hist[late_bin(late)]++;
        if (late > (int64_t)BT_SOURCE_LATE_US) {
            s.st.late++;
        }
        if (late > (int64_t)s.st.win_late_max_us) {
            s.st.win_late_max_us = late > UINT32_MAX ? UINT32_MAX : (uint32_t)late;
            s.st.win_late_max_at_us = deadline;
        }
        if (timer_late > (int64_t)s.st.win_timer_late_max_us) {
            s.st.win_timer_late_max_us = timer_late > UINT32_MAX ? UINT32_MAX : (uint32_t)timer_late;
        }
        if (send_us > s.st.win_send_max_us) {
            s.st.win_send_max_us = send_us;
        }
        if (resync) {
            s.st.resyncs++;
            s.st.slip_us += late;
        }
        s.st.real_frames += pkt.real;
        s.st.silence_frames += pkt.frames - pkt.real;
        s.progress.real_frames += pkt.real;
        s.progress.silence_frames += pkt.frames - pkt.real;
        s.progress.end_us = end;
        if (pkt.real > 0) {
            s.progress.real_end_us = real_end;
        }
        bt_source_progress_cb_t cb = s.progress_cb;
        void *cb_ctx = s.progress_ctx;
        portEXIT_CRITICAL(&s.lock);

        if (cb != NULL && pkt.real > 0) {
            cb(pkt.real, real_end, cb_ctx);
        }

        if (err == ESP_ERR_INVALID_STATE) {
            /* The stack has no started stream any more (suspend or disconnect under way). */
            ESP_LOGW(TAG, "stack refused the stream (%s); waiting for the manager", esp_err_to_name(err));
            s.stalled = true;
            break;
        }

        deadline += pkt.inc_us;   /* end carries the encoder delay; the schedule does not */
        /*
         * Prepare the next packet; with tick-tock, more ahead outside the
         * window and none inside it (above the low-water mark). Packets
         * beyond the first are prepared only while they end before the
         * next release is due.
         */
        prep_times_t one_tm = { 0 };
        uint32_t enc_sum = 0;
        tm = (prep_times_t){ 0 };   /* the longest of each step this slot */
        for (;;) {
            uint32_t target = 1;
            int d = tt ? coex_tt_enc(esp_timer_get_time(), rn, pkt.inc_us, cap, &target) : (rn < 1 ? 0 : 1);
            if (d == 1 /* CTT_WAIT */ || rn >= cap) {
                break;
            }
            if (rn >= 1 && (peek_cmd() != CMD_NONE || esp_timer_get_time() + (int64_t)prep_us + 500 > deadline)) {
                break;
            }
            prepare(&p, &ring[(rh + rn) % cap], &one_tm);
            rn++;
            s_ahead_n = rn;
            prep_us = one_tm.read_us + one_tm.enc_us + one_tm.alloc_us;
            enc_sum += one_tm.enc_us;
            if (one_tm.read_us > tm.read_us) {
                tm.read_us = one_tm.read_us;
            }
            if (one_tm.alloc_us > tm.alloc_us) {
                tm.alloc_us = one_tm.alloc_us;
            }
            if (one_tm.enc_us > tm.enc_us) {
                tm.enc_us = one_tm.enc_us;
            }
        }

        uint32_t work = (uint32_t)(esp_timer_get_time() - wake);
        portENTER_CRITICAL(&s.lock);
        if (work > s.st.win_work_max_us) {
            s.st.win_work_max_us = work;
        }
        s.win_work_sum += work;
        s.st.win_packets++;
        if (tm.read_us > s.st.win_read_max_us) {
            s.st.win_read_max_us = tm.read_us;
        }
        if (tm.alloc_us > s.st.win_alloc_max_us) {
            s.st.win_alloc_max_us = tm.alloc_us;
        }
        if (tm.enc_us > s.st.win_enc_max_us) {
            s.st.win_enc_max_us = tm.enc_us;
        }
        s.win_enc_sum += enc_sum;
        portEXIT_CRITICAL(&s.lock);
    }

    while (rn > 0) {
        if (ring[rh].buf != NULL) {
            buff_free(&p, ring[rh].buf);
        }
        rh = (rh + 1u) % cap;
        rn--;
    }
    s_ahead_n = 0;
    if (ring != &one) {
        heap_caps_free(ring);
    }
    if (use_tx) {
        /* the sender has sent or freed everything queued before the marker */
        esp_a2d_audio_buff_t *marker = NULL;
        xQueueSend(s_tx.q, &marker, portMAX_DELAY);
        xSemaphoreTake(s_tx.drained, portMAX_DELAY);
    }
    if (s.armed) {
        esp_timer_stop(s.timer);
    }
    s.cur_fpp = 0;
    ESP_LOGI(TAG, "stream stopped");
}

static void tx_task(void *arg)
{
    (void)arg;
    for (;;) {
        esp_a2d_audio_buff_t *b = NULL;
        xQueueReceive(s_tx.q, &b, portMAX_DELAY);
        if (b == NULL) {
            xSemaphoreGive(s_tx.drained);
            continue;
        }
        if (s_tx.refused) {
            esp_a2d_audio_buff_free(b);
            continue;
        }
        int64_t t0 = esp_timer_get_time();
        esp_err_t err = esp_a2d_source_audio_data_send(s_tx.conn, b);
        if (err == ESP_FAIL) {
            /* the stack's queue is full: hold the packet until it takes one */
            int64_t w0 = esp_timer_get_time();
            s_txw.waits++;
            for (;;) {
                s_tx_waiting = true;
                err = esp_a2d_source_audio_data_send(s_tx.conn, b);   /* after arming: no lost wake-up */
                if (err != ESP_FAIL) {
                    break;
                }
                UBaseType_t d = uxQueueMessagesWaiting(s_tx.q);
                if (d > s_txw.hwm) {
                    s_txw.hwm = d;
                }
                if (!bt_tx_keep_holding((uint32_t)d, TX_WAIT_DEPTH, s_tx.refused, peek_cmd() != CMD_NONE)) {
                    if (d >= TX_WAIT_DEPTH) {
                        s_txw.overflow++;   /* the deficit lasts: the packet held goes, whole */
                    }
                    break;
                }
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(TX_WAIT_BACKSTOP_MS));
                s_txw.wakes++;
            }
            s_tx_waiting = false;
            uint32_t wus = (uint32_t)(esp_timer_get_time() - w0);
            if (wus > s_txw.wait_max_us) {
                s_txw.wait_max_us = wus;
            }
            if (err == ESP_OK) {
                s_txw.saved++;
            }
        }
        uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
        if (us > s_tx.send_max_us) {
            s_tx.send_max_us = us;
        }
        if (err == ESP_OK) {
            continue;
        }
        esp_a2d_audio_buff_free(b);
        portENTER_CRITICAL(&s.lock);
        s.st.packets_sent--;   /* counted when queued */
        if (err == ESP_FAIL) {
            s.st.send_fail_full++;
        } else {
            s.st.send_fail_other++;
        }
        portEXIT_CRITICAL(&s.lock);
        if (err == ESP_ERR_INVALID_STATE) {
            s_tx.refused = true;
        }
    }
}

/* Link-time hook (--wrap): the stack's data path takes a packet from its
 * audio queue, so a waiting sender can offer the one it holds. */
void *__real_btc_a2dp_source_audio_readbuf(void);
void *__wrap_btc_a2dp_source_audio_readbuf(void)
{
    void *p = __real_btc_a2dp_source_audio_readbuf();
    if (p == NULL) {
        return NULL;
    }
    if (s_tx_waiting && s_tx.task != NULL) {
        s_tx_waiting = false;
        xTaskNotifyGive(s_tx.task);
    }
    return p;
}

void bt_source_sendtask_wait_info(bt_source_sendtask_wait_t *out)
{
    out->depth = TX_WAIT_DEPTH;
    out->waits = s_txw.waits;
    out->wakes = s_txw.wakes;
    out->saved = s_txw.saved;
    out->overflow = s_txw.overflow;
    out->wait_max_us = s_txw.wait_max_us;
    out->hwm = s_txw.hwm;
    s_txw.wait_max_us = 0;
    s_txw.hwm = 0;
}

uint32_t bt_source_sendq_depth(void)
{
    QueueHandle_t q = s_tx.q;
    uint32_t n = q != NULL ? (uint32_t)uxQueueMessagesWaiting(q) + (s_tx_waiting ? 1u : 0u) : 0u;
    /* the one always prepared ahead is not counted: with tick-tock off the figure is the queue's */
    uint32_t a = s_ahead_n;
    return n + (a > 1u ? a - 1u : 0u);
}

void bt_source_sendtask_info(bt_source_sendtask_info_t *out)
{
    out->running = s_tx.task != NULL;
    out->send_max_us = s_tx.send_max_us;
    out->qfull = s_tx.qfull;
    out->depth_max = s_tx.depth_max;
    out->stack_free = s_tx.task != NULL ? (uint32_t)uxTaskGetStackHighWaterMark(s_tx.task) : 0;
    s_tx.send_max_us = 0;
    s_tx.depth_max = 0;
}

unsigned bt_stream_enc_bits(const codec_ops_t *ops, unsigned pipe_bits)
{
    return (pipe_bits == 24 && ops != NULL && ops->encode_s24 != NULL) ? 24 : 16;
}

static void stream_task(void *arg)
{
    (void)arg;
    for (;;) {
        bool retry;
        int c = take_cmd(&retry);
        if (c == CMD_NONE) {
            if (retry) {
                vTaskDelay(1);   /* a release is freeing the buffer: a few microseconds */
                continue;
            }
            uint32_t bits;
            xTaskNotifyWait(0, UINT32_MAX, &bits, portMAX_DELAY);
            continue;
        }
        if (c == CMD_START) {
            s.running = true;
            run_stream();
            s.running = false;
            portENTER_CRITICAL(&s.lock);
            bt_pcm_own_stream_end(&s.pcm_own);
            portEXIT_CRITICAL(&s.lock);
        } else if (c == CMD_STOP) {
            s.stalled = false;
            xSemaphoreGive(s.stopped);
        }
    }
}

esp_err_t bt_stream_init(int core, unsigned priority)
{
    s.stopped = xSemaphoreCreateBinary();
    if (s.stopped == NULL) {
        return ESP_ERR_NO_MEM;
    }
    const esp_timer_create_args_t targs = {
        .callback = on_timer,
        .dispatch_method = ESP_TIMER_ISR,
        .name = "bt_stream_isr",
        .skip_unhandled_events = true,
    };
    esp_err_t err = esp_timer_create(&targs, &s.timer);
    if (err != ESP_OK) {
        return err;
    }
    if (xTaskCreatePinnedToCore(stream_task, "bt_stream", STACK_SIZE, NULL, priority, &s.task, core) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void bt_stream_start(const bt_stream_params_t *p)
{
    s.params = *p;
    post_cmd(CMD_START);
}

/*
 * The stream task stopped (it gave s.stopped). The caller closes the
 * encoder and the stack frees the stream's buffers next, so it must not go
 * on while the task may still use them: it waits, and a task that does not
 * stop at all ends the run in a panic with this reason in its record, not
 * in a use of freed memory later.
 */
void bt_stream_stop(void)
{
    (void)xSemaphoreTake(s.stopped, 0);   /* a give left over from a stop that timed out */
    post_cmd(CMD_STOP);
    if (xSemaphoreTake(s.stopped, pdMS_TO_TICKS(2000)) == pdTRUE) {
        return;
    }
    ESP_LOGE(TAG, "stream task did not stop in 2 s; waiting");
    if (xSemaphoreTake(s.stopped, pdMS_TO_TICKS(STOP_LIMIT_MS - 2000)) != pdTRUE) {
        esp_system_abort("Bluetooth stream task did not stop");
    }
}

unsigned bt_stream_cur_fpp(void)
{
    return s.running ? s.cur_fpp : 0;
}

#if CONFIG_BT_SOURCE_STANDIN
void bt_stream_standin_counts(uint32_t *packets, uint64_t *octets)
{
    portENTER_CRITICAL(&s.lock);
    *packets = s.standin_packets;
    *octets = s.standin_octets;
    portEXIT_CRITICAL(&s.lock);
}
#endif

size_t bt_stream_pcm_release(void)
{
    /* Not while a stream holds the buffer, including one whose start was just taken (bt_pcm_own.h). */
    portENTER_CRITICAL(&s.lock);
    const bool mine = bt_pcm_own_release_begin(&s.pcm_own);
    portEXIT_CRITICAL(&s.lock);
    if (!mine) {
        return 0;
    }
    size_t n = s.pcm != NULL ? s.pcm_cap_bytes : 0;
    heap_caps_free(s.pcm);
    s.pcm = NULL;
    s.pcm_cap_bytes = 0;
    s.pcm_ext = false;
    s.pcm_fallback = false;
    portENTER_CRITICAL(&s.lock);
    bt_pcm_own_release_end(&s.pcm_own);
    portEXIT_CRITICAL(&s.lock);
    return n;
}

size_t bt_stream_pcm_internal(void)
{
    return s.pcm != NULL && !s.pcm_ext ? s.pcm_cap_bytes : 0;
}

bool bt_stream_running(void)
{
    return s.running && !s.stalled;
}

void bt_stream_set_pipe(audio_pipe_t *pipe)
{
    portENTER_CRITICAL(&s.lock);
    s.pipe = pipe;
    portEXIT_CRITICAL(&s.lock);
}

void bt_stream_set_progress_cb(bt_source_progress_cb_t cb, void *ctx)
{
    portENTER_CRITICAL(&s.lock);
    s.progress_cb = cb;
    s.progress_ctx = ctx;
    portEXIT_CRITICAL(&s.lock);
}

void bt_stream_get_progress(bt_source_progress_t *p)
{
    portENTER_CRITICAL(&s.lock);
    *p = s.progress;
    portEXIT_CRITICAL(&s.lock);
}

void bt_stream_get_stats(bt_source_stats_t *st, bool reset_window)
{
    portENTER_CRITICAL(&s.lock);
    st->packets_sent = s.st.packets_sent;
    st->send_fail_full = s.st.send_fail_full;
    st->send_fail_other = s.st.send_fail_other;
    st->alloc_fail = s.st.alloc_fail;
    st->encode_fail = s.st.encode_fail;
    st->late = s.st.late;
    st->resyncs = s.st.resyncs;
    st->slip_us = s.st.slip_us;
    memcpy(st->late_hist, s.st.late_hist, sizeof(st->late_hist));
    st->real_frames = s.st.real_frames;
    st->silence_frames = s.st.silence_frames;
    st->stream_starts = s.st.stream_starts;
    st->win_late_max_us = s.st.win_late_max_us;
    st->win_late_max_at_us = s.st.win_late_max_at_us;
    st->win_work_max_us = s.st.win_work_max_us;
    st->win_work_avg_us = s.st.win_packets ? (uint32_t)(s.win_work_sum / s.st.win_packets) : 0;
    st->win_packets = s.st.win_packets;
    st->win_timer_late_max_us = s.st.win_timer_late_max_us;
    st->win_read_max_us = s.st.win_read_max_us;
    st->win_enc_max_us = s.st.win_enc_max_us;
    st->win_enc_avg_us = s.st.win_packets ? (uint32_t)(s.win_enc_sum / s.st.win_packets) : 0;
    st->win_alloc_max_us = s.st.win_alloc_max_us;
    st->win_send_max_us = s.st.win_send_max_us;
    st->ldac_level = s.running ? s.st.ldac_level : 0xff;
    st->ldac_kbps = s.running && s.st.ldac_level != 0xff ? s.st.ldac_kbps : 0;
    st->level_down = s.st.level_down;
    st->level_up = s.st.level_up;
    if (reset_window) {
        s.st.win_timer_late_max_us = 0;
        s.st.win_read_max_us = 0;
        s.st.win_enc_max_us = 0;
        s.st.win_alloc_max_us = 0;
        s.st.win_send_max_us = 0;
        s.win_enc_sum = 0;
        s.st.win_late_max_us = 0;
        s.st.win_late_max_at_us = 0;
        s.st.win_work_max_us = 0;
        s.st.win_packets = 0;
        s.win_work_sum = 0;
    }
    portEXIT_CRITICAL(&s.lock);
    st->stack_free_min = s.task != NULL ? (uint32_t)uxTaskGetStackHighWaterMark(s.task) : 0;
    st->pcm_psram = s.pcm_fallback;
}
