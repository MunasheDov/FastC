# C test harnesses (built into <build>/tests) and CTest suite registration.

set(FASTC_TEST_OUT_DIR "${CMAKE_BINARY_DIR}/tests")

function(fastc_add_c_test target_name)
    cmake_parse_arguments(ARG "" "" "SRCS;LIBS;COMPILE_OPTS;LINK_OPTS" ${ARGN})
    add_executable(${target_name} EXCLUDE_FROM_ALL ${ARG_SRCS})
    target_include_directories(${target_name} PRIVATE ${FASTC_HOST_INCLUDES})
    target_compile_options(${target_name} PRIVATE
        ${FASTC_BASE_FLAGS} -ffunction-sections -fdata-sections ${ARG_COMPILE_OPTS}
    )
    target_link_options(${target_name} PRIVATE -Wl,--gc-sections ${ARG_LINK_OPTS})
    target_link_libraries(${target_name} PRIVATE ${ARG_LIBS} fc_host_core)
    set_target_properties(${target_name} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${FASTC_TEST_OUT_DIR}"
    )
endfunction()

fastc_add_c_test(prof-test
    SRCS tests/prof_test.c
)

fastc_add_c_test(module-probe
    SRCS tools/module_probe.c
    LIBS fc_host_ui ${FASTC_TCC_LIB} m
    LINK_OPTS -rdynamic ${FASTC_OS_ATOMIC_LINK}
)

fastc_add_c_test(recovery-fault-test
    SRCS tests/recovery_fault_test.c
    LIBS ${FASTC_TCC_LIB} m
)

fastc_add_c_test(repetition-test
    SRCS tests/repetition_test.c
)

fastc_add_c_test(guest-render-test
    SRCS tests/guest_render_test.c
    LIBS m
)

fastc_add_c_test(scratch-test
    SRCS tests/scratch_test.c
)

fastc_add_c_test(ui-test
    SRCS tests/ui_test.c
    LIBS fc_host_ui m
)

fastc_add_c_test(media-queries-test
    SRCS tests/media_queries_test.c
    LIBS fc_media_opt
)

fastc_add_c_test(widgets-test
    SRCS tests/widgets_test.c
    LIBS fc_host_ui fc_kernels m
)

fastc_add_c_test(sw-render-test
    SRCS tests/sw_render_test.c
    LIBS fc_host_ui m
)

fastc_add_c_test(treemap-test
    SRCS tests/treemap_test.c
    LIBS m
)

fastc_add_c_test(treemap-services-test
    SRCS tests/treemap_services_test.c
    LIBS fc_treemap_opt m
)

fastc_add_c_test(treemap-standalone-test
    SRCS tests/treemap_standalone_test.c
    COMPILE_OPTS -DFASTC_TREEMAP_BIN=\"${CMAKE_SOURCE_DIR}/bin/treemap\"
)
if(TARGET app_treemap)
    add_dependencies(treemap-standalone-test app_treemap)
endif()

fastc_add_c_test(decisions-test
    SRCS tests/decisions_test.c
)

fastc_add_c_test(schema-test
    SRCS tests/schema_test.c
)

fastc_add_c_test(updater-test
    SRCS tests/updater_test.c
    LIBS fc_updater_opt
)

# Native scenario harness: keep these fixtures independent of Python and the
# full host test stack.  Each group remains independently runnable by CTest.
add_executable(fc_scenarios
    tests/native/runner.c
    tests/native/os_session.c
    tests/native/scenarios/demo.c
    tests/native/scenarios/musicplayer.c
)
target_include_directories(fc_scenarios PRIVATE
    "${CMAKE_SOURCE_DIR}/tests/native"
    "${CMAKE_SOURCE_DIR}/include"
    "${CMAKE_SOURCE_DIR}/host"
)
target_compile_options(fc_scenarios PRIVATE ${FASTC_BASE_FLAGS})
add_executable(fc_pcm tests/native/pcm_cli.c)
target_include_directories(fc_pcm PRIVATE
    "${CMAKE_SOURCE_DIR}/include"
    "${CMAKE_SOURCE_DIR}/host"
)
target_compile_options(fc_pcm PRIVATE -O2)
target_link_libraries(fc_pcm PRIVATE fc_host_core m)
set_target_properties(fc_pcm PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin")
target_link_libraries(fc_scenarios PRIVATE fc_host_core m)
add_dependencies(fc_scenarios fastc fc_pcm)
set_target_properties(fc_scenarios PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin"
)

add_executable(fc_standalone_test tests/native/os_standalone.c tests/native/os_session.c)
target_include_directories(fc_standalone_test PRIVATE
    "${CMAKE_SOURCE_DIR}/include"
    "${CMAKE_SOURCE_DIR}/host"
)
target_link_libraries(fc_standalone_test PRIVATE fc_host_core m)
set_target_properties(fc_standalone_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin")
fastc_add_c_test(library-test SRCS tests/native/scenarios/library.c LIBS fc_media_opt fc_host_audio m)
fastc_add_c_test(metadata-test SRCS tests/native/scenarios/metadata.c LIBS fc_thirdparty_codecs m)
fastc_add_c_test(musicplayer-core-test
    SRCS tests/native/musicplayer_core.c tests/native/mp_harness.c tests/native/mp_fixtures.c
    LIBS m
)
add_dependencies(musicplayer-core-test fastc)
fastc_add_c_test(musicplayer-media-test
    SRCS tests/native/musicplayer_media.c tests/native/mp_harness.c tests/native/mp_fixtures.c
    LIBS m
)
add_dependencies(musicplayer-media-test fastc)
fastc_add_c_test(musicplayer-tags-test
    SRCS tests/native/musicplayer_tags.c tests/native/mp_harness.c tests/native/mp_fixtures.c
    LIBS m
)
add_dependencies(musicplayer-tags-test fastc)
add_custom_target(check_units DEPENDS metadata-test library-test fc_pcm media-queries-test ui-test
    widgets-test sw-render-test scratch-test treemap-test treemap-services-test decisions-test schema-test guest-render-test
    prof-test prof_dump module-probe recovery-fault-test repetition reuse repetition-test style_check gen_musicplayer_icon)
add_dependencies(check_units style_lint)
add_custom_target(check_dev DEPENDS check_units fc_scenarios)
add_custom_target(check_player_inputs DEPENDS metadata-test library-test fc_scenarios fc_standalone_test app_musicplayer fc_pcm fastc musicplayer-core-test musicplayer-media-test musicplayer-tags-test)
add_custom_target(build_tests
    DEPENDS
        fastc prof_dump style_check fc_gates gen_i18n gen_musicplayer_icon repetition reuse fc_release fc_update_server
        media-queries-test ui-test widgets-test sw-render-test scratch-test treemap-test treemap-services-test
        decisions-test schema-test guest-render-test prof-test module-probe
        recovery-fault-test repetition-test updater-test fc_scenarios check_player_inputs
        treemap-standalone-test
        musicplayer-core-test musicplayer-media-test musicplayer-tags-test
)
if(TARGET app_demo)
    add_dependencies(build_tests app_demo)
endif()

# ---- CTest registrations ----
option(FASTC_NATIVE_SCENARIOS_ONLY "Configure only the Python-free native scenario slice" OFF)
function(fastc_register_test name)
    cmake_parse_arguments(ARG "SERIAL;ALLOW_CLANG" "TIMEOUT;COST" "COMMAND;LABELS" ${ARGN})
    add_test(NAME "${name}"
        COMMAND ${ARG_COMMAND}
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
    if(NOT ARG_TIMEOUT)
        set(ARG_TIMEOUT 45)
    endif()
    set_tests_properties("${name}" PROPERTIES
        TIMEOUT "${ARG_TIMEOUT}"
        LABELS "${ARG_LABELS}"
    )
    if(NOT ARG_ALLOW_CLANG)
        set_tests_properties("${name}" PROPERTIES ENVIRONMENT "FASTC_NO_CLANG=1")
    endif()
    if(ARG_SERIAL)
        set_tests_properties("${name}" PROPERTIES RUN_SERIAL TRUE)
    endif()
    if(ARG_COST)
        set_tests_properties("${name}" PROPERTIES COST "${ARG_COST}")
    endif()
endfunction()

fastc_register_test(test-musicplayer-standalone COMMAND "$<TARGET_FILE:fc_standalone_test>" LABELS native integration)
fastc_register_test(test-musicplayer-metadata COMMAND "$<TARGET_FILE:metadata-test>" LABELS native unit)
fastc_register_test(test-musicplayer-library COMMAND "$<TARGET_FILE:library-test>" LABELS native unit)
fastc_register_test(test-musicplayer-pcm COMMAND "$<TARGET_FILE:fc_pcm>" LABELS native unit)
fastc_register_test(test-scenarios-demo
    COMMAND "${CMAKE_SOURCE_DIR}/bin/fc_scenarios" --group demo
    LABELS native scenarios
)
fastc_register_test(test-musicplayer-scenarios
    COMMAND "${CMAKE_SOURCE_DIR}/bin/fc_scenarios" --group musicplayer
    LABELS native scenarios
)

if(FASTC_NATIVE_SCENARIOS_ONLY)
    message(STATUS "Only native scenarios registered; not the full suite")
    return()
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)

# Latency-sensitive perf gate runs alone so parallel load never skews budgets.
fastc_register_test(gate:perf
    COMMAND $<TARGET_FILE:fc_gates> perf
    LABELS gate perf
    SERIAL
    COST 100
)

# Unit tests
fastc_register_test(test-ui         COMMAND "$<TARGET_FILE:ui-test>"            LABELS unit)
fastc_register_test(test-repetition
    COMMAND "$<TARGET_FILE:repetition-test>"
    LABELS unit)
set_tests_properties(test-repetition PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
fastc_register_test(test-musicplayer-i18n
    COMMAND $<TARGET_FILE:gen_i18n> --check --csv apps/musicplayer/locales.csv
            --bin apps/musicplayer/mp_i18n.fcbin --ids apps/musicplayer/mp_i18n_ids.h --prefix Mp
    LABELS unit)
set_tests_properties(test-musicplayer-i18n PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
fastc_register_test(test-musicplayer-icon
    COMMAND $<TARGET_FILE:gen_musicplayer_icon> --check
            --ico apps/musicplayer/icon.ico --blob apps/musicplayer/icon_rgba.bin
    LABELS unit)
set_tests_properties(test-musicplayer-icon PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
fastc_register_test(test-media-queries COMMAND "$<TARGET_FILE:media-queries-test>" LABELS unit)
fastc_register_test(test-widgets    COMMAND "$<TARGET_FILE:widgets-test>"       LABELS unit)
fastc_register_test(test-sw-render  COMMAND "$<TARGET_FILE:sw-render-test>"     LABELS unit)
fastc_register_test(test-scratch    COMMAND "$<TARGET_FILE:scratch-test>"       LABELS unit)
fastc_register_test(test-treemap    COMMAND "$<TARGET_FILE:treemap-test>"       LABELS unit)
fastc_register_test(test-treemap-services COMMAND "$<TARGET_FILE:treemap-services-test>" LABELS unit)
fastc_register_test(test-treemap-standalone COMMAND "$<TARGET_FILE:treemap-standalone-test>" LABELS native integration)
fastc_register_test(test-decisions  COMMAND "$<TARGET_FILE:decisions-test>" .   LABELS unit)
fastc_register_test(test-schema     COMMAND "$<TARGET_FILE:schema-test>"        LABELS unit)
fastc_register_test(test-render     COMMAND "$<TARGET_FILE:guest-render-test>"  LABELS unit)
fastc_register_test(test-prof       COMMAND "$<TARGET_FILE:prof-test>" "${CMAKE_SOURCE_DIR}/bin/prof_dump" LABELS unit)
fastc_register_test(test-recovery-c COMMAND "$<TARGET_FILE:recovery-fault-test>" LABELS unit)

fastc_register_test(test-modules
    COMMAND sh -ec "
        ${FASTC_TEST_OUT_DIR}/module-probe
        FASTC_PROBE_DEMO=1 timeout 10 ${FASTC_TEST_OUT_DIR}/module-probe
        FASTC_PROBE_DEMO=1 FASTC_BOUNDS_OBJECT=\"${FASTC_TCC_DIR}/bcheck.o\" FASTC_BACKTRACE_OBJECT=\"${FASTC_TCC_DIR}/bt-exe.o\" timeout 10 ${FASTC_TEST_OUT_DIR}/module-probe --bounds
        FASTC_BOUNDS_OBJECT=\"${FASTC_TCC_DIR}/bcheck.o\" FASTC_BACKTRACE_OBJECT=\"${FASTC_TCC_DIR}/bt-exe.o\" ${FASTC_TEST_OUT_DIR}/module-probe --bounds
        rc=0; FASTC_BOUNDS_OBJECT=\"${FASTC_TCC_DIR}/bcheck.o\" FASTC_BACKTRACE_OBJECT=\"${FASTC_TCC_DIR}/bt-exe.o\" FASTC_PROBE_FAULT=stack ${FASTC_TEST_OUT_DIR}/module-probe --bounds || rc=\$?; test \$rc -eq 75
        rc=0; FASTC_BOUNDS_OBJECT=\"${FASTC_TCC_DIR}/bcheck.o\" FASTC_BACKTRACE_OBJECT=\"${FASTC_TCC_DIR}/bt-exe.o\" FASTC_PROBE_FAULT=state ${FASTC_TEST_OUT_DIR}/module-probe --bounds || rc=\$?; test \$rc -eq 75
    "
    LABELS unit
)

# Integration tests (3 parallel musicplayer shards start first at COST 80)
fastc_register_test(test-musicplayer-core  COMMAND "$<TARGET_FILE:musicplayer-core-test>" LABELS integration COST 80)
fastc_register_test(test-musicplayer-media COMMAND "$<TARGET_FILE:musicplayer-media-test>" LABELS integration COST 80)
fastc_register_test(test-musicplayer-tags  COMMAND "$<TARGET_FILE:musicplayer-tags-test>" LABELS integration COST 80)
fastc_register_test(test-project           COMMAND "${Python3_EXECUTABLE}" tests/project_test.py                   LABELS integration COST 60)
fastc_register_test(test-recovery          COMMAND "${Python3_EXECUTABLE}" tests/recovery_test.py                  LABELS integration COST 55)
fastc_register_test(test-plugins           COMMAND "${Python3_EXECUTABLE}" tests/multi_plugin_test.py              LABELS integration COST 45)
fastc_register_test(test-updater           COMMAND "${Python3_EXECUTABLE}" tests/updater_test.py                   LABELS integration COST 35)

# Verification gates
fastc_register_test(gate:layout    COMMAND $<TARGET_FILE:fc_gates> layout --jobs 4    LABELS gate COST 50)
fastc_register_test(gate:style     COMMAND $<TARGET_FILE:style_check>                LABELS gate COST 20)
fastc_register_test(gate:cross     COMMAND "${CMAKE_SOURCE_DIR}/scripts/check_cross.sh" --jobs 4 LABELS gate COST 25)
fastc_register_test(gate:clang     COMMAND $<TARGET_FILE:fc_gates> clang --jobs 4     LABELS gate ALLOW_CLANG COST 20)
fastc_register_test(gate:stale     COMMAND $<TARGET_FILE:fc_gates> stale              LABELS gate COST 15)
fastc_register_test(gate:contracts COMMAND $<TARGET_FILE:fc_gates> contracts          LABELS gate COST 10)
