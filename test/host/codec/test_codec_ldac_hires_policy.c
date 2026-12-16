/*
 * codec.ldac_hires_policy: what the coexistence policy is given for an LDAC
 * link at 88.2 and 96 kHz, and what it decides from it.
 *
 * The policy takes the Bluetooth need from the packet of every level on the
 * planned link (codec_ldac_level_packet(): PCM frames and payload octets;
 * bt_source turns the frames into the packet interval at the link's rate)
 * and the Wi-Fi need from the stream's rate (cxp_rate_announced()). An
 * LDAC frame holds 256 PCM frames at 88.2 and 96 kHz and 128 at 44.1 and
 * 48 kHz, so every level has the same packet octets and the same packet
 * interval at 96 kHz as at 48 kHz: the Bluetooth need is unchanged, the
 * Wi-Fi need doubles. A packet counted in 128-frame units at 96 kHz would
 * show half the interval and twice the Bluetooth need, and the policy would
 * lower the level for air time the link does not use.
 *
 * With the defaults of the policy's worked example (link capacity 222
 * exchanges per second, beacon interval 102.4 ms, the product's TCP
 * receive window) a 96 kHz / 24-bit FLAC stream does not fit at HQ (no
 * candidate period) and fits the stock table at SQ; at 48 kHz HQ fits with
 * an own table.
 */

#include <string.h>

#include "check.h"
#include "codec.h"
#include "codec_priv.h"
#include "coex_policy_logic.h"
#include "coex_policy_params.h"

static codec_enc_t *open_ldac(uint8_t sf)
{
    esp_a2d_mcc_t cfg;
    codec_enc_t *enc = NULL;
    const uint8_t value[2] = { sf, CODEC_LDAC_CH_STEREO };
    codec_ldac_peer_mcc(value, &cfg);
    CHECK_EQ(codec_ldac_ops.open(&cfg, &enc), ESP_OK);
    return enc;
}

/* The policy's view of an LDAC link at rate_hz, as bt_source builds it (lp_radio_refresh()). */
static void link_at(uint8_t sf, uint32_t rate_hz, coex_link_t *l)
{
    codec_enc_t *enc = open_ldac(sf);
    if (enc == NULL) {
        return;
    }
    codec_plan_t plan;
    CHECK_EQ(codec_ldac_ops.packet_plan(enc, 679 - 12 - 4, &plan), ESP_OK);
    memset(l, 0, sizeof(*l));
    l->role = COEX_ROLE_MASTER;
    l->codec_has_levels = 1;
    l->level_best = 0;
    l->level_worst = CODEC_LDAC_LEVELS - 1;
    l->rate_hz = rate_hz;
    for (unsigned lv = 0; lv < CODEC_LDAC_LEVELS; lv++) {
        uint16_t frames = 0, payload = 0;
        CHECK(codec_ldac_level_packet(enc, lv, &frames, &payload));
        l->packet_us[lv] = (uint32_t)(((uint64_t)frames * 1000000u) / rate_hz);
        if (lv == 0) {
            l->packet_octets = (uint16_t)(payload + 12 + 4);
        }
    }
    l->slots = 6;
    codec_ldac_ops.close(enc);
}

static cxp_env_t env_for(uint32_t rate_hz)
{
    cxp_env_t e;
    memset(&e, 0, sizeof(e));
    e.bi_us = 102400;
    e.dtim = 2;
    e.c10 = 2220;
    e.r_bps = cxp_rate_announced(COEX_SRC_LOSSLESS, 24, rate_hz, 2);
    e.g_fps = CXP_G_DEFAULT_FPS;
    e.t_first_us = CXP_T_FIRST_DEFAULT_US;
    e.lead_own_us = CXP_LEAD_SHORT_US;
    e.lead_lib_us = CXP_LEAD_LIB_US;
    e.mss = 1440;
    e.wnd = 98304;
    e.gap_max_us = CXP_GAP_MAX_US;
    e.stock_wifi_pct = 40;
    e.stock_bt_pct = 60;
    e.table_allowed = true;
    return e;
}

int main(void)
{
    coex_link_t l48, l96, l44, l88;
    link_at(CODEC_LDAC_SF_48000, 48000, &l48);
    link_at(CODEC_LDAC_SF_96000, 96000, &l96);
    link_at(CODEC_LDAC_SF_44100, 44100, &l44);
    link_at(CODEC_LDAC_SF_88200, 88200, &l88);

    /* Same packets, same intervals: HQ 5.33 ms (two frames) .. MQ 16 ms (six). */
    static const uint32_t us48[CODEC_LDAC_LEVELS] = { 5333, 8000, 10666, 13333, 16000 };
    for (unsigned lv = 0; lv < CODEC_LDAC_LEVELS; lv++) {
        CHECK_EQ(l48.packet_us[lv], us48[lv]);
        CHECK_EQ(l96.packet_us[lv], l48.packet_us[lv]);
        CHECK_EQ(l88.packet_us[lv], l44.packet_us[lv]);
    }
    CHECK_EQ(l96.packet_octets, l48.packet_octets);
    CHECK_EQ(l96.packet_octets, 677);   /* 661 octets of payload with RTP and L2CAP: one 2-DH5 packet */

    /* The Wi-Fi need doubles with the rate. */
    CHECK_EQ(cxp_rate_announced(COEX_SRC_LOSSLESS, 24, 96000, 2), 2 * cxp_rate_announced(COEX_SRC_LOSSLESS, 24, 48000, 2));

    /* The Bluetooth need per level is that of 48 kHz. */
    cxp_env_t e48 = env_for(48000), e96 = env_for(96000);
    for (unsigned lv = 0; lv < CODEC_LDAC_LEVELS; lv++) {
        cxp_level_eval_t a, b;
        cxp_eval_level(&e48, l48.packet_us[lv], &a);
        cxp_eval_level(&e96, l96.packet_us[lv], &b);
        CHECK_EQ(a.need_bt_bp, b.need_bt_bp);
    }

    /* On paper: 96 kHz at HQ fits no table, SQ fits the stock one; 48 kHz at HQ fits an own table. */
    coex_decision_t d;
    cxp_level_eval_t ev[COEX_LEVELS_MAX];
    cxp_decide(&e96, &l96, 0, &d, ev);
    CHECK_EQ(ev[0].fit, CXP_FIT_NONE);
    CHECK_EQ(ev[0].reason, COEX_R_WIFI);
    CHECK_EQ(d.level_limit, 1);
    CHECK_EQ(d.mode, COEX_STOCK);
    CHECK(d.fits);
    cxp_decide(&e48, &l48, 0, &d, NULL);
    CHECK_EQ(d.level_limit, 0);
    CHECK_EQ(d.mode, COEX_WINDOW);

    return check_result("codec.ldac_hires_policy");
}
