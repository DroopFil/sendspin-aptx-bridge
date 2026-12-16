/*
 * ChaCha20-Poly1305 cases of the benchmark: the libsodium code the Noise
 * transport runs today (reference ChaCha20 through the session API, 32-bit
 * Poly1305 over the AEAD transcript, and the decrypt as noise-c's fast path
 * does it: key block, MAC pass, compare, XOR pass) against fastaead (the
 * Xtensa kernel, the portable C block function, the radix-2^26 Poly1305 and
 * the one-pass in-place decrypt).
 *
 * Each case runs on messages of 1, 4 and 16 KB, with the data in internal
 * RAM (cache plays no part) and in PSRAM made cache-cold before every run
 * (a 64 KB PSRAM region is read in between, untimed). One run is timed with
 * the cycle counter and interrupts off; 16 runs per point, each on its own
 * slice of the buffer. Printed per point:
 *
 *   RESULT phase=<p> cipher=<case> size=<bytes> mem=int|psram
 *          code=flash|IRAM c_per_B=<mean> min_c_per_B=<min>
 *
 * Before the cases, fa_selftest() runs the RFC 8439 vectors and the
 * differential check against libsodium on the chip, through the assembly
 * kernel: "CIPHER SELFTEST failures=0" is the line to look for.
 */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "bench_cipher.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "fastaead.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sodium.h"
#include "sodium/sodium_esphome.h"

static const char *TAG = "bench_cipher";

#define RUNS      16
#define MAX_SIZE  16384
#define FLUSH_LEN (64 * 1024)

static crypto_stream_chacha20_ietf_session_state s_sst;
static uint32_t s_fst[16];
static const uint8_t s_key[32] = { 1, 2, 3, 4, 5, 6, 7, 8, 9 };
static uint8_t s_tag[RUNS][16];
static volatile uint32_t s_sink;
static uint8_t *s_flush;

typedef void (*case_fn)(uint8_t *buf, size_t len, int run);

/* ---- old: libsodium as the Noise fast path calls it ------------------------ */

static void old_chacha(uint8_t *b, size_t len, int run)
{
    (void)run;
    crypto_stream_chacha20_ietf_session_xor(&s_sst, b, b, len);
}

static void old_poly(uint8_t *b, size_t len, int run)
{
    uint8_t mac[16];
    (void)run;
    crypto_onetimeauth_poly1305_aead_mac(mac, NULL, 0, b, len, s_key);
    s_sink += mac[0];
}

/* noise-c's sodium fast path decrypt (backend/sodium/cipher-chachapoly.c) */
static void old_aead_dec(uint8_t *b, size_t len, int run)
{
    uint8_t block[64] __attribute__((aligned(4)));
    uint8_t mac[16];
    crypto_stream_chacha20_ietf_session_block0_xor(&s_sst, block, NULL, NULL, 0, (uint64_t)run);
    crypto_onetimeauth_poly1305_aead_mac(mac, NULL, 0, b, len, block);
    sodium_memzero(block, 32);
    if (sodium_memcmp(mac, s_tag[run], 16) == 0) {
        crypto_stream_chacha20_ietf_session_xor(&s_sst, b, b, len);
    } else {
        s_sink++;
    }
}

/* ---- new: fastaead ---------------------------------------------------------- */

static void new_chacha(uint8_t *b, size_t len, int run)
{
    (void)run;
    fa_chacha20_blocks(s_fst, b, b, len / 64);
}

static void new_chacha_c(uint8_t *b, size_t len, int run)
{
    (void)run;
    fa_chacha20_blocks_ref(s_fst, b, b, len / 64);
}

static void new_poly(uint8_t *b, size_t len, int run)
{
    fa_poly1305_state ps;
    uint8_t mac[16];
    (void)run;
    fa_poly1305_init(&ps, s_key);
    fa_poly1305_blocks(&ps, b, len / 16, FA_POLY1305_HIBIT_FULL);
    fa_poly1305_finish(&ps, mac);
    s_sink += mac[0];
}

static void new_aead_dec(uint8_t *b, size_t len, int run)
{
    uint32_t st[16];
    fa_chacha20_init_words(st, &s_fst[4], 0, 0, (uint32_t)run, 0);
    if (fa_aead_decrypt_st(st, b, b, len, NULL, 0, s_tag[run]) != 0) {
        s_sink++;
    }
}

/* untimed: the ciphertext and tag the decrypt cases expect for run r */
static void prepare_ct(uint8_t *b, size_t len, int run)
{
    uint32_t st[16];
    memset(b, 0x5a, len);
    fa_chacha20_init_words(st, &s_fst[4], 0, 0, (uint32_t)run, 0);
    fa_aead_encrypt_st(st, b, b, len, NULL, 0, s_tag[run]);
}

static void flush_cache(void)
{
    uint32_t acc = 0;
    for (size_t i = 0; i < FLUSH_LEN; i += 16) {
        acc += s_flush[i];
    }
    s_sink += acc;
}

static void run_point(const char *phase, const char *name, case_fn fn, int decrypt, uint8_t *buf,
                      size_t stride, size_t len, int psram, const char *code)
{
    uint64_t sum = 0;
    uint32_t best = UINT32_MAX;
    for (int r = 0; r < RUNS; r++) {
        uint8_t *p = buf + (size_t)r * stride;
        if (decrypt) {
            prepare_ct(p, len, r);
        }
        if (psram) {
            flush_cache();
        }
        portDISABLE_INTERRUPTS();
        uint32_t c0 = esp_cpu_get_cycle_count();
        fn(p, len, r);
        uint32_t c = esp_cpu_get_cycle_count() - c0;
        portENABLE_INTERRUPTS();
        sum += c;
        if (c < best) {
            best = c;
        }
    }
    printf("RESULT phase=%s cipher=%s size=%u mem=%s code=%s c_per_B=%.2f min_c_per_B=%.2f\n", phase,
           name, (unsigned)len, psram ? "psram" : "int", code, (double)sum / RUNS / len,
           (double)best / len);
}

void bench_cipher_run_phase(const char *phase)
{
    static const size_t sizes[] = { 1024, 4096, MAX_SIZE };
    static const struct {
        const char *name;
        case_fn fn;
        int decrypt;
        const void *code;
    } cases[] = {
        { "sodium_chacha20", old_chacha, 0, (const void *)crypto_stream_chacha20_ietf_session_xor },
        { "sodium_poly1305", old_poly, 0, (const void *)crypto_onetimeauth_poly1305_aead_mac },
        { "sodium_aead_decrypt", old_aead_dec, 1, (const void *)crypto_onetimeauth_poly1305_aead_mac },
        { "fa_chacha20", new_chacha, 0, (const void *)fa_chacha20_blocks },
        { "fa_chacha20_c", new_chacha_c, 0, (const void *)fa_chacha20_blocks_ref },
        { "fa_poly1305", new_poly, 0, (const void *)fa_poly1305_blocks },
        { "fa_aead_decrypt", new_aead_dec, 1, (const void *)fa_aead_decrypt_st },
    };

    int fails = fa_selftest(FA_SELFTEST_FULL);
    printf("CIPHER SELFTEST failures=%d\n", fails);

    /* internal: RUNS slices of the largest size would not fit; reuse one */
    uint8_t *in = heap_caps_malloc(MAX_SIZE, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    uint8_t *ex = heap_caps_malloc((size_t)RUNS * MAX_SIZE, MALLOC_CAP_SPIRAM);
    s_flush = heap_caps_malloc(FLUSH_LEN, MALLOC_CAP_SPIRAM);
    if (in == NULL || ex == NULL || s_flush == NULL) {
        ESP_LOGE(TAG, "no memory");
        heap_caps_free(in);
        heap_caps_free(ex);
        heap_caps_free(s_flush);
        return;
    }
    memset(s_flush, 1, FLUSH_LEN);
    crypto_stream_chacha20_ietf_session_init(&s_sst, s_key);
    fa_chacha20_init(s_fst, s_key, 1, (const uint8_t *)"\0\0\0\0\0\0\0\0\0\0\0\0");
    printf("cipher code: fa_chacha20_blocks %s, fa_poly1305_blocks %s, libsodium xor %s\n",
           esp_ptr_in_iram((const void *)fa_chacha20_blocks) ? "IRAM" : "flash",
           esp_ptr_in_iram((const void *)fa_poly1305_blocks) ? "IRAM" : "flash",
           esp_ptr_in_iram((const void *)crypto_stream_chacha20_ietf_session_xor) ? "IRAM" : "flash");

    for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
        const char *code = esp_ptr_in_iram(cases[c].code) ? "IRAM" : "flash";
        for (size_t s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
            memset(in, 0x5a, MAX_SIZE);
            run_point(phase, cases[c].name, cases[c].fn, cases[c].decrypt, in, 0, sizes[s], 0, code);
            run_point(phase, cases[c].name, cases[c].fn, cases[c].decrypt, ex, MAX_SIZE, sizes[s], 1, code);
        }
    }
    printf("cipher sink %" PRIu32 "\n", s_sink);
    heap_caps_free(in);
    heap_caps_free(ex);
    heap_caps_free(s_flush);
}
