/*
 * Coexistence policy's pure logic: the names of its enumerations, for the
 * status, the console and the trace; see coex_policy_logic.h.
 */

#include "coex_policy_logic.h"

/* --- Names ------------------------------------------------------------------ */

const char *cxp_reason_name(coex_reason_t r)
{
    switch (r) {
    case COEX_R_NONE: return "-";
    case COEX_R_MTU: return "mtu";
    case COEX_R_ROLE: return "role";
    case COEX_R_LINK: return "link";
    case COEX_R_WIFI: return "wifi";
    case COEX_R_SETTLE: return "settle";
    case COEX_R_HOLD: return "hold";
    case COEX_R_BUSY: return "busy";
    case COEX_R_GUARD: return "guard";
    case COEX_R_OFF: return "off";
    case COEX_R_DROPS: return "drops";
    }
    return "?";
}

const char *cxp_cand_fail_name(cxp_cand_fail_t f)
{
    switch (f) {
    case CXP_CAND_OK: return "ok";
    case CXP_CAND_WND: return "wnd";
    case CXP_CAND_BACKLOG: return "backlog";
    case CXP_CAND_GAP: return "gap";
    case CXP_CAND_BUDGET: return "budget";
    case CXP_CAND_COVER: return "cover";
    case CXP_CAND_PROVEN: return "proven";
    }
    return "?";
}

const char *cxp_state_name(cxp_state_t s)
{
    switch (s) {
    case CXP_ST_OFF: return "off";
    case CXP_ST_IDLE: return "idle";
    case CXP_ST_SETTLE: return "settle";
    case CXP_ST_STOCK: return "stock";
    case CXP_ST_WINDOW: return "window";
    case CXP_ST_HOLD: return "hold";
    case CXP_ST_SUSPEND: return "suspend";
    }
    return "?";
}

const char *cxp_wifi_class_name(cxp_wifi_class_t c)
{
    switch (c) {
    case CXP_WIFI_NOJ: return "-";
    case CXP_WIFI_IDLE: return "idle";
    case CXP_WIFI_OK: return "ok";
    case CXP_WIFI_STRESSED: return "stressed";
    case CXP_WIFI_FAILING: return "failing";
    }
    return "?";
}

const char *cxp_rule_name(cxp_rule_t r)
{
    switch (r) {
    case CXP_RULE_NONE: return "-";
    case CXP_RULE_NEXT_PERIOD: return "next-period";
    case CXP_RULE_STOCK_BAD: return "stock-bad";
    case CXP_RULE_LEVEL_DOWN: return "level-down";
    case CXP_RULE_SETTLE: return "settle";
    case CXP_RULE_HOLD_END: return "hold-end";
    case CXP_RULE_SUSPEND: return "suspend";
    case CXP_RULE_RESUME: return "resume";
    case CXP_RULE_VALVE_WIDE: return "valve-wide";
    case CXP_RULE_VALVE_NARROW: return "valve-narrow";
    case CXP_RULE_VALVE_HEAVY: return "valve-heavy";
    case CXP_RULE_DROP_FALL: return "drop-fall";
    case CXP_RULE_DROP_RETURN: return "drop-return";
    case CXP_RULE_TIGHT_IN: return "tight-in";
    case CXP_RULE_TIGHT_OUT: return "tight-out";
    }
    return "?";
}

const char *cxp_check_name(cxp_check_t c)
{
    switch (c) {
    case CXP_CHK_OK: return "ok";
    case CXP_CHK_VERSION: return "libs";
    case CXP_CHK_IMAGE: return "image";
    case CXP_CHK_POINTER: return "pointer";
    case CXP_CHK_GETTERS: return "getters";
    case CXP_CHK_INTERVAL: return "interval";
    case CXP_CHK_INTERVAL_MATCH: return "interval-bi";
    case CXP_CHK_PM_ATTACHED: return "pm";
    case CXP_CHK_IDLE_TIMER: return "idle-timer";
    case CXP_CHK_LEAD_DEFAULT: return "lead";
    case CXP_CHK_DTIM: return "dtim";
    case CXP_CHK_HOOK_RESTART: return "hook-restart";
    case CXP_CHK_HOOK_RX: return "hook-rx";
    }
    return "?";
}
