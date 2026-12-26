# qb-core-test-unit-sanitize-refused (Huly QB-1284): what qb does with a QB_SANITIZE the compiler refuses
# (cmake/qbSanitizerCheck.cmake). The configure never stops for it: it warns, once, with the value and the compiler's own
# words, gives qb's targets the value as it is written, and the build judges -- with the compiler's words again where it
# refuses, and without a word where the project gave, by a way the configure does not read, the option the value wanted.
# Each answer names its scope. A failure to ask is reported separately from a compiler refusal. The fixture beside
# this file holds qb's compiler module alone.
#
# Every row is a configure and a build of one library with qb's options, and is held to what this build's compiler
# answers by hand to the same options (_by_hand): which sanitizers there are is the compiler's to say, for its target, and
# no list here restates it. The rows:
# - a dozen values alone: a sanitizer, a list, a name that is none, two that exclude each other, a space, a quote or a
#   semicolon in the list;
# - a value taken only beside another option -- g++ and clang `pointer-compare` beside -fsanitize=address, clang `cfi`
#   beside -flto, `shadow-call-stack` beside -ffixed-x18, `memtag-stack` beside -march=..+memtag on arm64 --, that option
#   given by the directory, by QB_ENABLE_LTO, by CMAKE_CXX_FLAGS_RELEASE, by CMake's interprocedural optimization and
#   visibility preset: a successful compile; by a generator expression, by a library of link_libraries(), named or behind an
#   expression, to the target after qb's module: a warning, and the build passes; by a configuration the tree is not
#   built in, or one a tree with no build type has not: a warning, and the build fails. What was not read is named, in
#   the warning or, where the compiler takes the value without it, in a line of its own;
# - a value taken alone and not beside an option of the tree -- `address` beside -fsanitize=thread of the directory or of
#   the configuration, clang's `vptr` beside -fno-rtti --: a warning, and the build fails;
# - options whose words CMake quotes: SHELL:, a space, a quote;
# - one tree, the compiler changed under the same path and changed back: each configure answers for the compiler it has;
# - what is no refusal: a tree that links no program, a flag of the project's the compiler warns about, a toolchain file
#   and another target, a compiler launcher, several configurations of which one takes the value; and a flag of the
#   project's no unit compiles with, which the words name.
# A row whose value this compiler has not, or takes otherwise, is counted apart ("no case"): how many there are is the
# last line's.
#
# All runs, the builds too, end within LIMIT seconds or the contract stops at the one that does not, "DID NOT END", its
# children with it -- between two runs only, under a CMake whose timeout would not end what a run started
# (cmake/qbChildTimeout.cmake): CTest ends one that hangs. The trees stand in a directory whose name has a space and an
# apostrophe.
#
#   cmake -DQB_CMAKE_MODULE_DIR=<qb>/cmake -DWORK_DIR=<scratch> -DGENERATOR=<this build's> -DCXX_COMPILER=..
#         [-DCXX_COMPILER_ARG1=..] [-DMAKE_PROGRAM=..] [-DLIMIT=880] -P check.cmake

cmake_minimum_required(VERSION 3.24)
foreach(_required QB_CMAKE_MODULE_DIR WORK_DIR GENERATOR CXX_COMPILER)
    if(NOT ${_required})
        message(FATAL_ERROR "sanitize-refused: ${_required} is required")
    endif()
endforeach()
include("${QB_CMAKE_MODULE_DIR}/qbChildTimeout.cmake")
if(NOT LIMIT)
    set(LIMIT 880)
endif()
string(TIMESTAMP _started "%s")
set(ENV{LC_ALL} C) # the compiler's words are compared
unset(ENV{CXXFLAGS})
file(REMOVE_RECURSE "${WORK_DIR}")
set(_work "${WORK_DIR}/a user's tree")
file(MAKE_DIRECTORY "${_work}/by-hand") # empty: a word taken for a file's name finds none
set(_failures "")
set(_rows 0)
set(_no_case 0)
set(_log "${_work}/commands.txt")
set(_compiler "${_work}/compiler")
set(_launcher "${_work}/launcher")

# Runs ARGN in <directory> within what is left of LIMIT: _rc, and its output in _text.
function(_run directory)
    string(TIMESTAMP _now "%s")
    math(EXPR _left "${LIMIT} - (${_now} - ${_started})")
    if(_left GREATER 0)
        qb_child_timeout(_bound ${_left} "sanitize-refused")
        execute_process(COMMAND ${ARGN} WORKING_DIRECTORY "${directory}" ${_bound} RESULT_VARIABLE _rc
                        OUTPUT_VARIABLE _text ERROR_VARIABLE _text)
    endif()
    if(_left LESS_EQUAL 0 OR _rc MATCHES "timeout")
        list(JOIN ARGN " " _command)
        message(FATAL_ERROR "sanitize-refused: DID NOT END -- ${LIMIT} s are over, after ${_rows} rows, at: ${_command}")
    endif()
    set(_rc "${_rc}" PARENT_SCOPE)
    set(_text "${_text}" PARENT_SCOPE)
endfunction()

# The compiler: this build's, behind a script that writes down each command it is given. ARGN goes before the command.
function(_write_script path log)
    string(REPLACE "'" "'\\''" _to "${log}")
    list(JOIN ARGN " " _words)
    file(WRITE "${path}" "#!/bin/sh\nprintf '%s\\n' \"$*\" >> '${_to}'\nexec ${_words} \"$@\"\n")
    file(CHMOD "${path}" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
endfunction()
string(REPLACE "'" "'\\''" _cxx "${CXX_COMPILER}")
set(_cxx "'${_cxx}'" ${CXX_COMPILER_ARG1})
_write_script("${_compiler}" "${_log}" ${_cxx})
_write_script("${_launcher}" "${_work}/launched.txt")
file(WRITE "${_work}/by-hand/unit.cpp" "int main() { return 0; }\n")
_run("${_work}" "${_compiler}" --version)
set(_clang OFF)
if(_text MATCHES "clang")
    set(_clang ON)
endif()

# What the compiler says of <value> beside the words of ARGN: _takes, and the first error it prints, _says.
function(_by_hand value)
    set(_option "-fsanitize=${value}") # a semicolon in it makes it two words, as in qb's list
    _run("${_work}/by-hand" "${_compiler}" ${ARGN} ${_option} -fno-sanitize-recover=all -c unit.cpp -o unit.o)
    set(_takes OFF)
    set(_says "")
    if(_rc STREQUAL "0")
        set(_takes ON)
    else()
        string(REGEX MATCH "[^\n]*error:[^\n]*" _says "${_text}")
    endif()
    set(_takes "${_takes}" PARENT_SCOPE)
    set(_says "${_says}" PARENT_SCOPE)
endfunction()

# One row: the fixture in <tree>, with <value> and what <plant> gives by _directory_options. <word> is what the configure
# says of the value: COMPILES, WARNED in the words of _says, UNAVAILABLE with a reason, or UNASKED for an expression.
# <builds> is whether
# the library then builds; where it does not, _says is in the build's output. _without is what the configure has
# to say it asked without, "" for nothing: then every option of the unit's command is on the one that asked. ARGN goes to the configure.
set(_directory_options "")
set(_without "")
set(_config "")
set(_reason "")
function(_row tree value plant word builds)
    set(_label "'${value}' (${tree}, ${plant})")
    set(_build "${_work}/${tree}")
    math(EXPR _rows "${_rows} + 1")
    set(_rows "${_rows}" PARENT_SCOPE)
    file(WRITE "${_work}/cache.cmake" "set(QB_SANITIZE [==[${value}]==] CACHE STRING \"\" FORCE)\n"
         "set(DIRECTORY_OPTIONS [==[${_directory_options}]==] CACHE STRING \"\" FORCE)\n")
    file(REMOVE "${_log}" "${_build}/verdict.txt")
    set(_source fixture)
    if(plant MATCHES "^parent-")
        set(_source parent)
    endif()
    set(_args -C "${_work}/cache.cmake" -S "${CMAKE_CURRENT_LIST_DIR}/${_source}" -B "${_build}" -G "${GENERATOR}"
              "-DQB_CMAKE_MODULE_DIR=${QB_CMAKE_MODULE_DIR}" "-DPLANT=${plant}" -DCMAKE_BUILD_TYPE=Debug
              -DCMAKE_CXX_FLAGS= -DCMAKE_CXX_FLAGS_DEBUG=-g -DCMAKE_CXX_FLAGS_RELEASE=-O2 -DQB_ENABLE_LTO=OFF
              -UCMAKE_INTERPROCEDURAL_OPTIMIZATION -UCMAKE_CXX_VISIBILITY_PRESET "-DCMAKE_CXX_COMPILER=${_compiler}"
              -DCMAKE_HAVE_PTHREAD_H=1 -DCMAKE_HAVE_LIBC_PTHREAD=1)
    if(MAKE_PROGRAM)
        list(APPEND _args "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}")
    endif()
    _run("${_work}" "${CMAKE_COMMAND}" ${_args} ${ARGN})
    set(_configure_rc "${_rc}")
    set(_configured "${_text}")
    set(_commands "")
    if(EXISTS "${_log}")
        file(STRINGS "${_log}" _commands REGEX "qb-sanitizers\\.cpp")
    endif()
    list(LENGTH _commands _asked)
    string(FIND "${_configured}" "Sanitizers enabled: ${value}\n" _enabled)
    string(REGEX MATCHALL "\n  \\[qb\\] QB_SANITIZE=" _warnings "${_configured}")
    list(LENGTH _warnings _warnings)
    string(FIND "${_configured}" "[qb] QB_SANITIZE='${value}':" _named)
    string(FIND "${_configured}" "\n      ${_says}\n" _quoted)
    string(FIND "${_configured}" "the compiler was not asked for a generator expression" _unasked)
    string(REGEX REPLACE "[ \n]+" " " _flat "${_configured}") # CMake wraps a warning's lines
    string(FIND "${_flat}" "asked without" _left_out)
    string(FIND "${_flat}" "asked without ${_without}" _left_out_named)
    string(FIND "${_flat}" "${_reason}" _explained)
    set(_wrong "")
    if(NOT _configure_rc STREQUAL "0" OR _enabled EQUAL -1 OR NOT EXISTS "${_build}/verdict.txt")
        set(_wrong "the configure stopped (exit ${_configure_rc})")
    else()
        file(READ "${_build}/verdict.txt" _verdict)
        string(FIND "${_verdict}" "compile=-fsanitize=${value};" _compile)
        string(FIND "${_verdict}" "link=-fsanitize=${value}\n" _link)
        if(_compile EQUAL -1 OR _link EQUAL -1)
            set(_wrong "the value is not what qb's targets get")
        elseif(word STREQUAL "WARNED" AND (NOT _warnings EQUAL 1 OR _named EQUAL -1))
            set(_wrong "one warning with the value was wanted, and there are ${_warnings}")
        elseif(word STREQUAL "WARNED" AND ("${_says}" STREQUAL "" OR _quoted EQUAL -1))
            set(_wrong "the warning has not the compiler's words: ${_says}")
        elseif(word STREQUAL "COMPILES" AND NOT _flat MATCHES "flags compile for the probe")
            set(_wrong "no positive answer for the options the compiler saw")
        elseif(word STREQUAL "UNAVAILABLE" AND (NOT _flat MATCHES "could not ask" OR _flat MATCHES "does not compile|flags compile"))
            set(_wrong "a failure to ask was taken for a compiler answer")
        elseif(NOT "${_reason}" STREQUAL "" AND _explained EQUAL -1)
            set(_wrong "the answer did not say '${_reason}'")
        elseif(_configured MATCHES "qb-sanitizers\\.cpp")
            set(_wrong "the words are more than the first error: the command that asked is printed too")
        elseif(NOT word STREQUAL "WARNED" AND NOT _warnings EQUAL 0)
            set(_wrong "no warning was wanted")
        elseif((word STREQUAL "UNASKED" AND _unasked EQUAL -1) OR (NOT word STREQUAL "UNASKED" AND NOT _unasked EQUAL -1))
            set(_wrong "whether the compiler was asked: wanted ${word}")
        elseif(word STREQUAL "COMPILES" AND NOT _config AND NOT _asked EQUAL 1)
            set(_wrong "one compile was wanted, and there were ${_asked}")
        elseif(plant MATCHES "^parent-" AND NOT _commands MATCHES "/child/.+/qb-sanitizers\\.cpp")
            set(_wrong "the question was to have a directory under the child's build directory")
        elseif(("${_without}" STREQUAL "" AND NOT _left_out EQUAL -1) OR (_without AND _left_out_named EQUAL -1))
            set(_wrong "what the compiler was asked without: wanted '${_without}'")
        endif()
        set(_which "")
        if(_config)
            set(_which --config ${_config})
        endif()
        _run("${_work}" "${CMAKE_COMMAND}" --build "${_build}" --target part ${_which} --clean-first)
        string(FIND "${_text}" "${_says}" _quoted)
        if(builds AND NOT _rc STREQUAL "0")
            string(APPEND _wrong " the library was to build (exit ${_rc}):\n${_text}")
        elseif(NOT builds AND (_rc STREQUAL "0" OR "${_says}" STREQUAL "" OR _quoted EQUAL -1))
            string(APPEND _wrong " the build was to stop at '${_says}' (exit ${_rc}):\n${_text}")
        endif()
        if(NOT _config AND NOT word MATCHES "^(UNASKED|UNAVAILABLE)$" AND "${_without}" STREQUAL ""
           AND NOT plant MATCHES "^(after|definitions|launcher)$")
            file(STRINGS "${_log}" _unit REGEX "part\\.cpp")
            separate_arguments(_asked_with UNIX_COMMAND " ${_commands}")
            separate_arguments(_unit UNIX_COMMAND " ${_unit}")
            list(FILTER _unit INCLUDE REGEX "^-[fgmOWpi]") # no name, language level, output or dependency file
            list(REMOVE_ITEM _unit ${_asked_with})
            if(_unit OR NOT _asked_with)
                string(APPEND _wrong " the compiler was asked without the unit's own: ${_unit}")
            endif()
        endif()
    endif()
    if(_wrong)
        message("sanitize-refused: FAILED -- ${_label}")
        string(REPLACE ";" "\\;" _one "${_label}: ${_wrong}\n${_configured}")
        list(APPEND _failures "${_one}")
        set(_failures "${_failures}" PARENT_SCOPE)
    else()
        message("sanitize-refused: as wanted -- ${_label}: ${word}, builds ${builds}, ${_asked} compile(s) to ask")
    endif()
endfunction()

macro(_none why)
    math(EXPR _no_case "${_no_case} + 1")
    message("sanitize-refused: no case -- ${why}")
endmacro()

# <value> alone, held to the compiler's answer; <known> is what every compiler answers, or EITHER.
macro(_value value known)
    _by_hand("${value}")
    if(("${known}" STREQUAL "TAKEN" AND NOT _takes) OR ("${known}" STREQUAL "REFUSED" AND _takes))
        list(APPEND _failures "'${value}' was thought ${known} by every compiler, and this one answers otherwise: ${_says}")
    endif()
    if(_takes)
        _row(one "${value}" nothing COMPILES ON)
    else()
        _row(one "${value}" nothing WARNED OFF)
    endif()
endmacro()

# <value>, which this compiler takes beside <options> and not without, in a tree whose <plant> gives them.
macro(_beside value options plant word)
    _by_hand("${value}" ${options})
    set(_beside_takes "${_takes}")
    _by_hand("${value}")
    if(_takes OR NOT _beside_takes)
        _none("'${value}' beside ${options}: alone ${_takes}, beside ${_beside_takes}")
    else()
        _row(one "${value}" ${plant} ${word} ON ${ARGN})
    endif()
endmacro()

# <value>, which this compiler takes alone and not beside <options>, in a tree whose <plant> gives them.
macro(_against value options plant)
    _by_hand("${value}")
    set(_alone_takes "${_takes}")
    _by_hand("${value}" ${options})
    if(_takes OR NOT _alone_takes)
        _none("'${value}' against ${options}: alone ${_alone_takes}, beside ${_takes}")
    else()
        _row(one "${value}" ${plant} WARNED OFF ${ARGN})
    endif()
endmacro()

_value("undefined" TAKEN)
_value("address" TAKEN)
_value("address,undefined" TAKEN)
_value("address;-fsanitize=undefined" TAKEN)
_value("thread" EITHER)
_value("leak" EITHER)
_value("memory" EITHER)
_value("vptr" EITHER)
_value("no-such-sanitizer" REFUSED)
_value("address,thread" REFUSED)
_value("undefined, address" REFUSED)
_value("undefined;address" REFUSED)
_value("\"address\"" REFUSED)

# The target may be the parent's, or one the directory declares after the question. The result belongs to this
# compile even where a normal variable already says TRUE.
foreach(_plant IN ITEMS parent-target parent-interface parent-alias parent-state)
    _row(names "address" ${_plant} COMPILES ON)
endforeach()
_row(one "address" after-target COMPILES ON)
_by_hand("no-such-sanitizer")
_row(one "no-such-sanitizer" normal-result WARNED OFF)
_row(names "no-such-sanitizer" parent-interface WARNED OFF)

set(_release -DCMAKE_BUILD_TYPE=Release)
foreach(_case IN ITEMS "pointer-compare -fsanitize=address" "shadow-call-stack -ffixed-x18"
                       "memtag-stack -march=armv8.5-a+memtag" "cfi -flto -fvisibility=hidden")
    string(REPLACE " " ";" _directory_options "${_case}")
    list(POP_FRONT _directory_options _name)
    _beside("${_name}" "${_directory_options}" directory COMPILES)
endforeach()
_beside("cfi-icall" "-flto" nothing COMPILES ${_release} -DQB_ENABLE_LTO=ON)
_beside("cfi-icall" "-flto" nothing COMPILES ${_release} -DCMAKE_CXX_FLAGS_RELEASE=-flto)
# CMake's own option for it: -flto, or -flto=thin, beside which clang takes no cfi for a Mach-O target
file(READ "${_work}/one/verdict.txt" _ipo)
string(REGEX REPLACE "^.*\nipo=([^\n]*)\n$" "\\1" _ipo "${_ipo}")
_beside("cfi-icall" "${_ipo}" nothing COMPILES -DCMAKE_INTERPROCEDURAL_OPTIMIZATION=ON)
_beside("cfi" "-flto;-fvisibility=hidden" nothing COMPILES ${_release} -DQB_ENABLE_LTO=ON
        -DCMAKE_CXX_VISIBILITY_PRESET=hidden)

# The same option by the ways the configure does not read: the value reaches the unit, and the build passes.
set(_directory_options -fsanitize=address)
set(_reason "options added later")
_beside("pointer-compare" "${_directory_options}" after WARNED)
set(_reason "")
set(_without "what link_libraries() gives qb's targets (project_options)")
_beside("pointer-compare" "${_directory_options}" library WARNED)
_row(one "undefined" library COMPILES ON)
set(_without "what link_libraries() gives qb's targets ($<1:project_options>)")
_beside("pointer-compare" "${_directory_options}" library-expression WARNED)
set(_without "the generator expressions among the options of qb's directory")
set(_directory_options "$<$<COMPILE_LANGUAGE:CXX>:-fsanitize=address;-Wextra>")
_beside("pointer-compare" "-fsanitize=address" directory WARNED)
_row(one "undefined" directory COMPILES ON)
# an expression of a target qb's directory has and an empty program's has not
set(_directory_options "$<$<TARGET_EXISTS:part>:-Wextra>" "$<TARGET_PROPERTY:part,COMPILE_DEFINITIONS>")
_row(one "undefined" directory COMPILES ON)
set(_directory_options "")
set(_without "")
_by_hand("pointer-compare")
if(_takes)
    _none("'pointer-compare' in a tree that has it not: taken alone")
else()
    _row(one "pointer-compare" nothing WARNED OFF)
    _row(one "pointer-compare" nothing WARNED OFF -DCMAKE_CXX_FLAGS_RELEASE=-fsanitize=address)
    _row(one "pointer-compare" nothing WARNED OFF -DCMAKE_BUILD_TYPE= -DCMAKE_CXX_FLAGS_NONE=-fsanitize=address
         -DCMAKE_CXX_FLAGS_DEBUG=-fsanitize=address)
endif()

# Taken alone, and not beside an option of the tree.
set(_directory_options -fsanitize=thread)
_against("address" "${_directory_options}" directory)
_against("address" "-fsanitize=thread" nothing ${_release} -DCMAKE_CXX_FLAGS_RELEASE=-fsanitize=thread)
_against("address" "-fsanitize=thread" nothing -DCMAKE_CXX_FLAGS=-fsanitize=thread)
set(_directory_options -fno-rtti)
_against("vptr" "${_directory_options}" directory)

# What CMake quotes: the words are the compiler's on the value, not on an option taken apart.
set(_directory_options -fno-strict-aliasing "SHELL:-Wall -Wextra" "SHELL:\"-Wall\"" "-fdebug-prefix-map=/a b=/c")
_by_hand("no-such-sanitizer")
_row(one "no-such-sanitizer" directory WARNED OFF)
_row(one "undefined" directory COMPILES ON)
set(_directory_options "")

# One tree, one path, another compiler, and back.
_by_hand("undefined")
_row(one "undefined" nothing COMPILES ON)
_write_script("${_compiler}" "${_log}" ${_cxx} --no-compiler-has-this-option)
_by_hand("undefined")
_row(one "undefined" nothing WARNED OFF)
_write_script("${_compiler}" "${_log}" ${_cxx})
_row(one "undefined" nothing COMPILES ON)

_row(one "undefined" no-link COMPILES ON)
# -falign-jumps under clang, -Wstrict-prototypes under g++: each compiles, with a warning whose words read as a refusal
_row(one "undefined" nothing COMPILES ON "-DCMAKE_CXX_FLAGS=-falign-jumps=64 -Wstrict-prototypes")
_row(one "$<1:undefined>" nothing UNASKED ON)
_by_hand("undefined" --no-compiler-has-this-option)
_row(one "undefined" no-compile WARNED OFF)

set(_target "")
file(WRITE "${_work}/toolchain.cmake" "set(CMAKE_SYSTEM_NAME Generic)\n"
                                      "set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)\n")
if(_clang) # `memory` is a sanitizer of clang's there, and none of Apple's own targets
    set(_target --target=x86_64-unknown-linux-gnu)
    file(APPEND "${_work}/toolchain.cmake" "set(CMAKE_CXX_COMPILER_TARGET x86_64-unknown-linux-gnu)\n")
endif()
foreach(_name IN ITEMS memory no-such-sanitizer)
    _by_hand("${_name}" ${_target})
    if(_takes)
        _row(toolchain "${_name}" nothing COMPILES ON "-DCMAKE_TOOLCHAIN_FILE=${_work}/toolchain.cmake")
    else()
        _row(toolchain "${_name}" nothing WARNED OFF "-DCMAKE_TOOLCHAIN_FILE=${_work}/toolchain.cmake")
    endif()
endforeach()
_row(behind-launcher "undefined" nothing COMPILES ON "-DCMAKE_CXX_COMPILER_LAUNCHER=${_launcher}")
file(APPEND "${_work}/launched.txt" "")
file(STRINGS "${_work}/launched.txt" _launched REGEX "part\\.cpp") # CMake gives a try_compile no launcher
if("${_launched}" STREQUAL "")
    list(APPEND _failures "the launcher ran no command of the library's: that row proves nothing")
endif()
# The compiler accepts the probe but the build sees one more option. Hold both halves of each example.
_by_hand("address" -fsanitize=thread)
if(NOT _takes)
    set(_directory_options -fsanitize=thread)
    set(_reason "add_definitions()")
    _row(one "address" definitions COMPILES OFF)
    set(_reason "options added later")
    _row(one "address" after COMPILES OFF)
    set(_reason "compiler launcher")
    file(WRITE "${_launcher}" "#!/bin/sh\nexec \"$@\" -fsanitize=thread\n")
    _row(behind-launcher "address" launcher COMPILES OFF "-DCMAKE_CXX_COMPILER_LAUNCHER=${_launcher}")
    set(_reason "")
    set(_without "what link_libraries() gives qb's targets (OFF)")
    _row(one "address" false-name COMPILES OFF)
    set(_without "")
endif()
set(_directory_options "")
set(_reason "required.h")
_row(one "address" relative UNAVAILABLE ON)
_row(one "address;-fsanitize=undefined" relative UNAVAILABLE ON)
set(_reason "")
_row(one "address" absolute COMPILES ON)

if(GENERATOR STREQUAL "Ninja")
    # Give only the probe a build program that looks for a missing build file. Ninja itself prints the error.
    set(_directory_options "${_work}/missing")
    file(WRITE "${_directory_options}" "#!/bin/sh\nexec ninja -f missing.ninja \"$@\"\n")
    file(CHMOD "${_directory_options}" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
    set(_reason "missing.ninja")
    _row(one "address" missing-build UNAVAILABLE ON)
    set(_directory_options "")
    set(GENERATOR "Ninja Multi-Config")
    set(_config Own)
    set(_reason "Own")
    _row(custom "address" custom COMPILES ON)
    set(_reason "")
    set(_config "")
    # Address in Release alone. A positive answer must name that configuration.
    _by_hand("pointer-compare")
    if(NOT _takes)
        set(_reason "flags compile for the probe (Release)")
        foreach(_config IN ITEMS Release Debug)
            set(_builds ON)
            if(_config STREQUAL "Debug")
                set(_builds OFF)
            endif()
            _row(several "pointer-compare" nothing COMPILES ${_builds} -DCMAKE_CXX_FLAGS_RELEASE=-fsanitize=address)
        endforeach()
    endif()
endif()

string(TIMESTAMP _now "%s")
math(EXPR _took "${_now} - ${_started}")
if(_failures)
    list(LENGTH _failures _count)
    list(JOIN _failures "\n  " _failures)
    message(FATAL_ERROR "sanitize-refused: FAIL -- ${_count} of ${_rows} rows\n  ${_failures}")
endif()
message("sanitize-refused: OK -- ${_rows} rows, each a configure and a build, as wanted; ${_no_case} have no case with "
        "this compiler; ${_took} s of ${LIMIT}")
