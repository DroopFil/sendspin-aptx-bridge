/*
 * The library's encoder state in a caller-supplied block (ldac_state_pool.h).
 * Its own source, for the library's internal types; that header also
 * declares the library's file-local functions, which this file neither
 * defines nor uses (the compiler reports those at the end of the file, so
 * the warning is off for the whole file).
 */

#pragma GCC diagnostic ignored "-Wunused-function"

#include <stdint.h>
#include <string.h>

#include "ldac.h"

#include "ldac_state_pool.h"

/* The library's allocation step (memory_ldac.c, align_ldac(): 8 octets). */
#define STEP 8u
#define ALIGNED(n) ((((size_t)(n)) + STEP - 1) / STEP * STEP)

size_t ldac_state_pool_bytes(unsigned channels, unsigned blocks)
{
    /* Per channel an AC and its ACSUB, per block an AB (encode_ldac.c, alloc_encode_ldac()). */
    return channels * (ALIGNED(sizeof(AC)) + ALIGNED(sizeof(ACSUB))) + blocks * ALIGNED(sizeof(AB));
}

void ldac_state_pool_bind(HANDLE_LDAC h, void *pool, size_t bytes)
{
    memset(pool, 0, bytes);
    h->sfinfo.p_mempos = (char *)pool;
}

bool ldac_state_pool_fits(HANDLE_LDAC h, const void *pool, size_t bytes)
{
    const uintptr_t start = (uintptr_t)pool;
    const uintptr_t end = (uintptr_t)h->sfinfo.p_mempos;
    return end >= start && end - start <= bytes;
}

size_t ldac_state_pool_handle_bytes(void)
{
    return sizeof(HANDLE_LDAC_STRUCT);
}

void ldac_state_pool_handle_init(HANDLE_LDAC h)
{
    /* As ldaclib_get_handle() (ldaclib_api.c) after its malloc(). */
    if (h != NULL) {
        memset(h, 0, sizeof(*h));
        h->sfinfo.p_mempos = (char *)NULL;
        h->error_code = LDAC_ERR_NONE;
    }
}

void ldac_state_pool_unbind(HANDLE_LDAC h)
{
    h->sfinfo.p_ab = NULL;
    for (int i = 0; i < LDAC_MAXNCH; i++) {
        h->sfinfo.ap_ac[i] = NULL;
    }
    h->sfinfo.p_mempos = NULL;
}
