/*
 * spk_drv_soundcore_earbuds: driver for the Soundcore Liberty 4 NC earbuds
 * (model A3947) and, through a probe rule, other earbuds of the family
 * whose device information has the same layout. "Marker, command, length"
 * frames with the 8-bit sum on an RFCOMM channel next to the audio link.
 * Pure C, no ESP-IDF headers: the host tests build it as it is. The format,
 * its source, its evidence and what is not known are in
 * docs/SPEAKER_PROTOCOL.md, section "Driver soundcore-earbuds".
 *
 * Reads only: the device information (battery of each earbud, the two
 * firmware versions, the serial number). No write row: no setting's write
 * is established for this model. Unrequested battery (0x0301) and charging
 * (0x0401) reports are decoded into the battery cells while the channel is
 * open.
 */

#include <stdio.h>
#include <string.h>

#include "../spk_driver.h"
#include "../spk_frame_mcl.h"
#include "../spk_util.h"

#define CMD_DEVICE_INFO     0x0101u   /* battery of each earbud, firmware versions, serial */
#define CMD_NOTIFY_BATTERY  0x0301u   /* unrequested: left, right[, case] */
#define CMD_NOTIFY_CHARGING 0x0401u   /* unrequested: left, right in the case (0/1) */

#define BATTERY_STEPS   5u      /* one step is 20 % */
#define FW_LEN          5u      /* "NN.NN" */
#define SERIAL_LEN      16u
#define DEVINFO_TAIL    (2u * FW_LEN + SERIAL_LEN)   /* from the first firmware version on */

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

static const spk_mcl_params_t k_params = {
    .tx_marker = { 0x08, 0xEE, 0x00, 0x00, 0x00 },
    .rx_marker = { 0x09, 0xFF, 0x00, 0x00, 0x01 },
    .csum = SPK_CSUM_SUM8,
};

#define DEVINFO_CAPS                                                                                 \
    (SPK_CAP_BIT(SPK_CAP_FIRMWARE) | SPK_CAP_BIT(SPK_CAP_FIRMWARE2) | SPK_CAP_BIT(SPK_CAP_SERIAL) | \
     SPK_CAP_BIT(SPK_CAP_BATTERY))

static const spk_request_t k_requests[] = {
    { .op = CMD_DEVICE_INFO, .dir = SPK_REQ_READ, .caps = DEVINFO_CAPS, .label = "device info" },
};

/* The model's own service first; then any service of the family, confirmed by the device information. */
static const spk_match_t k_match[] = {
    { .model = "Liberty 4 NC", .service_uuid_be = k_ctrl_uuid_be },
    { .model = "earbuds (family)", .service_uuid_be = k_ctrl_uuid_be, .uuid_mask_be = k_family_mask_be,
      .probe = true },
};

typedef struct {
    uint8_t unknown[6];       /* octets 0, 1 (and 4, 5 in the later layout) */
    uint8_t n_unknown;
    uint8_t left_raw, right_raw;   /* steps of 20 % (0..5) */
    unsigned fw_off;          /* 4 or 6 */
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

/* The two layouts the reference accepts: the firmware versions from octet 4 or from octet 6. */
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
        out->left_raw = p[2];
        out->right_raw = p[3];
        out->unknown[out->n_unknown++] = p[0];
        out->unknown[out->n_unknown++] = p[1];
        for (unsigned i = 4; i < off; i++) {
            out->unknown[out->n_unknown++] = p[i];
        }
        copy_text(out->fw1, sizeof(out->fw1), &p[off], FW_LEN);
        copy_text(out->fw2, sizeof(out->fw2), &p[off + FW_LEN], FW_LEN);
        copy_text(out->serial, sizeof(out->serial), &p[off + 2 * FW_LEN], SERIAL_LEN);
        out->extra_len = len - (off + DEVINFO_TAIL);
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
    spk_value_t *bat = &st->v[SPK_CAP_BATTERY];
    const bool bat_valid = (st->valid & SPK_CAP_BIT(SPK_CAP_BATTERY)) != 0;
    if (f->id == CMD_DEVICE_INFO) {
        device_info_t di;
        if (!decode_device_info(f->payload, f->payload_len, &di)) {
            return false;
        }
        const uint8_t chg_l = charging_of(bat, bat_valid, SPK_CELL_LEFT);
        const uint8_t chg_r = charging_of(bat, bat_valid, SPK_CELL_RIGHT);
        const spk_battery_cell_t *c = bat_valid ? spk_cells_find(bat, SPK_CELL_CASE) : NULL;
        const spk_battery_cell_t case_cell = c ? *c : (spk_battery_cell_t){ 0 };
        st->valid &= ~DEVINFO_CAPS;
        set_text(st, SPK_CAP_FIRMWARE, di.fw1);
        if (strcmp(di.fw1, di.fw2) != 0) {
            set_text(st, SPK_CAP_FIRMWARE2, di.fw2);
        }
        set_text(st, SPK_CAP_SERIAL, di.serial);
        /* The case's level is not in this reply: the earbuds' cells, and the case's from its last report. */
        memset(bat, 0, sizeof(*bat));
        put_cell(bat, SPK_CELL_LEFT, di.left_raw, chg_l);
        put_cell(bat, SPK_CELL_RIGHT, di.right_raw, chg_r);
        if (c != NULL) {
            spk_cells_put(bat, SPK_CELL_CASE, case_cell.percent, (spk_charging_t)case_cell.charging);
        }
        if (bat->n) {
            st->valid |= SPK_CAP_BIT(SPK_CAP_BATTERY);
        }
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

static bool recognise(const spk_frame_t *f)
{
    device_info_t di;
    return f != NULL && f->id == CMD_DEVICE_INFO && decode_device_info(f->payload, f->payload_len, &di);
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
            n = snprintf(out, cap, "%u octets in neither known layout (versions from octet 4 or 6)",
                         (unsigned)f->payload_len);
        } else {
            n = snprintf(out, cap, "versions from octet %u; unknown octets:", di.fw_off);
            for (unsigned i = 0; i < di.n_unknown && n > 0 && (size_t)n < cap; i++) {
                n += snprintf(out + n, cap - n, " %02x", di.unknown[i]);
            }
            if (di.extra_len && n > 0 && (size_t)n < cap) {
                n += snprintf(out + n, cap - n, "; %u octets after the known layout: ", (unsigned)di.extra_len);
                if (n > 0 && (size_t)n < cap) {
                    spk_hex(f->payload + di.fw_off + DEVINFO_TAIL, di.extra_len, out + n, cap - n);
                }
            }
        }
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
    .eq_band_hz = NULL,
    .eq_bands = 0,
    .build = build,
    .next = next,
    .is_reply = is_reply,
    .decode = decode,
    .value_name = NULL,
    .explain = explain,
    .probe_op = CMD_DEVICE_INFO,
    .recognise = recognise,
};
