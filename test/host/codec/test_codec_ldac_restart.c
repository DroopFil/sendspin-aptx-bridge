/*
 * codec.ldac_restart: a stream restart as bt_source and the stream task run
 * it. For every (level at open, level at the end of the previous stream,
 * start level of the new stream):
 *
 *   open, packet_plan (the plan stored at open), encode some packets,
 *   change the level, encode more;
 *   set_level(start), renew(), copy of the stored plan, reset(),
 *   codec_plan_restart(), plan_refresh(), codec_plan_next(), encode.
 *
 * The first packets of the new stream have the frame count and length of
 * the start level, fit max_payload, and equal those of a newly opened
 * encoder at that level. A renew() takes nothing from the heap and gives
 * nothing back, at every level and after level changes, so a stream start
 * moves no encoder memory; close() still releases everything (allocator
 * wrapped with the linker's --wrap option: calloc, malloc and free are
 * counted).
 */

#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "codec.h"
#include "codec_priv.h"
#include "ldac_enc.h"

void *__real_calloc(size_t n, size_t size);
void *__real_malloc(size_t size);
void __real_free(void *p);

static long s_requests;    /* allocation requests since the counter was cleared */
static long s_fail_at;     /* fail this request (1-based); 0: never */
static long s_live;        /* blocks allocated and not freed */

static int fail_now(void)
{
    s_requests++;
    return s_fail_at != 0 && s_requests == s_fail_at;
}

void *__wrap_calloc(size_t n, size_t size)
{
    if (fail_now()) {
        return NULL;
    }
    void *p = __real_calloc(n, size);
    if (p != NULL) {
        s_live++;
    }
    return p;
}

void *__wrap_malloc(size_t size)
{
    if (fail_now()) {
        return NULL;
    }
    void *p = __real_malloc(size);
    if (p != NULL) {
        s_live++;
    }
    return p;
}

void __wrap_free(void *p)
{
    if (p != NULL) {
        s_live--;
    }
    __real_free(p);
}

static const unsigned OCTETS[CODEC_LDAC_LEVELS] = { 330, 220, 164, 132, 110 };
#define PACKETS 4

static int16_t s_pcm[6 * 128 * 2];
static uint8_t s_a[PACKETS][1024], s_b[PACKETS][1024], s_scratch[1024];
static int s_na[PACKETS], s_nb[PACKETS];

static void fill(unsigned seed)
{
    uint32_t x = seed * 2654435761u + 3;
    for (size_t i = 0; i < sizeof(s_pcm) / sizeof(s_pcm[0]); i++) {
        x = x * 1664525u + 1013904223u;
        s_pcm[i] = (int16_t)(x >> 17);
    }
}

static codec_enc_t *open_at(unsigned level, codec_plan_t *stored)
{
    static const codec_ldac_quality_t q_of[CODEC_LDAC_LEVELS] = {
        CODEC_LDAC_Q_HQ, CODEC_LDAC_Q_SQ, CODEC_LDAC_Q_SQ, CODEC_LDAC_Q_SQ, CODEC_LDAC_Q_MQ };
    esp_a2d_mcc_t cfg;
    const esp_a2d_mcc_t *local = codec_local_caps(&codec_ldac_ops, 48000);
    codec_enc_t *enc = NULL;
    codec_ldac_set_quality(q_of[level]);
    CHECK(codec_vendor_select_cfg(local, local, &cfg));
    if (codec_ldac_ops.open(&cfg, &enc) != ESP_OK) {
        CHECK(0);
        return NULL;
    }
    codec_ldac_ops.set_level(enc, level);   /* Q0 and Q1 have no quality setting of their own */
    CHECK_EQ(codec_ldac_ops.packet_plan(enc, 661, stored), ESP_OK);
    return enc;
}

/* `packets` packets of the stream task loop: plan_refresh, codec_plan_next, encode. */
static void run(codec_enc_t *enc, codec_plan_t *plan, unsigned first_seed, unsigned packets,
                uint8_t out[][1024], int *n)
{
    for (unsigned p = 0; p < packets; p++) {
        uint32_t inc, consumed;
        uint16_t nfr;
        codec_ldac_ops.plan_refresh(enc, plan, NULL, NULL);
        uint32_t frames = codec_plan_next(plan, &inc);
        fill(first_seed + p);
        int r = codec_ldac_ops.encode(enc, s_pcm, frames, out ? out[p] : s_scratch, plan->max_payload, &consumed, &nfr);
        CHECK(r > 0 && r <= plan->max_payload);
        if (n) {
            n[p] = r;
        }
    }
}

static void restart_matrix(void)
{
    unsigned combos = 0;
    for (unsigned at_open = 0; at_open < CODEC_LDAC_LEVELS; at_open++) {
        for (unsigned at_end = 0; at_end < CODEC_LDAC_LEVELS; at_end++) {
            for (unsigned start = 0; start < CODEC_LDAC_LEVELS; start++) {
                /* Reference: a newly opened encoder at the start level. */
                codec_plan_t ref_plan;
                codec_enc_t *ref = open_at(start, &ref_plan);
                /* Q0 and Q1 cannot be opened directly: a renewed encoder is
                   one newly set up at its level (ldac.reset_equals_open). */
                CHECK_EQ(codec_ldac_ops.renew(ref), ESP_OK);
                codec_plan_restart(&ref_plan);
                run(ref, &ref_plan, 100, PACKETS, s_a, s_na);
                codec_ldac_ops.close(ref);

                /* The previous stream. */
                codec_plan_t stored, plan;
                codec_enc_t *enc = open_at(at_open, &stored);
                plan = stored;
                codec_ldac_ops.reset(enc);
                codec_plan_restart(&plan);
                run(enc, &plan, 1, 3, NULL, NULL);
                codec_ldac_ops.set_level(enc, at_end);
                run(enc, &plan, 4, 3, NULL, NULL);

                /* bt_source task, then the stream task of the new stream. */
                codec_ldac_ops.set_level(enc, start);
                CHECK_EQ(codec_ldac_ops.renew(enc), ESP_OK);
                plan = stored;
                codec_ldac_ops.reset(enc);
                codec_plan_restart(&plan);
                unsigned level = 99;
                CHECK(codec_ldac_ops.plan_refresh(enc, &plan, &level, NULL));
                CHECK_EQ(level, start);
                CHECK_EQ(plan.pattern[0], (start + 2) * 128);
                run(enc, &plan, 100, PACKETS, s_b, s_nb);
                for (unsigned p = 0; p < PACKETS; p++) {
                    CHECK_EQ(s_nb[p], (int)(1 + (start + 2) * OCTETS[start]));
                    CHECK_EQ(s_b[p][0], start + 2);
                    if (s_na[p] != s_nb[p] || memcmp(s_a[p], s_b[p], (size_t)s_na[p]) != 0) {
                        fprintf(stderr, "open %u, end %u, start %u: packet %u differs from a new encoder\n", at_open,
                                at_end, start, p);
                        check_failures++;
                    }
                }
                codec_ldac_ops.close(enc);
                combos++;
            }
        }
    }
    printf("  %u restart sequences match a newly opened encoder\n", combos);
}

static void renew_takes_no_memory(void)
{
    unsigned renews = 0;
    for (unsigned level = 0; level < CODEC_LDAC_LEVELS; level++) {
        codec_plan_t stored;
        long live_before = s_live;
        codec_enc_t *enc = open_at(level, &stored);
        for (unsigned i = 0; i < 4; i++) {
            codec_plan_t plan = stored;
            run(enc, &plan, 1, 2, NULL, NULL);
            codec_ldac_ops.set_level(enc, (level + i) % CODEC_LDAC_LEVELS);
            long live = s_live;
            s_requests = 0;
            CHECK_EQ(codec_ldac_ops.renew(enc), ESP_OK);
            CHECK_EQ(s_requests, 0);   /* no allocation request */
            CHECK_EQ(s_live, live);    /* no block freed or taken */
            renews++;
        }
        codec_ldac_ops.close(enc);
        CHECK_EQ(s_live, live_before);
    }
    printf("  %u renews without heap traffic, nothing leaked\n", renews);
}

/* The block held between links: taken once, used by the next open, kept by its close, given back on release. */
static void reserve_between_links(void)
{
    codec_plan_t stored;
    const long base = s_live;

    CHECK(codec_ldac_reserve());
    const uint32_t held = codec_ldac_reserved_bytes();
    CHECK(held != 0 && s_live == base + 1);
    s_requests = 0;
    CHECK(codec_ldac_reserve());                  /* held: nothing taken again */
    CHECK_EQ(s_requests, 0);
    CHECK_EQ(s_live, base + 1);

    for (unsigned link = 0; link < 3; link++) {   /* links one after the other */
        codec_enc_t *enc = open_at(link % CODEC_LDAC_LEVELS, &stored);
        CHECK(codec_ldac_mem(enc) == CODEC_LDAC_MEM_RESERVED);
        CHECK(codec_ldac_last_mem(NULL) == CODEC_LDAC_MEM_RESERVED);
        CHECK_EQ(codec_ldac_reserved_bytes(), 0);
        CHECK(codec_ldac_reserve());              /* while in use: still counts as held */
        run(enc, &stored, 1, 2, NULL, NULL);
        codec_ldac_ops.close(enc);
        CHECK_EQ(codec_ldac_reserved_bytes(), held);
        CHECK_EQ(s_live, base + 1);
    }

    /* A second encoder while the first holds the block takes its own and frees it. */
    codec_enc_t *a = open_at(0, &stored);
    codec_enc_t *b = open_at(0, &stored);
    CHECK(codec_ldac_mem(a) == CODEC_LDAC_MEM_RESERVED && codec_ldac_mem(b) == CODEC_LDAC_MEM_BLOCK);
    codec_ldac_ops.close(b);
    codec_ldac_ops.close(a);
    CHECK_EQ(s_live, base + 1);

    /* Released while in use: freed at the close, not kept. */
    codec_enc_t *enc = open_at(0, &stored);
    codec_ldac_reserve_release();
    codec_ldac_ops.close(enc);
    CHECK_EQ(codec_ldac_reserved_bytes(), 0);
    CHECK_EQ(s_live, base);

    /* Released while idle: freed at once; the next open takes its own block. */
    CHECK(codec_ldac_reserve());
    codec_ldac_reserve_release();
    CHECK_EQ(s_live, base);
    enc = open_at(0, &stored);
    CHECK(codec_ldac_mem(enc) == CODEC_LDAC_MEM_BLOCK);
    codec_ldac_ops.close(enc);
    CHECK_EQ(s_live, base);

    /* No memory for the block: not held, and the open still works. */
    s_requests = 0;
    s_fail_at = 1;
    CHECK(!codec_ldac_reserve());
    s_fail_at = 0;
    CHECK_EQ(codec_ldac_reserved_bytes(), 0);
    CHECK_EQ(s_live, base);
    enc = open_at(0, &stored);
    CHECK(codec_ldac_mem(enc) == CODEC_LDAC_MEM_BLOCK);
    codec_ldac_ops.close(enc);
    codec_ldac_reserve_release();
    CHECK_EQ(s_live, base);
    printf("  block held between links: %u B\n", (unsigned)held);
}

int main(void)
{
    restart_matrix();
    renew_takes_no_memory();
    reserve_between_links();
    codec_ldac_set_quality(CODEC_LDAC_Q_SQ);
    return check_result("codec.ldac_restart");
}
