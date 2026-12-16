/*
 * Internals of the codec component, shared by its sources and the host tests.
 */

#ifndef CODEC_PRIV_H
#define CODEC_PRIV_H

#include <stddef.h>
#include <stdint.h>

#include "codec.h"

#ifndef CONFIG_BT_A2DP_CODEC_VENDOR_ENABLED
#error "components/codec needs CONFIG_BT_A2DP_CODEC_VENDOR_ENABLED (and CONFIG_BT_A2DP_USE_EXTERNAL_CODEC)"
#endif

/*
 * Layout of the esp_a2dp_api.h types this component relies on. The host
 * tests compile against a shim copy of these types; the same assertions in
 * the firmware build catch a layout change in ESP-IDF that the shim would
 * not follow.
 */
_Static_assert(sizeof(esp_a2d_mct_t) == 1, "esp_a2d_mct_t");
_Static_assert(sizeof(esp_a2d_cie_sbc_t) == 4, "esp_a2d_cie_sbc_t");
_Static_assert(offsetof(esp_a2d_cie_sbc_t, min_bitpool) == 2, "esp_a2d_cie_sbc_t.min_bitpool");
_Static_assert(offsetof(esp_a2d_cie_sbc_t, max_bitpool) == 3, "esp_a2d_cie_sbc_t.max_bitpool");
_Static_assert(offsetof(esp_a2d_cie_vendor_t, vendor_id) == 0, "esp_a2d_cie_vendor_t.vendor_id");
_Static_assert(offsetof(esp_a2d_cie_vendor_t, codec_id) == 4, "esp_a2d_cie_vendor_t.codec_id");
_Static_assert(offsetof(esp_a2d_cie_vendor_t, value_len) == 6, "esp_a2d_cie_vendor_t.value_len");
_Static_assert(offsetof(esp_a2d_cie_vendor_t, value) == 7, "esp_a2d_cie_vendor_t.value");
_Static_assert(sizeof(esp_a2d_cie_vendor_t) == 7 + CONFIG_BT_A2DP_CODEC_VENDOR_VALUE_LEN_MAX,
               "esp_a2d_cie_vendor_t size");
_Static_assert(offsetof(esp_a2d_mcc_t, cie) == 1, "esp_a2d_mcc_t.cie");
_Static_assert(sizeof(esp_a2d_mcc_t) == 1 + sizeof(esp_a2d_cie_vendor_t), "esp_a2d_mcc_t size");
_Static_assert(ESP_A2D_MCT_SBC == 0 && ESP_A2D_MCT_NON_A2DP == 0xff, "codec type values");
_Static_assert(ESP_A2D_SBC_CIE_SF_44K == 0x2 && ESP_A2D_SBC_CIE_CH_MODE_JOINT_STEREO == 0x1 &&
               ESP_A2D_SBC_CIE_BLOCK_LEN_16 == 0x1 && ESP_A2D_SBC_CIE_NUM_SUBBANDS_8 == 0x1 &&
               ESP_A2D_SBC_CIE_ALLOC_MTHD_LOUDNESS == 0x1, "SBC CIE bit values");

/* --- aptX ------------------------------------------------------------------ */

/* Vendor and codec ID as octets of the codec information element (LSB first). */
#define CODEC_APTX_VENDOR_ID      { 0x4F, 0x00, 0x00, 0x00 }
#define CODEC_APTX_CODEC_ID       { 0x01, 0x00 }
#define CODEC_APTX_VALUE_LEN      1

/* Value octet: high nibble sampling frequency, low nibble channel mode. */
#define CODEC_APTX_SF_MASK        0xF0
#define CODEC_APTX_SF_16000       0x80
#define CODEC_APTX_SF_32000       0x40
#define CODEC_APTX_SF_44100       0x20
#define CODEC_APTX_SF_48000       0x10
#define CODEC_APTX_CH_MASK        0x0F
#define CODEC_APTX_CH_MONO        0x01
#define CODEC_APTX_CH_STEREO      0x02

/* Reference packet sizes (octets = frames for classic aptX). 44.1 kHz: */
#define CODEC_APTX_PKT_SHORT      660
#define CODEC_APTX_PKT_LONG       672
#define CODEC_APTX_PKT_PATTERN    8    /* seven short, then one long */
/* 48 kHz: one size, 14 ms. 4 (L2CAP) + 672 fits one 2-DH5 packet (679). */
#define CODEC_APTX_PKT_48K        672

bool codec_aptx_is_aptx(const esp_a2d_mcc_t *mcc);

/* --- aptX HD --------------------------------------------------------------- */

#if CODEC_APTX_HD_ENABLED
/*
 * Same value octet layout as classic aptX, followed by four reserved octets
 * that are zero in every capability and configuration.
 */
#define CODEC_APTX_HD_VENDOR_ID   { 0xD7, 0x00, 0x00, 0x00 }
#define CODEC_APTX_HD_CODEC_ID    { 0x24, 0x00 }
#define CODEC_APTX_HD_VALUE_LEN   5

_Static_assert(CONFIG_BT_A2DP_CODEC_VENDOR_VALUE_LEN_MAX >= CODEC_APTX_HD_VALUE_LEN,
               "aptX HD needs CONFIG_BT_A2DP_CODEC_VENDOR_VALUE_LEN_MAX >= 5");

/*
 * Packet size at either rate: 110 codewords, 660 octets, 440 PCM frames. With
 * the 4-octet L2CAP header and the 12-octet RTP header that is 676 octets,
 * the largest whole-codeword packet that fits one 2-DH5 baseband packet
 * (679 octets).
 */
#define CODEC_APTX_HD_PKT         660

/* Identity only (vendor ID, codec ID, a storable value length). */
bool codec_aptx_hd_is_aptx_hd(const esp_a2d_mcc_t *mcc);
#endif

/* --- LDAC ------------------------------------------------------------------ */

/*
 * Identifiers and value octets of the LDAC codec information element (the
 * vendor IDs and bit values are compiled in every build, so that the
 * endpoint selection can name LDAC; the back end exists only with
 * CODEC_LDAC_ENABLED). Value octet 0: sampling frequencies in bits 5..0
 * (0x20 44.1 kHz, 0x10 48 kHz, 0x08 88.2 kHz, 0x04 96 kHz, 0x02 176.4 kHz,
 * 0x01 192 kHz). Value octet 1: channel modes in bits 2..0 (0x04 mono,
 * 0x02 dual channel, 0x01 stereo). The other bits are reserved: zero when
 * sent, ignored when received.
 */
#define CODEC_LDAC_VENDOR_ID     { 0x2D, 0x01, 0x00, 0x00 }
#define CODEC_LDAC_CODEC_ID      { 0xAA, 0x00 }
#define CODEC_LDAC_VALUE_LEN     2
#define CODEC_LDAC_SF_MASK       0x3F
#define CODEC_LDAC_SF_44100      0x20
#define CODEC_LDAC_SF_48000      0x10
#define CODEC_LDAC_SF_88200      0x08
#define CODEC_LDAC_SF_96000      0x04
#define CODEC_LDAC_CH_MASK       0x07
#define CODEC_LDAC_CH_MONO       0x04
#define CODEC_LDAC_CH_DUAL       0x02
#define CODEC_LDAC_CH_STEREO     0x01

/*
 * Media payload header, one octet in front of the frames: bit 7
 * fragmented, bit 6 start, bit 5 last, bit 4 reserved, bits 3..0 number of
 * frames. Packets are never fragmented, so the octet is the frame count.
 */
#define CODEC_LDAC_HDR_LEN       1
#define CODEC_LDAC_HDR_NUM_MASK  0x0F
#define CODEC_LDAC_FRAMES_MAX    15     /* limit of the header field */
#define CODEC_LDAC_FPP_MIN       2      /* never one frame per packet (LDAC over A2DP) */
#define CODEC_LDAC_FPP_MAX       6      /* bounds a packet to 768 PCM frames, 1536 at 88.2 / 96 kHz */
/*
 * Frame octets per packet (codec.h: CODEC_LDAC_PKT_SMALL / _LARGE). 2-DH5:
 * 679 - 4 (L2CAP) - 12 (RTP) - 1 (payload header) = 662, whole frames of
 * every level fit in 660. 3-DH5: 1021 - 17 = 1004, whole frames in 990.
 * Headers around the frames on the baseband: L2CAP 4, RTP 12, payload
 * header 1.
 */
#define CODEC_LDAC_PKT_2DH5      CODEC_LDAC_PKT_SMALL
#define CODEC_LDAC_PKT_3DH5      CODEC_LDAC_PKT_LARGE
#define CODEC_LDAC_PKT_OVERHEAD  17u

/* Identity only (vendor ID, codec ID, a storable value length). */
bool codec_ldac_is_ldac(const esp_a2d_mcc_t *mcc);

#if CODEC_LDAC_ENABLED
_Static_assert(CONFIG_BT_A2DP_CODEC_VENDOR_VALUE_LEN_MAX >= CODEC_LDAC_VALUE_LEN,
               "LDAC needs CONFIG_BT_A2DP_CODEC_VENDOR_VALUE_LEN_MAX >= 2");
_Static_assert(CODEC_LDAC_FPP_MAX <= CODEC_LDAC_FRAMES_MAX, "frames per packet within the header field");
#endif

/* --- vendor codec descriptors ------------------------------------------------ */

/*
 * One per vendor codec back end; codec_vendor.c dispatches the stack's
 * vendor operations on them. select_cfg and cfg_in_caps are called only
 * when `is` holds for the local capability and for the peer capability
 * (configuration).
 */
typedef struct {
    bool (*is)(const esp_a2d_mcc_t *mcc);
    bool (*select_cfg)(const esp_a2d_mcc_t *local_caps, const esp_a2d_mcc_t *peer_caps, esp_a2d_mcc_t *cfg);
    bool (*cfg_in_caps)(const esp_a2d_mcc_t *local_caps, const esp_a2d_mcc_t *cfg);
    bool no_rtp_hdr;
} codec_vendor_desc_t;

extern const codec_vendor_desc_t codec_aptx_vendor_desc;
#if CODEC_APTX_HD_ENABLED
extern const codec_vendor_desc_t codec_aptx_hd_vendor_desc;
#endif
#if CODEC_LDAC_ENABLED
extern const codec_vendor_desc_t codec_ldac_vendor_desc;
#endif

/* Exactly one bit set. */
static inline bool codec_single_bit(uint8_t v)
{
    return v != 0 && (v & (v - 1)) == 0;
}

/* --- SBC ------------------------------------------------------------------- */

#define CODEC_SBC_MIN_BITPOOL      2
#define CODEC_SBC_MAX_BITPOOL      53
#define CODEC_SBC_MAX_FRAMES_PKT   15   /* 4-bit frame count in the payload header */

typedef struct {
    uint8_t  ch_mode;        /* one ESP_A2D_SBC_CIE_CH_MODE_* bit */
    uint8_t  channels;       /* 1 or 2 */
    uint8_t  blocks;         /* 4, 8, 12, 16 */
    uint8_t  subbands;       /* 4, 8 */
    uint8_t  loudness;       /* 1: loudness allocation, 0: SNR */
    uint8_t  bitpool;
    uint16_t frame_len;      /* octets per SBC frame */
    uint16_t frame_samples;  /* PCM frames per SBC frame (blocks * subbands) */
    uint32_t rate_hz;        /* 44100 or 48000 */
} codec_sbc_params_t;

/*
 * Parameters for a negotiated SBC configuration: every field single-valued,
 * 44.1 or 48 kHz, not mono. Bitpool: min(53, max_bitpool), and not below
 * min_bitpool. ESP_ERR_NOT_SUPPORTED otherwise.
 */
esp_err_t codec_sbc_params_from_cie(const esp_a2d_cie_sbc_t *cie, codec_sbc_params_t *p);

/* SBC frame length in octets (A2DP specification, section 12.9). */
uint16_t codec_sbc_frame_len(uint8_t ch_mode, uint8_t blocks, uint8_t subbands, uint8_t bitpool);

/*
 * SBC encoder library binding. Firmware: codec_sbc_esp.c (esp_audio_codec).
 * Host tests: a stub, because esp_audio_codec ships only target binaries.
 *
 * codec_sbc_lib_encode() encodes n_frames whole SBC frames from
 * n_frames * frame_samples PCM frames and returns the octets written, which
 * must be n_frames * frame_len, or -1.
 */
esp_err_t codec_sbc_lib_open(const codec_sbc_params_t *p, void **lib);
int codec_sbc_lib_encode(void *lib, const codec_sbc_params_t *p, const int16_t *pcm,
                         uint32_t n_frames, uint8_t *out, size_t out_cap);
void codec_sbc_lib_reset(void *lib);
void codec_sbc_lib_close(void *lib);

#endif /* CODEC_PRIV_H */
