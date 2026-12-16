/*
 * spk_drv_soundcore_earbuds: driver for the Soundcore Liberty 4 NC earbuds
 * (model A3947) and, through a probe rule, other earbuds of the family
 * whose state reply has the same opening fields. "Marker, command, length"
 * frames with the 8-bit sum on an RFCOMM channel next to the audio link.
 * Pure C, no ESP-IDF headers: the host tests build it as it is. The format,
 * its sources, the evidence for each field and what is not known are in
 * docs/SPEAKER_PROTOCOL.md, section "Driver soundcore-earbuds".
 *
 * Reads: the state reply (battery and charging of each earbud and the
 * case, both firmware versions, serial, equaliser preset and curve, noise
 * control) and the LDAC state. Writes: the LDAC switch (the earbuds
 * acknowledge it, then restart; refused while dual connections are on)
 * and the noise-control mode. Unrequested battery (0x0301) and charging
 * (0x0401) reports are decoded into the battery cells as well.
 */

#include <stdio.h>
#include <string.h>

#include "../spk_driver.h"
#include "../spk_frame_mcl.h"
#include "../spk_util.h"

#define CMD_STATE           0x0101u   /* the state reply */
#define CMD_LDAC_STATE      0x7F01u   /* one octet: LDAC off (0) or on (1) */
#define CMD_SET_LDAC        0xFF01u   /* one octet; acknowledged with an empty frame, then a restart */
#define CMD_SET_SOUND_MODES 0x8106u   /* the seven sound-mode octets of the state reply */
#define CMD_NOTIFY_BATTERY  0x0301u   /* unrequested: left, right[, case] */
#define CMD_NOTIFY_CHARGING 0x0401u   /* unrequested: left, right in the case (0/1) */

#define BATTERY_STEPS   5u      /* one step is 20 % */
#define FW_LEN          5u      /* "NN.NN" */
#define SERIAL_LEN      16u
#define DEVINFO_TAIL    (2u * FW_LEN + SERIAL_LEN)   /* from the first firmware version on */

/* The full state reply of this model (versions from octet 6), offsets into the payload. */
#define ST_CHARGING_L   4u
#define ST_CHARGING_R   5u
#define ST_EQ_PRESET    37u     /* 16 bits, little-endian; EQ_CUSTOM_ID: the custom curve */
#define ST_EQ_CURVE     39u     /* 10 octets per side, the first side here; 0xFF first: absent */
#define ST_HEAR_ID      60u     /* non-zero: a personal curve is in effect instead */
#define ST_SOUND_MODES  126u    /* 7 octets: mode, strengths, transparency, cancelling mode, wind, ... */
#define ST_CASE_BATTERY 139u
#define ST_DUAL_CONN    147u    /* dual connections on (1) or off (0) */
#define ST_FULL_LEN     158u

#define SOUND_MODES_LEN 7u
#define EQ_BANDS        8u      /* the bands shown; each side carries ten octets */
#define EQ_RAW_FLAT     120u    /* the octet of 0 dB; one step is 0.1 dB */
#define EQ_CUSTOM_ID    0xFEFEu
#define EQ_CUSTOM_VALUE 255     /* how the custom preset is reported */
#define EQ_PRESET_MAX   21      /* highest built-in preset id */

/* The driver's notes (spk_state_t.note). */
#define NOTE_FLAGS      0u
#define NOTE_F_MODES    0x01u   /* the sound-mode octets are noted */
#define NOTE_F_DUAL     0x02u   /* the dual-connection state is noted */
#define NOTE_DUAL       1u
#define NOTE_MODES      2u      /* SOUND_MODES_LEN octets */

_Static_assert(NOTE_MODES + SOUND_MODES_LEN <= SPK_NOTE_MAX, "the notes fit");

/* Control service of the Liberty 4 NC (model A3947): the vendor's base UUID
 * with the model number plus 0x10000 in its last field, network order. */
static const uint8_t k_ctrl_uuid_be[16] = {
    0x0c, 0xf1, 0x2d, 0x31, 0xfa, 0xc3, 0x45, 0x53,
    0xbd, 0x80, 0xd6, 0x83, 0x2e, 0x7b, 0x39, 0x47,
};

/* The family's control services: the same base, any model in the last five hex digits. */
static const uint8_t k_family_mask_be[16] = {
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xf0, 0x00, 0x00,
};

static const uint16_t k_eq_band_hz[EQ_BANDS] = { 100, 200, 400, 800, 1600, 3200, 6400, 12800 };

static const spk_mcl_params_t k_params = {
    .tx_marker = { 0x08, 0xEE, 0x00, 0x00, 0x00 },
    .rx_marker = { 0x09, 0xFF, 0x00, 0x00, 0x01 },
    .csum = SPK_CSUM_SUM8,
};

#define STATE_CAPS                                                                                   \
    (SPK_CAP_BIT(SPK_CAP_FIRMWARE) | SPK_CAP_BIT(SPK_CAP_FIRMWARE2) | SPK_CAP_BIT(SPK_CAP_SERIAL) | \
     SPK_CAP_BIT(SPK_CAP_BATTERY) | SPK_CAP_BIT(SPK_CAP_EQ_PRESET) | SPK_CAP_BIT(SPK_CAP_EQ_CURVE) | \
     SPK_CAP_BIT(SPK_CAP_NOISE_MODE))

static const spk_choice_t k_ldac_choices[] = { { 0, "off" }, { 1, "LDAC" } };
static const spk_choice_t k_noise_choices[] = { { 0, "cancelling" }, { 1, "transparency" }, { 2, "normal" } };

#if SPK_WRITE
static const spk_setting_t k_set_ldac = {
    .cap = SPK_CAP_HQ_CODEC, .kind = SPK_SET_KIND_CHOICE,
    .flags = SPK_SET_F_RESTARTS | SPK_SET_F_CODECS | SPK_SET_F_ACK_RESTARTS,
    .choices = k_ldac_choices, .n_choices = 2,
};

static const spk_setting_t k_set_noise = {
    .cap = SPK_CAP_NOISE_MODE, .kind = SPK_SET_KIND_CHOICE,
    .choices = k_noise_choices, .n_choices = 3,
};

/* One octet: 0 off, 1 on. */
static size_t encode_ldac(const spk_request_t *rq, const spk_setval_t *v, const uint8_t *note, uint8_t *out,
                          size_t cap)
{
    (void)note;
    if (cap < 1 || !spk_setting_check(rq->setting, v)) {
        return 0;
    }
    out[0] = (uint8_t)v->v[0];
    return 1;
}

/* LDAC and dual connections exclude each other on this model: no LDAC while dual connections are on. */
static const char *ldac_blocked(const spk_request_t *rq, const spk_setval_t *v, const uint8_t *note)
{
    (void)rq;
    if (v->n != 1 || v->v[0] != 1) {
        return NULL;
    }
    if (note == NULL || !(note[NOTE_FLAGS] & NOTE_F_DUAL)) {
        return "the earbuds' dual-connection state could not be read";
    }
    return note[NOTE_DUAL] ? "dual connections are on, and these earbuds offer LDAC only without them; "
                             "turn dual connections off in the vendor's app first"
                           : NULL;
}

/* The seven sound-mode octets as last read, with the mode replaced. */
static size_t encode_noise(const spk_request_t *rq, const spk_setval_t *v, const uint8_t *note, uint8_t *out,
                           size_t cap)
{
    if (cap < SOUND_MODES_LEN || note == NULL || !(note[NOTE_FLAGS] & NOTE_F_MODES) ||
        !spk_setting_check(rq->setting, v)) {
        return 0;
    }
    memcpy(out, &note[NOTE_MODES], SOUND_MODES_LEN);
    out[0] = (uint8_t)v->v[0];
    return SOUND_MODES_LEN;
}
#endif

/* Power-off, pairing, connection, reset, fit-test and find-device codes are deliberately not listed. */
static const spk_request_t k_requests[] = {
    { .op = CMD_STATE, .dir = SPK_REQ_READ, .caps = STATE_CAPS, .label = "state" },
    { .op = CMD_LDAC_STATE, .dir = SPK_REQ_READ, .caps = SPK_CAP_BIT(SPK_CAP_HQ_CODEC), .label = "ldac state" },
#if SPK_WRITE
    { .op = CMD_SET_LDAC, .dir = SPK_REQ_WRITE, .caps = SPK_CAP_BIT(SPK_CAP_HQ_CODEC), .label = "set ldac",
      .setting = &k_set_ldac, .encode = encode_ldac, .confirm_op = CMD_LDAC_STATE, .blocked = ldac_blocked,
      .guard_op = CMD_STATE },
    { .op = CMD_SET_SOUND_MODES, .dir = SPK_REQ_WRITE, .caps = SPK_CAP_BIT(SPK_CAP_NOISE_MODE),
      .label = "set noise control", .setting = &k_set_noise, .encode = encode_noise, .confirm_op = CMD_STATE },
#endif
};

/* The model's own service first; then any service of the family, confirmed by the state reply. */
static const spk_match_t k_match[] = {
    { .model = "Liberty 4 NC", .service_uuid_be = k_ctrl_uuid_be },
    { .model = "earbuds (family)", .service_uuid_be = k_ctrl_uuid_be, .uuid_mask_be = k_family_mask_be,
      .probe = true },
};

typedef struct {
    uint8_t unknown[6];       /* octets 0, 1 (and 4, 5 in the layout without the full reply) */
    uint8_t n_unknown;
    uint8_t left_raw, right_raw;   /* steps of 20 % (0..5) */
    unsigned fw_off;          /* 4 or 6 */
    bool full;                /* the full reply of this model */
    char fw1[FW_LEN + 1], fw2[FW_LEN + 1];
    char serial[SERIAL_LEN + 1];
    size_t extra_len;         /* octets after the known layout */
} device_info_t;

/* "NN.NN" */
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

static void copy_text(char *dst, size_t dst_size, const uint8_t *src, size_t n)
{
    size_t i = 0;
    for (; i < n && i + 1 < dst_size && src[i] != 0; i++) {
        uint8_t c = src[i];
        dst[i] = (c >= 0x20 && c < 0x7F) ? (char)c : '?';
    }
    dst[i] = '\0';
}

/*
 * The versions from octet 4 or from octet 6, whichever holds two of them
 * (4 first). This model sends them from octet 6, after the two charging
 * octets, in a reply of at least ST_FULL_LEN octets: the full layout.
 */
static bool decode_device_info(const uint8_t *p, size_t len, device_info_t *out)
{
    static const unsigned k_offsets[] = { 4, 6 };
    if (p == NULL) {
        return false;
    }
    for (unsigned k = 0; k < sizeof(k_offsets) / sizeof(k_offsets[0]); k++) {
        const unsigned off = k_offsets[k];
        if (len < off + DEVINFO_TAIL || !is_version(&p[off]) || !is_version(&p[off + FW_LEN])) {
            continue;
        }
        memset(out, 0, sizeof(*out));
        out->fw_off = off;
        out->full = off == 6 && len >= ST_FULL_LEN;
        out->left_raw = p[2];
        out->right_raw = p[3];
        out->unknown[out->n_unknown++] = p[0];
        out->unknown[out->n_unknown++] = p[1];
        for (unsigned i = 4; i < off && !out->full; i++) {
            out->unknown[out->n_unknown++] = p[i];
        }
        copy_text(out->fw1, sizeof(out->fw1), &p[off], FW_LEN);
        copy_text(out->fw2, sizeof(out->fw2), &p[off + FW_LEN], FW_LEN);
        copy_text(out->serial, sizeof(out->serial), &p[off + 2 * FW_LEN], SERIAL_LEN);
        const size_t known = out->full ? ST_FULL_LEN : off + DEVINFO_TAIL;
        out->extra_len = len - known;
        return true;
    }
    return false;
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

/* A cell from a raw step, keeping what is known of its charging; an invalid step leaves the cell out. */
static void put_cell(spk_value_t *v, spk_cell_t cell, uint8_t raw, uint8_t charging)
{
    if (raw <= BATTERY_STEPS) {
        spk_cells_put(v, cell, raw * (100 / BATTERY_STEPS), (spk_charging_t)charging);
    }
}

static uint8_t charging_of(spk_value_t *v, bool valid, spk_cell_t cell)
{
    const spk_battery_cell_t *e = valid ? spk_cells_find(v, cell) : NULL;
    return e ? e->charging : SPK_CHG_UNKNOWN;
}

static uint8_t charging_octet(uint8_t b)
{
    return b == 1 ? SPK_CHG_YES : b == 0 ? SPK_CHG_NO : SPK_CHG_UNKNOWN;
}

/* The equaliser, the noise control and the notes of the full reply. */
static void decode_full(const uint8_t *p, spk_state_t *st)
{
    const unsigned preset = p[ST_EQ_PRESET] | (unsigned)p[ST_EQ_PRESET + 1] << 8;
    if (preset == EQ_CUSTOM_ID) {
        set_int(st, SPK_CAP_EQ_PRESET, EQ_CUSTOM_VALUE, 0, EQ_CUSTOM_VALUE);
    } else if (preset <= EQ_PRESET_MAX) {
        set_int(st, SPK_CAP_EQ_PRESET, (int)preset, 0, EQ_CUSTOM_VALUE);
    }
    if (p[ST_EQ_CURVE] != 0xFF) {
        spk_value_t *c = &st->v[SPK_CAP_EQ_CURVE];
        c->kind = SPK_VAL_LIST;
        c->n = EQ_BANDS;
        for (unsigned i = 0; i < EQ_BANDS; i++) {
            c->list[i] = (int16_t)((int)p[ST_EQ_CURVE + i] - (int)EQ_RAW_FLAT);
        }
        st->valid |= SPK_CAP_BIT(SPK_CAP_EQ_CURVE);
    }
    const uint8_t mode = p[ST_SOUND_MODES];
    if (mode <= 2) {
        set_int(st, SPK_CAP_NOISE_MODE, mode, 0, 2);
    }
    memset(st->note, 0, sizeof(st->note));
    memcpy(&st->note[NOTE_MODES], &p[ST_SOUND_MODES], SOUND_MODES_LEN);
    st->note[NOTE_FLAGS] = mode <= 2 ? NOTE_F_MODES : 0;
    if (p[ST_DUAL_CONN] <= 1) {
        st->note[NOTE_FLAGS] |= NOTE_F_DUAL;
        st->note[NOTE_DUAL] = p[ST_DUAL_CONN];
    }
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

static bool decode_state(const spk_frame_t *f, spk_state_t *st)
{
    spk_value_t *bat = &st->v[SPK_CAP_BATTERY];
    const bool bat_valid = (st->valid & SPK_CAP_BIT(SPK_CAP_BATTERY)) != 0;
    device_info_t di;
    if (!decode_device_info(f->payload, f->payload_len, &di)) {
        return false;
    }
    const uint8_t *p = f->payload;
    uint8_t chg_l = charging_of(bat, bat_valid, SPK_CELL_LEFT);
    uint8_t chg_r = charging_of(bat, bat_valid, SPK_CELL_RIGHT);
    const spk_battery_cell_t *c = bat_valid ? spk_cells_find(bat, SPK_CELL_CASE) : NULL;
    spk_battery_cell_t case_cell = c ? *c : (spk_battery_cell_t){ .cell = SPK_CELL_CASE, .percent = 0xFF };
    if (di.full) {
        chg_l = charging_octet(p[ST_CHARGING_L]);
        chg_r = charging_octet(p[ST_CHARGING_R]);
        case_cell.percent = p[ST_CASE_BATTERY] <= BATTERY_STEPS ? p[ST_CASE_BATTERY] * (100 / BATTERY_STEPS) : 0xFF;
    }
    st->valid &= ~STATE_CAPS;
    set_text(st, SPK_CAP_FIRMWARE, di.fw1);
    /* The second version follows the first directly; it is reported only when it differs. */
    if (strcmp(di.fw1, di.fw2) != 0) {
        set_text(st, SPK_CAP_FIRMWARE2, di.fw2);
    }
    set_text(st, SPK_CAP_SERIAL, di.serial);
    /* Without the full layout the case's level is not in this reply: kept from its last report. */
    memset(bat, 0, sizeof(*bat));
    put_cell(bat, SPK_CELL_LEFT, di.left_raw, chg_l);
    put_cell(bat, SPK_CELL_RIGHT, di.right_raw, chg_r);
    if (case_cell.percent <= 100) {
        spk_cells_put(bat, SPK_CELL_CASE, case_cell.percent, (spk_charging_t)case_cell.charging);
    }
    if (bat->n) {
        st->valid |= SPK_CAP_BIT(SPK_CAP_BATTERY);
    }
    if (di.full) {
        decode_full(p, st);
    }
    return true;
}

static bool decode(const spk_frame_t *f, spk_state_t *st)
{
    spk_value_t *bat = &st->v[SPK_CAP_BATTERY];
    const bool bat_valid = (st->valid & SPK_CAP_BIT(SPK_CAP_BATTERY)) != 0;
    if (f->id == CMD_STATE) {
        return decode_state(f, st);
    }
    if (f->id == CMD_LDAC_STATE) {
        if (f->payload_len != 1 || f->payload[0] > 1) {
            return false;
        }
        set_int(st, SPK_CAP_HQ_CODEC, f->payload[0], 0, 1);
        return true;
    }
    if (f->id == CMD_NOTIFY_BATTERY && f->payload_len >= 2) {
        const uint8_t chg_l = charging_of(bat, bat_valid, SPK_CELL_LEFT);
        const uint8_t chg_r = charging_of(bat, bat_valid, SPK_CELL_RIGHT);
        const uint8_t chg_c = charging_of(bat, bat_valid, SPK_CELL_CASE);
        memset(bat, 0, sizeof(*bat));
        put_cell(bat, SPK_CELL_LEFT, f->payload[0], chg_l);
        put_cell(bat, SPK_CELL_RIGHT, f->payload[1], chg_r);
        if (f->payload_len >= 3) {
            put_cell(bat, SPK_CELL_CASE, f->payload[2], chg_c);
        }
        if (bat->n) {
            st->valid |= SPK_CAP_BIT(SPK_CAP_BATTERY);
        } else {
            st->valid &= ~SPK_CAP_BIT(SPK_CAP_BATTERY);
        }
        return true;
    }
    if (f->id == CMD_NOTIFY_CHARGING && f->payload_len >= 2 && bat_valid) {
        static const spk_cell_t k_cells[2] = { SPK_CELL_LEFT, SPK_CELL_RIGHT };
        bool any = false;
        for (unsigned i = 0; i < 2; i++) {
            spk_battery_cell_t *e = spk_cells_find(bat, k_cells[i]);
            if (e != NULL && f->payload[i] <= 1) {
                e->charging = f->payload[i] ? SPK_CHG_YES : SPK_CHG_NO;
                any = true;
            }
        }
        return any;
    }
    return false;
}

static const char *value_name(spk_cap_t cap, int v)
{
    if (cap == SPK_CAP_EQ_PRESET && v == EQ_CUSTOM_VALUE) {
        return "custom";
    }
    const spk_choice_t *c = cap == SPK_CAP_HQ_CODEC ? k_ldac_choices : cap == SPK_CAP_NOISE_MODE ? k_noise_choices : NULL;
    const unsigned n = cap == SPK_CAP_HQ_CODEC ? 2 : 3;
    for (unsigned i = 0; c != NULL && i < n; i++) {
        if (c[i].id == v) {
            return c[i].name;
        }
    }
    return NULL;
}

static bool recognise(const spk_frame_t *f)
{
    device_info_t di;
    return f != NULL && f->id == CMD_STATE && decode_device_info(f->payload, f->payload_len, &di);
}

static size_t explain(const spk_frame_t *f, char *out, size_t cap)
{
    if (cap == 0) {
        return 0;
    }
    out[0] = '\0';
    int n = 0;
    if (f->id == CMD_STATE) {
        device_info_t di;
        if (!decode_device_info(f->payload, f->payload_len, &di)) {
            n = snprintf(out, cap, "%u octets in neither known layout (versions from octet 4 or 6)",
                         (unsigned)f->payload_len);
        } else {
            n = snprintf(out, cap, "%s layout, versions from octet %u; unknown octets:", di.full ? "full" : "short",
                         di.fw_off);
            for (unsigned i = 0; i < di.n_unknown && n > 0 && (size_t)n < cap; i++) {
                n += snprintf(out + n, cap - n, " %02x", di.unknown[i]);
            }
            if (di.full && n > 0 && (size_t)n < cap) {
                const uint8_t *p = f->payload;
                n += snprintf(out + n, cap - n, "; dual connections %u; personal curve %s; sound modes",
                              p[ST_DUAL_CONN], p[ST_HEAR_ID] ? "on" : "off");
                for (unsigned i = 0; i < SOUND_MODES_LEN && n > 0 && (size_t)n < cap; i++) {
                    n += snprintf(out + n, cap - n, " %02x", p[ST_SOUND_MODES + i]);
                }
            }
            /* The model's full reply carries one octet after the known layout; it is tolerated without a
             * note anywhere else and only named here. */
            if (di.extra_len && n > 0 && (size_t)n < cap) {
                n += snprintf(out + n, cap - n, "; %u octet%s after the known layout:", (unsigned)di.extra_len,
                              di.extra_len == 1 ? "" : "s");
                for (size_t i = f->payload_len - di.extra_len; i < f->payload_len && n > 0 && (size_t)n < cap; i++) {
                    n += snprintf(out + n, cap - n, " %02x", f->payload[i]);
                }
            }
        }
    } else if (f->id == CMD_SET_LDAC && f->payload_len == 0) {
        n = snprintf(out, cap, "LDAC switch acknowledged; the earbuds restart next");
    }
    return n > 0 ? strlen(out) : 0;
}

const spk_driver_t spk_drv_soundcore_earbuds = {
    .name = "soundcore-earbuds",
    .match = k_match,
    .n_match = sizeof(k_match) / sizeof(k_match[0]),
    .requests = k_requests,
    .n_requests = sizeof(k_requests) / sizeof(k_requests[0]),
    .transport = SPK_TR_RFCOMM,
    .service_uuid_be = k_ctrl_uuid_be,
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
