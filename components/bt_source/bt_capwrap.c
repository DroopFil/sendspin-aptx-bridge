/*
 * Capability probe: AVDTP request wraps and the Device ID record; see
 * bt_capwrap.h. Only this file includes the host stack's private headers.
 *
 * The A2DP layer (bta_av_aact.c) calls AVDT_DiscoverReq(), and
 * AVDT_GetCapReq() or AVDT_GetAllCapReq() through a pointer, with its own
 * callback. While a capture is on, the wrap passes a callback of its own
 * that records the answer and then calls the A2DP layer's callback with
 * the same arguments; otherwise the request goes through unchanged. One
 * procedure runs per signalling channel at a time (the stack refuses a
 * second one), so one saved callback per peer is enough.
 */

#include <string.h>

#include "bt_capwrap.h"
#include "esp_heap_caps.h"

#include "common/bt_target.h"
#include "stack/avdt_api.h"
#include "stack/sdp_api.h"
#include "bta/bta_av_api.h"

UINT16 __real_AVDT_DiscoverReq(BD_ADDR bd_addr, tAVDT_SEP_INFO *p_sep_info, UINT8 max_seps,
                               tAVDT_CTRL_CBACK *p_cback);
UINT16 __real_AVDT_GetCapReq(BD_ADDR bd_addr, UINT8 seid, tAVDT_CFG *p_cfg, tAVDT_CTRL_CBACK *p_cback);
UINT16 __real_AVDT_GetAllCapReq(BD_ADDR bd_addr, UINT8 seid, tAVDT_CFG *p_cfg, tAVDT_CTRL_CBACK *p_cback);
UINT16 __wrap_AVDT_DiscoverReq(BD_ADDR bd_addr, tAVDT_SEP_INFO *p_sep_info, UINT8 max_seps,
                               tAVDT_CTRL_CBACK *p_cback);
UINT16 __wrap_AVDT_GetCapReq(BD_ADDR bd_addr, UINT8 seid, tAVDT_CFG *p_cfg, tAVDT_CTRL_CBACK *p_cback);
UINT16 __wrap_AVDT_GetAllCapReq(BD_ADDR bd_addr, UINT8 seid, tAVDT_CFG *p_cfg, tAVDT_CTRL_CBACK *p_cback);

#define SLOTS 2
#define MAX_SEPS_SEEN 16

/* Requests in flight whose answer passes through on_ctrl(); stack task only. */
static struct {
    bool used;
    BD_ADDR bda;
    tAVDT_CTRL_CBACK *cb;
    UINT8 seid;
} s_slot[SLOTS];

static int slot_of(const BD_ADDR bda)
{
    for (int i = 0; i < SLOTS; i++) {
        if (s_slot[i].used && memcmp(s_slot[i].bda, bda, BD_ADDR_LEN) == 0) {
            return i;
        }
    }
    return -1;
}

static int slot_take(const BD_ADDR bda, tAVDT_CTRL_CBACK *cb, UINT8 seid)
{
    int i = slot_of(bda);
    for (int j = 0; i < 0 && j < SLOTS; j++) {
        if (!s_slot[j].used) {
            i = j;
        }
    }
    if (i < 0) {
        return -1;
    }
    s_slot[i].used = true;
    memcpy(s_slot[i].bda, bda, BD_ADDR_LEN);
    s_slot[i].cb = cb;
    s_slot[i].seid = seid;
    return i;
}

static void on_ctrl(UINT8 handle, BD_ADDR bd_addr, UINT8 event, tAVDT_CTRL *p_data)
{
    int i = slot_of(bd_addr);
    if (i < 0) {
        return;   /* not ours: cannot happen, the callback is only passed with a slot */
    }
    tAVDT_CTRL_CBACK *cb = s_slot[i].cb;
    UINT8 seid = s_slot[i].seid;
    s_slot[i].used = false;
    if (p_data != NULL && bt_probe_capturing()) {
        if (event == AVDT_DISCOVER_CFM_EVT) {
            const tAVDT_DISCOVER *d = &p_data->discover_cfm;
            uint8_t s[MAX_SEPS_SEEN], u[MAX_SEPS_SEEN], md[MAX_SEPS_SEEN], t[MAX_SEPS_SEEN];
            unsigned n = d->hdr.err_code == 0 && d->p_sep_info != NULL ? d->num_seps : 0;
            if (n > MAX_SEPS_SEEN) {
                n = MAX_SEPS_SEEN;
            }
            for (unsigned k = 0; k < n; k++) {
                s[k] = d->p_sep_info[k].seid;
                u[k] = d->p_sep_info[k].in_use ? 1 : 0;
                md[k] = d->p_sep_info[k].media_type;
                t[k] = d->p_sep_info[k].tsep;
            }
            bt_probe_cap_discover(bd_addr, d->hdr.err_code, n, s, u, md, t);
        } else if (event == AVDT_GETCAP_CFM_EVT) {
            const tAVDT_CONFIG *c = &p_data->getcap_cfm;
            const tAVDT_CFG *cfg = c->p_cfg;
            if (cfg != NULL && c->hdr.err_code == 0) {
                bt_probe_cap_getcap(bd_addr, seid, 0, cfg->codec_info, sizeof(cfg->codec_info), cfg->num_codec,
                                    cfg->protect_info, sizeof(cfg->protect_info), cfg->num_protect, cfg->psc_mask);
            } else {
                bt_probe_cap_getcap(bd_addr, seid, c->hdr.err_code ? c->hdr.err_code : 0xff, NULL, 0, 0, NULL, 0, 0,
                                    0);
            }
        }
    }
    if (cb != NULL) {
        cb(handle, bd_addr, event, p_data);
    }
}

UINT16 __wrap_AVDT_DiscoverReq(BD_ADDR bd_addr, tAVDT_SEP_INFO *p_sep_info, UINT8 max_seps, tAVDT_CTRL_CBACK *p_cback)
{
    if (!bt_probe_capturing() || slot_take(bd_addr, p_cback, 0) < 0) {
        return __real_AVDT_DiscoverReq(bd_addr, p_sep_info, max_seps, p_cback);
    }
    UINT16 r = __real_AVDT_DiscoverReq(bd_addr, p_sep_info, max_seps, on_ctrl);
    if (r != AVDT_SUCCESS) {
        s_slot[slot_of(bd_addr)].used = false;
    }
    return r;
}

static UINT16 getcap(UINT16 (*real)(BD_ADDR, UINT8, tAVDT_CFG *, tAVDT_CTRL_CBACK *), BD_ADDR bd_addr, UINT8 seid,
                     tAVDT_CFG *p_cfg, tAVDT_CTRL_CBACK *p_cback)
{
    if (!bt_probe_capturing() || slot_take(bd_addr, p_cback, seid) < 0) {
        return real(bd_addr, seid, p_cfg, p_cback);
    }
    UINT16 r = real(bd_addr, seid, p_cfg, on_ctrl);
    if (r != AVDT_SUCCESS) {
        s_slot[slot_of(bd_addr)].used = false;
    }
    return r;
}

UINT16 __wrap_AVDT_GetCapReq(BD_ADDR bd_addr, UINT8 seid, tAVDT_CFG *p_cfg, tAVDT_CTRL_CBACK *p_cback)
{
    return getcap(__real_AVDT_GetCapReq, bd_addr, seid, p_cfg, p_cback);
}

UINT16 __wrap_AVDT_GetAllCapReq(BD_ADDR bd_addr, UINT8 seid, tAVDT_CFG *p_cfg, tAVDT_CTRL_CBACK *p_cback)
{
    return getcap(__real_AVDT_GetAllCapReq, bd_addr, seid, p_cfg, p_cback);
}

bool bt_capwrap_di_add(uint16_t source, uint16_t vendor, uint16_t product, uint16_t version, uint32_t *handle)
{
    /* The record type carries three URL/description buffers of SDP_MAX_ATTR_LEN; not on the caller's stack. */
    tSDP_DI_RECORD *r = heap_caps_calloc(1, sizeof(*r), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (r == NULL) {
        return false;
    }
    r->vendor = vendor;
    r->vendor_id_source = source;
    r->product = product;
    r->version = version;
    r->primary_record = TRUE;
    UINT32 h = 0;
    bool ok = SDP_SetLocalDiRecord(r, &h) == SDP_SUCCESS;
    heap_caps_free(r);
    *handle = ok ? h : 0;
    return ok;
}

void bt_capwrap_di_remove(uint32_t handle)
{
    if (handle != 0) {
        SDP_DeleteRecord(handle);
    }
}

void bt_capwrap_av_disconnect(const uint8_t bda[6])
{
    BD_ADDR a;
    memcpy(a, bda, BD_ADDR_LEN);
    BTA_AvDisconnect(a);
}
