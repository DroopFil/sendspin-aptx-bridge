/*
 * AVRCP: the speaker's absolute volume and buttons. The stack's callbacks
 * post to the bt_source task, which handles the events here.
 *
 * Part of the bt_source task (bt_source.c); shared state in bt_source_int.h.
 */

#include <inttypes.h>
#include <string.h>

#include "esp_avrc_api.h"
#include "esp_log.h"

#include "bt_source_int.h"

static const char *TAG = "bt_source";

/* --- AVRCP events ----------------------------------------------------------------------- */

static uint8_t vol_to_pct(uint8_t v127)
{
    return (uint8_t)(((unsigned)(v127 > 127 ? 127 : v127) * 100u + 63u) / 127u);
}

static void set_abs_vol(bool on)
{
    portENTER_CRITICAL(&bts.lock);
    bool changed = bts.abs_vol != on;
    bts.abs_vol = on;
    portEXIT_CRITICAL(&bts.lock);
    if (changed) {
        bt_source_event_t evt = { .id = BT_SOURCE_EVT_ABS_VOLUME, .abs_volume_supported = on };
        bts_emit(&evt);
    }
}

void bts_on_avrc_ct(int event, const avrc_ct_msg_t *p)
{
    switch (event) {
    case ESP_AVRC_CT_CONNECTION_STATE_EVT:
        ESP_LOGI(TAG, "AVRCP controller %s", p->connected ? "connected" : "disconnected");
        portENTER_CRITICAL(&bts.lock);
        bts.avrc_hdl = p->connected ? p->conn_hdl : ESP_AVRC_INVALID_CONN_HDL;
        portEXIT_CRITICAL(&bts.lock);
        if (p->connected) {
            esp_avrc_ct_send_get_rn_capabilities_cmd_by_handle(p->conn_hdl, TL_GET_CAPS);
        } else {
            set_abs_vol(false);
        }
        break;
    case ESP_AVRC_CT_REMOTE_FEATURES_EVT:
        ESP_LOGI(TAG, "AVRCP speaker features 0x%" PRIx32 ", target flags 0x%x", p->feat_mask,
                 p->tg_feat_flag);
        break;
    case ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT: {
        esp_avrc_rn_evt_cap_mask_t caps = p->evt_set;
        bool vol = esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, &caps, ESP_AVRC_RN_VOLUME_CHANGE);
        ESP_LOGI(TAG, "AVRCP speaker notifications 0x%x, absolute volume %s", caps.bits, vol ? "yes" : "no");
        set_abs_vol(vol);
        if (vol) {
            esp_avrc_ct_send_register_notification_cmd_by_handle(p->conn_hdl, TL_RN_VOLUME,
                                                                 ESP_AVRC_RN_VOLUME_CHANGE, 0);
        }
        break;
    }
    case ESP_AVRC_CT_CHANGE_NOTIFY_EVT:
        if (p->event_id == ESP_AVRC_RN_VOLUME_CHANGE) {
            uint8_t pct = vol_to_pct(p->volume);
            ESP_LOGI(TAG, "speaker volume %u/127 (%u %%)", p->volume, pct);
            bt_source_event_t evt = { .id = BT_SOURCE_EVT_REMOTE_VOLUME, .volume = pct };
            bts_emit(&evt);
            /* a notification is one-shot: register again for the next change */
            esp_avrc_ct_send_register_notification_cmd_by_handle(p->conn_hdl, TL_RN_VOLUME,
                                                                 ESP_AVRC_RN_VOLUME_CHANGE, 0);
        }
        break;
    case ESP_AVRC_CT_SET_ABSOLUTE_VOLUME_RSP_EVT: {
        uint8_t pct = vol_to_pct(p->volume);
        ESP_LOGI(TAG, "speaker set volume to %u/127 (%u %%)", p->volume, pct);
        bt_source_event_t evt = { .id = BT_SOURCE_EVT_REMOTE_VOLUME, .volume = pct };
        bts_emit(&evt);
        break;
    }
    default:
        ESP_LOGD(TAG, "AVRCP controller event %d", event);
        break;
    }
}

void bts_on_avrc_tg(int event, const esp_avrc_tg_cb_param_t *p)
{
    switch (event) {
    case ESP_AVRC_TG_CONNECTION_STATE_EVT:
        ESP_LOGI(TAG, "AVRCP target %s", p->conn_stat.connected ? "connected" : "disconnected");
        break;
    case ESP_AVRC_TG_REMOTE_FEATURES_EVT:
        ESP_LOGI(TAG, "AVRCP speaker as controller: features 0x%" PRIx32 ", flags 0x%x", p->rmt_feats.feat_mask,
                 p->rmt_feats.ct_feat_flag);
        break;
    case ESP_AVRC_TG_PASSTHROUGH_CMD_EVT: {
        ESP_LOGI(TAG, "speaker button 0x%02x %s", p->psth_cmd.key_code,
                 p->psth_cmd.key_state ? "released" : "pressed");
        if (p->psth_cmd.key_state != 0) {
            break;
        }
        bt_source_button_t b;
        switch (p->psth_cmd.key_code) {
        case ESP_AVRC_PT_CMD_PLAY:     b = BT_SOURCE_BUTTON_PLAY; break;
        case ESP_AVRC_PT_CMD_PAUSE:    b = BT_SOURCE_BUTTON_PAUSE; break;
        case ESP_AVRC_PT_CMD_STOP:     b = BT_SOURCE_BUTTON_STOP; break;
        case ESP_AVRC_PT_CMD_FORWARD:  b = BT_SOURCE_BUTTON_NEXT; break;
        case ESP_AVRC_PT_CMD_BACKWARD: b = BT_SOURCE_BUTTON_PREVIOUS; break;
        case ESP_AVRC_PT_CMD_VOL_UP:   b = BT_SOURCE_BUTTON_VOLUME_UP; break;
        case ESP_AVRC_PT_CMD_VOL_DOWN: b = BT_SOURCE_BUTTON_VOLUME_DOWN; break;
        default: return;
        }
        bt_source_event_t evt = { .id = BT_SOURCE_EVT_BUTTON, .button = b };
        bts_emit(&evt);
        break;
    }
    case ESP_AVRC_TG_SET_ABSOLUTE_VOLUME_CMD_EVT: {
        uint8_t pct = vol_to_pct(p->set_abs_vol.volume);
        ESP_LOGI(TAG, "speaker sent absolute volume %u/127", p->set_abs_vol.volume);
        bt_source_event_t evt = { .id = BT_SOURCE_EVT_REMOTE_VOLUME, .volume = pct };
        bts_emit(&evt);
        break;
    }
    case ESP_AVRC_TG_REGISTER_NOTIFICATION_EVT:
        ESP_LOGI(TAG, "speaker registered for notification %u", p->reg_ntf.event_id);
        break;
    default:
        ESP_LOGD(TAG, "AVRCP target event %d", event);
        break;
    }
}

void bts_avrc_ct_cb(esp_avrc_ct_cb_event_t event, esp_avrc_ct_cb_param_t *param)
{
    msg_t msg = { .type = MSG_AVRC_CT, .event = event };
    avrc_ct_msg_t *c = &msg.ct;
    switch (event) {
    case ESP_AVRC_CT_CONNECTION_STATE_EVT:
        c->connected = param->conn_stat.connected;
        c->conn_hdl = param->conn_stat.conn_hdl;
        break;
    case ESP_AVRC_CT_REMOTE_FEATURES_EVT:
        c->feat_mask = param->rmt_feats.feat_mask;
        c->tg_feat_flag = param->rmt_feats.tg_feat_flag;
        c->conn_hdl = param->rmt_feats.conn_hdl;
        break;
    case ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT:
        c->evt_set = param->get_rn_caps_rsp.evt_set;
        c->conn_hdl = param->get_rn_caps_rsp.conn_hdl;
        break;
    case ESP_AVRC_CT_CHANGE_NOTIFY_EVT:
        c->event_id = param->change_ntf.event_id;
        c->volume = param->change_ntf.event_parameter.volume;
        c->conn_hdl = param->change_ntf.conn_hdl;
        break;
    case ESP_AVRC_CT_SET_ABSOLUTE_VOLUME_RSP_EVT:
        c->volume = param->set_volume_rsp.volume;
        c->conn_hdl = param->set_volume_rsp.conn_hdl;
        break;
    default:
        break;
    }
    bts_post(&msg);
}

void bts_avrc_tg_cb(esp_avrc_tg_cb_event_t event, esp_avrc_tg_cb_param_t *param)
{
    msg_t msg = { .type = MSG_AVRC_TG, .event = event };
    msg.tg = *param;
    bts_post(&msg);
}

esp_err_t bt_source_set_volume(uint8_t volume)
{
    if (volume > 100) {
        volume = 100;
    }
    portENTER_CRITICAL(&bts.lock);
    esp_avrc_conn_hdl_t h = bts.avrc_hdl;
    bool abs = bts.abs_vol;
    portEXIT_CRITICAL(&bts.lock);
    if (h == ESP_AVRC_INVALID_CONN_HDL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!abs) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    return esp_avrc_ct_send_set_absolute_volume_cmd_by_handle(h, TL_SET_VOLUME,
                                                              (uint8_t)(((unsigned)volume * 127u + 50u) / 100u));
}
