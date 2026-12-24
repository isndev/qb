# qb's compiler module on its own (Huly QB-1284), with QB_SANITIZE as check.cmake gives it: the two option lists are
# written out, with CMake's options for interprocedural optimization, and a library is given qb's options as qb's own
# targets are. PLANT is what the tree has around the module:
#   nothing        a compiler that works
#   no-link        a tree that links no program
#   no-compile     a flag of the project's no unit compiles with
#   directory      the options of DIRECTORY_OPTIONS, by add_compile_options()
#   library        the same, by a library of link_libraries()
#   library-expression  the same, the library imported and named by a generator expression
#   after          the same, to the library that has qb's options, after the module
cmake_minimum_required(VERSION 3.24)
project(qb_sanitize_refused LANGUAGES CXX)
set(QB_CXX_STANDARD 20)
if(PLANT STREQUAL "normal-result")
    set(_qb_sanitizer_unit_compiles TRUE)
elseif(PLANT STREQUAL "no-link")
    set(CMAKE_EXE_LINKER_FLAGS "--no-linker-has-this-option")
elseif(PLANT STREQUAL "no-compile")
    string(APPEND CMAKE_CXX_FLAGS " --no-compiler-has-this-option")
elseif(PLANT STREQUAL "directory")
    add_compile_options("${DIRECTORY_OPTIONS}") # one argument: a generator expression may hold a semicolon
elseif(PLANT STREQUAL "library")
    add_library(project_options INTERFACE)
    target_compile_options(project_options INTERFACE "${DIRECTORY_OPTIONS}")
    link_libraries(project_options)
elseif(PLANT STREQUAL "library-expression")
    add_library(project_options INTERFACE IMPORTED)
    target_compile_options(project_options INTERFACE "${DIRECTORY_OPTIONS}")
    link_libraries("$<1:project_options>")
endif()
function(qb_error_message)
    message(FATAL_ERROR "[qb] ${ARGN}")
endfunction()
function(qb_warning_message)
    message(WARNING "[qb] ${ARGN}")
endfunction()
function(qb_status_message)
    message(STATUS "[qb] ${ARGN}")
endfunction()
function(qb_debug_message)
endfunction()
function(qb_check_build_flag flag accepted failed) # qbConfig.cmake's asks by a program, which a tree may not link
    set(${accepted} ON PARENT_SCOPE)
endfunction()

include("${QB_CMAKE_MODULE_DIR}/qbCompiler.cmake")
if(PLANT STREQUAL "after-target")
    add_library(_qb_sanitizers_Debug INTERFACE)
elseif(PLANT MATCHES "^parent-")
    if(NOT CMAKE_TRY_COMPILE_CONFIGURATION STREQUAL "Release" OR NOT CMAKE_TRY_COMPILE_TARGET_TYPE STREQUAL "EXECUTABLE"
       OR NOT _qb_sanitizer_unit_compiles STREQUAL "TRUE" OR NOT "$CACHE{_qb_sanitizer_unit_compiles}" STREQUAL "parent")
        message(FATAL_ERROR "the parent's variables changed")
    endif()
elseif(PLANT STREQUAL "normal-result" AND NOT _qb_sanitizer_unit_compiles STREQUAL "TRUE")
    message(FATAL_ERROR "the parent's normal variable changed")
endif()
file(WRITE "${CMAKE_BINARY_DIR}/verdict.txt" "compile=${QB_SANITIZE_COMPILE_OPTS}\nlink=${QB_SANITIZE_LINK_OPTS}\n"
                                             "ipo=${CMAKE_CXX_COMPILE_OPTIONS_IPO}\n")
add_library(part STATIC part.cpp)
qb_apply_compiler_flags(part)
if(PLANT STREQUAL "after")
    target_compile_options(part PRIVATE "${DIRECTORY_OPTIONS}")
endif()
