/*
 * spk_drv_soundcore_boom: driver for the Soundcore Motion Boom speaker
 * (model A3118) and the Motion Boom Plus (model A3129), each by its own
 * service, and through a probe rule other models of the family that answer
 * in the same layout. "Marker, command, length"
 * frames with the 8-bit sum on an RFCOMM channel next to the audio link;
 * unlike other models of the family the state is read with 0x0601, not
 * 0x0101. Pure C, no ESP-IDF headers: the host tests build it as it is.
 * The format, its sources, the evidence for each field and what is not
 * known are in docs/SPEAKER_PROTOCOL.md, section "Driver soundcore-boom".
 *
 * Reads: the state reply (battery and charging, volume, equaliser preset
 * and custom curve, firmware, serial). Writes: volume, equaliser preset
 * and custom curve; each is confirmed by reading the state back. The
 * models of the table share one layout; a model with another layout gets
 * its own table and rule.
 */

#include <stdio.h>
#include <string.h>

#include "../spk_driver.h"
#include "../spk_frame_mcl.h"
#include "../spk_util.h"

#define CMD_STATE        0x0601u   /* the state reply; these models do not answer 0x0101 */
#define CMD_SET_EQ       0x8201u   /* preset id and nine band octets */
#define CMD_SET_VOLUME   0x8801u   /* one octet: 0..VOLUME_MAX */
#define CMD_NOTIFY_VOL   0x0901u   /* unrequested: one octet, the volume after a button press */

#define BATTERY_STEPS   5u      /* one step is 20 % */
#define VOLUME_MAX      31
#define FW_LEN          5u      /* "NN.NN" */
#define SERIAL_LEN      16u

/* The state reply, offsets into the payload. */
#define ST_BATTERY      0u
#define ST_CHARGING     1u
#define ST_BASS         2u      /* bass boost on (1) or off (0); not a capability */
#define ST_EQ_PRESET    3u
#define ST_EQ_CURVE     4u      /* EQ_BANDS octets: the custom curve, also while a preset is selected */
#define ST_UNKNOWN      13u
#define ST_VOLUME       14u
#define ST_PROMPTS      15u     /* voice prompts; not a capability */
#define ST_POWER_OFF    16u     /* auto power-off choice; not a capability */
#define ST_FIRMWARE     17u
#define ST_SERIAL       22u
#define ST_LEN          38u

#define EQ_BANDS        9u
#define EQ_RAW_FLAT     80      /* the octet of 0 dB; one step is 0.1 dB */
#define EQ_RAW_MAX      160     /* +8.0 dB */
#define EQ_CUSTOM       0xFE    /* the preset id of the custom curve */
#define EQ_PRESET_MAX   3

/* The driver's notes (spk_state_t.note): the custom curve as last read, for selecting it again. */
#define NOTE_FLAGS      0u
#define NOTE_F_CURVE    0x01u
#define NOTE_CURVE      1u      /* EQ_BANDS octets */

_Static_assert(NOTE_CURVE + EQ_BANDS <= SPK_NOTE_MAX, "the notes fit");

/* Control services: the vendor's base UUID with the model number plus 0x10000 in its last field,
 * network order. Both models also offer a second service (...7c...) that the vendor's app does not use. */
static const uint8_t k_uuid_a3118_be[16] = {
    0x0c, 0xf1, 0x2d, 0x31, 0xfa, 0xc3, 0x45, 0x53,
    0xbd, 0x80, 0xd6, 0x83, 0x2e, 0x7b, 0x31, 0x18,
};

static const uint8_t k_uuid_a3129_be[16] = {
    0x0c, 0xf1, 0x2d, 0x31, 0xfa, 0xc3, 0x45, 0x53,
    0xbd, 0x80, 0xd6, 0x83, 0x2e, 0x7b, 0x31, 0x29,
};

/* The family's control services: the same base, any model in the last five hex digits. */
static const uint8_t k_family_mask_be[16] = {
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xf0, 0x00, 0x00,
};

static const uint16_t k_eq_band_hz[EQ_BANDS] = { 80, 150, 300, 600, 1200, 2500, 5000, 9000, 13000 };

static const spk_mcl_params_t k_params = {
    .tx_marker = { 0x08, 0xEE, 0x00, 0x00, 0x00 },
    .rx_marker = { 0x09, 0xFF, 0x00, 0x00, 0x01 },
    .csum = SPK_CSUM_SUM8,
};

#define STATE_CAPS                                                                                  \
    (SPK_CAP_BIT(SPK_CAP_FIRMWARE) | SPK_CAP_BIT(SPK_CAP_SERIAL) | SPK_CAP_BIT(SPK_CAP_BATTERY) | \
     SPK_CAP_BIT(SPK_CAP_VOLUME) | SPK_CAP_BIT(SPK_CAP_EQ_PRESET) | SPK_CAP_BIT(SPK_CAP_EQ_CURVE))

static const spk_choice_t k_presets[] = {
    { 0, "signature" },
    { 1, "voice" },
    { 2, "treble-boost" },
    { 3, "balanced" },
    { EQ_CUSTOM, "custom" },
};

#if SPK_WRITE
static const spk_setting_t k_set_volume = {
    .cap = SPK_CAP_VOLUME, .kind = SPK_SET_KIND_INT, .min = 0, .max = VOLUME_MAX, .step = 1, .unit = "step",
};

static const spk_setting_t k_set_preset = {
    .cap = SPK_CAP_EQ_PRESET, .kind = SPK_SET_KIND_CHOICE,
    .choices = k_presets, .n_choices = sizeof(k_presets) / sizeof(k_presets[0]),
};

static const spk_setting_t k_set_curve = {
    .cap = SPK_CAP_EQ_CURVE, .kind = SPK_SET_KIND_BANDS,
    .min = -EQ_RAW_FLAT, .max = EQ_RAW_MAX - EQ_RAW_FLAT, .step = 1,
    .band_hz = k_eq_band_hz, .n_bands = EQ_BANDS,
};

static size_t encode_volume(const spk_request_t *rq, const spk_setval_t *v, const uint8_t *note, uint8_t *out,
                            size_t cap)
{
    (void)note;
    if (cap < 1 || !spk_setting_check(rq->setting, v)) {
        return 0;
    }
    out[0] = (uint8_t)v->v[0];
    return 1;
}

/* A built-in preset is sent with nine zero octets (the speaker applies its own curve); the custom
 * preset with the custom curve as last read, which the speaker keeps while a preset is selected. */
static size_t encode_preset(const spk_request_t *rq, const spk_setval_t *v, const uint8_t *note, uint8_t *out,
                            size_t cap)
{
    if (cap < 1 + EQ_BANDS || !spk_setting_check(rq->setting, v)) {
        return 0;
    }
    out[0] = (uint8_t)v->v[0];
    if (v->v[0] == EQ_CUSTOM) {
        if (note == NULL || !(note[NOTE_FLAGS] & NOTE_F_CURVE)) {
            return 0;
        }
        memcpy(&out[1], &note[NOTE_CURVE], EQ_BANDS);
    } else {
        memset(&out[1], 0, EQ_BANDS);
    }
    return 1 + EQ_BANDS;
}

/* The custom preset with the given curve: per band the gain in tenths of a dB plus 80. */
static size_t encode_curve(const spk_request_t *rq, const spk_setval_t *v, const uint8_t *note, uint8_t *out,
                           size_t cap)
{
    (void)note;
    if (cap < 1 + EQ_BANDS || !spk_setting_check(rq->setting, v) || v->n != EQ_BANDS) {
        return 0;
    }
    out[0] = EQ_CUSTOM;
    for (unsigned i = 0; i < EQ_BANDS; i++) {
        const int raw = v->v[i] + EQ_RAW_FLAT;
        if (raw < 0 || raw > EQ_RAW_MAX) {
            return 0;
        }
        out[1 + i] = (uint8_t)raw;
    }
    return 1 + EQ_BANDS;
}
#endif

/* Power-off (0x8901), bass boost, voice prompts and auto power-off are deliberately not listed. */
static const spk_request_t k_requests[] = {
    { .op = CMD_STATE, .dir = SPK_REQ_READ, .caps = STATE_CAPS, .label = "state" },
#if SPK_WRITE
    { .op = CMD_SET_VOLUME, .dir = SPK_REQ_WRITE, .caps = SPK_CAP_BIT(SPK_CAP_VOLUME), .label = "set volume",
      .setting = &k_set_volume, .encode = encode_volume, .confirm_op = CMD_STATE },
    { .op = CMD_SET_EQ, .dir = SPK_REQ_WRITE, .caps = SPK_CAP_BIT(SPK_CAP_EQ_PRESET), .label = "set eq preset",
      .setting = &k_set_preset, .encode = encode_preset, .confirm_op = CMD_STATE },
    { .op = CMD_SET_EQ, .dir = SPK_REQ_WRITE, .caps = SPK_CAP_BIT(SPK_CAP_EQ_CURVE), .label = "set eq curve",
      .setting = &k_set_curve, .encode = encode_curve, .confirm_op = CMD_STATE },
#endif
};

/* The Motion Boom and the Motion Boom Plus by their own services. Any other service of the family
 * only as a candidate: chosen when the reply to the state read is in this layout. */
static const spk_match_t k_match[] = {
    { .model = "Motion Boom", .service_uuid_be = k_uuid_a3118_be },
    { .model = "Motion Boom Plus", .service_uuid_be = k_uuid_a3129_be },
    { .model = "Boom (family)", .service_uuid_be = k_uuid_a3118_be,
      .uuid_mask_be = k_family_mask_be, .probe = true },
};

typedef struct {
    char fw[FW_LEN + 1];
    char serial[SERIAL_LEN + 1];
    size_t extra_len;
} state_t;

static bool is_version(const uint8_t *p)
{
    for (unsigned i = 0; i < FW_LEN; i++) {
        const bool ok = i == 2 ? p[i] == '.' : (p[i] >= '0' && p[i] <= '9');
        if (!ok) {
            return false;
        }
    }
    return true;
}

static bool is_text(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (p[i] < 0x20 || p[i] > 0x7E) {
            return false;
        }
    }
    return true;
}

static void copy_text(char *dst, const uint8_t *src, size_t n)
{
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* The layout holds when the reply is long enough and the version and serial are text where expected. */
static bool decode_layout(const uint8_t *p, size_t len, state_t *out)
{
    if (p == NULL || len < ST_LEN || !is_version(&p[ST_FIRMWARE]) || !is_text(&p[ST_SERIAL], SERIAL_LEN)) {
        return false;
    }
    copy_text(out->fw, &p[ST_FIRMWARE], FW_LEN);
    copy_text(out->serial, &p[ST_SERIAL], SERIAL_LEN);
    out->extra_len = len - ST_LEN;
    return true;
}

static void set_text(spk_state_t *st, spk_cap_t c, const char *t)
{
    st->v[c].kind = SPK_VAL_TEXT;
    st->v[c].n = 0;
    snprintf(st->v[c].text, sizeof(st->v[c].text), "%s", t);
    st->valid |= SPK_CAP_BIT(c);
}

static void set_int(spk_state_t *st, spk_cap_t c, int v, int min, int max)
{
    st->v[c].kind = SPK_VAL_INT;
    st->v[c].n = 1;
    st->v[c].i.v = (int16_t)v;
    st->v[c].i.min = (int16_t)min;
    st->v[c].i.max = (int16_t)max;
    st->valid |= SPK_CAP_BIT(c);
}

static bool curve_ok(const uint8_t *p)
{
    for (unsigned i = 0; i < EQ_BANDS; i++) {
        if (p[i] > EQ_RAW_MAX) {
            return false;
        }
    }
    return true;
}

static bool decode_state(const spk_frame_t *f, spk_state_t *st)
{
    state_t s;
    if (!decode_layout(f->payload, f->payload_len, &s)) {
        return false;
    }
    const uint8_t *p = f->payload;
    st->valid &= ~STATE_CAPS;
    set_text(st, SPK_CAP_FIRMWARE, s.fw);
    set_text(st, SPK_CAP_SERIAL, s.serial);
    if (p[ST_BATTERY] <= BATTERY_STEPS) {
        spk_value_t *b = &st->v[SPK_CAP_BATTERY];
        memset(b, 0, sizeof(*b));
        const spk_charging_t chg = p[ST_CHARGING] == 1 ? SPK_CHG_YES : p[ST_CHARGING] == 0 ? SPK_CHG_NO
                                                                                           : SPK_CHG_UNKNOWN;
        spk_cells_put(b, SPK_CELL_MAIN, p[ST_BATTERY] * (100 / BATTERY_STEPS), chg);
        st->valid |= SPK_CAP_BIT(SPK_CAP_BATTERY);
    }
    if (p[ST_VOLUME] <= VOLUME_MAX) {
        set_int(st, SPK_CAP_VOLUME, p[ST_VOLUME], 0, VOLUME_MAX);
    }
    if (p[ST_EQ_PRESET] <= EQ_PRESET_MAX || p[ST_EQ_PRESET] == EQ_CUSTOM) {
        set_int(st, SPK_CAP_EQ_PRESET, p[ST_EQ_PRESET], 0, EQ_CUSTOM);
    }
    memset(st->note, 0, sizeof(st->note));
    if (curve_ok(&p[ST_EQ_CURVE])) {
        spk_value_t *c = &st->v[SPK_CAP_EQ_CURVE];
        c->kind = SPK_VAL_LIST;
        c->n = EQ_BANDS;
        for (unsigned i = 0; i < EQ_BANDS; i++) {
            c->list[i] = (int16_t)((int)p[ST_EQ_CURVE + i] - EQ_RAW_FLAT);
        }
        st->valid |= SPK_CAP_BIT(SPK_CAP_EQ_CURVE);
        st->note[NOTE_FLAGS] = NOTE_F_CURVE;
        memcpy(&st->note[NOTE_CURVE], &p[ST_EQ_CURVE], EQ_BANDS);
    }
    return true;
}

static size_t build(const spk_request_t *rq, const uint8_t *payload, size_t plen, uint8_t *out, size_t cap)
{
    return spk_mcl_build(&k_params, rq->op, payload, plen, out, cap);
}

static spk_parse_t next(spk_rx_t *rx, spk_frame_t *f, uint8_t *out, size_t cap)
{
    return spk_mcl_rx_next(rx, &k_params, f, out, cap);
}

static bool is_reply(const spk_request_t *rq, const spk_frame_t *f)
{
    return f->id == rq->op;
}

static bool decode(const spk_frame_t *f, spk_state_t *st)
{
    if (f->id == CMD_STATE) {
        return decode_state(f, st);
    }
    if (f->id == CMD_NOTIFY_VOL && f->payload_len == 1 && f->payload[0] <= VOLUME_MAX) {
        set_int(st, SPK_CAP_VOLUME, f->payload[0], 0, VOLUME_MAX);
        return true;
    }
    return false;
}

static const char *value_name(spk_cap_t cap, int v)
{
    if (cap != SPK_CAP_EQ_PRESET) {
        return NULL;
    }
    for (size_t i = 0; i < sizeof(k_presets) / sizeof(k_presets[0]); i++) {
        if (k_presets[i].id == v) {
            return k_presets[i].name;
        }
    }
    return NULL;
}

static bool recognise(const spk_frame_t *f)
{
    state_t s;
    return f != NULL && f->id == CMD_STATE && decode_layout(f->payload, f->payload_len, &s);
}

static size_t explain(const spk_frame_t *f, char *out, size_t cap)
{
    if (cap == 0) {
        return 0;
    }
    out[0] = '\0';
    int n = 0;
    state_t s;
    if (f->id == CMD_STATE) {
        if (!decode_layout(f->payload, f->payload_len, &s)) {
            n = snprintf(out, cap, "%u octets, not in the known layout", (unsigned)f->payload_len);
        } else {
            const uint8_t *p = f->payload;
            n = snprintf(out, cap, "bass boost %u, voice prompts %u, auto power-off choice %u, unknown %02X",
                         p[ST_BASS], p[ST_PROMPTS], p[ST_POWER_OFF], p[ST_UNKNOWN]);
            if (s.extra_len && n > 0 && (size_t)n < cap) {
                n += snprintf(out + n, cap - n, "; %u octet%s after the known layout:", (unsigned)s.extra_len,
                              s.extra_len == 1 ? "" : "s");
                for (size_t i = ST_LEN; i < f->payload_len && n > 0 && (size_t)n < cap; i++) {
                    n += snprintf(out + n, cap - n, " %02x", p[i]);
                }
            }
        }
    } else if ((f->id == CMD_SET_EQ || f->id == CMD_SET_VOLUME) && f->payload_len == 0) {
        n = snprintf(out, cap, "write acknowledged");
    }
    return n > 0 ? strlen(out) : 0;
}

const spk_driver_t spk_drv_soundcore_boom = {
    .name = "soundcore-boom",
    .match = k_match,
    .n_match = sizeof(k_match) / sizeof(k_match[0]),
    .requests = k_requests,
    .n_requests = sizeof(k_requests) / sizeof(k_requests[0]),
    .transport = SPK_TR_RFCOMM,
    .service_uuid_be = k_uuid_a3118_be,
    .eq_band_hz = k_eq_band_hz,
    .eq_bands = EQ_BANDS,
    .build = build,
    .next = next,
    .is_reply = is_reply,
    .decode = decode,
    .value_name = value_name,
    .explain = explain,
    .probe_op = CMD_STATE,
    .recognise = recognise,
};
