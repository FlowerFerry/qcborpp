cmake_minimum_required(VERSION 3.15)
project(r15_parent_qcbor LANGUAGES C CXX)

# Minimal parent project that provides the QCBOR library target before adding
# qcborpp (the reproduction from [R15]).
if(NOT DEFINED QCBORPP_SRC OR NOT DEFINED QCBOR_SRC)
    message(FATAL_ERROR "pass -DQCBORPP_SRC and -DQCBOR_SRC")
endif()

add_subdirectory("${QCBOR_SRC}" "${CMAKE_CURRENT_BINARY_DIR}/qcbor")
add_subdirectory("${QCBORPP_SRC}" "${CMAKE_CURRENT_BINARY_DIR}/qcborpp")

# qcborpp must reuse the parent's qcbor target instead of fetching another copy.
get_target_property(_qcborpp_links qcborpp INTERFACE_LINK_LIBRARIES)
if(NOT ("qcbor" IN_LIST _qcborpp_links OR "QCBOR::qcbor" IN_LIST _qcborpp_links))
    message(FATAL_ERROR
        "[R15] qcborpp must reuse the parent-provided qcbor target "
        "(INTERFACE_LINK_LIBRARIES='${_qcborpp_links}')")
endif()

if(QCBORPP_BUILD_TESTS)
    foreach(_t qcborpp_tests qcborpp_bench qcborpp_no_tags_smoke)
        if(NOT TARGET ${_t})
            message(FATAL_ERROR "[R15] expected test target ${_t} is missing")
        endif()
    endforeach()
endif()
