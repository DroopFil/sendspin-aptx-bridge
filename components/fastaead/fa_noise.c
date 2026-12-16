/*
 * Noise transport ciphers through fastaead (CONFIG_FASTAEAD_NOISE).
 *
 * Seam: the link-time wrap of noise_handshakestate_split() (the Sendspin
 * library calls it once per handshake to obtain the two transport
 * CipherStates). After the real split, each ChaChaPoly CipherState gets
 * fastaead's encrypt and decrypt functions in place of noise-c's; its key
 * stays where noise-c's init_key put it. Everything else - the handshake
 * messages, the hashes, X25519, rekeying through init_key, the nonce counter
 * and its overflow checks in noise_cipherstate_*() - stays on the existing
 * code.
 *
 * The CipherState layout is noise-c's ChaChaPoly state on the ESPHome
 * libsodium fast path (the transport key schedule in libsodium's session
 * state: constants in words 0..3, key in 4..11). fa_noise_adopt() checks
 * the size, the cipher id and the constants of each state before it
 * switches it, and leaves the state on the stock code if any of them
 * differs; the start-up self-test must pass as well.
 */
#include <string.h>

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

#include "esp_log.h"
#include "fastaead.h"
#include "fa_internal.h"
#include "fa_noise.h"
#include "noise/protocol.h"
#include "protocol/internal.h"
#include "sodium.h"
#include "sodium/sodium_esphome.h"

#if !defined(SODIUM_ESPHOME_NOISE_FAST_PATH) || SODIUM_ESPHOME_NOISE_FAST_PATH != 1
#error "fa_noise.c expects noise-c's ChaChaPoly state of the ESPHome libsodium fast path"
#endif

static const char *TAG = "fastaead";

/* noise-c's NoiseChaChaPolyState (backend/sodium/cipher-chachapoly.c). */
typedef struct {
    struct NoiseCipherState_s parent;
    crypto_stream_chacha20_ietf_session_state chacha_st;
} fa_noise_chachapoly_state;

/* -1 not checked yet, 0 self-test failed, 1 passed */
static int s_selftest_ok = -1;
static unsigned s_adopted;

static void noise_state(const NoiseCipherState *state, uint32_t st[16])
{
    const fa_noise_chachapoly_state *s = (const fa_noise_chachapoly_state *)state;
    /* IETF nonce of Noise ChaChaPoly: 32 zero bits, then n little endian */
    fa_chacha20_init_words(st, &s->chacha_st.opaque[4], 0, 0, (uint32_t)state->n,
                           (uint32_t)(state->n >> 32));
}

static int fa_noise_encrypt(NoiseCipherState *state, const uint8_t *ad, size_t ad_len,
                            uint8_t *data, size_t len)
{
    uint32_t st[16];

    noise_state(state, st);
    fa_aead_encrypt_st(st, data, data, len, ad, ad_len, data + len);
    fa_wipe(st, sizeof(st));
    return NOISE_ERROR_NONE;
}

/*
 * Decrypts in place in one pass. On a wrong tag the buffer is zeroed before
 * returning (fa_aead_decrypt_st()) and the error goes back through
 * noise_cipherstate_decrypt(), which leaves n where it was; the Sendspin
 * connection then drops the frame and closes.
 */
static int fa_noise_decrypt(NoiseCipherState *state, const uint8_t *ad, size_t ad_len,
                            uint8_t *data, size_t len)
{
    uint32_t st[16];
    int ret;

    noise_state(state, st);
    ret = fa_aead_decrypt_st(st, data, data, len, ad, ad_len, data + len);
    fa_wipe(st, sizeof(st));
    return ret == 0 ? NOISE_ERROR_NONE : NOISE_ERROR_MAC_FAILURE;
}

static int adoptable(const NoiseCipherState *state)
{
    static const uint32_t sigma[4] = { 0x61707865u, 0x3320646eu, 0x79622d32u, 0x6b206574u };
    const fa_noise_chachapoly_state *s = (const fa_noise_chachapoly_state *)state;

    return state->cipher_id == NOISE_CIPHER_CHACHAPOLY &&
           state->size == sizeof(fa_noise_chachapoly_state) && state->mac_len == 16 &&
           state->key_len == 32 && state->has_key &&
           memcmp(s->chacha_st.opaque, sigma, sizeof(sigma)) == 0;
}

int fa_noise_adopt(NoiseCipherState *state)
{
    if (state == NULL || !adoptable(state)) {
        ESP_LOGW(TAG, "transport cipher left on noise-c (unexpected state layout)");
        return -1;
    }
    state->encrypt = fa_noise_encrypt;
    state->decrypt = fa_noise_decrypt;
    s_adopted++;
    return 0;
}

unsigned fa_noise_adopted_count(void)
{
    return s_adopted;
}

int __real_noise_handshakestate_split(NoiseHandshakeState *state, NoiseCipherState **send,
                                      NoiseCipherState **receive);

int __wrap_noise_handshakestate_split(NoiseHandshakeState *state, NoiseCipherState **send,
                                      NoiseCipherState **receive)
{
    int err = __real_noise_handshakestate_split(state, send, receive);

    if (err != NOISE_ERROR_NONE) {
        return err;
    }
    if (s_selftest_ok < 0) {
        int fails = fa_selftest(0); /* vectors only: a few ms */
        s_selftest_ok = fails == 0;
        if (fails) {
            ESP_LOGE(TAG, "self-test: %d failures; transport stays on noise-c", fails);
        } else {
            ESP_LOGI(TAG, "self-test passed; transport ciphers on fastaead");
        }
    }
    if (s_selftest_ok == 1) {
        if (send != NULL) {
            (void)fa_noise_adopt(*send);
        }
        if (receive != NULL) {
            (void)fa_noise_adopt(*receive);
        }
    }
    return err;
}
