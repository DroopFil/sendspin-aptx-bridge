/*
 * Frame-level LDAC encoder on top of libldac's ldaclib_* layer; see
 * include/ldac_enc.h.
 *
 * The frame size of each rate is taken from the library at open
 * (ldaclib_get_frame_samples()) and must equal ldac_enc_frame_samples().
 *
 * Every library call sequence here is the one the stock ldacBT layer
 * (libldac/src/ldacBT_api.c, ldacBT_internal.c) makes for the same step:
 *
 *   open       ldacBT_init_handle_encode() without its transport set-up
 *   set_level  ldacBT_update_frmlen(), which the stock encoder runs at a
 *              packet boundary when the quality mode changes
 *   encode     the frame part of ldacBT_encode(): de-interleave, encode
 *              one frame after the 3-octet header, then the header from the
 *              library's configuration (the frame status it carries is set
 *              by the analysis of the frame just encoded)
 *
 * The stock encoder's frame lengths per quality mode come from its table
 * tbl_ldacbt_config (two channels): 330, 220, 164, 132, 110 octets,
 * header included.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "ldac_enc.h"
#include "ldacBT.h"
#include "ldaclib.h"
#include "ldac_state_pool.h"

/*
 * LDAC_ENC_CTX_PSRAM (development builds, LDAC_CTX=psram; target only):
 * the context, most of which is the input scratch, comes from external RAM
 * instead of the internal heap. The library's own state stays where its
 * allocator puts it.
 */
#if defined(LDAC_ENC_CTX_PSRAM) && LDAC_ENC_CTX_PSRAM && defined(ESP_PLATFORM)
#include "esp_heap_caps.h"
#define ctx_calloc(n, size) heap_caps_calloc((n), (size), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#else
#define ctx_calloc(n, size) calloc((n), (size))
#endif

/*
 * LDAC_ENC_INTERNAL_IO (CONFIG_LDAC_LIB_NO_PSRAM_FIX): the library is
 * compiled without the external RAM cache workaround, so every address it
 * reads or writes must be in internal RAM or flash. The wrapper makes it so:
 * the handle, the context and the library's state come from internal RAM
 * (an open fails if any is elsewhere), and a frame's input or output outside
 * internal RAM is copied through scratch in the context. The wrapper itself
 * is compiled with the workaround and does those copies.
 *
 * On the host, ldac_enc_host_internal() (defined by the test) says which
 * addresses count as internal, so the staged paths can be checked.
 */
#if defined(LDAC_ENC_INTERNAL_IO) && LDAC_ENC_INTERNAL_IO
#if defined(LDAC_ENC_CTX_PSRAM) && LDAC_ENC_CTX_PSRAM
#error "LDAC_ENC_INTERNAL_IO needs the context in internal RAM"
#endif
#define INTERNAL_IO 1
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#define io_calloc(n, size) heap_caps_calloc((n), (size), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
static inline bool io_internal(const void *p, size_t bytes)
{
    return esp_ptr_internal(p) && esp_ptr_internal((const char *)p + bytes - 1);
}
#else
bool ldac_enc_host_internal(const void *p, size_t bytes);
#define io_calloc(n, size) calloc((n), (size))
static inline bool io_internal(const void *p, size_t bytes)
{
    return ldac_enc_host_internal(p, bytes);
}
#endif
#undef ctx_calloc
#define ctx_calloc(n, size) io_calloc((n), (size))
#else
#define INTERNAL_IO 0
#endif

/*
 * The vendored library's packing writes two octets past the end of every
 * frame (its field store always writes three octets). The firmware's
 * library, the port (port/ldaclib.c, LDAC_PORT), stops at the frame's end
 * (port/ldac_pack.h). The branches for the vendored library (output
 * through the context's scratch unless the destination has room for the
 * overrun, 24-bit input de-interleaved first) stay for the development and
 * reference builds that compile it: the fixed-point build and the host
 * tests' stock-sqrt and fixed-point libraries.
 */
#define LIB_OVERRUN 2u
#if defined(LDAC_PORT) && LDAC_PORT
#define PACK_BOUNDED 1
#else
#define PACK_BOUNDED 0
#endif

/*
 * LDAC_PORT: the library's per-frame tables are copied into internal RAM
 * while an encoder is open (port/ldac_hot_tables.h). Without the port
 * these calls do nothing.
 */
#if defined(LDAC_PORT) && LDAC_PORT
bool ldac_hot_tables_attach(const void *owner, unsigned frame_samples);
bool ldac_hot_tables_attach_at(const void *owner, unsigned frame_samples, void *mem, size_t bytes);
size_t ldac_hot_tables_area_bytes(unsigned frame_samples);
void ldac_hot_tables_repoint(const void *owner);
void ldac_hot_tables_detach(const void *owner);
size_t ldac_hot_tables_bytes(unsigned frame_samples);
size_t ldac_hot_tables_held(void);
bool ldac_hot_tables_free(void);
#else
static inline bool ldac_hot_tables_attach(const void *owner, unsigned frame_samples)
{
    (void)owner; (void)frame_samples; return false;
}
static inline bool ldac_hot_tables_attach_at(const void *owner, unsigned frame_samples, void *mem, size_t bytes)
{
    (void)owner; (void)frame_samples; (void)mem; (void)bytes; return false;
}
static inline size_t ldac_hot_tables_area_bytes(unsigned frame_samples) { (void)frame_samples; return 0; }
static inline void ldac_hot_tables_repoint(const void *owner) { (void)owner; }
static inline void ldac_hot_tables_detach(const void *owner) { (void)owner; }
static inline size_t ldac_hot_tables_bytes(unsigned frame_samples) { (void)frame_samples; return 0; }
static inline size_t ldac_hot_tables_held(void) { return 0; }
static inline bool ldac_hot_tables_free(void) { return true; }
#endif

/* LDAC_PORT_PROFILE (benchmark only): the library call and the header are timed too. */
#if defined(LDAC_PORT_PROFILE) && LDAC_PORT_PROFILE
#include "esp_cpu.h"
#include "ldac_prof_stages.h"
#define PROF_START() uint32_t prof_t0_ = (uint32_t)esp_cpu_get_cycle_count()
#define PROF_STOP(stage) do { uint32_t prof_t1_ = (uint32_t)esp_cpu_get_cycle_count(); \
        ldac_prof.cycles[stage] += prof_t1_ - prof_t0_; prof_t0_ = prof_t1_; } while (0)
#else
#define PROF_START() do { } while (0)
#define PROF_STOP(stage) do { } while (0)
#endif

_Static_assert(LDAC_ENC_FRAME_SAMPLES == LDACBT_ENC_LSU, "LDAC frame size at 44.1 / 48 kHz");
_Static_assert(LDAC_ENC_HEADER_LEN == LDAC_FRMHDRBYTES, "LDAC frame header length");

static const uint16_t s_frame_octets[LDAC_ENC_LEVELS] = { 330, 220, 164, 132, 110 };

_Static_assert(LDAC_ENC_FRAME_MAX == 330, "largest frame");

struct ldac_enc {
    HANDLE_LDAC h;
    void *state;                  /* the library's encoder state (ldac_state_pool.h), from open to close */
    size_t state_bytes;
    /*
     * ldac_enc_open_block(): the part of the caller's block after the
     * context and the handle, the state at its start and the table copies
     * after it; nothing of it is freed. NULL: both from the heap.
     */
    uint8_t *area;
    size_t area_bytes;
    int sfid;                     /* sampling rate index of the library */
    uint32_t rate_hz;
    unsigned frame_samples;       /* PCM frames per frame at this rate */
    int cci;                      /* channel config index (LDAC_CCI_*) */
    ldac_enc_level_t level;       /* level in force */
    bool broken;                  /* a reset failed: only close() is allowed */
    bool hot_attached;            /* the table copies were tried for (detach at close) */
    bool hot_internal;            /* the tables in use are internal copies */
    bool in_block;                /* context, handle and area are one caller-owned block (open_block) */
    /*
     * De-interleaved input, one array per channel, one frame of the
     * largest size: 16-bit samples use the first half of each array's
     * octets, 24-bit samples (shifted to full 32-bit scale) one int32_t
     * per sample.
     */
    int32_t pcm[2][LDAC_ENC_FRAME_SAMPLES_MAX];
#if INTERNAL_IO || !PACK_BOUNDED
    /*
     * One frame of output for a destination outside internal RAM, or one
     * without room for the library's overrun; room for that overrun itself
     * whichever library is built.
     */
    uint8_t out[LDAC_ENC_FRAME_MAX + LIB_OVERRUN];
#endif
};

unsigned ldac_enc_level_frame_octets(ldac_enc_level_t level)
{
    return (unsigned)level < LDAC_ENC_LEVELS ? s_frame_octets[level] : 0;
}

unsigned ldac_enc_frame_samples(uint32_t rate_hz)
{
    switch (rate_hz) {
    case 44100:
    case 48000:
        return LDAC_ENC_FRAME_SAMPLES;
    case 88200:
    case 96000:
        return LDAC_ENC_FRAME_SAMPLES_MAX;
    default:
        return 0;
    }
}

uint32_t ldac_enc_level_bitrate(ldac_enc_level_t level, uint32_t rate_hz)
{
    unsigned n = ldac_enc_frame_samples(rate_hz);
    if ((unsigned)level >= LDAC_ENC_LEVELS || n == 0) {
        return 0;
    }
    return (uint32_t)((uint64_t)s_frame_octets[level] * 8u * rate_hz / n);
}

ldac_enc_level_t ldac_enc_level_of_octets(unsigned octets)
{
    for (unsigned i = 0; i < LDAC_ENC_LEVELS; i++) {
        if (s_frame_octets[i] == octets) {
            return (ldac_enc_level_t)i;
        }
    }
    return LDAC_ENC_LEVELS;
}

/* Encoder parameters of a frame length (ldaclib_get_encode_setting() and ldaclib_set_encode_info()). */
static bool apply_encode_info(ldac_enc_t *e, unsigned frame_octets)
{
    int nbands, grad_mode, grad_qu_l, grad_qu_h, grad_os_l, grad_os_h, abc;

    /* The setting is chosen by the octets per channel, frame header included. */
    if (LDAC_FAILED(ldaclib_get_encode_setting((int)frame_octets / 2, e->sfid, &nbands, &grad_mode,
                                               &grad_qu_l, &grad_qu_h, &grad_os_l, &grad_os_h, &abc))) {
        return false;
    }
    return !LDAC_FAILED(ldaclib_set_encode_info(e->h, nbands, grad_mode, grad_qu_l, grad_qu_h,
                                                grad_os_l, grad_os_h, abc));
}

static size_t align8(size_t n)
{
    return (n + 7u) & ~(size_t)7u;
}

/* Configuration, encoder parameters and the library's encoder state for the level in force. */
static bool init_encoder(ldac_enc_t *e)
{
    unsigned octets = s_frame_octets[e->level];

    if (LDAC_FAILED(ldaclib_set_config_info(e->h, e->sfid, e->cci, (int)(octets - LDAC_ENC_HEADER_LEN), 0)) ||
        !apply_encode_info(e, octets)) {
        return false;
    }
    /* The state goes into the wrapper's block, cleared, in the same place every time. */
    ldac_state_pool_bind(e->h, e->state, e->state_bytes);
    if (LDAC_FAILED(ldaclib_init_encode(e->h)) || !ldac_state_pool_fits(e->h, e->state, e->state_bytes)) {
        return false;
    }
    /* The init points the MDCT tables at flash; take the copies (again). */
    if (!e->hot_attached && e->area != NULL) {
        size_t at = align8(e->state_bytes);
        e->hot_internal = ldac_hot_tables_attach_at(e, e->frame_samples, e->area + at, e->area_bytes - at);
        e->hot_attached = e->hot_internal;   /* refused: the flash tables, nothing to detach */
    } else if (!e->hot_attached) {
        /* Tried once: an encoder that does not become the holder reads flash until it closes. */
        e->hot_internal = ldac_hot_tables_attach(e, e->frame_samples);
        e->hot_attached = true;
    } else {
        ldac_hot_tables_repoint(e);
    }
    return true;
}

/* Octets of the state block for a channel mode. */
static size_t state_bytes_of(ldac_enc_chmode_t chmode)
{
    /* Both modes have two channels; dual channel codes them in two blocks, stereo in one. */
    return ldac_state_pool_bytes(2, chmode == LDAC_ENC_DUAL_CHANNEL ? 2 : 1);
}

static ldac_enc_t *open_in(uint32_t rate_hz, ldac_enc_chmode_t chmode, ldac_enc_level_t level, void *area,
                           size_t area_bytes, void *block)
{
    int sfid, lib_samples;
    unsigned frame_samples = ldac_enc_frame_samples(rate_hz);

    if (frame_samples == 0 || (unsigned)level >= LDAC_ENC_LEVELS ||
        (chmode != LDAC_ENC_STEREO && chmode != LDAC_ENC_DUAL_CHANNEL) ||
        LDAC_FAILED(ldaclib_get_sampling_rate_index((int)rate_hz, &sfid)) ||
        LDAC_FAILED(ldaclib_get_frame_samples(sfid, &lib_samples)) || (unsigned)lib_samples != frame_samples) {
        return NULL;
    }
    ldac_enc_t *e;
    if (block != NULL) {
        /* Context, handle, then the area (state and table copies), as ldac_enc_block_bytes() counts them. */
        uint8_t *b = block;
        e = (ldac_enc_t *)b;
        memset(e, 0, sizeof(*e));
        e->in_block = true;
        e->h = (HANDLE_LDAC)(b + align8(sizeof(*e)));
        memset(e->h, 0, ldac_state_pool_handle_bytes());
        ldac_state_pool_handle_init(e->h);
    } else {
        e = ctx_calloc(1, sizeof(*e));
        if (e == NULL) {
            return NULL;
        }
#if INTERNAL_IO
        /* The handle as ldaclib_get_handle() makes it, from internal RAM; ldaclib_free_handle() frees it. */
        e->h = io_calloc(1, ldac_state_pool_handle_bytes());
        ldac_state_pool_handle_init(e->h);
#else
        e->h = ldaclib_get_handle();
#endif
    }
    e->state_bytes = state_bytes_of(chmode);
    if (area != NULL) {
        e->area = area;
        e->area_bytes = area_bytes;
        e->state = area;
    } else {
#if INTERNAL_IO
        e->state = io_calloc(1, e->state_bytes);
#else
        e->state = calloc(1, e->state_bytes);   /* from the heap the library's own calloc() used */
#endif
    }
#if INTERNAL_IO
    /*
     * An allocation that fell back to external RAM, or an area any part of
     * which lies there (the table copies go to its end), is refused, not used.
     */
    if (!io_internal(e, sizeof(*e)) || (e->h != NULL && !io_internal(e->h, ldac_state_pool_handle_bytes())) ||
        (e->area != NULL && !io_internal(e->area, e->area_bytes)) ||
        (e->state != NULL && !io_internal(e->state, e->state_bytes))) {
        if (e->in_block) {
            return NULL;   /* nothing allocated: the block is the caller's */
        }
        if (e->h != NULL) {
            ldaclib_free_handle(e->h);
            e->h = NULL;
        }
        if (e->area == NULL) {
            free(e->state);
        }
        e->state = NULL;
    }
#endif
    if (e->h == NULL || e->state == NULL) {
        ldaclib_free_handle(e->h);
        if (e->area == NULL) {
            free(e->state);
        }
        free(e);
        return NULL;
    }
    e->sfid = sfid;
    e->rate_hz = rate_hz;
    e->frame_samples = frame_samples;
    e->cci = chmode == LDAC_ENC_STEREO ? LDAC_CCI_STEREO : LDAC_CCI_DUAL_CHANNEL;
    e->level = level;
    if (!init_encoder(e)) {
        if (e->in_block) {
            if (e->hot_attached) {
                ldac_hot_tables_detach(e);
            }
            return NULL;
        }
        ldac_state_pool_unbind(e->h);
        ldaclib_free_handle(e->h);
        if (e->hot_attached) {
            ldac_hot_tables_detach(e);
        }
        if (e->area == NULL) {
            free(e->state);
        }
        free(e);
        return NULL;
    }
    return e;
}

ldac_enc_t *ldac_enc_open(uint32_t rate_hz, ldac_enc_chmode_t chmode, ldac_enc_level_t level)
{
    return open_in(rate_hz, chmode, level, NULL, 0, NULL);
}

size_t ldac_enc_block_bytes(uint32_t rate_hz, ldac_enc_chmode_t chmode)
{
    unsigned fs = ldac_enc_frame_samples(rate_hz);
    if (fs == 0) {
        return 0;
    }
    return align8(sizeof(ldac_enc_t)) + align8(ldac_state_pool_handle_bytes()) + align8(state_bytes_of(chmode)) +
           ldac_hot_tables_area_bytes(fs);
}

ldac_enc_t *ldac_enc_open_block(uint32_t rate_hz, ldac_enc_chmode_t chmode, ldac_enc_level_t level, void *block,
                                size_t bytes)
{
    const size_t need = ldac_enc_block_bytes(rate_hz, chmode);
    if (block == NULL || ((uintptr_t)block & 7u) != 0 || need == 0 || bytes < need) {
        return NULL;
    }
    const size_t head = align8(sizeof(ldac_enc_t)) + align8(ldac_state_pool_handle_bytes());
    return open_in(rate_hz, chmode, level, (uint8_t *)block + head, bytes - head, block);
}

void ldac_enc_close(ldac_enc_t *e)
{
    if (e == NULL) {
        return;
    }
    if (e->in_block) {
        /* Context, handle, state and copies are the caller's block: only the table pointers are given back. */
        if (e->hot_attached) {
            ldac_hot_tables_detach(e);
        }
        return;
    }
    /* The state is the wrapper's block: the library frees nothing of it. */
    ldac_state_pool_unbind(e->h);
    ldaclib_free_handle(e->h);
    if (e->area == NULL) {
        free(e->state);
    }
    if (e->hot_attached) {
        ldac_hot_tables_detach(e);
    }
    free(e);
}

bool ldac_enc_tables_internal(const ldac_enc_t *e)
{
    return e != NULL && e->hot_internal;
}

size_t ldac_enc_tables_bytes(uint32_t rate_hz)
{
    return ldac_hot_tables_bytes(ldac_enc_frame_samples(rate_hz));
}

size_t ldac_enc_tables_held(void)
{
    return ldac_hot_tables_held();
}

bool ldac_enc_reset(ldac_enc_t *e)
{
    if (e == NULL) {
        return false;
    }
    /*
     * The library has no call that clears its channel state in place, so
     * the state is set up again with the public calls (as the stock layer
     * does on ldacBT_close_handle() and a new init). It lies in the
     * wrapper's block, which init_encoder() clears and hands to the
     * library again: a reset at a stream start takes nothing from the heap
     * and gives nothing back, so it moves no memory while the start's other
     * allocations run.
     */
    ldaclib_clear_error_code(e->h);
    ldaclib_clear_internal_error_code(e->h);
    e->broken = !init_encoder(e);
    return !e->broken;
}

bool ldac_enc_set_level(ldac_enc_t *e, ldac_enc_level_t level)
{
    if (e == NULL || e->broken || (unsigned)level >= LDAC_ENC_LEVELS) {
        return false;
    }
    if (level == e->level) {
        return true;
    }
    unsigned octets = s_frame_octets[level];
    if (!apply_encode_info(e, octets) ||
        LDAC_FAILED(ldaclib_set_encode_frame_length(e->h, (int)(octets - LDAC_ENC_HEADER_LEN)))) {
        /*
         * Not reachable with the table lengths. Put the parameters of the
         * level in force back so the encoder stays consistent.
         */
        apply_encode_info(e, s_frame_octets[e->level]);
        return false;
    }
    e->level = level;
    return true;
}

ldac_enc_level_t ldac_enc_level(const ldac_enc_t *e)
{
    return e != NULL ? e->level : LDAC_ENC_LEVELS;
}

uint32_t ldac_enc_rate(const ldac_enc_t *e)
{
    return e != NULL ? e->rate_hz : 0;
}

/*
 * Encode the input at ch0 / ch1 (ldaclib_encode()'s channel pointers) into
 * out, frame header first. noipa keeps the section name the benchmark's
 * placement fragment names (see the search steps in port/ldaclib.c).
 */
__attribute__((noipa)) static int encode_frame_in(ldac_enc_t *e, LDAC_SMPL_FMT_T fmt, char *ch0, char *ch1, uint8_t *out, size_t out_cap)
{
    const unsigned octets = s_frame_octets[e->level];
    char *ap[2] = { ch0, ch1 };
    int written = 0;
    int sfid, cci, frame_length, frame_status;
    /* The header is packed into a zeroed scratch area, as the stock layer does, then copied. */
    unsigned char hdr[LDAC_ENC_HEADER_LEN + 2] = { 0 };

    uint8_t *dst = out;
#if INTERNAL_IO
    if (!io_internal(out, octets)) {
        dst = e->out;
    }
#endif
#if !PACK_BOUNDED
    if (out_cap < octets + LIB_OVERRUN) {
        dst = e->out;
    }
#endif

    PROF_START();
    LDAC_RESULT r = ldaclib_encode(e->h, ap, fmt, dst + LDAC_ENC_HEADER_LEN, &written);
    PROF_STOP(LDAC_PROF_LIB);
    if (LDAC_FAILED(r) || written != (int)(octets - LDAC_ENC_HEADER_LEN)) {
        return -1;
    }
    if (dst != out) {
        memcpy(out + LDAC_ENC_HEADER_LEN, dst + LDAC_ENC_HEADER_LEN, octets - LDAC_ENC_HEADER_LEN);
    }
    ldaclib_get_config_info(e->h, &sfid, &cci, &frame_length, &frame_status);
    if (LDAC_FAILED(ldaclib_set_frame_header(e->h, hdr, sfid, cci, frame_length, frame_status))) {
        return -1;
    }
    memcpy(out, hdr, LDAC_ENC_HEADER_LEN);
    PROF_STOP(LDAC_PROF_HDR);
    (void)out_cap;
    return (int)octets;
}

/* Encode the prepared per-channel arrays into out (frame header first). */
static int encode_frame(ldac_enc_t *e, LDAC_SMPL_FMT_T fmt, uint8_t *out, size_t out_cap)
{
    return encode_frame_in(e, fmt, (char *)e->pcm[0], (char *)e->pcm[1], out, out_cap);
}

int ldac_enc_encode_s16(ldac_enc_t *e, const int16_t *pcm, uint8_t *out, size_t out_cap)
{
    if (e == NULL || e->broken || pcm == NULL || out == NULL || out_cap < s_frame_octets[e->level]) {
        return -1;
    }
    int16_t *l = (int16_t *)e->pcm[0];
    int16_t *r = (int16_t *)e->pcm[1];
    for (unsigned i = 0; i < e->frame_samples; i++) {
        l[i] = pcm[2 * i];
        r[i] = pcm[2 * i + 1];
    }
    return encode_frame(e, LDAC_SMPL_FMT_S16, out, out_cap);
}

int ldac_enc_encode_s24(ldac_enc_t *e, const int32_t *pcm, uint8_t *out, size_t out_cap)
{
    if (e == NULL || e->broken || pcm == NULL || out == NULL || out_cap < s_frame_octets[e->level]) {
        return -1;
    }
#if defined(LDAC_PORT) && LDAC_PORT
    /*
     * The library from port/ldaclib.c reads the interleaved samples itself,
     * with the conversion below in the same pass (port/ldac_setpcm.h).
     */
#if defined(LDAC_PORT_PROFILE) && LDAC_PORT_PROFILE
    if ((ldac_prof_variant & LDAC_PROF_V_STOCK_PCM) == 0)
#endif
    {
        const int32_t *in = pcm;
#if INTERNAL_IO
        /* The interleaved frame fits the de-interleave scratch exactly (2 x the largest frame). */
        const size_t bytes = (size_t)e->frame_samples * 2u * sizeof(int32_t);
        _Static_assert(sizeof(((ldac_enc_t *)0)->pcm) == 2u * LDAC_ENC_FRAME_SAMPLES_MAX * sizeof(int32_t),
                       "staging area");
        if (!io_internal(pcm, bytes)) {
            memcpy(e->pcm, pcm, bytes);
            in = &e->pcm[0][0];
        }
#endif
        return encode_frame_in(e, LDAC_SMPL_FMT_S32, (char *)in, NULL, out, out_cap);
    }
#endif
    /*
     * 24-bit samples go in as full-scale 32-bit samples (value * 2^8): the
     * library converts both formats with the same scale (float build:
     * (v * 2^8) / 2^16; fixed-point build: (v * 2^8) >> 1), so the encoder
     * sees exactly what it sees for packed 24-bit input. The shift is done
     * on the unsigned value; the result is the two's complement of v * 2^8.
     */
    for (unsigned i = 0; i < e->frame_samples; i++) {
        e->pcm[0][i] = (int32_t)((uint32_t)pcm[2 * i] << 8);
        e->pcm[1][i] = (int32_t)((uint32_t)pcm[2 * i + 1] << 8);
    }
    return encode_frame(e, LDAC_SMPL_FMT_S32, out, out_cap);
}

int32_t *ldac_enc_staging_s24(ldac_enc_t *e, size_t *bytes)
{
    *bytes = 0;
#if defined(LDAC_PORT) && LDAC_PORT
    if (e != NULL) {
        *bytes = (size_t)e->frame_samples * 2u * sizeof(int32_t);
        return &e->pcm[0][0];
    }
#else
    (void)e;
#endif
    return NULL;
}

int ldac_enc_encode_staged_s24(ldac_enc_t *e, uint8_t *out, size_t out_cap)
{
#if defined(LDAC_PORT) && LDAC_PORT
    if (e == NULL || e->broken || out == NULL || out_cap < s_frame_octets[e->level]) {
        return -1;
    }
    /* The library reads the interleaved samples in place (port/ldac_setpcm.h), as ldac_enc_encode_s24() does. */
    return encode_frame_in(e, LDAC_SMPL_FMT_S32, (char *)&e->pcm[0][0], NULL, out, out_cap);
#else
    (void)e;
    (void)out;
    (void)out_cap;
    return -1;
#endif
}
