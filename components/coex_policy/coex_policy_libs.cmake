# Build-time identity check of the closed archives the radio part of the
# coexistence policy relies on. Included by
# CMakeLists.txt of this component.
#
# The hash file (tools/ci/idf-libs.sha256) has three kinds of lines besides
# comments:
#   <sha256>  <path below IDF_PATH>   one per archive, sha256sum's format
#   coex-version <string>             what coex_version_get() returns
#   idf-commit <hash>                 the ESP-IDF commit the hashes belong to
#
# coex_policy_check_libs(<ok_var> <version_var>) sets <ok_var> to TRUE when
# every archive named there exists and has the recorded hash, and the
# recorded commit is the one of tools/ci/idf-version; <version_var> to the
# recorded version string. A difference is printed archive by archive; with
# COEX_POLICY_LIBS_STRICT it stops the configuration.

function(coex_policy_check_libs ok_var version_var)
    set(repo "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../..")
    get_filename_component(repo "${repo}" ABSOLUTE)
    if(COEX_POLICY_LIBS_SHA256)
        set(hash_file "${COEX_POLICY_LIBS_SHA256}")
    else()
        set(hash_file "${repo}/tools/ci/idf-libs.sha256")
    endif()
    idf_build_get_property(idf_path IDF_PATH)

    set(problems "")
    set(version "")
    set(commit "")
    set(n_archives 0)
    if(NOT EXISTS "${hash_file}")
        list(APPEND problems "hash file ${hash_file} not found")
    else()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${hash_file}")
        file(STRINGS "${hash_file}" lines)
        foreach(line IN LISTS lines)
            if(line MATCHES "^[ \t]*(#|$)")
                continue()
            elseif(line MATCHES "^([0-9a-f]+)[ \t]+\\*?([^ \t]+)[ \t]*$")
                set(want "${CMAKE_MATCH_1}")
                set(rel "${CMAKE_MATCH_2}")
                set(path "${idf_path}/${rel}")
                math(EXPR n_archives "${n_archives} + 1")
                if(NOT EXISTS "${path}")
                    list(APPEND problems "${rel}: missing")
                    continue()
                endif()
                # A changed archive (a submodule moved) configures again.
                set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
                file(SHA256 "${path}" have)
                if(NOT have STREQUAL want)
                    list(APPEND problems "${rel}: sha256 ${have}, recorded ${want}")
                endif()
            elseif(line MATCHES "^coex-version[ \t]+([^ \t]+)[ \t]*$")
                set(version "${CMAKE_MATCH_1}")
            elseif(line MATCHES "^idf-commit[ \t]+([0-9a-f]+)[ \t]*$")
                set(commit "${CMAKE_MATCH_1}")
            else()
                list(APPEND problems "${hash_file}: line not understood: ${line}")
            endif()
        endforeach()
        if(n_archives EQUAL 0)
            list(APPEND problems "${hash_file}: no archive recorded")
        endif()
        if(version STREQUAL "")
            list(APPEND problems "${hash_file}: no coex-version line")
        endif()
        file(STRINGS "${repo}/tools/ci/idf-version" pin LIMIT_COUNT 1 REGEX "^[0-9a-f]+$")
        if(NOT commit STREQUAL pin)
            list(APPEND problems "${hash_file}: recorded for ESP-IDF '${commit}', pinned is '${pin}'")
        endif()
    endif()

    if(problems)
        foreach(p IN LISTS problems)
            message(STATUS "coex_policy: ${p}")
        endforeach()
        if(COEX_POLICY_LIBS_STRICT)
            message(FATAL_ERROR "coex_policy: the closed archives are not the verified ones "
                                "(see above); the own coexistence table would be disabled")
        endif()
        message(WARNING "coex_policy: the closed archives are not the verified ones; "
                        "building coex_policy_radio_none.c (no own table, no lead write)")
        set(${ok_var} FALSE PARENT_SCOPE)
    else()
        message(STATUS "coex_policy: closed archives verified (${n_archives}), coexistence library ${version}")
        set(${ok_var} TRUE PARENT_SCOPE)
    endif()
    set(${version_var} "${version}" PARENT_SCOPE)
endfunction()
