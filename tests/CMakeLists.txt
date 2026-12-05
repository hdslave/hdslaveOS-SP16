# Tests (Catch2 v3.7.1, vendored amalgamated in third_party/catch2).
#
#   tests/unit/<module>/*.cpp   → executable tests_<module>, ctest label "unit:<module>" (ctest -L is a regex: -L unit, -L hal, -L "unit:base$")
#
# Each test executable links exactly the modules it tests (no whole-archive linking, no static registrars).
include(Catch)

set(APP_TEST_ARTIFACTS ${CMAKE_BINARY_DIR}/artifacts)
file(MAKE_DIRECTORY ${APP_TEST_ARTIFACTS})

# Cross builds (the unit) cannot run the test binaries at build time: list them when ctest runs (on the device, or
# through CMAKE_CROSSCOMPILING_EMULATOR such as qemu-arm).
set(APP_DISCOVERY_MODE POST_BUILD)
if(CMAKE_CROSSCOMPILING)
    set(APP_DISCOVERY_MODE PRE_TEST)
endif()

# ENV: environment entries for the tests (e.g. ASAN_OPTIONS for tests that load GPU drivers, which leak by design).
function(app_unit_tests module)
    cmake_parse_arguments(T "" "" "DEPS;ENV" ${ARGN})
    file(GLOB sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/unit/${module}/*.cpp)
    if(NOT sources)
        return()
    endif()
    set(target tests_${module})
    add_executable(${target} ${sources})
    target_link_libraries(${target} PRIVATE ${T_DEPS} Catch2::Catch2WithMain)
    target_include_directories(${target} PRIVATE ${PROJECT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_definitions(${target} PRIVATE APP_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
                                                 APP_ARTIFACT_DIR="${APP_TEST_ARTIFACTS}")
    app_target_defaults(${target})
    if(T_ENV)
        catch_discover_tests(${target} TEST_PREFIX "${module}: " DISCOVERY_MODE ${APP_DISCOVERY_MODE}
                             PROPERTIES LABELS "unit:${module}" ENVIRONMENT "${T_ENV}")
    else()
        catch_discover_tests(${target} TEST_PREFIX "${module}: " DISCOVERY_MODE ${APP_DISCOVERY_MODE}
                             PROPERTIES LABELS "unit:${module}")
    endif()
endfunction()

app_unit_tests(base DEPS app::base)
app_unit_tests(base_os DEPS app::base)
app_unit_tests(hal DEPS app::hal)
app_unit_tests(model DEPS app::model)
app_unit_tests(params DEPS app::params)
app_unit_tests(edit DEPS app::edit)
app_unit_tests(dsp DEPS app::dsp)
app_unit_tests(presets DEPS app::presets)
app_unit_tests(fx DEPS app::fx)
app_unit_tests(engine DEPS app::engine)
app_unit_tests(midi DEPS app::midi app::platform_shared)
app_unit_tests(sync DEPS app::sync)
app_unit_tests(services DEPS app::services)
app_unit_tests(universal DEPS app::services)
app_unit_tests(domain DEPS app::domain)
app_unit_tests(surface DEPS app::surface)
app_unit_tests(audio DEPS app::audio)
app_unit_tests(gui DEPS app::gui)
app_unit_tests(platform_shared DEPS app::platform_shared)
if(TARGET app_platform_imx6_io)
    app_unit_tests(platform_imx6 DEPS app::platform_imx6_io)
endif()

# The boot menu's app-info note in the program (tools/gen/gen_app_info.py): read back as the menu reads it, with the
# FRM1 flag (the first-frame receipt, tools/launch-transition/README.md). A file check, so cross builds run it on the
# host too. The menu displays the name and the 128 x 128 version of the icon in resources/icons/app-icon.png.
find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
add_test(NAME "app: app-info note" COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/gen/gen_app_info.py --check
                                           $<TARGET_FILE:${PROJECT_NAME}>)
set_tests_properties("app: app-info note" PROPERTIES LABELS "unit:app" PASS_REGULAR_EXPRESSION
                     "app-info: hdslaveOS-SP16 ${PROJECT_VERSION} \\(io[.]github[.]hdslave[.]hdslaveos-sp16\\), icon 128 x 128, first-frame")
add_test(NAME "app: app-info icon" COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/gen/gen_app_info.py --check
                                           $<TARGET_FILE:${PROJECT_NAME}>)
set_tests_properties("app: app-info icon" PROPERTIES LABELS "unit:app" PASS_REGULAR_EXPRESSION
                     "app-info icon: sha256 73672db0cceaba3b54d528a5acc6e9ec270e748638bb1489f37f67d340aa3cfe")

# UNIVERSAL PROJECT LOADING's table of the other apps' revisions (src/services/universal/upstreams.tsv): its format and
# rules files only; what changed upstream is tools/universal-drift.py's job, run by hand (it needs the network).
add_test(NAME "universal: upstreams table" COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/universal-drift.py
                                                   --check)
set_tests_properties("universal: upstreams table" PROPERTIES LABELS "unit:universal" PASS_REGULAR_EXPRESSION
                     "universal upstreams: [0-9]+ apps, table well formed")

# CLAP host (src/plugin): the test plug-ins are built as .clap modules next to each other; the tests load them.
set(APP_CLAP_FIXTURE_DIR ${CMAKE_CURRENT_BINARY_DIR}/clap-fixtures)
function(app_clap_fixture name)
    add_library(${name} MODULE ${ARGN})
    target_link_libraries(${name} PRIVATE app::clap)
    target_include_directories(${name} PRIVATE ${PROJECT_SOURCE_DIR}/sdk/sp16-clap/include ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(${name} PRIVATE -Wall -Wextra -Wno-missing-field-initializers -Wno-missing-designated-field-initializers ${APP_FP_FLAGS})
    set_target_properties(${name} PROPERTIES PREFIX "" SUFFIX ".clap" CXX_VISIBILITY_PRESET hidden
                                             LIBRARY_OUTPUT_DIRECTORY ${APP_CLAP_FIXTURE_DIR})
endfunction()
app_clap_fixture(clap_effect_fixture fixtures/clap/EffectFixture.cpp)
app_clap_fixture(clap_behaviour_fixture fixtures/clap/BehaviourFixture.cpp)
app_clap_fixture(clap_delay_fixture fixtures/clap/DelayFixture.cpp)
app_clap_fixture(clap_screen1_fixture fixtures/clap/Screen1Fixture.cpp)
app_clap_fixture(clap_crash_fixture fixtures/clap/BadFixture.cpp)
target_compile_definitions(clap_crash_fixture PRIVATE FIXTURE_CRASH=1)
app_clap_fixture(clap_hang_fixture fixtures/clap/BadFixture.cpp)
# The scanner's probe process (as `hdslaveos-sp16 --clap-probe`), for tests/unit/plugin/test_clap_scanner.
add_executable(clap_probe_tool fixtures/clap/ProbeTool.cpp)
target_link_libraries(clap_probe_tool PRIVATE app::plugin)
app_target_defaults(clap_probe_tool)
# The SDK's example synth, built with the SDK's own helper (sdk/sp16-clap), loaded by tests/unit/plugin.
add_subdirectory(${PROJECT_SOURCE_DIR}/sdk/sp16-clap ${CMAKE_CURRENT_BINARY_DIR}/sp16-clap-sdk)
set_target_properties(sp16_example_synth PROPERTIES LIBRARY_OUTPUT_DIRECTORY ${APP_CLAP_FIXTURE_DIR})
if(APP_WERROR)
    target_compile_options(sp16_example_synth PRIVATE -Werror)
endif()
set(APP_LV2_FIXTURE_DIR "${CMAKE_CURRENT_BINARY_DIR}/lv2-fixtures/fixture.lv2")
set(APP_LV2_REINDEXED_DIR "${CMAKE_CURRENT_BINARY_DIR}/lv2-fixtures/reindexed.lv2")
function(app_build_lv2_fixture target dir FX_GAIN FX_NOTIFY SYNTH_GAIN SYNTH_OUT)
    add_library(${target} MODULE fixtures/lv2/Fixture.c)
    target_include_directories(${target} SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/third_party/lv2/include")
    target_compile_options(${target} PRIVATE -Wall -Wextra ${APP_ARCH_FLAGS})
    set_target_properties(${target} PROPERTIES PREFIX "" OUTPUT_NAME fixture C_VISIBILITY_PRESET hidden
                          LIBRARY_OUTPUT_DIRECTORY "${dir}")
    configure_file(fixtures/lv2/manifest.ttl "${dir}/manifest.ttl" COPYONLY)
    configure_file(fixtures/lv2/ports.ttl.in "${dir}/ports.ttl" @ONLY)
endfunction()
app_build_lv2_fixture(lv2_fixture "${APP_LV2_FIXTURE_DIR}" 4 5 2 1)
app_build_lv2_fixture(lv2_fixture_reindexed "${APP_LV2_REINDEXED_DIR}" 5 4 1 2)
target_compile_definitions(lv2_fixture_reindexed PRIVATE REINDEX_LV2_PORTS)
function(app_use_lv2_fixture target)
    add_dependencies(${target} lv2_fixture)
    target_compile_definitions(${target} PRIVATE LV2_FIXTURE_DIR="${APP_LV2_FIXTURE_DIR}")
endfunction()
app_unit_tests(plugin DEPS app::plugin)
if(TARGET tests_plugin)
    app_use_lv2_fixture(tests_plugin)
    add_dependencies(tests_plugin lv2_fixture_reindexed)
    target_compile_definitions(tests_plugin PRIVATE LV2_REINDEXED_DIR="${APP_LV2_REINDEXED_DIR}")
    add_dependencies(tests_plugin clap_effect_fixture clap_behaviour_fixture sp16_example_synth clap_crash_fixture
                     clap_delay_fixture clap_hang_fixture clap_probe_tool clap_screen1_fixture)
    target_compile_definitions(tests_plugin PRIVATE CLAP_PROBE_TOOL="$<TARGET_FILE:clap_probe_tool>")
    target_include_directories(tests_plugin PRIVATE ${PROJECT_SOURCE_DIR}/sdk/sp16-clap/example)
    target_compile_definitions(tests_plugin PRIVATE CLAP_FIXTURE_DIR="${APP_CLAP_FIXTURE_DIR}")
endif()

# GUI snapshots (tests/snapshot): v2's frames against v1's (tests/snapshot/v1/*.dl), pixel for pixel.
file(GLOB APP_SNAPSHOT_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/snapshot/*.cpp)
add_executable(tests_snapshot ${APP_SNAPSHOT_SOURCES})
target_link_libraries(tests_snapshot PRIVATE app::gui Catch2::Catch2WithMain)
target_include_directories(tests_snapshot PRIVATE ${PROJECT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(tests_snapshot PRIVATE APP_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
                                                  APP_ARTIFACT_DIR="${APP_TEST_ARTIFACTS}")
app_target_defaults(tests_snapshot)
catch_discover_tests(tests_snapshot TEST_PREFIX "snapshot: " DISCOVERY_MODE ${APP_DISCOVERY_MODE}
                     PROPERTIES LABELS "snapshot")
# The launch transition's renderer (tools/launch-transition): plain C for launchers, so the C++ warning set is not
# its; tests_app checks it.
add_library(launch_transition STATIC ${PROJECT_SOURCE_DIR}/tools/launch-transition/vhs.c)
target_include_directories(launch_transition PUBLIC ${PROJECT_SOURCE_DIR}/tools)
target_compile_options(launch_transition PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wdouble-promotion
                                                 $<$<BOOL:${APP_WERROR}>:-Werror> ${APP_FP_FLAGS} ${APP_ARCH_FLAGS})
target_link_libraries(launch_transition PUBLIC m)
app_unit_tests(app DEPS app::app launch_transition)
if(TARGET tests_app AND TARGET clap_probe_tool)
    app_use_lv2_fixture(tests_app)
    # app/PluginHost mounts the CLAP test plug-ins through the scanner's probe (an instrument, the effects; the SDK's
    # example synth: remote controls and a screen; the org.sixteen.screen/1 fixture: a knob bank; for the PLUGIN page).
    add_dependencies(tests_app clap_behaviour_fixture clap_effect_fixture sp16_example_synth clap_screen1_fixture
                     clap_probe_tool)
    target_compile_definitions(tests_app PRIVATE CLAP_PROBE_TOOL="$<TARGET_FILE:clap_probe_tool>"
                                                 CLAP_FIXTURE_DIR="${APP_CLAP_FIXTURE_DIR}")
    target_include_directories(tests_app PRIVATE ${PROJECT_SOURCE_DIR}/sdk/sp16-clap/example)
endif()
if(APP_PLATFORM STREQUAL "headless")
    app_unit_tests(platform_headless DEPS app::app)
endif()
if(APP_PLATFORM STREQUAL "linux")
    # libjack and libdbus (loaded with dlopen) keep allocations of their own for the process's life (libjack's
    # constructors, libdbus's shared bus connection): LeakSanitizer cannot name them once unloaded.
    app_unit_tests(platform_linux DEPS app::platform ENV "ASAN_OPTIONS=detect_leaks=0")
    # Real X display and GPU driver (skipped without DISPLAY). The drivers' own allocations are never freed.
    app_unit_tests(platform_linux_gpu DEPS app::platform app::gui ENV "ASAN_OPTIONS=detect_leaks=0")
endif()

# Python tests below tests/unit (tests/unit/<area>/test_*.py): one ctest per script, label "unit:<area>"; exit 77 =
# skipped. APP_SOURCE_DIR / APP_BINARY_DIR in the environment.
find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
file(GLOB_RECURSE APP_PY_TESTS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_*.py)
foreach(script IN LISTS APP_PY_TESTS)
    file(RELATIVE_PATH rel ${CMAKE_CURRENT_SOURCE_DIR}/unit ${script})
    get_filename_component(stem ${script} NAME_WE)
    get_filename_component(area ${rel} DIRECTORY)
    add_test(NAME "${area}: ${stem}" COMMAND Python3::Interpreter ${script})
    set_tests_properties("${area}: ${stem}" PROPERTIES LABELS "unit:${area}" SKIP_RETURN_CODE 77
        ENVIRONMENT "APP_SOURCE_DIR=${PROJECT_SOURCE_DIR};APP_BINARY_DIR=${CMAKE_BINARY_DIR}")
endforeach()

# Golden audio suites (tests/golden): the runner, one ctest per case, the harness self-tests.
add_subdirectory(golden)

# Benches (tests/bench): built with the tests, run by hand for numbers (linux-release preset, or under qemu-arm for the
# unit's ABI); ctest runs each once as a smoke (label "bench").
function(app_bench name)
    cmake_parse_arguments(B "" "" "DEPS" ${ARGN})
    add_executable(${name} ${CMAKE_CURRENT_SOURCE_DIR}/bench/${name}.cpp)
    target_link_libraries(${name} PRIVATE ${B_DEPS})
    target_include_directories(${name} PRIVATE ${PROJECT_SOURCE_DIR}/src)
    app_target_defaults(${name})
    add_test(NAME "bench: ${name}" COMMAND ${name} 0 ${APP_TEST_ARTIFACTS}/${name})
    set_tests_properties("bench: ${name}" PROPERTIES LABELS bench)
endfunction()

app_bench(bench_project DEPS app::services)

# BENCH-harness executables (tests/bench/harness/Bench.h): <bench> [mode] [folder] [filter]; mode 0 is the ctest smoke.
function(app_harness_bench name)
    cmake_parse_arguments(B "" "" "DEPS" ${ARGN})
    add_executable(${name} ${CMAKE_CURRENT_SOURCE_DIR}/bench/${name}.cpp ${CMAKE_CURRENT_SOURCE_DIR}/bench/harness/Bench.cpp)
    target_link_libraries(${name} PRIVATE ${B_DEPS})
    target_include_directories(${name} PRIVATE ${PROJECT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR})
    app_target_defaults(${name})
    add_test(NAME "bench: ${name}" COMMAND ${name} 0 ${APP_TEST_ARTIFACTS}/${name})
    set_tests_properties("bench: ${name}" PROPERTIES LABELS bench)
endfunction()

app_harness_bench(bench_fx DEPS app::engine app::fx app::dsp app::base)
app_harness_bench(bench_engine DEPS app::engine app::fx app::dsp app::base)
app_harness_bench(bench_midifx DEPS app::engine app::params app::model app::base)
app_harness_bench(bench_decode DEPS app::services)
app_harness_bench(bench_sample_memory DEPS app::engine app::fx app::services app::dsp app::base)
app_harness_bench(bench_plugin DEPS app::plugin)
add_dependencies(bench_plugin clap_behaviour_fixture sp16_example_synth)
target_compile_definitions(bench_plugin PRIVATE CLAP_FIXTURE_DIR="${APP_CLAP_FIXTURE_DIR}")

app_use_lv2_fixture(bench_plugin)
