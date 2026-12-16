/*
 * Derived from libldac (components/ldac/libldac, Sony Corporation, Apache
 * License 2.0, see libldac/LICENSE and libldac/NOTICE): src/bitalloc_ldac.c.
 * Modified for this project.
 */
/*
 * alloc_bits_ldac() for gradient mode 0: the library's search (libldac
 * bitalloc_ldac.c, Sony Corporation, Apache License 2.0), step for step,
 * with the word-length passes only counting bits (port/ldac_bitalloc.h)
 * and the word lengths of the last candidate stored where the library
 * reads them. Included by port/ldaclib.c right after the vendored
 * bitalloc_ldac.c, whose static search functions it calls.
 */

#ifndef LDAC_BITALLOC_TOP_H
#define LDAC_BITALLOC_TOP_H

#undef alloc_bits_ldac

/*
 * adjust_remain_bits_ldac() for gradient mode 0. The library searches the
 * number of units that get one more word-length step with a binary search
 * of about five steps, and every step recomputes and stores the word
 * lengths and bit cost of all units of both channels. The cost of a count
 * n is the cost of no extra step plus the sum of the extra steps' costs
 * of the first n units, so one pass computes those per-unit differences
 * and every search step is one prefix sum; the word lengths are stored
 * once, for the count found (the count of the library's last pass). Bit
 * counts, word lengths, a_tmp and nadjqus are the library's.
 */
static void adjust_remain_bits_port(AB *p_ab, int *p_nbits_spec, int *p_nadjqus)
{
    int ich, iqu, is, end, v, t, g, idwl2;
    int nbits_fix = 0, nbits_base = 0, nbits_spec;
    int nbits_avail = p_ab->nbits_avail;
    int step = LDAC_MAXNADJQUS>>1;
    int nadjqus = LDAC_MAXNADJQUS>>1;
    int nchs = p_ab->blk_nchs;
    int nqus = min_ldac(LDAC_MAXNADJQUS, p_ab->nqus);
    const int *p_grad = p_ab->a_grad;
    int a_sum[LDAC_MAXNADJQUS+1];   /* a_sum[n]: cost of the extra step of units 0..n-1 */
    int a_dif[LDAC_MAXNADJQUS];
    const short *p_cost;

    for (iqu = 0; iqu < nqus; iqu++) {
        a_dif[iqu] = 0;
    }
    for (ich = 0; ich < nchs; ich++) {
        AC *p_ac = p_ab->ap_ac[ich];
        const int *p_idsf = p_ac->a_idsf;
        const int *p_idwl1 = p_ac->a_idwl1;
        const int *p_idwl2 = p_ac->a_idwl2;
        int *p_tmp = p_ac->a_tmp;

        iqu = 0;
        for (is = 0; is < 4 && iqu < nqus; is++) {
            p_cost = ga_port_cost_ldac[is];
            end = ga_port_idsp_end_ldac[is];
            end = end < nqus ? end : nqus;
            for (; iqu < end; iqu++) {
                nbits_fix += p_cost[p_idwl1[iqu] + p_idwl2[iqu]];
                t = p_idsf[iqu] + p_grad[iqu];
                t = t < LDAC_MINIDWL1 ? LDAC_MINIDWL1 : t;
                p_tmp[iqu] = t;
                v = t > LDAC_PORT_VMAX ? LDAC_PORT_VMAX : t;
                g = t + 1 > LDAC_PORT_VMAX ? LDAC_PORT_VMAX : t + 1;
                nbits_base += p_cost[v];
                a_dif[iqu] += p_cost[g] - p_cost[v];
            }
        }
    }
    a_sum[0] = 0;
    for (iqu = 0; iqu < nqus; iqu++) {
        a_sum[iqu+1] = a_sum[iqu] + a_dif[iqu];
    }

#define LDAC_PORT_ADJ_BITS(n) (nbits_base + a_sum[(n) < 0 ? 0 : (n) > nqus ? nqus : (n)])
    nbits_fix = *p_nbits_spec - nbits_fix;
    nbits_spec = nbits_fix + LDAC_PORT_ADJ_BITS(nadjqus);

    while (step > 1) {
        step >>= 1;

        if (nbits_spec < nbits_avail) {
            nadjqus += step;
            if (nadjqus > p_ab->nqus) {
                nadjqus = p_ab->nqus;
            }
        }
        else if (nbits_spec > nbits_avail) {
            nadjqus -= step;
        }
        else {
            if (nadjqus > p_ab->nqus) {
                nadjqus = p_ab->nqus;
            }
            break;
        }
        nbits_spec = nbits_fix + LDAC_PORT_ADJ_BITS(nadjqus);
    }

    if (nbits_spec > nbits_avail) {
        nadjqus--;
        nbits_spec = nbits_fix + LDAC_PORT_ADJ_BITS(nadjqus);
    }
#undef LDAC_PORT_ADJ_BITS

    /* The word lengths of the count found, as the library's last pass stores them. */
    for (ich = 0; ich < nchs; ich++) {
        AC *p_ac = p_ab->ap_ac[ich];
        const int *p_tmp = p_ac->a_tmp;
        int *p_idwl1 = p_ac->a_idwl1;
        int *p_idwl2 = p_ac->a_idwl2;

        for (iqu = 0; iqu < nqus; iqu++) {
            v = p_tmp[iqu] + (iqu < nadjqus);
            idwl2 = v - LDAC_MAXIDWL1;
            idwl2 = idwl2 < 0 ? 0 : idwl2;
            p_idwl1[iqu] = v > LDAC_MAXIDWL1 ? LDAC_MAXIDWL1 : v;
            p_idwl2[iqu] = idwl2 > LDAC_MAXIDWL2 ? LDAC_MAXIDWL2 : idwl2;
        }
    }

    *p_nadjqus = nadjqus;
    *p_nbits_spec = nbits_spec;
}

static int alloc_bits_port(AB *p_ab)
{
    int nbits_avail, nbits_side = 0, nbits_spec = 0;
    int nbits_ab = p_ab->nbits_ab;

    nbits_side = encode_side_info_ldac(p_ab);
    p_ab->nbits_avail = nbits_avail = nbits_ab - nbits_side;

    nbits_spec = ldac_port_block_a_count(p_ab, p_ab->nqus);

    if (nbits_spec > nbits_avail) {
        decrease_offset_low_ldac(p_ab, LDAC_UPPER_NOISE_LEVEL, &nbits_spec);

        decrease_offset_high_ldac(p_ab, &nbits_spec);

        decrease_offset_low_ldac(p_ab, LDAC_MAXGRADOS, &nbits_spec);

        while ((nbits_spec > nbits_avail) && (p_ab->nbands > LDAC_BAND_OFFSET)) {
            /* The units above the reduced count keep this candidate's word lengths. */
            ldac_port_store_wl(p_ab, p_ab->nqus);
            p_ab->nbands--;
            p_ab->nqus = ga_nqus_ldac[p_ab->nbands];

            nbits_side = encode_side_info_ldac(p_ab);
            p_ab->nbits_avail = nbits_avail = nbits_ab - nbits_side;

            nbits_spec = ldac_port_block_a_count(p_ab, p_ab->nqus);
        }
    }

    if (nbits_spec < nbits_avail) {
        increase_offset_low_ldac(p_ab, &nbits_spec);

        increase_qu_low_0_ldac(p_ab, &nbits_spec);
    }

    /* The last candidate's word lengths, which the adjustment reads. */
    ldac_port_store_wl(p_ab, p_ab->nqus);

    p_ab->nadjqus = 0;
    adjust_remain_bits_port(p_ab, &nbits_spec, &p_ab->nadjqus);

    if (nbits_spec > nbits_avail) {
        *p_ab->p_error_code = LDAC_ERR_BIT_ALLOCATION;
        return LDAC_FALSE;
    }
    p_ab->nbits_spec = nbits_spec;
    p_ab->nbits_used = nbits_spec + nbits_side;

    return LDAC_TRUE;
}

#if defined(LDAC_PORT_CHECK_ALLOC) && LDAC_PORT_CHECK_ALLOC
/* Both allocations on the same input; abort on any difference in the block's or channels' state. */
static int alloc_bits_checked(AB *p_ab)
{
    AB ab_ref = *p_ab;
    AC ac_ref[2];
    int err_ref = *p_ab->p_error_code;
    int ich, r, r_ref, err;

    ldac_port_check_cost();
    for (ich = 0; ich < p_ab->blk_nchs; ich++) {
        ac_ref[ich] = *p_ab->ap_ac[ich];
        ab_ref.ap_ac[ich] = &ac_ref[ich];
    }
    ab_ref.p_error_code = &err_ref;

    s_port_alloc_stock_only = 1;
    s_port_sfc_stock_only = 1;
    r_ref = alloc_bits_ldac_stock(&ab_ref);
    s_port_sfc_stock_only = 0;
    s_port_alloc_stock_only = 0;
    r = alloc_bits_port(p_ab);
    err = *p_ab->p_error_code;

    ab_ref.ap_ac[0] = p_ab->ap_ac[0];
    ab_ref.ap_ac[1] = p_ab->ap_ac[1];
    ab_ref.p_error_code = p_ab->p_error_code;
    if (r != r_ref || err != err_ref || memcmp(&ab_ref, p_ab, sizeof(ab_ref)) != 0) {
        fprintf(stderr, "ldac port: bit allocation block state differs\n");
        abort();
    }
    for (ich = 0; ich < p_ab->blk_nchs; ich++) {
        ac_ref[ich].p_ab = p_ab->ap_ac[ich]->p_ab;
        if (memcmp(&ac_ref[ich], p_ab->ap_ac[ich], sizeof(AC)) != 0) {
            fprintf(stderr, "ldac port: bit allocation channel %d state differs\n", ich);
            abort();
        }
    }
    return r;
}
#endif

DECLFUNC int alloc_bits_ldac(AB *p_ab)
{
#if defined(LDAC_PORT_PROFILE) && LDAC_PORT_PROFILE
    if (ldac_prof_variant & LDAC_PROF_V_STOCK_ALLOC) {
        return alloc_bits_ldac_stock(p_ab);
    }
#endif
    if (p_ab->grad_mode != LDAC_MODE_0) {
        return alloc_bits_ldac_stock(p_ab);
    }
#if defined(LDAC_PORT_CHECK_ALLOC) && LDAC_PORT_CHECK_ALLOC
    return alloc_bits_checked(p_ab);
#else
    return alloc_bits_port(p_ab);
#endif
}

#endif /* LDAC_BITALLOC_TOP_H */
