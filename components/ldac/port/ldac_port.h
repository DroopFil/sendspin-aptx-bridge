/*
 * Forced include for the library's translation unit (libldac/src/ldaclib.c,
 * compiled with -include ldac_port.h). It is the only place where the build
 * changes what the unmodified library computes with, and it does so from
 * outside: no upstream file is edited.
 *
 * LDAC_PORT_SQRT_SINGLE: the float build's frame analysis calls the
 * double-precision sqrt() on float values (128 times per channel and
 * frame). On a core with a single-precision FPU and no hardware square
 * root, every call is a software double-precision routine plus a
 * conversion to double and back. The square root of a float value,
 * computed in double precision and rounded to float, equals the correctly
 * rounded single-precision square root (double carries more than twice the
 * float significand plus two bits, so the second rounding cannot change
 * the result), which is what sqrtf() returns. Mapping sqrt to sqrtf
 * therefore leaves every output octet unchanged (host test
 * ldac.sqrtf_matches_stock) and removes the double-precision calls.
 *
 * <math.h> is included first, so its declaration of sqrt is not affected
 * and the library's own include of it is a no-op.
 */

#ifndef LDAC_PORT_H
#define LDAC_PORT_H

#include <math.h>

#if defined(LDAC_PORT_SQRT_SINGLE)
#define sqrt(x) sqrtf(x)
#endif

#endif /* LDAC_PORT_H */
