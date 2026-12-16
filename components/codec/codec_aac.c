/*
 * AAC LC back end (components/faac: FAAC behind the wrapper aac_enc).
 * Compiled with CONFIG_CODEC_AAC only.
 *
 * Capability per base rate: MPEG-2 and MPEG-4 AAC LC, that rate only,
 * two channels, VBR, and the wanted bit rate as the highest. The stack
 * chooses the configuration itself (MPEG-2 AAC LC when both have it, the
 * registered rate, two channels, VBR if both have it, the lower bit rate);
 * open() accepts what it chose when the pipeline can produce it.
 *
 * Packets: one access unit of 1024 PCM frames each, behind the LATM
 * header the stack writes. The send buffer is allocated after encoding,
 * for the unit's exact length (alloc_after_encode, see codec.h): the
 * stack sizes the header at allocation and writes it for the length sent.
 *
 * Encoder life: open() checks the configuration, takes the codec work
 * area and starts the helper task; packet_plan() applies the bit rate rule
 * (codec_aac_rate_choose()) to the link's MTU and opens the library with
 * its average and ceiling, again when a later plan changes them; renew()
 * (bt_source task, before every stream) resets it, without heap traffic;
 * close() gives everything back.
 *
 * Memory: one internal block per open encoder (codec_area.h) holds this
 * structure, the helper task's control block, semaphores and stack, the
 * library's handle and the arrays of W the placement in force puts inside
 * (codec_aac_set_w_place()); without them (the floor rule, a placement the
 * block does not hold) the block holds the rest and those arrays come
 * from the internal heap or go outside. The other arrays, the sample
 * buffers and (unless set otherwise) the tables are in external RAM. A
 * placement that cannot be had fails the plan: no half-open encoder.
 *
 * Every library call (open, reset, encode, close) runs on a helper task of
 * the stream task's core and priority, with a stack for the library's
 * need; the caller waits for it, so the timing is that of a call plus two
 * task switches. The stream task and bt_source's task keep their own small
 * stacks, and the helper's stack exists only while an AAC encoder is open.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "aac_enc.h"
#include "codec_area.h"
#include "codec_priv.h"

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
static const char *TAG = "codec_aac";
#endif

/* Element octets (value[0..5] = the six octets of the information element). */
#define M24_OBJ_MPEG2_LC   0x80u
#define M24_OBJ_MPEG4_LC   0x40u
#define M24_OBJ_MASK       0xFEu
#define M24_DRC            0x01u
#define M24_SF1_44K        0x01u
#define M24_SF2_48K        0x80u
#define M24_SF2_MASK       0xF0u
#define M24_CH_1           0x08u
#define M24_CH_2           0x04u
#define M24_CH_MASK        0x0Fu
#define M24_VBR            0x80u
#define M24_BR_MAX         0x7FFFFFu

_Static_assert(sizeof(esp_a2d_cie_m24_t) == 6, "M24 element");
_Static_assert(ESP_A2D_M24_CIE_OBJ_TYPE_2_AAC_LC << 1 == M24_OBJ_MPEG2_LC, "object type bit");
_Static_assert(ESP_A2D_M24_CIE_SF2_48K << 4 == M24_SF2_48K, "48 kHz bit");
_Static_assert(ESP_A2D_M24_CIE_CH_2 == M24_CH_2, "two channels bit");

/* Work for the helper task (or done in place on the host). */
typedef enum { JOB_OPEN, JOB_RESET, JOB_ENCODE, JOB_CLOSE, JOB_QUIT } job_t;

struct codec_enc {
    aac_enc_t *e;               /* NULL until packet_plan() */
    uint32_t w_place;           /* captured at open */
    bool w_out;                 /* W went outside for want of internal RAM */
    bool w_floor;               /* at open, the floor rule sent W outside */
    /* the job in hand */
    job_t job;
    aac_enc_cfg_t job_cfg;
    const void *job_pcm;
    unsigned job_bits;
    bool job_keep;
    uint8_t *job_out;
    size_t job_out_cap;
    int job_result;
#ifdef ESP_PLATFORM
    TaskHandle_t task;
    SemaphoreHandle_t go, done;
    size_t stack_free;          /* the helper's high-water mark, at its last job */
#endif
    void *block;                /* the internal block this structure lies in (enc_head_t) */
    bool block_is_area;         /* it is the codec work block (codec_area.h), else the head alone */
    void *area;                 /* the library's part of the work block; NULL: none */
    size_t area_bytes;
    uint32_t rate_hz;
    uint32_t sink_bps;          /* the configuration's bit rate, 0 not known */
    bool vbr;                   /* configuration's VBR bit: average-rate mode, else constant rate */
    bool planned;
    codec_aac_link_t link;      /* captured at open */
    codec_aac_carrier_t carrier;
    uint32_t wanted_bps;
    bool tables_internal;
    codec_aac_rate_t rate;      /* the rule's result of the last plan */
};

/* --- element octets -------------------------------------------------------- */

void codec_aac_mcc_octets(const esp_a2d_mcc_t *mcc, uint8_t value[6])
{
    memcpy(value, &mcc->cie.m24_info, 6);
}

void codec_aac_peer_mcc(const uint8_t value[6], esp_a2d_mcc_t *out)
{
    memset(out, 0, sizeof(*out));
    out->type = ESP_A2D_MCT_M24;
    memcpy(&out->cie.m24_info, value, 6);
}

static uint32_t element_bps(const uint8_t v[6])
{
    return ((uint32_t)(v[3] & 0x7Fu) << 16) | ((uint32_t)v[4] << 8) | v[5];
}

static void set_element_bps(uint8_t v[6], uint32_t bps)
{
    if (bps > M24_BR_MAX) {
        bps = M24_BR_MAX;
    }
    v[3] = (uint8_t)((v[3] & M24_VBR) | ((bps >> 16) & 0x7Fu));
    v[4] = (uint8_t)(bps >> 8);
    v[5] = (uint8_t)bps;
}

/* Rate bits of an element for one rate: octet 1 and octet 2's upper half. */
static bool element_has_rate(const uint8_t v[6], uint32_t rate_hz)
{
    return rate_hz == CODEC_RATE_44K ? (v[1] & M24_SF1_44K) != 0
         : rate_hz == CODEC_RATE_48K ? (v[2] & M24_SF2_48K) != 0 : false;
}

/* --- settings --------------------------------------------------------------- */

static volatile uint32_t s_wanted_bps;     /* 0: auto */
static volatile codec_aac_carrier_t s_carrier = CODEC_AAC_CARRIER_AUTO;
static volatile bool s_tables_internal;
static volatile unsigned s_input_bits = 24;
/*
 * Default placement of W: the transform's work buffer and the spectrum of
 * channel 0 inside (16 KB, the size of the work area codec_area keeps),
 * the rest outside. Of the placements within that size it costs the least
 * processor time on the chip.
 */
#define W_PLACE_DEFAULT (AAC_ENC_PLACE_XFORM | AAC_ENC_PLACE_SPEC_L)
static volatile uint32_t s_w_place = W_PLACE_DEFAULT;

#ifndef CONFIG_CODEC_AAC_INTERNAL_FLOOR
#define CONFIG_CODEC_AAC_INTERNAL_FLOOR 24576
#endif
#ifndef CONFIG_CODEC_AAC_INTERNAL_BLOCK_FLOOR
#define CONFIG_CODEC_AAC_INTERNAL_BLOCK_FLOOR 8192
#endif

#ifndef ESP_PLATFORM
static size_t s_host_free = SIZE_MAX, s_host_largest = SIZE_MAX;

void codec_aac_host_internal_heap(size_t free_bytes, size_t largest_block)
{
    s_host_free = free_bytes;
    s_host_largest = largest_block;
}
#endif

static void log_short(size_t free_bytes, size_t largest)
{
#ifdef ESP_PLATFORM
    ESP_LOGW(TAG, "internal RAM %u free, largest block %u: below the floor (%u, %u) with the encoder's part; "
                  "all of its working state in external RAM",
             (unsigned)free_bytes, (unsigned)largest, (unsigned)CONFIG_CODEC_AAC_INTERNAL_FLOOR,
             (unsigned)CONFIG_CODEC_AAC_INTERNAL_BLOCK_FLOOR);
#else
    (void)free_bytes;
    (void)largest;
#endif
}

bool codec_aac_internal_room(size_t more, size_t *free_out, size_t *largest_out)
{
#ifdef ESP_PLATFORM
    size_t f = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t l = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
#else
    size_t f = s_host_free, l = s_host_largest;
#endif
    if (free_out != NULL) {
        *free_out = f;
    }
    if (largest_out != NULL) {
        *largest_out = l;
    }
    /* Taken from the largest block, the largest left is at least what remains of it. */
    return f >= more && f - more >= (size_t)CONFIG_CODEC_AAC_INTERNAL_FLOOR && l >= more &&
           l - more >= (size_t)CONFIG_CODEC_AAC_INTERNAL_BLOCK_FLOOR;
}
static int s_task_core = 1;
static unsigned s_task_prio = 5;
static codec_aac_link_t s_link;

/* Capability: both object types, one rate, two channels, VBR, the wanted rate. */
#define AAC_CAPS(sf1, sf2)                                         \
    {                                                              \
        .type = ESP_A2D_MCT_M24,                                   \
        .cie.m24_info = {                                          \
            .drc = 0,                                              \
            .obj_type = ESP_A2D_M24_CIE_OBJ_TYPE_2_AAC_LC |        \
                        ESP_A2D_M24_CIE_OBJ_TYPE_4_AAC_LC,         \
            .samp_freq1 = (sf1),                                   \
            .ch = ESP_A2D_M24_CIE_CH_2,                            \
            .samp_freq2 = (sf2),                                   \
            .br1 = (CODEC_AAC_BR_DEFAULT >> 16) & 0x7F,            \
            .vbr = 1,                                              \
            .br2 = (CODEC_AAC_BR_DEFAULT >> 8) & 0xFF,             \
            .br3 = CODEC_AAC_BR_DEFAULT & 0xFF,                    \
        },                                                         \
    }

/*
 * Each base rate registers its own rate only. The stack builds the first
 * configuration of a link from its own AAC default, which names 44.1 kHz
 * whenever the registered element allows it; a capability with both rates
 * would open every link at 44.1 kHz, and a 48 kHz stream would then have
 * to suspend and reconfigure the link at its start. A stream at the other
 * rate still asks for it on the live link (esp_a2d_source_set_pref_mcc(),
 * checked against the speaker's element).
 */
static esp_a2d_mcc_t s_aac_caps = AAC_CAPS(ESP_A2D_M24_CIE_SF1_44K, 0);
static esp_a2d_mcc_t s_aac_caps_48k = AAC_CAPS(0, ESP_A2D_M24_CIE_SF2_48K);

void codec_aac_set_bitrate(uint32_t wanted_bps)
{
    if (wanted_bps != 0 && (wanted_bps < CODEC_AAC_BR_MIN || wanted_bps > CODEC_AAC_BR_DEFAULT)) {
        return;
    }
    s_wanted_bps = wanted_bps;
    /* The capability lists the wanted rate (rewritten only while no link exists). */
    uint32_t bps = wanted_bps == 0 ? CODEC_AAC_BR_DEFAULT : wanted_bps;
    esp_a2d_mcc_t *caps[] = { &s_aac_caps, &s_aac_caps_48k };
    for (unsigned i = 0; i < 2; i++) {
        uint8_t v[6];
        codec_aac_mcc_octets(caps[i], v);
        set_element_bps(v, bps);
        memcpy(&caps[i]->cie.m24_info, v, 6);
    }
}

uint32_t codec_aac_bitrate(void)
{
    return s_wanted_bps;
}

void codec_aac_set_carrier(codec_aac_carrier_t c)
{
    if ((unsigned)c <= CODEC_AAC_CARRIER_ANY) {
        s_carrier = c;
    }
}

codec_aac_carrier_t codec_aac_carrier(void)
{
    return s_carrier;
}

void codec_aac_set_link(const codec_aac_link_t *link)
{
    if (link != NULL) {
        s_link = *link;
    } else {
        memset(&s_link, 0, sizeof(s_link));
    }
}

void codec_aac_set_input_bits(unsigned bits)
{
    if (bits == 16 || bits == 24) {
        s_input_bits = bits;
    }
}

void codec_aac_set_tables_internal(bool internal)
{
    s_tables_internal = internal;
}

bool codec_aac_tables_internal(void)
{
    return s_tables_internal;
}

void codec_aac_set_w_place(uint32_t place)
{
    s_w_place = place & AAC_ENC_PLACE_W;
}

uint32_t codec_aac_w_place(void)
{
    return s_w_place;
}

uint32_t codec_aac_w_place_default(void)
{
    return W_PLACE_DEFAULT;
}

uint32_t codec_aac_w_place_all(void)
{
    return AAC_ENC_PLACE_W;
}

/*
 * The encoder's internal block. Everything an open encoder keeps in
 * internal RAM lies in one block taken at open, before anything else of
 * the encoder, and freed whole at close:
 *   head    this structure, and on the target the helper task's control
 *           block and its two semaphores
 *   stack   the helper task's stack (target only)
 *   area    the library's handle and the inside part of W (aac_enc_cfg_t.area)
 * Taken piece by piece (structure, semaphores, stack, control block, W,
 * handle), these blocks of different sizes and lifetimes land wherever the
 * heap has room at that moment, among the stream's own allocations, and
 * leave holes of their sizes behind at close, which later allocations
 * split further. As one block, the encoder takes one hole and leaves one.
 * Without the inside part of W (W outside, the floor rule, a diagnostic
 * placement) the head and stack are still one block of their own.
 */
typedef struct {
    codec_enc_t enc;
#ifdef ESP_PLATFORM
    StaticTask_t tcb;
    StaticSemaphore_t go, done;
#endif
} enc_head_t;

#define ALIGN16(n) (((size_t)(n) + 15u) & ~(size_t)15u)
#ifdef ESP_PLATFORM
#define STACK_BYTES ALIGN16(CODEC_AAC_TASK_STACK)
#else
#define STACK_BYTES 0u   /* the host runs the library in place */
#endif
#define HEAD_BYTES (ALIGN16(sizeof(enc_head_t)) + STACK_BYTES)

size_t codec_aac_head_bytes(void)
{
    return HEAD_BYTES;
}

size_t codec_aac_area_need(void)
{
    return HEAD_BYTES + aac_enc_area_need(W_PLACE_DEFAULT);
}

/* The head and stack alone, from the internal heap. */
static void *head_alloc(void)
{
#ifdef ESP_PLATFORM
    return heap_caps_aligned_alloc(8, HEAD_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
#else
    return malloc(HEAD_BYTES);
#endif
}

static void head_free(void *p)
{
#ifdef ESP_PLATFORM
    heap_caps_free(p);
#else
    free(p);
#endif
}

static void block_free(void *blk, bool is_area)
{
    if (is_area) {
        codec_area_give(blk);
    } else {
        head_free(blk);
    }
}

void codec_aac_set_task(int core, unsigned priority)
{
    s_task_core = core;
    s_task_prio = priority;
}

/* --- library calls, on the helper task ------------------------------------------ */

static void do_job(codec_enc_t *enc)
{
    switch (enc->job) {
    case JOB_OPEN:
        enc->job_result = aac_enc_open(&enc->job_cfg, &enc->e);
        if (enc->job_result != ESP_OK) {
            enc->e = NULL;
        }
        break;
    case JOB_RESET:
        enc->job_result = aac_enc_reset_bits(enc->e, enc->job_bits);
        break;
    case JOB_ENCODE:
        if (enc->job_bits == 24) {
            enc->job_result = enc->job_keep ? aac_enc_encode_s24_keep(enc->e, enc->job_pcm)
                                            : aac_enc_encode_s24(enc->e, enc->job_pcm, enc->job_out, enc->job_out_cap);
        } else {
            enc->job_result = enc->job_keep ? aac_enc_encode_s16_keep(enc->e, enc->job_pcm)
                                            : aac_enc_encode_s16(enc->e, enc->job_pcm, enc->job_out, enc->job_out_cap);
        }
        break;
    case JOB_CLOSE:
        aac_enc_close(enc->e);
        enc->e = NULL;
        enc->job_result = 0;
        break;
    case JOB_QUIT:
        break;
    }
}

#ifdef ESP_PLATFORM
static void helper_main(void *arg)
{
    codec_enc_t *enc = arg;
    for (;;) {
        xSemaphoreTake(enc->go, portMAX_DELAY);
        const bool quit = enc->job == JOB_QUIT;
        do_job(enc);
        enc->stack_free = uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t);
        xSemaphoreGive(enc->done);
        if (quit) {
            vTaskDelete(NULL);
        }
    }
}

/* The helper task and its semaphores, in the encoder's block (no heap call). */
static esp_err_t helper_start(codec_enc_t *enc)
{
    enc_head_t *h = (enc_head_t *)enc;
    StackType_t *stack = (StackType_t *)((uint8_t *)h + ALIGN16(sizeof(*h)));
    enc->go = xSemaphoreCreateBinaryStatic(&h->go);
    enc->done = xSemaphoreCreateBinaryStatic(&h->done);
    enc->task = xTaskCreateStaticPinnedToCore(helper_main, "bt_aac", CODEC_AAC_TASK_STACK, enc, s_task_prio, stack,
                                              &h->tcb, s_task_core);
    if (enc->go == NULL || enc->done == NULL || enc->task == NULL) {
        enc->task = NULL;
        ESP_LOGE(TAG, "encoder task not created: AAC not opened");
        return ESP_FAIL;
    }
    return ESP_OK;
}

/*
 * Deletes the helper while it waits for its next job. A task deleted by
 * another while it is not running is taken off the kernel's lists at once,
 * so its control block and stack, in the encoder's block, are unused when
 * the block is freed (a task that deleted itself would leave that to the
 * idle task, later). false: it did not come to wait in time; the block
 * must then be kept.
 */
static bool helper_stop(codec_enc_t *enc)
{
    bool stopped = true;
    if (enc->task != NULL) {
        eTaskState st = eTaskGetState(enc->task);
        for (unsigned i = 0; i < 100 && st != eBlocked && st != eSuspended; i++) {
            vTaskDelay(1);
            st = eTaskGetState(enc->task);
        }
        if (st == eBlocked || st == eSuspended) {
            vTaskDelete(enc->task);
            ESP_LOGI(TAG, "encoder task: %u of %u stack octets never used", (unsigned)enc->stack_free,
                     (unsigned)CODEC_AAC_TASK_STACK);
        } else {
            ESP_LOGE(TAG, "encoder task did not come to wait: its block is kept");
            enc->job = JOB_QUIT;
            xSemaphoreGive(enc->go);
            stopped = false;
        }
        enc->task = NULL;
    }
    if (stopped && enc->go != NULL) {
        vSemaphoreDelete(enc->go);
    }
    if (stopped && enc->done != NULL) {
        vSemaphoreDelete(enc->done);
    }
    return stopped;
}
#endif

/* Runs the job set in enc on the helper task (in place on the host) and returns its result. */
static int run(codec_enc_t *enc, job_t job)
{
    enc->job = job;
#ifdef ESP_PLATFORM
    if (enc->task == NULL) {
        return -1;
    }
    xSemaphoreGive(enc->go);
    xSemaphoreTake(enc->done, portMAX_DELAY);
#else
    do_job(enc);
#endif
    return enc->job_result;
}

/* --- peer elements ----------------------------------------------------------- */

bool codec_aac_peer_usable(const uint8_t value[6], uint32_t rate_hz)
{
    return value != NULL && (value[0] & M24_OBJ_MPEG2_LC) != 0 && element_has_rate(value, rate_hz) &&
           (value[2] & M24_CH_2) != 0;
}

bool codec_aac_switch_cfg(uint32_t rate_hz, const uint8_t peer_value[6], esp_a2d_mcc_t *cfg)
{
    if (cfg == NULL || !codec_aac_peer_usable(peer_value, rate_hz)) {
        return false;
    }
    uint8_t l[6], c[6] = { 0 };
    codec_aac_mcc_octets(&s_aac_caps, l);
    uint8_t obj = (uint8_t)(l[0] & peer_value[0] & M24_OBJ_MASK);
    c[0] = (obj & M24_OBJ_MPEG2_LC) ? M24_OBJ_MPEG2_LC : M24_OBJ_MPEG4_LC;
    c[1] = rate_hz == CODEC_RATE_44K ? M24_SF1_44K : 0;
    c[2] = (uint8_t)((rate_hz == CODEC_RATE_48K ? M24_SF2_48K : 0) | M24_CH_2);
    c[3] = (l[3] & peer_value[3] & M24_VBR) ? M24_VBR : 0;
    uint32_t lb = element_bps(l), pb = element_bps(peer_value);
    set_element_bps(c, lb == 0 ? pb : pb == 0 ? lb : (lb < pb ? lb : pb));
    codec_aac_peer_mcc(c, cfg);
    return true;
}

/* --- encoder ------------------------------------------------------------------- */

static esp_err_t be_aac_open(const esp_a2d_mcc_t *cfg, codec_enc_t **out)
{
    if (out == NULL || cfg == NULL || cfg->type != ESP_A2D_MCT_M24) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    uint8_t v[6];
    codec_aac_mcc_octets(cfg, v);
    uint8_t obj = v[0] & M24_OBJ_MASK;
    uint8_t sf1 = v[1], sf2 = v[2] & M24_SF2_MASK, ch = v[2] & M24_CH_MASK;
    uint32_t rate = codec_cfg_rate(cfg);
    /* One object type of the two, one rate of the two, two channels. */
    if ((obj != M24_OBJ_MPEG2_LC && obj != M24_OBJ_MPEG4_LC) || rate == 0 || (sf1 != 0 && sf2 != 0) ||
        ch != M24_CH_2) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    /* The encoder's block first, before anything else of it: with the
     * inside part of W when the placement puts some of W inside and the
     * work block holds it, else the head alone (the inside part then comes
     * from the heap: diagnostics only). */
    const uint32_t w_place = s_w_place;
    void *blk = NULL;
    size_t blk_bytes = 0;
    bool w_floor = false;
    if ((w_place & AAC_ENC_PLACE_W) != 0 && HEAD_BYTES + aac_enc_area_need(w_place) <= codec_area_bytes()) {
        blk = codec_area_take(&blk_bytes);
        size_t f = 0, l = 0;
        if (blk != NULL && !codec_aac_internal_room(0, &f, &l)) {
            /* With the block taken, the radio would be left too little
               internal RAM: it goes back, W outside, the head alone. */
            log_short(f, l);
            codec_area_give(blk);
            blk = NULL;
            w_floor = true;
        }
    }
    const bool is_area = blk != NULL;
    if (blk == NULL) {
        blk = head_alloc();
        blk_bytes = HEAD_BYTES;
    }
    if (blk == NULL) {
#ifdef ESP_PLATFORM
        ESP_LOGE(TAG, "no internal block of %u B for the encoder: AAC not opened", (unsigned)HEAD_BYTES);
#endif
        return ESP_ERR_NO_MEM;
    }
    memset(blk, 0, sizeof(enc_head_t));
    codec_enc_t *enc = &((enc_head_t *)blk)->enc;
    enc->block = blk;
    enc->block_is_area = is_area;
    if (is_area) {
        enc->area = (uint8_t *)blk + HEAD_BYTES;
        enc->area_bytes = blk_bytes - HEAD_BYTES;
    }
    enc->w_floor = w_floor;
    enc->rate_hz = rate;
    enc->sink_bps = element_bps(v);
    enc->vbr = (v[3] & M24_VBR) != 0;
    enc->link = s_link;
    enc->carrier = s_carrier;
    enc->wanted_bps = s_wanted_bps;
    enc->tables_internal = s_tables_internal;
    enc->w_place = w_place;
#ifdef ESP_PLATFORM
    if (helper_start(enc) != ESP_OK) {
        if (helper_stop(enc)) {
            block_free(blk, is_area);
        }
        return ESP_FAIL;
    }
#endif
    *out = enc;
    return ESP_OK;
}

static void close_lib(codec_enc_t *enc)
{
    if (enc->e != NULL) {
        run(enc, JOB_CLOSE);
    }
}

/* Opens the library at the rule's rate; an area too small for the placement
 * gives the heap, and no internal RAM at all gives W outside. */
static esp_err_t open_lib(codec_enc_t *enc, const codec_aac_rate_t *r)
{
    enc->w_out = enc->w_floor;
    aac_enc_cfg_t c = {
        .rate_hz = enc->rate_hz,
        .bits = s_input_bits,
        .bitrate_bps = r->avg_bps,
        .peak_bps = r->peak_bps,
        .rc = enc->vbr ? AAC_ENC_RC_ABR : AAC_ENC_RC_CBR,
        .flags = AAC_ENC_F_DEFAULT,
        /* W as placed (inside: in the area, or from the internal heap), B outside, T as set. */
        .place = (enc->w_out ? 0u : enc->w_place) | (enc->tables_internal ? AAC_ENC_PLACE_T : 0u),
    };
    /* T in the area too when asked inside and it fits, else from the heap as asked. */
    if (enc->area != NULL && enc->area_bytes >= aac_enc_area_need(enc->w_place)) {
        c.area = enc->area;
        c.area_bytes = enc->area_bytes;
    } else if ((c.place & AAC_ENC_PLACE_W) != 0) {
        /* The inside part from the internal heap: the same floor first. */
        size_t f = 0, l = 0;
        if (!codec_aac_internal_room(aac_enc_area_need(enc->w_place), &f, &l)) {
            log_short(f, l);
            c.place &= ~(uint32_t)AAC_ENC_PLACE_W;
            enc->w_out = true;
        }
    }
    enc->job_cfg = c;
    esp_err_t err = (esp_err_t)run(enc, JOB_OPEN);
    if (err == ESP_ERR_NO_MEM && (c.place & AAC_ENC_PLACE_W) != 0) {
        /* No internal RAM for the inside part (the work area held by another
         * encoder, or a heap without a block of that size): all of W in
         * external RAM, slower but streaming. codec_aac_mem() reports it. */
#ifdef ESP_PLATFORM
        ESP_LOGW(TAG, "no internal RAM for the encoder's work part: all of it in external RAM");
#endif
        enc->job_cfg.place = c.place & ~(uint32_t)AAC_ENC_PLACE_W;
        enc->job_cfg.area = NULL;
        enc->job_cfg.area_bytes = 0;
        err = (esp_err_t)run(enc, JOB_OPEN);
        enc->w_out = err == ESP_OK;
    }
    return err;
}

static esp_err_t be_aac_packet_plan(codec_enc_t *enc, uint16_t payload_max, codec_plan_t *plan)
{
    codec_aac_rate_t r;
    if (!codec_aac_rate_choose(enc->wanted_bps, enc->sink_bps, payload_max, enc->rate_hz, &enc->link, enc->carrier,
                               &r)) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (enc->e == NULL || r.avg_bps != enc->rate.avg_bps || r.peak_bps != enc->rate.peak_bps) {
        close_lib(enc);
        esp_err_t err = open_lib(enc, &r);
        if (err != ESP_OK) {
            enc->planned = false;
            return err == ESP_ERR_INVALID_ARG ? ESP_ERR_INVALID_SIZE : err;
        }
    }
    enc->rate = r;
    enc->planned = true;
    memset(plan, 0, sizeof(*plan));
    plan->pattern[0] = CODEC_AAC_FRAME_SAMPLES;
    plan->len = 1;
    plan->max_frames = CODEC_AAC_FRAME_SAMPLES;
    plan->max_payload = r.au_max;
    plan->rate_hz = enc->rate_hz;
    return ESP_OK;
}

/*
 * One access unit from exactly 1024 PCM frames. out NULL: kept for take()
 * (alloc_after_encode); else copied to out.
 */
static int encode_unit(codec_enc_t *enc, const void *pcm, unsigned bits, uint32_t frames, uint8_t *out,
                       size_t out_cap, uint32_t *frames_consumed, uint16_t *number_frame)
{
    *frames_consumed = 0;
    *number_frame = 0;
    if (enc->e == NULL || frames != CODEC_AAC_FRAME_SAMPLES) {
        return -1;
    }
    enc->job_pcm = pcm;
    enc->job_bits = bits;
    enc->job_keep = out == NULL;
    enc->job_out = out;
    enc->job_out_cap = out_cap;
    int n = run(enc, JOB_ENCODE);
    if (n <= 0) {
        return -1;
    }
    *frames_consumed = CODEC_AAC_FRAME_SAMPLES;
    *number_frame = 1;
    return n;
}

static int be_aac_encode(codec_enc_t *enc, const int16_t *pcm, uint32_t frames, uint8_t *out, size_t out_cap,
                         uint32_t *frames_consumed, uint16_t *number_frame)
{
    return encode_unit(enc, pcm, 16, frames, out, out_cap, frames_consumed, number_frame);
}

static int be_aac_encode_s24(codec_enc_t *enc, const int32_t *pcm, uint32_t frames, uint8_t *out, size_t out_cap,
                             uint32_t *frames_consumed, uint16_t *number_frame)
{
    return encode_unit(enc, pcm, 24, frames, out, out_cap, frames_consumed, number_frame);
}

static int be_aac_take(codec_enc_t *enc, uint8_t *out, size_t out_cap)
{
    return enc->e != NULL ? aac_enc_take(enc->e, out, out_cap) : -1;
}

/* Nothing to clear: renew() gave the encoder fresh state before the stream started. */
static void be_aac_reset(codec_enc_t *enc)
{
    (void)enc;
}

/* Fresh state for a new stream, in the blocks the encoder holds (no heap traffic). */
static esp_err_t be_aac_renew(codec_enc_t *enc)
{
    if (enc->e == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    enc->job_bits = s_input_bits;
    return (esp_err_t)run(enc, JOB_RESET);
}

static void be_aac_close(codec_enc_t *enc)
{
    if (enc != NULL) {
        close_lib(enc);
        bool stopped = true;
#ifdef ESP_PLATFORM
        stopped = helper_stop(enc);
#endif
        if (stopped) {
            block_free(enc->block, enc->block_is_area);   /* enc lies in it */
        }
    }
}

static uint32_t be_aac_delay_frames(const codec_enc_t *enc)
{
    return enc != NULL && enc->e != NULL ? aac_enc_delay_frames(enc->e) : AAC_ENC_DELAY_FRAMES;
}

bool codec_aac_rate_in_force(const codec_enc_t *enc, codec_aac_rate_t *out)
{
    if (enc == NULL || !enc->planned) {
        return false;
    }
    if (out != NULL) {
        *out = enc->rate;
    }
    return true;
}

bool codec_aac_mem(const codec_enc_t *enc, codec_aac_mem_t *m)
{
    if (enc == NULL || enc->e == NULL || m == NULL) {
        return false;
    }
    aac_enc_mem_t am;
    aac_enc_mem(enc->e, &am);
    m->t_bytes = am.t_bytes;
    m->w_bytes = am.w_bytes;
    m->b_bytes = am.b_bytes;
    m->t_internal = am.t_internal;
    m->w_in_area = !enc->w_out && enc->area != NULL && enc->area_bytes >= aac_enc_area_need(enc->w_place);
    m->w_internal = am.w_internal || m->w_in_area;
    m->x_bytes = am.x_bytes;
    m->w_place = am.w_place;
#ifdef ESP_PLATFORM
    m->task_stack_free = enc->stack_free;
#else
    m->task_stack_free = 0;
#endif
    m->w_short = enc->w_out;
    return true;
}

const codec_ops_t codec_aac_ops = {
    .name = "AAC",
    .local_caps = &s_aac_caps,
    .local_caps_48k = &s_aac_caps_48k,
    .uses_rtp_header = true,
    .audio_mtu_extra = 0,
    .open = be_aac_open,
    .packet_plan = be_aac_packet_plan,
    .encode = be_aac_encode,
    .encode_s24 = be_aac_encode_s24,
    .reset = be_aac_reset,
    .close = be_aac_close,
    .renew = be_aac_renew,
    .alloc_after_encode = true,
    .take = be_aac_take,
    .delay_frames = be_aac_delay_frames,
};
