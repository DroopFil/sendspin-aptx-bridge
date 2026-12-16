/*
 * Derived from libldac (components/ldac/libldac, Sony Corporation, Apache
 * License 2.0, see libldac/LICENSE and libldac/NOTICE): src/setpcm_ldac.c.
 * Modified for this project.
 */
/*
 * The input stage of the float build (set_input_pcm_ldac) with one more
 * input form: interleaved stereo 24-bit samples in int32_t, read straight
 * from the caller's buffer. Included once, by port/ldaclib.c, after the
 * vendored setpcm_ldac.c, whose function is compiled under the name
 * set_input_pcm_ldac_stock and serves every other form.
 *
 * The library takes one array per channel: a caller with interleaved
 * input would first copy each frame into two arrays, and the library then
 * moves the second half of each channel's time buffer to the first half
 * and converts the new samples, three passes over the same data. Here the
 * wrapper passes its input as it is (ap_pcm[0] the interleaved samples,
 * ap_pcm[1] NULL, format LDAC_SMPL_FMT_S32), and one pass converts both
 * channels after the half of the time buffer has moved (memcpy; the two
 * halves do not overlap). Each sample is converted with the library's own
 * expression for 32-bit input, on the value a per-channel copy would hold
 * (v * 2^8, as the two's complement of the shifted unsigned value), so
 * every float is the library's.
 */

#ifndef LDAC_SETPCM_H
#define LDAC_SETPCM_H

#include <string.h>
#if defined(LDAC_PORT_PROFILE) && LDAC_PORT_PROFILE
#include "ldac_prof_stages.h"
#endif

DECLFUNC void set_input_pcm_ldac(
SFINFO *p_sfinfo,
char *pp_pcm[],
LDAC_SMPL_FMT_T format,
int nlnn)
{
    int isp;
    int nsmpl = npow2_ldac(nlnn);
    SCALAR *p_time0, *p_time1;
    const int *p_in;
    SCALAR scale = _scalar(1.0) / _scalar(65536.0);

    if (format != LDAC_SMPL_FMT_S32 || pp_pcm[1] != NULL || p_sfinfo->cfg.ch != 2
#if defined(LDAC_PORT_PROFILE) && LDAC_PORT_PROFILE
        || (ldac_prof_variant & LDAC_PROF_V_STOCK_PCM)
#endif
        ) {
        set_input_pcm_ldac_stock(p_sfinfo, pp_pcm, format, nlnn);
        return;
    }

    p_time0 = p_sfinfo->ap_ac[0]->p_acsub->a_time;
    p_time1 = p_sfinfo->ap_ac[1]->p_acsub->a_time;
    memcpy(p_time0, p_time0 + nsmpl, (size_t)nsmpl * sizeof(SCALAR));
    memcpy(p_time1, p_time1 + nsmpl, (size_t)nsmpl * sizeof(SCALAR));
    p_time0 += nsmpl;
    p_time1 += nsmpl;
    p_in = (const int *)pp_pcm[0];
    for (isp = 0; isp < nsmpl; isp++) {
        int l = (int)((unsigned int)p_in[2*isp] << 8);
        int r = (int)((unsigned int)p_in[2*isp+1] << 8);
        p_time0[isp] = scale * (SCALAR)l;
        p_time1[isp] = scale * (SCALAR)r;
    }

    return;
}

#endif /* LDAC_SETPCM_H */
