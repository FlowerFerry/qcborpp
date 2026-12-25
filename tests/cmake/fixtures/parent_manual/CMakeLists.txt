cmake_minimum_required(VERSION 3.15)
project(r15_parent_manual LANGUAGES CXX)

# Minimal parent project that provides QCBOR by setting QCBOR_INCLUDE_DIR and
# QCBOR_LIBRARY (no QCBOR CMake target at all) before adding qcborpp.
if(NOT DEFINED QCBORPP_SRC OR NOT DEFINED QCBOR_SRC)
    message(FATAL_ERROR "pass -DQCBORPP_SRC and -DQCBOR_SRC")
endif()

set(QCBOR_INCLUDE_DIR "${QCBOR_SRC}/inc")
set(QCBOR_LIBRARY "${QCBOR_LIB}")

add_subdirectory("${QCBORPP_SRC}" "${CMAKE_CURRENT_BINARY_DIR}/qcborpp")

get_target_property(_qcborpp_incs qcborpp INTERFACE_INCLUDE_DIRECTORIES)
get_target_property(_qcborpp_links qcborpp INTERFACE_LINK_LIBRARIES)
if(NOT "${QCBOR_INCLUDE_DIR}" IN_LIST _qcborpp_incs)
    message(FATAL_ERROR
        "[R15] qcborpp must use QCBOR_INCLUDE_DIR "
        "(INTERFACE_INCLUDE_DIRECTORIES='${_qcborpp_incs}')")
endif()
if(NOT "${QCBOR_LIBRARY}" IN_LIST _qcborpp_links)
    message(FATAL_ERROR
        "[R15] qcborpp must use QCBOR_LIBRARY "
        "(INTERFACE_LINK_LIBRARIES='${_qcborpp_links}')")
endif()

if(QCBORPP_BUILD_TESTS)
    foreach(_t qcborpp_tests qcborpp_bench qcborpp_no_tags_smoke)
        if(NOT TARGET ${_t})
            message(FATAL_ERROR "[R15] expected test target ${_t} is missing")
        endif()
    endforeach()
endif()
