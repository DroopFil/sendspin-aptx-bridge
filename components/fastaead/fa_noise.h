/* The Noise seam of fastaead (fa_noise.c); for the tests. */
#ifndef FA_NOISE_H
#define FA_NOISE_H

#include "noise/protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Switches a ChaChaPoly CipherState with its key set to fastaead's encrypt
   and decrypt; -1 (state unchanged) if its layout is not the expected one. */
int fa_noise_adopt(NoiseCipherState *state);

/* CipherStates switched so far. */
unsigned fa_noise_adopted_count(void);

#ifdef __cplusplus
}
#endif

#endif /* FA_NOISE_H */
