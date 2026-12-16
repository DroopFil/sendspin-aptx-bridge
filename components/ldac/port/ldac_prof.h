/*
 * Stage profile of the LDAC encoder (LDAC_PORT_PROFILE, set by the
 * benchmark's BENCH_LDAC_PROFILE; never in the firmware).
 *
 * Included by port/ldaclib.c several times, each time with
 * LDAC_PROF_SECTION naming the place:
 *
 *   1  before ldaclib_api.c: the stage calls of ldaclib_encode() go
 *      through cycle counter reads
 *   2  after ldaclib_api.c: those wrappers end (the functions are defined
 *      further down and must keep their names)
 *   3  before bitalloc_ldac.c: the side information inside the bit
 *      allocation is timed as well (nested in the allocation's figure)
 *   4  after bitalloc_ldac.c
 *   5  before encode_ldac.c: the stages of encode_ldac()
 *
 * The cycles of each stage add up in ldac_prof (declared in ldac_enc.h's
 * profile part, see ldac_prof_get()). The counting costs a few cycles per
 * stage and changes nothing the encoder computes.
 */

#if defined(LDAC_PORT_PROFILE) && LDAC_PORT_PROFILE

#if LDAC_PROF_SECTION == 1
#include <stdint.h>
#include "ldac_prof_stages.h"
#ifdef ESP_PLATFORM
#include "esp_cpu.h"
#define ldac_prof_now() ((uint32_t)esp_cpu_get_cycle_count())
#else
#include <time.h>
static inline uint32_t ldac_prof_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000000000u + ts.tv_nsec);
}
#endif

ldac_prof_t ldac_prof;
unsigned ldac_prof_variant;

#define LDAC_PROF_VOID(stage, call) \
    do { uint32_t t0_ = ldac_prof_now(); call; ldac_prof.cycles[stage] += ldac_prof_now() - t0_; } while (0)
#define LDAC_PROF_INT(stage, call) \
    __extension__({ uint32_t t0_ = ldac_prof_now(); int r_ = (call); \
                    ldac_prof.cycles[stage] += ldac_prof_now() - t0_; r_; })

#define set_input_pcm_ldac(a, b, c, d) LDAC_PROF_VOID(LDAC_PROF_PCM, set_input_pcm_ldac(a, b, c, d))
#define proc_mdct_ldac(a, b) LDAC_PROF_VOID(LDAC_PROF_MDCT, proc_mdct_ldac(a, b))
#define ana_frame_status_ldac(a, b) LDAC_PROF_INT(LDAC_PROF_STATUS, ana_frame_status_ldac(a, b))
#define encode_ldac(a, b, c, d, e, f, g, h) LDAC_PROF_INT(LDAC_PROF_ENCODE, encode_ldac(a, b, c, d, e, f, g, h))
#define pack_raw_data_frame_ldac(a, b, c, d) LDAC_PROF_INT(LDAC_PROF_PACK, pack_raw_data_frame_ldac(a, b, c, d))

#elif LDAC_PROF_SECTION == 2
#undef set_input_pcm_ldac
#undef proc_mdct_ldac
#undef ana_frame_status_ldac
#undef encode_ldac
#undef pack_raw_data_frame_ldac

#elif LDAC_PROF_SECTION == 3
#define encode_side_info_ldac(a) LDAC_PROF_INT(LDAC_PROF_SIDE, encode_side_info_ldac(a))

#elif LDAC_PROF_SECTION == 4
#undef encode_side_info_ldac

#elif LDAC_PROF_SECTION == 5
#define norm_spectrum_ldac(a) LDAC_PROF_VOID(LDAC_PROF_NORM, norm_spectrum_ldac(a))
#define alloc_bits_ldac(a) LDAC_PROF_INT(LDAC_PROF_ALLOC, alloc_bits_ldac(a))
#define quant_spectrum_ldac(a) LDAC_PROF_VOID(LDAC_PROF_QUANT, quant_spectrum_ldac(a))
#define quant_residual_ldac(a) LDAC_PROF_VOID(LDAC_PROF_QUANT, quant_residual_ldac(a))
#endif

#endif /* LDAC_PORT_PROFILE */

#undef LDAC_PROF_SECTION
