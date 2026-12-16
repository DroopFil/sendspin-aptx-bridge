/*
 * The bridge application's statistics: the console lines the application
 * task prints and the "bt" line of the status command.
 *
 * Statistics lines, every STATS_PERIOD_MS and on "bt stats":
 *   STATS  Bluetooth link and stream task, pipe, CPU idle, heap
 *   LATE   lateness histogram and stream counters
 *   BT     stack reports counted from its log (congestion, queue overflow,
 *          drops), the stream task's timing broken down by part, the LDAC
 *          level and the coexistence policy's limit
 *   SS     Sendspin: connection, stream, audio accounting, volume, delay
 *   TASKS  CPU use per task since the previous TASKS line
 *   STACKS free stack (high-water mark, bytes) per task, with TASKS
 *   CX     coexistence policy: state, table, health counters of the
 *          period, decision inputs (app_coex.c, coex_policy.h)
 */

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app_coex.h"
#include "app_log.h"
#include "app_priv.h"
#include "audio_pipe.h"
#include "bt_source.h"
#include "bt_source_diag.h"
#include "cfg_wifi.h"
#include "codec.h"
#include "codec_offer.h"
#include "codec_sbc_tune.h"
#include "heap_low.h"
#include "sendspin_player.h"

static const char *TAG = "bridge";

#define MAX_TASKS        40

#if CODEC_AAC_ENABLED
/* Names of codec_aac_carrier_t, by value. */
const char *const app_aac_carriers[] = { "auto", "2dh5", "3dh5", "any" };
#endif

static uint64_t s_last_idle[2];
static int64_t s_last_t;

const char *app_ldac_level_name(uint8_t l)
{
    return bt_source_ldac_level_name(l);
}

/*
 * Where the stream's working memory went: "int" when the PCM buffer and the
 * encoder's tables are in internal RAM as meant, otherwise what fell back
 * (the stream plays, at a higher cost per packet).
 */
const char *app_enc_mem_name(const bt_source_stats_t *st)
{
    if (st->enc_split) {
        return st->tables_flash ? "split+tab-flash" : "split";   /* LDAC without its one block */
    }
#if CODEC_LDAC_ENABLED
    if (st->ldac_mem == CODEC_LDAC_MEM_RESERVED && !st->pcm_psram) {
        return "block-held";   /* LDAC in the block held between links */
    }
    if (st->ldac_mem == CODEC_LDAC_MEM_BLOCK && !st->pcm_psram) {
        return "block";        /* LDAC in a block taken at its open */
    }
#endif
    return st->pcm_psram && st->tables_flash ? "pcm-psram+tab-flash"
         : st->pcm_psram                     ? "pcm-psram"
         : st->tables_flash                  ? "tab-flash"
                                             : "int";
}

/*
 * The AAC bit rate rule's result, " abr=avg/ceiling/carrier/reason" (cbr=
 * in constant-rate mode), with the memory of the encoder appended when it
 * is not where it is meant to be; "" without an AAC encoder.
 */
static const char *aac_field(const bt_source_stats_t *st, char *buf, size_t len)
{
    buf[0] = '\0';
#if CODEC_AAC_ENABLED
    if (st->aac_avg_kbps != 0) {
        snprintf(buf, len, " %s=%u/%u/%s/%s%s", st->aac_cbr ? "cbr" : "abr", st->aac_avg_kbps, st->aac_peak_kbps,
                 st->aac_carrier < 4 ? app_aac_carriers[st->aac_carrier] : "?",
                 codec_aac_rate_reason_name((codec_aac_rate_reason_t)st->aac_why), st->aac_w_area   ? ""
                 : st->aac_w_short ? " amem=out"
                                   : " amem=heap");
    }
#else
    (void)st;
    (void)len;
#endif
    return buf;
}

/* " sbc=MODE/ALLOC/BITPOOL/KBITk" of an SBC encoder, else empty. */
static const char *sbc_field(const bt_source_stats_t *st, char *buf, size_t len)
{
    buf[0] = '\0';
    if (st->codec == BT_SOURCE_CODEC_SBC && st->cfg_valid && st->cfg_mcc.type == ESP_A2D_MCT_SBC &&
        st->sbc_bitpool != 0) {
        const esp_a2d_cie_sbc_t *c = &st->cfg_mcc.cie.sbc_info;
        snprintf(buf, len, " sbc=%s/%s/%u/%" PRIu32 "k", codec_sbc_cie_mode_name(c->ch_mode),
                 c->alloc_mthd == ESP_A2D_SBC_CIE_ALLOC_MTHD_SNR ? "snr" : "loud", st->sbc_bitpool,
                 codec_sbc_bitrate(c, st->sbc_bitpool) / 1000u);
    }
    return buf;
}

/* Why the LDAC packet size in force was chosen; "-" without an LDAC encoder. */
static const char *ldac_pkt_why_name(const bt_source_stats_t *st)
{
#if CODEC_LDAC_ENABLED
    if (st->ldac_pkt != 0) {
        return codec_ldac_pkt_reason_name((codec_ldac_pkt_reason_t)st->ldac_pkt_why);
    }
#else
    (void)st;
#endif
    return "-";
}

void app_stats_line(void)
{
    bt_source_stats_t st;
    bt_source_get_stats(&st, true);
    bt_source_link_info_t li;
    bt_source_get_link_info(&li);
    audio_pipe_stats_t ps;
    audio_pipe_get_stats(app_pipe, &ps, true);

    int64_t t = esp_timer_get_time();
    float idle[2] = { 0, 0 };
    for (int c = 0; c < 2; c++) {
        uint64_t v = ulTaskGetIdleRunTimeCounterForCore(c);
        if (s_last_t != 0 && t > s_last_t) {
            idle[c] = 100.0f * (float)(v - s_last_idle[c]) / (float)(t - s_last_t);
        }
        s_last_idle[c] = v;
    }
    s_last_t = t;

    const uint32_t icaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    char abr[48], sbr[40];
    ESP_LOGI(TAG,
             "STATS t=%" PRId64 " st=%s codec=%s/%s mtu=%u pl=%u fpp=%u pkts=%" PRIu32 " qfull=%" PRIu32
             " err=%" PRIu32 " alloc=%" PRIu32 " late=%" PRIu32 " latemax=%" PRIu32 "us@%.2f resync=%" PRIu32
             " work=%" PRIu32 "/%" PRIu32 "us under=%" PRIu64 "/%" PRIu32 " fill=%" PRIu32 " rssi=%d%s"
             " idle0=%.1f idle1=%.1f heap=%u min=%u low=%u blk=%u psram=%u stk=%" PRIu32 " fmt=%" PRIu32 "/%u>%u"
             " rate=%" PRIu32 "/%" PRIu32 " rsw=%" PRIu32 " emem=%s lpk=%u/%s%s%s",
             t / 1000000, bt_source_state_name(st.state), bt_source_codec_name(st.codec),
             bt_source_codec_pref_name(st.codec_pref), st.audio_mtu, st.payload_max, st.frames_per_packet,
             st.packets_sent, st.send_fail_full, st.send_fail_other, st.alloc_fail, st.late, st.win_late_max_us,
             (double)st.win_late_max_at_us / 1e6, st.resyncs, st.win_work_avg_us, st.win_work_max_us,
             ps.underrun_frames, ps.underruns, ps.fill, st.rssi_delta, st.rssi_valid ? "" : "?", (double)idle[0],
             (double)idle[1], (unsigned)heap_caps_get_free_size(icaps),
             (unsigned)heap_caps_get_minimum_free_size(icaps), (unsigned)heap_low_get(),
             (unsigned)heap_caps_get_largest_free_block(icaps),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             st.stack_free_min, st.rate_hz, st.pipe_bits, st.enc_bits, st.rate_hz,
             app_pipe != NULL ? audio_pipe_rate(app_pipe) : 0, st.rate_switches, app_enc_mem_name(&st), st.ldac_pkt,
             ldac_pkt_why_name(&st), aac_field(&st, abr, sizeof(abr)), sbc_field(&st, sbr, sizeof(sbr)));

    char hist[96];
    size_t o = 0;
    for (int i = 0; i < BT_SOURCE_LATE_HIST_BINS && o < sizeof(hist) - 12; i++) {
        o += (size_t)snprintf(hist + o, sizeof(hist) - o, "%s%" PRIu32, i ? "," : "", st.late_hist[i]);
    }
    ESP_LOGI(TAG, "LATE hist(<=250,500,1k,2k,5k,10k,15k,>15k us)=[%s] real=%" PRIu64 " sil=%" PRIu64
                  " starts=%" PRIu32 " conn=%" PRIu32 "/%" PRIu32 " disc=%" PRIu32 " slip=%" PRId64 "us",
             hist, st.real_frames, st.silence_frames, st.stream_starts, st.connects, st.connect_attempts,
             st.disconnects, st.slip_us);

    /* Codecs with levels (LDAC): level in force / its bit rate, link ceiling, level changes. */
    char lvl[128] = "";
    int lo = 0;
    if (st.ldac_ceil != 0xff) {
        lo = snprintf(lvl, sizeof(lvl), " lvl=%s/%u ceil=%s dn=%" PRIu32 " up=%" PRIu32, app_ldac_level_name(st.ldac_level),
                      st.ldac_kbps, app_ldac_level_name(st.ldac_ceil), st.level_down, st.level_up);
    }
    /* With the coexistence policy: the radio policy's limit and its reason
     * (LDAC), the link policy's reconnects and pages (every codec), appended. */
    if (lo >= 0 && (size_t)lo < sizeof(lvl)) {
        app_coex_bt_fields(&st, lvl + lo, sizeof(lvl) - (size_t)lo);
    }
    ESP_LOGI(TAG,
             "BT cong=%" PRIu32 "/%" PRIu32 "ep maxep=%" PRIu32 " txqovf=%" PRIu32 " mdrop=%" PRIu32 " bterr=%" PRIu32
             " role=%s pkt=%04x txp=%d..%d tlate=%" PRIu32 " read=%" PRIu32 " enc=%" PRIu32 "/%" PRIu32 " alloc=%" PRIu32
             " send=%" PRIu32 "us log=%s/%s drop=%" PRIu32 "%s",
             st.cong, st.cong_episodes, st.cong_episode_max, st.txq_overflow, st.media_drop, st.bt_log_errors,
             li.role == 0 ? "m" : li.role == 1 ? "s" : "?", li.pkt_types, li.tx_power_min,
             li.tx_power_max,
             st.win_timer_late_max_us, st.win_read_max_us,
             st.win_enc_avg_us, st.win_enc_max_us, st.win_alloc_max_us, st.win_send_max_us,
             app_log_async() ? "async" : "sync", bt_source_log_quiet() ? "quiet" : "show", app_log_dropped(), lvl);

    sendspin_player_stats_t ss;
    sendspin_player_get_stats(&ss);
    wifi_link_info_t wl;
    wifi_get_link_info(&wl);
    /* TCP pacing on the audio connection: on/off, then held ACKs, held ACKs
     * sent by the timer, paced window updates, updates sent early by the
     * low-window guard, updates lwIP would have sent and pacing left out. */
    sendspin_player_tcp_pace_t tp;
    sendspin_player_get_tcp_pace(&tp);
    /* The rates the player lists, highest first (none listed: the pipe's rate). */
    char offer_txt[48];
    {
        /* offer_mask has the bit order of a codec rate mask (sendspin_player.h) */
        size_t oo = bt_source_rate_mask_text(ss.offer_mask, offer_txt, sizeof(offer_txt));
        if (oo == 0) {
            oo = (size_t)snprintf(offer_txt, sizeof(offer_txt), "%" PRIu32, ss.pipe_rate);
        }
        snprintf(offer_txt + oo, sizeof(offer_txt) - oo, "/%u", ss.pipe_bits);
    }
    ESP_LOGI(TAG,
             "SS conn=%s sync=%s%+" PRId32 "us stream=%s/%" PRIu32 "/%" PRIu32 " audio=%s avail=%d"
             " in=%" PRIu64 " rep=%" PRIu64 " forced=%" PRIu64 " disc=%" PRIu64 " flush=%" PRIu64 " pipe_in=%" PRIu64
             " short=%" PRIu32 " vol=%u%s delay=%u buf=%" PRIu32 " starts=%" PRIu32 " cmds=%" PRIu32
             " stk=%" PRIu32 " wifi=%s/%d/ch%u/rc%" PRIu32 " offer=%s got=%s/%" PRIu32 "/%u rreq=%" PRIu32 "/%" PRIu32
             "/%" PRIu32 " tcp=%s/%" PRIu32 "/%" PRIu32 "/%" PRIu32 "/%" PRIu32 "/%" PRIu32,
             !ss.running ? "stopped" : !ss.connected ? "none" : ss.paired ? "paired" : "guest",
             ss.time_synced ? "yes" : "no", ss.sync_error_us, ss.streaming ? "on" : "off", ss.stream_starts,
             ss.stream_ends, ss.discarding ? "discard" : "speaker", ss.available, ss.frames_written,
             ss.frames_reported, ss.frames_forced, ss.frames_discarded, ss.frames_flushed, ps.frames_in,
             ss.short_writes, ss.volume, ss.muted ? "m" : "", ss.output_delay_ms, ss.buffer_bytes, ss.client_starts,
             ss.commands_sent, ss.task_stack_free, wl.ready ? "up" : "down", wl.rssi, wl.channel, wl.reconnects,
             offer_txt, sendspin_player_codec_name(ss.stream_codec), ss.stream_rate, ss.stream_bits,
             ss.rate_requests, ss.rate_completed, ss.rate_failed, tp.on ? "on" : "off", tp.held, tp.timer_acks,
             tp.wnd_updates, tp.wnd_low, tp.wnd_skipped);
    app_coex_stats_line();
}

/* Task tables of the statistics lines, read once per period: external RAM,
 * allocated at the first period. */
typedef struct {
    UBaseType_t num;
    configRUN_TIME_COUNTER_TYPE rt;
} prev_rt_t;
static TaskStatus_t *s_ts;
static prev_rt_t *s_prev_rt;
static unsigned s_prev_n;
static configRUN_TIME_COUNTER_TYPE s_prev_total;

/* CPU use per task since the previous call, in percent of one core. */
void app_stats_tasks_line(void)
{
    if (s_ts == NULL) {
        s_ts = heap_caps_calloc(MAX_TASKS, sizeof(*s_ts), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        s_prev_rt = heap_caps_calloc(MAX_TASKS, sizeof(*s_prev_rt), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_ts == NULL || s_prev_rt == NULL) {
            heap_caps_free(s_ts);
            heap_caps_free(s_prev_rt);
            s_ts = NULL;
            s_prev_rt = NULL;
            return;
        }
    }
    configRUN_TIME_COUNTER_TYPE total = 0;
    UBaseType_t n = uxTaskGetSystemState(s_ts, MAX_TASKS, &total);
    configRUN_TIME_COUNTER_TYPE dt = total - s_prev_total;
    char out[560];
    size_t o = 0;
    for (UBaseType_t i = 0; i < n; i++) {
        configRUN_TIME_COUNTER_TYPE prev = 0;
        for (unsigned k = 0; k < s_prev_n; k++) {
            if (s_prev_rt[k].num == s_ts[i].xTaskNumber) {
                prev = s_prev_rt[k].rt;
                break;
            }
        }
        float pct = dt ? 100.0f * (float)(s_ts[i].ulRunTimeCounter - prev) / (float)dt : 0.0f;
        if (pct >= 0.3f && o < sizeof(out) - 32) {
            BaseType_t core = xTaskGetCoreID(s_ts[i].xHandle);
            o += (size_t)snprintf(out + o, sizeof(out) - o, " %s/%c/%u:%.1f", s_ts[i].pcTaskName,
                                  core == tskNO_AFFINITY ? '*' : (char)('0' + core),
                                  (unsigned)s_ts[i].uxCurrentPriority, (double)pct);
        }
    }
    for (UBaseType_t i = 0; i < n && i < MAX_TASKS; i++) {
        s_prev_rt[i].num = s_ts[i].xTaskNumber;
        s_prev_rt[i].rt = s_ts[i].ulRunTimeCounter;
    }
    s_prev_n = n < MAX_TASKS ? n : MAX_TASKS;
    s_prev_total = total;
    ESP_LOGI(TAG, "TASKS %% of one core, name/core/priority:%s", out);

    o = 0;
    for (UBaseType_t i = 0; i < n && o < sizeof(out) - 32; i++) {
        o += (size_t)snprintf(out + o, sizeof(out) - o, " %s:%u", s_ts[i].pcTaskName,
                              (unsigned)s_ts[i].usStackHighWaterMark);
    }
    ESP_LOGI(TAG, "STACKS free bytes:%s", out);
}

void app_stats_bt_status(char *buf, size_t len, void *ctx)
{
    (void)ctx;
    bt_source_stats_t st;
    bt_source_get_stats(&st, false);
    bool degraded = st.pcm_psram || st.tables_flash || st.enc_split || st.ldac_mem != 0;   /* LDAC: always shown */
    char abr[48];
    snprintf(buf, len, "speaker=%s codec=%s%s%s%s", bt_source_state_name(st.state), bt_source_codec_name(st.codec),
             degraded ? " emem=" : "", degraded ? app_enc_mem_name(&st) : "", aac_field(&st, abr, sizeof(abr)));
}
