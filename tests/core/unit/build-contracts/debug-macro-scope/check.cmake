# qb-core-test-unit-debug-macro-scope (Huly QB-1284, review A4-C MAJOR 1): the DEBUG build check reads a unit's compiler
# and its kind where the unit's language is enabled, never where the check is registered. The fixture beside this file
# enables C in a subdirectory alone, as qb configured on its own does (src/qb/ev), and writes each language's compiler
# and kind as the directory that enables it has them (kind-<LANG>.txt): a unit's option follows from its kind, -Zs for
# the Microsoft kind (cl, clang-cl), -fsyntax-only otherwise -- what this test asserts is the scoping, not one
# compiler's answer (review A4-D MAJOR 1: under cl both units are cl's, -Zs). The fixture is configured three times:
# - as it is: each unit is listed with its own language's compiler and the option of its kind, the .c given LANGUAGE
#   CXX as a C++ unit, the HEADER_FILE_ONLY part not at all;
# - the subdirectory's C compiler given, in its scope alone, the OTHER kind than the C++ compiler's -- the Microsoft
#   kind under GNU compilers, the GNU kind under cl --: the C unit gets that kind's option, the C++ unit its own. Read
#   from the top-level directory, where no C variable is set, the C unit's would not follow the plant;
# - the subdirectory's C compiler given no id: the configure stops, naming the unit;
# then the check itself (cmake -P qbAbiLayout.cmake) on the C unit with a compiler that says it ignored an option (cl's
# D9002) while it checks the unit all the same: the check fails -- the control's macro passes, but "ignored" is no
# syntax check one can trust (POSIX: the stand-in compiler is a shell script); and on a C unit and an include directory
# whose paths hold characters beyond ASCII (a Windows profile, a macOS home): the check passes, its lists read whole.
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
    file(STRINGS "${_units}" _lines ENCODING UTF-8)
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

# A language's compiler as the fixture's directory that enables it has it, and the option its kind takes.
function(_kind plant lang out_compiler out_syntax)
    set(${out_compiler} "" PARENT_SCOPE)
    set(${out_syntax} "" PARENT_SCOPE)
    if(NOT EXISTS "${WORK_DIR}/${plant}/kind-${lang}.txt")
        return()
    endif()
    file(READ "${WORK_DIR}/${plant}/kind-${lang}.txt" _kind)
    if(NOT _kind MATCHES "^([^|]*)\\|([^|]*)\\|(.*)$")
        return()
    endif()
    set(${out_compiler} "${CMAKE_MATCH_1}" PARENT_SCOPE)
    if(CMAKE_MATCH_2 STREQUAL "MSVC" OR CMAKE_MATCH_3 STREQUAL "MSVC")
        set(${out_syntax} "-Zs" PARENT_SCOPE)
    else()
        set(${out_syntax} "-fsyntax-only" PARENT_SCOPE)
    endif()
endfunction()

# 1. as it is
_configure(plain _rc _text)
_unit(plain C _c_compiler _c_syntax)
_unit(plain CXX _cxx_compiler _cxx_syntax)
_kind(plain C _want_c_compiler _want_c_syntax)
_kind(plain CXX _want_cxx_compiler _want_cxx_syntax)
if(NOT _rc EQUAL 0 OR NOT _want_c_compiler OR NOT _c_compiler STREQUAL _want_c_compiler
   OR NOT _c_syntax STREQUAL _want_c_syntax OR NOT _cxx_compiler STREQUAL _want_cxx_compiler
   OR NOT _cxx_syntax STREQUAL _want_cxx_syntax)
    list(APPEND _failures "as it is: configure exit ${_rc}, C unit '${_c_compiler}' '${_c_syntax}', C++ unit "
                          "'${_cxx_compiler}' '${_cxx_syntax}' (want, as each language's directory has it: C unit "
                          "'${_want_c_compiler}' '${_want_c_syntax}', C++ unit '${_want_cxx_compiler}' "
                          "'${_want_cxx_syntax}')")
endif()
message("debug-macro-scope: as it is -- C unit ${_c_compiler} ${_c_syntax}, C++ unit ${_cxx_compiler} ${_cxx_syntax}")
file(STRINGS "${WORK_DIR}/plain/scope-test-unit-dm/units.txt" _plain_units ENCODING UTF-8)
if(NOT _plain_units MATCHES "CXX\\|scope_cxx\\|[^|;]*/lang_cxx\\.c\\|" OR _plain_units MATCHES "parts\\.cpp")
    list(APPEND _failures "as it is: the .c given LANGUAGE CXX is not a C++ unit, or the HEADER_FILE_ONLY part is a "
                          "unit: ${_plain_units}")
endif()
message("debug-macro-scope: as it is -- a .c given LANGUAGE CXX checked as C++, a HEADER_FILE_ONLY part not checked")

# 2. the subdirectory's C compiler of the other kind than the C++ compiler's
if(_want_cxx_syntax STREQUAL "-Zs")
    set(_other gnu)
    set(_other_syntax "-fsyntax-only")
else()
    set(_other msvc)
    set(_other_syntax "-Zs")
endif()
_configure(${_other} _rc _text)
_unit(${_other} C _c_compiler _c_syntax)
_unit(${_other} CXX _cxx_compiler _cxx_syntax)
if(NOT _rc EQUAL 0 OR NOT _c_syntax STREQUAL _other_syntax OR NOT _cxx_syntax STREQUAL _want_cxx_syntax)
    list(APPEND _failures "C of the ${_other} kind in the subdirectory: configure exit ${_rc}, C unit '${_c_syntax}', "
                          "C++ unit '${_cxx_syntax}' (want ${_other_syntax} and ${_want_cxx_syntax})")
endif()
message("debug-macro-scope: C of the ${_other} kind in the subdirectory -- C unit ${_c_syntax}, "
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

# 5. paths beyond ASCII: a C unit and an include directory under a directory whose name holds an e acute and a u
# umlaut (written by their UTF-8 bytes, so that this file stays ASCII)
string(ASCII 195 169 _e_acute)
string(ASCII 195 188 _u_umlaut)
set(_accent "${WORK_DIR}/accent-${_e_acute}")
if(_want_c_compiler)
    file(MAKE_DIRECTORY "${_accent}/scope_c" "${_accent}/inclus-${_u_umlaut}")
    configure_file("${_fixture}/c/c_unit.c" "${_accent}/unit${_e_acute}.c" COPYONLY)
    file(WRITE "${_accent}/scope_c/flags--C.txt" "-I${_accent}/inclus-${_u_umlaut}\n")
    file(WRITE "${_accent}/units.txt"
         "C|scope_c|${_accent}/unit${_e_acute}.c|${_want_c_compiler}|${_want_c_syntax}\n")
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DQB_DEBUG_MACRO_UNITS=${_accent}/units.txt"
                            "-DQB_DEBUG_MACRO_DIR=${_accent}" "-DQB_DEBUG_MACRO_CONFIG="
                            -P "${QB_CMAKE_MODULE_DIR}/qbAbiLayout.cmake"
                    RESULT_VARIABLE _rc OUTPUT_VARIABLE _text ERROR_VARIABLE _text)
    if(NOT _rc EQUAL 0 OR NOT _text MATCHES "OK -- 1 unit\\(s\\)")
        list(APPEND _failures "paths beyond ASCII: the check exit ${_rc}:\n${_text}")
    endif()
    message("debug-macro-scope: paths beyond ASCII -- the check exit ${_rc}")
endif()

if(_failures)
    list(JOIN _failures "\n  " _failures)
    message(FATAL_ERROR "debug-macro-scope: FAIL\n  ${_failures}")
endif()
message("debug-macro-scope: OK -- the compiler and its option read where the unit's language is enabled")
