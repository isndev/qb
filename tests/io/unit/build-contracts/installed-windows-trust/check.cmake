# qb-io-test-unit-installed-windows-trust (Huly QB-1284). On Windows qb-io calls crypt32 (src/qb/io/tcp/ssl/windows_trust.cpp).
# A static library links nothing itself: without crypt32 among what it asks of its consumer, qb builds, its own tests
# link by other ways, and the first program that finds the installed package fails to link. Read here:
# - LINKS, what the target asks a consumer in the same build to link;
# - with BUILD_DIR, a build that installs: the targets file an install writes for find_package(qb), as the configure
#   generated it, and the rule that installs the headers, which leaves out the private one beside that source.
#
#   cmake -DLINKS=<'|'-separated> [-DBUILD_DIR=<qb's binary directory>] -P check.cmake

cmake_minimum_required(VERSION 3.24)

function(needs_crypt32 where links) # by its name, or as a link-only requirement
    if(NOT links MATCHES "(^|[|;]|LINK_ONLY:)crypt32([|;>]|$)")
        message(FATAL_ERROR "installed-windows-trust: ${where} does not name crypt32: [${links}]")
    endif()
endfunction()

needs_crypt32("qb-io's own link interface" "${LINKS}")
if(NOT BUILD_DIR)
    message(STATUS "installed-windows-trust: OK, this build installs nothing")
    return()
endif()

file(GLOB _exports "${BUILD_DIR}/CMakeFiles/Export/*/qbTargets.cmake")
list(LENGTH _exports _count)
if(NOT _count EQUAL 1)
    message(FATAL_ERROR "installed-windows-trust: one qbTargets.cmake expected under ${BUILD_DIR}/CMakeFiles/Export, ${_count} there")
endif()
file(READ "${_exports}" _targets)
if(NOT _targets MATCHES "set_target_properties\\(qb::io PROPERTIES[^)]*INTERFACE_LINK_LIBRARIES \"([^\"]*)\"")
    message(FATAL_ERROR "installed-windows-trust: no link interface of qb::io in ${_exports}")
endif()
needs_crypt32("the installed qb::io" "${CMAKE_MATCH_1}")

file(READ "${BUILD_DIR}/cmake_install.cmake" _install)
if(NOT _install MATCHES "FILES_MATCHING REGEX \"([^\"]*)\" EXCLUDE")
    message(FATAL_ERROR "installed-windows-trust: no rule leaves a header out in ${BUILD_DIR}/cmake_install.cmake")
endif()
string(REPLACE "\\\\" "\\" _left_out "${CMAKE_MATCH_1}") # as the script's own string reads it
string(REPLACE "\\$" "$" _left_out "${_left_out}")
foreach(_header IN ITEMS windows_trust.h context.h)
    set(_installed TRUE)
    if("/src/qb/io/tcp/ssl/${_header}" MATCHES "${_left_out}")
        set(_installed FALSE)
    endif()
    set(_${_header} ${_installed})
endforeach()
if(_windows_trust.h OR NOT _context.h)
    message(FATAL_ERROR "installed-windows-trust: windows_trust.h installed: ${_windows_trust.h}, context.h: ${_context.h}, by [${_left_out}]")
endif()
message(STATUS "installed-windows-trust: OK")
