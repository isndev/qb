# qb-core-test-unit-debug-macro-scope (Huly QB-1284): the DEBUG build check reads a unit's compiler
# and its kind where the unit's language is enabled, never where the check is registered. The fixture beside this file
# enables C in a subdirectory alone, as qb configured on its own does (src/qb/ev), and writes each language's compiler
# and kind as the directory that enables it has them (kind-<LANG>.txt): a unit's option follows from its kind, -Zs for
# the Microsoft kind (cl, clang-cl), -fsyntax-only otherwise -- what this test asserts is the scoping, not one
# compiler's answer (under cl both units are cl's, -Zs). Every configure of the fixture gets what
# this build has: each language's compiler with its argument (CMAKE_<LANG>_COMPILER_ARG1: `ccache clang++`), and when
# set its toolchain file, sysroot, generator platform and toolset; a configure that fails prints its output. The
# fixture is configured:
# - as it is: each unit is listed with its own language's compiler and the option of its kind, the .c given LANGUAGE
#   CXX as a C++ unit and the .cpp given LANGUAGE C as a C unit -- each with its language's option, as the build
#   gives it --, the HEADER_FILE_ONLY part not at all; an OBJECT library's objects named through its ALIAS are
#   that library's units, a header listed through $<BUILD_INTERFACE:..> no unit, a generated unit the one in the binary
#   directory; and the check passes on those units (all but the generated one: the fixture is not built), a SHARED
#   library's needing its export symbol, a MODULE library's too, one whose DEFINE_SYMBOL names
#   it and one whose target's name is no C identifier;
# - the subdirectory's C compiler given, in its scope alone, the OTHER kind than the C++ compiler's -- the Microsoft
#   kind under GNU compilers, the GNU kind under cl --: the C unit gets that kind's option, the C++ unit its own. Read
#   from the top-level directory, where no C variable is set, the C unit's would not follow the plant;
# - the subdirectory's C compiler given no id: the configure stops, naming the unit;
# - a library there given the objects of an IMPORTED object library: the configure stops, saying prebuilt objects
#   cannot be checked; a library under the root given the objects of an OBJECT library defined outside it: the
#   configure stops, saying its units would go unchecked;
# - qb_add_abi_layout_test() given BODY_FLOOR and no INCLUDE_ROOT, FLOORS with FLOOR, or FLOORS naming no file: the
#   configure stops, wherever the oracle would run;
# - the C++ compiler given behind a launcher, `cmake -E env <compiler>`: the check passes on its unit, the compiler's
#   arguments before its flags (not under a compiler of the Microsoft kind, which CMake reads from the driver's name);
# then the check itself (cmake -P qbAbiLayout.cmake) on the C unit with a compiler that says it ignored an option while
# it checks the unit all the same, in each of the four wordings the check reads (a localized cl's D9002, a driver's
# "ignoring unknown option", clang's "unknown argument", GCC's "unrecognized command-line option"): the check fails,
# for that reason -- the control's macro passes, but "ignored" is no syntax check one can trust; with a compiler that
# accepts every unit: the check fails, the unit planted to refuse DEBUG having compiled; on a unit of the Microsoft
# kind: no debug-information option reaches the compile, its neighbours do, two checks at once from one working
# directory with /Zi in their flags pass and leave nothing there, and a control that fails for another reason is said as
# the compiler's failure (stand-ins run by cmake -P, every host); on a C unit and an include directory
# whose paths hold characters beyond ASCII (a Windows profile, a macOS home): the check passes, its lists read whole;
# and on the C unit, its flags defining NDEBUG every way a flag can, through a compiler that refuses any definition of
# NDEBUG (a stand-in run by cmake -P, every host): the check passes -- it takes the definitions off, which no compiler
# whose -U after -D wins would show.
#
#   cmake -DQB_CMAKE_MODULE_DIR=<qb>/cmake -DWORK_DIR=<scratch> -DGENERATOR=<this build's> [-DMAKE_PROGRAM=..]
#         [-DC_COMPILER=.. [-DC_COMPILER_ARG1=..]] [-DCXX_COMPILER=.. [-DCXX_COMPILER_ARG1=..]] [-DTOOLCHAIN_FILE=..]
#         [-DSYSROOT=..] [-DPLATFORM=..] [-DTOOLSET=..] -P check.cmake

cmake_minimum_required(VERSION 3.24)
include("${CMAKE_CURRENT_LIST_DIR}/../../../../shared/bounded.cmake")
qb_bounded_contract(280)
foreach(_required QB_CMAKE_MODULE_DIR WORK_DIR GENERATOR)
    if(NOT ${_required})
        message(FATAL_ERROR "debug-macro-scope: ${_required} is required")
    endif()
endforeach()
set(_fixture "${CMAKE_CURRENT_LIST_DIR}/fixture")
set(_failures "")

# A language's compiler as this build has it, its argument split off (CMAKE_<LANG>_COMPILER_ARG1), as a list: what a
# configure takes as CMAKE_<LANG>_COMPILER.
foreach(_lang IN ITEMS C CXX)
    set(_${_lang}_command "")
    if(${_lang}_COMPILER)
        set(_${_lang}_command "${${_lang}_COMPILER}")
        if(NOT "${${_lang}_COMPILER_ARG1}" STREQUAL "")
            separate_arguments(_arg1 NATIVE_COMMAND "${${_lang}_COMPILER_ARG1}")
            list(APPEND _${_lang}_command ${_arg1})
        endif()
    endif()
endforeach()

# Configure the fixture with PLANT=<plant>, given what this build has; <cxx> replaces the C++ compiler when not empty.
# The compilers go through an initial cache: a list is one -D argument nowhere else.
function(_configure plant out_rc out_text)
    set(_build "${WORK_DIR}/${plant}")
    set(_cxx "${_CXX_command}")
    if(ARGC GREATER 3)
        set(_cxx "${ARGV3}")
    endif()
    set(_init "")
    foreach(_lang IN ITEMS C CXX)
        if(_lang STREQUAL "CXX")
            set(_command "${_cxx}")
        else()
            set(_command "${_C_command}")
        endif()
        if(_command)
            string(APPEND _init "set(CMAKE_${_lang}_COMPILER [==[${_command}]==] CACHE STRING \"\")\n")
        endif()
    endforeach()
    file(WRITE "${WORK_DIR}/${plant}-init.cmake" "${_init}")
    set(_args -S "${_fixture}" -B "${_build}" --fresh -G "${GENERATOR}" -C "${WORK_DIR}/${plant}-init.cmake"
              "-DQB_CMAKE_MODULE_DIR=${QB_CMAKE_MODULE_DIR}" "-DPLANT=${plant}")
    if(MAKE_PROGRAM)
        list(APPEND _args "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}")
    endif()
    if(TOOLCHAIN_FILE)
        list(APPEND _args "-DCMAKE_TOOLCHAIN_FILE=${TOOLCHAIN_FILE}")
    endif()
    if(SYSROOT)
        list(APPEND _args "-DCMAKE_SYSROOT=${SYSROOT}")
    endif()
    if(PLATFORM)
        list(APPEND _args -A "${PLATFORM}")
    endif()
    if(TOOLSET)
        list(APPEND _args -T "${TOOLSET}")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" ${_args} RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _out)
    set(${out_rc} "${_rc}" PARENT_SCOPE)
    set(${out_text} "${_out}" PARENT_SCOPE)
endfunction()

# The check itself (cmake -P qbAbiLayout.cmake) on the units of <units> (lines of a units.txt) with the flags of the
# configure <plant>, in its first configuration.
function(_check plant units out_rc out_text)
    file(GLOB _flags_files "${WORK_DIR}/${plant}/scope-test-unit-dm/*/flags-*.txt")
    set(_config "")
    if(_flags_files)
        list(GET _flags_files 0 _first)
        get_filename_component(_first "${_first}" NAME)
        string(REGEX REPLACE "^flags-(.*)-(C|CXX)\\.txt$" "\\1" _config "${_first}")
    endif()
    list(JOIN units "\n" _units)
    file(WRITE "${WORK_DIR}/${plant}-check/units.txt" "${_units}\n")
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DQB_DEBUG_MACRO_UNITS=${WORK_DIR}/${plant}-check/units.txt"
                            "-DQB_DEBUG_MACRO_DIR=${WORK_DIR}/${plant}/scope-test-unit-dm"
                            "-DQB_DEBUG_MACRO_CONFIG=${_config}" -P "${QB_CMAKE_MODULE_DIR}/qbAbiLayout.cmake"
                    RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _out)
    set(${out_rc} "${_rc}" PARENT_SCOPE)
    set(${out_text} "${_out}" PARENT_SCOPE)
endfunction()

# The lines of a configure's units.txt, or none.
function(_units plant out)
    set(${out} "" PARENT_SCOPE)
    if(EXISTS "${WORK_DIR}/${plant}/scope-test-unit-dm/units.txt")
        file(STRINGS "${WORK_DIR}/${plant}/scope-test-unit-dm/units.txt" _lines ENCODING UTF-8)
        set(${out} "${_lines}" PARENT_SCOPE)
    endif()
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
            break() # the first: the language's own extension
        endif()
    endforeach()
endfunction()

# A language's compiler as the fixture's directory that enables it has it, and the options its kind takes for a unit of
# the language's own extension: -Zs for the Microsoft kind, -TP after it for C++ (cl's and clang-cl's compile rule), and
# for clang-cl `--` last; -fsyntax-only otherwise.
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
        set(_syntax "-Zs")
        if(lang STREQUAL "CXX")
            string(APPEND _syntax " -TP")
        endif()
        if(NOT CMAKE_MATCH_2 STREQUAL "MSVC")
            string(APPEND _syntax " --")
        endif()
        set(${out_syntax} "${_syntax}" PARENT_SCOPE)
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
if(NOT _rc EQUAL 0)
    message("debug-macro-scope: the fixture's configure, as it is, failed (exit ${_rc}):\n${_text}")
endif()
if(NOT _rc EQUAL 0 OR NOT _want_c_compiler OR NOT _c_compiler STREQUAL _want_c_compiler
   OR NOT _c_syntax STREQUAL _want_c_syntax OR NOT _cxx_compiler STREQUAL _want_cxx_compiler
   OR NOT _cxx_syntax STREQUAL _want_cxx_syntax)
    list(APPEND _failures "as it is: configure exit ${_rc}, C unit '${_c_compiler}' '${_c_syntax}', C++ unit "
                          "'${_cxx_compiler}' '${_cxx_syntax}' (want, as each language's directory has it: C unit "
                          "'${_want_c_compiler}' '${_want_c_syntax}', C++ unit '${_want_cxx_compiler}' "
                          "'${_want_cxx_syntax}')")
endif()
message("debug-macro-scope: as it is -- C unit ${_c_compiler} ${_c_syntax}, C++ unit ${_cxx_compiler} ${_cxx_syntax}")
_units(plain _plain_units)
# A module checks its own sources and a consumer, even when its tests also define other libraries.
set(_selected_file "${WORK_DIR}/plain/scope-test-unit-selected/units.txt")
if(EXISTS "${_selected_file}")
    file(STRINGS "${_selected_file}" _selected ENCODING UTF-8)
    set(_expected "${_plain_units}")
    list(FILTER _expected INCLUDE REGEX "^[^|]+[|]scope_(objs|cxx)[|]")
    list(SORT _expected)
    list(SORT _selected)
    if(NOT _selected STREQUAL _expected OR NOT _selected MATCHES "[|]scope_objs[|]" OR NOT _selected MATCHES "[|]scope_cxx[|]")
        list(APPEND _failures "TARGETS selected '${_selected}', expected '${_expected}'")
    endif()
else()
    list(APPEND _failures "TARGETS did not record its units")
endif()
if(NOT _plain_units MATCHES "CXX\\|scope_cxx\\|[^|;]*/lang_cxx\\.c\\|" OR _plain_units MATCHES "parts\\.cpp"
   OR NOT _plain_units MATCHES "C\\|scope_c\\|[^|;]*/lang_c\\.cpp\\|")
    list(APPEND _failures "as it is: the .c given LANGUAGE CXX is not a C++ unit, the .cpp given LANGUAGE C not a C "
                          "unit, or the HEADER_FILE_ONLY part is a unit: ${_plain_units}")
endif()
message("debug-macro-scope: as it is -- a .c given LANGUAGE CXX checked as C++ and a .cpp given LANGUAGE C as C, a "
        "HEADER_FILE_ONLY part not checked")
# The derivation's shapes: the objects through an ALIAS are scope_objs' unit (scope_agg has none, its header none), the
# generated unit is the binary directory's, the SHARED library's unit is listed.
if(_plain_units MATCHES "scope_agg|agg\\.h"
   OR NOT _plain_units MATCHES "CXX\\|scope_objs\\|[^|;]*/objs_unit\\.cpp\\|"
   OR NOT _plain_units MATCHES "CXX\\|scope_gen\\|[^|;]*/plain/gen_unit\\.cpp\\|"
   OR NOT _plain_units MATCHES "CXX\\|scope_shared\\|[^|;]*/shared_unit\\.cpp\\|"
   OR NOT _plain_units MATCHES "CXX\\|scope_module\\|[^|;]*/module_unit\\.cpp\\|"
   OR NOT _plain_units MATCHES "CXX\\|scope_custom\\|[^|;]*/custom_symbol_unit\\.cpp\\|"
   OR NOT _plain_units MATCHES "CXX\\|scope-dashed\\|[^|;]*/dashed_unit\\.cpp\\|")
    list(APPEND _failures "as it is: an OBJECT library's unit named through its ALIAS, the generated unit in the "
                          "binary directory or a SHARED or MODULE library's unit not listed as such: ${_plain_units}")
endif()
set(_checked "")
foreach(_line IN LISTS _plain_units)
    if(NOT _line MATCHES "gen_unit\\.cpp")
        list(APPEND _checked "${_line}")
    endif()
endforeach()
list(LENGTH _checked _checked_count)
_check(plain "${_checked}" _rc _text)
if(NOT _rc EQUAL 0 OR NOT _text MATCHES "OK -- ${_checked_count} unit\\(s\\)")
    list(APPEND _failures "as it is: the check on the fixture's ${_checked_count} units exit ${_rc}:\n${_text}")
endif()
message("debug-macro-scope: as it is -- objects through an ALIAS, a generated unit, the export symbols of a SHARED and "
        "a MODULE library, one a target names, one of a name that is no identifier; the check on ${_checked_count} "
        "units exit ${_rc}")
# The C unit as it is, and its flags -- the compiler's argument first, when it has one --, for the cases below.
set(_plain_c "")
set(_c_flags "")
foreach(_line IN LISTS _plain_units)
    if(NOT _plain_c AND _line MATCHES "^C\\|scope_c\\|([^|]*)\\|([^|]*)\\|(.*)$")
        set(_plain_c "${_line}")
        set(_pc_source "${CMAKE_MATCH_1}")
        set(_pc_real "${CMAKE_MATCH_2}")
        set(_pc_syntax "${CMAKE_MATCH_3}")
    endif()
endforeach()
file(GLOB _c_flags_files "${WORK_DIR}/plain/scope-test-unit-dm/scope_c/flags-*-C.txt")
if(_c_flags_files)
    list(GET _c_flags_files 0 _c_flags_file)
    file(READ "${_c_flags_file}" _c_flags)
endif()

# 2. the subdirectory's C compiler of the other kind than the C++ compiler's
if(_want_cxx_syntax MATCHES "^-Zs")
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

# 2b. clang-cl's kind in the subdirectory: Clang's id, the Microsoft frontend variant -- -Zs, and `--` before the
# source (what follows it is a source, never an option): on every host
_configure(clang-cl _rc _text)
_unit(clang-cl C _cl_compiler _cl_syntax)
if(NOT _rc EQUAL 0 OR NOT _cl_syntax STREQUAL "-Zs --")
    list(APPEND _failures "C of clang-cl's kind in the subdirectory: configure exit ${_rc}, C unit '${_cl_syntax}' "
                          "(want -Zs --)")
endif()
message("debug-macro-scope: C of clang-cl's kind in the subdirectory -- C unit ${_cl_syntax}")

# 3. no C compiler id where the C unit's target is defined
_configure(no-id _rc _text)
if(_rc EQUAL 0 OR NOT _text MATCHES "no C compiler id known where scope_c is defined")
    list(APPEND _failures "no C compiler id in the subdirectory: configure exit ${_rc}, and not the refusal naming the "
                          "unit")
endif()
message("debug-macro-scope: no C compiler id in the subdirectory -- configure exit ${_rc}")

# 3b. the objects of an IMPORTED object library, made where the check is not derived
_configure(imported _rc _text)
string(REGEX REPLACE "[ \t\r\n]+" " " _flat "${_text}") # CMake wraps a message's lines
if(_rc EQUAL 0 OR NOT _flat MATCHES "IMPORTED library: prebuilt objects have no unit this check can compile")
    list(APPEND _failures "the objects of an IMPORTED library: configure exit ${_rc}, and not the refusal saying "
                          "prebuilt objects cannot be checked:\n${_text}")
endif()
message("debug-macro-scope: the objects of an IMPORTED library -- configure exit ${_rc}")

# 3c. a library under the root given the objects of an OBJECT library defined outside it
_configure(outside _rc _text)
string(REGEX REPLACE "[ \t\r\n]+" " " _flat "${_text}")
if(_rc EQUAL 0 OR NOT _flat MATCHES "takes the objects of scope_outside_objs, which is no library under .*: its units")
    list(APPEND _failures "the objects of a library outside the root: configure exit ${_rc}, and not the refusal "
                          "saying its units would go unchecked:\n${_text}")
endif()
message("debug-macro-scope: the objects of a library outside the root -- configure exit ${_rc}")

# 3d. the oracle's registration given BODY_FLOOR and no INCLUDE_ROOT: refused by the configure, before the oracle's own
# skips (another compiler than clang, no Python, tests off), where the script never runs
_configure(abi-refusal _rc _text)
string(REGEX REPLACE "[ \t\r\n]+" " " _flat "${_text}")
if(_rc EQUAL 0 OR NOT _flat MATCHES "BODY_FLOOR needs INCLUDE_ROOT")
    list(APPEND _failures "the oracle's registration with BODY_FLOOR and no INCLUDE_ROOT: configure exit ${_rc}, and "
                          "not its refusal:\n${_text}")
endif()
message("debug-macro-scope: the oracle's registration with BODY_FLOOR and no INCLUDE_ROOT -- configure exit ${_rc}")
# 3d2. its floors table with a floor beside it, and a table that is no file: refused by the configure the same way
foreach(_plant_want "abi-floors-both|FLOORS gives both floors, not with FLOOR or BODY_FLOOR"
                    "abi-floors-missing|FLOORS '[^']*no-floors.txt' does not exist"
                    "abi-require-alone|REQUIRE_FLOORS goes with FLOORS"
                    "abi-defaults-missing|DEFAULT_ARGUMENTS '[^']*no-defaults.txt' does not exist")
    string(REPLACE "|" ";" _plant_want "${_plant_want}")
    list(GET _plant_want 0 _plant)
    list(GET _plant_want 1 _want)
    _configure(${_plant} _rc _text)
    string(REGEX REPLACE "[ \t\r\n]+" " " _flat "${_text}")
    if(_rc EQUAL 0 OR NOT _flat MATCHES "${_want}")
        list(APPEND _failures "the oracle's registration, ${_plant}: configure exit ${_rc}, and not its refusal:\n"
                              "${_text}")
    endif()
    message("debug-macro-scope: the oracle's registration, ${_plant} -- configure exit ${_rc}")
endforeach()

# 3e. the C++ compiler behind a launcher, cmake -E env (on every host): the compiler's arguments before the unit's flags
if(NOT _CXX_command OR _want_cxx_syntax MATCHES "^-Zs")
    # (CMake reads a compiler's kind from its name: behind a launcher, clang-cl is taken for a GNU driver.)
    message("debug-macro-scope: SKIPPED the launcher case (no C++ compiler given, or one of the Microsoft kind, which "
            "CMake reads from the driver's name)")
else()
    _configure(launcher _rc _text "${CMAKE_COMMAND};-E;env;${_CXX_command}")
    _units(launcher _launcher_units)
    set(_launcher_cxx "")
    foreach(_line IN LISTS _launcher_units)
        if(_line MATCHES "^CXX\\|scope_cxx\\|")
            list(APPEND _launcher_cxx "${_line}")
        endif()
    endforeach()
    # The unit's compiler field is the launcher, CMAKE_COMMAND -- compared as a string, never put in an expression: a
    # path may hold `(x86)` or `c++`.
    set(_launcher_compiler "")
    if(_launcher_cxx)
        list(GET _launcher_cxx 0 _launcher_first)
        string(REPLACE "|" ";" _launcher_fields "${_launcher_first}")
        list(GET _launcher_fields 3 _launcher_compiler)
    endif()
    if(NOT _rc EQUAL 0 OR NOT _launcher_compiler STREQUAL CMAKE_COMMAND)
        list(APPEND _failures "the C++ compiler behind a launcher: configure exit ${_rc}, units ${_launcher_cxx}:\n"
                              "${_text}")
    else()
        list(LENGTH _launcher_cxx _launcher_count)
        _check(launcher "${_launcher_cxx}" _rc _text)
        if(NOT _rc EQUAL 0 OR NOT _text MATCHES "OK -- ${_launcher_count} unit\\(s\\)")
            list(APPEND _failures "the C++ compiler behind a launcher: the check exit ${_rc}:\n${_text}")
        endif()
    endif()
    message("debug-macro-scope: the C++ compiler behind a launcher -- the check exit ${_rc}")
endif()

# 4. a compiler that says it ignored an option, and checks the unit all the same: stand-ins run by cmake -P, on every
# host, each saying it in one of the four wordings the check reads and running the real compiler (the first argument
# after --); the check must fail, and for that reason. Then one that accepts every unit: the check must fail, the unit
# planted to refuse DEBUG having compiled.
if(NOT _plain_c OR NOT _c_flags_files)
    list(APPEND _failures "a compiler that says it ignored an option: no C unit or flags file in the fixture as it is")
else()
    set(_wordings
        "cl : avertissement de ligne de commande D9002 : option inconnue '-fsyntax-only' ignoree" # a localized cl
        "icc: command line warning #10006: ignoring unknown option '-fsyntax-only'"
        "clang: warning: unknown argument ignored in clang-cl: '-fsyntax-only'"
        "gcc: warning: unrecognized command-line option '-fsyntax-only'")
    set(_wording_index 0)
    foreach(_wording IN LISTS _wordings)
        math(EXPR _wording_index "${_wording_index} + 1")
        set(_case "${WORK_DIR}/ignoring-${_wording_index}")
        file(WRITE "${_case}/says-ignored.cmake" [==[
# A compiler that says it ignored an option, and runs the real one (the first argument after --). `cmake -P` sets no
# policy, and under CMake 3.x a script without its own floor takes each one's OLD behaviour: the project's, first.
cmake_minimum_required(VERSION 3.24)
math(EXPR _last "${CMAKE_ARGC} - 1")
set(_command "")
set(_after FALSE)
foreach(_i RANGE 0 ${_last})
    set(_arg "${CMAKE_ARGV${_i}}")
    if(_after)
        list(APPEND _command "${_arg}")
    elseif(_arg STREQUAL "--")
        set(_after TRUE)
    endif()
endforeach()
]==] "message(NOTICE [==[${_wording}]==])\n" [==[
execute_process(COMMAND ${_command} RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _out)
message(NOTICE "${_out}")
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "says-ignored: the compiler exit ${_rc}")
endif()
]==])
        file(WRITE "${_case}/scope_c/flags--C.txt" "-P\n${_case}/says-ignored.cmake\n--\n${_pc_real}\n${_c_flags}")
        file(WRITE "${_case}/units.txt" "C|scope_c|${_pc_source}|${CMAKE_COMMAND}|${_pc_syntax}\n")
        execute_process(COMMAND "${CMAKE_COMMAND}" "-DQB_DEBUG_MACRO_UNITS=${_case}/units.txt"
                                "-DQB_DEBUG_MACRO_DIR=${_case}" "-DQB_DEBUG_MACRO_CONFIG="
                                -P "${QB_CMAKE_MODULE_DIR}/qbAbiLayout.cmake"
                        RESULT_VARIABLE _rc OUTPUT_VARIABLE _text ERROR_VARIABLE _text)
        string(REGEX REPLACE "[ \t\r\n]+" " " _flat "${_text}")
        string(CONCAT _why "the C control's compile says it ignored an option: its syntax check cannot be trusted "
                           "\\(exit an option ignored\\)")
        if(_rc EQUAL 0 OR NOT _flat MATCHES "${_why}")
            list(APPEND _failures "a compiler that says \"${_wording}\": the check exit ${_rc}, and not the control's "
                                  "refusal for an option ignored:\n${_text}")
        endif()
        message("debug-macro-scope: a compiler that says it ignored an option (${_wording}) -- the check exit ${_rc}")
    endforeach()
    set(_case "${WORK_DIR}/accepting")
    file(WRITE "${_case}/accepts-all.cmake" "# A compiler that accepts every unit: it compiles nothing.\n")
    file(WRITE "${_case}/scope_c/flags--C.txt" "-P\n${_case}/accepts-all.cmake\n--\n${_c_flags}")
    file(WRITE "${_case}/units.txt" "C|scope_c|${_pc_source}|${CMAKE_COMMAND}|${_pc_syntax}\n")
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DQB_DEBUG_MACRO_UNITS=${_case}/units.txt"
                            "-DQB_DEBUG_MACRO_DIR=${_case}" "-DQB_DEBUG_MACRO_CONFIG="
                            -P "${QB_CMAKE_MODULE_DIR}/qbAbiLayout.cmake"
                    RESULT_VARIABLE _rc OUTPUT_VARIABLE _text ERROR_VARIABLE _text)
    string(REGEX REPLACE "[ \t\r\n]+" " " _flat "${_text}")
    if(_rc EQUAL 0 OR NOT _flat MATCHES "the C unit planted to refuse DEBUG compiled: the check cannot be trusted")
        list(APPEND _failures "a compiler that accepts every unit: the check exit ${_rc}, and not the control's "
                              "refusal of a unit planted to refuse DEBUG:\n${_text}")
    endif()
    message("debug-macro-scope: a compiler that accepts every unit -- the check exit ${_rc}")
endif()

# 4b. a compiler of the Microsoft kind (the Windows gate's Debug presets, C1041): a stand-in run by cmake -P, on every
# host, given a unit of the Microsoft kind (`-Zs`) whose flags carry every debug-information option -- /Zi, /ZI, /Z7,
# /FS, /Fd<..>, each in both spellings -- beside the options whose names begin alike, which the check keeps (/Zc:..,
# /Zp<n>, /Zl, /Zo, /Fo, /FI, /FA). (a) None of the first reaches the compile and every one of the second does. (b) Two
# checks at once, from one working directory, their flags carrying /Zi: the stand-in opens vc140.pdb there as cl does
# (C1041 when another holds it) and writes a listing beside it; both checks pass and nothing is left in that directory.
# (c) A control that fails for another reason than its #error, and (d) a unit planted to refuse DEBUG that does: each
# said as the compiler's failure, never as the macros' verdict.
if(NOT _plain_c)
    list(APPEND _failures "the Microsoft kind's command: no C unit in the fixture as it is")
else()
    set(_banned /Zi -Zi /ZI -ZI /Z7 -Z7 /FS -FS /Fdcheck.pdb -Fdother.pdb)
    set(_kept /Zc:wchar_t -Zc:__cplusplus /Zp8 -Zp4 /Zl -Zl /Zo -Zo /Fofoo.obj -Fobar.obj /FIforced.h -FIother.h
              /FAs -FA -imsvc /Fdata/sdk/include /I /Fdir/include)
    function(_msvc_case name mode flags)
        set(_case "${WORK_DIR}/msvc-${name}")
        file(MAKE_DIRECTORY "${_case}/scope_c")
        list(JOIN _banned ";" _b)
        list(JOIN _kept ";" _k)
        file(WRITE "${_case}/stand-in.cmake" "set(_mode ${mode})\nset(_banned \"${_b}\")\nset(_kept \"${_k}\")\n" [==[
# A compiler of the Microsoft kind, as the check runs it (its arguments after --), on every host. `cmake -P` sets no
# policy: under CMake 3.x IN_LIST would be no operator (CMP0057) without the project's floor.
cmake_minimum_required(VERSION 3.24)
math(EXPR _last "${CMAKE_ARGC} - 1")
set(_args "")
set(_after FALSE)
foreach(_i RANGE 0 ${_last})
    if(_after)
        list(APPEND _args "${CMAKE_ARGV${_i}}")
    elseif("${CMAKE_ARGV${_i}}" STREQUAL "--")
        set(_after TRUE)
    endif()
endforeach()
list(GET _args -1 _source)
if(_mode STREQUAL "argv")
    foreach(_one IN LISTS _banned)
        if(_one IN_LIST _args)
            message(FATAL_ERROR "msvc stand-in: a debug-information option reached the compile: ${_one}")
        endif()
    endforeach()
    foreach(_one IN LISTS _kept)
        if(NOT _one IN_LIST _args)
            message(FATAL_ERROR "msvc stand-in: an option the check must keep was dropped: ${_one}")
        endif()
    endforeach()
elseif(_mode STREQUAL "lock")
    # cl writes beside its working directory: a listing; and with /Zi and no /Fd, it opens vc140.pdb there
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/listing.asm" "")
    foreach(_one IN ITEMS /Zi -Zi /ZI -ZI /Z7 -Z7)
        if(_one IN_LIST _args)
            file(LOCK "${CMAKE_CURRENT_BINARY_DIR}/vc140.pdb" GUARD PROCESS TIMEOUT 0 RESULT_VARIABLE _locked)
            if(NOT _locked EQUAL 0)
                message(FATAL_ERROR "${_source}: fatal error C1041: cannot open program database "
                                    "'${CMAKE_CURRENT_BINARY_DIR}/vc140.pdb'; if multiple CL.EXE write to the same "
                                    ".PDB file, please use /FS")
            endif()
            execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 2)
            break()
        endif()
    endforeach()
elseif(_mode STREQUAL "start")
    # a compile while the start lock is held (before `release`): the check did not wait for it
    get_filename_component(_dir "${CMAKE_CURRENT_BINARY_DIR}" DIRECTORY)
    if(NOT EXISTS "${_dir}/release")
        file(WRITE "${_dir}/early" "")
    endif()
elseif(_mode STREQUAL "fail-defines" AND _source MATCHES "defines\\.(c|cpp)$")
    message(FATAL_ERROR "${_source}: fatal error C1041: cannot open program database 'vc140.pdb'")
elseif(_mode STREQUAL "fail-refuses" AND _source MATCHES "refuses\\.(c|cpp)$")
    message(FATAL_ERROR "${_source}: fatal error C1083: cannot open include file: 'missing.h'")
endif()
if(_source MATCHES "refuses\\.(c|cpp)$")
    message(FATAL_ERROR "${_source}(2): fatal error C1189: #error:  planted: a unit that refuses DEBUG")
elseif(NOT "-DDEBUG=1" IN_LIST _args OR "-DNDEBUG" IN_LIST _args)
    message(FATAL_ERROR "${_source}(2): fatal error C1189: #error:  the unit is not compiled with DEBUG=1")
endif()
]==])
        list(JOIN flags "\n" _lines)
        file(WRITE "${_case}/scope_c/flags--C.txt" "-P\n${_case}/stand-in.cmake\n--\n${_lines}\n")
        file(WRITE "${_case}/units.txt" "C|scope_c|${_pc_source}|${CMAKE_COMMAND}|-Zs\n")
    endfunction()
    set(_check_args -P "${QB_CMAKE_MODULE_DIR}/qbAbiLayout.cmake")
    # (a)
    _msvc_case(argv argv "${_banned};${_kept}")
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DQB_DEBUG_MACRO_UNITS=${WORK_DIR}/msvc-argv/units.txt"
                            "-DQB_DEBUG_MACRO_DIR=${WORK_DIR}/msvc-argv" "-DQB_DEBUG_MACRO_CONFIG=" ${_check_args}
                    RESULT_VARIABLE _rc OUTPUT_VARIABLE _text ERROR_VARIABLE _text)
    if(NOT _rc EQUAL 0 OR NOT _text MATCHES "OK -- 1 unit\\(s\\)")
        list(APPEND _failures "the Microsoft kind's command: the check exit ${_rc}:\n${_text}")
    endif()
    message("debug-macro-scope: the Microsoft kind's command, no debug-information option, the neighbours kept -- the "
            "check exit ${_rc}")
    # (b)
    _msvc_case(first lock "/Zi;/Zc:wchar_t")
    _msvc_case(second lock "/Zi;/Zc:wchar_t")
    set(_shared "${WORK_DIR}/msvc-shared")
    file(REMOVE_RECURSE "${_shared}")
    file(MAKE_DIRECTORY "${_shared}")
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DQB_DEBUG_MACRO_UNITS=${WORK_DIR}/msvc-first/units.txt"
                            "-DQB_DEBUG_MACRO_DIR=${WORK_DIR}/msvc-first" "-DQB_DEBUG_MACRO_CONFIG=" ${_check_args}
                    COMMAND "${CMAKE_COMMAND}" "-DQB_DEBUG_MACRO_UNITS=${WORK_DIR}/msvc-second/units.txt"
                            "-DQB_DEBUG_MACRO_DIR=${WORK_DIR}/msvc-second" "-DQB_DEBUG_MACRO_CONFIG=" ${_check_args}
                    WORKING_DIRECTORY "${_shared}" RESULTS_VARIABLE _results OUTPUT_VARIABLE _text ERROR_VARIABLE _text)
    file(GLOB _left "${_shared}/*")
    if(NOT _results STREQUAL "0;0" OR _left)
        list(APPEND _failures "two checks at once from one working directory, /Zi in their flags: exit ${_results}, "
                              "left in that directory: ${_left}\n${_text}")
    endif()
    message("debug-macro-scope: two checks at once from one working directory, /Zi in their flags -- exit ${_results}")
    # (c), (d)
    foreach(_mode IN ITEMS fail-defines fail-refuses)
        _msvc_case(${_mode} ${_mode} "/Zc:wchar_t")
        execute_process(COMMAND "${CMAKE_COMMAND}" "-DQB_DEBUG_MACRO_UNITS=${WORK_DIR}/msvc-${_mode}/units.txt"
                                "-DQB_DEBUG_MACRO_DIR=${WORK_DIR}/msvc-${_mode}" "-DQB_DEBUG_MACRO_CONFIG="
                                ${_check_args}
                        RESULT_VARIABLE _rc OUTPUT_VARIABLE _text ERROR_VARIABLE _text)
        string(REGEX REPLACE "[ \t\r\n]+" " " _flat "${_text}")
        if(_mode STREQUAL "fail-defines")
            set(_why "the compiler could not compile the C control \\(exit 1\\), for another reason than the macros")
        else()
            set(_why "the C unit planted to refuse DEBUG failed for another reason than its #error")
        endif()
        if(_rc EQUAL 0 OR NOT _flat MATCHES "${_why}" OR _flat MATCHES "is not compiled with DEBUG=1 and NDEBUG")
            list(APPEND _failures "a control that fails for another reason (${_mode}): the check exit ${_rc}, and not "
                                  "the compiler's failure:\n${_text}")
        endif()
        message("debug-macro-scope: a control that fails for another reason (${_mode}) -- the check exit ${_rc}")
    endforeach()
endif()

# 4c. the check's working directories: what a killed check left (a cwd-* and a lock no process holds) is swept by the
# next check under the same directory, and what a live check holds is not -- a holder run by cmake -P locks its
# cwd-*.lock and makes the directory, as a check does, says so (held), and keeps them until the check has ended
# (release): the check runs while the holder holds, by construction, never by a sleep's luck; it must pass, sweep the
# stale one and leave the holder's (the holder fails if its directory goes). Under a directory whose path holds `[` and
# `]`, glob characters. Then the start lock: a check that finds it held waits for it, and passes.
if(NOT _plain_c)
    list(APPEND _failures "the sweep of the working directories: no C unit in the fixture as it is")
else()
    _msvc_case(sweep lock "/Zc:wchar_t")
    # the case's directory moved under a path that holds glob characters: build[x64]/msvc-sweep
    set(_swd "${WORK_DIR}/build[x64]/msvc-sweep")
    file(REMOVE_RECURSE "${WORK_DIR}/build[x64]")
    file(MAKE_DIRECTORY "${WORK_DIR}/build[x64]")
    file(RENAME "${WORK_DIR}/msvc-sweep" "${_swd}")
    file(READ "${_swd}/units.txt" _sweep_units)
    string(REPLACE "${WORK_DIR}/msvc-sweep" "${_swd}" _sweep_units "${_sweep_units}")
    file(WRITE "${_swd}/units.txt" "${_sweep_units}")
    file(READ "${_swd}/scope_c/flags--C.txt" _sweep_flags)
    string(REPLACE "${WORK_DIR}/msvc-sweep" "${_swd}" _sweep_flags "${_sweep_flags}")
    file(WRITE "${_swd}/scope_c/flags--C.txt" "${_sweep_flags}")
    file(MAKE_DIRECTORY "${_swd}/cwd-stale0000000")
    file(WRITE "${_swd}/cwd-stale0000000/left-by-a-killed-check.txt" "")
    file(WRITE "${_swd}/cwd-stale0000000.lock" "")
    file(WRITE "${_swd}/holder.cmake" [==[
cmake_minimum_required(VERSION 3.24)
file(LOCK "${DIR}/cwd-live00000000.lock" GUARD PROCESS TIMEOUT 0 RESULT_VARIABLE _r)
if(NOT _r EQUAL 0)
    message(FATAL_ERROR "holder: cannot lock: ${_r}")
endif()
file(MAKE_DIRECTORY "${DIR}/cwd-live00000000")
file(WRITE "${DIR}/held" "")
foreach(_i RANGE 1200) # until the check has ended (release), ten minutes at most
    if(EXISTS "${DIR}/release")
        break()
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 0.5)
endforeach()
if(NOT EXISTS "${DIR}/release")
    message(FATAL_ERROR "holder: the check never ended")
endif()
if(NOT IS_DIRECTORY "${DIR}/cwd-live00000000")
    message(FATAL_ERROR "holder: the directory a live check holds was removed under it")
endif()
file(REMOVE_RECURSE "${DIR}/cwd-live00000000")
file(LOCK "${DIR}/cwd-live00000000.lock" RELEASE)
file(REMOVE "${DIR}/cwd-live00000000.lock")
]==])
    file(WRITE "${_swd}/late-check.cmake" [==[
cmake_minimum_required(VERSION 3.24)
foreach(_i RANGE 1200) # until the holder holds
    if(EXISTS "${DIR}/held")
        break()
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 0.5)
endforeach()
if(NOT EXISTS "${DIR}/held")
    file(WRITE "${DIR}/release" "")
    message(FATAL_ERROR "late check: the holder never held")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" "-DQB_DEBUG_MACRO_UNITS=${DIR}/units.txt" "-DQB_DEBUG_MACRO_DIR=${DIR}"
                        "-DQB_DEBUG_MACRO_CONFIG=" -P "${MODULE}" RESULT_VARIABLE _rc)
if(NOT IS_DIRECTORY "${DIR}/cwd-live00000000" OR EXISTS "${DIR}/cwd-stale0000000")
    set(_rc "${_rc}, the live directory there: ${DIR}/cwd-live00000000, the stale one gone: no")
endif()
file(WRITE "${DIR}/release" "")
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "late check: exit ${_rc}")
endif()
]==])
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DDIR=${_swd}" -P "${_swd}/holder.cmake"
                    COMMAND "${CMAKE_COMMAND}" "-DDIR=${_swd}" "-DMODULE=${QB_CMAKE_MODULE_DIR}/qbAbiLayout.cmake"
                            -P "${_swd}/late-check.cmake"
                    RESULTS_VARIABLE _results OUTPUT_VARIABLE _text ERROR_VARIABLE _text)
    file(GLOB _left LIST_DIRECTORIES true "${WORK_DIR}/build[[]x64]/msvc-sweep/cwd-*")
    if(NOT _results STREQUAL "0;0" OR _left)
        list(APPEND _failures "the sweep of the working directories: exit ${_results} (the holder's, the check's), "
                              "left: ${_left}\n${_text}")
    endif()
    message("debug-macro-scope: a killed check's directory swept, a live check's kept, under build[x64] -- exit "
            "${_results}")
    # the start lock held by another process: the check waits for it -- the starter holds it until the check is
    # launched and five seconds more at most, while a compile of the check's (the stand-in's mode `start`) would
    # leave `early`; then it says `release`, lets go, and finds no `early`. A check that does not wait compiles at
    # once; the check then runs and passes
    _msvc_case(start start "/Zc:wchar_t")
    set(_std "${WORK_DIR}/msvc-start")
    file(WRITE "${_std}/starter.cmake" [==[
cmake_minimum_required(VERSION 3.24)
file(LOCK "${DIR}/start.lock" GUARD PROCESS TIMEOUT 0 RESULT_VARIABLE _r)
if(NOT _r EQUAL 0)
    message(FATAL_ERROR "starter: cannot take the start lock: ${_r}")
endif()
file(WRITE "${DIR}/held" "")
foreach(_i RANGE 1200) # until the check is launched
    if(EXISTS "${DIR}/launched")
        break()
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 0.5)
endforeach()
foreach(_i RANGE 10) # five seconds at most: a check that does not wait compiles within them
    if(EXISTS "${DIR}/early")
        break()
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 0.5)
endforeach()
file(WRITE "${DIR}/release" "")
file(LOCK "${DIR}/start.lock" RELEASE)
if(NOT EXISTS "${DIR}/launched" OR EXISTS "${DIR}/early")
    message(FATAL_ERROR "starter: the check compiled while the start lock was held: it did not wait for it")
endif()
]==])
    file(WRITE "${_std}/waiting-check.cmake" [==[
cmake_minimum_required(VERSION 3.24)
foreach(_i RANGE 1200)
    if(EXISTS "${DIR}/held")
        break()
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 0.5)
endforeach()
file(WRITE "${DIR}/launched" "")
execute_process(COMMAND "${CMAKE_COMMAND}" "-DQB_DEBUG_MACRO_UNITS=${DIR}/units.txt" "-DQB_DEBUG_MACRO_DIR=${DIR}"
                        "-DQB_DEBUG_MACRO_CONFIG=" -P "${MODULE}" RESULT_VARIABLE _rc)
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "waiting check: exit ${_rc}")
endif()
]==])
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DDIR=${_std}" -P "${_std}/starter.cmake"
                    COMMAND "${CMAKE_COMMAND}" "-DDIR=${_std}" "-DMODULE=${QB_CMAKE_MODULE_DIR}/qbAbiLayout.cmake"
                            -P "${_std}/waiting-check.cmake"
                    RESULTS_VARIABLE _results OUTPUT_VARIABLE _text ERROR_VARIABLE _text)
    if(NOT _results STREQUAL "0;0")
        list(APPEND _failures "the start lock held by another process: exit ${_results} (the starter's, the "
                              "check's)\n${_text}")
    endif()
    message("debug-macro-scope: the start lock held, the check waits for it -- exit ${_results}")
endif()

# 4d. the locks refused: under a directory a check cannot write in, its start lock is refused;
# with a start lock that is there, its working directory's lock is -- the check FAILS, naming the lock: by the check's
# own words where file(LOCK) answers (a lock held past its timeout), by CMake's error on the lock's path where the
# file cannot be made (measured: CMake fails the script before RESULT_VARIABLE is set). Not where the directory's
# write bit refuses nothing (Windows; root): said so.
if(NOT _plain_c)
    list(APPEND _failures "the locks refused: no C unit in the fixture as it is")
else()
    foreach(_lk IN ITEMS start cwd)
        _msvc_case(lock-${_lk} lock "/Zc:wchar_t")
        set(_lkd "${WORK_DIR}/msvc-lock-${_lk}")
        if(_lk STREQUAL "cwd")
            file(WRITE "${_lkd}/start.lock" "")
        endif()
        file(CHMOD "${_lkd}" PERMISSIONS OWNER_READ OWNER_EXECUTE)
        execute_process(COMMAND "${CMAKE_COMMAND}" -E touch "${_lkd}/writable" RESULT_VARIABLE _writable
                        OUTPUT_QUIET ERROR_QUIET)
        if(_writable EQUAL 0)
            file(CHMOD "${_lkd}" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
            message("debug-macro-scope: the ${_lk} lock refused -- not testable here: a directory without its write "
                    "bit is written all the same")
            continue()
        endif()
        execute_process(COMMAND "${CMAKE_COMMAND}" "-DQB_DEBUG_MACRO_UNITS=${_lkd}/units.txt"
                                "-DQB_DEBUG_MACRO_DIR=${_lkd}" "-DQB_DEBUG_MACRO_CONFIG=" ${_check_args}
                        RESULT_VARIABLE _rc OUTPUT_VARIABLE _text ERROR_VARIABLE _text)
        file(CHMOD "${_lkd}" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
        if(_lk STREQUAL "start")
            set(_why "the check cannot take its start lock|start\\.lock")
        else()
            set(_why "the check cannot lock its working directory|cwd-[A-Za-z0-9]+\\.lock")
        endif()
        string(REGEX REPLACE "[ \t\r\n]+" " " _flat "${_text}")
        if(_rc EQUAL 0 OR NOT _flat MATCHES "${_why}")
            list(APPEND _failures "the ${_lk} lock refused: the check exit ${_rc}, naming no lock:\n${_text}")
        endif()
        message("debug-macro-scope: the ${_lk} lock refused -- the check exit ${_rc}")
    endforeach()
endif()

# 5. paths beyond ASCII: a C unit and an include directory under a directory whose name holds an e acute and a u
# umlaut (written by their UTF-8 bytes, so that this file stays ASCII)
string(ASCII 195 169 _e_acute)
string(ASCII 195 188 _u_umlaut)
set(_accent "${WORK_DIR}/accent-${_e_acute}")
if(_want_c_compiler)
    file(MAKE_DIRECTORY "${_accent}/scope_c" "${_accent}/inclus-${_u_umlaut}")
    configure_file("${_fixture}/c/c_unit.c" "${_accent}/unit${_e_acute}.c" COPYONLY)
    file(WRITE "${_accent}/scope_c/flags--C.txt" "${_c_flags}-I${_accent}/inclus-${_u_umlaut}\n")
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

# 6. a compiler that refuses any definition of NDEBUG: the C unit's flags, NDEBUG defined every way a flag can after
# them, through a stand-in run by cmake -P that refuses such a flag and runs the real compiler otherwise
if(NOT _plain_c OR NOT _c_flags_files)
    list(APPEND _failures "a compiler that refuses NDEBUG: no C unit or flags file in the fixture as it is")
else()
    set(_standin "${WORK_DIR}/ndebug/refuses-ndebug.cmake")
    file(WRITE "${_standin}" [==[
# A compiler that refuses any definition of NDEBUG, and runs the real one (the first argument after --) otherwise.
math(EXPR _last "${CMAKE_ARGC} - 1")
set(_command "")
set(_after FALSE)
set(_held "")
foreach(_i RANGE 0 ${_last})
    set(_arg "${CMAKE_ARGV${_i}}")
    if(_after)
        if(_arg MATCHES "^[-/]DNDEBUG(=.*)?$" OR (_held MATCHES "^[-/]D$" AND _arg MATCHES "^NDEBUG(=.*)?$"))
            message(FATAL_ERROR "refuses-ndebug: NDEBUG defined: ${_held} ${_arg}")
        endif()
        set(_held "${_arg}")
        list(APPEND _command "${_arg}")
    elseif(_arg STREQUAL "--")
        set(_after TRUE)
    endif()
endforeach()
execute_process(COMMAND ${_command} RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _out)
message("${_out}")
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "refuses-ndebug: the compiler exit ${_rc}")
endif()
]==])
    file(WRITE "${WORK_DIR}/ndebug/scope_c/flags--C.txt" "-P\n${_standin}\n--\n${_pc_real}\n${_c_flags}"
                                                         "-DNDEBUG\n-DNDEBUG=1\n-D\nNDEBUG\n/DNDEBUG\n")
    file(WRITE "${WORK_DIR}/ndebug/units.txt" "C|scope_c|${_pc_source}|${CMAKE_COMMAND}|${_pc_syntax}\n")
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DQB_DEBUG_MACRO_UNITS=${WORK_DIR}/ndebug/units.txt"
                            "-DQB_DEBUG_MACRO_DIR=${WORK_DIR}/ndebug" "-DQB_DEBUG_MACRO_CONFIG="
                            -P "${QB_CMAKE_MODULE_DIR}/qbAbiLayout.cmake"
                    RESULT_VARIABLE _rc OUTPUT_VARIABLE _text ERROR_VARIABLE _text)
    if(NOT _rc EQUAL 0 OR NOT _text MATCHES "OK -- 1 unit\\(s\\)")
        list(APPEND _failures "a compiler that refuses NDEBUG: the check exit ${_rc}:\n${_text}")
    endif()
    message("debug-macro-scope: a compiler that refuses any definition of NDEBUG -- the check exit ${_rc}")
endif()

# After every case, the failing ones too: no working directory of a check is left anywhere under the cases.
file(GLOB_RECURSE _left LIST_DIRECTORIES true "${WORK_DIR}/*")
list(FILTER _left INCLUDE REGEX "/cwd-[^/]*$")
if(_left)
    list(APPEND _failures "working directories of the check left after its runs, failing ones included: ${_left}")
endif()
list(LENGTH _left _left_count)
message("debug-macro-scope: after every case, the failing ones too, ${_left_count} working directory(ies) of a check "
        "left")

if(_failures)
    list(JOIN _failures "\n  " _failures)
    message(FATAL_ERROR "debug-macro-scope: FAIL\n  ${_failures}")
endif()
message("debug-macro-scope: OK -- the compiler and its option read where the unit's language is enabled")
