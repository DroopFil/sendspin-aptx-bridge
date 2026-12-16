/*
 * The library's structure sizes per allocation class, for a compiler that
 * cannot run its output here: compiled to assembly with the target's
 * compiler (faac_sizes.cmake), each value is read from its .word line.
 * Compiled with the library's private headers and the component's
 * definitions.
 */

#include <stddef.h>

#include "frame.h"
#include "quantize.h"

#define PSYDATA_BYTES (24u * sizeof(float) + sizeof(unsigned) + sizeof(float))
#define A8(n) (((n) + 7u) & ~(size_t)7u)

const unsigned faac_size_handle = sizeof(faacEncStruct);
const unsigned faac_size_coderinfo = sizeof(CoderInfo);
/* The small working state every band of every pass touches (the hot set),
 * and the working arrays of patch 0010 by group. */
const unsigned faac_size_hot = A8(sizeof(faacEncStruct) + 2u * sizeof(CoderInfo)) +
                               2u * A8(MAX_SCFAC_BANDS * (sizeof(unsigned char) + sizeof(int))) +
                               2u * A8(MAX_SCFAC_BANDS * sizeof(float)) + 2u * A8(PSYDATA_BYTES);
const unsigned faac_size_spec = 2u * A8(2u * FRAME_LEN * sizeof(float));
const unsigned faac_size_xform = A8(2u * BLOCK_LEN_LONG * sizeof(float));
const unsigned faac_size_code = 2u * A8(DATASIZE * sizeof(uint32_t));
const unsigned faac_size_w = A8(sizeof(faacEncStruct) + 2u * sizeof(CoderInfo)) + 2u * A8(2u * FRAME_LEN * sizeof(float)) +
                             A8(2u * BLOCK_LEN_LONG * sizeof(float)) +
                             2u * A8(MAX_SCFAC_BANDS * (sizeof(unsigned char) + sizeof(int))) +
                             2u * A8(MAX_SCFAC_BANDS * sizeof(float)) + 2u * A8(PSYDATA_BYTES) +
                             2u * A8(DATASIZE * sizeof(uint32_t));
const unsigned faac_size_b = 2u * 4u * A8(FRAME_LEN * sizeof(float)) + 8192u;
