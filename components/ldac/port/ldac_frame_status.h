/*
 * Derived from libldac (components/ldac/libldac, Sony Corporation, Apache
 * License 2.0, see libldac/LICENSE and libldac/NOTICE): src/sigana_ldac.c.
 * Modified for this project.
 */
/*
 * The frame analysis of the float build (ana_frame_status_ldac), computing
 * only what decides the frame status. Included once, by port/ldaclib.c,
 * after the vendored sigana_ldac.c, whose own function is compiled under
 * the name ana_frame_status_ldac_stock.
 *
 * The library's analysis computes, for every channel of every frame, a
 * pseudo spectrum of 128 lines (one square root each), its centroid (a
 * division), the energy of its lowest lines and the zero crossings of the
 * time signal. The centroid only matters for a channel whose low-band
 * energy is above the lowest threshold and whose signal crosses zero often
 * (at least LDAC_TH_ZCROSNUM times in the window), which is rare in music;
 * otherwise the square roots are work whose result is never read, and on
 * a core without a hardware square root they cost a large part of the
 * encoder's time. Here the low-band energy and the zero crossings come first,
 * with the same expressions in the same order, and the pseudo spectrum and
 * its centroid are computed (by the library's own functions) only when the
 * status depends on them. Status and analysis counter are therefore the
 * same as the library's for every input: the output is bit-identical.
 *
 * LDAC_PORT_CHECK_STATUS (host tests): every frame is analysed both ways
 * and the program aborts if status or counter differ.
 */

#ifndef LDAC_FRAME_STATUS_H
#define LDAC_FRAME_STATUS_H

/* The low-band energy as calc_mdct_pseudo_spectrum_ldac() sums it. */
static SCALAR calc_low_energy_ldac(
const SCALAR *p_spec)
{
    int isp;
    SCALAR low_energy, tmp;
    SCALAR y0, y1, y2;

    y1 = p_spec[0];
    y2 = p_spec[1];
    tmp = y1 * y1 + y2 * y2;
    low_energy = tmp;

    for (isp = 1; isp < LDAC_NSP_LOWENERGY; isp++) {
        y0 = y1;
        y1 = y2;
        y2 = p_spec[isp+1];
        tmp = y1 * y1 + (y0-y2) * (y0-y2);
        low_energy += tmp;
    }

    return low_energy;
}

/* Whether the pseudo spectrum's centroid is above LDAC_TH_CENTROID. */
static int centroid_above_ldac(
SCALAR *p_spec)
{
    SCALAR a_psd_spec[LDAC_NSP_PSEUDOANA];

    (void)calc_mdct_pseudo_spectrum_ldac(p_spec, a_psd_spec, LDAC_NSP_PSEUDOANA);

    return calc_spectral_centroid_ldac(a_psd_spec, LDAC_NSP_PSEUDOANA) > LDAC_TH_CENTROID;
}

static int ana_frame_status_lazy_ldac(
SFINFO *p_sfinfo,
int nlnn)
{
    AC *p_ac;
    int ich;
    int nchs = p_sfinfo->cfg.ch;
    int nsmpl = npow2_ldac(nlnn+1);
    int cnt;
    int a_status[LDAC_PRCNCH];
    SCALAR low_energy;

    for (ich = 0; ich < nchs; ich++) {
        p_ac = p_sfinfo->ap_ac[ich];
        low_energy = calc_low_energy_ldac(p_ac->p_acsub->a_spec);

        a_status[ich] = LDAC_FRMSTAT_LEV_0;
        if (low_energy < LDAC_TH_LOWENERGY_L) {
            a_status[ich] = LDAC_FRMSTAT_LEV_3;
        }
        else {
            if (low_energy < LDAC_TH_LOWENERGY_M) {
                a_status[ich] = LDAC_FRMSTAT_LEV_2;
            }
            else if (low_energy < LDAC_TH_LOWENERGY_H) {
                a_status[ich] = LDAC_FRMSTAT_LEV_1;
            }
            cnt = p_ac->frmana_cnt;
            if ((calc_zero_cross_number_ldac(p_ac->p_acsub->a_time, nsmpl) >= LDAC_TH_ZCROSNUM) &&
                centroid_above_ldac(p_ac->p_acsub->a_spec)) {
                cnt++;
                if (cnt >= LDAC_MAXCNT_FRMANA) {
                    cnt = LDAC_MAXCNT_FRMANA;
                    a_status[ich] = LDAC_FRMSTAT_LEV_2;
                }
                else if (a_status[ich] <= LDAC_FRMSTAT_LEV_1) {
                    a_status[ich]++;
                }
            }
            else {
                cnt = 0;
            }
            p_ac->frmana_cnt = cnt;
        }
    }

    if (nchs == LDAC_CHANNEL_1CH) {
        return a_status[0];
    }
    else {
        return min_ldac(a_status[0], a_status[1]);
    }
}

#if defined(LDAC_PORT_CHECK_STATUS) && LDAC_PORT_CHECK_STATUS
#include <stdio.h>
#include <stdlib.h>

DECLSPEC int ana_frame_status_ldac(
SFINFO *p_sfinfo,
int nlnn)
{
    int ich, status_stock, status;
    int a_cnt[LDAC_PRCNCH], a_cnt_stock[LDAC_PRCNCH];
    int nchs = p_sfinfo->cfg.ch;

    for (ich = 0; ich < nchs; ich++) {
        a_cnt[ich] = p_sfinfo->ap_ac[ich]->frmana_cnt;
    }
    status_stock = ana_frame_status_ldac_stock(p_sfinfo, nlnn);
    for (ich = 0; ich < nchs; ich++) {
        a_cnt_stock[ich] = p_sfinfo->ap_ac[ich]->frmana_cnt;
        p_sfinfo->ap_ac[ich]->frmana_cnt = a_cnt[ich];
    }
    status = ana_frame_status_lazy_ldac(p_sfinfo, nlnn);
    for (ich = 0; ich < nchs; ich++) {
        if (p_sfinfo->ap_ac[ich]->frmana_cnt != a_cnt_stock[ich]) {
            fprintf(stderr, "frame analysis: counter %d, library %d\n", p_sfinfo->ap_ac[ich]->frmana_cnt,
                    a_cnt_stock[ich]);
            abort();
        }
    }
    if (status != status_stock) {
        fprintf(stderr, "frame analysis: status %d, library %d\n", status, status_stock);
        abort();
    }
    return status;
}
#else
DECLSPEC int ana_frame_status_ldac(
SFINFO *p_sfinfo,
int nlnn)
{
#if defined(LDAC_PORT_PROFILE) && LDAC_PORT_PROFILE
    if (ldac_prof_variant & LDAC_PROF_V_STOCK_STATUS) {
        return ana_frame_status_ldac_stock(p_sfinfo, nlnn);
    }
#endif
    return ana_frame_status_lazy_ldac(p_sfinfo, nlnn);
}
#endif

#endif /* LDAC_FRAME_STATUS_H */
