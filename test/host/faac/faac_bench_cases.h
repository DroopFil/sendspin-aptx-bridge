/*
 * AAC benchmark cases, shared by the host test faac.bench_vectors (which
 * prints the CRC of each case's output) and the on-device benchmark
 * (test/bench/main/bench_aac.c, which computes the same CRC): the signal is
 * the integer test signal of test/host/ldac/ldac_testsig.h (tones, a chirp,
 * noise, bursts with full-scale impulses), so the device's crc= equals the
 * host's when the chip computes the same bitstream.
 *
 * X(name, rate, bits, average, peak, rc): peak is the ceiling of the
 * carrier (3-DH5: 992 octets, 2-DH5: 651) as a rate; rc 0 average-rate
 * mode, 1 constant-rate mode.
 */

#ifndef FAAC_BENCH_CASES_H
#define FAAC_BENCH_CASES_H

#define AAC_BENCH_CRC_FRAMES 400u   /* 8.5 s at 48 kHz, 9.3 s at 44.1 kHz */

#define AAC_BENCH_CASES(X)                                         \
    X(aac48_320_abr,  48000, 24, 320000, 372000, 0)                \
    X(aac48_320_cbr,  48000, 24, 320000, 372000, 1)                \
    X(aac44_320_abr,  44100, 24, 320000, 341775, 0)                \
    X(aac44_320_cbr,  44100, 24, 320000, 341775, 1)                \
    X(aac48_232_2dh5, 48000, 24, 232000, 244125, 0)                \
    X(aac44_213_2dh5, 44100, 24, 213000, 224289, 0)                \
    X(aac48_256,      48000, 24, 256000, 372000, 0)                \
    X(aac48_192,      48000, 24, 192000, 372000, 0)                \
    X(aac48_320_s16,  48000, 16, 320000, 372000, 0)

#endif
