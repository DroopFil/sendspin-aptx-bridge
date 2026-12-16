/*
 * ChaCha20 block function and XOR for the Xtensa LX6 (ESP32), windowed ABI.
 *
 * void fa_chacha20_blocks_xtensa(uint32_t st[16], uint8_t *out,
 *                                const uint8_t *in, uint32_t nblocks);
 *
 * Encrypts or decrypts nblocks whole 64-byte blocks: out = in ^ keystream,
 * with the block counter in st[12] (incremented per block, written back).
 * in and out must be 4-byte aligned; out may equal in, other overlaps are
 * not allowed. The arithmetic does not depend on key or data in its timing
 * (no data-dependent branches or table lookups).
 *
 * Layout: the 16 state words live in a0 and a2..a15 (a0 is saved in the
 * frame at entry and restored before RETW; the kernel calls nothing, so a0
 * is only a return address again at the end). One double round is the
 * sequence in fa_chacha_dr.inc, run 10 times by a zero-overhead LOOP.
 * The input state of the block (key, counter, nonce) is copied to the frame
 * once per call; the final addition reads it from there, then XORs the
 * input words and stores the output words. The frame slots that held state
 * words are wiped before returning. That does not cover copies the kernel
 * does not own: an interrupt that arrives while the state words are in
 * registers saves those registers in its own frame and in the window spill
 * areas, and the kernel cannot wipe them.
 *
 * Frame (a1 relative), FR_SIZE bytes:
 *   0..63    J: input state of the current block
 *   64, 68   S8, S10: stack slots of words 8 and 10 (see fa_chacha_dr.inc)
 *   72..84   S12..S15: words 12..15 during the final addition
 *   88       in pointer, 92 out pointer, 96 blocks left, 100 st, 104 saved a0
 *   108..111 padding
 *   FR_SIZE - FR_SPILL_RESERVED .. FR_SIZE - 1: not ours, see below
 *
 * The windowed ABI reserves the top of every frame for register-window
 * spills: the top 16 bytes are the base save area into which the window
 * overflow handler stores a0..a3 of the caller's caller, and the 32 bytes
 * below it are this function's extra save area for a4..a11, which a spill
 * that treats the frame as a call12 frame uses (this kernel keeps live values
 * in all of a0..a15). Any interrupt may spill the windows, so a local slot
 * in that area is overwritten at an arbitrary moment, and a store to it
 * corrupts registers a caller will reload on return. Neither shows up in a
 * simulation without interrupts. The assembler checks below keep every slot
 * out of the reserved area.
 */

#include "sdkconfig.h"

#if defined(CONFIG_SPIRAM_CACHE_WORKAROUND) && CONFIG_SPIRAM_CACHE_WORKAROUND && \
    !(defined(CONFIG_FASTAEAD_XTENSA_REV1) && CONFIG_FASTAEAD_XTENSA_REV1)
/* The compiler orders external RAM stores and loads for revision 1 silicon
   when this workaround is on; this hand-written code does not. With
   CONFIG_FASTAEAD_XTENSA_REV1 it is called only through fa_chacha_guard.h,
   with every byte it touches on an internal stack. */
#error "fa_chacha_xtensa.S does not implement the PSRAM cache workaround"
#endif

#define FR_J    0
#define FR_S8   64
#define FR_S10  68
#define FR_S12  72
#define FR_IN   88
#define FR_OUT  92
#define FR_NB   96
#define FR_ST   100
#define FR_A0   104
#define FR_LOCALS 112           /* slots above, rounded up to 16 */
#define FR_SPILL_RESERVED 48    /* base save area 16 + extra save area 32 */
#define FR_SIZE (FR_LOCALS + FR_SPILL_RESERVED)

/* Every slot (4 bytes) must end below the reserved area; the frame size must
   keep the stack pointer 16-byte aligned. */
    .irp slot, FR_J+60, FR_S8, FR_S10, FR_S12+12, FR_IN, FR_OUT, FR_NB, FR_ST, FR_A0
    .if (\slot) + 4 > FR_SIZE - FR_SPILL_RESERVED
    .error "fa_chacha_xtensa.S: a frame slot reaches the window spill area"
    .endif
    .endr
    .if (FR_SIZE) % 16
    .error "fa_chacha_xtensa.S: frame size not a multiple of 16"
    .endif

/* Register map of fa_chacha_dr.inc */
#define X0  a2
#define X1  a3
#define X2  a4
#define X3  a5
#define X4  a6
#define X5  a7
#define X6  a8
#define X7  a9
#define X9  a14
#define X11 a15
#define X12 a10
#define X13 a11
#define X14 a12
#define X15 a13
#define RP  a0
#define S8  FR_S8
#define S10 FR_S10

#define ADD(r, s, t) add r, s, t;
#define XOR(r, s, t) xor r, s, t;
#define SSAI(n)      ssai n;
#define SRC(r, s, t) src r, s, t;
#define LDS(r, slot) l32i r, a1, slot;
#define STS(r, slot) s32i r, a1, slot;

/* Final addition for a word held in register w: out = (w + J[i]) ^ in[i].
   a12 = in, a13 = out; a0 and a10 are free. */
#define FIN_R(w, i) \
    l32i a0, a1, FR_J + 4 * (i); \
    l32i a10, a12, 4 * (i); \
    add w, w, a0; \
    xor w, w, a10; \
    s32i w, a13, 4 * (i);

/* The same for a word waiting in a stack slot (a11 is free as well). */
#define FIN_S(slot, i) \
    l32i a11, a1, slot; \
    l32i a0, a1, FR_J + 4 * (i); \
    l32i a10, a12, 4 * (i); \
    add a11, a11, a0; \
    xor a11, a11, a10; \
    s32i a11, a13, 4 * (i);

    .section .text.fa_chacha20_blocks_xtensa, "ax"
    .literal_position
    .align 4
    .global fa_chacha20_blocks_xtensa
    .type fa_chacha20_blocks_xtensa, @function
fa_chacha20_blocks_xtensa:
    entry   a1, FR_SIZE
    beqz    a5, .Lnone
    s32i    a0, a1, FR_A0
    s32i    a2, a1, FR_ST
    s32i    a3, a1, FR_OUT
    s32i    a4, a1, FR_IN
    s32i    a5, a1, FR_NB

    /* J = st[0..15] */
    l32i    a6, a2, 0
    l32i    a7, a2, 4
    l32i    a8, a2, 8
    l32i    a9, a2, 12
    l32i    a10, a2, 16
    l32i    a11, a2, 20
    l32i    a12, a2, 24
    l32i    a13, a2, 28
    s32i    a6, a1, FR_J + 0
    s32i    a7, a1, FR_J + 4
    s32i    a8, a1, FR_J + 8
    s32i    a9, a1, FR_J + 12
    s32i    a10, a1, FR_J + 16
    s32i    a11, a1, FR_J + 20
    s32i    a12, a1, FR_J + 24
    s32i    a13, a1, FR_J + 28
    l32i    a6, a2, 32
    l32i    a7, a2, 36
    l32i    a8, a2, 40
    l32i    a9, a2, 44
    l32i    a10, a2, 48
    l32i    a11, a2, 52
    l32i    a12, a2, 56
    l32i    a13, a2, 60
    s32i    a6, a1, FR_J + 32
    s32i    a7, a1, FR_J + 36
    s32i    a8, a1, FR_J + 40
    s32i    a9, a1, FR_J + 44
    s32i    a10, a1, FR_J + 48
    s32i    a11, a1, FR_J + 52
    s32i    a12, a1, FR_J + 56
    s32i    a13, a1, FR_J + 60

.Lblock:
    /* words 8 and 10 start in their slots, the others in registers */
    l32i    a0, a1, FR_J + 32
    l32i    X0, a1, FR_J + 0
    s32i    a0, a1, FR_S8
    l32i    a0, a1, FR_J + 40
    l32i    X1, a1, FR_J + 4
    s32i    a0, a1, FR_S10
    l32i    X2, a1, FR_J + 8
    l32i    X3, a1, FR_J + 12
    l32i    X4, a1, FR_J + 16
    l32i    X5, a1, FR_J + 20
    l32i    X6, a1, FR_J + 24
    l32i    X7, a1, FR_J + 28
    l32i    X9, a1, FR_J + 36
    l32i    X11, a1, FR_J + 44
    l32i    X12, a1, FR_J + 48
    l32i    X13, a1, FR_J + 52
    l32i    X14, a1, FR_J + 56
    l32i    X15, a1, FR_J + 60
    movi    a0, 10
    loop    a0, .Ldr_end
#include "fa_chacha_dr.inc"
.Ldr_end:
    /* words 12..15 to slots, freeing a10..a13 */
    s32i    X12, a1, FR_S12 + 0
    s32i    X13, a1, FR_S12 + 4
    s32i    X14, a1, FR_S12 + 8
    s32i    X15, a1, FR_S12 + 12
    l32i    a12, a1, FR_IN
    l32i    a13, a1, FR_OUT
    FIN_R(X0, 0)
    FIN_R(X1, 1)
    FIN_R(X2, 2)
    FIN_R(X3, 3)
    FIN_R(X4, 4)
    FIN_R(X5, 5)
    FIN_R(X6, 6)
    FIN_R(X7, 7)
    FIN_S(FR_S8, 8)
    FIN_R(X9, 9)
    FIN_S(FR_S10, 10)
    FIN_R(X11, 11)
    FIN_S(FR_S12 + 0, 12)
    FIN_S(FR_S12 + 4, 13)
    FIN_S(FR_S12 + 8, 14)
    FIN_S(FR_S12 + 12, 15)

    /* next block: counter, pointers, count */
    l32i    a0, a1, FR_J + 48
    addi    a12, a12, 64
    addi    a13, a13, 64
    addi    a0, a0, 1
    s32i    a0, a1, FR_J + 48
    l32i    a0, a1, FR_NB
    s32i    a12, a1, FR_IN
    s32i    a13, a1, FR_OUT
    addi    a0, a0, -1
    s32i    a0, a1, FR_NB
    bnez    a0, .Lblock

    /* st[12] = counter after the last block */
    l32i    a2, a1, FR_ST
    l32i    a3, a1, FR_J + 48
    movi    a4, 0
    s32i    a3, a2, 48

    /* wipe J and the slots */
    s32i    a4, a1, 0
    s32i    a4, a1, 4
    s32i    a4, a1, 8
    s32i    a4, a1, 12
    s32i    a4, a1, 16
    s32i    a4, a1, 20
    s32i    a4, a1, 24
    s32i    a4, a1, 28
    s32i    a4, a1, 32
    s32i    a4, a1, 36
    s32i    a4, a1, 40
    s32i    a4, a1, 44
    s32i    a4, a1, 48
    s32i    a4, a1, 52
    s32i    a4, a1, 56
    s32i    a4, a1, 60
    s32i    a4, a1, 64
    s32i    a4, a1, 68
    s32i    a4, a1, 72
    s32i    a4, a1, 76
    s32i    a4, a1, 80
    s32i    a4, a1, 84
    l32i    a0, a1, FR_A0
.Lnone:
    retw

    .size fa_chacha20_blocks_xtensa, . - fa_chacha20_blocks_xtensa
