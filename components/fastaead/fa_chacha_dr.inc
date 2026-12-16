/*
 * One ChaCha20 double round (column round, then diagonal round) as the
 * instruction sequence of the Xtensa kernel. Included twice:
 *
 *   fa_chacha_xtensa.S  the macros expand to Xtensa instructions;
 *   fa_chacha.c         the macros expand to C statements on variables named
 *                       after the registers, so the host tests run exactly
 *                       this sequence (order, register use, rotate amounts,
 *                       stack slots) against the RFC 8439 vectors.
 *
 * Register map (the includer defines the names):
 *   X0..X7    words 0..7          X12..X15  words 12..15
 *   X9        word 9              X11       word 11
 *   RP        word 8 or word 10 (one register for both; the other one waits
 *             in its stack slot, S8 or S10)
 *
 * The 16 words need 16 registers and the windowed ABI leaves 15 (a0 and
 * a2..a15 once a0 is saved), so words 8 and 10, the "c" words of quarter
 * rounds that never run at the same time, share RP. Each half below runs two
 * quarter rounds in lockstep, so one SSAI (shift amount) serves the two SRC
 * funnel shifts that rotate (SRC r, x, x with SAR = 32 - n rotates x left by
 * n). Per double round: 32 ADD, 32 XOR, 32 SRC, 16 SSAI, 6 loads/stores.
 *
 * On entry RP is free and words 8 and 10 are in S8 and S10; on exit the same.
 *
 * Macros: ADD(r, s, t) r = s + t; XOR(r, s, t) r = s ^ t; SSAI(n) SAR = n;
 * SRC(r, s, t) r = (s:t) >> SAR; LDS(r, slot) load from stack slot;
 * STS(r, slot) store to stack slot.
 */

/* Two quarter rounds (a,b,c,d) and (e,f,g,h) in lockstep. */
#define FA_QR2_PART1(a, b, c, d, e, f, g, h) \
    ADD(a, a, b) ADD(e, e, f) \
    XOR(d, d, a) XOR(h, h, e) \
    SSAI(16) SRC(d, d, d) SRC(h, h, h) \
    ADD(c, c, d) ADD(g, g, h) \
    XOR(b, b, c) XOR(f, f, g) \
    SSAI(20) SRC(b, b, b) SRC(f, f, f) \
    ADD(a, a, b) ADD(e, e, f) \
    XOR(d, d, a) XOR(h, h, e) \
    SSAI(24) SRC(d, d, d) SRC(h, h, h) \
    ADD(c, c, d) ADD(g, g, h) \
    XOR(b, b, c) XOR(f, f, g)

#define FA_QR2_PART2(b, f) \
    SSAI(25) SRC(b, b, b) SRC(f, f, f)

/* Column round, first half: (0,4,8,12) and (1,5,9,13). */
LDS(RP, S8)
FA_QR2_PART1(X0, X4, RP, X12, X1, X5, X9, X13)
/* word 8 is done for this round; bring in word 10 while the rotates run */
STS(RP, S8)
LDS(RP, S10)
FA_QR2_PART2(X4, X5)

/* Column round, second half: (2,6,10,14) and (3,7,11,15). */
FA_QR2_PART1(X2, X6, RP, X14, X3, X7, X11, X15)
FA_QR2_PART2(X6, X7)

/* Diagonal round, first half: (0,5,10,15) and (1,6,11,12). */
FA_QR2_PART1(X0, X5, RP, X15, X1, X6, X11, X12)
STS(RP, S10)
LDS(RP, S8)
FA_QR2_PART2(X5, X6)

/* Diagonal round, second half: (2,7,8,13) and (3,4,9,14). */
FA_QR2_PART1(X2, X7, RP, X13, X3, X4, X9, X14)
STS(RP, S8)
FA_QR2_PART2(X7, X4)

#undef FA_QR2_PART1
#undef FA_QR2_PART2
