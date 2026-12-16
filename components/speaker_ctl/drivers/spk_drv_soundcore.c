/*
 * spk_drv_soundcore: driver for the Soundcore Motion+ control protocol
 * ("marker, command, length" frames on an RFCOMM channel next to the audio
 * link). Pure C, no ESP-IDF headers: the host tests build it as it is. The
 * format, its source and what is not known are in docs/SPEAKER_PROTOCOL.md,
 * section "Driver soundcore".
 *
 * Two driver objects share the tables: spk_drv_soundcore (no checksum, the
 * Motion+ layout; chosen by its match rule) and spk_drv_soundcore_sum (the
 * checksummed variant other models of the family use; never chosen
 * automatically, reached with the console's "drv" option). The variant has
 * the read rows only: other models of the family use other codes and
 * layouts for the same settings.
 *
 * Write rows (with SPK_WRITE): volume, EQ preset and custom EQ curve. Each
 * checks its value against its own setting description, and is confirmed
 * by reading the device information back.
 *
 * The LDAC switch is described by analogy with other devices of the family
 * and is not established for the Motion+: its state read is an optional
 * read, sent once per link, and the switch is offered only when that read
 * answers in the one-octet layout.
 */

#include <stdio.h>
#include <string.h>

#include "../spk_driver.h"
#include "../spk_frame_mcl.h"
#include "../spk_util.h"

#define CMD_DEVICE_INFO    0x0101u   /* battery, volume, firmware, serial, EQ preset and curve */
#define CMD_EXTENDED_INFO  0x0105u   /* layout unknown */
#define CMD_SET_VOLUME     0x8101u   /* 1 octet: 0..16 */
#define CMD_SET_EQ_PRESET  0x8102u   /* 1 octet: preset id, 0xFF custom */
#define CMD_SET_EQ_CURVE   0x8302u   /* 9 octets: per band 0..12 = -6..+6 dB */
#define CMD_LDAC_STATE     0x7F01u   /* by analogy: 1 octet, 0 off, 1 on (optional read) */
#define CMD_SET_LDAC       0xFF01u   /* by analogy: 1 octet; the speaker restarts */

#define EQ_BANDS        9u
#define DEVINFO_MIN_LEN 36u
#define BATTERY_STEPS   5u
#define VOLUME_MAX      16u
#define EQ_RAW_MAX      12u
#define EQ_RAW_FLAT     6
#define EQ_DB10_STEP    10            /* one raw step is 1 dB */
#define PRESET_CUSTOM   0xFF

/* Control service of the Motion+ (model A3116): the vendor's base UUID with
 * the model number in its last field, in network (big-endian) order. */
static const uint8_t k_ctrl_uuid_be[16] = {
    0x0c, 0xf1, 0x2d, 0x31, 0xfa, 0xc3, 0x45, 0x53,
    0xbd, 0x80, 0xd6, 0x83, 0x2e, 0x7b, 0x31, 0x16,
};

static const spk_mcl_params_t k_plain = {
    .tx_marker = { 0x08, 0xEE, 0x00, 0x00, 0x00 },
    .rx_marker = { 0x09, 0xFF, 0x00, 0x00, 0x01 },
    .csum = SPK_CSUM_NONE,
};

static const spk_mcl_params_t k_summed = {
    .tx_marker = { 0x08, 0xEE, 0x00, 0x00, 0x00 },
    .rx_marker = { 0x09, 0xFF, 0x00, 0x00, 0x01 },
    .csum = SPK_CSUM_SUM8,
};

#define DEVINFO_CAPS                                                                                \
    (SPK_CAP_BIT(SPK_CAP_FIRMWARE) | SPK_CAP_BIT(SPK_CAP_SERIAL) | SPK_CAP_BIT(SPK_CAP_BATTERY) | \
     SPK_CAP_BIT(SPK_CAP_VOLUME) | SPK_CAP_BIT(SPK_CAP_EQ_PRESET) | SPK_CAP_BIT(SPK_CAP_EQ_CURVE))

static const uint16_t k_eq_band_hz[EQ_BANDS] = { 80, 150, 300, 500, 700, 1000, 5000, 8000, 12000 };

static const spk_choice_t k_presets[] = {
    { 0, "bass-off" },
    { 1, "voice" },
    { 2, "heavy" },
    { 3, "classic" },
    { 4, "original" },
    { PRESET_CUSTOM, "custom" },
};

static const spk_choice_t k_ldac_choices[] = { { 0, "off" }, { 1, "LDAC" } };

#if SPK_WRITE
static const spk_setting_t k_set_ldac = {
    .cap = SPK_CAP_HQ_CODEC, .kind = SPK_SET_KIND_CHOICE,
    .flags = SPK_SET_F_RESTARTS | SPK_SET_F_CODECS | SPK_SET_F_ACK_RESTARTS,
    .choices = k_ldac_choices, .n_choices = 2,
};

static const spk_setting_t k_set_volume = {
    .cap = SPK_CAP_VOLUME, .kind = SPK_SET_KIND_INT, .min = 0, .max = VOLUME_MAX, .step = 1, .unit = "step",
};

static const spk_setting_t k_set_preset = {
    .cap = SPK_CAP_EQ_PRESET, .kind = SPK_SET_KIND_CHOICE,
    .choices = k_presets, .n_choices = sizeof(k_presets) / sizeof(k_presets[0]),
};

static const spk_setting_t k_set_curve = {
    .cap = SPK_CAP_EQ_CURVE, .kind = SPK_SET_KIND_BANDS,
    .min = -EQ_RAW_FLAT * EQ_DB10_STEP, .max = (EQ_RAW_MAX - EQ_RAW_FLAT) * EQ_DB10_STEP, .step = EQ_DB10_STEP,
    .band_hz = k_eq_band_hz, .n_bands = EQ_BANDS,
};

/* One octet: the volume step or the preset id, both checked against the row's own setting. */
static size_t encode_octet(const spk_request_t *rq, const spk_setval_t *v, const uint8_t *note, uint8_t *out, size_t cap)
{
    (void)note;
    if (cap < 1 || !spk_setting_check(rq->setting, v) || v->v[0] < 0 || v->v[0] > 0xFF) {
        return 0;
    }
    out[0] = (uint8_t)v->v[0];
    return 1;
}

/* Nine octets: each band's gain in dB plus 6. */
static size_t encode_curve(const spk_request_t *rq, const spk_setval_t *v, const uint8_t *note, uint8_t *out, size_t cap)
{
    (void)note;
    if (cap < EQ_BANDS || !spk_setting_check(rq->setting, v) || v->n != EQ_BANDS) {
        return 0;
    }
    for (unsigned i = 0; i < EQ_BANDS; i++) {
        int raw = v->v[i] / EQ_DB10_STEP + EQ_RAW_FLAT;
        if (raw < 0 || raw > (int)EQ_RAW_MAX) {
            return 0;
        }
        out[i] = (uint8_t)raw;
    }
    return EQ_BANDS;
}
#endif

/* The read rows come first: the checksummed variant uses only those. Power-off,
 * pairing, reset and session codes are deliberately not listed. */
static const spk_request_t k_requests[] = {
    { .op = CMD_DEVICE_INFO, .dir = SPK_REQ_READ, .caps = DEVINFO_CAPS, .label = "device info" },
    { .op = CMD_EXTENDED_INFO, .dir = SPK_REQ_READ, .caps = 0, .label = "extended info" },
    { .op = CMD_LDAC_STATE, .dir = SPK_REQ_READ, .caps = SPK_CAP_BIT(SPK_CAP_HQ_CODEC), .label = "ldac state",
      .optional = true },
#if SPK_WRITE
    { .op = CMD_SET_VOLUME, .dir = SPK_REQ_WRITE, .caps = SPK_CAP_BIT(SPK_CAP_VOLUME), .label = "set volume",
      .setting = &k_set_volume, .encode = encode_octet, .confirm_op = CMD_DEVICE_INFO },
    { .op = CMD_SET_EQ_PRESET, .dir = SPK_REQ_WRITE, .caps = SPK_CAP_BIT(SPK_CAP_EQ_PRESET),
      .label = "select eq preset", .setting = &k_set_preset, .encode = encode_octet, .confirm_op = CMD_DEVICE_INFO },
    { .op = CMD_SET_EQ_CURVE, .dir = SPK_REQ_WRITE, .caps = SPK_CAP_BIT(SPK_CAP_EQ_CURVE), .label = "set eq curve",
      .setting = &k_set_curve, .encode = encode_curve, .confirm_op = CMD_DEVICE_INFO },
    { .op = CMD_SET_LDAC, .dir = SPK_REQ_WRITE, .caps = SPK_CAP_BIT(SPK_CAP_HQ_CODEC), .label = "set ldac",
      .setting = &k_set_ldac, .encode = encode_octet, .confirm_op = CMD_LDAC_STATE },
#endif
};

#define N_READ_ROWS 2u

/* No name or Device ID rule: neither value is recorded for this model yet. */
static const spk_match_t k_match[] = {
    { .model = "Motion+", .service_uuid_be = k_ctrl_uuid_be },
};

/* Device information, Motion+ layout. Octets of unknown meaning are kept
 * raw so explain() can show them. */
typedef struct {
    uint8_t unknown0;
    uint8_t battery_raw;      /* steps of 20 % (0..5) */
    uint8_t volume_raw;       /* 0..16 */
    uint8_t unknown3;
    uint8_t unknown4;
    char firmware[6];         /* ASCII, "NN.NN" */
    char serial[17];          /* ASCII */
    uint8_t eq_preset;        /* 0..4 built-in, 0xFF custom */
    uint8_t eq_band_raw[EQ_BANDS];   /* 0..12 = -6..+6 dB */
    size_t extra_len;         /* octets after the known layout */
} device_info_t;

static void copy_text(char *dst, size_t dst_size, const uint8_t *src, size_t n)
{
    size_t i = 0;
    /* A NUL octet (padding) ends the text; other non-printable octets are
     * shown as '?' so a layout difference is visible instead of garbling
     * the console. */
    for (; i < n && i + 1 < dst_size && src[i] != 0; i++) {
        uint8_t c = src[i];
        dst[i] = (c >= 0x20 && c < 0x7F) ? (char)c : '?';
    }
    dst[i] = '\0';
}

static bool decode_device_info(const uint8_t *payload, size_t len, device_info_t *out)
{
    if (payload == NULL || len < DEVINFO_MIN_LEN) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->unknown0 = payload[0];
    out->battery_raw = payload[1];
    out->volume_raw = payload[2];
    out->unknown3 = payload[3];
    out->unknown4 = payload[4];
    copy_text(out->firmware, sizeof(out->firmware), &payload[5], 5);
    copy_text(out->serial, sizeof(out->serial), &payload[10], 16);
    out->eq_preset = payload[26];
    memcpy(out->eq_band_raw, &payload[27], EQ_BANDS);
    out->extra_len = len - DEVINFO_MIN_LEN;
    return true;
}

static void set_int(spk_state_t *st, spk_cap_t c, int v, int min, int max)
{
    st->v[c].kind = SPK_VAL_INT;
    st->v[c].n = 0;
    st->v[c].i.v = (int16_t)v;
    st->v[c].i.min = (int16_t)min;
    st->v[c].i.max = (int16_t)max;
    st->valid |= SPK_CAP_BIT(c);
}

static void set_text(spk_state_t *st, spk_cap_t c, const char *t)
{
    st->v[c].kind = SPK_VAL_TEXT;
    st->v[c].n = 0;
    snprintf(st->v[c].text, sizeof(st->v[c].text), "%s", t);
    st->valid |= SPK_CAP_BIT(c);
}

static size_t build_plain(const spk_request_t *rq, const uint8_t *payload, size_t plen, uint8_t *out, size_t cap)
{
    return spk_mcl_build(&k_plain, rq->op, payload, plen, out, cap);
}

static size_t build_summed(const spk_request_t *rq, const uint8_t *payload, size_t plen, uint8_t *out, size_t cap)
{
    return spk_mcl_build(&k_summed, rq->op, payload, plen, out, cap);
}

static spk_parse_t next_plain(spk_rx_t *rx, spk_frame_t *f, uint8_t *out, size_t cap)
{
    return spk_mcl_rx_next(rx, &k_plain, f, out, cap);
}

static spk_parse_t next_summed(spk_rx_t *rx, spk_frame_t *f, uint8_t *out, size_t cap)
{
    return spk_mcl_rx_next(rx, &k_summed, f, out, cap);
}

/* A read is answered under its own code. A write's echo, if the speaker
 * sends one, would carry the write's code; the confirmation is the read-back. */
static bool is_reply(const spk_request_t *rq, const spk_frame_t *f)
{
    return f->id == rq->op;
}

static bool decode(const spk_frame_t *f, spk_state_t *st)
{
    device_info_t di;
    if (f->id == CMD_LDAC_STATE) {
        /* The optional read: only the one-octet layout counts as an answer. */
        if (f->payload_len != 1 || f->payload[0] > 1) {
            return false;
        }
        set_int(st, SPK_CAP_HQ_CODEC, f->payload[0], 0, 1);
        return true;
    }
    /* Only the device-information reply carries known values. Unrequested
     * frames are not acted on. */
    if (f->id != CMD_DEVICE_INFO || !decode_device_info(f->payload, f->payload_len, &di)) {
        return false;
    }
    st->valid &= ~DEVINFO_CAPS;
    set_text(st, SPK_CAP_FIRMWARE, di.firmware);
    set_text(st, SPK_CAP_SERIAL, di.serial);
    if (di.battery_raw <= BATTERY_STEPS) {
        memset(&st->v[SPK_CAP_BATTERY], 0, sizeof(st->v[SPK_CAP_BATTERY]));
        spk_cells_put(&st->v[SPK_CAP_BATTERY], SPK_CELL_MAIN, di.battery_raw * (100 / BATTERY_STEPS), SPK_CHG_UNKNOWN);
        st->valid |= SPK_CAP_BIT(SPK_CAP_BATTERY);
    }
    if (di.volume_raw <= VOLUME_MAX) {
        set_int(st, SPK_CAP_VOLUME, di.volume_raw, 0, VOLUME_MAX);
    }
    set_int(st, SPK_CAP_EQ_PRESET, di.eq_preset, 0, 0xFF);
    bool curve_ok = true;
    for (unsigned i = 0; i < EQ_BANDS; i++) {
        curve_ok = curve_ok && di.eq_band_raw[i] <= EQ_RAW_MAX;
    }
    if (curve_ok) {
        spk_value_t *v = &st->v[SPK_CAP_EQ_CURVE];
        v->kind = SPK_VAL_LIST;
        v->n = EQ_BANDS;
        for (unsigned i = 0; i < EQ_BANDS; i++) {
            v->list[i] = (int16_t)(((int)di.eq_band_raw[i] - EQ_RAW_FLAT) * EQ_DB10_STEP);
        }
        st->valid |= SPK_CAP_BIT(SPK_CAP_EQ_CURVE);
    }
    return true;
}

static const char *value_name(spk_cap_t cap, int v)
{
    if (cap == SPK_CAP_HQ_CODEC) {
        return v == 0 || v == 1 ? k_ldac_choices[v].name : NULL;
    }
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

static size_t explain(const spk_frame_t *f, char *out, size_t cap)
{
    if (cap == 0) {
        return 0;
    }
    out[0] = '\0';
    int n = 0;
    if (f->id == CMD_DEVICE_INFO) {
        device_info_t di;
        if (!decode_device_info(f->payload, f->payload_len, &di)) {
            n = snprintf(out, cap, "payload of %u octets is shorter than the known layout (%u)",
                         (unsigned)f->payload_len, (unsigned)DEVINFO_MIN_LEN);
        } else {
            n = snprintf(out, cap, "unknown [0]=%02x [3]=%02x [4]=%02x", di.unknown0, di.unknown3, di.unknown4);
            if (di.extra_len && n > 0 && (size_t)n < cap) {
                n += snprintf(out + n, cap - n, ", %u octets after the known layout: ", (unsigned)di.extra_len);
                if (n > 0 && (size_t)n < cap) {
                    spk_hex(f->payload + DEVINFO_MIN_LEN, di.extra_len, out + n, cap - n);
                }
            }
        }
    } else if (f->id == CMD_EXTENDED_INFO) {
        n = snprintf(out, cap, "%u octets, layout unknown", (unsigned)f->payload_len);
    }
    return n > 0 ? strlen(out) : 0;
}

const spk_driver_t spk_drv_soundcore = {
    .name = "soundcore",
    .match = k_match,
    .n_match = sizeof(k_match) / sizeof(k_match[0]),
    .requests = k_requests,
    .n_requests = sizeof(k_requests) / sizeof(k_requests[0]),
    .transport = SPK_TR_RFCOMM,
    .service_uuid_be = k_ctrl_uuid_be,
    .eq_band_hz = k_eq_band_hz,
    .eq_bands = EQ_BANDS,
    .build = build_plain,
    .next = next_plain,
    .is_reply = is_reply,
    .decode = decode,
    .value_name = value_name,
    .explain = explain,
};

const spk_driver_t spk_drv_soundcore_sum = {
    .name = "soundcore-sum",
    .match = NULL,
    .n_match = 0,
    .requests = k_requests,
    .n_requests = N_READ_ROWS,
    .transport = SPK_TR_RFCOMM,
    .service_uuid_be = k_ctrl_uuid_be,
    .eq_band_hz = k_eq_band_hz,
    .eq_bands = EQ_BANDS,
    .build = build_summed,
    .next = next_summed,
    .is_reply = is_reply,
    .decode = decode,
    .value_name = value_name,
    .explain = explain,
};
