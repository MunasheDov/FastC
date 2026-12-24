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
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${conf_path}")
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

function(fastc_c_escape raw_str out_var)
    string(REPLACE "\\" "\\\\" _esc "${raw_str}")
    string(REPLACE "\"" "\\\"" _esc "${_esc}")
    set(${out_var} "${_esc}" PARENT_SCOPE)
endfunction()

function(fastc_embed_blob app_name sym blob_path out_asm_var out_decl_var)
    get_filename_component(_abs "${blob_path}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_abs}")
    string(REPLACE "\\" "\\\\" _esc "${_abs}")
    string(REPLACE "\"" "\\\"" _esc "${_esc}")
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/gen")
    set(_asm "${CMAKE_CURRENT_BINARY_DIR}/gen/${app_name}_${sym}.S")
    set(_asm_in "${_asm}.in")
    if(FASTC_TARGET_PLATFORM STREQUAL "win-x64")
        set(_section ".section .rdata,\"dr\"")
        set(_stack "")
    else()
        set(_section ".section .rodata")
        set(_stack ".section .note.GNU-stack,\"\",@progbits")
    endif()
    set(_content "${_section}\n.balign 16\n.globl ${sym}\n${sym}:\n.incbin \"${_esc}\"\n.globl ${sym}_end\n${sym}_end:\n${_stack}\n")
    file(WRITE "${_asm_in}" "${_content}")
    add_custom_command(
        OUTPUT "${_asm}"
        COMMAND "${CMAKE_COMMAND}" -E copy "${_asm_in}" "${_asm}"
        DEPENDS "${_abs}" "${_asm_in}"
        COMMENT "Embedding ${blob_path} in ${app_name}"
        VERBATIM
    )
    set(${out_asm_var} "${_asm}" PARENT_SCOPE)
    set(${out_decl_var} "extern const u8 ${sym}[];\n" PARENT_SCOPE)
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
    set(_use_treemap FALSE)
    if("media" IN_LIST _APP_SERVICES OR FASTC_EXPORT_MEDIA)
        set(_use_media TRUE)
    endif()
    if("updater" IN_LIST _APP_SERVICES OR FASTC_EXPORT_UPDATER)
        set(_use_updater TRUE)
    endif()
    if("treemap" IN_LIST _APP_SERVICES OR FASTC_EXPORT_TREEMAP)
        set(_use_treemap TRUE)
    endif()

    set(_target "app_${app_name}")
    set(_meta_c "${CMAKE_CURRENT_BINARY_DIR}/gen/${app_name}_meta.c")

    if(FASTC_TARGET_PLATFORM STREQUAL "wasm")
        set(_wasm_meta_content
"/* Auto-generated by cmake/FastCApp.cmake — do not edit. */
#include \"fastc.h\"
#include \"app_state.h\"

extern void setup(App *, AppState *) __attribute__((weak));
extern void draw(App *, AppState *);

u64 fastc_app_state_size(void) { return (u64)sizeof(AppState); }
void fastc_app_setup(App *app, void *state) {
    if (setup) setup(app, (AppState *)state);
}
void fastc_app_draw(App *app, void *state) {
    draw(app, (AppState *)state);
}
")
        file(GENERATE OUTPUT "${_meta_c}" CONTENT "${_wasm_meta_content}")

        add_executable(${_target} EXCLUDE_FROM_ALL
            "${_app_dir}/app.c"
            "${_meta_c}"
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
    if(NOT _APP_NAME STREQUAL "")
        set(_mpris_id "${_APP_NAME}")
    else()
        set(_mpris_id "${app_name}")
    endif()

    fastc_c_escape("${app_name}" _esc_name)
    fastc_c_escape("${_ver}" _esc_ver)
    fastc_c_escape("${_eff_upd_url}" _esc_upd_url)
    fastc_c_escape("${_eff_upd_fb}" _esc_upd_fb)
    fastc_c_escape("${FASTC_UPDATE_TOKEN}" _esc_upd_tok)
    fastc_c_escape("${_eff_upd_pk}" _esc_upd_pk)
    fastc_c_escape("${_mpris_id}" _esc_mpris)

    set(_asset_decls "")
    set(_icon_fields "    .icon_blob = NULL,\n    .icon_blob_len = 0u,")
    set(_embed_icon_rgba FALSE)
    if(EXISTS "${_app_dir}/icon_rgba.bin")
        if(NOT FASTC_TARGET_PLATFORM STREQUAL "win-x64" OR NOT EXISTS "${_app_dir}/icon.rc")
            set(_embed_icon_rgba TRUE)
        endif()
    endif()
    if(_embed_icon_rgba)
        file(SIZE "${_app_dir}/icon_rgba.bin" _icon_len)
        fastc_embed_blob("${app_name}" "FASTC_APP_ICON_BLOB" "${_app_dir}/icon_rgba.bin"
                         _icon_asm _icon_decl)
        list(APPEND _extra_srcs "${_icon_asm}")
        string(APPEND _asset_decls "${_icon_decl}")
        set(_icon_fields "    .icon_blob = FASTC_APP_ICON_BLOB,\n    .icon_blob_len = ${_icon_len}u,")
    endif()
    set(_i18n_fields "    .i18n_blob = NULL,\n    .i18n_blob_len = 0u,")
    if(EXISTS "${_app_dir}/mp_i18n.fcbin")
        file(SIZE "${_app_dir}/mp_i18n.fcbin" _i18n_len)
        fastc_embed_blob("${app_name}" "FASTC_APP_I18N_BLOB" "${_app_dir}/mp_i18n.fcbin"
                         _i18n_asm _i18n_decl)
        list(APPEND _extra_srcs "${_i18n_asm}")
        string(APPEND _asset_decls "${_i18n_decl}")
        set(_i18n_fields "    .i18n_blob = FASTC_APP_I18N_BLOB,\n    .i18n_blob_len = ${_i18n_len}u,")
    endif()

    set(_media_decls "")
    set(_has_media_val "0u")
    set(_media_fields
"    .media_init = NULL,
    .media_shutdown = NULL,
    .media_set_wake_fn = NULL,
    .media_sync_os_theme = NULL,
    .media_api = NULL,
    .media_set_dir = NULL,
    .media_needs_redraw = NULL,
    .media_needs_minimized_sync = NULL,
    .media_handle_dropped_paths = NULL,
    .media_handle_file_args = NULL,
    .media_drag_hover_update = NULL,
    .media_drag_hover_clear = NULL,
    .media_poll_presence = NULL,")
    set(_mpris_fields
"#ifndef _WIN32
    .mpris_init = NULL,
    .mpris_poll = NULL,
    .mpris_update = NULL,
    .mpris_shutdown = NULL,
#endif")
    if(_use_media)
        set(_has_media_val "1u")
        set(_media_decls
"extern i32             media_init(i32 headless);
extern void            media_shutdown(void);
extern void            media_set_wake_fn(void (*fn)(void));
extern void            media_sync_os_theme(void);
extern const MediaAPI *media_api(void);
extern void            media_set_dir(const char *dir_path);
extern i32             media_needs_redraw(void);
extern i32             media_needs_minimized_sync(void);
extern i32             media_handle_dropped_paths(const char *const *paths, u32 count,
                                                  i32 has_pos, f32 drop_x, f32 drop_y);
extern i32             media_handle_file_args(const char *const *paths, u32 count);
extern void            media_drag_hover_update(const char *const *paths, u32 count,
                                               b32 paths_changed, f32 x, f32 y);
extern void            media_drag_hover_clear(void);
extern void            media_poll_presence(i32 minimized, i32 focus_gained);
")
        set(_media_fields
"    .media_init = media_init,
    .media_shutdown = media_shutdown,
    .media_set_wake_fn = media_set_wake_fn,
    .media_sync_os_theme = media_sync_os_theme,
    .media_api = media_api,
    .media_set_dir = media_set_dir,
    .media_needs_redraw = media_needs_redraw,
    .media_needs_minimized_sync = media_needs_minimized_sync,
    .media_handle_dropped_paths = media_handle_dropped_paths,
    .media_handle_file_args = media_handle_file_args,
    .media_drag_hover_update = media_drag_hover_update,
    .media_drag_hover_clear = media_drag_hover_clear,
    .media_poll_presence = media_poll_presence,")
        set(_mpris_fields
"#ifndef _WIN32
    .mpris_init = mpris_init,
    .mpris_poll = mpris_poll,
    .mpris_update = mpris_update,
    .mpris_shutdown = mpris_shutdown,
#endif")
    endif()

    set(_has_upd_val "0u")
    set(_upd_fields
"    .updater_boot_begin = NULL,
    .updater_boot_confirm = NULL,
    .updater_init = NULL,
    .updater_shutdown = NULL,
    .updater_set_wake_fn = NULL,
    .updater_set_pre_restart_fn = NULL,
    .updater_api = NULL,
    .updater_needs_redraw = NULL,")
    if(_use_updater)
        set(_has_upd_val "1u")
        set(_upd_fields
"    .updater_boot_begin = updater_boot_begin,
    .updater_boot_confirm = updater_boot_confirm,
    .updater_init = updater_init,
    .updater_shutdown = updater_shutdown,
    .updater_set_wake_fn = updater_set_wake_fn,
    .updater_set_pre_restart_fn = updater_set_pre_restart_fn,
    .updater_api = updater_api,
    .updater_needs_redraw = updater_needs_redraw,")
    endif()

    set(_treemap_decls "")
    set(_has_treemap_val "0u")
    set(_treemap_fields
"    .treemap_init = NULL,
    .treemap_shutdown = NULL,
    .treemap_api = NULL,
    .treemap_needs_redraw = NULL,
    .treemap_quit_requested = NULL,
    .treemap_cli = NULL,")
    if(_use_treemap)
        set(_has_treemap_val "1u")
        set(_treemap_decls
"extern void treemap_services_init(const char *app_name, i32 headless, i32 stdio_mode, i32 ctl_enabled, const char *socket_override);
extern void treemap_services_shutdown(void);
extern const TreemapServices *treemap_services_api(void);
extern i32 treemap_services_needs_redraw(void);
extern i32 treemap_services_quit_requested(void);
extern i32 treemap_services_cli(i32 argc, char **argv);
")
        set(_treemap_fields
"    .treemap_init = treemap_services_init,
    .treemap_shutdown = treemap_services_shutdown,
    .treemap_api = treemap_services_api,
    .treemap_needs_redraw = treemap_services_needs_redraw,
    .treemap_quit_requested = treemap_services_quit_requested,
    .treemap_cli = treemap_services_cli,")
    endif()

    set(_meta_content
"/* Auto-generated by cmake/FastCApp.cmake — do not edit. */
#include \"app_meta.h\"
#include \"fastc.h\"
#include \"app_state.h\"
${_asset_decls}
extern void setup(App *, AppState *) __attribute__((weak));
extern void draw(App *, AppState *);

u64 fastc_app_state_size(void) { return (u64)sizeof(AppState); }
void fastc_app_setup(App *app, void *state) {
    if (setup) setup(app, (AppState *)state);
}
void fastc_app_draw(App *app, void *state) {
    draw(app, (AppState *)state);
}

${_media_decls}
${_treemap_decls}
const FastCAppMeta g_fastc_app_meta = {
    .app_name = \"${_esc_name}\",
    .app_version = \"${_esc_ver}\",
    .update_url = \"${_esc_upd_url}\",
    .update_fallback_url = \"${_esc_upd_fb}\",
    .update_token = \"${_esc_upd_tok}\",
    .update_pubkey = \"${_esc_upd_pk}\",
    .update_pubkey2 = \"\",
    .mpris_identity = \"${_esc_mpris}\",
${_icon_fields}
${_i18n_fields}
    .has_media = ${_has_media_val},
    .has_updater = ${_has_upd_val},
    .has_treemap = ${_has_treemap_val},
${_media_fields}
${_mpris_fields}
${_upd_fields}
${_treemap_fields}
};
")
    file(GENERATE OUTPUT "${_meta_c}" CONTENT "${_meta_content}")

    add_executable(${_target} EXCLUDE_FROM_ALL
        "${_app_dir}/app.c"
        "${_meta_c}"
        ${_extra_srcs}
    )

    target_include_directories(${_target} PRIVATE "${_app_dir}" "${CMAKE_SOURCE_DIR}/export")
    if(_use_treemap)
        target_link_libraries(${_target} PRIVATE fc_treemap_opt)
    endif()
    target_link_libraries(${_target} PRIVATE fc_export_host)
    if(NOT FASTC_TARGET_PLATFORM STREQUAL "win-x64")
        target_link_libraries(${_target} PRIVATE fc_kernels)
    endif()

    if(_use_media)
        target_link_libraries(${_target} PRIVATE fc_media_opt)
    endif()

    if(_use_updater)
        target_link_libraries(${_target} PRIVATE fc_updater_opt)
    endif()

    # Keep FASTC_APP_VERSION defined for apps/<name>/app.c display strings.
    target_compile_definitions(${_target} PRIVATE
        "FASTC_APP_VERSION=\"${_ver}\""
    )

    if(FASTC_TARGET_PLATFORM STREQUAL "win-x64")
        target_compile_options(${_target} PRIVATE ${FASTC_WIN_EXPORT_FLAGS})
        target_link_options(${_target} PRIVATE
            -Os -flto=auto -mwindows -Wl,--subsystem,windows:6.1
            -Wl,--nxcompat -Wl,--dynamicbase -Wl,--high-entropy-va -Wl,--tsaware
            -Wl,--gc-sections -s -static-libgcc
        )
        set_target_properties(${_target} PROPERTIES
            OUTPUT_NAME "${app_name}"
            SUFFIX ".exe"
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin"
        )
    else()
        target_compile_options(${_target} PRIVATE ${FASTC_EXPORT_FLAGS})
        if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
            target_link_options(${_target} PRIVATE -Wl,--gc-sections -s -static-libgcc)
        else()
            target_link_options(${_target} PRIVATE -Wl,--gc-sections -s)
        endif()
        set_target_properties(${_target} PROPERTIES
            OUTPUT_NAME "${app_name}"
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin"
        )
    endif()

    add_dependencies(all_apps ${_target})
endfunction()
