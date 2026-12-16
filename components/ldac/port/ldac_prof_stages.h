/*
 * Stages of the LDAC encoder's stage profile (LDAC_PORT_PROFILE); shared by
 * port/ldac_prof.h and the benchmark that prints the figures.
 */
#ifndef LDAC_PROF_STAGES_H
#define LDAC_PROF_STAGES_H

#include <stdint.h>

enum {
    LDAC_PROF_PCM,      /* set_input_pcm_ldac: time buffer shift and conversion to float */
    LDAC_PROF_MDCT,     /* proc_mdct_ldac: windowing and MDCT, both channels */
    LDAC_PROF_STATUS,   /* ana_frame_status_ldac: low-band energy, pseudo spectrum, centroid, zero crossings */
    LDAC_PROF_ENCODE,   /* encode_ldac: the four stages below */
    LDAC_PROF_NORM,     /*   norm_spectrum_ldac: scale factors and normalisation */
    LDAC_PROF_ALLOC,    /*   alloc_bits_ldac: bit allocation loop (side information included) */
    LDAC_PROF_SIDE,     /*     encode_side_info_ldac inside the allocation */
    LDAC_PROF_QUANT,    /*   quant_spectrum_ldac and quant_residual_ldac */
    LDAC_PROF_PACK,     /* pack_raw_data_frame_ldac: bit packing */
    LDAC_PROF_LIB,      /* ldaclib_encode as a whole */
    LDAC_PROF_HDR,      /* frame header and its copy (wrapper) */
    LDAC_PROF_N
};

typedef struct {
    uint32_t cycles[LDAC_PROF_N];
} ldac_prof_t;

extern ldac_prof_t ldac_prof;

/*
 * Run-time switch between encoder variants for A/B runs in one image
 * (benchmark only). Bit LDAC_PROF_V_STOCK_STATUS: the library's own frame
 * analysis instead of port/ldac_frame_status.h.
 */
#define LDAC_PROF_V_STOCK_STATUS 1u
/* Bit LDAC_PROF_V_STOCK_ALLOC: the library's bit allocation search. */
#define LDAC_PROF_V_STOCK_ALLOC 8u
/* Bit LDAC_PROF_V_STOCK_PCM: 24-bit input de-interleaved by the wrapper, the library's input stage. */
#define LDAC_PROF_V_STOCK_PCM 16u
/* Bit LDAC_PROF_V_STOCK_PACK: the library's spectrum and residual packing (port/ldac_pack.h). */
#define LDAC_PROF_V_STOCK_PACK 32u
extern unsigned ldac_prof_variant;

/*
 * Groups of per-frame tables still in flash, for ldac_prof_warm_tables()
 * (benchmark only): bit allocation (cost table, unit classes, band counts),
 * side information (scale factor code lengths and Huffman tables), packing
 * and quantisation (unit layout, word lengths, spectrum codes, factors,
 * block setting), the gradient resampling table.
 */
#define LDAC_PROF_WARM_ALLOC 1u
#define LDAC_PROF_WARM_SIDE 2u
#define LDAC_PROF_WARM_PACK 4u
#define LDAC_PROF_WARM_GRAD 8u
void ldac_prof_warm_tables(unsigned groups);

#endif /* LDAC_PROF_STAGES_H */
