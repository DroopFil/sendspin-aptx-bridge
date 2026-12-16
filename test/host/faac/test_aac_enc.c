/*
 * Tests of the wrapper aac_enc (components/faac) that need its API rather
 * than files:
 *
 *   test_aac_enc asc | reset | mem | s24 | delay | tables | args | area | arrays
 *
 * The program is linked with --wrap for malloc, calloc, realloc and free,
 * so that every heap call of the wrapper and the library is counted: the
 * reset test requires none between open and close.
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aac_enc.h"
#include "faac_port_pool.h"
#include "faad3.h"

#define FS AAC_ENC_FRAME_SAMPLES

/* --- heap counter ----------------------------------------------------------- */

void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t m);
void *__real_realloc(void *p, size_t n);
void __real_free(void *p);

static unsigned s_heap_calls;

void *__wrap_malloc(size_t n) { s_heap_calls++; return __real_malloc(n); }
void *__wrap_calloc(size_t n, size_t m) { s_heap_calls++; return __real_calloc(n, m); }
void *__wrap_realloc(void *p, size_t n) { s_heap_calls++; return __real_realloc(p, n); }
void __wrap_free(void *p) { if (p != NULL) s_heap_calls++; __real_free(p); }

/* --- signals ------------------------------------------------------------------- */

static uint32_t s_rng = 0x9E3779B9u;

static uint32_t rng(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return s_rng;
}

/* Tones, a decaying noise burst every eighth frame, and low bits in use. */
static void signal(int32_t *pcm, size_t frames, double rate)
{
    for (size_t i = 0; i < frames; i++) {
        double t = (double)i / rate;
        double env = exp(-(double)(i % (FS * 8)) / 900.0);
        double n = (double)(int32_t)rng() / 2147483648.0;
        double l = 0.3 * sin(2 * M_PI * 441.0 * t) + 0.1 * sin(2 * M_PI * 5003.0 * t) + 0.4 * n * env;
        double r = 0.3 * sin(2 * M_PI * 660.0 * t + 0.5) + 0.1 * sin(2 * M_PI * 7919.0 * t) + 0.3 * n * env;
        pcm[2 * i] = (int32_t)lrint(l * 8388607.0);
        pcm[2 * i + 1] = (int32_t)lrint(r * 8388607.0);
    }
}

static const aac_enc_cfg_t base_cfg = {
    .rate_hz = 48000, .bits = 24, .bitrate_bps = 320000, .peak_bps = 372000,
    .rc = AAC_ENC_RC_ABR, .flags = AAC_ENC_F_DEFAULT, .place = 0,
};

static int s_fail;

#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); s_fail = 1; } } while (0)

/* Encodes nfr frames; out receives the concatenated units, lens the lengths. */
static int encode_run(aac_enc_t *e, const int32_t *pcm, unsigned nfr, uint8_t *out, int *lens)
{
    size_t pos = 0;
    for (unsigned f = 0; f < nfr; f++) {
        int n = aac_enc_encode_s24(e, pcm + (size_t)f * FS * 2, out + pos, AAC_ENC_AU_MAX);
        if (n <= 0) {
            return -1;
        }
        lens[f] = n;
        pos += (size_t)n;
    }
    return (int)pos;
}

static void test_asc(void)
{
    static const struct { uint32_t rate; uint8_t a, b; } v[] = {
        { 44100, 0x12, 0x10 }, /* LC (2), index 4, two channels */
        { 48000, 0x11, 0x90 }, /* LC (2), index 3, two channels */
    };
    for (unsigned i = 0; i < 2; i++) {
        aac_enc_cfg_t c = base_cfg;
        c.rate_hz = v[i].rate;
        c.peak_bps = 0;
        aac_enc_t *e;
        CHECK(aac_enc_open(&c, &e) == ESP_OK, "open %u", v[i].rate);
        unsigned len = 0;
        const uint8_t *asc = aac_enc_asc(e, &len);
        CHECK(len == 2 && asc[0] == v[i].a && asc[1] == v[i].b, "asc at %u: %02x %02x", v[i].rate, asc[0], asc[1]);
        printf("asc %u Hz: %02x %02x, bandwidth %u Hz\n", v[i].rate, asc[0], asc[1], aac_enc_bandwidth(e));
        CHECK(aac_enc_bandwidth(e) >= 17000, "bandwidth %u below 17 kHz at 320 kbit/s", aac_enc_bandwidth(e));
        aac_enc_close(e);
    }
}

static void test_reset(void)
{
    const unsigned nfr = 60;
    int32_t *pcm = malloc((size_t)nfr * FS * 2 * sizeof(*pcm));
    /* b holds two runs */
    uint8_t *a = malloc((size_t)nfr * AAC_ENC_AU_MAX), *b = malloc(2u * nfr * AAC_ENC_AU_MAX);
    int *la = malloc(nfr * sizeof(int)), *lb = malloc(nfr * sizeof(int));
    signal(pcm, (size_t)nfr * FS, 48000.0);
    for (int rc = 0; rc < 2; rc++) {
        aac_enc_cfg_t c = base_cfg;
        c.rc = rc ? AAC_ENC_RC_CBR : AAC_ENC_RC_ABR;
        aac_enc_t *e;
        CHECK(aac_enc_open(&c, &e) == ESP_OK, "open");
        unsigned before = s_heap_calls;
        int na = encode_run(e, pcm, nfr, a, la);
        CHECK(aac_enc_reset(e) == ESP_OK, "reset");
        int nb = encode_run(e, pcm, nfr, b, lb);
        /* a reset in mid-stream, after a different history */
        encode_run(e, pcm + FS * 2 * 7, 11, b + nb, lb);
        CHECK(aac_enc_reset(e) == ESP_OK, "reset 2");
        int nc = encode_run(e, pcm, nfr, b + nb, lb);
        unsigned calls = s_heap_calls - before;
        CHECK(na > 0 && na == nb && nb == nc, "lengths %d %d %d", na, nb, nc);
        CHECK(memcmp(a, b, (size_t)na) == 0 && memcmp(a, b + nb, (size_t)na) == 0, "output after reset differs");
        CHECK(calls == 0, "%u heap calls between open and close", calls);
        aac_enc_mem_t m;
        aac_enc_mem(e, &m);
        CHECK(m.w_used <= m.w_bytes && m.b_used <= m.b_bytes, "pool overflow");
        CHECK(m.w_bytes * 100 <= m.w_used * 105 && m.b_bytes * 100 <= m.b_used * 105,
              "pools more than 5 %% above use: W %zu/%zu B %zu/%zu", m.w_used, m.w_bytes, m.b_used, m.b_bytes);
        printf("reset %s: %d octets in %u frames equal after reset, 0 heap calls\n", rc ? "cbr" : "abr", na, nfr);
        aac_enc_close(e);
    }
    free(pcm); free(a); free(b); free(la); free(lb);
}

static void test_mem(void)
{
    aac_enc_t *e;
    CHECK(aac_enc_open(&base_cfg, &e) == ESP_OK, "open");
    aac_enc_mem_t m;
    aac_enc_mem(e, &m);
    printf("classes (this host's layout, %zu-bit pointers):\n", sizeof(void *) * 8);
    printf("  T shared tables  %6zu octets\n", m.t_bytes);
    printf("  W working state  %6zu octets (library took %zu)\n", m.w_bytes, m.w_used);
    printf("  B buffers        %6zu octets (library took %zu, of it 8192 output scratch)\n", m.b_bytes, m.b_used);
    CHECK(m.t_bytes == aac_enc_t_bytes() && m.w_bytes == aac_enc_w_bytes() && m.b_bytes == aac_enc_b_bytes(),
          "reported sizes differ from the size functions");
    CHECK(m.w_used == m.w_bytes, "W: library took %zu of %zu", m.w_used, m.w_bytes);
    CHECK(m.b_used == m.b_bytes, "B: library took %zu of %zu", m.b_used, m.b_bytes);
    aac_enc_close(e);
}

static void test_s24(void)
{
    const unsigned nfr = 40;
    size_t ns = (size_t)nfr * FS * 2;
    int32_t *pcm = malloc(ns * sizeof(*pcm)), *pcm16x = malloc(ns * sizeof(*pcm));
    int16_t *pcm16 = malloc(ns * sizeof(*pcm16));
    signal(pcm, (size_t)nfr * FS, 48000.0);
    for (size_t i = 0; i < ns; i++) {
        int32_t s = (pcm[i] + 128) >> 8;
        if (s > 32767) s = 32767;
        pcm16[i] = (int16_t)s;
        pcm16x[i] = s * 256;
    }
    uint8_t *a = malloc((size_t)nfr * AAC_ENC_AU_MAX), *b = malloc((size_t)nfr * AAC_ENC_AU_MAX);
    uint8_t *c = malloc((size_t)nfr * AAC_ENC_AU_MAX);
    int *lens = malloc(nfr * sizeof(int));
    aac_enc_cfg_t c16 = base_cfg;
    c16.bits = 16;
    aac_enc_t *e16, *e24;
    CHECK(aac_enc_open(&c16, &e16) == ESP_OK, "open 16");
    size_t na = 0;
    for (unsigned f = 0; f < nfr; f++) {
        int n = aac_enc_encode_s16(e16, pcm16 + (size_t)f * FS * 2, a + na, AAC_ENC_AU_MAX);
        CHECK(n > 0, "encode 16");
        na += (size_t)n;
    }
    CHECK(aac_enc_encode_s24(e16, pcm, b, AAC_ENC_AU_MAX) < 0, "24-bit call accepted by a 16-bit encoder");
    aac_enc_close(e16);
    CHECK(aac_enc_open(&base_cfg, &e24) == ESP_OK, "open 24");
    int nb = encode_run(e24, pcm16x, nfr, b, lens);
    CHECK(aac_enc_reset(e24) == ESP_OK, "reset");
    int nc = encode_run(e24, pcm, nfr, c, lens);
    /* A reset to 16-bit input: the stream of a newly opened 16-bit encoder. */
    CHECK(aac_enc_reset_bits(e24, 16) == ESP_OK, "reset to 16 bits");
    size_t nd = 0;
    uint8_t *d = malloc((size_t)nfr * AAC_ENC_AU_MAX);
    for (unsigned f = 0; f < nfr; f++) {
        int n = aac_enc_encode_s16(e24, pcm16 + (size_t)f * FS * 2, d + nd, AAC_ENC_AU_MAX);
        CHECK(n > 0, "encode 16 after reset_bits");
        nd += n > 0 ? (size_t)n : 0;
    }
    CHECK(nd == na && memcmp(a, d, na) == 0, "16-bit stream after reset_bits differs from a 16-bit open");
    CHECK(aac_enc_reset_bits(e24, 24) == ESP_OK && encode_run(e24, pcm, nfr, d, lens) == nc &&
          memcmp(c, d, (size_t)nc) == 0, "24-bit stream after reset_bits back differs");
    free(d);
    aac_enc_close(e24);
    CHECK((size_t)nb == na && memcmp(a, b, na) == 0, "16-bit samples x 256 as 24-in-32 differ from 16-bit input");
    CHECK(!(nc == nb && memcmp(b, c, (size_t)nb) == 0), "the low eight bits did not change the stream");
    printf("s24: 16-bit x 256 equals 16-bit input (%zu octets); low bits change the stream\n", na);
    free(pcm); free(pcm16x); free(pcm16); free(a); free(b); free(c); free(lens);
}

static void test_delay(void)
{
    const unsigned nfr = 24;
    size_t ns = (size_t)nfr * FS * 2;
    int32_t *pcm = calloc(ns, sizeof(*pcm));
    const size_t at = 5000;
    pcm[2 * at] = pcm[2 * at + 1] = 4000000;
    aac_enc_t *e;
    CHECK(aac_enc_open(&base_cfg, &e) == ESP_OK, "open");
    faad_config fc;
    faad_config_init(&fc, sizeof(fc));
    fc.stream_format = FAAD_STREAM_RAW;
    fc.output_format = FAAD_OUTPUT_24IN32;
    unsigned asc_len;
    const uint8_t *asc = aac_enc_asc(e, &asc_len);
    faad_decoder *d = NULL;
    CHECK(faad_decoder_open(&fc, asc, asc_len, &d) == FAAD_OK, "faad open");
    int32_t *out = calloc(ns, sizeof(*out));
    faad_stream_info info = { .struct_size = sizeof(info) };
    faad_decoder_get_info(d, &info);
    uint8_t *frame = malloc(info.max_output_bytes);
    static uint8_t au[AAC_ENC_AU_MAX];
    for (unsigned f = 0; f < nfr; f++) {
        int n = aac_enc_encode_s24(e, pcm + (size_t)f * FS * 2, au, sizeof(au));
        uint32_t used = 0, written = 0, flags = 0;
        faad_status st = n > 0 ? faad_decode_frame(d, au, (uint32_t)n, &used, frame, info.max_output_bytes, &written,
                                                   &flags) : FAAD_ERR_INVALID_ARGUMENT;
        CHECK(st == FAAD_OK && written == FS * 2 * 4, "decode %u: %s, %u octets", f, faad_strerror(st), written);
        if (st == FAAD_OK && written == FS * 2 * 4) {
            memcpy(out + (size_t)f * FS * 2, frame, written);
        }
    }
    free(frame);
    size_t peak = 0;
    int32_t best = 0;
    for (size_t i = 0; i < (size_t)nfr * FS; i++) {
        int32_t v = abs(out[2 * i]);
        if (v > best) {
            best = v;
            peak = i;
        }
    }
    CHECK(peak - at == aac_enc_delay_frames(e), "impulse at %zu came out at %zu: delay %zu, declared %u", at, peak,
          peak - at, aac_enc_delay_frames(e));
    printf("delay: %zu PCM frames (declared %u)\n", peak - at, aac_enc_delay_frames(e));
    faad_decoder_close(&d);
    aac_enc_close(e);
    free(pcm);
    free(out);
}

static void test_tables(void)
{
    bool internal;
    CHECK(faac_port_tables_held(&internal) == 0, "tables held before any open");
    aac_enc_t *a, *b;
    aac_enc_cfg_t c = base_cfg;
    CHECK(aac_enc_open(&c, &a) == ESP_OK, "open a");
    size_t t = faac_port_tables_held(&internal);
    c.rate_hz = 44100;
    c.peak_bps = 341775;
    CHECK(aac_enc_open(&c, &b) == ESP_OK, "open b");
    CHECK(faac_port_tables_held(&internal) == t && t == aac_enc_t_bytes(), "tables: %zu, expected %zu", t,
          aac_enc_t_bytes());
    aac_enc_close(a);
    CHECK(faac_port_tables_held(&internal) == t, "tables freed while an encoder is open");
    aac_enc_close(b);
    CHECK(faac_port_tables_held(&internal) == 0, "tables kept after the last close");
    printf("tables: %zu octets, shared by two encoders, freed with the last\n", t);
}

static void test_args(void)
{
    aac_enc_t *e = (aac_enc_t *)1;
    aac_enc_cfg_t c = base_cfg;
    c.rate_hz = 32000;
    CHECK(aac_enc_open(&c, &e) == ESP_ERR_INVALID_ARG && e == NULL, "32 kHz accepted");
    c = base_cfg;
    c.bits = 20;
    CHECK(aac_enc_open(&c, &e) == ESP_ERR_INVALID_ARG, "20 bits accepted");
    c = base_cfg;
    c.peak_bps = 200000;
    CHECK(aac_enc_open(&c, &e) != ESP_OK, "peak below average accepted");
    c = base_cfg;
    c.flags = 1u << 9;
    CHECK(aac_enc_open(&c, &e) == ESP_ERR_INVALID_ARG, "unknown flag accepted");
    CHECK(faac_port_tables_held(NULL) == 0, "tables left after failed opens");
    /* every flag combination opens and encodes */
    static int32_t pcm[FS * 2];
    static uint8_t au[AAC_ENC_AU_MAX];
    for (uint32_t f = 0; f < 16; f++) {
        c = base_cfg;
        c.flags = f;
        CHECK(aac_enc_open(&c, &e) == ESP_OK && aac_enc_encode_s24(e, pcm, au, sizeof(au)) > 0, "flags %u", f);
        aac_enc_close(e);
    }
    printf("args: bad configurations refused, every flag combination encodes\n");
}

/* A caller-owned work area for W and T: same output as the heap blocks,
 * only the context and B from the heap, nothing of the area freed, and the
 * tables refused into an area while another encoder holds them. */
static void test_area(void)
{
    const unsigned nfr = 30;
    int32_t *pcm = malloc((size_t)nfr * FS * 2 * sizeof(*pcm));
    uint8_t *a = malloc((size_t)nfr * AAC_ENC_AU_MAX), *b = malloc((size_t)nfr * AAC_ENC_AU_MAX);
    int *lens = malloc(nfr * sizeof(int));
    signal(pcm, (size_t)nfr * FS, 48000.0);
    size_t bytes = aac_enc_area_bytes();
    void *area = aligned_alloc(8, (bytes + 7u) & ~(size_t)7u);
    aac_enc_t *e, *h;
    CHECK(aac_enc_open(&base_cfg, &h) == ESP_OK, "open heap");
    int na = encode_run(h, pcm, nfr, a, lens);
    aac_enc_cfg_t c = base_cfg;
    c.place = AAC_ENC_PLACE_T;
    c.area = area;
    c.area_bytes = bytes;
    CHECK(aac_enc_open(&c, &e) == ESP_ERR_INVALID_STATE, "area accepted while another encoder holds the tables");
    aac_enc_close(h);
    c.area_bytes = aac_enc_area_need(0) - 1;
    CHECK(aac_enc_open(&c, &e) == ESP_ERR_INVALID_ARG, "area shorter than W accepted");
    /* Too short for T as well: T from the heap, W in the area. */
    c.area_bytes = bytes - 1;
    CHECK(aac_enc_open(&c, &e) == ESP_OK, "area for W only, T asked inside");
    CHECK(encode_run(e, pcm, nfr, b, lens) == na && memcmp(a, b, (size_t)na) == 0, "output with T from the heap");
    aac_enc_close(e);
    c.area_bytes = bytes;
    unsigned before = s_heap_calls;
    CHECK(aac_enc_open(&c, &e) == ESP_OK, "open area");
    unsigned open_calls = s_heap_calls - before;
    bool internal;
    CHECK(faac_port_tables_held(&internal) == aac_enc_t_bytes(), "tables not held");
    int nb = encode_run(e, pcm, nfr, b, lens);
    CHECK(na == nb && memcmp(a, b, (size_t)na) == 0, "area output differs from heap output");
    before = s_heap_calls;
    aac_enc_close(e);
    unsigned close_calls = s_heap_calls - before;
    CHECK(open_calls == 1 && close_calls == 1, "heap calls open %u close %u, expected 1 and 1 (B; the context is in the area)",
          open_calls, close_calls);
    CHECK(faac_port_tables_held(NULL) == 0, "tables held after close");
    printf("area: %zu octets for the context, W and T; output equal; heap calls only for B\n", bytes);

    /* W alone in the area (T outside, the firmware's default): T from the heap, same output. */
    c.place = 0;
    c.area_bytes = aac_enc_area_need(0);
    CHECK(c.area_bytes + aac_enc_t_bytes() == bytes, "area for W alone");
    before = s_heap_calls;
    CHECK(aac_enc_open(&c, &e) == ESP_OK, "open area W only");
    open_calls = s_heap_calls - before;
    CHECK(faac_port_tables_held(&internal) == aac_enc_t_bytes(), "tables not held (W only)");
    nb = encode_run(e, pcm, nfr, b, lens);
    CHECK(na == nb && memcmp(a, b, (size_t)na) == 0, "W-only area output differs from heap output");
    before = s_heap_calls;
    aac_enc_close(e);
    close_calls = s_heap_calls - before;
    CHECK(open_calls == 2 && close_calls == 2, "W only: heap calls open %u close %u, expected 2 and 2 (B, T)",
          open_calls, close_calls);
    printf("area: %zu octets for W alone; output equal; T from the heap\n", c.area_bytes);
    free(area); free(pcm); free(a); free(b); free(lens);
}

/*
 * The working arrays (patch 0010): the library asks AllocArray for the five
 * arrays of the port's table, in its order and sizes; every combination of
 * parts of W inside gives the all-inside output, with the inside and
 * outside blocks taking exactly their parts; and the same in an area of
 * exactly the inside part, with a reset between two runs.
 */
static void test_arrays(void)
{
    const unsigned nfr = 30;
    int32_t *pcm = malloc((size_t)nfr * FS * 2 * sizeof(*pcm));
    uint8_t *a = malloc((size_t)nfr * AAC_ENC_AU_MAX), *b = malloc((size_t)nfr * AAC_ENC_AU_MAX);
    int *lens = malloc(nfr * sizeof(int));
    signal(pcm, (size_t)nfr * FS, 48000.0);
    aac_enc_t *e;
    aac_enc_cfg_t c = base_cfg;
    c.place = AAC_ENC_PLACE_W;
    CHECK(aac_enc_open(&c, &e) == ESP_OK, "open all inside");
    size_t seen[FAAC_PORT_ARRAYS + 1];
    unsigned n = faac_port_arrays_seen(seen);
    CHECK(n == FAAC_PORT_ARRAYS, "%u arrays asked for, table has %u", n, FAAC_PORT_ARRAYS);
    for (unsigned k = 0; k < n && k < FAAC_PORT_ARRAYS; k++) {
        CHECK(seen[k] == faac_port_array_bytes(k), "array %u: %zu octets, table %zu", k, seen[k],
              faac_port_array_bytes(k));
    }
    int na = encode_run(e, pcm, nfr, a, lens);
    aac_enc_close(e);
    CHECK(aac_enc_w_bytes() == faac_port_state_bytes() + faac_port_arrays_bytes(FAAC_PORT_ARR_ALL),
          "W is the small state plus the arrays");
    printf("arrays: state %zu, spectrum %zu + %zu, transform %zu, codewords %zu octets (this host's layout)\n",
           faac_port_state_bytes(), faac_port_arrays_bytes(FAAC_PORT_ARR_SPEC_L),
           faac_port_arrays_bytes(FAAC_PORT_ARR_SPEC_R), faac_port_arrays_bytes(FAAC_PORT_ARR_XFORM),
           faac_port_arrays_bytes(FAAC_PORT_ARR_CODE));
    static const uint32_t parts[5] = { AAC_ENC_PLACE_STATE, AAC_ENC_PLACE_SPEC_L, AAC_ENC_PLACE_SPEC_R,
                                       AAC_ENC_PLACE_XFORM, AAC_ENC_PLACE_CODE };
    for (uint32_t x = 0; x < 32; x++) {
        uint32_t in = 0;
        for (unsigned i = 0; i < 5; i++) {
            if (x & (1u << i)) {
                in |= parts[i];
            }
        }
        const size_t inside = ((in & AAC_ENC_PLACE_STATE) ? faac_port_state_bytes() : 0) +
                              faac_port_arrays_bytes(((in & AAC_ENC_PLACE_SPEC_L) ? FAAC_PORT_ARR_SPEC_L : 0) |
                                                     ((in & AAC_ENC_PLACE_SPEC_R) ? FAAC_PORT_ARR_SPEC_R : 0) |
                                                     ((in & AAC_ENC_PLACE_XFORM) ? FAAC_PORT_ARR_XFORM : 0) |
                                                     ((in & AAC_ENC_PLACE_CODE) ? FAAC_PORT_ARR_CODE : 0));
        c = base_cfg;
        c.place = in;
        CHECK(aac_enc_open(&c, &e) == ESP_OK, "open parts %02x", (unsigned)in);
        aac_enc_mem_t m;
        aac_enc_mem(e, &m);
        CHECK(m.w_bytes == aac_enc_w_bytes() && m.w_used == m.w_bytes, "parts %02x: W %zu used %zu",
              (unsigned)in, m.w_bytes, m.w_used);
        CHECK(m.x_bytes == aac_enc_w_bytes() - inside && m.w_place == in, "parts %02x: outside %zu",
              (unsigned)in, m.x_bytes);
        CHECK(encode_run(e, pcm, nfr, b, lens) == na && memcmp(a, b, (size_t)na) == 0, "parts %02x: output differs",
              (unsigned)in);
        aac_enc_close(e);

        if (in == 0) {
            continue;   /* an area with no part named holds all of W: covered by test_area */
        }
        /* In an area of exactly the inside part, with a reset between two runs. */
        size_t need = aac_enc_area_need(c.place);
        CHECK(need == aac_enc_handle_bytes() + ((inside + 7u) & ~(size_t)7u), "parts %02x: area need %zu",
              (unsigned)in, need);
        void *area = aligned_alloc(8, need);
        c.area = area;
        c.area_bytes = need - 8;
        CHECK(aac_enc_open(&c, &e) == ESP_ERR_INVALID_ARG, "parts %02x: short area accepted", (unsigned)in);
        c.area_bytes = need;
        unsigned before = s_heap_calls;
        CHECK(aac_enc_open(&c, &e) == ESP_OK, "parts %02x: open in area", (unsigned)in);
        unsigned calls = s_heap_calls - before;
        /* B, T (not asked into the area), and the outside block when there is one; the context is in the area */
        CHECK(calls == (in == AAC_ENC_PLACE_W ? 2u : 3u), "parts %02x: %u heap calls at open", (unsigned)in, calls);
        encode_run(e, pcm, 7, b, lens);
        CHECK(aac_enc_reset(e) == ESP_OK, "parts %02x: reset", (unsigned)in);
        CHECK(encode_run(e, pcm, nfr, b, lens) == na && memcmp(a, b, (size_t)na) == 0,
              "parts %02x: area output differs", (unsigned)in);
        aac_enc_close(e);
        free(area);
    }
    printf("arrays: all 32 combinations of parts inside, from the heap and in an area: output equal\n");
    free(pcm); free(a); free(b); free(lens);
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s asc|reset|mem|s24|delay|tables|args|area|arrays\n", argv[0]);
        return 2;
    }
    const char *t = argv[1];
    if (strcmp(t, "asc") == 0) test_asc();
    else if (strcmp(t, "reset") == 0) test_reset();
    else if (strcmp(t, "mem") == 0) test_mem();
    else if (strcmp(t, "s24") == 0) test_s24();
    else if (strcmp(t, "delay") == 0) test_delay();
    else if (strcmp(t, "tables") == 0) test_tables();
    else if (strcmp(t, "args") == 0) test_args();
    else if (strcmp(t, "area") == 0) test_area();
    else if (strcmp(t, "arrays") == 0) test_arrays();
    else {
        fprintf(stderr, "unknown test %s\n", t);
        return 2;
    }
    return s_fail;
}
