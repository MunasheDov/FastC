# Declarative FastC applet discovery & standalone target registration (reads apps/<name>/app.conf).

function(fastc_parse_app_conf conf_path prefix)
    set(_name "")
    set(_category "app")
    set(_version "0.1.0")
    set(_release "false")
    set(_targets "")
    set(_services "")
    set(_test "")
    set(_update_url "")
    set(_update_fallback_url "")
    set(_update_pubkey "")

    if(EXISTS "${conf_path}")
        file(STRINGS "${conf_path}" _lines)
        foreach(_line IN LISTS _lines)
            string(STRIP "${_line}" _line)
            if(_line STREQUAL "" OR _line MATCHES "^#")
                continue()
            endif()
            if(_line MATCHES "^([A-Za-z0-9_]+)[ \t]*=[ \t]*(.*)$")
                set(_k "${CMAKE_MATCH_1}")
                string(STRIP "${CMAKE_MATCH_2}" _v)
                if(_k STREQUAL "name")
                    set(_name "${_v}")
                elseif(_k STREQUAL "category")
                    set(_category "${_v}")
                elseif(_k STREQUAL "version")
                    set(_version "${_v}")
                elseif(_k STREQUAL "release")
                    set(_release "${_v}")
                elseif(_k STREQUAL "targets")
                    string(REPLACE "," ";" _targets "${_v}")
                    set(_clean "")
                    foreach(_item IN LISTS _targets)
                        string(STRIP "${_item}" _item)
                        if(NOT _item STREQUAL "")
                            list(APPEND _clean "${_item}")
                        endif()
                    endforeach()
                    set(_targets "${_clean}")
                elseif(_k STREQUAL "services")
                    string(REPLACE "," ";" _services "${_v}")
                    set(_clean "")
                    foreach(_item IN LISTS _services)
                        string(STRIP "${_item}" _item)
                        if(NOT _item STREQUAL "")
                            list(APPEND _clean "${_item}")
                        endif()
                    endforeach()
                    set(_services "${_clean}")
                elseif(_k STREQUAL "test")
                    set(_test "${_v}")
                elseif(_k STREQUAL "update_url")
                    set(_update_url "${_v}")
                elseif(_k STREQUAL "update_fallback_url")
                    set(_update_fallback_url "${_v}")
                elseif(_k STREQUAL "update_pubkey")
                    set(_update_pubkey "${_v}")
                endif()
            endif()
        endforeach()
    endif()

    set(${prefix}_NAME     "${_name}"     PARENT_SCOPE)
    set(${prefix}_CATEGORY "${_category}" PARENT_SCOPE)
    set(${prefix}_VERSION  "${_version}"  PARENT_SCOPE)
    set(${prefix}_RELEASE  "${_release}"  PARENT_SCOPE)
    set(${prefix}_TARGETS  "${_targets}"  PARENT_SCOPE)
    set(${prefix}_SERVICES            "${_services}"            PARENT_SCOPE)
    set(${prefix}_TEST                "${_test}"                PARENT_SCOPE)
    set(${prefix}_UPDATE_URL          "${_update_url}"          PARENT_SCOPE)
    set(${prefix}_UPDATE_FALLBACK_URL "${_update_fallback_url}" PARENT_SCOPE)
    set(${prefix}_UPDATE_PUBKEY       "${_update_pubkey}"       PARENT_SCOPE)
endfunction()

function(fastc_add_standalone_app app_name)
    set(_app_dir "${CMAKE_SOURCE_DIR}/apps/${app_name}")
    set(_conf "${_app_dir}/app.conf")
    fastc_parse_app_conf("${_conf}" _APP)

    # Allow CLI/cache override of version, otherwise take app.conf version.
    if(NOT FASTC_APP_VERSION STREQUAL "")
        set(_ver "${FASTC_APP_VERSION}")
    else()
        set(_ver "${_APP_VERSION}")
    endif()

    # Check if this app targets the active build platform.
    list(FIND _APP_TARGETS "${FASTC_TARGET_PLATFORM}" _plat_idx)
    if(_plat_idx EQUAL -1)
        return()
    endif()

    set(_use_media FALSE)
    set(_use_updater FALSE)
    if("media" IN_LIST _APP_SERVICES OR FASTC_EXPORT_MEDIA)
        set(_use_media TRUE)
    endif()
    if("updater" IN_LIST _APP_SERVICES OR FASTC_EXPORT_UPDATER)
        set(_use_updater TRUE)
    endif()

    set(_target "app_${app_name}")

    if(FASTC_TARGET_PLATFORM STREQUAL "wasm")
        add_executable(${_target} EXCLUDE_FROM_ALL
            "${_app_dir}/app.c"
            "${CMAKE_SOURCE_DIR}/export/guest_adapter.c"
        )
        target_link_libraries(${_target} PRIVATE fc_wasm_runtime)
        target_include_directories(${_target} PRIVATE "${_app_dir}")
        target_compile_options(${_target} PRIVATE
            --target=wasm32 -nostdlib -ffreestanding -fno-builtin -O2 -Wall
        )
        target_link_options(${_target} PRIVATE
            --target=wasm32 -nostdlib
            -Wl,--no-entry
            -Wl,--export=fastc_init
            -Wl,--export=fastc_frame
            -Wl,--export=fastc_state_size
            -Wl,--export=fastc_shutdown
            -Wl,--export=fastc_inject_key
            -Wl,--export=fastc_inject_mouse
            -Wl,--export=fastc_inject_text
            -Wl,--export=fastc_text_scratch
            -Wl,--export=fastc_inject_wheel
            -Wl,--export=fastc_resize
            -Wl,--export=memory
            -Wl,--allow-undefined
        )
        set_target_properties(${_target} PROPERTIES
            OUTPUT_NAME "${app_name}"
            SUFFIX ".wasm"
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin"
        )
        add_dependencies(all_apps ${_target})
        return()
    endif()

    # Native Linux/FreeBSD or Win64 standalone executable.
    set(_extra_srcs "")
    if(FASTC_TARGET_PLATFORM STREQUAL "win-x64" AND EXISTS "${_app_dir}/icon.rc")
        string(REGEX REPLACE "-.*$" "" _ver_base "${_ver}")
        string(REPLACE "." "," _ver_csv "${_ver_base}")
        set(_ver_csv "${_ver_csv},0")
        set(_res_out "${CMAKE_CURRENT_BINARY_DIR}/res/${app_name}/icon.res.obj")
        set(_res_deps "${_app_dir}/icon.rc")
        if(EXISTS "${_app_dir}/icon.ico")
            list(APPEND _res_deps "${_app_dir}/icon.ico")
        endif()
        add_custom_command(
            OUTPUT "${_res_out}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/res/${app_name}"
            COMMAND "${FASTC_WINDRES}"
                -I "${_app_dir}"
                "-DFC_WIN_VER_CSV=${_ver_csv}"
                "-DFC_WIN_VER_STR=\\\"${_ver}\\\""
                -O coff
                -i "${_app_dir}/icon.rc"
                -o "${_res_out}"
            DEPENDS ${_res_deps}
            COMMENT "Compiling Win32 resources for ${app_name} (${_ver})"
            VERBATIM
        )
        set_source_files_properties("${_res_out}" PROPERTIES
            EXTERNAL_OBJECT TRUE
            GENERATED TRUE
        )
        list(APPEND _extra_srcs "${_res_out}")
    endif()

    add_executable(${_target} EXCLUDE_FROM_ALL
        "${CMAKE_SOURCE_DIR}/export/main.c"
        "${CMAKE_SOURCE_DIR}/export/guest_adapter.c"
        "${_app_dir}/app.c"
        ${_extra_srcs}
    )

    target_include_directories(${_target} PRIVATE "${_app_dir}")
    target_link_libraries(${_target} PRIVATE fc_export_host)

    if(FASTC_TARGET_PLATFORM STREQUAL "linux-x64")
        target_link_libraries(${_target} PRIVATE fc_kernels)
        if(EXISTS "${_app_dir}/icon_x11.h")
            target_compile_definitions(${_target} PRIVATE FASTC_HAS_APP_ICON=1)
        endif()
    endif()

    if(_use_media)
        target_compile_definitions(${_target} PRIVATE FASTC_EXPORT_MEDIA=1)
        target_link_libraries(${_target} PRIVATE fc_media_opt)
    endif()

    if(_use_updater)
        target_compile_definitions(${_target} PRIVATE FASTC_EXPORT_UPDATER=1)
        target_link_libraries(${_target} PRIVATE fc_updater_opt)
    endif()

    if(NOT FASTC_UPDATE_URL STREQUAL "")
        set(_eff_upd_url "${FASTC_UPDATE_URL}")
    else()
        set(_eff_upd_url "${_APP_UPDATE_URL}")
    endif()
    if(NOT FASTC_UPDATE_FALLBACK_URL STREQUAL "")
        set(_eff_upd_fb "${FASTC_UPDATE_FALLBACK_URL}")
    else()
        set(_eff_upd_fb "${_APP_UPDATE_FALLBACK_URL}")
    endif()
    if(NOT FASTC_UPDATE_PUBKEY STREQUAL "")
        set(_eff_upd_pk "${FASTC_UPDATE_PUBKEY}")
    else()
        set(_eff_upd_pk "${_APP_UPDATE_PUBKEY}")
    endif()

    target_compile_definitions(${_target} PRIVATE
        "FASTC_APP_NAME=\"${app_name}\""
        "FASTC_APP_VERSION=\"${_ver}\""
        "FASTC_UPDATE_URL=\"${_eff_upd_url}\""
        "FASTC_UPDATE_FALLBACK_URL=\"${_eff_upd_fb}\""
        "FASTC_UPDATE_TOKEN=\"${FASTC_UPDATE_TOKEN}\""
        "FASTC_UPDATE_PUBKEY=\"${_eff_upd_pk}\""
    )

    if(FASTC_TARGET_PLATFORM STREQUAL "win-x64")
        target_compile_options(${_target} PRIVATE ${FASTC_WIN_EXPORT_FLAGS})
        target_link_options(${_target} PRIVATE
            -Os -flto -mwindows -Wl,--subsystem,windows:6.1 -Wl,--gc-sections -s -static-libgcc
        )
        set_target_properties(${_target} PROPERTIES
            OUTPUT_NAME "${app_name}"
            SUFFIX ".exe"
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin"
        )
    else()
        target_compile_options(${_target} PRIVATE ${FASTC_EXPORT_FLAGS})
        target_link_options(${_target} PRIVATE -Wl,--gc-sections -s)
        set_target_properties(${_target} PROPERTIES
            OUTPUT_NAME "${app_name}"
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin"
        )
    endif()

    add_dependencies(all_apps ${_target})
endfunction()
