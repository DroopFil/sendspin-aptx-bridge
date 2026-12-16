# A2DP source encoders (aptX, aptX HD, SBC, LDAC) behind one interface; see include/codec.h.
# aptX HD, LDAC and AAC are optional and on by default (Kconfig
# CODEC_APTX_HD, CODEC_LDAC, CODEC_AAC; for AAC codec_aac.c and its bit
# rate rule, codec_aac_rate.c).
# Needs CONFIG_BT_A2DP_USE_EXTERNAL_CODEC and CONFIG_BT_A2DP_CODEC_VENDOR_ENABLED.
# esp_audio_codec comes from the component manager (idf_component.yml).

set(codec_srcs
    "codec.c"
    "codec_aptx.c"
    "codec_sbc.c"
    "codec_sbc_esp.c"
    "codec_vendor.c"
    "codec_select.c"
    "codec_offer.c"
    "codec_ldac_rate.c")
# ldac is a requirement in every configuration: the component requirements
# are resolved before the project configuration is known, so a requirement
# that depends on CONFIG_CODEC_LDAC would leave the component out of the
# build when LDAC is turned on. Without LDAC nothing references the
# library, and the linker takes none of it into the image.
# faac likewise: without CONFIG_CODEC_AAC it is an empty component.
set(codec_priv_requires freeaptx esp_audio_codec ldac faac)
if(CONFIG_CODEC_LDAC)
    list(APPEND codec_srcs "codec_ldac.c")
endif()
if(CONFIG_CODEC_AAC)
    list(APPEND codec_srcs "codec_aac_rate.c" "codec_aac.c" "codec_area.c")
endif()

idf_component_register(
    SRCS
        ${codec_srcs}
    INCLUDE_DIRS
        "include"
    REQUIRES
        bt
    PRIV_REQUIRES
        ${codec_priv_requires})
