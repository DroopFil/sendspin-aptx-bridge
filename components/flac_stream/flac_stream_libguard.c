/*
 * Built only where the external RAM cache workaround is on: wraps
 * micro-flac's prediction restore assembly so that it runs only on memory
 * outside external RAM (see flac_stream_libguard.h). The CMakeLists links
 * with --wrap for both symbols.
 */

#include "flac_stream_libguard.h"

#include "esp_memory_utils.h"

void __real_restore_lpc_32bit_asm(int32_t *buf, size_t n, const int16_t *coefs, uint32_t order, int32_t shift);
void __real_restore_lpc_64bit_asm(int32_t *buf, size_t n, const int16_t *coefs, uint32_t order, int32_t shift);
void __wrap_restore_lpc_32bit_asm(int32_t *buf, size_t n, const int16_t *coefs, uint32_t order, int32_t shift);
void __wrap_restore_lpc_64bit_asm(int32_t *buf, size_t n, const int16_t *coefs, uint32_t order, int32_t shift);

static bool ext(const void *p)
{
    return esp_ptr_external_ram(p);
}

/* The C forms, built with the compiler's workaround; reached only for memory in external RAM. */
static void restore32_c(int32_t *buf, size_t n, const int16_t *coefs, uint32_t order, int32_t shift)
{
    fs_libguard_restore32_c(buf, n, coefs, order, shift);
}

static void restore64_c(int32_t *buf, size_t n, const int16_t *coefs, uint32_t order, int32_t shift)
{
    fs_libguard_restore64_c(buf, n, coefs, order, shift);
}

void __wrap_restore_lpc_32bit_asm(int32_t *buf, size_t n, const int16_t *coefs, uint32_t order, int32_t shift)
{
    (void)fs_libguard_restore(buf, n, coefs, order, shift, ext, __real_restore_lpc_32bit_asm, restore32_c);
}

void __wrap_restore_lpc_64bit_asm(int32_t *buf, size_t n, const int16_t *coefs, uint32_t order, int32_t shift)
{
    (void)fs_libguard_restore(buf, n, coefs, order, shift, ext, __real_restore_lpc_64bit_asm, restore64_c);
}
