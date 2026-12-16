/*
 * SBC settings beyond the stack's default choice: channel mode, allocation
 * method and an upper bitpool limit (settings sbc_mode, sbc_alloc, sbc_bp).
 *
 * Without settings the stack configures an SBC link as joint stereo,
 * loudness, with the highest bitpool both sides list. The other two-channel
 * modes are standard SBC too: stereo codes both channels from one shared
 * bitpool without the joint sum/difference coding, dual channel gives each
 * channel a bitpool of its own, so at the same bitpool it carries about
 * twice the bits. Every configuration chosen here stays inside what the
 * speaker listed; a mode or method it does not list falls back to the
 * default one.
 *
 * Pure logic, no ESP-IDF calls: the host tests build it as it is.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_a2dp_api.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CODEC_SBC_MODE_JOINT = 0,   /* the default */
    CODEC_SBC_MODE_STEREO,
    CODEC_SBC_MODE_DUAL,
} codec_sbc_mode_t;

typedef struct {
    uint8_t mode;     /* codec_sbc_mode_t */
    uint8_t snr;      /* 0: loudness (default), 1: SNR */
    uint8_t bp_max;   /* 0: no limit (default), else CODEC_SBC_MIN_BITPOOL..CODEC_SBC_MAX_BITPOOL */
} codec_sbc_tune_t;

/* True for the settings that leave the stack's choice as it is. */
bool codec_sbc_tune_is_default(const codec_sbc_tune_t *t);

/* "joint", "stereo", "dual"; NULL for others. */
const char *codec_sbc_mode_name(uint8_t mode);

/* Short name of a configured SBC channel mode bit ("joint", "stereo", "dual", "mono", "?"). */
const char *codec_sbc_cie_mode_name(uint8_t ch_mode);

/* Results of codec_sbc_tune_want(), as bits. */
#define CODEC_SBC_TUNE_CHANGED     0x01u  /* want differs from the current configuration */
#define CODEC_SBC_TUNE_MODE_FB     0x02u  /* the speaker lacks the mode: joint stereo kept */
#define CODEC_SBC_TUNE_ALLOC_FB    0x04u  /* the speaker lacks the method: loudness kept */
#define CODEC_SBC_TUNE_BP_RAISED   0x08u  /* the limit is below the speaker's minimum: its minimum used */

/*
 * The configuration to ask for on a link configured as cur (single-valued,
 * the stack's choice) with a speaker endpoint listing peer (bit masks):
 * cur with the channel mode, allocation method and maximum bitpool the
 * settings ask for, each only where peer lists it. The maximum bitpool is
 * min(peer max, our max 53, the limit), raised to the speaker's minimum if
 * the limit is below it. Sampling rate, blocks and subbands stay as in cur.
 * Returns a combination of CODEC_SBC_TUNE_* bits.
 */
unsigned codec_sbc_tune_want(const esp_a2d_cie_sbc_t *cur, const esp_a2d_cie_sbc_t *peer,
                             const codec_sbc_tune_t *t, esp_a2d_cie_sbc_t *want);

/*
 * Bit rate in bit/s of a single-valued SBC configuration at the given
 * bitpool (frame length of the A2DP formula, 8 bits per octet, frames per
 * second from the rate, blocks and subbands); 0 if cfg is not usable.
 */
uint32_t codec_sbc_bitrate(const esp_a2d_cie_sbc_t *cfg, uint8_t bitpool);

#ifdef __cplusplus
}
#endif
