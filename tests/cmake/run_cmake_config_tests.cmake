# tests/cmake/run_cmake_config_tests.cmake
#
# [R15] CMake configuration regression test: qcborpp must configure cleanly no
# matter how the surrounding project supplies QCBOR, with QCBORPP_BUILD_TESTS
# enabled and disabled.
#
# Matrix (one nested configure per row):
#   standalone_default     qcborpp alone; tests default ON (top-level build)
#   standalone_off         qcborpp alone; tests OFF; C compiler must not be used
#   parent_qcbor_default   parent provides `qcbor` target; tests default OFF
#   parent_qcbor_on        parent provides `qcbor` target; tests ON
#   parent_ns_default      parent provides `QCBOR::qcbor`; tests default OFF
#   parent_ns_on           parent provides `QCBOR::qcbor`; tests ON
#   parent_manual_default  parent sets QCBOR_INCLUDE_DIR/QCBOR_LIBRARY; default
#   parent_manual_on       parent sets QCBOR_INCLUDE_DIR/QCBOR_LIBRARY; tests ON
#
# The fixtures under tests/cmake/fixtures/ assert the QCBOR link wiring and,
# with tests on, that qcborpp_tests / qcborpp_bench / qcborpp_no_tags_smoke
# exist.  This script asserts configure success, test registration
# (tests/CTestTestfile.cmake) and whether the C language was enabled.
#
# Configure-only matrix: each tests=ON configure also configures Catch2, so
# the CTest registration in tests/CMakeLists.txt skips cross builds.
#
# Required: -DQC_QCBORPP_SRC=<repo> -DQC_QCBOR_SRC=<qcbor src>
#           -DQC_CATCH2_SRC=<catch2 src> -DQC_WORK_DIR=<scratch dir>
# Optional: -DQC_QCBOR_LIB=<qcbor library file> (placeholder is fine, the
#           fixtures are configured, never built)
#           -DQC_GENERATOR=... -DQC_GENERATOR_PLATFORM=...
#           -DQC_GENERATOR_TOOLSET=... -DQC_BUILD_TYPE=Release
#           -DQC_C_COMPILER=... -DQC_CXX_COMPILER=...

cmake_minimum_required(VERSION 3.15)

foreach(_required QC_QCBORPP_SRC QC_QCBOR_SRC QC_CATCH2_SRC QC_WORK_DIR)
    if(NOT DEFINED ${_required} OR "${${_required}}" STREQUAL "")
        message(FATAL_ERROR
            "[R15] run_cmake_config_tests.cmake requires -D${_required}=...")
    endif()
endforeach()

if(NOT DEFINED QC_QCBOR_LIB OR "${QC_QCBOR_LIB}" STREQUAL "")
    set(QC_QCBOR_LIB "${QC_WORK_DIR}/libqcbor_placeholder.a")
endif()

set(_fixtures "${CMAKE_CURRENT_LIST_DIR}/fixtures")

# ── Nested configure arguments ──

set(_gen_args)
set(_multi_config FALSE)
if(DEFINED QC_GENERATOR AND NOT "${QC_GENERATOR}" STREQUAL "")
    list(APPEND _gen_args -G "${QC_GENERATOR}")
    if(DEFINED QC_GENERATOR_PLATFORM AND NOT "${QC_GENERATOR_PLATFORM}" STREQUAL "")
        list(APPEND _gen_args -A "${QC_GENERATOR_PLATFORM}")
    endif()
    if(DEFINED QC_GENERATOR_TOOLSET AND NOT "${QC_GENERATOR_TOOLSET}" STREQUAL "")
        list(APPEND _gen_args -T "${QC_GENERATOR_TOOLSET}")
    endif()
    if(QC_GENERATOR MATCHES "Visual Studio|Xcode|Ninja Multi-Config")
        set(_multi_config TRUE)
    endif()
endif()

set(_dep_args
    "-DFETCHCONTENT_SOURCE_DIR_CATCH2=${QC_CATCH2_SRC}"
    "-DFETCHCONTENT_SOURCE_DIR_QCBOR_DEP=${QC_QCBOR_SRC}"
    "-DQCBORPP_SRC=${QC_QCBORPP_SRC}"
    "-DQCBOR_SRC=${QC_QCBOR_SRC}"
    "-DQCBOR_LIB=${QC_QCBOR_LIB}"
)

# ── Cases: name|source|tests switch|tests expected|C language expected ──

set(_cases
    "standalone_default|${QC_QCBORPP_SRC}|DEFAULT|on|on"
    "standalone_off|${QC_QCBORPP_SRC}|OFF|off|off"
    "parent_qcbor_default|${_fixtures}/parent_qcbor|DEFAULT|off|on"
    "parent_qcbor_on|${_fixtures}/parent_qcbor|ON|on|on"
    "parent_ns_default|${_fixtures}/parent_qcbor_namespaced|DEFAULT|off|off"
    "parent_ns_on|${_fixtures}/parent_qcbor_namespaced|ON|on|on"
    "parent_manual_default|${_fixtures}/parent_manual|DEFAULT|off|off"
    "parent_manual_on|${_fixtures}/parent_manual|ON|on|on"
)

file(MAKE_DIRECTORY "${QC_WORK_DIR}")

set(_total 0)
set(_failed_names)

foreach(_case IN LISTS _cases)
    string(REPLACE "|" ";" _fields "${_case}")
    list(GET _fields 0 _name)
    list(GET _fields 1 _src)
    list(GET _fields 2 _tests_switch)
    list(GET _fields 3 _expect_tests)
    list(GET _fields 4 _expect_c)

    set(_bdir "${QC_WORK_DIR}/${_name}")
    set(_log "${_bdir}.log")
    file(REMOVE_RECURSE "${_bdir}")

    set(_args ${_gen_args} ${_dep_args})
    if(NOT _multi_config)
        if(DEFINED QC_BUILD_TYPE AND NOT "${QC_BUILD_TYPE}" STREQUAL "")
            list(APPEND _args "-DCMAKE_BUILD_TYPE=${QC_BUILD_TYPE}")
        endif()
        if(DEFINED QC_CXX_COMPILER AND NOT "${QC_CXX_COMPILER}" STREQUAL "")
            list(APPEND _args "-DCMAKE_CXX_COMPILER=${QC_CXX_COMPILER}")
        endif()
    endif()
    if(_tests_switch STREQUAL "ON")
        list(APPEND _args "-DQCBORPP_BUILD_TESTS=ON")
    elseif(_tests_switch STREQUAL "OFF")
        list(APPEND _args "-DQCBORPP_BUILD_TESTS=OFF")
    endif()
    if(NOT _multi_config)
        if(_expect_c STREQUAL "off")
            # A bogus C compiler proves the C language is never enabled.
            list(APPEND _args
                "-DCMAKE_C_COMPILER=${QC_WORK_DIR}/no_c_compiler_required")
        elseif(DEFINED QC_C_COMPILER AND NOT "${QC_C_COMPILER}" STREQUAL "")
            list(APPEND _args "-DCMAKE_C_COMPILER=${QC_C_COMPILER}")
        endif()
    endif()

    execute_process(
        COMMAND "${CMAKE_COMMAND}" -S "${_src}" -B "${_bdir}" ${_args}
        RESULT_VARIABLE _rc
        OUTPUT_VARIABLE _out
        ERROR_VARIABLE _err
        TIMEOUT 600
    )
    file(WRITE "${_log}" "${_out}\n${_err}\n")

    set(_problems "")
    if(NOT _rc STREQUAL "0")
        list(APPEND _problems "configure failed (rc=${_rc})")
    endif()

    # Where the nested project keeps qcborpp's tests/CMakeLists.txt build dir.
    if(_src STREQUAL QC_QCBORPP_SRC)
        set(_testfile "${_bdir}/tests/CTestTestfile.cmake")
    else()
        set(_testfile "${_bdir}/qcborpp/tests/CTestTestfile.cmake")
    endif()
    if(_expect_tests STREQUAL "on")
        if(NOT EXISTS "${_testfile}")
            list(APPEND _problems
                "tests expected but ${_testfile} is missing")
        endif()
    else()
        if(EXISTS "${_testfile}")
            list(APPEND _problems
                "tests disabled but ${_testfile} exists")
        endif()
    endif()

    if(_expect_c STREQUAL "on")
        if(NOT "${_out}\n${_err}" MATCHES "The C compiler identification is")
            list(APPEND _problems "C language was not enabled")
        endif()
    else()
        if("${_out}\n${_err}" MATCHES "The C compiler identification is")
            list(APPEND _problems
                "C compiler was probed although no C compiler is available")
        endif()
    endif()

    math(EXPR _total "${_total} + 1")
    if(_problems STREQUAL "")
        message(STATUS "[R15] PASS ${_name}")
    else()
        list(JOIN _problems "; " _problem_text)
        message(STATUS "[R15] FAIL ${_name}: ${_problem_text}")
        set(_errlines)
        file(STRINGS "${_log}" _errlines REGEX "CMake Error|^  [A-Za-z].*")
        list(LENGTH _errlines _nlines)
        if(_nlines GREATER 8)
            list(SUBLIST _errlines 0 8 _errlines)
        endif()
        foreach(_line IN LISTS _errlines)
            message(STATUS "[R15]   ${_line}")
        endforeach()
        message(STATUS "[R15]   full log: ${_log}")
        list(APPEND _failed_names ${_name})
    endif()
endforeach()

if(_failed_names)
    list(LENGTH _failed_names _nfailed)
    list(JOIN _failed_names ", " _failed_text)
    message(FATAL_ERROR
        "[R15] ${_nfailed}/${_total} CMake configuration cases failed: ${_failed_text}")
endif()

message(STATUS "[R15] all ${_total} CMake configuration cases passed")
