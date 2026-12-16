/*
 * spk_cap: the capabilities of a speaker, the uniform state that every
 * driver fills, and the description, value and result of a setting,
 * whatever the speaker's own protocol. Pure C, no ESP-IDF headers. See
 * docs/SPEAKER_PROTOCOL.md.
 */

#ifndef SPK_CAP_H
#define SPK_CAP_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SPK_CAP_MODEL = 0,   /* TEXT: model name, from the rule that recognised the speaker */
    SPK_CAP_FIRMWARE,    /* TEXT */
    SPK_CAP_SERIAL,      /* TEXT */
    SPK_CAP_BATTERY,     /* CELLS: one entry per battery (the speaker's own, or left, right and case), percent */
    SPK_CAP_VOLUME,      /* INT: the speaker's own steps, min..max */
    SPK_CAP_EQ_PRESET,   /* INT: the speaker's preset id; speaker_ctl_value_name() names it */
    SPK_CAP_EQ_CURVE,    /* LIST: gain per band in tenths of a dB; the driver gives the band frequencies */
    SPK_CAP_HQ_CODEC,    /* INT: the speaker's own codec mode (which codecs it offers); a choice the driver names */
    SPK_CAP_FIRMWARE2,   /* TEXT: a second firmware version, for a device of two parts that reports two */
    SPK_CAP_NOISE_MODE,  /* INT: noise control (cancelling, transparency, off); a choice the driver names */
    SPK_CAP_COUNT
} spk_cap_t;

#define SPK_CAP_BIT(c)  (1u << (c))
#define SPK_CAPS_ALL    ((1u << SPK_CAP_COUNT) - 1u)

typedef enum { SPK_VAL_NONE = 0, SPK_VAL_INT, SPK_VAL_TEXT, SPK_VAL_LIST, SPK_VAL_CELLS } spk_val_kind_t;

#define SPK_VAL_TEXT_MAX  20u
#define SPK_VAL_LIST_MAX  12u
#define SPK_VAL_CELLS_MAX 4u

/* Which battery a cell is. */
typedef enum {
    SPK_CELL_MAIN = 0,   /* the device's only battery */
    SPK_CELL_LEFT,       /* left earbud */
    SPK_CELL_RIGHT,      /* right earbud */
    SPK_CELL_CASE,       /* charging case */
    SPK_CELL_COUNT
} spk_cell_t;

/* Whether a cell is charging. */
typedef enum { SPK_CHG_UNKNOWN = 0, SPK_CHG_NO, SPK_CHG_YES } spk_charging_t;

typedef struct {
    uint8_t cell;        /* spk_cell_t */
    uint8_t percent;     /* 0..100 */
    uint8_t charging;    /* spk_charging_t */
} spk_battery_cell_t;

typedef struct {
    uint8_t kind;                 /* spk_val_kind_t */
    uint8_t n;                    /* LIST: number of entries */
    union {
        struct {
            int16_t v, min, max;
        } i;
        char text[SPK_VAL_TEXT_MAX];
        int16_t list[SPK_VAL_LIST_MAX];
        spk_battery_cell_t cells[SPK_VAL_CELLS_MAX];   /* CELLS: n entries, each cell at most once */
    };
} spk_value_t;

#define SPK_NOTE_MAX 12u

typedef struct {
    uint32_t supported;   /* capabilities the driver can read */
    uint32_t settable;    /* capabilities the driver has a write row for */
    uint32_t valid;       /* capabilities that hold a value in v[] */
    spk_value_t v[SPK_CAP_COUNT];
    /* The driver's own notes from replies that a write depends on (fields it must carry over, a state that
     * forbids a write); its layout is the driver's, all zero meaning "nothing noted". Cleared with the
     * state, never shown. */
    uint8_t note[SPK_NOTE_MAX];
} spk_state_t;

/* "model", "firmware", "serial", "battery", "volume", "eq_preset", "eq_curve", "hq_codec", "firmware2",
 * "noise_mode"; "?" otherwise. */
const char *spk_cap_name(spk_cap_t c);

/* "battery", "left", "right", "case"; "?" otherwise. */
const char *spk_cell_name(spk_cell_t c);

/* Puts percent (and charging) of cell into v, which becomes CELLS: replaces that cell's entry or adds one.
 * False when the list is full or cell or percent is out of range. */
bool spk_cells_put(spk_value_t *v, spk_cell_t cell, int percent, spk_charging_t charging);

/* The entry of cell in v (CELLS), or NULL. */
spk_battery_cell_t *spk_cells_find(spk_value_t *v, spk_cell_t cell);

/* The capability called name, or SPK_CAP_COUNT. */
spk_cap_t spk_cap_by_name(const char *name);

/* --- Settings --------------------------------------------------------------------------------- */

/*
 * What may be set for one capability and within which bounds, as the driver
 * describes it. A page or console renders a setting from this alone,
 * without knowing the model.
 */
typedef enum {
    SPK_SET_KIND_INT = 1,   /* one integer in min..max, min plus a multiple of step */
    SPK_SET_KIND_CHOICE,    /* one id out of choices[] */
    SPK_SET_KIND_BANDS,     /* n_bands gains in tenths of a dB, each in min..max, min plus a multiple of step */
} spk_set_kind_t;

typedef struct {
    int16_t id;           /* the value sent and read back */
    const char *name;     /* no spaces; console input and display */
} spk_choice_t;

/*
 * What applying a setting does besides changing the value (spk_setting_t.flags):
 *   SPK_SET_F_RESTARTS  the speaker restarts or drops its links to apply it,
 *                       so the read-back after the write may get no answer;
 *   SPK_SET_F_CODECS    it changes the codecs the speaker offers on its
 *                       audio link, so what the bridge has learned about
 *                       them no longer holds.
 */
#define SPK_SET_F_RESTARTS  0x01u
#define SPK_SET_F_CODECS    0x02u
/*   SPK_SET_F_ACK_RESTARTS  with SPK_SET_F_RESTARTS: the speaker acknowledges the
 *                       write and then restarts, so the acknowledgement is the
 *                       result (RESTARTING) and no read-back is sent; the
 *                       value is read by the first query after it reconnects. */
#define SPK_SET_F_ACK_RESTARTS 0x04u

typedef struct {
    uint8_t cap;                    /* spk_cap_t */
    uint8_t kind;                   /* spk_set_kind_t */
    uint8_t flags;                  /* SPK_SET_F_* */
    int16_t min, max, step;         /* INT and BANDS; step >= 1 */
    const char *unit;               /* INT: unit for display */
    const spk_choice_t *choices;    /* CHOICE */
    uint8_t n_choices;
    const uint16_t *band_hz;        /* BANDS: centre frequency of each band */
    uint8_t n_bands;
} spk_setting_t;

/* A value to set. INT and CHOICE: n = 1, the value in v[0]. BANDS: n gains. */
typedef struct {
    uint8_t n;
    int16_t v[SPK_VAL_LIST_MAX];
} spk_setval_t;

typedef enum {
    SPK_SET_CONFIRMED = 0,   /* sent, and the state read back shows the value */
    SPK_SET_UNCONFIRMED,     /* sent; the read-back answered but shows no value to compare */
    SPK_SET_NOT_SUPPORTED,   /* no driver, no write row for this capability, or a build without writes */
    SPK_SET_RANGE,           /* the value is outside the setting's description; nothing sent */
    SPK_SET_NO_LINK,         /* no audio link, or the control channel could not be opened */
    SPK_SET_NO_STATE,        /* the current state could not be read in the layout the driver knows; nothing sent */
    SPK_SET_TIMEOUT,         /* no reply: to the read before the write (nothing sent) or to the read-back */
    SPK_SET_REFUSED,         /* sent, but the state read back shows another value */
    SPK_SET_FAILED,          /* could not be sent: transport error or no memory */
    SPK_SET_RESTARTING,      /* sent; a setting with SPK_SET_F_RESTARTS whose channel closed or fell silent
                              * before the read-back: the next query after the speaker reconnects reads it */
    SPK_SET_BLOCKED,         /* the speaker's current state forbids this value (the driver gives the reason);
                              * nothing sent */
} spk_set_result_t;

/* "confirmed", "unconfirmed", "not-supported", ..., "restarting"; "?" otherwise. */
const char *spk_set_result_name(spk_set_result_t r);

/* CHOICE: the name of the choice with id v; NULL for another kind or an unknown id. */
const char *spk_setting_choice_name(const spk_setting_t *s, int v);

/* True when v fits s: count, range, step, or one of the choices. */
bool spk_setting_check(const spk_setting_t *s, const spk_setval_t *v);

/* 1 when st holds v for s->cap, 0 when it holds another value, -1 when it holds none. */
int spk_setting_compare(const spk_setting_t *s, const spk_setval_t *v, const spk_state_t *st);

#ifdef __cplusplus
}
#endif

#endif /* SPK_CAP_H */
