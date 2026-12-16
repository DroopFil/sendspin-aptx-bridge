/*
 * cfg_wifi_trial.h - moving the station to another network as a trial
 * (pure, header only; host tested in test/host/config).
 *
 * New credentials are not stored first and tried afterwards: a wrong
 * password or a network out of reach would strand the device on a network
 * it cannot join. Instead the station tries the new network with the
 * credentials held in RAM only, and:
 *
 *   - when it gets an address within CFG_WIFI_TRIAL_MS, the credentials are
 *     stored (COMMIT) and become the network to use;
 *   - when the network refuses the password a few times, cannot be found a
 *     few times, or gives no address within the bound, the trial fails and
 *     the station returns to the stored network (RESTORE), or to none on a
 *     device that had none (its set-up access point stays up).
 *
 * Nothing is stored before COMMIT, so a power cut during the trial starts
 * the device on the previous network. The bound is well below the minute
 * after which the set-up access point opens for a stored network that gives
 * no address (cfg_ap.h), which stays the last resort when the previous
 * network does not come back either.
 *
 * The device part (cfg_wifi.c) feeds the events and carries out the actions
 * on a task with an internal stack (the store writes NVS).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define CFG_WIFI_TRIAL_MS          30000u
#define CFG_WIFI_TRIAL_AUTH_FAILS  2u     /* password refusals that end the trial at once */
#define CFG_WIFI_TRIAL_NOT_FOUND   3u     /* "no such network" results that end it at once */

typedef enum {
    CFG_WT_IDLE = 0,     /* no trial since start */
    CFG_WT_TRYING,       /* the station tries the new network */
    CFG_WT_STORING,      /* it has an address; the credentials are being stored */
    CFG_WT_DONE,         /* stored: the new network is the one to use */
    CFG_WT_FAILED,       /* back to the previous network (why) */
} cfg_wt_state_t;

typedef enum {
    CFG_WT_WHY_NONE = 0,
    CFG_WT_WHY_WRONG_PASSWORD,
    CFG_WT_WHY_NOT_FOUND,
    CFG_WT_WHY_NO_ADDRESS,     /* joined or tried, but no address within the bound */
    CFG_WT_WHY_STORE_FAILED,   /* joined, but the credentials could not be stored */
} cfg_wt_why_t;

typedef enum {
    CFG_WT_ACT_NONE = 0,
    CFG_WT_ACT_COMMIT,         /* store the trial credentials, then cfg_wifi_trial_stored() */
    CFG_WT_ACT_RESTORE,        /* load the stored credentials into the station again */
} cfg_wt_act_t;

typedef struct {
    cfg_wt_state_t state;
    cfg_wt_why_t   why;
    uint32_t       seq;            /* trials started since start */
    uint32_t       elapsed_ms;
    uint8_t        auth_fails;
    uint8_t        not_found;
    uint8_t        last_reason;    /* the driver's last disconnect reason in the trial */
    uint32_t       ip;             /* the address the new network gave (network order); 0 none */
    char           ssid[33];       /* the network tried (no password is ever kept here) */
} cfg_wifi_trial_t;

static inline bool cfg_wifi_trial_running(const cfg_wifi_trial_t *t)
{
    return t->state == CFG_WT_TRYING || t->state == CFG_WT_STORING;
}

/* Starts a trial of ssid; false while one runs. */
static inline bool cfg_wifi_trial_begin(cfg_wifi_trial_t *t, const char *ssid)
{
    if (cfg_wifi_trial_running(t)) {
        return false;
    }
    const uint32_t seq = t->seq + 1;
    memset(t, 0, sizeof(*t));
    t->seq = seq;
    t->state = CFG_WT_TRYING;
    size_t n = strlen(ssid);
    if (n >= sizeof(t->ssid)) {
        n = sizeof(t->ssid) - 1;
    }
    memcpy(t->ssid, ssid, n);
    return true;
}

/* ESP-IDF disconnect reasons (wifi_err_reason_t) that mean a refused password. */
static inline bool cfg_wifi_trial_reason_auth(uint8_t r)
{
    return r == 2 /* AUTH_EXPIRE */ || r == 14 /* MIC_FAILURE */ || r == 15 /* 4WAY_HANDSHAKE_TIMEOUT */ ||
           r == 202 /* AUTH_FAIL */ || r == 204 /* HANDSHAKE_TIMEOUT */;
}

/* ... and that mean no access point of the network was found. */
static inline bool cfg_wifi_trial_reason_not_found(uint8_t r)
{
    return r == 201 /* NO_AP_FOUND */ || r == 210 /* ..._W_COMPATIBLE_SECURITY */ ||
           r == 211 /* ..._IN_AUTHMODE_THRESHOLD */ || r == 212 /* ..._IN_RSSI_THRESHOLD */;
}

static inline cfg_wt_act_t cfg_wifi_trial_fail(cfg_wifi_trial_t *t, cfg_wt_why_t why)
{
    t->state = CFG_WT_FAILED;
    t->why = why;
    t->ip = 0;
    return CFG_WT_ACT_RESTORE;
}

/* A disconnect (or a failed attempt) of the station. */
static inline cfg_wt_act_t cfg_wifi_trial_disconnected(cfg_wifi_trial_t *t, uint8_t reason)
{
    if (t->state != CFG_WT_TRYING) {
        return CFG_WT_ACT_NONE;
    }
    t->last_reason = reason;
    if (cfg_wifi_trial_reason_auth(reason) && ++t->auth_fails >= CFG_WIFI_TRIAL_AUTH_FAILS) {
        return cfg_wifi_trial_fail(t, CFG_WT_WHY_WRONG_PASSWORD);
    }
    if (cfg_wifi_trial_reason_not_found(reason) && ++t->not_found >= CFG_WIFI_TRIAL_NOT_FOUND) {
        return cfg_wifi_trial_fail(t, CFG_WT_WHY_NOT_FOUND);
    }
    return CFG_WT_ACT_NONE;
}

/* The station got an address. */
static inline cfg_wt_act_t cfg_wifi_trial_got_ip(cfg_wifi_trial_t *t, uint32_t ip)
{
    if (t->state != CFG_WT_TRYING) {
        return CFG_WT_ACT_NONE;
    }
    t->state = CFG_WT_STORING;
    t->ip = ip;
    return CFG_WT_ACT_COMMIT;
}

/* The result of the store COMMIT asked for. */
static inline cfg_wt_act_t cfg_wifi_trial_stored(cfg_wifi_trial_t *t, bool ok)
{
    if (t->state != CFG_WT_STORING) {
        return CFG_WT_ACT_NONE;
    }
    if (!ok) {
        return cfg_wifi_trial_fail(t, CFG_WT_WHY_STORE_FAILED);
    }
    t->state = CFG_WT_DONE;
    return CFG_WT_ACT_NONE;
}

/* Time passes. At the bound the trial fails with the reason the last
 * disconnect suggests. */
static inline cfg_wt_act_t cfg_wifi_trial_tick(cfg_wifi_trial_t *t, uint32_t dt_ms)
{
    if (t->state != CFG_WT_TRYING) {
        return CFG_WT_ACT_NONE;
    }
    t->elapsed_ms += dt_ms;
    if (t->elapsed_ms < CFG_WIFI_TRIAL_MS) {
        return CFG_WT_ACT_NONE;
    }
    return cfg_wifi_trial_fail(t, t->auth_fails ? CFG_WT_WHY_WRONG_PASSWORD
                                  : t->not_found ? CFG_WT_WHY_NOT_FOUND
                                                 : CFG_WT_WHY_NO_ADDRESS);
}

static inline const char *cfg_wifi_trial_state_name(cfg_wt_state_t s)
{
    switch (s) {
    case CFG_WT_IDLE: return "idle";
    case CFG_WT_TRYING: return "trying";
    case CFG_WT_STORING: return "storing";
    case CFG_WT_DONE: return "done";
    case CFG_WT_FAILED: return "failed";
    default: return "?";
    }
}

static inline const char *cfg_wifi_trial_why_text(cfg_wt_why_t w)
{
    switch (w) {
    case CFG_WT_WHY_NONE: return "";
    case CFG_WT_WHY_WRONG_PASSWORD: return "the network refused the password";
    case CFG_WT_WHY_NOT_FOUND: return "the network was not found";
    case CFG_WT_WHY_NO_ADDRESS: return "no address from the network in time";
    case CFG_WT_WHY_STORE_FAILED: return "joined, but the settings could not be stored";
    default: return "?";
    }
}
