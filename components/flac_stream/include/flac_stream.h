/*
 * Streaming (windowed) FLAC frame decoder.
 *
 * Decodes one FLAC frame at a time from a buffer that holds the whole frame,
 * a short window of samples at a time: for each window the residuals of
 * every channel are unpacked into a small per-channel scratch area that
 * keeps the predictor's history in front of the window, the prediction is
 * restored over the window, the stereo decorrelation and the wasted-bits
 * shift are applied and the window is packed straight into the caller's
 * output buffer. Working memory is (HISTORY + window) samples per channel,
 * independent of the block size; nothing is allocated here.
 *
 * The subframes of a frame are stored one after the other without their
 * lengths, so every subframe but the last is first skimmed (parsed and its
 * residual stepped over without storing) to find where the next one starts;
 * each channel then has its own bit cursor into the frame.
 *
 * Scope: 1 and 2 channels, 8 to 32 bits per sample, every subframe type,
 * both Rice coding methods with escape partitions, wasted bits, every stereo
 * assignment, fixed and variable block size. Output is the stream's native
 * packing as micro-flac's FLACDecoder::decode() writes it: interleaved,
 * little-endian, (bits + 7) / 8 bytes per sample, samples whose depth is not
 * a multiple of 8 shifted up to fill their bytes. A frame the decoder cannot
 * or will not decode returns a code other than FLAC_STREAM_OK and consumes
 * nothing, so the caller can hand the same input to another decoder.
 *
 * The prediction restore is micro-flac's own (flac_stream_lpc.cpp), so the
 * arithmetic, its 32- or 64-bit choice included, is the library's.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Previous samples kept in front of each window: the largest predictor order. */
#define FLAC_STREAM_HISTORY 32

/* Samples per channel decoded per window when the caller does not choose. */
#ifndef FLAC_STREAM_WINDOW_DEFAULT
#define FLAC_STREAM_WINDOW_DEFAULT 256
#endif

/* Result codes. The values of OK, NEED_MORE_DATA and OUTPUT_TOO_SMALL are
 * those of micro-flac's FLACDecoderResult. */
typedef enum {
    FLAC_STREAM_OK = 0,
    FLAC_STREAM_NEED_MORE_DATA = 3,   /* the frame does not end inside the input */
    FLAC_STREAM_ERR_FRAME = -1,       /* not a frame this stream can have (bad header, bad subframe) */
    FLAC_STREAM_ERR_CRC = -3,         /* CRC-8 or CRC-16 mismatch (checking enabled) */
    FLAC_STREAM_ERR_ARG = -16,        /* null pointer, decoder not open */
    FLAC_STREAM_ERR_OUTPUT_TOO_SMALL = -17,
    FLAC_STREAM_ERR_UNSUPPORTED = -100, /* a valid frame outside the decoder's scope */
} flac_stream_result_t;

/* The stream's format, from its STREAMINFO. */
typedef struct {
    uint32_t sample_rate;
    uint32_t channels;
    uint32_t bits_per_sample;
    uint32_t max_block_size;
} flac_stream_format_t;

/* Bit buffer: a machine word (32 bits on the ESP32, 64 on the host; a host
 * test build selects 32 with FLAC_STREAM_BB32). */
#if UINTPTR_MAX == 0xFFFFFFFFu || defined(FLAC_STREAM_BB32)
#define FLAC_STREAM_BB_IS32 1
typedef uint32_t flac_stream_bb_t;
#else
typedef uint64_t flac_stream_bb_t;
#endif

/* One channel's subframe as parsed, and its cursor (internal). */
typedef struct {
    flac_stream_bb_t bits;  /* bit buffer: the top `nbits` bits are unread, the rest 0 */
    const uint8_t *p;       /* next byte to load */
    const uint8_t *end;     /* end of the input */
    uint32_t nbits;
} flac_stream_br_t;

/* Where a subframe's residual stands (internal). */
typedef struct {
    flac_stream_br_t br;    /* cursor at the next partition header or residual */
    uint32_t part_left;     /* residuals left in the current partition */
    uint32_t parts_left;    /* partitions not yet started */
    uint32_t part_size;     /* block size >> partition order */
    uint8_t order;          /* predictor order: partition 0 is that much shorter */
    uint8_t param_bits;     /* 4 or 5 (coding method 0 or 1) */
    uint8_t param;          /* Rice parameter of the current partition */
    uint8_t escape_bits;    /* bits per residual of an escape partition */
    bool escape;
    bool first;             /* partition 0 not yet started */
} flac_stream_res_t;

/* Residuals of the first channel kept while it is skimmed (internal):
 * 16-bit values, a value that does not fit stored as INT16_MIN and its
 * real value in `esc`, in order. */
typedef struct {
    int16_t *val;
    int32_t *esc;
    uint32_t cap;           /* values `val` holds */
    uint32_t esc_cap;
    uint32_t n;             /* values stored */
    uint32_t n_esc;
} flac_stream_store_t;

/* One channel's subframe as parsed (internal). */
typedef struct {
    flac_stream_res_t res;
    uint32_t store_pos;     /* next value of the store, when `stored` */
    uint32_t esc_pos;
    bool stored;            /* the residuals come from the store, not the input */
    int32_t *buf;           /* HISTORY + window samples (32-bit channels) */
    int64_t *wbuf;          /* HISTORY + window samples (33-bit side channel) */
    uint32_t *pk;           /* HISTORY + window words for the prediction restore, or NULL */
    const int16_t *cf;      /* coefficients in use (fixed or LPC) */
    int32_t lpc_shift;
    uint8_t type;           /* constant, verbatim, fixed or LPC */
    uint8_t order;
    uint8_t wasted;
    uint8_t sbps;           /* sample depth of the subframe after wasted bits */
    bool wide;              /* 33-bit side channel (32-bit stereo) */
    int64_t warm[FLAC_STREAM_HISTORY]; /* warm-up samples; the constant in [0] */
    int16_t coefs[FLAC_STREAM_HISTORY]; /* LPC coefficients, oldest sample's first */
} flac_stream_ch_t;

/* The decoder: plain data, may be static. */
typedef struct {
    flac_stream_format_t fmt;
    uint32_t window;
    uint32_t out_bytes;     /* bytes per output sample */
    uint32_t out_shift;     /* left shift that fills them */
    bool crc_check;
    bool open;
    uint32_t opts;          /* FLAC_STREAM_OPT_*: what the decoder may use */
    flac_stream_store_t store;
    flac_stream_ch_t ch[2];
    /* the last frame's, for diagnostics */
    uint32_t last_block_size;
    uint8_t last_assignment;
    /* the frame being decoded window by window (flac_stream_frame_*) */
    const uint8_t *f_in;
    size_t f_len;
    uint32_t f_bs;
    uint32_t f_at;          /* frames decoded */
    uint8_t f_assign;
    bool f_open;
} flac_stream_t;

/*
 * Working memory beyond the window (flac_stream_config_t):
 *
 * - store_samples: while the first channel's subframe is skimmed for the
 *   second channel's start, its residuals are decoded into a store of this
 *   many 16-bit values and later read back from it instead of being
 *   decoded a second time. Values that do not fit 16 bits go to a list of
 *   32-bit values (a quarter of store_samples). When either is full, the
 *   rest of the subframe is skimmed and decoded from the input as without
 *   a store, so a store smaller than the block still saves its share.
 *   Takes store_samples * 3 bytes, rounded up.
 */
typedef struct {
    uint32_t window;        /* 0: FLAC_STREAM_WINDOW_DEFAULT */
    uint32_t store_samples; /* 0: no store */
} flac_stream_config_t;

/* Options (flac_stream_t.opts); open sets every one its memory allows. */
#define FLAC_STREAM_OPT_STORE 2u      /* the first channel's residual store */

/* Stage timing (FLAC_STREAM_PROFILE builds on Xtensa: CPU cycles). */
typedef struct {
    uint32_t frames;
    uint64_t total;         /* the whole decode call */
    uint64_t skim;          /* parsing and skimming before the first window */
    uint64_t residual;      /* residual decoding in the windows */
    uint64_t restore;       /* prediction restore */
    uint64_t move;          /* history move */
    uint64_t pack;          /* decorrelation and packing */
    uint64_t skim_codes;    /* residuals stepped over or stored by the skim */
    uint32_t stored_frames; /* frames that used the store */
    uint32_t store_full;    /* frames whose first channel did not fit the store */
} flac_stream_prof_t;
extern flac_stream_prof_t flac_stream_prof;

/* True when frames of a stream of this format are in scope. */
bool flac_stream_format_supported(const flac_stream_format_t *fmt);

/* Scratch bytes flac_stream_open() needs for this format and window
 * (0: format not supported or window 0). */
size_t flac_stream_scratch_bytes(const flac_stream_format_t *fmt, uint32_t window);

/*
 * Ready the decoder for a stream. `scratch` must hold
 * flac_stream_scratch_bytes() bytes, aligned for int64_t; it is used until
 * the next open or close and should be internal RAM. CRC-8 and CRC-16 are
 * checked only when `crc_check` is set. Returns false (decoder closed) when
 * the format is out of scope or the scratch is short.
 */
bool flac_stream_open(flac_stream_t *d, const flac_stream_format_t *fmt, uint32_t window, void *scratch,
                      size_t scratch_bytes, bool crc_check);

/* The same with a configuration (window, residual store). */
size_t flac_stream_scratch_bytes_cfg(const flac_stream_format_t *fmt, const flac_stream_config_t *cfg);
bool flac_stream_open_cfg(flac_stream_t *d, const flac_stream_format_t *fmt, const flac_stream_config_t *cfg,
                          void *scratch, size_t scratch_bytes, bool crc_check);

void flac_stream_close(flac_stream_t *d);

/*
 * Decode the frame at the start of `in` into `out`, which must hold the
 * stream's largest block (max_block_size * channels * bytes per sample, the
 * size FLACDecoder::decode() demands). On FLAC_STREAM_OK `*consumed` is the
 * frame's length in bytes and `*samples` the samples written (all
 * channels); on anything else both are 0 and the output is undefined.
 */
flac_stream_result_t flac_stream_decode(flac_stream_t *d, const uint8_t *in, size_t len, uint8_t *out,
                                        size_t out_size, size_t *consumed, size_t *samples);

/*
 * The same frame decode in steps, so that the caller can take each window
 * of output where it wants it (flac_stream_decode() is these three calls):
 *
 *   flac_stream_frame_begin()  parses the frame header and the subframes up
 *                              to the last channel's residual; *frames is
 *                              the block size. `in` must stay in place
 *                              until the frame is finished.
 *   flac_stream_frame_next()   the next window (at most `window` frames)
 *                              into `out`, packed as flac_stream_decode()
 *                              packs; *frames 0 after the last.
 *   flac_stream_frame_end()    after the last window: the frame's length
 *                              (CRC-16 checked when crc_check is set).
 *
 * A result other than OK ends the frame; so does a new begin or a
 * flac_stream_decode(). The output of the windows before a failure stands.
 */
flac_stream_result_t flac_stream_frame_begin(flac_stream_t *d, const uint8_t *in, size_t len, uint32_t *frames);
flac_stream_result_t flac_stream_frame_next(flac_stream_t *d, uint8_t *out, uint32_t *frames);
flac_stream_result_t flac_stream_frame_end(flac_stream_t *d, size_t *consumed);

#ifdef __cplusplus
}
#endif
