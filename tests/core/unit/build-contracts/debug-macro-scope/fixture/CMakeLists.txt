# The DEBUG build check (cmake/qbAbiLayout.cmake, qb_add_debug_macro_build_test) on qb's shape: C enabled in a
# subdirectory alone (qb configured on its own enables C in src/qb/ev only), C++ at the top. PLANT=msvc gives the
# subdirectory's C compiler the Microsoft kind -- what cl is --, PLANT=gnu the GNU kind, in that directory's scope
# alone; PLANT=no-id leaves it no id. Beside the C++ unit, a part of an amalgamation listed HEADER_FILE_ONLY and a .c given
# LANGUAGE CXX. Each language's compiler and kind, as the directory that enables it has them, are written to
# kind-<LANG>.txt: what check.cmake (beside this directory) expects the check to read.
cmake_minimum_required(VERSION 3.24)
project(qb_debug_macro_scope LANGUAGES CXX)
set(QB_BUILD_TESTS ON)
set(QB_CXX_STANDARD 20)
function(qb_error_message)
    message(FATAL_ERROR "[qb] ${ARGN}")
endfunction()
function(qb_status_message)
    message(STATUS "[qb] ${ARGN}")
endfunction()
include("${QB_CMAKE_MODULE_DIR}/qbAbiLayout.cmake")
enable_testing()
add_subdirectory(c)
add_library(scope_cxx STATIC cxx_unit.cpp parts.cpp lang_cxx.c)
set_source_files_properties(parts.cpp PROPERTIES HEADER_FILE_ONLY ON) # no unit: listed for an IDE, never compiled
set_source_files_properties(lang_cxx.c PROPERTIES LANGUAGE CXX)      # a C++ unit whatever its extension
qb_add_debug_macro_build_test(MODULE scope NAME dm LIBRARIES_UNDER "${CMAKE_CURRENT_SOURCE_DIR}")
file(WRITE "${CMAKE_BINARY_DIR}/kind-CXX.txt"
     "${CMAKE_CXX_COMPILER}|${CMAKE_CXX_COMPILER_ID}|${CMAKE_CXX_COMPILER_FRONTEND_VARIANT}")
