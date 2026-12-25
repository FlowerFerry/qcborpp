cmake_minimum_required(VERSION 3.15)

# ── Tests must self-contain their dependencies ──

# ── 1. Fetch Catch2 (header-only test framework) ──

# Catch2 v3.7 needs C++17 to compile its string_view support
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)
FetchContent_Declare(
    Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG        v3.7.1
)
FetchContent_GetProperties(Catch2)
if(NOT Catch2_POPULATED)
    FetchContent_MakeAvailable(Catch2)
endif()
list(APPEND CMAKE_MODULE_PATH ${catch2_SOURCE_DIR}/extras)

# ── 2. Fetch and build QCBOR ──
# QCBOR is a C library. CMake languages are global, so enable C immediately
# before fetching QCBOR; this keeps earlier Catch2 configuration C++-only and
# only requires a C compiler on the QCBOR/test path.
enable_language(C)

FetchContent_Declare(
    qcbor_dep
    GIT_REPOSITORY https://github.com/laurencelundblade/QCBOR.git
    GIT_TAG        v1.2
)
# Keep QCBOR's own test target off by default, but do not overwrite a parent
# project's choice. QCBOR_OPT_DISABLE_FLOAT_HW_USE is intentionally left alone:
# the tests must run with the same QCBOR configuration as the consumer.
if(QCBOR_OPT_DISABLE_FLOAT_HW_USE)
    message(FATAL_ERROR
        "qcborpp tests require QCBOR hardware floating point. "
        "Set QCBOR_OPT_DISABLE_FLOAT_HW_USE=OFF or QCBORPP_BUILD_TESTS=OFF.")
endif()
if(NOT DEFINED BUILD_QCBOR_TEST)
    set(BUILD_QCBOR_TEST OFF CACHE STRING "Build QCBOR test suite")
endif()
FetchContent_GetProperties(qcbor_dep)
if(NOT qcbor_dep_POPULATED)
    FetchContent_MakeAvailable(qcbor_dep)
endif()

# ── 3. Test executable (unit tests only, no benchmark) ──
add_executable(qcborpp_tests
    test_encoder_primitives.cpp
    test_encoder_compounds.cpp
    test_encoder_tagged.cpp
    test_decoder_primitives.cpp
    test_decoder_compounds.cpp
    test_error.cpp
    test_roundtrip.cpp
    test_coverage_gap.cpp
    test_coverage_gap2.cpp
    test_coverage_gap3.cpp
    test_item_proxy_type.cpp
    test_static_encoder.cpp
    test_cross_validation.cpp
    test_error_paths.cpp
    test_chrono.cpp
    test_init_list.cpp
    test_decoder_convenience.cpp
    test_get_or_string_default.cpp
    test_batch_get_items_limit.cpp
    test_batch_items_spec.cpp
    test_array_container_proxy.cpp
    test_int_key_iteration.cpp
    test_byte_string_keys.cpp
    test_wrapped_cbor.cpp
    test_decimal_bigfloat_rules.cpp
    test_decoder_tagged.cpp
    test_tagged_contract.cpp
    test_recoverable_errors.cpp
    test_duplicate_keys.cpp
    test_dynamic_long_strings.cpp
    test_encoder_dtor_noexcept.cpp
    test_forced_map_validation.cpp
    test_merge_validation.cpp
    test_merge_literal_overload.cpp
    test_chained_lookup_scope.cpp
    test_proxy_scope_identity.cpp
    test_chained_builder_scope.cpp
    test_text_key_length.cpp
    test_array_scope_status.cpp
    test_decoded_item_contract.cpp
    test_coverage_gap4.cpp
    test_wire_format.cpp
    test_numeric_conversion.cpp
    test_numeric_contract.cpp
    test_decoder_finish.cpp
    test_find_api.cpp
    test_main.cpp
)

target_link_libraries(qcborpp_tests PRIVATE
    qcborpp
    Catch2::Catch2
    qcbor
)

target_include_directories(qcborpp_tests PRIVATE
    "${qcbor_dep_SOURCE_DIR}/inc"
)

target_compile_features(qcborpp_tests PRIVATE cxx_std_17)

# ── 4. Benchmark executable (separate target, not run by default) ──
add_executable(qcborpp_bench
    test_bench.cpp
    test_main.cpp
)

target_link_libraries(qcborpp_bench PRIVATE
    qcborpp
    Catch2::Catch2
    qcbor
)

target_include_directories(qcborpp_bench PRIVATE
    "${qcbor_dep_SOURCE_DIR}/inc"
)

target_compile_features(qcborpp_bench PRIVATE cxx_std_17)

# ── 4b. QCBOR_DISABLE_TAGS smoke test ──
add_executable(qcborpp_no_tags_smoke
    test_no_tags_smoke.cpp
    "${qcbor_dep_SOURCE_DIR}/src/qcbor_decode.c"
    "${qcbor_dep_SOURCE_DIR}/src/qcbor_encode.c"
    "${qcbor_dep_SOURCE_DIR}/src/qcbor_err_to_str.c"
    "${qcbor_dep_SOURCE_DIR}/src/UsefulBuf.c"
    "${qcbor_dep_SOURCE_DIR}/src/ieee754.c"
)

target_include_directories(qcborpp_no_tags_smoke PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../include"
    "${qcbor_dep_SOURCE_DIR}/inc"
)

target_compile_features(qcborpp_no_tags_smoke PRIVATE cxx_std_17)
target_compile_definitions(qcborpp_no_tags_smoke PRIVATE QCBOR_DISABLE_TAGS)

if(UNIX)
    target_link_libraries(qcborpp_no_tags_smoke PRIVATE m)
endif()

add_test(NAME qcborpp_no_tags_smoke
         COMMAND $<TARGET_FILE:qcborpp_no_tags_smoke>)

# ── 5. Register tests with CTest (bench excluded by default) ──
include(Catch)
catch_discover_tests(qcborpp_tests)
# Benchmarks are opt-in: cmake --build . --target qcborpp_bench && ctest -C bench
