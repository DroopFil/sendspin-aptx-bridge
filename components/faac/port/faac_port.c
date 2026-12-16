/*
 * The allocator behind FAAC's allocation macros in this build (faac_port.h,
 * faac_port_pool.h). Compiled with the library's private headers, so the
 * block sizes below follow the library's own structures.
 */

#include <stdlib.h>
#include <string.h>

#include "frame.h"
#include "quantize.h"
#include "filtbank.h"
#include "fft.h"

#include "faac_port.h"
#include "faac_port_pool.h"

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#endif

#ifndef FAAC_WHOLE_FRAMES
#error "faac_port.c is compiled with the library's definitions"
#endif

/* The block-switch state per channel (psydata_t, private to blockswitch.c):
 * 24 sub-block energies, the attack mask and the running level. The host
 * test faac.reset fails if the library takes more or less than the sizes
 * below. */
#define PSYDATA_BYTES (24u * sizeof(float) + sizeof(unsigned) + sizeof(float))

static size_t align_up(size_t n)
{
    return (n + (FAAC_PORT_ALIGN - 1u)) & ~(size_t)(FAAC_PORT_ALIGN - 1u);
}

/* The working arrays in allocation order (patch 0010): FilterBankInit at
 * the handle's open, then the codeword buffers in the configuration. */
static const struct {
    unsigned group;
    size_t   bytes;
} s_arrays[FAAC_PORT_ARRAYS] = {
    { FAAC_PORT_ARR_SPEC_L, 2u * FRAME_LEN * sizeof(float) },
    { FAAC_PORT_ARR_SPEC_R, 2u * FRAME_LEN * sizeof(float) },
    { FAAC_PORT_ARR_XFORM, 2u * BLOCK_LEN_LONG * sizeof(float) },
    { FAAC_PORT_ARR_CODE, DATASIZE * sizeof(uint32_t) },
    { FAAC_PORT_ARR_CODE, DATASIZE * sizeof(uint32_t) },
};

unsigned faac_port_array_group(unsigned k)
{
    return k < FAAC_PORT_ARRAYS ? s_arrays[k].group : 0;
}

size_t faac_port_array_bytes(unsigned k)
{
    return k < FAAC_PORT_ARRAYS ? s_arrays[k].bytes : 0;
}

size_t faac_port_arrays_bytes(unsigned groups)
{
    size_t n = 0;
    for (unsigned k = 0; k < FAAC_PORT_ARRAYS; k++) {
        if (s_arrays[k].group & groups) {
            n += align_up(s_arrays[k].bytes);
        }
    }
    return n;
}

size_t faac_port_state_bytes(void)
{
    const size_t ch = 2;
    return align_up(sizeof(faacEncStruct) + ch * sizeof(CoderInfo))  /* handle, coder state */
         + ch * align_up(MAX_SCFAC_BANDS * (sizeof(uint8_t) + sizeof(int)))  /* peakSnap */
         + ch * align_up(MAX_SCFAC_BANDS * sizeof(float))                    /* targets kept across passes (0007) */
         + ch * align_up(PSYDATA_BYTES);                                /* block switching */
}

size_t faac_port_w_bytes(void)
{
    return faac_port_state_bytes() + faac_port_arrays_bytes(FAAC_PORT_ARR_ALL);
}

size_t faac_port_b_bytes(void)
{
    const size_t ch = 2;
    size_t n = ch * 4u * align_up(FRAME_LEN * sizeof(float));          /* audioFIFO */
#if !FAAC_WHOLE_FRAMES
    n += ch * align_up(2u * FRAME_LEN * sizeof(float));                /* input FIFO */
#endif
    return n;
}

size_t faac_port_t_bytes(void)
{
    return (size_t)(fft_table_len() + FilterBankTableLen() + QuantizeTableLen()) * sizeof(float);
}

/* --- heap ------------------------------------------------------------------ */

#ifndef ESP_PLATFORM
static bool s_host_fail_internal;

void faac_port_host_fail_internal(bool on)
{
    s_host_fail_internal = on;
}
#endif

void *faac_port_heap_alloc(size_t size, bool internal)
{
#ifdef ESP_PLATFORM
    uint32_t caps = internal ? (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) : (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return heap_caps_calloc(1, size, caps);
#else
    if (internal && s_host_fail_internal) {
        return NULL;
    }
    return calloc(1, size);
#endif
}

void faac_port_heap_free(void *block)
{
    free(block);
}

/* --- arenas and the tables ---------------------------------------------------- */

static faac_port_arena_t *s_arena[2];
static faac_port_arena_t *s_arena_in, *s_arena_out;
static unsigned s_in_groups;
static unsigned s_array_k;                       /* AllocArray calls since the arena began */
static size_t s_array_seen[FAAC_PORT_ARRAYS + 1];
static bool s_tables_internal = true;   /* for the next build of the tables */
static void *s_tables_mem;              /* caller memory for the next build, or NULL */
static size_t s_tables_mem_bytes;
static bool s_tables_owned;             /* s_tables came from the heap */
static void *s_tables;
static size_t s_tables_bytes;
static bool s_tables_held_internal;

void faac_port_arena_begin(faac_port_arena_t *w, faac_port_arena_t *b, faac_port_arena_t *in, faac_port_arena_t *out,
                           unsigned in_groups)
{
    s_arena[FAAC_PORT_W] = w;
    s_arena[FAAC_PORT_B] = b;
    s_arena_in = in;
    s_arena_out = out;
    s_in_groups = in_groups;
    s_array_k = 0;
    memset(s_array_seen, 0, sizeof(s_array_seen));
}

void faac_port_arena_end(void)
{
    s_arena[FAAC_PORT_W] = NULL;
    s_arena[FAAC_PORT_B] = NULL;
    s_arena_in = NULL;
    s_arena_out = NULL;
}

unsigned faac_port_arrays_seen(size_t sizes[FAAC_PORT_ARRAYS + 1])
{
    unsigned n = s_array_k < FAAC_PORT_ARRAYS + 1 ? s_array_k : FAAC_PORT_ARRAYS + 1;
    memcpy(sizes, s_array_seen, n * sizeof(size_t));
    return s_array_k;
}

static void *arena_take(faac_port_arena_t *a, size_t size)
{
    if (a == NULL) {
        return NULL;
    }
    size_t n = align_up(size);
    if (n > a->size - a->used) {
        a->overflow = true;
        return NULL;
    }
    void *p = a->base + a->used;
    a->used += n;
    return p;
}

void faac_port_tables_place(bool internal)
{
    s_tables_internal = internal;
}

void faac_port_tables_at(void *mem, size_t bytes)
{
    s_tables_mem = mem;
    s_tables_mem_bytes = bytes;
}

size_t faac_port_tables_held(bool *internal)
{
    if (internal != NULL) {
        *internal = s_tables_held_internal;
    }
    return s_tables != NULL ? s_tables_bytes : 0;
}

void *faac_port_alloc(int cls, size_t size)
{
    if (cls == FAAC_PORT_T) {
        /* One build of the shared tables at a time (patch 0002). */
        if (s_tables != NULL) {
            return NULL;
        }
        if (s_tables_mem != NULL) {
            if (size > s_tables_mem_bytes) {
                return NULL;
            }
            s_tables = s_tables_mem;
            s_tables_owned = false;
        } else {
            s_tables = faac_port_heap_alloc(size, s_tables_internal);
            s_tables_owned = true;
        }
        if (s_tables != NULL) {
            s_tables_bytes = size;
#ifdef ESP_PLATFORM
            s_tables_held_internal = esp_ptr_internal(s_tables);
#else
            s_tables_held_internal = s_tables_internal;
#endif
        }
        return s_tables;
    }
    if (cls == FAAC_PORT_A) {
        /* By the array's place in the open's order; an array the table does
         * not know (other sizes or more of them) fails the open. */
        unsigned k = s_array_k++;
        if (k < FAAC_PORT_ARRAYS + 1) {
            s_array_seen[k] = size;
        }
        if (k >= FAAC_PORT_ARRAYS || size != s_arrays[k].bytes || s_arena[FAAC_PORT_W] == NULL) {
            return NULL;
        }
        return arena_take((s_arrays[k].group & s_in_groups) ? s_arena_in : s_arena_out, size);
    }
    if (cls != FAAC_PORT_W && cls != FAAC_PORT_B) {
        return NULL;
    }
    return arena_take(s_arena[cls], size);
}

void faac_port_free(int cls, void *block)
{
    if (cls == FAAC_PORT_T && block != NULL && block == s_tables) {
        if (s_tables_owned) {
            faac_port_heap_free(s_tables);
        }
        s_tables = NULL;
        s_tables_bytes = 0;
    }
    /* W and B: the arenas are rewound or freed whole by the wrapper. */
}
