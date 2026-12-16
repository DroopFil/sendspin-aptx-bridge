/*
 * audio_pipe: PCM ring between the Sendspin output callback (writer) and the
 * A2DP stream task (reader), with software gain on the read side.
 *
 * Format: interleaved stereo frames (L R) at one sampling rate, fixed when
 * the pipe is created, in one of two sample formats:
 *   16 bits  int16_t samples, 4 octets per frame;
 *   24 bits  int32_t samples holding 24-bit values (sign-extended,
 *            -2^23 .. 2^23 - 1), 8 octets per frame.
 * The writer may hand in 16-bit, packed 24-bit (3 octets per sample, little
 * endian) or 24-bit-in-32 samples; they are converted while they are copied
 * into the ring (16 -> 24: multiplied by 2^8, exact; 24 -> 16: rounded to
 * nearest, saturated at the top, no dither). The reader always gets the
 * pipe's format. The rate is only carried along: nothing is resampled.
 *
 * Threading: one writer task and one reader task. audio_pipe_flush(),
 * the gain/mute setters, the fill query and the statistics may be called
 * from any task at any time.
 *
 * - The writer blocks while the ring is full (back-pressure towards the
 *   Sendspin library), up to its timeout.
 * - The reader never blocks: it gets what is there and the rest of its
 *   buffer as silence. A short read while audio is flowing is an underrun;
 *   the stream task keeps its packet cadence regardless, so the link never
 *   stalls.
 * - No clock drift handling: the Sendspin library aligns the PCM it delivers
 *   to the server clock, so the ring only absorbs jitter.
 *
 * Accounting: every frame accepted by audio_pipe_write() leaves the ring
 * either through audio_pipe_read() (frames_out) or through
 * audio_pipe_flush() (its return value, also summed in frames_flushed).
 * Silence inserted by the reader is counted in underrun_frames only.
 *
 * Gain: Q15, 0 .. AUDIO_PIPE_GAIN_UNITY (no boost). Changes of gain or mute
 * ramp linearly over audio_pipe_ramp_frames() of the pipe's rate (about
 * 5.3 to 5.8 ms at every rate) so they do not click. At unity
 * and not ramping the samples pass bit-exact (an encoder fed through the
 * pipe at unity gives the same bitstream as fed directly). Below unity each
 * sample is multiplied and rounded to nearest at the pipe's own width (24-bit
 * samples with a 64-bit product), never above the input magnitude, so gain
 * cannot clip; nothing is dithered, the rounding error is below the least
 * significant bit of the format.
 */

#ifndef AUDIO_PIPE_H
#define AUDIO_PIPE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Rate and format of audio_pipe_create(); audio_pipe_create_fmt() takes others. */
#define AUDIO_PIPE_RATE          44100u
#define AUDIO_PIPE_CHANNELS      2u
/* Octets per frame of a 16-bit pipe; the largest frame (24-bit pipe) is twice that. */
#define AUDIO_PIPE_FRAME_BYTES   (AUDIO_PIPE_CHANNELS * sizeof(int16_t))
#define AUDIO_PIPE_FRAME_BYTES_MAX (AUDIO_PIPE_CHANNELS * sizeof(int32_t))
#define AUDIO_PIPE_GAIN_UNITY    32768u
/* Gain ramp at 44.1 and 48 kHz: about 5.8 ms at 44.1 kHz, 5.3 ms at 48 kHz. */
#define AUDIO_PIPE_RAMP_FRAMES   256u
/* Gain ramp above 48 kHz (88.2, 96 kHz): the same duration. */
#define AUDIO_PIPE_RAMP_FRAMES_HI 512u
#define AUDIO_PIPE_WAIT_FOREVER  UINT32_MAX

#define AUDIO_PIPE_FRAMES_FROM_MS_AT(ms, rate) ((uint32_t)(((uint64_t)(ms) * (rate) + 999u) / 1000u))
#define AUDIO_PIPE_FRAMES_FROM_MS(ms) AUDIO_PIPE_FRAMES_FROM_MS_AT(ms, AUDIO_PIPE_RATE)

static inline size_t audio_pipe_frame_bytes_for(unsigned bits)
{
    return bits == 24 ? AUDIO_PIPE_FRAME_BYTES_MAX : AUDIO_PIPE_FRAME_BYTES;
}

/* What the writer hands in. */
typedef enum {
    AUDIO_PIPE_SRC_S16 = 0,      /* int16_t samples */
    AUDIO_PIPE_SRC_S24_PACKED,   /* 3 octets per sample, little endian, signed */
    AUDIO_PIPE_SRC_S24_32,       /* int32_t samples holding 24-bit values */
} audio_pipe_src_t;

typedef struct audio_pipe audio_pipe_t;

typedef struct {
    uint64_t frames_in;        /* accepted by audio_pipe_write() */
    uint64_t frames_out;       /* real frames returned by audio_pipe_read() */
    uint64_t frames_flushed;   /* discarded by audio_pipe_flush() */
    uint64_t underrun_frames;  /* silence frames inserted while audio was flowing */
    uint32_t underruns;        /* gaps: runs of short reads while audio was flowing */
    uint32_t write_timeouts;   /* audio_pipe_write() calls that returned short */
    uint32_t fill;             /* frames in the ring now */
    uint32_t peak_fill;        /* highest fill since creation or the last reset_peak */
    uint32_t capacity;         /* frames */
} audio_pipe_stats_t;

/*
 * Create a pipe holding capacity_frames frames (AUDIO_PIPE_FRAMES_FROM_MS_AT()
 * for a duration) at `rate` with 16- or 24-bit samples. The ring prefers
 * PSRAM and falls back to internal RAM. NULL on failure.
 * audio_pipe_create(): 44.1 kHz, 16 bits.
 */
audio_pipe_t *audio_pipe_create_fmt(uint32_t capacity_frames, uint32_t rate, unsigned bits);
audio_pipe_t *audio_pipe_create(uint32_t capacity_frames);

uint32_t audio_pipe_rate(const audio_pipe_t *p);

/* Gain ramp length in frames at a rate: AUDIO_PIPE_RAMP_FRAMES up to 48 kHz, _HI above. */
static inline uint32_t audio_pipe_ramp_frames(uint32_t rate)
{
    return rate > 48000u ? AUDIO_PIPE_RAMP_FRAMES_HI : AUDIO_PIPE_RAMP_FRAMES;
}

/*
 * Retune an empty pipe to another rate and usable depth, within the ring it
 * was created with (capacity_frames at most the creation capacity): a rate
 * change of the stream needs no second ring. The sample width stays. false,
 * nothing changed, if the pipe is not empty or the depth is 0 or above the
 * allocation. The caller makes sure neither the writer nor the reader is
 * inside a call while it retunes (the reader reads the rate and the ramp
 * length unlocked). Statistics are kept; their capacity follows.
 */
bool audio_pipe_retune(audio_pipe_t *p, uint32_t rate, uint32_t capacity_frames);

/* Frames the ring was allocated for (the creation capacity). */
uint32_t audio_pipe_alloc_frames(const audio_pipe_t *p);
unsigned audio_pipe_bits(const audio_pipe_t *p);     /* 16 or 24 */
size_t audio_pipe_frame_bytes(const audio_pipe_t *p); /* 4 or 8 */
void audio_pipe_destroy(audio_pipe_t *p);

/*
 * Writer: copy `frames` frames into the ring, waiting up to timeout_ms
 * (0: do not wait, AUDIO_PIPE_WAIT_FOREVER) for room. Returns the frames
 * accepted; less than `frames` only on timeout.
 */
size_t audio_pipe_write_fmt(audio_pipe_t *p, const void *pcm, audio_pipe_src_t src, size_t frames,
                            uint32_t timeout_ms);
/* audio_pipe_write_fmt() with 16-bit samples. */
size_t audio_pipe_write(audio_pipe_t *p, const int16_t *pcm, size_t frames, uint32_t timeout_ms);

/*
 * Reader: fill pcm (frames * audio_pipe_frame_bytes() octets, aligned for
 * the sample type) with `frames` frames in the pipe's format, never
 * blocking. Returns the frames that came from the ring; the rest of pcm is
 * silence. Gain is applied to the whole buffer.
 */
size_t audio_pipe_read(audio_pipe_t *p, void *pcm, size_t frames);

/*
 * Discard everything in the ring and wake a blocked writer. Returns the
 * frames discarded, so the caller can account for them (e.g. report them
 * as played). Frames a concurrent writer is still copying in are kept.
 * Also ends the stream for underrun counting (see audio_pipe_end_of_stream()).
 */
size_t audio_pipe_flush(audio_pipe_t *p);

/*
 * The writer has no more audio for now (stream end, pause): the reader
 * draining the ring to empty is then not counted as an underrun. The next
 * write starts a new stream.
 */
void audio_pipe_end_of_stream(audio_pipe_t *p);

/* Frames currently in the ring. */
uint32_t audio_pipe_fill(audio_pipe_t *p);

/* Gain in Q15 (clamped to unity) and mute; both ramp. */
void audio_pipe_set_gain(audio_pipe_t *p, uint32_t gain_q15);
void audio_pipe_set_mute(audio_pipe_t *p, bool mute);

void audio_pipe_get_stats(audio_pipe_t *p, audio_pipe_stats_t *st, bool reset_peak);

/*
 * Low-water mark (CONFIG_AUDIO_PIPE_LOW_WATER): the lowest fill, in frames,
 * the ring had right after a read while audio was flowing, since the
 * previous call; reading resets it. A fill that falls is the margin of the
 * Wi-Fi delivery running out before the first underrun. Its own reset
 * leaves the peak and the counters of audio_pipe_get_stats() to their
 * reader. false when no read happened while audio was flowing since the
 * previous call, and always when the option is off.
 */
bool audio_pipe_take_low_water(audio_pipe_t *p, uint32_t *frames);

#ifdef __cplusplus
}
#endif

#endif /* AUDIO_PIPE_H */
