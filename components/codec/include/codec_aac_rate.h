/*
 * AAC bit rate rule and packet arithmetic (pure). Compiled with
 * CONFIG_CODEC_AAC only.
 *
 * One AAC access unit goes per media packet, behind the LATM header the
 * Bluetooth stack writes (useSameStreamMux 0, the StreamMuxConfig in band,
 * then payloadLengthInfo), the RTP header and the L2CAP header. The stack
 * does not fragment, so an access unit must fit the sink's MTU; and the
 * rule keeps every packet within one baseband packet, a 3-DH5 packet where
 * the link carries one, else a 2-DH5 packet. The encoder's per-frame
 * ceiling (FAAC's peak_bit_rate) is the largest access unit that fits both,
 * as a rate; the average is the wanted rate, lowered to the sink's bit rate
 * and to the ceiling with room above the mean.
 */

#ifndef CODEC_AAC_RATE_H
#define CODEC_AAC_RATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CODEC_AAC_FRAME_SAMPLES   1024u
#define CODEC_AAC_BR_DEFAULT      320000u   /* aac_br auto */
#define CODEC_AAC_BR_MIN          96000u    /* lowest rate the setting allows */
/* Largest access unit of the format: 6144 bits per channel, two channels. */
#define CODEC_AAC_AU_LIMIT        1536u
/* Octets in front of the LATM header in a baseband packet: L2CAP (4) and RTP (12). */
#define CODEC_AAC_PKT_OVERHEAD    16u
/* Baseband payloads of the two carriers (the largest of each packet type). */
#define CODEC_AAC_BB_2DH5         679u
#define CODEC_AAC_BB_3DH5         1021u
/* Least room above the mean the rate control is given: average <= ceiling / 1.05. */
#define CODEC_AAC_ROOM_PERMILLE   1050u

/*
 * Octets of the stack's LATM header in front of an access unit of au_len
 * octets, for AAC LC (two-octet AudioSpecificConfig): 9 octets of
 * useSameStreamMux and StreamMuxConfig, then payloadLengthInfo, one octet
 * per full 255 and one for the rest.
 */
size_t codec_aac_latm_hdr_len(size_t au_len);

/*
 * Largest access unit whose header and itself fit `room` octets
 * (L + codec_aac_latm_hdr_len(L) <= room); 0 if none fits. For the sink's
 * limit, room is the stack's audio MTU (the L2CAP MTU less the RTP header
 * and the stack's reserve); for a baseband packet, its payload less
 * CODEC_AAC_PKT_OVERHEAD.
 */
uint16_t codec_aac_au_max(uint32_t room);

/* What the rule knows of the link: the fields of LDAC's codec_ldac_link_t
 * (codec.h), which bt_source collects for both codecs. */
typedef struct {
    bool     known;            /* the peer's LMP features have been read */
    bool     peer_edr3;        /* 3 Mbit/s EDR ACL */
    bool     peer_edr_5slot;   /* 5-slot EDR ACL packets */
    uint16_t max_bb;           /* largest baseband payload the link's packet types allow; 0 unknown */
} codec_aac_link_t;

/* Carrier setting (`aac pkt`, diagnostics). */
typedef enum {
    CODEC_AAC_CARRIER_AUTO = 0,   /* the rule */
    CODEC_AAC_CARRIER_2DH5,       /* fixed to 2-DH5 */
    CODEC_AAC_CARRIER_3DH5,       /* fixed to 3-DH5 */
    CODEC_AAC_CARRIER_ANY,        /* the MTU alone; a unit may span two baseband packets */
} codec_aac_carrier_t;

typedef enum {
    CODEC_AAC_RATE_R_OK = 0,      /* nothing lowered the wanted rate */
    CODEC_AAC_RATE_R_SET,         /* a setting below CODEC_AAC_BR_DEFAULT */
    CODEC_AAC_RATE_R_SINK,        /* the sink's element lists a lower bit rate */
    CODEC_AAC_RATE_R_MTU,         /* the sink's MTU */
    CODEC_AAC_RATE_R_FEAT,        /* 2-DH5: the peer's features are not known */
    CODEC_AAC_RATE_R_NO_EDR3,     /* 2-DH5: no 3 Mbit/s EDR ACL */
    CODEC_AAC_RATE_R_NO_5SLOT,    /* 2-DH5: no 5-slot EDR packets */
    CODEC_AAC_RATE_R_TYPES,       /* the link's packet types exclude the packet */
    CODEC_AAC_RATE_R_CARRIER,     /* the carrier fixed by the setting */
} codec_aac_rate_reason_t;

const char *codec_aac_rate_reason_name(codec_aac_rate_reason_t r);

typedef struct {
    uint32_t avg_bps;             /* FAAC's bit_rate */
    uint32_t peak_bps;            /* FAAC's peak_bit_rate: au_max * 8 * rate / 1024, rounded down */
    uint16_t au_max;              /* largest access unit (the plan's max_payload) */
    codec_aac_carrier_t carrier;  /* 2DH5, 3DH5 or ANY */
    codec_aac_rate_reason_t why;
} codec_aac_rate_t;

/*
 * The rule. wanted_bps: the setting, 0 for auto (CODEC_AAC_BR_DEFAULT);
 * sink_bps: the bit rate of the configured element, 0 when not given;
 * audio_mtu: the stack's limit on header and access unit; link: the link
 * facts (NULL: unknown); carrier: CODEC_AAC_CARRIER_AUTO, or a fixed
 * carrier. Returns false when the ceiling leaves an average below
 * CODEC_AAC_BR_MIN (an MTU too small for AAC); a sink element that lists
 * less than that is not refused. *out is filled either way.
 *
 * Carrier: 3-DH5 when the peer's features are known, it has 3 Mbit/s EDR
 * and 5-slot EDR packets, and the link's packet types allow a 3-DH5
 * packet; else 2-DH5 (a link whose types exclude even that packet gets the
 * largest unit its packets carry). Ceiling: the smaller of the carrier's
 * and the MTU's largest unit. Average: the wanted rate, lowered to the
 * sink's rate, and to ceiling / 1.05 in whole kbit/s. Reason: the limit
 * that sets the average (setting, then sink, then the ceiling's cause, on
 * ties).
 */
bool codec_aac_rate_choose(uint32_t wanted_bps, uint32_t sink_bps, uint16_t audio_mtu, uint32_t rate_hz,
                           const codec_aac_link_t *link, codec_aac_carrier_t carrier, codec_aac_rate_t *out);

#endif
