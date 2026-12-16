# ChaCha20-Poly1305 shaped for the Xtensa LX6, with a one-pass in-place
# decrypt-and-authenticate (include/fastaead.h), and the seam that puts the
# Sendspin library's Noise transport ciphers on it (fa_noise.c,
# CONFIG_FASTAEAD_NOISE). Host tests: test/host/fastaead.

set(srcs "fa_chacha.c" "fa_poly1305.c" "fa_aead.c" "fa_selftest.c")
# The assembly kernel is left out where the external RAM cache workaround is
# on: it does not implement it (fa_internal.h selects the C form there),
# unless CONFIG_FASTAEAD_XTENSA_REV1 runs it under fa_chacha_guard.h.
if(CONFIG_IDF_TARGET_ARCH_XTENSA AND
   (NOT CONFIG_SPIRAM_CACHE_WORKAROUND OR CONFIG_FASTAEAD_XTENSA_REV1))
    list(APPEND srcs "fa_chacha_xtensa.S")
endif()
if(CONFIG_FASTAEAD_NOISE)
    list(APPEND srcs "fa_noise.c")
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esphome__libsodium esphome__noise-c log freertos esp_hw_support
    LDFRAGMENTS "linker.lf")

if(NOT "fa_chacha_xtensa.S" IN_LIST srcs)
    # The audio hot-path fragment names the kernel's object (tools/fragment_check.py).
    idf_build_set_property(BOARD_FRAGMENT_ABSENT "libfastaead.a:fa_chacha_xtensa" APPEND)
endif()

# The self-test compares with libsodium's ChaCha20-Poly1305 (IETF), which the
# firmware has anyway (the Noise backend).
target_compile_definitions(${COMPONENT_LIB} PRIVATE FA_SELFTEST_SODIUM=1)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2)

if(CONFIG_FASTAEAD_NOISE)
    # The Sendspin library's call of noise_handshakestate_split() (one per
    # handshake) goes through fa_noise.c, which switches the two transport
    # CipherStates it returns to fastaead.
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=noise_handshakestate_split")
endif()
