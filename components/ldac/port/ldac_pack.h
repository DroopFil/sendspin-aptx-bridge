/*
 * Derived from libldac (components/ldac/libldac, Sony Corporation, Apache
 * License 2.0, see libldac/LICENSE and libldac/NOTICE): src/pack_ldac.c and
 * src/ldaclib_api.c.
 * Modified for this project.
 */
/*
 * Frame packing (libldac pack_ldac.c and ldaclib_api.c, Sony Corporation,
 * Apache License 2.0) that writes nothing outside the frame.
 *
 * The library stores a field by ORing its first octet into the stream and
 * writing the next two whole, whatever the field's length. Inside a frame
 * those two octets are cleared octets the next fields fill; at the end of a
 * frame, the last fill octet's store writes two octets behind the frame,
 * into whatever follows it in memory: the next frame's place, the end of a
 * packet buffer, or a heap block's neighbour. Here the port's entry points
 * set the end of the area being packed (a frame, or a frame header), and
 * every store stops there. Inside the area the octets are the library's.
 *
 * Spectra and residuals are packed with a bit writer that keeps the
 * pending bits in a register. The library stores every field on its own:
 * it reads the position, ORs the field's first byte into the stream and
 * writes the next two, and stores the position back, a few hundred times
 * per channel and frame. Here the fields of a whole spectrum or residual
 * pass go into an accumulator and leave it a byte at a time. The bytes are
 * the library's: the first byte is ORed as the library ORs it, every later
 * byte is written whole, and the two bytes the library's last field writes
 * past its end are cleared as it clears them, up to the end of the area.
 *
 * Included by port/ldaclib.c right after the patched pack_ldac.c, whose
 * definitions patches/0002 renames to the _stock functions (the benchmark
 * profile's alternative) and whose calls reach the port through the macros
 * port/ldaclib.c sets around that include. The library's ldaclib_encode()
 * and ldaclib_set_frame_header() are renamed _lib by the same patch; the
 * port's versions below wrap them.
 */
#ifndef LDAC_PACK_H
#define LDAC_PACK_H

#if defined(LDAC_PORT_PROFILE) && LDAC_PORT_PROFILE
extern unsigned ldac_prof_variant;
#endif

/* The library's pack_store_ldac(), stopping at s_port_pack_end (none: no limit). */
static void pack_store_port(int idata, int nbits, STREAM *p_block, int *p_loc)
{
    STREAM *p = p_block + (*p_loc >> LDAC_LOC_SHIFT);
    const STREAM *end = s_port_pack_end;
    unsigned int tmp = ((unsigned int)idata << (24 - nbits)) & 0xffffff;

    tmp >>= *p_loc & LDAC_LOC_MASK;
    *p_loc += nbits;
    if (end == NULL || p + 2 < end) {
        p[0] |= (STREAM)(tmp >> 16);
        p[1] = (STREAM)(tmp >> 8);
        p[2] = (STREAM)tmp;
        return;
    }
    if (p < end) {
        p[0] |= (STREAM)(tmp >> 16);
    }
    if (p + 1 < end) {
        p[1] = (STREAM)(tmp >> 8);
    }
}

/* The library's ldaclib_encode() with the frame as the packing area. */
LDAC_RESULT ldaclib_encode(HANDLE_LDAC hData, char *ap_pcm[], LDAC_SMPL_FMT_T sample_format, unsigned char *p_stream,
                           int *p_nbytes_used)
{
    LDAC_RESULT r;

    s_port_pack_end = (STREAM *)p_stream + hData->sfinfo.cfg.frame_length;
    r = ldaclib_encode_lib(hData, ap_pcm, sample_format, p_stream, p_nbytes_used);
    s_port_pack_end = NULL;
    return r;
}

/* The library's ldaclib_set_frame_header() with the header as the packing area. */
LDAC_RESULT ldaclib_set_frame_header(HANDLE_LDAC hData, unsigned char *p_stream, int smplrate_id, int chconfig_id,
                                     int frame_length, int frame_status)
{
    LDAC_RESULT r;

    s_port_pack_end = (STREAM *)p_stream + LDAC_FRMHDRBYTES;
    r = ldaclib_set_frame_header_lib(hData, p_stream, smplrate_id, chconfig_id, frame_length, frame_status);
    s_port_pack_end = NULL;
    return r;
}

typedef struct {
    STREAM *p;          /* next byte to write */
    uint32_t acc;       /* pending bits, the newest lowest */
    int n;              /* pending bit count, below 8 between fields */
    int first;          /* the next byte is the first: ORed */
    int loc, last;      /* bit position; start of the last field */
    STREAM *end;        /* end of the packing area */
} ldac_bw_t;

/* One finished byte; nothing at or past the end of the area. */
static inline void ldac_bw_byte(ldac_bw_t *w, STREAM b)
{
    if (w->p < w->end) {
        if (w->first) {
            *w->p |= b;
        }
        else {
            *w->p = b;
        }
    }
    w->first = 0;
    w->p++;
}

static inline void ldac_bw_init(ldac_bw_t *w, STREAM *p_block, int loc)
{
    w->p = p_block + (loc >> LDAC_LOC_SHIFT);
    w->n = loc & LDAC_LOC_MASK;
    w->acc = 0;
    w->first = 1;
    w->loc = loc;
    w->last = -1;
    /* Without an area (not reached through the port's entry points): the library's own extent. */
    w->end = s_port_pack_end != NULL ? s_port_pack_end : (STREAM *)UINTPTR_MAX;
}

static inline void ldac_bw_put(ldac_bw_t *w, int idata, int nbits)
{
    w->last = w->loc;
    w->loc += nbits;
    w->acc = (w->acc << nbits) | ((uint32_t)idata & ((1u << nbits) - 1u));
    w->n += nbits;
    while (w->n >= 8) {
        w->n -= 8;
        ldac_bw_byte(w, (STREAM)(w->acc >> w->n));
    }
}

/* The last partial byte, and the bytes the library's last field writes past its end, inside the area. */
static inline void ldac_bw_end(ldac_bw_t *w, STREAM *p_block, int *p_loc)
{
    STREAM *p_end;

    if (w->last < 0) {
        return;   /* no field */
    }
    if (w->n > 0) {
        ldac_bw_byte(w, (STREAM)(w->acc << (8 - w->n)));
    }
    p_end = p_block + (w->last >> LDAC_LOC_SHIFT) + 3;
    if (p_end > w->end) {
        p_end = w->end;
    }
    while (w->p < p_end) {
        *w->p++ = 0;
    }
    *p_loc = w->loc;
}

static void pack_spectrum_port(AC *p_ac, STREAM *p_stream, int *p_loc)
{
    int iqu, isp, i;
    int lsp, hsp;
    int nqus = p_ac->p_ab->nqus;
    int nsps, idwl1, wl, val;
    ldac_bw_t w;

#if defined(LDAC_PORT_PROFILE) && LDAC_PORT_PROFILE
    if (ldac_prof_variant & LDAC_PROF_V_STOCK_PACK) {
        pack_spectrum_ldac_stock(p_ac, p_stream, p_loc);
        return;
    }
#endif
    ldac_bw_init(&w, p_stream, *p_loc);
    for (iqu = 0; iqu < nqus; iqu++) {
        lsp = ga_isp_ldac[iqu];
        hsp = ga_isp_ldac[iqu+1];
        nsps = ga_nsps_ldac[iqu];
        idwl1 = p_ac->a_idwl1[iqu];
        wl = ga_wl_ldac[idwl1];
        if (idwl1 == 1) {
            isp = lsp;
            if (nsps == 2) {
                val  = (p_ac->a_qspec[isp  ]+1) << 2;
                val += (p_ac->a_qspec[isp+1]+1);
                ldac_bw_put(&w, ga_2dimenc_spec_ldac[val], LDAC_2DIMSPECBITS);
            }
            else {
                for (i = 0; i < nsps>>2; i++, isp+=4) {
                    val  = (p_ac->a_qspec[isp  ]+1) << 6;
                    val += (p_ac->a_qspec[isp+1]+1) << 4;
                    val += (p_ac->a_qspec[isp+2]+1) << 2;
                    val += (p_ac->a_qspec[isp+3]+1);
                    ldac_bw_put(&w, ga_4dimenc_spec_ldac[val], LDAC_4DIMSPECBITS);
                }
            }
        }
        else {
            for (isp = lsp; isp < hsp; isp++) {
                ldac_bw_put(&w, p_ac->a_qspec[isp], wl);
            }
        }
    }
    ldac_bw_end(&w, p_stream, p_loc);
}

static void pack_residual_port(AC *p_ac, STREAM *p_stream, int *p_loc)
{
    int iqu, isp;
    int lsp, hsp;
    int nqus = p_ac->p_ab->nqus;
    int idwl2, wl;
    ldac_bw_t w;

#if defined(LDAC_PORT_PROFILE) && LDAC_PORT_PROFILE
    if (ldac_prof_variant & LDAC_PROF_V_STOCK_PACK) {
        pack_residual_ldac_stock(p_ac, p_stream, p_loc);
        return;
    }
#endif
    ldac_bw_init(&w, p_stream, *p_loc);
    for (iqu = 0; iqu < nqus; iqu++) {
        idwl2 = p_ac->a_idwl2[iqu];
        if (idwl2 > 0) {
            lsp = ga_isp_ldac[iqu];
            hsp = ga_isp_ldac[iqu+1];
            wl = ga_wl_ldac[idwl2];
            for (isp = lsp; isp < hsp; isp++) {
                ldac_bw_put(&w, p_ac->a_rspec[isp], wl);
            }
        }
    }
    ldac_bw_end(&w, p_stream, p_loc);
}

#endif /* LDAC_PACK_H */
