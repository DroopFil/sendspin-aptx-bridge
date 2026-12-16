/*
 * Derived from libldac (components/ldac/libldac, Sony Corporation, Apache
 * License 2.0, see libldac/LICENSE and libldac/NOTICE): src/ldaclib.c.
 * Modified for this project.
 */
/*
 * The library layer of libldac as one translation unit, like the vendored
 * libldac/src/ldaclib.c, for the firmware's float build (the fixed-point
 * build compiles the vendored unity file). The include list is the vendored
 * file's float branch, in the same order (host test
 * ldac.unity_matches_vendored). Six of the included files are the patched
 * copies made at configure time (port_patch.cmake, patches/): the
 * quantised spectra are stored as short, and each library function the
 * port replaces has its definition renamed (_stock, or _lib for the two
 * entry points the port wraps). Each port function is then reached by a
 * plain macro from the library's name to the port's, set around the
 * include of the file that calls it:
 * - ldac_setpcm.h after setpcm_ldac.c: the input stage also takes the
 *   wrapper's interleaved 24-bit input directly, in one pass (same values);
 * - ldac_hot_tables.h between the tables and the code that reads them;
 * - ldac_sfc.h after bitalloc_sub_ldac.c: the first channel's scale factor
 *   coding choice in one pass;
 * - ldac_pack.h after pack_ldac.c: every field store of a frame or a frame
 *   header stays inside it (the library's store writes two octets past the
 *   field it stores, which at the end of a frame lie behind the frame), and
 *   spectra and residuals are packed through a register bit writer; the
 *   port's ldaclib_encode() and ldaclib_set_frame_header() set the end of
 *   the area being packed and call the library's (_lib);
 * - ldac_frame_status.h after sigana_ldac.c: the frame analysis computes
 *   the pseudo spectrum only when the frame status depends on it;
 * - ldac_bitalloc.h before and ldac_bitalloc_top.h after bitalloc_ldac.c:
 *   the bit allocation's search with passes that only count bits, from one
 *   cost table, and the word lengths stored once;
 * - ldac_prof.h around the stage calls, which does nothing unless the
 *   benchmark's stage profile is built (LDAC_PORT_PROFILE).
 * Every replacement computes the library's values; the host tests compare
 * the frames with the stock encoder's and, in the host build, run the
 * library's frame analysis and bit allocation beside the port's on every
 * frame (LDAC_PORT_CHECK_STATUS, LDAC_PORT_CHECK_ALLOC).
 */

#ifdef _32BIT_FIXED_POINT
#error "the port exists for the float build only"
#endif

#include "ldac.h"

/* Common Files */
#include "tables_ldac.c"
#include "tables_sigproc_ldac.c"
/* The library's input stage under another name; port/ldac_setpcm.h provides it. */
#define set_input_pcm_ldac set_input_pcm_ldac_stock
#include "setpcm_ldac.c"
#undef set_input_pcm_ldac
#include "ldac_setpcm.h"
#include "ldac_hot_tables.h"
/* The first channel's scale factor coding choice (port/ldac_sfc.h). */
static int encode_scale_factor_port(AC *);
#if defined(LDAC_PORT_CHECK_ALLOC) && LDAC_PORT_CHECK_ALLOC
static int s_port_sfc_stock_only;   /* set while the check runs the library's allocation */
#endif
#define encode_scale_factor_ldac encode_scale_factor_port
#include "bitalloc_sub_ldac.c"
#undef encode_scale_factor_ldac
#include "ldac_sfc.h"
#include "memory_ldac.c"
/*
 * The end of the frame or header being packed (port/ldac_pack.h): set by
 * the port's ldaclib_encode() and ldaclib_set_frame_header() around the
 * library's (_lib). One frame is packed at a time.
 */
static STREAM *s_port_pack_end;
static LDAC_RESULT ldaclib_encode_lib(HANDLE_LDAC, char *[], LDAC_SMPL_FMT_T, unsigned char *, int *);
static LDAC_RESULT ldaclib_set_frame_header_lib(HANDLE_LDAC, unsigned char *, int, int, int, int);
#define LDAC_PROF_SECTION 1
#include "ldac_prof.h"
#include "ldaclib_api.c"
#define LDAC_PROF_SECTION 2
#include "ldac_prof.h"

/* Encoder Files */
#include "mdct_ldac.c"
/* The library's frame analysis under another name; port/ldac_frame_status.h provides it. */
#define ana_frame_status_ldac ana_frame_status_ldac_stock
static int ana_frame_status_ldac_stock(SFINFO *, int) __attribute__((unused));
#include "sigana_ldac.c"
#undef ana_frame_status_ldac
#include "ldac_frame_status.h"
#include "quant_ldac.c"
#define LDAC_PROF_SECTION 3
#include "ldac_prof.h"
#include "ldac_bitalloc.h"
/*
 * The search steps keep their own names: without interprocedural clones
 * their sections are .text.<name>, which the benchmark's placement
 * fragment (test/bench, BENCH_LDAC_PLACE) names. Dropping the attribute
 * changes inlining on the encoder's hot path and the section names the
 * audio path's placement lists (components/hot_path) were profiled with;
 * it needs a board measurement and a new profile, not only a rebuild.
 */
static int decrease_offset_low_ldac(AB *, int, int *) __attribute__((noipa));
static int decrease_offset_high_ldac(AB *, int *) __attribute__((noipa));
static int increase_offset_low_ldac(AB *, int *) __attribute__((noipa));
static int increase_qu_low_0_ldac(AB *, int *) __attribute__((noipa));
static int adjust_remain_bits_ldac(AB *, int *, int *) __attribute__((noipa));
#define encode_audio_block_a_ldac encode_audio_block_a_port
#include "bitalloc_ldac.c"
#include "ldac_bitalloc_top.h"
#undef encode_audio_block_a_ldac
#define LDAC_PROF_SECTION 4
#include "ldac_prof.h"
/*
 * Packing (port/ldac_pack.h): every field store through pack_store_port(),
 * which stops at the end of the area; spectra and residuals through the
 * register bit writer. The library's functions (_stock) stay compiled: the
 * benchmark's profile can select them, the firmware does not call them.
 */
static void pack_store_port(int, int, STREAM *, int *);
static void pack_spectrum_port(AC *, STREAM *, int *);
static void pack_residual_port(AC *, STREAM *, int *);
static void pack_store_ldac_stock(int, int, STREAM *, int *) __attribute__((unused));
static void pack_spectrum_ldac_stock(AC *, STREAM *, int *) __attribute__((unused));
static void pack_residual_ldac_stock(AC *, STREAM *, int *) __attribute__((unused));
#define pack_store_ldac pack_store_port
#define pack_spectrum_ldac pack_spectrum_port
#define pack_residual_ldac pack_residual_port
#include "pack_ldac.c"
#undef pack_store_ldac
#undef pack_spectrum_ldac
#undef pack_residual_ldac
#include "ldac_pack.h"
#define LDAC_PROF_SECTION 5
#include "ldac_prof.h"
#include "encode_ldac.c"

#if defined(LDAC_PORT_PROFILE) && LDAC_PORT_PROFILE
/*
 * Benchmark only: read the per-frame tables that stay in flash, in groups
 * (LDAC_PROF_WARM_*), so that after a cache eviction the difference to a
 * run without this read is what those tables cost when they are not cached.
 */
static void ldac_prof_touch(const void *p, size_t n)
{
    const volatile unsigned char *q = (const volatile unsigned char *)p;
    unsigned sum = 0;

    for (size_t i = 0; i < n; i += 16) {
        sum += q[i];
    }
    sum += q[n - 1];
    __asm__ volatile("" : : "r"(sum));
}

#define LDAC_PROF_TOUCH(t) ldac_prof_touch((t), sizeof(t))

void ldac_prof_warm_tables(unsigned groups)
{
    if (groups & LDAC_PROF_WARM_ALLOC) {
        LDAC_PROF_TOUCH(ga_port_cost_ldac);
        LDAC_PROF_TOUCH(ga_port_idsp_end_ldac);
        LDAC_PROF_TOUCH(ga_nqus_ldac);
    }
    if (groups & LDAC_PROF_WARM_SIDE) {
        LDAC_PROF_TOUCH(sa_bitlen_maxdif_0_ldac);
        LDAC_PROF_TOUCH(sa_bitlen_maxdif_1_ldac);
        LDAC_PROF_TOUCH(sa_bitlen_absmax_2_ldac);
        LDAC_PROF_TOUCH(sa_hc_sf0_blen3_ldac);
        LDAC_PROF_TOUCH(sa_hc_sf0_blen4_ldac);
        LDAC_PROF_TOUCH(sa_hc_sf0_blen5_ldac);
        LDAC_PROF_TOUCH(sa_hc_sf1_blen2_ldac);
        LDAC_PROF_TOUCH(sa_hc_sf1_blen3_ldac);
        LDAC_PROF_TOUCH(sa_hc_sf1_blen4_ldac);
        LDAC_PROF_TOUCH(sa_hc_sf1_blen5_ldac);
    }
    if (groups & LDAC_PROF_WARM_PACK) {
        LDAC_PROF_TOUCH(ga_isp_ldac);
        LDAC_PROF_TOUCH(ga_nsps_ldac);
        LDAC_PROF_TOUCH(ga_idsp_ldac);
        LDAC_PROF_TOUCH(ga_wl_ldac);
        LDAC_PROF_TOUCH(ga_2dimenc_spec_ldac);
        LDAC_PROF_TOUCH(ga_qf_ldac);
        LDAC_PROF_TOUCH(ga_irsf_ldac);
        LDAC_PROF_TOUCH(gaa_block_setting_ldac);
    }
    if (groups & LDAC_PROF_WARM_GRAD) {
        LDAC_PROF_TOUCH(gaa_resamp_grad_ldac);
    }
}

#endif
