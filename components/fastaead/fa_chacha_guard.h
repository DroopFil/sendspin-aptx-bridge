/*
 * The Xtensa ChaCha20 kernel where the external RAM cache workaround is on
 * (CONFIG_FASTAEAD_XTENSA_REV1; header only: fa_chacha.c on the device,
 * the host tests).
 *
 * The kernel (fa_chacha_xtensa.S) is hand-written: it never went through
 * the compiler's workaround, which chips with that workaround rely on to
 * order stores and loads on external RAM. It is safe there only when
 * every byte it reads or writes is in internal RAM: its stack frame (on
 * the caller's stack), the state it reads and whose counter it writes
 * back, its input and its output. The message buffers usually lie in
 * external RAM, so the kernel is not given them. It produces keystream
 * only, into a small buffer on the caller's stack (input and output both
 * that buffer, zeroed: zero XOR keystream), from a copy of the state on
 * the same stack, and C code XORs the keystream into the message; the
 * compiler builds that with its workaround. So the one precondition is
 * that the calling task's stack is in internal RAM, checked on the
 * buffer itself for every call (a task's stack is one block: the kernel's
 * frame lies in the same one). On a stack in external RAM the portable C
 * block function runs instead. Either way the output is the same.
 */
#ifndef FA_CHACHA_GUARD_H
#define FA_CHACHA_GUARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "fa_internal.h"
#include "fastaead.h"

/* Blocks of keystream per kernel call: the buffer's stack cost is 64 bytes per block. */
#define FA_KS_BLOCKS 2

typedef void (*fa_chacha_kernel_fn)(uint32_t st[16], uint8_t *out, const uint8_t *in, uint32_t nblocks);
typedef void (*fa_chacha_blocks_fn)(uint32_t st[16], uint8_t *out, const uint8_t *in, size_t nblocks);
/* True when the address lies in external RAM (an address, not a pointer:
 * the buffers are asked about before they are written). */
typedef bool (*fa_ext_fn)(uintptr_t addr);

/*
 * fa_chacha20_blocks() with the kernel under the guard: whole blocks, in
 * and out 4-byte aligned, out == in allowed. Returns true when the kernel
 * ran, false when `ref` did.
 */
static inline bool fa_chacha20_blocks_guarded(uint32_t st[16], uint8_t *out, const uint8_t *in, size_t nblocks,
                                              fa_chacha_kernel_fn kernel, fa_chacha_blocks_fn ref, fa_ext_fn ext)
{
    FA_ALIGNED4 uint8_t ks[64 * FA_KS_BLOCKS];
    uint32_t lst[16];

    if (ext((uintptr_t)ks) || ext((uintptr_t)(ks + sizeof(ks) - 1)) || ext((uintptr_t)lst) ||
        ext((uintptr_t)(lst + 15))) {
        ref(st, out, in, nblocks);
        return false;
    }
    memcpy(lst, st, sizeof(lst));
    while (nblocks > 0) {
        const size_t k = nblocks < FA_KS_BLOCKS ? nblocks : FA_KS_BLOCKS;
        memset(ks, 0, 64 * k);
        kernel(lst, ks, ks, (uint32_t)k);
        for (size_t i = 0; i < 16 * k; i++) {
            fa_store32_aligned(out + 4 * i, fa_load32_aligned(in + 4 * i) ^ fa_load32_aligned(ks + 4 * i));
        }
        in += 64 * k;
        out += 64 * k;
        nblocks -= k;
    }
    st[12] = lst[12];
    fa_wipe(ks, sizeof(ks));
    fa_wipe(lst, sizeof(lst));
    return true;
}

#endif /* FA_CHACHA_GUARD_H */
