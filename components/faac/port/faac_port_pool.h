/*
 * The allocator behind faac_port.h, as the wrapper sees it.
 *
 * During the library's open the wrapper names an arena for W and one for B
 * (faac_port_arena_begin / _end); the library's blocks are handed out of
 * them in order, 8-octet aligned, and never freed one by one. Outside an
 * open no W or B block is handed out. T is a heap block of its own, taken
 * when the first encoder builds the shared tables and freed with the last.
 * One encoder opens at a time (the caller serialises opens and resets).
 */

#ifndef FAAC_PORT_POOL_H
#define FAAC_PORT_POOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FAAC_PORT_ALIGN 8u

typedef struct {
    uint8_t *base;
    size_t   size;
    size_t   used;      /* octets handed out since the arena began */
    bool     overflow;  /* a request did not fit */
} faac_port_arena_t;

/*
 * The working arrays of one handle (patch 0010), in the order the library's
 * open allocates them, by group: the spectrum of each channel, the
 * transform's work buffer, the codeword buffers. A group set in
 * `in_groups` is handed out of the arena `in`, the others out of `out`;
 * the small working state (class W) comes from `w`, which may be either.
 */
#define FAAC_PORT_ARR_SPEC_L (1u << 0)   /* freqBuff of channel 0, 8 KB: written by the transform, read per pass */
#define FAAC_PORT_ARR_SPEC_R (1u << 1)   /* freqBuff of channel 1, 8 KB */
#define FAAC_PORT_ARR_XFORM  (1u << 2)   /* sharedWorkBuffLong, 8 KB: the transform's work buffer */
#define FAAC_PORT_ARR_CODE   (1u << 3)   /* codeword buffers, 2 x 6 KB: written by the bit writer */
#define FAAC_PORT_ARR_SPEC   (FAAC_PORT_ARR_SPEC_L | FAAC_PORT_ARR_SPEC_R)
#define FAAC_PORT_ARR_ALL    (FAAC_PORT_ARR_SPEC | FAAC_PORT_ARR_XFORM | FAAC_PORT_ARR_CODE)
#define FAAC_PORT_ARRAYS     5u

void faac_port_arena_begin(faac_port_arena_t *w, faac_port_arena_t *b, faac_port_arena_t *in, faac_port_arena_t *out,
                           unsigned in_groups);
void faac_port_arena_end(void);

/* Group and size of array k of a stereo handle, in allocation order. */
unsigned faac_port_array_group(unsigned k);
size_t faac_port_array_bytes(unsigned k);
/* The arrays of these groups, aligned, summed. */
size_t faac_port_arrays_bytes(unsigned groups);
/* What the last open asked of AllocArray, in order (sizes; count). For the
 * host test that pins the order and sizes above. */
unsigned faac_port_arrays_seen(size_t sizes[FAAC_PORT_ARRAYS + 1]);

/* What one stereo LC encoder of this build takes: all of W, the arrays
 * included; the small working state alone (handle, coder settings,
 * targets, block switching). */
size_t faac_port_w_bytes(void);
size_t faac_port_state_bytes(void);
size_t faac_port_b_bytes(void);
/* The shared tables' block. */
size_t faac_port_t_bytes(void);

/* Where the next build of the shared tables goes (target only). */
void faac_port_tables_place(bool internal);
/* The next build of the shared tables goes into this caller memory
 * (NULL: the heap again); the block is the caller's and is not freed. */
void faac_port_tables_at(void *mem, size_t bytes);
/* The tables' block while it is held: its size (0 when none) and place. */
size_t faac_port_tables_held(bool *internal);

/* Block of a class from the heap, internal or external RAM (target);
 * calloc on the host. Used by the wrapper for its own blocks too. */
void *faac_port_heap_alloc(size_t size, bool internal);
#ifndef ESP_PLATFORM
/* Host tests: requests for internal RAM fail while set (a target whose
 * internal heap has no block of the size). */
void faac_port_host_fail_internal(bool on);
#endif
void faac_port_heap_free(void *block);

#endif
