# qb-core-test-unit-debug-macro-scope (Huly QB-1284, review A4-C MAJOR 1): the DEBUG build check reads a unit's compiler
# and its kind where the unit's language is enabled, never where the check is registered. The fixture beside this file
# enables C in a subdirectory alone, as qb configured on its own does (src/qb/ev), and is configured three times:
# - as it is: the C unit is listed with the subdirectory's C compiler and -fsyntax-only, the C++ unit with
#   -fsyntax-only, the .c given LANGUAGE CXX as a C++ unit, and the HEADER_FILE_ONLY part not at all;
# - the subdirectory's C compiler given the Microsoft kind, in its scope alone (cl's, which a GNU option would make
#   compile and link): the C unit gets -Zs, the C++ unit keeps -fsyntax-only -- read from the top-level directory, where
#   no C variable is set, it would get the GNU option;
# - the subdirectory's C compiler given no id: the configure stops, naming the unit;
# on a host whose own compilers are of the Microsoft kind (cl, clang-cl: host-kind.txt, written by the fixture's top
# level) the same with the kinds exchanged -- -Zs for both units as it is, from ONE driver, whose path tells no scope
# there, and the subdirectory's C compiler given the GNU kind: its unit gets -fsyntax-only, the C++ unit keeps -Zs;
# and the check itself (cmake -P qbAbiLayout.cmake) on the C unit with a compiler that says it ignored an option (cl's
# D9002) while it checks the unit all the same: the check fails -- the control's macro passes, but "ignored" is no
# syntax check one can trust (POSIX: the stand-in compiler is a shell script).
#
#   cmake -DQB_CMAKE_MODULE_DIR=<qb>/cmake -DWORK_DIR=<scratch> -DGENERATOR=<this build's> [-DMAKE_PROGRAM=..]
#         [-DC_COMPILER=..] [-DCXX_COMPILER=..] -P check.cmake

cmake_minimum_required(VERSION 3.24)
foreach(_required QB_CMAKE_MODULE_DIR WORK_DIR GENERATOR)
    if(NOT ${_required})
        message(FATAL_ERROR "debug-macro-scope: ${_required} is required")
    endif()
endforeach()
set(_fixture "${CMAKE_CURRENT_LIST_DIR}/fixture")
set(_failures "")

function(_configure plant out_rc out_text)
    set(_build "${WORK_DIR}/${plant}")
    set(_args -S "${_fixture}" -B "${_build}" --fresh -G "${GENERATOR}" "-DQB_CMAKE_MODULE_DIR=${QB_CMAKE_MODULE_DIR}"
              "-DPLANT=${plant}")
    if(MAKE_PROGRAM)
        list(APPEND _args "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}")
    endif()
    if(C_COMPILER)
        list(APPEND _args "-DCMAKE_C_COMPILER=${C_COMPILER}")
    endif()
    if(CXX_COMPILER)
        list(APPEND _args "-DCMAKE_CXX_COMPILER=${CXX_COMPILER}")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" ${_args} RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _out)
    set(${out_rc} "${_rc}" PARENT_SCOPE)
    set(${out_text} "${_out}" PARENT_SCOPE)
endfunction()

function(_unit plant lang out_compiler out_syntax)
    set(${out_compiler} "" PARENT_SCOPE)
    set(${out_syntax} "" PARENT_SCOPE)
    set(_units "${WORK_DIR}/${plant}/scope-test-unit-dm/units.txt")
    if(NOT EXISTS "${_units}")
        return()
    endif()
    file(STRINGS "${_units}" _lines)
    foreach(_line IN LISTS _lines)
        string(REPLACE "|" ";" _fields "${_line}")
        list(GET _fields 0 _lang)
        if(_lang STREQUAL lang)
            list(GET _fields 3 _compiler)
            list(GET _fields 4 _syntax)
            set(${out_compiler} "${_compiler}" PARENT_SCOPE)
            set(${out_syntax} "${_syntax}" PARENT_SCOPE)
        endif()
    endforeach()
endfunction()

# 1. as it is
_configure(plain _rc _text)
_unit(plain C _c_compiler _c_syntax)
_unit(plain CXX _cxx_compiler _cxx_syntax)
# The kind of the host's own compilers, and with it what a unit gets as it is, the kind to plant in the subdirectory
# -- the other one -- and whether the C unit's compiler must differ from the C++ unit's: not where one driver compiles
# both languages (cl, clang-cl).
set(_host_syntax "-fsyntax-only")
set(_plant msvc)
set(_plant_kind "the Microsoft kind")
set(_plant_syntax "-Zs")
set(_two_drivers TRUE)
if(EXISTS "${WORK_DIR}/plain/host-kind.txt")
    file(STRINGS "${WORK_DIR}/plain/host-kind.txt" _host_kind LIMIT_COUNT 1)
    if(_host_kind STREQUAL "msvc")
        set(_host_syntax "-Zs")
        set(_plant gnu)
        set(_plant_kind "the GNU kind")
        set(_plant_syntax "-fsyntax-only")
        set(_two_drivers FALSE)
    endif()
endif()
if(NOT _rc EQUAL 0 OR NOT _c_compiler OR NOT _c_syntax STREQUAL _host_syntax
   OR NOT _cxx_syntax STREQUAL _host_syntax OR (_two_drivers AND _c_compiler STREQUAL _cxx_compiler))
    list(APPEND _failures "as it is: configure exit ${_rc}, C unit '${_c_compiler}' '${_c_syntax}', C++ unit "
                          "'${_cxx_compiler}' '${_cxx_syntax}' (want the subdirectory's C compiler, ${_host_syntax} "
                          "for both)")
endif()
message("debug-macro-scope: as it is -- C unit ${_c_compiler} ${_c_syntax}, C++ unit ${_cxx_compiler} ${_cxx_syntax}")
file(STRINGS "${WORK_DIR}/plain/scope-test-unit-dm/units.txt" _plain_units)
if(NOT _plain_units MATCHES "CXX\\|scope_cxx\\|[^|;]*/lang_cxx\\.c\\|" OR _plain_units MATCHES "parts\\.cpp")
    list(APPEND _failures "as it is: the .c given LANGUAGE CXX is not a C++ unit, or the HEADER_FILE_ONLY part is a "
                          "unit: ${_plain_units}")
endif()
message("debug-macro-scope: as it is -- a .c given LANGUAGE CXX checked as C++, a HEADER_FILE_ONLY part not checked")

# 2. the subdirectory's C compiler of the kind the host's is not (the Microsoft kind, but on a host of that kind)
_configure(${_plant} _rc _text)
_unit(${_plant} C _c_compiler _c_syntax)
_unit(${_plant} CXX _cxx_compiler _cxx_syntax)
if(NOT _rc EQUAL 0 OR NOT _c_syntax STREQUAL _plant_syntax OR NOT _cxx_syntax STREQUAL _host_syntax)
    list(APPEND _failures "C of ${_plant_kind} in the subdirectory: configure exit ${_rc}, C unit "
                          "'${_c_syntax}', C++ unit '${_cxx_syntax}' (want ${_plant_syntax} and ${_host_syntax})")
endif()
message("debug-macro-scope: C of ${_plant_kind} in the subdirectory -- C unit ${_c_syntax}, "
        "C++ unit ${_cxx_syntax}")

# 3. no C compiler id where the C unit's target is defined
_configure(no-id _rc _text)
if(_rc EQUAL 0 OR NOT _text MATCHES "no C compiler id known where scope_c is defined")
    list(APPEND _failures "no C compiler id in the subdirectory: configure exit ${_rc}, and not the refusal naming the "
                          "unit")
endif()
message("debug-macro-scope: no C compiler id in the subdirectory -- configure exit ${_rc}")

# 4. a compiler that says it ignored an option, and checks the unit all the same
_unit(plain C _c_compiler _c_syntax)
if(CMAKE_HOST_WIN32)
    message("debug-macro-scope: SKIPPED the ignored-option case (cannot plant on this platform: the stand-in compiler "
            "is a shell script)")
elseif(_c_compiler)
    set(_fake "${WORK_DIR}/ignoring/cl-ignoring")
    file(WRITE "${_fake}" "#!/bin/sh\necho \"cl : Command line warning D9002 : ignoring unknown option '-fsyntax-only'\" >&2\n"
                         "exec \"${_c_compiler}\" \"$@\"\n")
    file(CHMOD "${_fake}" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
    file(WRITE "${WORK_DIR}/ignoring/scope_c/flags--C.txt" "")
    file(WRITE "${WORK_DIR}/ignoring/units.txt" "C|scope_c|${_fixture}/c/c_unit.c|${_fake}|-fsyntax-only\n")
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DQB_DEBUG_MACRO_UNITS=${WORK_DIR}/ignoring/units.txt"
                            "-DQB_DEBUG_MACRO_DIR=${WORK_DIR}/ignoring" "-DQB_DEBUG_MACRO_CONFIG="
                            -P "${QB_CMAKE_MODULE_DIR}/qbAbiLayout.cmake"
                    RESULT_VARIABLE _rc OUTPUT_VARIABLE _text ERROR_VARIABLE _text)
    if(_rc EQUAL 0 OR NOT _text MATCHES "the C control is not compiled")
        list(APPEND _failures "a compiler that says it ignored an option: the check exit ${_rc}, and not the control's "
                              "refusal")
    endif()
    message("debug-macro-scope: a compiler that says it ignored an option -- the check exit ${_rc}")
endif()

if(_failures)
    list(JOIN _failures "\n  " _failures)
    message(FATAL_ERROR "debug-macro-scope: FAIL\n  ${_failures}")
endif()
message("debug-macro-scope: OK -- the compiler and its option read where the unit's language is enabled")
