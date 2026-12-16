/*
 * AAC bit rate rule and packet arithmetic; see include/codec_aac_rate.h.
 */

#include "codec_aac_rate.h"

/* useSameStreamMux and StreamMuxConfig with a two-octet AudioSpecificConfig. */
#define LATM_MUX_OCTETS 9u

size_t codec_aac_latm_hdr_len(size_t au_len)
{
    return LATM_MUX_OCTETS + au_len / 255u + 1u;
}

uint16_t codec_aac_au_max(uint32_t room)
{
    if (room <= LATM_MUX_OCTETS + 1u) {
        return 0;
    }
    /* L + 9 + L / 255 + 1 <= room; L / 255 is monotonic, so start from the
     * bound without it and step down while the header does not fit. */
    uint32_t l = room - LATM_MUX_OCTETS - 1u;
    while (l > 0 && l + codec_aac_latm_hdr_len(l) > room) {
        l--;
    }
    return l > UINT16_MAX ? UINT16_MAX : (uint16_t)l;
}

const char *codec_aac_rate_reason_name(codec_aac_rate_reason_t r)
{
    switch (r) {
    case CODEC_AAC_RATE_R_OK: return "ok";
    case CODEC_AAC_RATE_R_SET: return "set";
    case CODEC_AAC_RATE_R_SINK: return "sink";
    case CODEC_AAC_RATE_R_MTU: return "mtu";
    case CODEC_AAC_RATE_R_FEAT: return "feat?";
    case CODEC_AAC_RATE_R_NO_EDR3: return "no3M";
    case CODEC_AAC_RATE_R_NO_5SLOT: return "no5slotEDR";
    case CODEC_AAC_RATE_R_TYPES: return "types";
    case CODEC_AAC_RATE_R_CARRIER: return "pkt";
    }
    return "?";
}

bool codec_aac_rate_choose(uint32_t wanted_bps, uint32_t sink_bps, uint16_t audio_mtu, uint32_t rate_hz,
                           const codec_aac_link_t *link, codec_aac_carrier_t carrier, codec_aac_rate_t *out)
{
    /* 1. Carrier, and the largest unit it holds. */
    codec_aac_rate_reason_t carrier_why = CODEC_AAC_RATE_R_OK;
    uint32_t bb = CODEC_AAC_BB_2DH5;
    if (carrier == CODEC_AAC_CARRIER_AUTO) {
        if (link == NULL || !link->known) {
            carrier_why = CODEC_AAC_RATE_R_FEAT;
        } else if (!link->peer_edr3) {
            carrier_why = CODEC_AAC_RATE_R_NO_EDR3;
        } else if (!link->peer_edr_5slot) {
            carrier_why = CODEC_AAC_RATE_R_NO_5SLOT;
        } else if (link->max_bb != 0 && link->max_bb < CODEC_AAC_BB_3DH5) {
            carrier_why = CODEC_AAC_RATE_R_TYPES;
        } else {
            bb = CODEC_AAC_BB_3DH5;
        }
        out->carrier = bb == CODEC_AAC_BB_3DH5 ? CODEC_AAC_CARRIER_3DH5 : CODEC_AAC_CARRIER_2DH5;
        if (bb == CODEC_AAC_BB_2DH5 && link != NULL && link->known && link->max_bb != 0 &&
            link->max_bb < CODEC_AAC_BB_2DH5) {
            bb = link->max_bb;
            carrier_why = CODEC_AAC_RATE_R_TYPES;
        }
    } else {
        carrier_why = CODEC_AAC_RATE_R_CARRIER;
        bb = carrier == CODEC_AAC_CARRIER_3DH5 ? CODEC_AAC_BB_3DH5 : CODEC_AAC_BB_2DH5;
        out->carrier = carrier;
    }
    uint16_t au_carrier = bb > CODEC_AAC_PKT_OVERHEAD ? codec_aac_au_max(bb - CODEC_AAC_PKT_OVERHEAD) : 0;
    if (carrier == CODEC_AAC_CARRIER_ANY) {
        au_carrier = CODEC_AAC_AU_LIMIT;
    }

    /* 2. and 3. The sink's MTU, and the ceiling from the smaller unit. */
    uint16_t au_mtu = codec_aac_au_max(audio_mtu);
    bool mtu_limits = au_mtu < au_carrier;
    out->au_max = mtu_limits ? au_mtu : au_carrier;
    out->peak_bps = (uint32_t)((uint64_t)out->au_max * 8u * rate_hz / CODEC_AAC_FRAME_SAMPLES);

    /* 4. Average. */
    uint32_t wanted = wanted_bps == 0 ? CODEC_AAC_BR_DEFAULT : wanted_bps;
    uint32_t by_ceiling = (uint32_t)((uint64_t)out->peak_bps * 1000u / CODEC_AAC_ROOM_PERMILLE / 1000u * 1000u);
    uint32_t avg = wanted;
    out->why = wanted < CODEC_AAC_BR_DEFAULT ? CODEC_AAC_RATE_R_SET : CODEC_AAC_RATE_R_OK;
    if (sink_bps != 0 && sink_bps < avg) {
        avg = sink_bps;
        out->why = CODEC_AAC_RATE_R_SINK;
    }
    if (by_ceiling < avg) {
        avg = by_ceiling;
        out->why = mtu_limits ? CODEC_AAC_RATE_R_MTU : carrier_why;
    }
    out->avg_bps = avg;
    /* A sink that lists less than the setting's lowest rate still gets
     * its rate; only a ceiling that leaves less is refused. */
    return by_ceiling >= CODEC_AAC_BR_MIN;
}
