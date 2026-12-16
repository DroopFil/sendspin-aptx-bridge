/*
 * aac_enc: the project's frame-level wrapper on FAAC (include/aac_enc.h).
 * Project code; FAAC is used through its public API (faac.h) and the two
 * table functions of patch 0002.
 */

#include <stdlib.h>
#include <string.h>

#include "faac.h"
#include "aac_enc.h"
#include "faac_port_pool.h"
#ifdef ESP_PLATFORM
#include "esp_memory_utils.h"
#endif
#ifdef FAAC_STATS
#include "stats.h"
#endif

/* Declared in FAAC's private faac_internal.h (patch 0002). */
int faacEncTablesAcquire(void);
void faacEncTablesRelease(void);

/* The library's lookahead: the first calls after an open return nothing
 * (frame.c, LOOKAHEAD_DEPTH). */
#define AAC_ENC_PRIME_FRAMES 2u
/* The library writes into an output buffer of at least this size on every
 * call, whatever the frame's size (ADTS_FRAMESIZE). */
#define AAC_ENC_LIB_OUT 8192u

struct aac_enc {
    aac_enc_cfg_t     cfg;
    faac_encoder     *h;
    faac_port_arena_t w, b, x;      /* W inside (w) and outside (x) */
    uint32_t          w_place;      /* the parts of W inside */
    uint8_t          *out;          /* library output scratch, end of the B block */
    int               kept;         /* octets of the unit in out; -1 none */
    uint8_t           asc[2];
    unsigned          asc_len;
    uint32_t          bandwidth;
    uint32_t          requant_base;  /* the library's count at the last open */
    bool              failed;
};

size_t aac_enc_w_bytes(void)
{
    return faac_port_w_bytes();
}

size_t aac_enc_b_bytes(void)
{
    return faac_port_b_bytes() + AAC_ENC_LIB_OUT;
}

size_t aac_enc_area_bytes(void)
{
    return aac_enc_area_need(AAC_ENC_PLACE_T);
}

/* The port's array groups of the parts `place` puts inside. */
static unsigned in_groups_of(uint32_t place)
{
    return ((place & AAC_ENC_PLACE_SPEC_L) ? FAAC_PORT_ARR_SPEC_L : 0u) |
           ((place & AAC_ENC_PLACE_SPEC_R) ? FAAC_PORT_ARR_SPEC_R : 0u) |
           ((place & AAC_ENC_PLACE_XFORM) ? FAAC_PORT_ARR_XFORM : 0u) |
           ((place & AAC_ENC_PLACE_CODE) ? FAAC_PORT_ARR_CODE : 0u);
}

/* The parts of W inside for this `place`; an area with no part named holds all of W. */
static uint32_t w_place_of(uint32_t place, bool area)
{
    uint32_t w = place & AAC_ENC_PLACE_W;
    return w == 0 && area ? AAC_ENC_PLACE_W : w;
}

static size_t w_inside_bytes(uint32_t w_place)
{
    return ((w_place & AAC_ENC_PLACE_STATE) ? faac_port_state_bytes() : 0) +
           faac_port_arrays_bytes(in_groups_of(w_place));
}

/* The handle's place at the start of a work area. */
#define HANDLE_BYTES ((sizeof(aac_enc_t) + 7u) & ~(size_t)7u)

size_t aac_enc_handle_bytes(void)
{
    return HANDLE_BYTES;
}

size_t aac_enc_area_need(uint32_t place)
{
    return HANDLE_BYTES + ((w_inside_bytes(w_place_of(place, true)) + 7u) & ~(size_t)7u) +
           ((place & AAC_ENC_PLACE_T) != 0 ? aac_enc_t_bytes() : 0);
}

size_t aac_enc_t_bytes(void)
{
    return faac_port_t_bytes();
}

static esp_err_t map_status(faac_status st)
{
    switch (st) {
    case FAAC_OK: return ESP_OK;
    case FAAC_ERR_NO_MEMORY: return ESP_ERR_NO_MEM;
    case FAAC_ERR_UNSUPPORTED: return ESP_ERR_NOT_SUPPORTED;
    default: return ESP_ERR_INVALID_ARG;
    }
}

/* Opens the library inside the blocks and primes the lookahead. */
static esp_err_t lib_open(aac_enc_t *e)
{
    faac_params p;
    faac_status st = faac_params_init(&p, sizeof(p));
    if (st != FAAC_OK) {
        return map_status(st);
    }
    p.sample_rate = e->cfg.rate_hz;
    p.channels = 2;
    p.object_type = FAAC_OBJ_LC;
    p.stream_format = FAAC_STREAM_RAW;
    p.input_format = e->cfg.bits == 16 ? FAAC_INPUT_16BIT : FAAC_INPUT_24IN32;
    p.bit_rate = e->cfg.bitrate_bps;
    p.peak_bit_rate = e->cfg.peak_bps;
    p.rate_control = e->cfg.rc == AAC_ENC_RC_CBR ? FAAC_RC_CBR : FAAC_RC_ABR;
    p.flags = (e->cfg.flags & AAC_ENC_F_TNS) ? FAAC_FLAG_TNS : 0;   /* never PNS */
    switch (e->cfg.flags & (AAC_ENC_F_MS | AAC_ENC_F_IS)) {
    case AAC_ENC_F_MS | AAC_ENC_F_IS: p.stereo_mode = FAAC_STEREO_AUTO; break;
    case AAC_ENC_F_MS: p.stereo_mode = FAAC_STEREO_MS; break;
    case AAC_ENC_F_IS: p.stereo_mode = FAAC_STEREO_IS; break;
    default: p.stereo_mode = FAAC_STEREO_LR; break;
    }
    p.short_control = (e->cfg.flags & AAC_ENC_F_NOSHORT) ? FAAC_SHORTCTL_NOSHORT : FAAC_SHORTCTL_NORMAL;

    e->w.used = 0;
    e->w.overflow = false;
    e->b.used = 0;
    e->b.overflow = false;
    e->x.used = 0;
    e->x.overflow = false;
    faac_port_arena_begin((e->w_place & AAC_ENC_PLACE_STATE) ? &e->w : &e->x, &e->b, &e->w, &e->x,
                          in_groups_of(e->w_place));
    st = faac_encoder_open(&p, &e->h);
    faac_port_arena_end();
    if (st != FAAC_OK) {
        e->h = NULL;
        return map_status(st);
    }

    faac_encoder_info info = { .struct_size = sizeof(info) };
    st = faac_encoder_get_info(e->h, &info);
    if (st != FAAC_OK || info.asc_size != sizeof(e->asc) || info.frame_samples != AAC_ENC_FRAME_SAMPLES) {
        faac_encoder_close(&e->h);
        return ESP_ERR_NOT_SUPPORTED;
    }
    memcpy(e->asc, info.asc, sizeof(e->asc));
    e->asc_len = sizeof(e->asc);
    e->bandwidth = info.bandwidth;

    /* Fill the lookahead with silence; the calls return no unit. The output
     * scratch (one frame of 32-bit samples) serves as the silent input: a
     * call that returns no unit writes no output. */
    _Static_assert(AAC_ENC_LIB_OUT >= AAC_ENC_FRAME_SAMPLES * 2u * sizeof(int32_t), "scratch holds a frame");
    memset(e->out, 0, AAC_ENC_LIB_OUT);
    for (unsigned i = 0; i < AAC_ENC_PRIME_FRAMES; i++) {
        uint32_t written = 0;
        st = faac_encoder_encode(e->h, e->out, AAC_ENC_FRAME_SAMPLES * 2u, e->out, AAC_ENC_LIB_OUT, &written);
        if (st != FAAC_OK || written != 0) {
            faac_encoder_close(&e->h);
            return ESP_FAIL;
        }
    }
    e->kept = -1;
#ifdef FAAC_STATS
    e->requant_base = g_faacStats.peakRetryFrames;
#endif
    return ESP_OK;
}

esp_err_t aac_enc_open(const aac_enc_cfg_t *cfg, aac_enc_t **out)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (cfg == NULL || (cfg->rate_hz != 44100 && cfg->rate_hz != 48000) ||
        (cfg->bits != 16 && cfg->bits != 24) || (cfg->rc != AAC_ENC_RC_ABR && cfg->rc != AAC_ENC_RC_CBR) ||
        cfg->bitrate_bps == 0 ||
        (cfg->area != NULL && (cfg->area_bytes < aac_enc_area_need(cfg->place & ~AAC_ENC_PLACE_T) ||
                               ((uintptr_t)cfg->area & 7u) != 0)) ||
        (cfg->flags & ~(AAC_ENC_F_TNS | AAC_ENC_F_MS | AAC_ENC_F_IS | AAC_ENC_F_NOSHORT)) != 0) {
        return ESP_ERR_INVALID_ARG;
    }
    /* The handle at the start of the area, else from the heap. */
    aac_enc_t *e = cfg->area != NULL ? (aac_enc_t *)cfg->area : calloc(1, sizeof(*e));
    if (e == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (cfg->area != NULL) {
        memset(e, 0, sizeof(*e));
    }
    uint8_t *const area_w = cfg->area != NULL ? (uint8_t *)cfg->area + HANDLE_BYTES : NULL;
    const size_t area_w_bytes = cfg->area != NULL ? cfg->area_bytes - HANDLE_BYTES : 0;
    e->cfg = *cfg;
    e->w_place = w_place_of(cfg->place, cfg->area != NULL);
    e->w.size = w_inside_bytes(e->w_place);
    e->x.size = aac_enc_w_bytes() - e->w.size;
    e->b.size = aac_enc_b_bytes() - AAC_ENC_LIB_OUT;
    const bool t_in_area = cfg->area != NULL && (cfg->place & AAC_ENC_PLACE_T) != 0 &&
                           cfg->area_bytes >= aac_enc_area_need(cfg->place);
    if (cfg->area != NULL) {
        /* Tables in the area: no other encoder may hold them. */
        if (t_in_area && faac_port_tables_held(NULL) != 0) {
            return ESP_ERR_INVALID_STATE;
        }
        e->w.base = area_w;
    } else if (e->w.size != 0) {
        e->w.base = faac_port_heap_alloc(e->w.size, true);
    }
    e->b.base = faac_port_heap_alloc(aac_enc_b_bytes(), (cfg->place & AAC_ENC_PLACE_B) != 0);
    if (e->x.size != 0) {
        e->x.base = faac_port_heap_alloc(e->x.size, false);
    }
    esp_err_t err = ESP_ERR_NO_MEM;
    if ((e->w.size == 0 || e->w.base != NULL) && e->b.base != NULL && (e->x.size == 0 || e->x.base != NULL)) {
        e->out = e->b.base + e->b.size;
        /* The encoder's own reference keeps the tables across resets. */
        faac_port_tables_place((cfg->place & AAC_ENC_PLACE_T) != 0);
        if (t_in_area) {
            size_t w = (e->w.size + 7u) & ~(size_t)7u;
            faac_port_tables_at(area_w + w, area_w_bytes - w);
        }
        int acquired = faacEncTablesAcquire();
        faac_port_tables_at(NULL, 0);
        if (acquired) {
            err = lib_open(e);
            if (err != ESP_OK) {
                faacEncTablesRelease();
            }
        }
    }
    if (err != ESP_OK) {
        if (cfg->area == NULL) {
            faac_port_heap_free(e->w.base);
        }
        faac_port_heap_free(e->b.base);
        faac_port_heap_free(e->x.base);
        if (cfg->area == NULL) {
            free(e);
        }
        return err;
    }
    *out = e;
    return ESP_OK;
}

esp_err_t aac_enc_reset_bits(aac_enc_t *e, unsigned bits)
{
    if (e == NULL || (bits != 16 && bits != 24)) {
        return ESP_ERR_INVALID_ARG;
    }
    e->cfg.bits = bits;
    return aac_enc_reset(e);
}

esp_err_t aac_enc_reset(aac_enc_t *e)
{
    if (e == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (e->h != NULL) {
        faac_encoder_close(&e->h);
    }
    esp_err_t err = lib_open(e);
    e->failed = err != ESP_OK;
    return err;
}

void aac_enc_close(aac_enc_t *e)
{
    if (e == NULL) {
        return;
    }
    if (e->h != NULL) {
        faac_encoder_close(&e->h);
    }
    faacEncTablesRelease();
    const bool in_area = e->cfg.area != NULL;
    if (!in_area) {
        faac_port_heap_free(e->w.base);
    }
    faac_port_heap_free(e->b.base);
    faac_port_heap_free(e->x.base);
    if (!in_area) {
        free(e);
    }
}

static int encode(aac_enc_t *e, const void *pcm, unsigned bits)
{
    if (e == NULL || pcm == NULL || e->failed || e->h == NULL || bits != e->cfg.bits) {
        return -1;
    }
    uint32_t written = 0;
    e->kept = -1;
    faac_status st = faac_encoder_encode(e->h, pcm, AAC_ENC_FRAME_SAMPLES * 2u, e->out, AAC_ENC_LIB_OUT, &written);
    if (st != FAAC_OK || written == 0 || written > AAC_ENC_AU_MAX) {
        return -1;
    }
    e->kept = (int)written;
    return (int)written;
}

int aac_enc_take(aac_enc_t *e, uint8_t *out, size_t out_cap)
{
    if (e == NULL || out == NULL || e->kept < 0 || (size_t)e->kept > out_cap) {
        return -1;
    }
    memcpy(out, e->out, (size_t)e->kept);
    return e->kept;
}

int aac_enc_encode_s24_keep(aac_enc_t *e, const int32_t *pcm)
{
    return encode(e, pcm, 24);
}

int aac_enc_encode_s16_keep(aac_enc_t *e, const int16_t *pcm)
{
    return encode(e, pcm, 16);
}

int aac_enc_encode_s24(aac_enc_t *e, const int32_t *pcm, uint8_t *out, size_t out_cap)
{
    if (encode(e, pcm, 24) < 0) {
        return -1;
    }
    return aac_enc_take(e, out, out_cap);
}

int aac_enc_encode_s16(aac_enc_t *e, const int16_t *pcm, uint8_t *out, size_t out_cap)
{
    if (encode(e, pcm, 16) < 0) {
        return -1;
    }
    return aac_enc_take(e, out, out_cap);
}

const uint8_t *aac_enc_asc(const aac_enc_t *e, unsigned *len)
{
    if (e == NULL) {
        return NULL;
    }
    if (len != NULL) {
        *len = e->asc_len;
    }
    return e->asc;
}

uint32_t aac_enc_delay_frames(const aac_enc_t *e)
{
    (void)e;
    return AAC_ENC_DELAY_FRAMES;
}

uint32_t aac_enc_bandwidth(const aac_enc_t *e)
{
    return e != NULL ? e->bandwidth : 0;
}

void aac_enc_mem(const aac_enc_t *e, aac_enc_mem_t *m)
{
    if (m == NULL) {
        return;
    }
    memset(m, 0, sizeof(*m));
    m->t_bytes = faac_port_tables_held(&m->t_internal);
    if (e == NULL) {
        return;
    }
    m->w_bytes = e->w.size + e->x.size;
    m->b_bytes = e->b.size + AAC_ENC_LIB_OUT;
    m->w_used = e->w.used + e->x.used;
    m->x_bytes = e->x.size;
    m->w_place = e->w_place;
    m->b_used = e->b.used + AAC_ENC_LIB_OUT;
#ifdef ESP_PLATFORM
    m->w_internal = e->x.size == 0 && esp_ptr_internal(e->w.base);
    m->b_internal = esp_ptr_internal(e->b.base);
#endif
}

uint32_t aac_enc_requant_frames(const aac_enc_t *e)
{
#ifdef FAAC_STATS
    return e != NULL ? g_faacStats.peakRetryFrames - e->requant_base : 0;
#else
    (void)e;
    return UINT32_MAX;
#endif
}
