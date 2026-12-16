/*
 * Capability probe: what a speaker really lists, under which local
 * endpoints, base rates and identities (console "probe"; development
 * images, CONFIG_BT_SOURCE_CAPPROBE).
 *
 * The stack reports to the application only the speaker endpoints it can
 * use (SBC, AAC, the vendor codecs registered here) and never those it did
 * not ask about, so the normal log cannot tell "the speaker has no AAC"
 * from "the stack did not show it". While the probe is on, bt_capwrap.c
 * records the raw AVDTP Discover and Get (All) Capabilities answers of
 * every link the bridge opens.
 *
 * Probe mode is run-time only and nothing of it is stored: the speaker's
 * codec record is not updated from probe links (their endpoint sets are
 * not the normal ones), no encoder is opened and no stream starts, and
 * "probe off" or the end of a sweep puts back the normal endpoints and
 * identity and reconnects, so the normal link that follows refreshes the
 * record as usual. All probe state lives in external RAM and is freed
 * then; the work runs in a short-lived task whose stack is in external
 * RAM too.
 */

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_gap_bt_api.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "bt_capdec.h"
#include "bt_capwrap.h"
#include "bt_source_priv.h"

#define TAG "probe"

#define SEPS_MAX    12
#define CI_MAX      24
#define PI_MAX      12
#define PASSES_MAX  32
#define WORKER_STACK 6144
#define WORKER_PRIO  3
#define LINK_WAIT_MS   45000   /* a reconnect normally takes a few seconds; a page may run out first */
#define REPORT_WAIT_MS 4000    /* after the link is up: the stack's report and configuration */

_Static_assert((int)CAPDEC_SBC == (int)CODEC_ID_SBC && (int)CAPDEC_APTX == (int)CODEC_ID_APTX &&
                   (int)CAPDEC_APTX_HD == (int)CODEC_ID_APTX_HD && (int)CAPDEC_LDAC == (int)CODEC_ID_LDAC &&
                   (int)CAPDEC_AAC == (int)CODEC_ID_AAC,
               "probe kinds follow codec_id_t");
_Static_assert(CAPDEC_SLOTS == ESP_A2D_MAX_SEPS, "one probe slot per local endpoint");

typedef struct {
    uint8_t seid, in_use, media, tsep;
    uint8_t got, err, num_codec, num_protect;
    uint16_t psc;
    uint8_t ci_len, pi_len;
    uint8_t ci[CI_MAX];
    uint8_t pi[PI_MAX];
} cap_sep_t;

enum { OUT_OK = 0, OUT_NO_LINK, OUT_INCOMING, OUT_ABORT };

typedef struct {
    uint8_t ident;              /* capdec_id_t of the identity in force */
    uint32_t rate_hz;           /* base rate of the endpoints registered */
    uint8_t set[CAPDEC_SLOTS];  /* endpoints registered */
    uint8_t peer[6];
    bool disc;                  /* Discover answered */
    uint8_t disc_err;
    uint8_t nsep;               /* endpoints recorded (at most SEPS_MAX) */
    uint8_t nsep_all;           /* endpoints in the answer */
    cap_sep_t sep[SEPS_MAX];
    bool report;                /* the stack's endpoint report arrived */
    uint8_t kept;               /* endpoints in it */
    bool cfg_valid;
    esp_a2d_mcc_t cfg;          /* configuration the link was opened with */
    uint8_t outcome;
    uint8_t usable, ours;       /* CAPDEC_BIT mask usable at rate_hz; our ranking's codec */
} cap_pass_t;

enum { JOB_DUMP = 1, JOB_SWEEP, JOB_OFF, JOB_SHOW };

typedef struct {
    volatile bool active;       /* probe mode */
    volatile bool abort;
    bool have_rate;
    uint32_t rate;
    bool have_set;
    uint8_t set[CAPDEC_SLOTS];
    bool ident_set;             /* ident below is in force (else the bridge's own) */
    capdec_ident_t ident;
    bool cod_saved;
    uint32_t saved_cod;         /* class of device before the first change */
    esp_a2d_mcc_t mcc[CAPDEC_SLOTS]; /* endpoint capabilities at 88.2/96 kHz */
    /* what seps_for_pref() was last given / registered (bt_source task) */
    uint8_t pend_set[CAPDEC_SLOTS], reg_set[CAPDEC_SLOTS];
    uint32_t pend_rate, reg_rate;
    volatile uint32_t reg_gen;  /* registrations of endpoints */
    volatile uint32_t ev_up;    /* links up */
    volatile uint32_t up_reg;   /* reg_gen of the last link up */
    volatile bool up_incoming;
    cap_pass_t cur;             /* link being recorded (stack and bt_source tasks) */
    cap_pass_t last;            /* last link recorded */
    bool have_last;
    cap_pass_t *table;
    unsigned n;
} probe_t;

static probe_t *volatile s_pr;
static volatile bool s_busy;    /* a worker task runs */
static uint32_t s_di_handle;    /* Device ID record added by the probe; 0 none */

static uint8_t build_kinds(void)
{
    return codec_build_mask();  /* codec_id_t bits; the kinds follow codec_id_t */
}

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/* --- hooks (bt_source.c and bt_src_*.c, stack task) ---------------------------------- */

bool bt_probe_active(void)
{
    probe_t *p = s_pr;
    return p != NULL && p->active;
}

bool bt_probe_capturing(void)
{
    return bt_probe_active();
}

uint32_t bt_probe_rate(uint32_t base_rate)
{
    probe_t *p = s_pr;
    return p != NULL && p->active && p->have_rate ? p->rate : base_rate;
}

bool bt_probe_seps(codec_id_t ids[ESP_A2D_MAX_SEPS], uint32_t base_rate, const esp_a2d_mcc_t *out[ESP_A2D_MAX_SEPS])
{
    probe_t *p = s_pr;
    if (p == NULL || !p->active) {
        return false;
    }
    const uint8_t *set = p->have_set ? p->set : (p->ident_set && p->ident.has_order) ? p->ident.order : NULL;
    uint32_t rate = p->have_rate ? p->rate : base_rate;
    for (unsigned i = 0; i < ESP_A2D_MAX_SEPS; i++) {
        p->pend_set[i] = set != NULL ? set[i] : (uint8_t)ids[i];
    }
    p->pend_rate = rate;
    if (set == NULL && rate == base_rate) {
        return false;   /* the normal endpoints */
    }
    for (unsigned i = 0; i < ESP_A2D_MAX_SEPS; i++) {
        const codec_ops_t *ops = codec_ops_of_id((codec_id_t)p->pend_set[i]);
        if (ops == NULL) {
            ops = &codec_sbc_ops;
        }
        if (rate == CODEC_RATE_44K || rate == CODEC_RATE_48K) {
            out[i] = codec_local_caps(ops, rate);
            continue;
        }
        /* 88.2/96 kHz: the codec's capability at the base rate of the same family, LDAC at that rate only. */
        const esp_a2d_mcc_t *base = codec_local_caps(ops, rate == 88200 ? CODEC_RATE_44K : CODEC_RATE_48K);
        p->mcc[i] = *base;
#if CODEC_LDAC_ENABLED
        if (ops == &codec_ldac_ops) {
            p->mcc[i].cie.vendor_info.value[0] =
                (uint8_t)((p->mcc[i].cie.vendor_info.value[0] & ~0x3Fu) |
                          codec_rate_mask_to_ldac(codec_rate_bit(rate)));
        }
#endif
        out[i] = &p->mcc[i];
    }
    return true;
}

void bt_probe_registered(void)
{
    probe_t *p = s_pr;
    if (p == NULL) {
        return;
    }
    memcpy(p->reg_set, p->pend_set, sizeof(p->reg_set));
    p->reg_rate = p->pend_rate;
    p->reg_gen++;
}

void bt_probe_link_up(const uint8_t bda[6], bool incoming)
{
    probe_t *p = s_pr;
    if (p == NULL || !p->active) {
        return;
    }
    memcpy(p->cur.peer, bda, 6);
    p->cur.rate_hz = p->reg_rate;
    memcpy(p->cur.set, p->reg_set, sizeof(p->cur.set));
    p->up_incoming = incoming;
    p->up_reg = p->reg_gen;
    p->ev_up++;
}

void bt_probe_cfg(const esp_a2d_mcc_t *mcc)
{
    probe_t *p = s_pr;
    if (p == NULL || !p->active) {
        return;
    }
    p->cur.cfg = *mcc;
    p->cur.cfg_valid = true;
}

void bt_probe_report(unsigned n)
{
    probe_t *p = s_pr;
    if (p == NULL || !p->active) {
        return;
    }
    p->cur.kept = (uint8_t)n;
    p->cur.report = true;
}

void bt_probe_cap_discover(const uint8_t bda[6], uint8_t err, unsigned n, const uint8_t *seid, const uint8_t *in_use,
                           const uint8_t *media, const uint8_t *tsep)
{
    probe_t *p = s_pr;
    if (p == NULL || !p->active) {
        return;
    }
    cap_pass_t *c = &p->cur;
    memcpy(c->peer, bda, 6);
    c->disc = true;
    c->disc_err = err;
    c->nsep_all = (uint8_t)n;
    c->nsep = (uint8_t)(n < SEPS_MAX ? n : SEPS_MAX);
    memset(c->sep, 0, sizeof(c->sep));
    for (unsigned i = 0; i < c->nsep; i++) {
        c->sep[i].seid = seid[i];
        c->sep[i].in_use = in_use[i];
        c->sep[i].media = media[i];
        c->sep[i].tsep = tsep[i];
    }
}

void bt_probe_cap_getcap(const uint8_t bda[6], uint8_t seid, uint8_t err, const uint8_t *ci, size_t ci_len,
                         unsigned num_codec, const uint8_t *pi, size_t pi_len, unsigned num_protect, uint16_t psc)
{
    (void)bda;
    probe_t *p = s_pr;
    if (p == NULL || !p->active) {
        return;
    }
    cap_pass_t *c = &p->cur;
    cap_sep_t *s = NULL;
    for (unsigned i = 0; i < c->nsep && s == NULL; i++) {
        if (c->sep[i].seid == seid) {
            s = &c->sep[i];
        }
    }
    if (s == NULL) {
        if (c->nsep >= SEPS_MAX) {
            return;
        }
        s = &c->sep[c->nsep++];
        s->seid = seid;
        s->tsep = 0xff;   /* not in the Discover answer recorded */
    }
    s->got = 1;
    s->err = err;
    s->num_codec = (uint8_t)num_codec;
    s->num_protect = (uint8_t)num_protect;
    s->psc = psc;
    s->ci_len = (uint8_t)(ci_len < CI_MAX ? ci_len : CI_MAX);
    if (ci != NULL) {
        memcpy(s->ci, ci, s->ci_len);
    } else {
        s->ci_len = 0;
    }
    size_t pl = 0;
    if (pi != NULL && num_protect > 0) {
        pl = (size_t)pi[0] + 1;
        pl = pl < pi_len ? pl : pi_len;
        pl = pl < PI_MAX ? pl : PI_MAX;
        memcpy(s->pi, pi, pl);
    }
    s->pi_len = (uint8_t)pl;
}

/* bt_source task, on BT_PROBE_OP_IDENT. */
void bt_probe_apply_ident(const char *own_name)
{
    probe_t *p = s_pr;
    capdec_ident_t def;
    capdec_ident_preset("default", build_kinds(), &def);
    const capdec_ident_t *id = (p != NULL && p->ident_set) ? &p->ident : &def;

    esp_bt_cod_t cod;
    if (p != NULL && !p->cod_saved && esp_bt_gap_get_cod(&cod) == ESP_OK) {
        p->saved_cod = ((uint32_t)cod.service << 13) | ((uint32_t)cod.major << 8) | ((uint32_t)cod.minor << 2) |
                       cod.reserved_2;
        p->cod_saved = true;
    }
    uint32_t v = id->cod;
    if (id->profile == CAPDEC_ID_DEFAULT && p != NULL && p->cod_saved) {
        v = p->saved_cod;   /* exactly as it was, with any bits the stack added */
    }
    memset(&cod, 0, sizeof(cod));
    cod.reserved_2 = v & 0x3;
    cod.minor = (v >> 2) & 0x3f;
    cod.major = (v >> 8) & 0x1f;
    cod.service = (v >> 13) & 0x7ff;
    esp_err_t e1 = esp_bt_gap_set_cod(cod, ESP_BT_INIT_COD);
    esp_err_t e2 = esp_bt_gap_set_device_name(id->name[0] != '\0' ? id->name : own_name);

    esp_bt_eir_data_t eir = {
        .fec_required = (id->eir & CAPDEC_EIR_FEC) != 0,
        .include_txpower = (id->eir & CAPDEC_EIR_TXPWR) != 0,
        .include_uuid = (id->eir & CAPDEC_EIR_UUID) != 0,
        .include_name = (id->eir & CAPDEC_EIR_NAME) != 0,
        .flag = id->eir_flags,
    };
    esp_err_t e3 = esp_bt_gap_config_eir_data(&eir);

    bool di_ok = true;
    if (s_di_handle != 0) {
        bt_capwrap_di_remove(s_di_handle);
        s_di_handle = 0;
    }
    if (id->di) {
        di_ok = bt_capwrap_di_add(id->di_source, id->di_vendor, id->di_product, id->di_version, &s_di_handle);
    }
    char txt[200];
    capdec_ident_text(id, txt, sizeof(txt));
    ESP_LOGI(TAG, "identity %s (cod 0x%06" PRIX32 "; set: cod %s, name %s, eir %s, device id %s)", txt, v,
             esp_err_to_name(e1), esp_err_to_name(e2), esp_err_to_name(e3), id->di ? (di_ok ? "added" : "FAILED") : "none");
}

/* --- worker ---------------------------------------------------------------------------- */

static void cfg_text(const cap_pass_t *r, char *out, size_t len)
{
    if (!r->cfg_valid) {
        snprintf(out, len, "-");
        return;
    }
    const codec_ops_t *ops = codec_for_mcc(&r->cfg);
    uint32_t rate = codec_cfg_rate(&r->cfg);
#if CODEC_AAC_ENABLED
    if (r->cfg.type == ESP_A2D_MCT_M24) {
        uint8_t v[6];
        codec_aac_mcc_octets(&r->cfg, v);
        rate = (v[1] & 0x01) ? 44100 : (v[2] & 0x80) ? 48000 : 0;
    }
#endif
    snprintf(out, len, "%s@%" PRIu32, ops != NULL ? ops->name : "?", rate);
}

/* "1:SBC* 2:AAC 3:SBC(u)": * usable at the pass rate, (u) in use, (!) no answer, (src) a source. */
static void listed_text(const cap_pass_t *r, char *out, size_t len)
{
    size_t o = 0;
    out[0] = '\0';
    if (!r->disc) {
        snprintf(out, len, "(no discovery seen)");
        return;
    }
    for (unsigned i = 0; i < r->nsep && o + 24 < len; i++) {
        const cap_sep_t *s = &r->sep[i];
        const char *kind = "?";
        bool ok = false;
        if (s->got && s->err == 0) {
            capdec_kind_t k = capdec_kind(s->ci, s->ci_len);
            kind = capdec_kind_name(k);
            ok = capdec_rate_ok(s->ci, s->ci_len, r->rate_hz);
        }
        o += (size_t)snprintf(out + o, len - o, "%s%u:%s%s%s%s%s", i ? " " : "", s->seid, kind, ok ? "*" : "",
                              s->in_use ? "(u)" : "", (s->got && s->err) ? "(!)" : "",
                              s->tsep == 0 ? "(src)" : s->media != 0 ? "(nonaudio)" : "");
    }
    if (r->nsep_all > r->nsep && o + 16 < len) {
        snprintf(out + o, len - o, " +%u more", r->nsep_all - r->nsep);
    }
}

static void finish_pass(cap_pass_t *r)
{
    r->usable = 0;
    for (unsigned i = 0; i < r->nsep; i++) {
        const cap_sep_t *s = &r->sep[i];
        if (s->got && s->err == 0 && s->tsep == 1 && s->media == 0 && !s->in_use &&
            capdec_rate_ok(s->ci, s->ci_len, r->rate_hz)) {
            r->usable |= CAPDEC_BIT(capdec_kind(s->ci, s->ci_len));
        }
    }
    uint8_t offered = 0;
    for (unsigned i = 0; i < CAPDEC_SLOTS; i++) {
        offered |= CAPDEC_BIT(r->set[i]);
    }
    codec_id_t ids[CODEC_ID_COUNT];
    uint8_t rank[CODEC_ID_COUNT];
    unsigned n = bt_source_probe_ranking(ids);
    for (unsigned i = 0; i < n; i++) {
        rank[i] = (uint8_t)ids[i];
    }
    r->ours = (uint8_t)capdec_choose(rank, n, offered, r->usable);
}

static void print_raw(const cap_pass_t *r)
{
    char a[160], b[200];
    ESP_LOGI(TAG, "speaker ..:%02x:%02x: Discover %s, %u endpoint(s)%s", r->peer[4], r->peer[5],
             !r->disc ? "not seen" : r->disc_err ? "rejected" : "answered", r->nsep_all,
             r->nsep_all > r->nsep ? " (only the first ones kept)" : "");
    for (unsigned i = 0; i < r->nsep; i++) {
        const cap_sep_t *s = &r->sep[i];
        const char *media = s->media == 0 ? "audio" : s->media == 1 ? "video" : s->media == 2 ? "multimedia" : "?";
        const char *ts = s->tsep == 1 ? "sink" : s->tsep == 0 ? "source" : "(not in Discover)";
        if (!s->got) {
            ESP_LOGI(TAG, "  SEID %u %s %s in_use=%s: capabilities not asked by the stack%s", s->seid, ts, media,
                     s->in_use ? "yes" : "no",
                     s->in_use ? " (it skips endpoints in use)" : (s->tsep != 1 || s->media != 0) ? "" : " (?)");
            continue;
        }
        if (s->err != 0) {
            ESP_LOGI(TAG, "  SEID %u %s %s in_use=%s: capability request failed (0x%02x)", s->seid, ts, media,
                     s->in_use ? "yes" : "no", s->err);
            continue;
        }
        capdec_hex(s->ci, s->ci_len, a, sizeof(a));
        ESP_LOGI(TAG, "  SEID %u %s %s in_use=%s codec elements %u: [%s]", s->seid, ts, media, s->in_use ? "yes" : "no",
                 s->num_codec, a);
        capdec_codec_text(s->ci, s->ci_len, b, sizeof(b));
        ESP_LOGI(TAG, "    %s", b);
        capdec_protect_text(s->pi, s->pi_len, s->num_protect, a, sizeof(a));
        char c[96];
        capdec_psc_text(s->psc, c, sizeof(c));
        ESP_LOGI(TAG, "    content protection: %s; other services: %s", a, c);
    }
    cfg_text(r, a, sizeof(a));
    capdec_set_text(r->set, b, sizeof(b));
    ESP_LOGI(TAG, "  local endpoints %s at %" PRIu32 " Hz; stack report kept %u%s; configuration %s; our ranking: %s",
             b, r->rate_hz, r->kept, r->report ? "" : " (no report)", a, capdec_kind_name((capdec_kind_t)r->ours));
}

static const char *outcome_text(uint8_t o)
{
    switch (o) {
    case OUT_OK: return "";
    case OUT_NO_LINK: return " NO LINK";
    case OUT_INCOMING: return " SPEAKER-OPENED (capabilities partly asked)";
    default: return " ABORTED";
    }
}

static void print_row(unsigned i, const cap_pass_t *r)
{
    char set[32], listed[120], cfg[32];
    capdec_set_text(r->set, set, sizeof(set));
    listed_text(r, listed, sizeof(listed));
    cfg_text(r, cfg, sizeof(cfg));
    ESP_LOGI(TAG, "%2u %-7s %6" PRIu32 " %-15s | %-34s | %u | %-12s | %s%s", i + 1, capdec_ident_name(r->ident),
             r->rate_hz, set, listed, r->kept, cfg, capdec_kind_name((capdec_kind_t)r->ours), outcome_text(r->outcome));
}

/* Same endpoints with the same elements (what the speaker lists, independent of our side). */
static bool same_listing(const cap_pass_t *a, const cap_pass_t *b)
{
    if (a->nsep != b->nsep || a->disc != b->disc) {
        return false;
    }
    for (unsigned i = 0; i < a->nsep; i++) {
        const cap_sep_t *x = &a->sep[i], *y = &b->sep[i];
        if (x->seid != y->seid || x->in_use != y->in_use || x->got != y->got || x->tsep != y->tsep ||
            x->ci_len != y->ci_len || memcmp(x->ci, y->ci, x->ci_len) != 0 || x->num_protect != y->num_protect ||
            x->psc != y->psc) {
            return false;
        }
    }
    return true;
}

static void post_wait(uint32_t ops)
{
    bt_source_probe_post(ops);
    vTaskDelay(pdMS_TO_TICKS(200));
}

/*
 * One link opened by us with the probe's endpoints and identity: reconnect,
 * wait for a link registered after the request, then for the stack's
 * report. A link the speaker opens itself carries no discovery of ours;
 * then try again (twice).
 */
static uint8_t one_link(probe_t *p, cap_pass_t *res)
{
    uint8_t out = OUT_NO_LINK;
    for (int attempt = 0; attempt < 3; attempt++) {
        memset(&p->cur, 0, sizeof(p->cur));
        uint32_t reg0 = p->reg_gen, up0 = p->ev_up;
        bt_source_probe_post(BT_PROBE_OP_RECONNECT);
        int64_t t0 = now_ms();
        bool up = false;
        while (now_ms() - t0 < LINK_WAIT_MS) {
            if (p->abort) {
                return OUT_ABORT;
            }
            if (p->ev_up != up0) {
                up0 = p->ev_up;
                if (p->up_reg != reg0) {
                    up = true;
                    break;
                }
                /* a link with the endpoints of before: once more */
                reg0 = p->reg_gen;
                memset(&p->cur, 0, sizeof(p->cur));
                bt_source_probe_post(BT_PROBE_OP_RECONNECT);
            }
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        if (!up) {
            out = OUT_NO_LINK;
            break;
        }
        int64_t t1 = now_ms();
        while (now_ms() - t1 < REPORT_WAIT_MS && !(p->cur.report && p->cur.cfg_valid)) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        vTaskDelay(pdMS_TO_TICKS(300));   /* late capability answers */
        if (p->up_incoming) {
            /* The stack as acceptor stops asking at the first endpoint it can use: not the full list. */
            out = OUT_INCOMING;
            ESP_LOGI(TAG, "the speaker opened the link itself (its capabilities only partly asked); again");
            continue;
        }
        out = OUT_OK;
        break;
    }
    *res = p->cur;
    if (out != OUT_OK && res->rate_hz == 0) {
        res->rate_hz = p->reg_rate;   /* what was registered for the link that did not come */
        memcpy(res->set, p->reg_set, sizeof(res->set));
    }
    res->ident = p->ident_set ? p->ident.profile : CAPDEC_ID_DEFAULT;
    res->outcome = out;
    finish_pass(res);
    return out;
}

static void set_ident(probe_t *p, uint8_t profile)
{
    static const char *const names[] = { "default", "android", "ios" };
    capdec_ident_preset(names[profile], build_kinds(), &p->ident);
    p->ident_set = profile != CAPDEC_ID_DEFAULT;
}

/* Back to normal: own identity, normal endpoints, a normal link; then free everything. */
static void restore(probe_t *p)
{
    ESP_LOGI(TAG, "restoring the normal endpoints and identity");
    p->ident_set = false;
    p->have_set = false;
    p->have_rate = false;
    post_wait(BT_PROBE_OP_IDENT);
    uint32_t reg0 = p->reg_gen;
    p->active = false;
    bt_source_probe_post(BT_PROBE_OP_RECONNECT);
    int64_t t0 = now_ms();
    while (p->reg_gen == reg0 && now_ms() - t0 < LINK_WAIT_MS) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (p->reg_gen == reg0) {
        /* The registered endpoints may still point into this block: keep it (inactive) until a later "probe off". */
        ESP_LOGW(TAG, "normal endpoints not registered yet (they are at the next attempt); probe memory kept");
        return;
    }
    s_pr = NULL;
    vTaskDelay(pdMS_TO_TICKS(500));   /* hooks that read the pointer before have returned */
    heap_caps_free(p->table);
    heap_caps_free(p);
    ESP_LOGI(TAG, "probe off");
}

static void sweep(probe_t *p)
{
    capdec_pass_t plan[PASSES_MAX];
    unsigned np = capdec_plan(build_kinds(), plan, PASSES_MAX);
    if (p->table == NULL) {
        p->table = heap_caps_calloc(PASSES_MAX, sizeof(cap_pass_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (p->table == NULL) {
        ESP_LOGE(TAG, "no memory for the table");
        return;
    }
    p->n = 0;
    ESP_LOGI(TAG, "sweep: %u passes; audio is off until it ends", np);
    uint8_t ident = 0xff;
    for (unsigned i = 0; i < np && !p->abort; i++) {
        if (plan[i].ident != ident) {
            ident = plan[i].ident;
            set_ident(p, ident);
            post_wait(BT_PROBE_OP_IDENT);
        }
        p->have_rate = true;
        p->rate = plan[i].rate_hz;
        p->have_set = true;
        memcpy(p->set, plan[i].set, sizeof(p->set));
        cap_pass_t *r = &p->table[p->n];
        uint8_t o = one_link(p, r);
        p->n++;
        print_row(p->n - 1, r);
        if (o == OUT_ABORT) {
            break;
        }
        if (o == OUT_NO_LINK && i == 0) {
            ESP_LOGW(TAG, "no link to the speaker: is it on? sweep stopped");
            break;
        }
    }
    /* The table, then the raw elements of the first listing and of every other one. */
    ESP_LOGI(TAG, "=== sweep table: pass, identity, base rate, our endpoints, speaker's endpoints (seid:codec, "
                  "* usable at the rate, (u) in use), kept by the stack, configuration of the link, our ranking's "
                  "codec ===");
    for (unsigned i = 0; i < p->n; i++) {
        print_row(i, &p->table[i]);
    }
    unsigned distinct = 0;
    for (unsigned i = 0; i < p->n; i++) {
        if (p->table[i].outcome != OUT_OK) {
            continue;
        }
        bool seen = false;
        for (unsigned j = 0; j < i && !seen; j++) {
            seen = p->table[j].outcome == OUT_OK && same_listing(&p->table[j], &p->table[i]);
        }
        if (!seen) {
            distinct++;
            ESP_LOGI(TAG, "=== listing %u (first in pass %u) ===", distinct, i + 1);
            print_raw(&p->table[i]);
        }
    }
    uint8_t any = 0;
    for (unsigned i = 0; i < p->n; i++) {
        for (unsigned k = 0; k < p->table[i].nsep; k++) {
            const cap_sep_t *s = &p->table[i].sep[k];
            if (s->got && s->err == 0) {
                any |= (uint8_t)(1u << (capdec_kind(s->ci, s->ci_len) & 7));
            }
        }
    }
    ESP_LOGI(TAG, "=== %u pass(es), %u distinct listing(s); codecs listed at all: %s%s%s%s%s%s ===", p->n, distinct,
             (any & CAPDEC_BIT(CAPDEC_SBC)) ? "SBC " : "", (any & CAPDEC_BIT(CAPDEC_AAC)) ? "AAC " : "",
             (any & CAPDEC_BIT(CAPDEC_APTX)) ? "aptX " : "", (any & CAPDEC_BIT(CAPDEC_APTX_HD)) ? "aptX-HD " : "",
             (any & CAPDEC_BIT(CAPDEC_LDAC)) ? "LDAC " : "", (any & 0xe0) ? "other " : "");
}

static void worker(void *arg)
{
    int job = (int)(intptr_t)arg;
    probe_t *p = s_pr;
    if (p != NULL) {
        switch (job) {
        case JOB_DUMP: {
            cap_pass_t *r = &p->last;
            uint8_t o = one_link(p, r);
            p->have_last = true;
            print_raw(r);
            ESP_LOGI(TAG, "dump done%s", outcome_text(o));
            if (p->abort) {
                restore(p);
            }
            break;
        }
        case JOB_SHOW:
            if (p->have_last) {
                print_raw(&p->last);
            } else {
                ESP_LOGI(TAG, "nothing recorded yet (probe dump)");
            }
            break;
        case JOB_SWEEP:
            sweep(p);
            restore(p);
            break;
        case JOB_OFF:
            restore(p);
            break;
        default:
            break;
        }
    }
    s_busy = false;
    vTaskDeleteWithCaps(NULL);
}

/* --- console ------------------------------------------------------------------------------- */

static probe_t *ensure(void)
{
    if (s_pr == NULL) {
        probe_t *p = heap_caps_calloc(1, sizeof(probe_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (p == NULL) {
            return NULL;
        }
        capdec_ident_preset("default", build_kinds(), &p->ident);
        s_pr = p;
    }
    return s_pr;
}

static bool start(int job)
{
    s_busy = true;
    if (xTaskCreatePinnedToCoreWithCaps(worker, "probe", WORKER_STACK, (void *)(intptr_t)job, WORKER_PRIO, NULL, 1,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_busy = false;
        return false;
    }
    return true;
}

static void status(bt_source_probe_reply_t reply)
{
    probe_t *p = s_pr;
    if (p == NULL) {
        reply(true, "probe off%s", s_busy ? " (finishing)" : "");
        return;
    }
    char set[32], id[200];
    if (p->have_set) {
        capdec_set_text(p->set, set, sizeof(set));
    } else {
        snprintf(set, sizeof(set), "default");
    }
    capdec_ident_text(&p->ident, id, sizeof(id));
    char rate[16];
    snprintf(rate, sizeof(rate), "%" PRIu32, p->rate);
    reply(true, "probe %s%s rate=%s seps=%s ident=%s", p->active ? "on" : "idle", s_busy ? " (working)" : "",
          p->have_rate ? rate : "default", set, p->ident_set ? id : "default");
}

int bt_source_probe_cmd(int argc, char **argv, bt_source_probe_reply_t reply)
{
    const char *sub = argc > 1 ? argv[1] : "status";
    static const char *usage =
        "usage: probe [status] | dump | show | sweep | off | rate 44100|48000|88200|96000|default | "
        "seps LIST|default (sbc,aac,aptx,aptxhd,ldac) | ident [default|android|ios] | ident set KEY=VALUE... "
        "(name cod eir flags di order)";
    if (strcmp(sub, "status") == 0) {
        status(reply);
        return 0;
    }
    if (strcmp(sub, "off") == 0) {
        probe_t *p = s_pr;
        if (s_busy) {
            if (p != NULL) {
                p->abort = true;
            }
            reply(true, "probe: stopping after the current step");
        } else if (p == NULL) {
            reply(true, "probe off");
        } else {
            reply(start(JOB_OFF), "probe: restoring");
        }
        return 0;
    }
    if (s_busy) {
        reply(false, "probe: busy (probe off stops it)");
        return 0;
    }
    if (strcmp(sub, "show") == 0) {
        reply(s_pr != NULL && start(JOB_SHOW), "probe show%s", s_pr == NULL ? ": nothing recorded" : "");
        return 0;
    }
    probe_t *p = ensure();
    if (p == NULL) {
        reply(false, "probe: no memory");
        return 0;
    }
    uint8_t have = build_kinds();
    if (strcmp(sub, "dump") == 0 && argc == 2) {
        p->active = true;
        reply(start(JOB_DUMP), "probe dump: reconnecting; the raw endpoint list follows in the log");
    } else if (strcmp(sub, "sweep") == 0 && argc == 2) {
        p->active = true;
        reply(start(JOB_SWEEP), "probe sweep started; the table follows in the log (several minutes, no audio)");
    } else if (strcmp(sub, "rate") == 0 && argc == 3) {
        char *end = NULL;
        unsigned long v = strtoul(argv[2], &end, 10);
        if (strcmp(argv[2], "default") == 0) {
            p->have_rate = false;
        } else if (end != argv[2] && *end == '\0' && (v == 44100 || v == 48000 || v == 88200 || v == 96000)) {
            p->have_rate = true;
            p->rate = (uint32_t)v;
        } else {
            reply(false, "%s", usage);
            return 0;
        }
        p->active = true;
        reply(true, "probe rate %s (next probe dump)", argv[2]);
    } else if (strcmp(sub, "seps") == 0 && argc == 3) {
        if (strcmp(argv[2], "default") == 0) {
            p->have_set = false;
        } else if (capdec_set_parse(argv[2], have, p->set)) {
            p->have_set = true;
        } else {
            reply(false, "probe seps: one to three of sbc,aac,aptx,aptxhd,ldac in this build");
            return 0;
        }
        char t[32];
        p->active = true;
        if (p->have_set) {
            capdec_set_text(p->set, t, sizeof(t));
        }
        reply(true, "probe seps %s (next probe dump)", p->have_set ? t : "default");
    } else if (strcmp(sub, "ident") == 0 && argc <= 3 && (argc == 2 || strcmp(argv[2], "set") != 0)) {
        if (argc == 3) {
            if (!capdec_ident_preset(argv[2], have, &p->ident)) {
                reply(false, "%s", usage);
                return 0;
            }
            p->ident_set = p->ident.profile != CAPDEC_ID_DEFAULT;
            p->active = true;
            bt_source_probe_post(BT_PROBE_OP_IDENT);
        }
        char t[200];
        capdec_ident_text(&p->ident, t, sizeof(t));
        reply(true, "probe ident %s%s", t, argc == 3 ? " (applied; seen by the speaker at the next link)" : "");
    } else if (strcmp(sub, "ident") == 0 && argc >= 4 && strcmp(argv[2], "set") == 0) {
        capdec_ident_t t = p->ident;
        for (int i = 3; i < argc; i++) {
            if (!capdec_ident_set(&t, argv[i], have)) {
                reply(false, "probe ident set: bad %s (name=TEXT cod=0xNNNNNN eir=name,uuid,txpwr,fec|none "
                             "flags=0xNN di=SRC:VENDOR:PRODUCT:VERSION|none order=LIST|default)",
                      argv[i]);
                return 0;
            }
        }
        p->ident = t;
        p->ident_set = true;
        p->active = true;
        bt_source_probe_post(BT_PROBE_OP_IDENT);
        char txt[200];
        capdec_ident_text(&p->ident, txt, sizeof(txt));
        reply(true, "probe ident %s (applied; seen by the speaker at the next link)", txt);
    } else {
        reply(false, "%s", usage);
    }
    return 0;
}
