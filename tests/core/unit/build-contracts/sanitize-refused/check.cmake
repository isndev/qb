# qb-core-test-unit-sanitize-refused (Huly QB-1284): a QB_SANITIZE no unit of qb compiles with stops the configure, with
# one message that names the value, what the compiler was asked and its words; a value a unit of qb compiles with never
# does, whatever else on its line it is taken beside, and costs one compile a tree, two where it is taken beside another
# option (cmake/qbSanitizerCheck.cmake). The fixture beside this file holds qb's compiler module alone. Every value is
# first given to the compiler by hand, and the configure must answer as the compiler does: which sanitizers there are is
# the compiler's to say, for its target, and no list here restates it. The compiler is this build's, behind a script
# that writes down each command it is given. The configures:
# - a dozen values, among them two every compiler takes (`undefined`, `address`) and four none does -- a name that is no
#   sanitizer's, two that exclude each other, a space in the list, a semicolon in it;
# - values this compiler takes only beside another option -- g++ and clang `pointer-compare` beside -fsanitize=address,
#   clang `cfi` beside -flto, `shadow-call-stack` beside -ffixed-x18 and `memtag-stack` beside -march=..+memtag on arm64
#   --, that option given by the project to its directory, by QB_ENABLE_LTO, by CMAKE_CXX_FLAGS_RELEASE, by CMake's
#   interprocedural optimization and visibility preset: taken, and a library given qb's options compiles; by a
#   generator expression or a library of link_libraries(), which are not read: a warning, and the configure goes on;
#   beside no such option, or in a configuration that has it not: refused;
# - one tree configured again (no compile), then with a value refused, twice, then with the first value (no compile);
#   one tree whose flags change to some the value cannot stand beside (refused);
# - what refuses nothing: a tree that links no program; a flag of the project's the compiler warns about; a value with
#   a generator expression, not asked; a flag of the project's no unit compiles with, which is said, and is not the
#   value's doing;
# - a toolchain file, which sets the kind of the try-compiles and, under clang, another target: the answer is the
#   target's; a compiler launcher.
#
#   cmake -DQB_CMAKE_MODULE_DIR=<qb>/cmake -DWORK_DIR=<scratch> -DGENERATOR=<this build's> -DCXX_COMPILER=..
#         [-DCXX_COMPILER_ARG1=..] [-DMAKE_PROGRAM=..] -P check.cmake

cmake_minimum_required(VERSION 3.24)
foreach(_required QB_CMAKE_MODULE_DIR WORK_DIR GENERATOR CXX_COMPILER)
    if(NOT ${_required})
        message(FATAL_ERROR "sanitize-refused: ${_required} is required")
    endif()
endforeach()
set(ENV{LC_ALL} C) # the compiler's words are compared
unset(ENV{CXXFLAGS})
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}/by-hand") # empty: a word taken for a file's name finds none
set(_failures "")
set(_configures 0)
set(_log "${WORK_DIR}/commands.txt")
set(_compiler "${WORK_DIR}/compiler")
set(_launcher "${WORK_DIR}/launcher")
file(WRITE "${_compiler}" "#!/bin/sh\necho \"$*\" >> '${_log}'\nexec '${CXX_COMPILER}' ${CXX_COMPILER_ARG1} \"$@\"\n")
file(WRITE "${_launcher}" "#!/bin/sh\nexec \"$@\"\n")
file(CHMOD "${_compiler}" "${_launcher}" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
file(WRITE "${WORK_DIR}/by-hand/unit.cpp" "int main() { return 0; }\n")
execute_process(COMMAND "${CXX_COMPILER}" ${CXX_COMPILER_ARG1} --version OUTPUT_VARIABLE _version ERROR_QUIET)
set(_clang OFF)
if(_version MATCHES "clang")
    set(_clang ON)
endif()

macro(_fail text)
    string(REPLACE ";" "\\;" _one "${text}")
    list(APPEND _failures "${_one}")
    set(_failures "${_failures}" PARENT_SCOPE)
endmacro()

# What the compiler says of <value>, given as qb gives it: _takes, and the first error it prints, _says. ARGN is what
# else its command line has.
function(_by_hand value)
    set(_option "-fsanitize=${value}") # a semicolon in it makes it two words, as in qb's list
    execute_process(COMMAND "${_compiler}" ${ARGN} ${_option} -c unit.cpp -o unit.o
                    WORKING_DIRECTORY "${WORK_DIR}/by-hand"
                    RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _out)
    set(_takes OFF)
    set(_says "")
    if(_rc STREQUAL "0")
        set(_takes ON)
    else()
        string(REGEX MATCH "[^\n]*error:[^\n]*" _says "${_out}")
    endif()
    set(_takes "${_takes}" PARENT_SCOPE)
    set(_says "${_says}" PARENT_SCOPE)
endfunction()

# Configures the fixture in <tree> with <value> and holds it to <want>: TAKEN, as qb's options, after <compiles>
# compiles of the module's unit; REFUSED, with the words _says holds; UNASKED, taken with the warning that the compiler
# was not asked; UNREAD, taken with the warning that something of the tree was not read, and the words _says holds.
# <plant> is the fixture's, and _directory_options what it gives; ARGN goes to the configure.
function(_configure tree value plant want compiles)
    set(_label "'${value}' (${tree}, ${plant})")
    set(_build "${WORK_DIR}/${tree}")
    math(EXPR _configures "${_configures} + 1")
    set(_configures "${_configures}" PARENT_SCOPE)
    file(WRITE "${WORK_DIR}/cache.cmake" "set(QB_SANITIZE [==[${value}]==] CACHE STRING \"\" FORCE)\n"
         "set(DIRECTORY_OPTIONS [==[${_directory_options}]==] CACHE STRING \"\" FORCE)\n")
    file(REMOVE "${_log}" "${_build}/verdict.txt")
    set(_args -C "${WORK_DIR}/cache.cmake" -S "${CMAKE_CURRENT_LIST_DIR}/fixture" -B "${_build}" -G "${GENERATOR}"
              "-DQB_CMAKE_MODULE_DIR=${QB_CMAKE_MODULE_DIR}" "-DPLANT=${plant}" -DCMAKE_BUILD_TYPE=Debug
              "-DCMAKE_CXX_COMPILER=${_compiler}" -DCMAKE_HAVE_PTHREAD_H=1 -DCMAKE_HAVE_LIBC_PTHREAD=1)
    if(MAKE_PROGRAM)
        list(APPEND _args "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" ${_args} ${ARGN} RESULT_VARIABLE _rc OUTPUT_VARIABLE _text
                    ERROR_VARIABLE _text)
    set(_commands "")
    if(EXISTS "${_log}")
        file(STRINGS "${_log}" _commands REGEX "qb-sanitizers\\.cpp")
    endif()
    list(LENGTH _commands _asked)
    set(_wrong "")
    string(FIND "${_text}" "Sanitizers enabled: ${value}\n" _enabled)
    string(FIND "${_text}" "the compiler was not asked for QB_SANITIZE='${value}'" _unasked)
    string(FIND "${_text}" "QB_SANITIZE='${value}' may stop every unit of qb" _unread)
    string(FIND "${_text}" "\n      ${_says}\n" _quoted)
    string(FIND "${_text}" "refused by the compiler" _blamed) # it may have the value, and want another option with it
    if(want STREQUAL "REFUSED")
        string(FIND "${_text}" "QB_SANITIZE='${value}': no unit of qb compiles with it" _named)
        string(REGEX MATCHALL "CMake Error" _errors "${_text}")
        if(_rc STREQUAL "0" OR _named EQUAL -1 OR NOT _enabled EQUAL -1 OR NOT "${_errors}" STREQUAL "CMake Error")
            set(_wrong "was to be refused, once, by name")
        elseif("${_says}" STREQUAL "" OR _quoted EQUAL -1)
            set(_wrong "was to be refused in the compiler's words: ${_says}")
        elseif(NOT _blamed EQUAL -1)
            set(_wrong "is said to be refused by the compiler")
        endif()
    elseif(NOT _rc STREQUAL "0" OR _enabled EQUAL -1 OR NOT EXISTS "${_build}/verdict.txt")
        set(_wrong "was to be taken")
    else()
        file(READ "${_build}/verdict.txt" _verdict)
        string(FIND "${_verdict}" "compile=-fsanitize=${value};" _compile)
        string(FIND "${_verdict}" "link=-fsanitize=${value}\n" _link)
        if(_compile EQUAL -1 OR _link EQUAL -1)
            set(_wrong "is not what qb's targets get")
        elseif((want STREQUAL "UNASKED" AND _unasked EQUAL -1) OR (want STREQUAL "TAKEN" AND NOT _unasked EQUAL -1))
            set(_wrong "the warning that nothing was asked: wanted ${want}, found at ${_unasked}")
        elseif((want STREQUAL "UNREAD" AND (_unread EQUAL -1 OR "${_says}" STREQUAL "" OR _quoted EQUAL -1))
               OR (NOT want STREQUAL "UNREAD" AND NOT _unread EQUAL -1))
            set(_wrong "the warning that something was not read: wanted ${want}, found at ${_unread}, words ${_says}")
        elseif(want STREQUAL "TAKEN" AND NOT _asked EQUAL compiles)
            set(_wrong "was to cost ${compiles} compile(s) and cost ${_asked}")
        endif()
    endif()
    if(_wrong)
        message("sanitize-refused: FAILED -- ${_label}")
        _fail("${_label}: ${_wrong} (exit ${_rc}):\n${_text}")
    else()
        message("sanitize-refused: as wanted -- ${_label}: ${want}, ${_asked} compile(s)")
    endif()
endfunction()

# <value>, by hand and by the configure; <known> is what every compiler answers, or EITHER.
function(_value tree value known)
    _by_hand("${value}")
    if((known STREQUAL "TAKEN" AND NOT _takes) OR (known STREQUAL "REFUSED" AND _takes))
        _fail("'${value}' was thought ${known} by every compiler, and this one answers otherwise: ${_says}")
    endif()
    if(_takes)
        _configure("${tree}" "${value}" nothing TAKEN 1)
    else()
        _configure("${tree}" "${value}" nothing REFUSED 0)
    endif()
    set(_failures "${_failures}" PARENT_SCOPE)
    set(_configures "${_configures}" PARENT_SCOPE)
endfunction()

# <value>, which this compiler takes beside <options> and not without, in a tree whose <plant> gives them: <want> is
# TAKEN or UNREAD, and qb's own options then compile a unit. A compiler that has no such value makes no case of it.
set(_directory_options "")
function(_beside tree value options plant want)
    _by_hand("${value}")
    set(_alone "${_takes}")
    set(_said "${_says}")
    _by_hand("${value}" ${options})
    if(_alone OR NOT _takes)
        message("sanitize-refused: no case -- '${value}' beside ${options}: alone ${_alone}, beside ${_takes}")
        return()
    endif()
    set(_says "${_said}")
    _configure("${tree}" "${value}" "${plant}" ${want} 2 ${ARGN})
    execute_process(COMMAND "${CMAKE_COMMAND}" --build "${WORK_DIR}/${tree}" --target part RESULT_VARIABLE _rc
                    OUTPUT_VARIABLE _text ERROR_VARIABLE _text)
    if(NOT _rc STREQUAL "0")
        _fail("'${value}' (${tree}): a unit with qb's options was to compile (exit ${_rc}):\n${_text}")
    endif()
    math(EXPR _besides "${_besides} + 1")
    set(_besides "${_besides}" PARENT_SCOPE)
    set(_failures "${_failures}" PARENT_SCOPE)
    set(_configures "${_configures}" PARENT_SCOPE)
endfunction()

_value(one "undefined" TAKEN)
_value(address "address" TAKEN)
_value(two "address,undefined" TAKEN)
_value(thread "thread" EITHER)
_value(leak "leak" EITHER)
_value(memory "memory" EITHER)
_value(vptr "vptr" EITHER)
_value(name "no-such-sanitizer" REFUSED)
_value(pair "address,thread" REFUSED)
_value(space "undefined, address" REFUSED)
_value(semicolon "undefined;address" REFUSED)

_configure(one "undefined" nothing TAKEN 0)
_by_hand("no-such-sanitizer")
_configure(one "no-such-sanitizer" nothing REFUSED 0)
_configure(one "no-such-sanitizer" nothing REFUSED 0)
_configure(one "undefined" nothing TAKEN 0)
_by_hand("address" -fsanitize=thread)
_configure(address "address" nothing REFUSED 0 "-DCMAKE_CXX_FLAGS=-fsanitize=thread")

set(_besides 0)
foreach(_case IN ITEMS "pointer-compare -fsanitize=address" "shadow-call-stack -ffixed-x18"
                       "memtag-stack -march=armv8.5-a+memtag" "cfi -flto -fvisibility=hidden")
    string(REPLACE " " ";" _directory_options "${_case}")
    list(POP_FRONT _directory_options _name)
    _beside(directory-${_name} "${_name}" "${_directory_options}" directory TAKEN)
endforeach()
set(_directory_options -fsanitize=address)
_beside(library "pointer-compare" "${_directory_options}" library UNREAD)
set(_directory_options "$<$<COMPILE_LANGUAGE:CXX>:-fsanitize=address;-Wextra>")
_beside(generator-expression "pointer-compare" "-fsanitize=address" directory UNREAD)
if(NOT _besides)
    _fail("no value is taken beside another option alone: this compiler makes no case of it")
endif()
set(_directory_options "")
set(_release -DCMAKE_BUILD_TYPE=Release)
_beside(qb-lto "cfi-icall" "-flto" nothing TAKEN ${_release} -DQB_ENABLE_LTO=ON)
_beside(release-flags "cfi-icall" "-flto" nothing TAKEN ${_release} -DCMAKE_CXX_FLAGS_RELEASE=-flto)
# CMake's own option for it: -flto, or -flto=thin, beside which clang takes no cfi for a Mach-O target
file(READ "${WORK_DIR}/one/verdict.txt" _ipo)
string(REGEX REPLACE "^.*\nipo=([^\n]*)\n$" "\\1" _ipo "${_ipo}")
_beside(cmake-lto "cfi-icall" "${_ipo}" nothing TAKEN -DCMAKE_INTERPROCEDURAL_OPTIMIZATION=ON)
_beside(visibility "cfi" "-flto;-fvisibility=hidden" nothing TAKEN ${_release} -DQB_ENABLE_LTO=ON
        -DCMAKE_CXX_VISIBILITY_PRESET=hidden)
_by_hand("cfi-icall")
if(NOT _takes)
    _configure(debug-lto "cfi-icall" nothing REFUSED 0 -DQB_ENABLE_LTO=ON)
endif()
_by_hand("pointer-compare")
if(NOT _takes)
    set(_directory_options -fsanitize=address)
    _configure(directory-pointer-compare "pointer-compare" directory TAKEN 0)
    set(_directory_options "")
    _configure(directory-pointer-compare "pointer-compare" directory REFUSED 0)
endif()
set(_directory_options -fno-strict-aliasing "SHELL:-Wall -Wextra" "-fdebug-prefix-map=/a b=/c")
_by_hand("no-such-sanitizer")
_configure(directory-name "no-such-sanitizer" directory REFUSED 0)
set(_directory_options "")

_configure(no-link "undefined" no-link TAKEN 1)
# -falign-jumps under clang, -Wstrict-prototypes under g++: each compiles, with a warning whose words read as a refusal
_configure(warned "undefined" nothing TAKEN 1 "-DCMAKE_CXX_FLAGS=-falign-jumps=64 -Wstrict-prototypes")
_configure(expression "$<1:undefined>" nothing TAKEN 0)
_configure(no-compile "undefined" no-compile UNASKED 0)

set(_target "")
file(WRITE "${WORK_DIR}/toolchain.cmake" "set(CMAKE_SYSTEM_NAME Generic)\n"
                                         "set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)\n")
if(_clang) # `memory` is a sanitizer of clang's there, and none of Apple's own targets
    set(_target --target=x86_64-unknown-linux-gnu)
    file(APPEND "${WORK_DIR}/toolchain.cmake" "set(CMAKE_CXX_COMPILER_TARGET x86_64-unknown-linux-gnu)\n")
endif()
foreach(_name IN ITEMS memory no-such-sanitizer)
    _by_hand("${_name}" ${_target})
    if(_takes)
        _configure(toolchain-${_name} "${_name}" nothing TAKEN 1 "-DCMAKE_TOOLCHAIN_FILE=${WORK_DIR}/toolchain.cmake")
    else()
        _configure(toolchain-${_name} "${_name}" nothing REFUSED 0 "-DCMAKE_TOOLCHAIN_FILE=${WORK_DIR}/toolchain.cmake")
    endif()
endforeach()
_configure(behind-launcher "undefined" nothing TAKEN 1 "-DCMAKE_CXX_COMPILER_LAUNCHER=${_launcher}")

if(_failures)
    list(JOIN _failures "\n  " _failures)
    message(FATAL_ERROR "sanitize-refused: FAIL\n  ${_failures}")
endif()
message("sanitize-refused: OK -- ${_configures} configures, each as wanted")
