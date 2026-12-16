# Speaker control channel (CONFIG_SPEAKER_CTL, on in the product); see
# include/speaker_ctl.h and docs/SPEAKER_PROTOCOL.md. The pure files
# (spk_util.c, spk_frame_mcl.c, spk_link.c, spk_set.c, spk_registry.c,
# spk_ident.c, drivers/) are also built by the host tests (test/host/speaker_ctl).
#
# Sources are compiled only with CONFIG_SPEAKER_CTL. Requirements are listed
# unconditionally: ESP-IDF resolves them before the configuration is known.
# Without the option the component contributes nothing to the image.

set(srcs)
if(CONFIG_SPEAKER_CTL)
    list(APPEND srcs "spk_util.c" "spk_frame_mcl.c" "spk_link.c" "spk_set.c" "spk_registry.c" "spk_ident.c"
                     "drivers/spk_drv_soundcore.c" "drivers/spk_drv_soundcore_earbuds.c"
                     "drivers/spk_drv_soundcore_boom.c"
                     "drivers/spk_driver_list.c"
                     "spk_tr_rfcomm.c" "speaker_ctl.c" "spk_console.c" "spk_sdp.c")
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "include"
    PRIV_REQUIRES
        bt
        bt_source
        config
        esp_timer
        freertos
        heap
        log)

# Write rows of the drivers (spk_driver.h, SPK_WRITE): compiled only with
# CONFIG_SPEAKER_CTL_WRITE; without it the build is read-only.
if(CONFIG_SPEAKER_CTL)
    if(CONFIG_SPEAKER_CTL_WRITE)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE SPK_WRITE=1)
    else()
        target_compile_definitions(${COMPONENT_LIB} PRIVATE SPK_WRITE=0)
    endif()
endif()

# spk_sdp.c uses the stack's own SDP client (the application API cannot list
# all records), so it alone gets the stack's private include directories.
if(CONFIG_SPEAKER_CTL)
    idf_component_get_property(bt_dir bt COMPONENT_DIR)
    idf_component_get_property(bt_priv_inc bt PRIV_INCLUDE_DIRS)
    idf_component_get_property(bt_inc bt INCLUDE_DIRS)
    set(spk_sdp_inc "")
    foreach(d ${bt_priv_inc} ${bt_inc})
        if(IS_ABSOLUTE "${d}")
            list(APPEND spk_sdp_inc "${d}")
        else()
            list(APPEND spk_sdp_inc "${bt_dir}/${d}")
        endif()
    endforeach()
    set_source_files_properties(spk_sdp.c PROPERTIES INCLUDE_DIRECTORIES "${spk_sdp_inc}")
endif()
