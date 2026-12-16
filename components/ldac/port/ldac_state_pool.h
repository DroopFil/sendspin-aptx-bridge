/*
 * The library's encoder state in one block the wrapper owns (ldac_enc.c).
 *
 * ldaclib_init_encode() allocates the channel and block state (AC, ACSUB,
 * AB) and ldaclib_free_encode() frees it; the wrapper's reset runs both at
 * every stream start. The library has a caller-supplied memory mode for
 * this: while the handle's p_mempos points at memory, its allocation
 * function hands out consecutive parts of it and the frees do nothing.
 * The wrapper takes one block of ldac_state_pool_bytes() at open and points
 * the library at it before each initialisation, so a reset gives the state
 * back and takes it again in the same place, with no heap traffic.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "ldaclib.h"

/*
 * Bytes the library's encoder state needs for `channels` channels in
 * `blocks` audio blocks (stereo: 2 channels in 1 block; dual channel: 2 in
 * 2; mono: 1 in 1). ldac_state_pool_fits() checks it after every
 * initialisation.
 */
size_t ldac_state_pool_bytes(unsigned channels, unsigned blocks);

/*
 * Before ldaclib_init_encode(): clear `pool` (the library expects zeroed
 * state, as from calloc) and point the library's allocations into it.
 */
void ldac_state_pool_bind(HANDLE_LDAC h, void *pool, size_t bytes);

/* After ldaclib_init_encode(): whether the state the library took lies within the pool. */
bool ldac_state_pool_fits(HANDLE_LDAC h, const void *pool, size_t bytes);

/*
 * Before ldaclib_free_handle(), which frees the handle only while no pool
 * is set: the library's state is the caller's again (no free).
 */
void ldac_state_pool_unbind(HANDLE_LDAC h);

/*
 * The library's handle in memory the caller allocated (zeroed, as from
 * calloc): ldac_state_pool_handle_init() leaves it as ldaclib_get_handle()
 * does; ldaclib_free_handle() frees it with free(). NULL is ignored.
 */
size_t ldac_state_pool_handle_bytes(void);
void ldac_state_pool_handle_init(HANDLE_LDAC h);
