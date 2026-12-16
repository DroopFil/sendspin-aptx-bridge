/*
 * Derived from libldac (components/ldac/libldac, Sony Corporation, Apache
 * License 2.0, see libldac/LICENSE and libldac/NOTICE): src/bitalloc_sub_ldac.c.
 * Modified for this project.
 */
/*
 * The scale factor coding choice of the first channel (libldac
 * bitalloc_sub_ldac.c, Sony Corporation, Apache License 2.0), with modes 0
 * and 1 sharing one pass. The library prices mode 0 and mode 1 one after
 * the other; both walk the eight weight tables and take the minimum and
 * maximum of the weighted scale factor indexes over all units, so the
 * second walk repeats the first one's work. Here one walk gives both: mode
 * 0's code lengths and differences (a_tmp keeps the last table's, as in
 * the library) and mode 1's fixed-length cost from the same range. The
 * other channel goes to the library's functions. Results and channel
 * state are the library's; the host build (LDAC_PORT_CHECK_ALLOC) compares
 * the whole allocation with the library's for every frame.
 *
 * Included by port/ldaclib.c right after the patched bitalloc_sub_ldac.c,
 * whose definition patches/0002 renames encode_scale_factor_ldac_stock();
 * the library's call in encode_side_info_ldac() reaches
 * encode_scale_factor_port() through the macro port/ldaclib.c sets around
 * that include.
 */
#ifndef LDAC_SFC_H
#define LDAC_SFC_H

#if defined(LDAC_PORT_PROFILE) && LDAC_PORT_PROFILE
extern unsigned ldac_prof_variant;
#endif

static int encode_scale_factor_01_port(AC *p_ac, SFCINF *p_sfc0, int *p_nbits1, SFCINF *p_sfc1)
{
    HCENC *p_hcsf;
    int iqu, iwt;
    int nqus = p_ac->p_ab->nqus;
    int nbits0 = LDAC_MAXBITNUM, nbits1 = LDAC_MAXBITNUM;
    int bitlen, vmin, vmax, val0, val1, b1;
    int *p_idsf = p_ac->a_idsf;
    int *p_idsf_dif = p_ac->a_tmp;
    const unsigned char *p_tbl;

    for (iwt = 0; iwt < LDAC_NSFCWTBL; iwt++) {
        p_tbl = gaa_sfcwgt_ldac[iwt];
        vmin = vmax = val0 = p_idsf[0] + p_tbl[0];
        for (iqu = 1; iqu < nqus; iqu++) {
            val1 = p_idsf[iqu] + p_tbl[iqu];
            if (vmin > val1) {
                vmin = val1;
            }
            if (vmax < val1) {
                vmax = val1;
            }
            p_idsf_dif[iqu] = val1 - val0;
            val0 = val1;
        }

        /* Mode 1 (encode_scale_factor_1_ldac()) from the same range. */
        bitlen = sa_bitlen_maxdif_1_ldac[(vmax-vmin)>>1];
        b1 = bitlen > 4 ? LDAC_SFCBLENBITS : LDAC_SFCBLENBITS + LDAC_IDSFBITS + LDAC_SFCWTBLBITS;
        b1 += bitlen * nqus;
        if (nbits1 > b1) {
            p_sfc1->bitlen = bitlen;
            p_sfc1->offset = vmin;
            p_sfc1->weight = iwt;
            nbits1 = b1;
        }

        /* Mode 0 (encode_scale_factor_0_ldac()). */
        val1 = bitlen = sa_bitlen_maxdif_0_ldac[(vmax-vmin)>>1];
        p_hcsf = ga_hcenc_sf0_ldac + (bitlen-LDAC_MINSFCBLEN_0);
        for (iqu = 1; iqu < nqus; iqu++) {
            val0 = p_idsf_dif[iqu] & p_hcsf->mask;
            val1 += hc_len_ldac(p_hcsf->p_tbl+val0);
        }
        if (nbits0 > val1) {
            p_sfc0->bitlen = bitlen;
            p_sfc0->offset = vmin;
            p_sfc0->weight = iwt;
            nbits0 = val1;
        }
    }
    *p_nbits1 = nbits1;
    return nbits0 + LDAC_SFCBLENBITS + LDAC_IDSFBITS + LDAC_SFCWTBLBITS;
}

static int encode_scale_factor_port(AC *p_ac)
{
    SFCINF a_sfcinf[LDAC_NSFCMODE];
    SFCINF *p_sfcinf;
    int nbits, sfc_mode;
    int a_nbits[LDAC_NSFCMODE];

#if defined(LDAC_PORT_PROFILE) && LDAC_PORT_PROFILE
    if (ldac_prof_variant & LDAC_PROF_V_STOCK_ALLOC) {
        return encode_scale_factor_ldac_stock(p_ac);
    }
#endif
#if defined(LDAC_PORT_CHECK_ALLOC) && LDAC_PORT_CHECK_ALLOC
    if (s_port_sfc_stock_only) {
        return encode_scale_factor_ldac_stock(p_ac);
    }
#endif
    if (p_ac->ich != 0) {
        return encode_scale_factor_ldac_stock(p_ac);
    }
    a_nbits[LDAC_MODE_0] = encode_scale_factor_01_port(p_ac, a_sfcinf+LDAC_MODE_0, &a_nbits[LDAC_MODE_1],
                                                       a_sfcinf+LDAC_MODE_1);

    p_ac->sfc_mode = sfc_mode = get_minimum_id_ldac(a_nbits, LDAC_MODE_1+1);
    p_sfcinf = a_sfcinf + sfc_mode;
    p_ac->sfc_bitlen = p_sfcinf->bitlen;
    p_ac->sfc_offset = p_sfcinf->offset;
    p_ac->sfc_weight = p_sfcinf->weight;
    nbits = a_nbits[sfc_mode] + LDAC_SFCMODEBITS;

    return nbits;
}

#endif /* LDAC_SFC_H */
