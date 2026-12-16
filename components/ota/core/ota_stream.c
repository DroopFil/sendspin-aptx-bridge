/* ota_stream.c - see ota_stream.h. */

#include "ota_stream.h"

#include <string.h>

static uint16_t max_norm(uint16_t m)
{
    return m == 0 ? 0xFFFFu : m;
}

static ota_stream_err_t fail(ota_stream_t *s, ota_stream_err_t e)
{
    s->failed = true;
    s->err = e;
    return e;
}

void ota_stream_start(ota_stream_t *s, const ota_stream_cfg_t *cfg, const ota_stream_ops_t *ops)
{
    memset(s, 0, sizeof(*s));
    s->cfg = *cfg;
    s->ops = ops;
    if (cfg->sha) {
        cfg->sha->init(cfg->sha->ctx);
    }
    if (cfg->total > cfg->part_size) {
        fail(s, OTA_STREAM_TOO_LARGE);
    } else if (cfg->total < OTA_IMAGE_HEAD_LEN) {
        s->img_err = OTA_IMG_TOO_SHORT;
        fail(s, OTA_STREAM_IMAGE);
    }
}

/* Head complete: check it, then begin() and write it. */
static ota_stream_err_t head_done(ota_stream_t *s)
{
    ota_img_err_t e = ota_image_check_head(s->head, sizeof(s->head), s->cfg.project, &s->info);
    if (e == OTA_IMG_OK) {
        e = ota_image_check_chip_rev(&s->info, s->cfg.chip_rev);
    }
    if (e == OTA_IMG_OK && s->cfg.caps) {
        e = ota_image_check_caps(&s->info, s->cfg.caps);
    }
    if (e != OTA_IMG_OK) {
        s->img_err = e;
        return fail(s, OTA_STREAM_IMAGE);
    }
    if (s->info.min_chip_rev != s->cfg.rev_min || max_norm(s->info.max_chip_rev) != max_norm(s->cfg.rev_max)) {
        return fail(s, OTA_STREAM_REV_MISMATCH);
    }
    s->begun = true;
    if (s->ops->begin(s->ops->ctx, s->cfg.total) != 0) {
        return fail(s, OTA_STREAM_BEGIN);
    }
    if (s->ops->write(s->ops->ctx, s->head, sizeof(s->head)) != 0) {
        return fail(s, OTA_STREAM_WRITE);
    }
    return OTA_STREAM_OK;
}

ota_stream_err_t ota_stream_feed(ota_stream_t *s, const uint8_t *data, size_t len)
{
    if (s->failed) {
        return s->err;
    }
    if (len > s->cfg.total - s->got) {
        len = s->cfg.total - s->got;         /* octets beyond the announced size are not part of the file */
    }
    if (s->cfg.sha && len) {
        s->cfg.sha->update(s->cfg.sha->ctx, data, len);
    }
    if (s->got < OTA_IMAGE_HEAD_LEN) {
        size_t k = OTA_IMAGE_HEAD_LEN - s->got;
        if (k > len) {
            k = len;
        }
        memcpy(s->head + s->got, data, k);
        s->got += (uint32_t)k;
        data += k;
        len -= k;
        if (s->got < OTA_IMAGE_HEAD_LEN) {
            return OTA_STREAM_OK;
        }
        ota_stream_err_t e = head_done(s);
        if (e != OTA_STREAM_OK) {
            return e;
        }
    }
    if (len) {
        if (s->ops->write(s->ops->ctx, data, (uint32_t)len) != 0) {
            return fail(s, OTA_STREAM_WRITE);
        }
        s->got += (uint32_t)len;
    }
    return OTA_STREAM_OK;
}

ota_stream_err_t ota_stream_finish(ota_stream_t *s)
{
    if (s->failed) {
        return s->err;
    }
    if (s->got < s->cfg.total || !s->begun) {
        return fail(s, OTA_STREAM_SHORT);
    }
    if (s->ops->end(s->ops->ctx) != 0) {
        return fail(s, OTA_STREAM_INVALID);
    }
    if (s->cfg.has_sha) {
        uint8_t got[32];
        s->cfg.sha->finish(s->cfg.sha->ctx, got);
        if (memcmp(got, s->cfg.sha256, sizeof(got)) != 0) {
            return fail(s, OTA_STREAM_SHA_MISMATCH);
        }
    }
    if (s->ops->select && s->ops->select(s->ops->ctx) != 0) {
        return fail(s, OTA_STREAM_SELECT);
    }
    return OTA_STREAM_OK;
}

const char *ota_stream_err_name(ota_stream_err_t e)
{
    switch (e) {
    case OTA_STREAM_OK:           return "ok";
    case OTA_STREAM_TOO_LARGE:    return "too_large";
    case OTA_STREAM_IMAGE:        return "image";
    case OTA_STREAM_REV_MISMATCH: return "chip_rev_mismatch";
    case OTA_STREAM_BEGIN:        return "begin_failed";
    case OTA_STREAM_WRITE:        return "write_failed";
    case OTA_STREAM_SHORT:        return "transfer_incomplete";
    case OTA_STREAM_INVALID:      return "image_invalid";
    case OTA_STREAM_SHA_MISMATCH: return "sha_mismatch";
    case OTA_STREAM_SELECT:       return "select_failed";
    }
    return "?";
}
