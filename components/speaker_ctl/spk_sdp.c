/*
 * spk_sdp: lists every service record of the speaker, and collects the
 * values the driver registry matches on (see spk_sdp.h).
 *
 * The SDP API of the application layer returns either one known record type
 * or the first record of an unknown one, so it cannot list a device's
 * services. This file uses the stack's own SDP client instead: a search for
 * the L2CAP protocol UUID (part of every record's protocol list) with no
 * attribute filter returns all records with all their attributes. Only this
 * file includes the host stack's private headers.
 *
 * Threads: the stack's SDP client is not thread-safe, so the search is
 * started in the stack's own task (posted to it); its completion callback
 * runs there too and only sets an event bit. The console task waits for the
 * bit and then reads the finished result database, which the stack no
 * longer touches.
 */

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

#include "common/bt_target.h"
#include "osi/thread.h"
#include "stack/sdp_api.h"
#include "stack/sdpdefs.h"

#include "spk_driver.h"
#include "spk_sdp.h"

#define DB_SIZE     12288   /* result database; a speaker has about ten records */
#define WAIT_MS     15000

#define EVT_DONE    BIT0

extern osi_thread_t *btu_thread;

static EventGroupHandle_t s_ev;
static tSDP_DISCOVERY_DB *s_db;
static BD_ADDR s_bda;
static volatile uint16_t s_result;
static volatile bool s_started;

static void on_done(UINT16 result)
{
    s_result = result;
    xEventGroupSetBits(s_ev, EVT_DONE);
}

/* Stack task. */
static void start_search(void *ctx)
{
    (void)ctx;
    tSDP_UUID u = { .len = LEN_UUID_16, .uu.uuid16 = UUID_PROTOCOL_L2CAP };
    s_started = SDP_InitDiscoveryDb(s_db, DB_SIZE, 1, &u, 0, NULL) &&
                SDP_ServiceSearchAttributeRequest(s_bda, s_db, on_done);
    if (!s_started) {
        xEventGroupSetBits(s_ev, EVT_DONE);
    }
}

static int uuid_text(const tSDP_DISC_ATTR *a, char *out, size_t cap)
{
    unsigned n = SDP_DISC_ATTR_LEN(a->attr_len_type);
    const uint8_t *p = a->attr_value.v.array;
    if (n == 2) {
        return snprintf(out, cap, "0x%04x", a->attr_value.v.u16);
    }
    if (n == 4) {
        return snprintf(out, cap, "0x%08" PRIx32, a->attr_value.v.u32);
    }
    if (n == 16) {
        /* Stored in network order, as received. */
        return snprintf(out, cap, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                        p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8], p[9], p[10], p[11], p[12],
                        p[13], p[14], p[15]);
    }
    return snprintf(out, cap, "uuid?len%u", n);
}

static uint32_t uint_val(const tSDP_DISC_ATTR *a)
{
    switch (SDP_DISC_ATTR_LEN(a->attr_len_type)) {
    case 1: return a->attr_value.v.u8;
    case 2: return a->attr_value.v.u16;
    case 4: return a->attr_value.v.u32;
    default: return 0;
    }
}

static void print_text(const char *what, const tSDP_DISC_ATTR *a)
{
    unsigned n = SDP_DISC_ATTR_LEN(a->attr_len_type);
    char t[48];
    unsigned k = 0;
    for (unsigned i = 0; i < n && k + 1 < sizeof(t); i++) {
        uint8_t c = a->attr_value.v.array[i];
        if (c == 0) {
            break;
        }
        t[k++] = (c >= 0x20 && c < 0x7F) ? (char)c : '.';
    }
    t[k] = '\0';
    printf("spk:     %s \"%s\"\n", what, t);
}

/* A list of UUIDs (service classes). */
static void print_uuid_list(const char *what, const tSDP_DISC_ATTR *seq)
{
    char line[200];
    int pos = snprintf(line, sizeof(line), "spk:     %s:", what);
    for (const tSDP_DISC_ATTR *e = seq->attr_value.v.p_sub_attr; e && pos < (int)sizeof(line) - 40;
         e = e->p_next_attr) {
        if (SDP_DISC_ATTR_TYPE(e->attr_len_type) == UUID_DESC_TYPE) {
            line[pos++] = ' ';
            pos += uuid_text(e, line + pos, sizeof(line) - pos);
        }
    }
    printf("%s\n", line);
}

/* Protocol or profile descriptor lists: a sequence of sequences (UUID, parameters...). */
static void print_desc_list(const char *what, const tSDP_DISC_ATTR *seq)
{
    char line[200];
    int pos = snprintf(line, sizeof(line), "spk:     %s:", what);
    for (const tSDP_DISC_ATTR *d = seq->attr_value.v.p_sub_attr; d && pos < (int)sizeof(line) - 60;
         d = d->p_next_attr) {
        if (SDP_DISC_ATTR_TYPE(d->attr_len_type) != DATA_ELE_SEQ_DESC_TYPE) {
            continue;
        }
        pos += snprintf(line + pos, sizeof(line) - pos, " [");
        bool first = true;
        for (const tSDP_DISC_ATTR *e = d->attr_value.v.p_sub_attr; e && pos < (int)sizeof(line) - 44;
             e = e->p_next_attr) {
            if (!first) {
                line[pos++] = ' ';
            }
            first = false;
            if (SDP_DISC_ATTR_TYPE(e->attr_len_type) == UUID_DESC_TYPE) {
                pos += uuid_text(e, line + pos, sizeof(line) - pos);
            } else if (SDP_DISC_ATTR_TYPE(e->attr_len_type) == UINT_DESC_TYPE) {
                pos += snprintf(line + pos, sizeof(line) - pos, "%" PRIu32 "/0x%" PRIx32, uint_val(e), uint_val(e));
            } else {
                pos += snprintf(line + pos, sizeof(line) - pos, "type%u", SDP_DISC_ATTR_TYPE(e->attr_len_type));
            }
        }
        pos += snprintf(line + pos, sizeof(line) - pos, "]");
    }
    printf("%s\n", line);
}

static void print_record(int i, const tSDP_DISC_REC *r)
{
    char ids[160];
    int ip = 0;
    bool pnp = false;
    printf("spk:   record %d\n", i);
    for (const tSDP_DISC_ATTR *a = r->p_first_attr; a; a = a->p_next_attr) {
        unsigned type = SDP_DISC_ATTR_TYPE(a->attr_len_type);
        if (ip < (int)sizeof(ids) - 8) {
            ip += snprintf(ids + ip, sizeof(ids) - ip, " %04x", a->attr_id);
        }
        switch (a->attr_id) {
        case ATTR_ID_SERVICE_CLASS_ID_LIST:
            if (type == DATA_ELE_SEQ_DESC_TYPE) {
                print_uuid_list("service classes", a);
                for (const tSDP_DISC_ATTR *e = a->attr_value.v.p_sub_attr; e; e = e->p_next_attr) {
                    if (SDP_DISC_ATTR_TYPE(e->attr_len_type) == UUID_DESC_TYPE &&
                        SDP_DISC_ATTR_LEN(e->attr_len_type) == 2 &&
                        e->attr_value.v.u16 == UUID_SERVCLASS_PNP_INFORMATION) {
                        pnp = true;
                    }
                }
            }
            break;
        case ATTR_ID_PROTOCOL_DESC_LIST:
            if (type == DATA_ELE_SEQ_DESC_TYPE) {
                print_desc_list("protocols", a);
            }
            break;
        case ATTR_ID_BT_PROFILE_DESC_LIST:
            if (type == DATA_ELE_SEQ_DESC_TYPE) {
                print_desc_list("profiles", a);
            }
            break;
        case ATTR_ID_SERVICE_NAME:
            if (type == TEXT_STR_DESC_TYPE) {
                print_text("name", a);
            }
            break;
        case ATTR_ID_SUPPORTED_FEATURES:
            if (type == UINT_DESC_TYPE) {
                printf("spk:     supported features 0x%04" PRIx32 "\n", uint_val(a));
            }
            break;
        default:
            break;
        }
    }
    if (pnp) {
        uint32_t v[6] = { 0 };
        static const uint16_t k_ids[6] = { 0x0200, 0x0201, 0x0202, 0x0203, 0x0204, 0x0205 };
        for (const tSDP_DISC_ATTR *a = r->p_first_attr; a; a = a->p_next_attr) {
            for (int k = 0; k < 6; k++) {
                if (a->attr_id == k_ids[k]) {
                    v[k] = SDP_DISC_ATTR_TYPE(a->attr_len_type) == BOOLEAN_DESC_TYPE ? a->attr_value.v.u8
                                                                                     : uint_val(a);
                }
            }
        }
        printf("spk:     device id: spec 0x%04" PRIx32 " vendor 0x%04" PRIx32 " (source %" PRIu32
               ", 1 = Bluetooth SIG, 2 = USB) product 0x%04" PRIx32 " version 0x%04" PRIx32 " primary %" PRIu32 "\n",
               v[0], v[1], v[5], v[2], v[3], v[4]);
    }
    printf("spk:     attributes:%s\n", ids);
}

/* Runs the full search; on ESP_OK the caller walks s_db and frees it with
 * free_db(). On a timeout the database is kept: the stack may still write
 * into it. */
static esp_err_t run_search(const uint8_t bda[6])
{
    if (s_ev == NULL) {
        s_ev = xEventGroupCreate();
        if (s_ev == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    s_db = heap_caps_calloc(1, DB_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_db == NULL) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(s_bda, bda, BD_ADDR_LEN);
    xEventGroupClearBits(s_ev, EVT_DONE);
    s_started = false;
    if (!osi_thread_post(btu_thread, start_search, NULL, NULL, 0, 1000)) {
        heap_caps_free(s_db);
        s_db = NULL;
        return ESP_FAIL;
    }
    if (!(xEventGroupWaitBits(s_ev, EVT_DONE, pdTRUE, pdFALSE, pdMS_TO_TICKS(WAIT_MS)) & EVT_DONE)) {
        printf("spk: SDP listing timed out (database kept)\n");
        s_db = NULL;
        return ESP_ERR_TIMEOUT;
    }
    if (!s_started) {
        printf("spk: SDP listing not started (another search running?)\n");
        heap_caps_free(s_db);
        s_db = NULL;
        return ESP_FAIL;
    }
    return ESP_OK;
}

static void free_db(void)
{
    heap_caps_free(s_db);
    s_db = NULL;
}

esp_err_t spk_sdp_list(const uint8_t bda[6])
{
    esp_err_t err = run_search(bda);
    if (err != ESP_OK) {
        return err;
    }
    int n = 0;
    for (const tSDP_DISC_REC *r = s_db->p_first_rec; r; r = r->p_next_rec) {
        n++;
    }
    printf("spk: SDP listing: result %u, %d record(s), %" PRIu32 " of %u octets of the database used\n",
           s_result, n, (uint32_t)(s_db->mem_size - s_db->mem_free), (unsigned)DB_SIZE);
    int i = 0;
    for (const tSDP_DISC_REC *r = s_db->p_first_rec; r; r = r->p_next_rec) {
        print_record(++i, r);
    }
    if (s_result != SDP_SUCCESS && s_result != SDP_DB_FULL) {
        err = ESP_FAIL;
    }
    free_db();
    return err;
}

/* Adds the 128-bit service classes of r and, for the Device ID record, its values. */
static void collect(const tSDP_DISC_REC *r, spk_identity_t *out)
{
    bool pnp = false;
    for (const tSDP_DISC_ATTR *a = r->p_first_attr; a; a = a->p_next_attr) {
        if (a->attr_id != ATTR_ID_SERVICE_CLASS_ID_LIST ||
            SDP_DISC_ATTR_TYPE(a->attr_len_type) != DATA_ELE_SEQ_DESC_TYPE) {
            continue;
        }
        for (const tSDP_DISC_ATTR *e = a->attr_value.v.p_sub_attr; e; e = e->p_next_attr) {
            if (SDP_DISC_ATTR_TYPE(e->attr_len_type) != UUID_DESC_TYPE) {
                continue;
            }
            unsigned len = SDP_DISC_ATTR_LEN(e->attr_len_type);
            if (len == 2 && e->attr_value.v.u16 == UUID_SERVCLASS_PNP_INFORMATION) {
                pnp = true;
            } else if (len == 16) {
                bool seen = false;
                for (unsigned k = 0; k < out->n_uuid && !seen; k++) {
                    seen = memcmp(out->uuid_be[k], e->attr_value.v.array, 16) == 0;
                }
                if (!seen && out->n_uuid < SPK_ID_UUIDS) {
                    /* Stored in network order, as received. */
                    memcpy(out->uuid_be[out->n_uuid++], e->attr_value.v.array, 16);
                }
            }
        }
    }
    if (!pnp || out->has_did) {
        return;
    }
    bool vid = false, pid = false, src = false;
    for (const tSDP_DISC_ATTR *a = r->p_first_attr; a; a = a->p_next_attr) {
        if (SDP_DISC_ATTR_TYPE(a->attr_len_type) != UINT_DESC_TYPE) {
            continue;
        }
        if (a->attr_id == ATTR_ID_VENDOR_ID) {
            out->vid = (uint16_t)uint_val(a);
            vid = true;
        } else if (a->attr_id == ATTR_ID_PRODUCT_ID) {
            out->pid = (uint16_t)uint_val(a);
            pid = true;
        } else if (a->attr_id == ATTR_ID_VENDOR_ID_SOURCE) {
            out->vid_source = (uint16_t)uint_val(a);
            src = true;
        }
    }
    out->has_did = vid && pid && src;
}

esp_err_t spk_sdp_identify(const uint8_t bda[6], spk_identity_t *out)
{
    esp_err_t err = run_search(bda);
    if (err != ESP_OK) {
        return err;
    }
    for (const tSDP_DISC_REC *r = s_db->p_first_rec; r; r = r->p_next_rec) {
        collect(r, out);
    }
    if (s_result != SDP_SUCCESS && s_result != SDP_DB_FULL) {
        err = ESP_FAIL;
    }
    free_db();
    return err;
}
