/* micro-flac's allocations, placed by the benchmark (bench_flac.cpp). */
#pragma once
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
void *bench_flac_malloc(size_t size);
void bench_flac_free(void *p);
#ifdef __cplusplus
}
#endif
