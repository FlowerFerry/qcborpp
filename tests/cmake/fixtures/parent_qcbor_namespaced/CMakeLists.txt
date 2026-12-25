cmake_minimum_required(VERSION 3.15)
project(r15_parent_qcbor_namespaced LANGUAGES CXX)

# Minimal parent project that provides QCBOR as a find_package-style imported
# target QCBOR::qcbor (no plain qcbor target) before adding qcborpp.
if(NOT DEFINED QCBORPP_SRC OR NOT DEFINED QCBOR_SRC)
    message(FATAL_ERROR "pass -DQCBORPP_SRC and -DQCBOR_SRC")
endif()

add_library(QCBOR::qcbor INTERFACE IMPORTED)
set_target_properties(QCBOR::qcbor PROPERTIES
    INTERFACE_INCLUDE_DIRECTORIES "${QCBOR_SRC}/inc")
if(DEFINED QCBOR_LIB AND NOT "${QCBOR_LIB}" STREQUAL "")
    set_target_properties(QCBOR::qcbor PROPERTIES
        INTERFACE_LINK_LIBRARIES "${QCBOR_LIB}")
endif()

add_subdirectory("${QCBORPP_SRC}" "${CMAKE_CURRENT_BINARY_DIR}/qcborpp")

get_target_property(_qcborpp_links qcborpp INTERFACE_LINK_LIBRARIES)
if(NOT "QCBOR::qcbor" IN_LIST _qcborpp_links)
    message(FATAL_ERROR
        "[R15] qcborpp must reuse the parent-provided QCBOR::qcbor target "
        "(INTERFACE_LINK_LIBRARIES='${_qcborpp_links}')")
endif()

if(QCBORPP_BUILD_TESTS)
    foreach(_t qcborpp_tests qcborpp_bench qcborpp_no_tags_smoke)
        if(NOT TARGET ${_t})
            message(FATAL_ERROR "[R15] expected test target ${_t} is missing")
        endif()
    endforeach()
endif()
