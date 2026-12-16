#!/usr/bin/env python3
"""Writes flac_stream_lpc_xtensa.S: the split-form prediction restore on the
ESP32's MAC16 unit, one fully unrolled loop per order 1..16 (see
flac_stream_lpc.cpp for the arithmetic and its bounds). Run it after a change
and commit both files: python3 gen_lpc_xtensa.py > flac_stream_lpc_xtensa.S"""

MAXN = 16

def preload(n):
    out = ["    ldinc m0, a2"]
    if n >= 2:
        out.append("    ldinc m1, a2")
    return out

def taps(x, n):
    """The multiplies of one pass (its first two words already loaded):
    ACC = sum c[j] * half_x(p[j])."""
    out = [f"    mul.da.{x}l m0, a8"]
    if n >= 3:
        out.append("    ldinc m0, a2")
    for j in range(1, n):
        m = f"m{j % 2}"
        creg = f"a{8 + j // 2}"
        y = "h" if j % 2 else "l"
        if j + 2 <= n - 1:
            # the word two taps on goes into the register this tap reads (the multiply takes
            # its old value): loading into the register the next tap reads costs twice as much
            out.append(f"    mula.da.{x}{y}.ldinc {m}, a2, {m}, {creg}")
        else:
            out.append(f"    mula.da.{x}{y} {m}, {creg}")
    return out

def order_code_short(n):
    """Orders 1 and 2: each pass loads its own first words."""
    o = []
    o.append(".align 4")
    o.append(f".Lorder_{n}:")
    o.append("    l32i a8, a5, 0")
    o.append("    mov a5, a6                     // 2^(15 - shift)")
    o.append(f"    loop a4, .Lend_{n}")
    o += preload(n)
    o += taps("l", n)
    o.append(f"    addi a2, a2, {-4 * n}")
    o += preload(n)
    o.append("    rsr a6, ACCLO                  // B: bits 0..31")
    o.append("    rsr a7, ACCHI                  // B: bits 32..39, sign-extended")
    o += taps("h", n)
    o.append("    l32i a4, a3, 0                 // the residual")
    o.append("    src a6, a7, a6                 // bits shift..shift+31 of B")
    o.append("    rsr a7, ACCLO                  // A modulo 2^32")
    o.append("    add a4, a4, a6")
    o.append("    mull a7, a7, a5")
    o.append("    add a7, a4, a7                 // residual + prediction")
    o += finish(n, "a2", 4)
    if n > 1:
        o.append(f"    addi a2, a2, {-4 * (n - 1)}")
    o += tail(n)
    return o

def finish(n, ptr, off):
    o = []
    o.append("    s32i a7, a3, 0")
    o.append("    addi a3, a3, 4")
    o.append("    srai a6, a7, 30                // -2^30 <= s < 2^30, else the library goes on")
    o.append("    addi a6, a6, 1")
    o.append(f"    bgeui a6, 2, .Lout_{n}")
    o.append("    srli a6, a7, 15                // the sample's word: s + (s & ~0x7fff) =")
    o.append("    slli a6, a6, 15                // (s >> 15) << 16 | (s & 0x7fff)")
    o.append("    add a6, a7, a6")
    o.append(f"    s32i a6, {ptr}, {off}")
    return o

def tail(n):
    o = []
    o.append(f".Lend_{n}:")
    o.append("    j .Ldone")
    o.append(f".Lout_{n}:")
    o.append("    movi a6, 0")
    o.append("    wsr a6, LCOUNT                 // left the loop early: no iterations remain")
    o.append("    j .Ldone")
    return o

def pass_chained(x, n, base, ptr, nxt):
    """One pass whose first two words are already in m[base], m[base^1]; its
    last two multiplies load the next pass's first two words through `nxt`."""
    o = [f"    mul.da.{x}l m{base}, a8", f"    ldinc m{base}, {ptr}"]
    for j in range(1, n):
        m = f"m{base ^ (j % 2)}"
        creg = f"a{8 + j // 2}"
        y = "h" if j % 2 else "l"
        p = ptr if j + 2 <= n - 1 else nxt
        o.append(f"    mula.da.{x}{y}.ldinc {m}, {p}, {m}, {creg}")
    return o

def order_code(n):
    if n <= 2:
        return order_code_short(n)
    # a2: the low pass's words, a4: the high pass's; each pass's last two multiplies load the
    # other pass's first two words, so a sample costs no separate loads but one per pass
    o = []
    o.append(".align 4")
    o.append(f".Lorder_{n}:")
    for k in range((n + 1) // 2):
        o.append(f"    l32i a{8 + k}, a5, {4 * k}")
    o.append("    mov a5, a6                     // 2^(15 - shift)")
    o.append("    mov a6, a4                     // the count")
    o.append("    mov a4, a2                     // the high pass's pointer")
    o.append("    ldinc m0, a2")
    o.append("    ldinc m1, a2")
    o.append(f"    loop a6, .Lend_{n}")
    lo_base = 0
    hi_base = lo_base ^ (n % 2)
    o += pass_chained("l", n, lo_base, "a2", "a4")
    if n <= 14:
        o.append("    l32i a15, a3, 0                // the residual")
    o.append("    rsr a6, ACCLO                  // B: bits 0..31")
    o.append("    rsr a7, ACCHI                  // B: bits 32..39, sign-extended")
    o.append(f"    addi a2, a2, {-4 * (n - 1)}         // the next sample's first word")
    o += pass_chained("h", n, hi_base, "a4", "a2")
    o.append("    src a6, a7, a6                 // bits shift..shift+31 of B")
    o.append("    rsr a7, ACCLO                  // A modulo 2^32")
    if n <= 14:
        o.append("    add a15, a15, a6")
        o.append("    mull a7, a7, a5")
        o.append("    add a7, a15, a7                // residual + prediction")
    else:
        # every register holds coefficients: the residual is loaded late
        o.append("    mull a7, a7, a5")
        o.append("    add a7, a7, a6")
        o.append("    l32i a6, a3, 0")
        o.append("    add a7, a6, a7                 // residual + prediction")
    # a2 now points two words past the next sample's start: the new word goes n - 2 on
    o += finish(n, "a2", 4 * (n - 2))
    o.append(f"    addi a4, a4, {-4 * (n - 1)}")
    o += tail(n)
    return o

head = r'''/*
 * Split-form prediction restore on the ESP32's MAC16 unit; generated by
 * gen_lpc_xtensa.py, see flac_stream_lpc.cpp for the arithmetic and the
 * bounds that make it exact.
 *
 * int32_t *flac_stream_lpc_split_asm(uint32_t *pk, int32_t *out, uint32_t count,
 *                                    const uint32_t *pairs, uint32_t order, uint32_t shift)
 *
 *   pk     the samples' words (s >> 15 in the top half, s & 0x7fff below); the
 *          order's history words are in place, each restored sample's word is added
 *   out    the residuals after the history, restored in place
 *   count  samples to restore (>= 1)
 *   pairs  the coefficients two to a word, the older sample's in the low half
 *   order  1..16; shift 0..15
 *
 * Returns the position after the last sample restored: out + count, or
 * earlier when a restored sample lies outside [-2^30, 2^30) (that sample is
 * stored; the caller continues from the next one).
 *
 * Per sample two passes over the order's words: the low halves (B), then
 * the high halves (A), each multiply loading the word two taps on (LDINC
 * increments the pointer before it loads); the accumulator is read a few
 * instructions after its last multiply (read at once, it stalls). RSR of
 * ACCHI returns bits 32..39 sign-extended. The accumulator is part of the
 * task context the RTOS saves.
 */

#include <xtensa/config/core-isa.h>
#if XCHAL_HAVE_MAC16

    .section .text.flac_stream_lpc_split_asm, "ax"
    .global flac_stream_lpc_split_asm
    .type flac_stream_lpc_split_asm, @function
    .align 4
flac_stream_lpc_split_asm:
    entry a1, 32
    movi a8, .Ljump
    addi a9, a6, -1
    addx4 a8, a9, a8
    l32i a8, a8, 0                 // the handler of the order
    movi a9, 15
    sub a9, a9, a7
    ssl a9
    movi a9, 1
    sll a6, a9                     // a6 = 2^(15 - shift)
    ssr a7                         // SRC: right by the shift
    addi a2, a2, -4                // LDINC increments before it loads
    jx a8
'''
lines = [head]
lines.append("    .align 4")
lines.append(".Ljump:")
for n in range(1, MAXN + 1):
    lines.append(f"    .word .Lorder_{n}")
for n in range(1, MAXN + 1):
    lines += order_code(n)
lines.append('''.align 4
.Ldone:
    mov a2, a3
    retw.n

    .size flac_stream_lpc_split_asm, . - flac_stream_lpc_split_asm
#endif''')
print("\n".join(lines))
