/* The last panic across the restart (include/panic_note.h). */
#include "panic_note.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cfg_console.h"
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_cpu_utils.h"
#include "esp_debug_helpers.h"
#include "esp_log.h"
#include "esp_private/panic_internal.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "xtensa_context.h"

#define PN_MAGIC 0x50414e31u   /* "PAN1" */
#define PN_FRAMES 8

typedef struct {
    uint32_t magic;
    uint32_t core;
    uint32_t pc;
    uint32_t cause;
    uint32_t vaddr;
    uint32_t frames;
    uint32_t bt[PN_FRAMES];
    char task[16];
    char reason[48];
    uint32_t check;   /* magic ^ sum of the words above */
} pn_record_t;

static RTC_NOINIT_ATTR pn_record_t s_rec;
static bool s_valid;

static uint32_t pn_sum(const pn_record_t *r)
{
    const uint32_t *w = (const uint32_t *)r;
    uint32_t s = PN_MAGIC;
    for (size_t i = 0; i < offsetof(pn_record_t, check) / 4; i++) {
        s ^= w[i] + (uint32_t)i;
    }
    return s;
}

void __real_esp_panic_handler(panic_info_t *info);

/* Runs in the panic handler: no locks, no allocation, no flash writes. */
void IRAM_ATTR __wrap_esp_panic_handler(panic_info_t *info)
{
    pn_record_t *r = &s_rec;
    memset(r, 0, sizeof(*r));
    r->core = (uint32_t)info->core;
    r->pc = (uint32_t)info->addr;
    /* abort() and the watchdogs leave their message here; the exception's name otherwise */
    const char *why = (g_panic_abort && g_panic_abort_details != NULL)
                          ? g_panic_abort_details
                          : (info->reason ? info->reason : (info->description ? info->description : ""));
    strlcpy(r->reason, why, sizeof(r->reason));
    TaskHandle_t t = xTaskGetCurrentTaskHandleForCore(info->core);
    if (t != NULL) {
        strlcpy(r->task, pcTaskGetName(t), sizeof(r->task));
    }
    const XtExcFrame *f = (const XtExcFrame *)info->frame;
    if (f != NULL) {
        r->cause = f->exccause;
        r->vaddr = f->excvaddr;
        if (r->pc == 0) {
            r->pc = f->pc;
        }
        esp_backtrace_frame_t fr = { .pc = f->pc, .sp = f->a1, .next_pc = f->a0, .exc_frame = (void *)f };
        uint32_t n = 0;
        r->bt[n++] = esp_cpu_process_stack_pc(fr.pc);
        while (n < PN_FRAMES && fr.next_pc != 0 && esp_backtrace_get_next_frame(&fr)) {
            r->bt[n++] = esp_cpu_process_stack_pc(fr.pc);
        }
        r->frames = n;
    }
    r->magic = PN_MAGIC;
    r->check = pn_sum(r);
    __real_esp_panic_handler(info);
}

static void status_field(char *buf, size_t len, void *ctx)
{
    (void)ctx;
    const pn_record_t *r = &s_rec;
    int o = snprintf(buf, len, "panic=\"%s\" task=%s/%u pc=0x%08lx cause=%lu vaddr=0x%08lx bt=", r->reason, r->task,
                     (unsigned)r->core, (unsigned long)r->pc, (unsigned long)r->cause, (unsigned long)r->vaddr);
    for (uint32_t i = 0; i < r->frames && o > 0 && (size_t)o < len; i++) {
        o += snprintf(buf + o, len - (size_t)o, "%s0x%08lx", i ? "," : "", (unsigned long)r->bt[i]);
    }
}

void panic_note_start(void)
{
    s_valid = esp_reset_reason() == ESP_RST_PANIC && s_rec.magic == PN_MAGIC && s_rec.check == pn_sum(&s_rec) &&
              s_rec.frames <= PN_FRAMES;
    if (!s_valid) {
        s_rec.magic = 0;
        return;
    }
    s_rec.reason[sizeof(s_rec.reason) - 1] = '\0';
    s_rec.task[sizeof(s_rec.task) - 1] = '\0';
    char line[320];
    status_field(line, sizeof(line), NULL);
    ESP_LOGW("panic_note", "last restart: %s", line);
    cfg_status_register(status_field, NULL);
    s_rec.magic = 0;   /* a later restart of another kind does not show it again */
}
