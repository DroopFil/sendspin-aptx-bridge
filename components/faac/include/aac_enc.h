/*
 * aac_enc: frame-level AAC LC encoder for an A2DP source, on FAAC.
 *
 * One call encodes one frame of AAC_ENC_FRAME_SAMPLES stereo PCM frames and
 * returns one raw access unit (no ADTS or LATM header; the Bluetooth stack
 * writes the LATM header in front of it). The wrapper primes the encoder's
 * lookahead with silence at open and at every reset, so every call after
 * that returns exactly one access unit.
 *
 * Memory comes in three classes (components/faac/README.md, "Memory"):
 *   T  the tables every encoder shares (windows, FFT and MDCT twiddles, gain
 *      and log tables), built when the first encoder opens and freed when
 *      the last one closes;
 *   W  the working state every stage reads and writes (handle with the
 *      coder state of both channels, spectra, transform scratch);
 *   B  the sample buffers, written once and read in order once per frame,
 *      and the encoder's output scratch.
 * W and B are one block each, taken at open; the library takes its parts of
 * them through a bump allocator during its open and never allocates while
 * encoding. A reset closes and reopens the library inside the same blocks:
 * nothing is taken from or returned to the heap, and the tables stay.
 *
 * Input is interleaved stereo, 24-bit values sign-extended in int32_t (the
 * stream pipe's 24-bit layout, handed to FAAC's 24-in-32 input unchanged)
 * or 16-bit; the width is fixed at open.
 */

#ifndef AAC_ENC_H
#define AAC_ENC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AAC_ENC_FRAME_SAMPLES 1024u   /* PCM frames per access unit */
/*
 * PCM frames between a frame entering the encoder and the same audio
 * leaving a decoder fed with the access units in order: a sample at offset
 * k of the input comes out at offset k + AAC_ENC_DELAY_FRAMES of the
 * decoded output. Three frames: the library's lookahead of two frames
 * (which the wrapper fills with silence at open, so that every call returns
 * a unit) and the transform's one frame of overlap. Measured by the host
 * test faac.delay.
 */
#define AAC_ENC_DELAY_FRAMES  (3u * AAC_ENC_FRAME_SAMPLES)
#define AAC_ENC_AU_MAX        (6144u * 2u / 8u)  /* largest access unit (ISO/IEC 14496-3, two channels) */

typedef struct aac_enc aac_enc_t;

typedef enum { AAC_ENC_RC_ABR = 0, AAC_ENC_RC_CBR } aac_enc_rc_t;

/* Tools; perceptual noise substitution is never used (it is not part of
 * MPEG-2 AAC LC, so without it one stream is valid as either object type). */
#define AAC_ENC_F_TNS      (1u << 0)  /* temporal noise shaping */
#define AAC_ENC_F_MS       (1u << 1)  /* mid/side stereo per band */
#define AAC_ENC_F_IS       (1u << 2)  /* intensity stereo per band */
#define AAC_ENC_F_NOSHORT  (1u << 3)  /* long windows only (no block switching) */
#define AAC_ENC_F_DEFAULT  (AAC_ENC_F_TNS | AAC_ENC_F_MS | AAC_ENC_F_IS)

/* Placement: a set bit puts the class in internal RAM, a clear bit in
 * external RAM (target only; the host ignores it). */
#define AAC_ENC_PLACE_T    (1u << 0)
#define AAC_ENC_PLACE_B    (1u << 2)
/*
 * Class W by part (patch 0010 gives the large working arrays their own
 * allocation class). The parts, by access:
 *   STATE   the small working state, about 6.5 KB: handle, coder
 *           settings, targets, block switching
 *   SPEC_L, SPEC_R   the spectrum of each channel, 8 KB each: written by
 *           the transform, read by every quantiser pass
 *   XFORM   the transform's work buffer, 8 KB, per frame and channel
 *   CODE    the codeword buffers, 2 x 6 KB, written in order by the bit
 *           writer, read once
 * AAC_ENC_PLACE_W puts all of W inside.
 */
#define AAC_ENC_PLACE_STATE  (1u << 1)
#define AAC_ENC_PLACE_SPEC_L (1u << 3)
#define AAC_ENC_PLACE_SPEC_R (1u << 4)
#define AAC_ENC_PLACE_XFORM  (1u << 5)
#define AAC_ENC_PLACE_CODE   (1u << 6)
#define AAC_ENC_PLACE_SPEC   (AAC_ENC_PLACE_SPEC_L | AAC_ENC_PLACE_SPEC_R)
#define AAC_ENC_PLACE_W      (AAC_ENC_PLACE_STATE | AAC_ENC_PLACE_SPEC | AAC_ENC_PLACE_XFORM | AAC_ENC_PLACE_CODE)

typedef struct {
    uint32_t     rate_hz;      /* 44100 or 48000 */
    unsigned     bits;         /* 24 (24-bit values in int32_t) or 16 */
    uint32_t     bitrate_bps;  /* average, whole stream */
    uint32_t     peak_bps;     /* hard ceiling for one frame, whole stream; 0: none */
    aac_enc_rc_t rc;
    uint32_t     flags;        /* AAC_ENC_F_* */
    uint32_t     place;        /* AAC_ENC_PLACE_*; tables: only when this open builds them */
    /*
     * Optional caller-owned work area (NULL: none): the encoder's handle
     * (aac_enc_handle_bytes()) and after it the inside part of W
     * (the parts `place` puts inside; all of W when `place` names none) are
     * taken from it instead of the heap, and class T after it when `place`
     * has AAC_ENC_PLACE_T and the area holds both (else T comes from the
     * heap as `place` says); nothing of it is freed at close.
     * For the codec work block, one size for every encoder, so that a
     * codec change frees and takes blocks of one size. At least
     * aac_enc_area_need(place without T) octets (with T for T in it too),
     * 8-octet aligned; with T in it, the tables must not be held by
     * another encoder.
     */
    void        *area;
    size_t       area_bytes;
} aac_enc_cfg_t;

typedef struct {
    size_t   t_bytes;          /* shared tables (0 if none are held) */
    size_t   w_bytes;          /* working state, all parts */
    size_t   b_bytes;          /* sample buffers and output scratch */
    size_t   w_used;           /* of w_bytes, what the library took at its open */
    size_t   b_used;
    bool     t_internal, w_internal, b_internal;   /* w_internal: all of W */
    size_t   x_bytes;          /* of w_bytes, the parts in external RAM */
    uint32_t w_place;          /* the parts of W inside (AAC_ENC_PLACE_STATE, _SPEC_L, ...) */
} aac_enc_mem_t;

/*
 * Opens an encoder; the configuration is checked as FAAC checks it (rates
 * other than 44.1 and 48 kHz, a peak below the average, an average above
 * what the format allows: ESP_ERR_INVALID_ARG). ESP_ERR_NO_MEM when a block
 * cannot be had.
 */
esp_err_t aac_enc_open(const aac_enc_cfg_t *cfg, aac_enc_t **out);

/*
 * One frame of AAC_ENC_FRAME_SAMPLES stereo PCM frames, interleaved, in the
 * width given at open. Writes one access unit to out and returns its octets;
 * negative on an error (out_cap below the unit, wrong width, a failed
 * reset). The unit is at most AAC_ENC_AU_MAX octets, and at most the peak
 * ceiling's octets when one is set.
 */
int aac_enc_encode_s24(aac_enc_t *e, const int32_t *pcm, uint8_t *out, size_t out_cap);
int aac_enc_encode_s16(aac_enc_t *e, const int16_t *pcm, uint8_t *out, size_t out_cap);

/*
 * The last frame's access unit stays in the encoder's scratch:
 * aac_enc_encode_s24_keep() and aac_enc_encode_s16_keep() encode without
 * copying and return the length,
 * aac_enc_take() copies the kept unit out (for a caller that sizes its send
 * buffer by the unit). Returns the octets copied, negative if none is kept
 * or out_cap is too small.
 */
int aac_enc_encode_s24_keep(aac_enc_t *e, const int32_t *pcm);
int aac_enc_encode_s16_keep(aac_enc_t *e, const int16_t *pcm);
int aac_enc_take(aac_enc_t *e, uint8_t *out, size_t out_cap);

/*
 * New stream with the same configuration: the output afterwards equals that
 * of a newly opened encoder. No heap traffic. Returns ESP_OK, or an error
 * after which the encoder refuses to encode until it is closed.
 */
esp_err_t aac_enc_reset(aac_enc_t *e);

/* As aac_enc_reset(), the new stream taking samples of `bits` (16 or 24) from now on. */
esp_err_t aac_enc_reset_bits(aac_enc_t *e, unsigned bits);

void aac_enc_close(aac_enc_t *e);

/* AudioSpecificConfig the library reports (MPEG-4, LC, rate, two channels). */
const uint8_t *aac_enc_asc(const aac_enc_t *e, unsigned *len);

/* See AAC_ENC_DELAY_FRAMES. */
uint32_t aac_enc_delay_frames(const aac_enc_t *e);

/* Coded bandwidth in Hz, as the library resolved it. */
uint32_t aac_enc_bandwidth(const aac_enc_t *e);

void aac_enc_mem(const aac_enc_t *e, aac_enc_mem_t *m);

/* Frames the per-frame ceiling made the library code again since the last
 * open or reset (the library's statistics, FAAC_STATS builds only, such as
 * the benchmark's); UINT32_MAX without them. */
uint32_t aac_enc_requant_frames(const aac_enc_t *e);

/* Octets the classes W and B take for one stereo encoder (the block sizes
 * aac_enc_open() allocates), and T for the shared tables. */
size_t aac_enc_w_bytes(void);
size_t aac_enc_b_bytes(void);
size_t aac_enc_t_bytes(void);
/* Octets of a work area for classes W and T (aac_enc_cfg_t.area). */
size_t aac_enc_area_bytes(void);
/* Octets of a work area for an open with this `place`: the handle, the
 * parts of W it puts inside (all of W when it names none), and T after
 * them with AAC_ENC_PLACE_T. */
size_t aac_enc_area_need(uint32_t place);
/* Octets of the handle at the start of a work area (8-octet multiple). */
size_t aac_enc_handle_bytes(void);

#ifdef __cplusplus
}
#endif

#endif
