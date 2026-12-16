/*
 * Stage profile and library call counts of the AAC encoder (bench_aac_prof.h).
 *
 * Stages are the library's own functions called across files from
 * faacEncEncode(), and the codebook choice (huffbook) called from BlocQuant,
 * whose time it is part of; wrapped with -Wl,--wrap: forwarding six argument words
 * is exact for these (none takes more than six words, all arguments and
 * results fit the windowed ABI's argument registers).
 */
#include "bench_aac_prof.h"

#include <stdio.h>
#include <string.h>

#include "esp_cpu.h"

#define STAGES(X)              \
    X(PsyBufferUpdate)         \
    X(PsyCalculate)            \
    X(BlockSwitch)             \
    X(FilterBankElement)       \
    X(PsyGetAttack)            \
    X(TnsEncode)               \
    X(AACstereo)               \
    X(BlocGroup)               \
    X(BlocQuant)               \
    X(huffbook)                \
    X(WriteBitstream)

#define CALLS1(X) X(sqrtf) X(log10f) X(floorf) X(asinf) X(expf) X(logf) X(sinf)
#define CALLS2(X) X(__divsf3) X(powf) X(fminf)

enum {
#define E(n) I_##n,
    STAGES(E) CALLS1(E) CALLS2(E) I_lrintf,
#undef E
    N_ITEMS
};
static const char *const s_names[N_ITEMS] = {
#define S(n) #n,
    STAGES(S) CALLS1(S) CALLS2(S) "lrintf",
#undef S
};

typedef struct {
    uint32_t calls, cycles;
} item_t;

static volatile int s_on;
static item_t s_frame[N_ITEMS];       /* current frame */
static item_t s_worst[N_ITEMS];       /* the frame with the most cycles */
static uint64_t s_tot_cycles[N_ITEMS], s_tot_calls[N_ITEMS];
static uint32_t s_max_calls[N_ITEMS], s_max_cycles[N_ITEMS];
static uint32_t s_worst_total, s_worst_index, s_frames;
static uint64_t s_all_cycles;

void bench_aac_prof_reset(void)
{
    s_on = 0;
    memset(s_frame, 0, sizeof(s_frame));
    memset(s_worst, 0, sizeof(s_worst));
    memset(s_tot_cycles, 0, sizeof(s_tot_cycles));
    memset(s_tot_calls, 0, sizeof(s_tot_calls));
    memset(s_max_calls, 0, sizeof(s_max_calls));
    memset(s_max_cycles, 0, sizeof(s_max_cycles));
    s_worst_total = s_worst_index = s_frames = 0;
    s_all_cycles = 0;
}

void bench_aac_prof_begin(void)
{
    memset(s_frame, 0, sizeof(s_frame));
    s_on = 1;
}

void bench_aac_prof_end(uint32_t total_cycles)
{
    s_on = 0;
    for (int i = 0; i < N_ITEMS; i++) {
        s_tot_cycles[i] += s_frame[i].cycles;
        s_tot_calls[i] += s_frame[i].calls;
        if (s_frame[i].calls > s_max_calls[i]) {
            s_max_calls[i] = s_frame[i].calls;
        }
        if (s_frame[i].cycles > s_max_cycles[i]) {
            s_max_cycles[i] = s_frame[i].cycles;
        }
    }
    if (total_cycles > s_worst_total) {
        s_worst_total = total_cycles;
        s_worst_index = s_frames;
        memcpy(s_worst, s_frame, sizeof(s_worst));
    }
    s_all_cycles += total_cycles;
    s_frames++;
}

void bench_aac_prof_print(const char *phase, const char *name, unsigned variant, uint32_t frames)
{
    (void)frames;
    if (s_frames == 0) {
        return;
    }
    printf("PROFILE phase=%s codec=%s variant=%u frames=%u mean_cyc=%u worst_cyc=%u worst_frame=%u\n", phase, name,
           variant, (unsigned)s_frames, (unsigned)(s_all_cycles / s_frames), (unsigned)s_worst_total,
           (unsigned)s_worst_index);
    for (int i = 0; i < N_ITEMS; i++) {
        if (s_tot_calls[i] == 0) {
            continue;
        }
        /* calls and cycles per frame: mean, maximum over frames, and in the worst frame */
        printf("PROFILE codec=%s variant=%u item=%s calls_mean=%u.%02u calls_max=%u calls_worst=%u"
               " cyc_mean=%u cyc_max=%u cyc_worst=%u cyc_per_call=%u\n",
               name, variant, s_names[i], (unsigned)(s_tot_calls[i] / s_frames),
               (unsigned)(s_tot_calls[i] * 100 / s_frames % 100), (unsigned)s_max_calls[i],
               (unsigned)s_worst[i].calls, (unsigned)(s_tot_cycles[i] / s_frames), (unsigned)s_max_cycles[i],
               (unsigned)s_worst[i].cycles, (unsigned)(s_tot_cycles[i] / s_tot_calls[i]));
    }
}

#define ENTER(i)                                     \
    const int on_ = s_on;                            \
    const uint32_t t0_ = esp_cpu_get_cycle_count();
#define LEAVE(i)                                                  \
    if (on_) {                                                    \
        s_frame[i].calls++;                                       \
        s_frame[i].cycles += esp_cpu_get_cycle_count() - t0_;     \
    }

typedef uint64_t (*fwd6_t)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);

#define STAGE_WRAP(n)                                                                              \
    extern uint64_t __real_##n(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);        \
    uint64_t __wrap_##n(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e, uint32_t f);   \
    uint64_t __wrap_##n(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e, uint32_t f)    \
    {                                                                                              \
        ENTER(I_##n)                                                                               \
        uint64_t r = __real_##n(a, b, c, d, e, f);                                                 \
        LEAVE(I_##n)                                                                               \
        return r;                                                                                  \
    }
STAGES(STAGE_WRAP)

#define CALL1_WRAP(n)                   \
    extern float __real_##n(float);     \
    float __wrap_##n(float x);          \
    float __wrap_##n(float x)           \
    {                                   \
        ENTER(I_##n)                    \
        float r = __real_##n(x);        \
        LEAVE(I_##n)                    \
        return r;                       \
    }
CALLS1(CALL1_WRAP)

#define CALL2_WRAP(n)                            \
    extern float __real_##n(float, float);       \
    float __wrap_##n(float x, float y);          \
    float __wrap_##n(float x, float y)           \
    {                                            \
        ENTER(I_##n)                             \
        float r = __real_##n(x, y);              \
        LEAVE(I_##n)                             \
        return r;                                \
    }
CALLS2(CALL2_WRAP)

extern long __real_lrintf(float);
long __wrap_lrintf(float x);
long __wrap_lrintf(float x)
{
    ENTER(I_lrintf)
    long r = __real_lrintf(x);
    LEAVE(I_lrintf)
    return r;
}
