/*
 * Internal heap watch (diagnostic, CONFIG_HEAP_WATCH).
 *
 * The heap's allocation and free hooks (CONFIG_HEAP_USE_HOOKS) keep a table
 * of the internal-RAM allocations alive, each charged to an owner: the
 * allocating task and the first return addresses above the allocator. Per
 * owner the live bytes and blocks are summed. At every allocation that takes
 * the free internal heap below the lowest value seen since the watch was
 * armed, the per-owner sums are copied into a snapshot, so the snapshot
 * shows what was alive at the low point, also when the transient that made
 * it is freed right after. "heapw base" copies the sums into a baseline
 * at a quiet moment (before a stream starts); "heapw show" prints the
 * owners whose live bytes at the low point differ most from the baseline,
 * and the allocations that set the last lows.
 *
 * The tables are in PSRAM; the hooks and their state in internal RAM. While
 * the cache is disabled (flash writes) the hooks skip (heap_low.c), which
 * may leave a block in the table that was freed meanwhile.
 *
 * Console: heapw base   take the baseline and restart the low from now
 *          heapw show   print the low point and the owners
 *          heapw off    stop watching (the tables stay)
 */

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_console.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "cfg_console.h"
#include "heap_low.h"
#include "heap_low_priv.h"

#define LIVE_BITS  13
#define LIVE_N     (1u << LIVE_BITS)   /* live internal allocations tracked */
#define OWN_N      512u                /* owners */
#define DEPTH      6                   /* return addresses per owner */
#define LOWS_N     16                  /* last lows recorded */
#define TASK_CH    8

#define ICAPS (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)

typedef struct {
    uintptr_t ptr;   /* 0: empty, 1: deleted */
    uint32_t size;
    uint16_t owner;
} live_t;

typedef struct {
    uint32_t hash;   /* 0: empty */
    uint32_t pc[DEPTH];
    char task[TASK_CH];
    int32_t bytes;
    int32_t n;
    uint32_t allocs;
} owner_t;

typedef struct {
    int64_t at_us;
    uint32_t free;
    uint32_t size;
    uint16_t owner;
} low_t;

typedef struct {
    int32_t bytes;
    int32_t n;
} sum_t;

static live_t *s_live;
static owner_t *s_own;
static sum_t *s_snap, *s_base;
static low_t *s_lows;
/* The printing's copies. */
static owner_t *s_c_own;
static sum_t *s_c_snap, *s_c_base;
static low_t *s_c_lows;
static bool *s_c_used;

static DRAM_ATTR portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static DRAM_ATTR volatile bool s_on;
static DRAM_ATTR volatile bool s_armed;
static DRAM_ATTR uint32_t s_low = UINT32_MAX;
static DRAM_ATTR int64_t s_low_at;
static DRAM_ATTR uint32_t s_nlows, s_live_full, s_own_full, s_untracked_free;
static DRAM_ATTR uint32_t s_count;
/* The heap's own low figure: the sum of each region's minimum (not one moment). */
static DRAM_ATTR uint32_t s_summin = UINT32_MAX;
static DRAM_ATTR uint32_t s_nmins;
static low_t *s_mins, *s_c_mins;
static DRAM_ATTR uint32_t s_mins_free[LOWS_N];

#define INVALID_PC 0x40000000u
#define TRY_PC(N)                                                      \
    do {                                                               \
        void *a = __builtin_return_address(N);                         \
        if (!esp_ptr_executable(a) || (uintptr_t)a == INVALID_PC) {    \
            return;                                                    \
        }                                                              \
        pc[(N)-2] = (uint32_t)(uintptr_t)a;                            \
    } while (0)

/* Return addresses above the hook: [0] is in the allocator. */
static IRAM_ATTR __attribute__((noinline)) void callers(uint32_t *pc)
{
    memset(pc, 0, sizeof(uint32_t) * DEPTH);
    /* 0: the hook, 1: the allocator's base function, from 2: its callers */
    TRY_PC(2);
    TRY_PC(3);
    TRY_PC(4);
    TRY_PC(5);
    TRY_PC(6);
    TRY_PC(7);
}

static IRAM_ATTR uint32_t live_slot(uintptr_t p)
{
    return ((uint32_t)p >> 2) * 2654435761u >> (32 - LIVE_BITS);
}

static IRAM_ATTR live_t *live_find(uintptr_t p)
{
    uint32_t i = live_slot(p);
    for (uint32_t k = 0; k < LIVE_N; k++, i = (i + 1) & (LIVE_N - 1)) {
        if (s_live[i].ptr == p) {
            return &s_live[i];
        }
        if (s_live[i].ptr == 0) {
            return NULL;
        }
    }
    return NULL;
}

static IRAM_ATTR live_t *live_insert(uintptr_t p)
{
    uint32_t i = live_slot(p);
    for (uint32_t k = 0; k < LIVE_N; k++, i = (i + 1) & (LIVE_N - 1)) {
        if (s_live[i].ptr <= 1) {
            return &s_live[i];
        }
    }
    return NULL;
}

static IRAM_ATTR int owner_of(const uint32_t *pc, const char *task)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < DEPTH; i++) {
        h = (h ^ pc[i]) * 16777619u;
    }
    for (int i = 0; i < TASK_CH && task[i]; i++) {
        h = (h ^ (uint8_t)task[i]) * 16777619u;
    }
    if (h == 0) {
        h = 1;
    }
    uint32_t i = h % OWN_N;
    for (uint32_t k = 0; k < OWN_N; k++, i = (i + 1) % OWN_N) {
        owner_t *o = &s_own[i];
        if (o->hash == h && memcmp(o->pc, pc, sizeof(o->pc)) == 0 && strncmp(o->task, task, TASK_CH) == 0) {
            return (int)i;
        }
        if (o->hash == 0) {
            o->hash = h;
            memcpy(o->pc, pc, sizeof(o->pc));
            strncpy(o->task, task, TASK_CH);
            return (int)i;
        }
    }
    return -1;
}

static IRAM_ATTR void forget(live_t *e)
{
    owner_t *o = &s_own[e->owner];
    o->bytes -= (int32_t)e->size;
    o->n--;
    e->ptr = 1;
}

/* Called by heap_low.c's allocation hook for an internal block, with the cache on; f: free internal bytes now. */
void IRAM_ATTR heap_watch_on_alloc(void *ptr, size_t size, uint32_t f)
{
    if (!s_on) {
        return;
    }
    uint32_t pc[DEPTH];
    callers(pc);
    const char *task = "-";
    if (!xPortInIsrContext() && xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
        task = pcTaskGetName(NULL);
    }
    portENTER_CRITICAL_SAFE(&s_mux);
    s_count++;
    live_t *e = live_find((uintptr_t)ptr);   /* realloc in place reports the same block again */
    if (e != NULL) {
        forget(e);
    }
    e = live_insert((uintptr_t)ptr);
    int own = owner_of(pc, task);
    if (e == NULL || own < 0) {
        if (e == NULL) {
            s_live_full++;
        } else {
            s_own_full++;
        }
        portEXIT_CRITICAL_SAFE(&s_mux);
        return;
    }
    e->ptr = (uintptr_t)ptr;
    e->size = (uint32_t)size;
    e->owner = (uint16_t)own;
    s_own[own].bytes += (int32_t)size;
    s_own[own].n++;
    s_own[own].allocs++;
    if (s_armed) {
        uint32_t sm = (uint32_t)heap_caps_get_minimum_free_size(ICAPS);
        if (sm < s_summin) {
            s_summin = sm;
            low_t *l = &s_mins[s_nmins % LOWS_N];
            l->at_us = esp_timer_get_time();
            l->free = sm;
            l->size = (uint32_t)size;
            l->owner = (uint16_t)own;
            s_mins_free[s_nmins % LOWS_N] = f;
            s_nmins++;
        }
        if (f < s_low) {
            s_low = f;
            s_low_at = esp_timer_get_time();
            for (uint32_t i = 0; i < OWN_N; i++) {
                s_snap[i].bytes = s_own[i].bytes;
                s_snap[i].n = s_own[i].n;
            }
            low_t *l = &s_lows[s_nlows % LOWS_N];
            l->at_us = s_low_at;
            l->free = f;
            l->size = (uint32_t)size;
            l->owner = (uint16_t)own;
            s_nlows++;
        }
    }
    portEXIT_CRITICAL_SAFE(&s_mux);
}

/* Called by heap_low.c's free hook for an internal block, with the cache on. */
void IRAM_ATTR heap_watch_on_free(void *ptr)
{
    if (!s_on) {
        return;
    }
    portENTER_CRITICAL_SAFE(&s_mux);
    live_t *e = live_find((uintptr_t)ptr);
    if (e != NULL) {
        forget(e);
    } else {
        s_untracked_free++;
    }
    portEXIT_CRITICAL_SAFE(&s_mux);
}

static void take_base(void)
{
    portENTER_CRITICAL(&s_mux);
    for (uint32_t i = 0; i < OWN_N; i++) {
        s_base[i].bytes = s_own[i].bytes;
        s_base[i].n = s_own[i].n;
        s_snap[i] = s_base[i];
    }
    s_low = (uint32_t)heap_caps_get_free_size(ICAPS);
    s_low_at = esp_timer_get_time();
    s_nlows = 0;
    s_summin = (uint32_t)heap_caps_get_minimum_free_size(ICAPS);
    s_nmins = 0;
    s_armed = true;
    portEXIT_CRITICAL(&s_mux);
}

static void print_owner(const char *tag, int i, int32_t d, int32_t dn, const owner_t *o, const sum_t *at)
{
    printf("HW %s %3d d=%+6" PRId32 " dn=%+3" PRId32 " low=%6" PRId32 "/%" PRId32 " now=%6" PRId32 " task=%-8.8s pc=",
           tag, i, d, dn, at->bytes, at->n, o->bytes, o->task);
    for (int k = 0; k < DEPTH && o->pc[k]; k++) {
        printf("%s0x%08" PRIx32, k ? ":" : "", o->pc[k]);
    }
    printf("\n");
}

static void show(void)
{
    /* Copies (PSRAM), so the printing does not hold the lock. */
    owner_t *own = s_c_own;
    sum_t *snap = s_c_snap, *base = s_c_base;
    low_t *lows = s_c_lows;
    bool *used = s_c_used;
    portENTER_CRITICAL(&s_mux);
    memcpy(own, s_own, OWN_N * sizeof(*own));
    memcpy(snap, s_snap, OWN_N * sizeof(*snap));
    memcpy(base, s_base, OWN_N * sizeof(*base));
    memcpy(lows, s_lows, LOWS_N * sizeof(*lows));
    low_t *mins = s_c_mins;
    uint32_t mins_free[LOWS_N];
    memcpy(mins, s_mins, LOWS_N * sizeof(*mins));
    memcpy(mins_free, s_mins_free, sizeof(mins_free));
    uint32_t nmins = s_nmins;
    uint32_t low = s_low, nlows = s_nlows;
    int64_t low_at = s_low_at;
    portEXIT_CRITICAL(&s_mux);

    printf("HW low=%" PRIu32 " at=%" PRId64 "ms now=%" PRId64 "ms free=%u min=%u lows=%" PRIu32 " allocs=%" PRIu32
           " skip_cache=%" PRIu32 " live_full=%" PRIu32 " own_full=%" PRIu32 " untracked_free=%" PRIu32 "\n",
           low, low_at / 1000, esp_timer_get_time() / 1000, (unsigned)heap_caps_get_free_size(ICAPS),
           (unsigned)heap_caps_get_minimum_free_size(ICAPS), nlows, s_count, heap_low_skipped(), s_live_full, s_own_full,
           s_untracked_free);
    /* Owners by growth from the baseline to the low point, the largest first (selection, 30 lines). */
    memset(used, 0, OWN_N * sizeof(*used));
    int32_t sum = 0;
    for (uint32_t i = 0; i < OWN_N; i++) {
        if (own[i].hash != 0) {
            sum += snap[i].bytes - base[i].bytes;
        }
    }
    printf("HW growth base->low over all owners: %+" PRId32 " B\n", sum);
    for (int line = 0; line < 30; line++) {
        int best = -1;
        int32_t bd = 0;
        for (uint32_t i = 0; i < OWN_N; i++) {
            if (own[i].hash == 0 || used[i]) {
                continue;
            }
            int32_t d = snap[i].bytes - base[i].bytes;
            if (d > bd) {
                bd = d;
                best = (int)i;
            }
        }
        if (best < 0) {
            break;
        }
        used[best] = true;
        print_owner("grow", best, bd, snap[best].n - base[best].n, &own[best], &snap[best]);
    }
    /* What shrank (freed between the baseline and the low point), largest first, 8 lines. */
    for (int line = 0; line < 8; line++) {
        int best = -1;
        int32_t bd = 0;
        for (uint32_t i = 0; i < OWN_N; i++) {
            if (own[i].hash == 0 || used[i]) {
                continue;
            }
            int32_t d = snap[i].bytes - base[i].bytes;
            if (d < bd) {
                bd = d;
                best = (int)i;
            }
        }
        if (best < 0) {
            break;
        }
        used[best] = true;
        print_owner("shrk", best, bd, snap[best].n - base[best].n, &own[best], &snap[best]);
    }
    uint32_t first = nlows > LOWS_N ? nlows - LOWS_N : 0;
    for (uint32_t k = first; k < nlows; k++) {
        const low_t *l = &lows[k % LOWS_N];
        printf("HW lowstep at=%" PRId64 "ms free=%" PRIu32 " size=%" PRIu32 " owner=%u\n", l->at_us / 1000, l->free,
               l->size, (unsigned)l->owner);
        if (l->owner < OWN_N) {
            print_owner("step", l->owner, 0, 0, &own[l->owner], &snap[l->owner]);
        }
    }
    first = nmins > LOWS_N ? nmins - LOWS_N : 0;
    for (uint32_t k = first; k < nmins; k++) {
        const low_t *l = &mins[k % LOWS_N];
        printf("HW minstep at=%" PRId64 "ms summin=%" PRIu32 " free=%" PRIu32 " size=%" PRIu32 " owner=%u\n",
               l->at_us / 1000, l->free, mins_free[k % LOWS_N], l->size, (unsigned)l->owner);
        if (l->owner < OWN_N) {
            print_owner("mstp", l->owner, 0, 0, &own[l->owner], &snap[l->owner]);
        }
    }
    heap_caps_print_heap_info(ICAPS);
    printf("HW end\n");
}

static int cmd_heapw(int argc, char **argv)
{
    if (argc != 2) {
        cfg_console_reply(false, "usage: heapw base|show|off");
        return 1;
    }
    if (strcmp(argv[1], "base") == 0) {
        take_base();
    } else if (strcmp(argv[1], "show") == 0) {
        show();
    } else if (strcmp(argv[1], "off") == 0) {
        s_armed = false;
        s_on = false;
    } else {
        cfg_console_reply(false, "usage: heapw base|show|off");
        return 1;
    }
    cfg_console_reply(true, "heapw %s low=%" PRIu32, argv[1], s_low);
    return 0;
}

void heap_watch_start(void)
{
    s_live = heap_caps_calloc(LIVE_N, sizeof(live_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_own = heap_caps_calloc(OWN_N, sizeof(owner_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_snap = heap_caps_calloc(OWN_N, sizeof(sum_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_base = heap_caps_calloc(OWN_N, sizeof(sum_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_lows = heap_caps_calloc(LOWS_N, sizeof(low_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_c_own = heap_caps_calloc(OWN_N, sizeof(owner_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_c_snap = heap_caps_calloc(OWN_N, sizeof(sum_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_c_base = heap_caps_calloc(OWN_N, sizeof(sum_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_c_lows = heap_caps_calloc(LOWS_N, sizeof(low_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_c_used = heap_caps_calloc(OWN_N, sizeof(bool), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_mins = heap_caps_calloc(LOWS_N, sizeof(low_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_c_mins = heap_caps_calloc(LOWS_N, sizeof(low_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_live == NULL || s_own == NULL || s_snap == NULL || s_base == NULL || s_lows == NULL || s_c_own == NULL ||
        s_c_snap == NULL || s_c_base == NULL || s_c_lows == NULL || s_c_used == NULL || s_mins == NULL || s_c_mins == NULL) {
        printf("heapw: no PSRAM for the tables\n");
        return;
    }
    s_on = true;
}

void heap_watch_register(void)
{
    static const esp_console_cmd_t c = {
        .command = "heapw",
        .help = "internal heap watch: base|show|off (diagnostic)",
        .func = cmd_heapw,
    };
    cfg_console_register(&c);
}
