/*
 * Derived from libldac (components/ldac/libldac, Sony Corporation, Apache
 * License 2.0, see libldac/LICENSE and libldac/NOTICE): src/bitalloc_ldac.c.
 * Modified for this project.
 */
/*
 * The bit allocation's search (alloc_bits_ldac and its word-length pass
 * encode_audio_block_a_ldac) for gradient mode 0, the mode of every quality
 * level the bridge uses. Included once, by port/ldaclib.c, right before the
 * vendored bitalloc_ldac.c; ldac_bitalloc_top.h, right after it, provides
 * alloc_bits_ldac().
 *
 * The allocation searches the gradient offsets and runs the word-length
 * pass for every candidate, a dozen times or more per frame; each pass
 * derives every quantisation unit's two word lengths, stores them and adds
 * up their bit cost from two tables and a multiply. Only the bit count of
 * a candidate steers the search; the stored word lengths are read only
 * after it, and only those of the last candidate. Here:
 *
 * - the search passes only count: one table, built from the library's
 *   tables, gives a unit's cost for its clamped sum of scale factor index
 *   and gradient, for each of the four unit sizes; both channels are
 *   counted in one loop, so the gradient is read once per unit;
 * - the word lengths are stored once, from the last candidate, at the two
 *   points where the library reads them: before the band count is reduced
 *   (the units above the new count keep these values, as in the library)
 *   and before the remaining bits are adjusted.
 *
 * Bit counts, word lengths, the gradient array and the bitstream are the
 * same integers as the library's. The host build (LDAC_PORT_CHECK_ALLOC)
 * runs the library's allocation on a copy of the block for every frame and
 * aborts on any difference in the block's or the channels' state. The
 * other gradient modes go to the library's functions.
 *
 * The library's definition is renamed encode_audio_block_a_ldac_stock() by
 * patches/0002; port/ldaclib.c maps the library's calls to
 * encode_audio_block_a_port() below.
 */

#ifndef LDAC_BITALLOC_H
#define LDAC_BITALLOC_H

static int encode_audio_block_a_ldac_stock(AB *, int);

/* Gradient curve of the current parameters into p_ab->a_grad[0..hqu) (as the library). */
static void ldac_port_grad(AB *p_ab, int hqu)
{
    int iqu, tmp;
    int grad_qu_l = p_ab->grad_qu_l;
    int grad_qu_h = p_ab->grad_qu_h;
    int grad_os_l = p_ab->grad_os_l;
    int grad_os_h = p_ab->grad_os_h;
    int *p_grad = p_ab->a_grad;
    const unsigned char *p_t;

    tmp = grad_qu_h - grad_qu_l;

    for (iqu = 0; iqu < grad_qu_h; iqu++) {
        p_grad[iqu] = -grad_os_l;
    }
    for (iqu = grad_qu_h; iqu < hqu; iqu++) {
        p_grad[iqu] = -grad_os_h;
    }

    if (tmp > 0) {
        p_t = gaa_resamp_grad_ldac[tmp-1];

        tmp = grad_os_h - grad_os_l;
        if (tmp > 0) {
            tmp = tmp-1;
            for (iqu = grad_qu_l; iqu < grad_qu_h; iqu++) {
                p_grad[iqu] -= ((*p_t++ * tmp) >> 8) + 1;
            }
        }
        else if (tmp < 0) {
            tmp = -tmp-1;
            for (iqu = grad_qu_l; iqu < grad_qu_h; iqu++) {
                p_grad[iqu] += ((*p_t++ * tmp) >> 8) + 1;
            }
        }
    }
}

/*
 * Mode 0 word lengths of one unit: v = idsf + grad, at least LDAC_MINIDWL1;
 * idwl1 = min(v, LDAC_MAXIDWL1), idwl2 the excess up to LDAC_MAXIDWL2.
 * Every v of 30 or more gives the same pair as 30.
 */
#define LDAC_PORT_VMAX (LDAC_MAXIDWL1 + LDAC_MAXIDWL2)

/* Word lengths of the current gradient into both channels (mode 0, as the library). */
static void ldac_port_store_wl(AB *p_ab, int hqu)
{
    int ich, iqu, v, idwl2;
    const int *p_grad = p_ab->a_grad;

    for (ich = 0; ich < p_ab->blk_nchs; ich++) {
        AC *p_ac = p_ab->ap_ac[ich];
        const int *p_idsf = p_ac->a_idsf;
        int *p_idwl1 = p_ac->a_idwl1;
        int *p_idwl2 = p_ac->a_idwl2;

        for (iqu = 0; iqu < hqu; iqu++) {
            v = p_idsf[iqu] + p_grad[iqu];
            v = v < LDAC_MINIDWL1 ? LDAC_MINIDWL1 : v;
            idwl2 = v - LDAC_MAXIDWL1;
            idwl2 = idwl2 < 0 ? 0 : idwl2;
            p_idwl1[iqu] = v > LDAC_MAXIDWL1 ? LDAC_MAXIDWL1 : v;
            p_idwl2[iqu] = idwl2 > LDAC_MAXIDWL2 ? LDAC_MAXIDWL2 : idwl2;
        }
    }
}

/*
 * Bits of one unit of size class idsp (2 << idsp spectra) for the clamped
 * v: gaa_ndim_wls_ldac[idsp][idwl1] + ga_wl_ldac[idwl2] * ga_nsps_ldac[iqu].
 * The host build checks every entry against the library's tables
 * (ldac_port_check_cost()).
 */
static const short ga_port_cost_ldac[4][LDAC_PORT_VMAX + 2] = {
    {0, 3, 6, 8, 10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30, 32, 36, 38, 40, 42, 44, 46, 48, 50, 52, 54, 56, 58, 60, 62, 64, 64},
    {0, 7, 12, 16, 20, 24, 28, 32, 36, 40, 44, 48, 52, 56, 60, 64, 72, 76, 80, 84, 88, 92, 96, 100, 104, 108, 112, 116, 120, 124, 128, 128},
    {0, 14, 24, 32, 40, 48, 56, 64, 72, 80, 88, 96, 104, 112, 120, 128, 144, 152, 160, 168, 176, 184, 192, 200, 208, 216, 224, 232, 240, 248, 256, 256},
    {0, 28, 48, 64, 80, 96, 112, 128, 144, 160, 176, 192, 208, 224, 240, 256, 288, 304, 320, 336, 352, 368, 384, 400, 416, 432, 448, 464, 480, 496, 512, 512},
};

/* First unit after each size class (ga_idsp_ldac is 0, 1, 2, 3 in these runs). */
static const unsigned char ga_port_idsp_end_ldac[4] = { 8, 20, 24, LDAC_MAXNQUS };

/* Bit count of the current gradient parameters, mode 0; writes only p_ab->a_grad. */
static int ldac_port_block_a_count(AB *p_ab, int hqu)
{
    int is, iqu = 0, end, v0, v1, g, nbits = 0;
    const int *p_grad = p_ab->a_grad;
    const int *p_idsf0 = p_ab->ap_ac[0]->a_idsf;
    const int *p_idsf1 = p_ab->ap_ac[p_ab->blk_nchs > 1]->a_idsf;
    const short *p_cost;

    ldac_port_grad(p_ab, hqu);

    for (is = 0; is < 4 && iqu < hqu; is++) {
        p_cost = ga_port_cost_ldac[is];
        end = ga_port_idsp_end_ldac[is];
        end = end < hqu ? end : hqu;
        if (p_ab->blk_nchs > 1) {
            for (; iqu < end; iqu++) {
                g = p_grad[iqu];
                v0 = p_idsf0[iqu] + g;
                v1 = p_idsf1[iqu] + g;
                v0 = v0 < LDAC_MINIDWL1 ? LDAC_MINIDWL1 : v0;
                v1 = v1 < LDAC_MINIDWL1 ? LDAC_MINIDWL1 : v1;
                v0 = v0 > LDAC_PORT_VMAX ? LDAC_PORT_VMAX : v0;
                v1 = v1 > LDAC_PORT_VMAX ? LDAC_PORT_VMAX : v1;
                nbits += p_cost[v0] + p_cost[v1];
            }
        }
        else {
            for (; iqu < end; iqu++) {
                v0 = p_idsf0[iqu] + p_grad[iqu];
                v0 = v0 < LDAC_MINIDWL1 ? LDAC_MINIDWL1 : v0;
                v0 = v0 > LDAC_PORT_VMAX ? LDAC_PORT_VMAX : v0;
                nbits += p_cost[v0];
            }
        }
    }

    return nbits;
}

#if defined(LDAC_PORT_CHECK_ALLOC) && LDAC_PORT_CHECK_ALLOC
#include <stdio.h>
#include <stdlib.h>
/* Set while the check runs the library's allocation: every pass is the library's. */
static int s_port_alloc_stock_only;

static void ldac_port_check_cost(void)
{
    static int checked;
    int idsp, iqu, v, idwl1, idwl2;

    if (checked) {
        return;
    }
    for (iqu = 0; iqu < LDAC_MAXNQUS; iqu++) {
        idsp = ga_idsp_ldac[iqu];
        if ((iqu < ga_port_idsp_end_ldac[idsp] && (idsp == 0 || iqu >= ga_port_idsp_end_ldac[idsp-1])) == 0
                || ga_nsps_ldac[iqu] != (2 << idsp)) {
            fprintf(stderr, "ldac port: unit size classes differ at unit %d\n", iqu);
            abort();
        }
    }
    for (idsp = 0; idsp < 4; idsp++) {
        for (v = LDAC_MINIDWL1; v <= LDAC_PORT_VMAX; v++) {
            idwl1 = v > LDAC_MAXIDWL1 ? LDAC_MAXIDWL1 : v;
            idwl2 = v - LDAC_MAXIDWL1 < 0 ? 0 : v - LDAC_MAXIDWL1;
            if (ga_port_cost_ldac[idsp][v] != gaa_ndim_wls_ldac[idsp][idwl1] + ga_wl_ldac[idwl2] * (2 << idsp)) {
                fprintf(stderr, "ldac port: bit cost table differs at %d/%d\n", idsp, v);
                abort();
            }
        }
    }
    checked = 1;
}
#endif

/* The word-length pass as the library's calls reach it. */
static int encode_audio_block_a_port(
AB *p_ab,
int hqu)
{
#if defined(LDAC_PORT_PROFILE) && LDAC_PORT_PROFILE
    if (ldac_prof_variant & LDAC_PROF_V_STOCK_ALLOC) {
        return encode_audio_block_a_ldac_stock(p_ab, hqu);
    }
#endif
#if defined(LDAC_PORT_CHECK_ALLOC) && LDAC_PORT_CHECK_ALLOC
    if (s_port_alloc_stock_only) {
        return encode_audio_block_a_ldac_stock(p_ab, hqu);
    }
#endif
    if (p_ab->grad_mode != LDAC_MODE_0) {
        return encode_audio_block_a_ldac_stock(p_ab, hqu);
    }
    return ldac_port_block_a_count(p_ab, hqu);
}

/* The library's alloc_bits_ldac() under another name; port/ldac_bitalloc_top.h provides it. */
static int alloc_bits_ldac_stock(AB *);
#define alloc_bits_ldac alloc_bits_ldac_stock

#endif /* LDAC_BITALLOC_H */
