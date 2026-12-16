/*
 * The target side of ss_decmem.h. micro-flac's allocator is redirected by
 * the build (CMakeLists.txt): this header is included into micro-flac's
 * sources ahead of its own alloc.h. The other calls connect the library
 * hooks of ss_decmem_hooks.cpp with ss_decmem.c; all run on the decoder
 * task, except ss_decmem_status() and ss_decmem_decoder_task_new() (which
 * runs while no decoder task exists).
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void *ss_decmem_flac_malloc(size_t size);
void ss_decmem_flac_free(void *p);

/* The stream's rate from its codec header, before its buffers are allocated. */
void ss_decmem_stream_rate(uint32_t rate_hz);

/* The output buffer: where to ask for it first, and where it went (p NULL: failed). */
bool ss_decmem_out_want_internal(size_t size);

/* The streaming decoder's optional working memory (its residual store):
 * internal RAM only where the placement rule lets it in. */
bool ss_decmem_scratch_want_internal(size_t size);
void ss_decmem_out_placed(size_t size, bool wanted_internal, const void *p);

/* A reset of the decoder (it is idle, or a codec header follows): whether
 * to give the output buffer back (counts it as given back) and whether to
 * free the decoder's large buffers. */
bool ss_decmem_reset_release_out(void);
bool ss_decmem_reset_new_decoder(void);

/* A new decoder task is configured: the earlier task's output buffer went
 * with it (ss_threads.c calls this). */
void ss_decmem_decoder_task_new(void);
void ss_decmem_forget_out(void);

/* "decmem=<block>/<output>": int, psram or - for each. */
void ss_decmem_status(char *buf, size_t len);

#ifdef __cplusplus
}
#endif
