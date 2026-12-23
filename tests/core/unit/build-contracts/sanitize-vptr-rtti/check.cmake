# sanitize-vptr-rtti (Huly QB-1284): with clang and `undefined` in QB_SANITIZE, cmake/qbCompiler.cmake asks for the vptr
# check by name, and never turns a line clang compiled into one it refuses: where the text `-fno-rtti` stands in what
# the module reads when it is included -- the directory's compile options, the compiler's argument, CMAKE_CXX_FLAGS and
# the flags of each configuration built --, the check is left out and the configure says so. The fixture beside this
# file includes the module itself and gives an object library and an executable its flags; it is configured once a
# plant (fixture/CMakeLists.txt lists them), in the Debug configuration, and for each:
# - a plant that gives -fno-rtti where the module reads: the configure warns that vptr is not asked for, no
#   `-fsanitize=vptr` is in the module's two option lists, in the unit's compile options or in the executable's link
#   options, and the unit COMPILES with its line -- as a word, between other options, behind a generator expression
#   (the unit's language, a nested condition, the configuration, three options in one, $<IF:..>), in a SHELL: group, in
#   the directory property, in CMAKE_CXX_FLAGS (after a blank or a tab), in the configuration's flags, as the
#   compiler's argument;
# - the text there while the option is on no Debug line (another configuration's expression, `-fno-rtti -frtti`): left
#   out and said all the same -- no configure can weigh an expression's condition, and a check lost with a warning
#   stops no build;
# - another configuration's flags: read where the generator builds that configuration (multi-config), not read where
#   it builds one (the option is then on no line of the tree, and the check is asked for);
# - no plant: no warning, `-fsanitize=vptr` in both lists, in the unit's compile options and in the executable's link
#   options, and the unit compiles;
# - the control, a target given -fno-rtti AFTER it took the module's options, which no configure of the module can
#   read: the check is asked for and the unit does NOT compile, clang naming both options -- so "the unit compiles"
#   above is a verdict this compiler can refuse; with `-fno-sanitize=vptr` after it, the remedy, it compiles.
# The unit carries what the fixture expects of RTTI on its line and refuses to compile when the line says otherwise:
# a plant that did not land fails its case. The rule is clang's alone (GNU driver, no target of the MSVC ABI): under
# another compiler nothing is added, which one configure shows, and with -DREQUIRE_RULE=ON -- the sanitizer lane, whose
# compiler is clang -- another compiler is a failure.
#
#   cmake -DQB_CMAKE_MODULE_DIR=<qb>/cmake -DWORK_DIR=<scratch> -DGENERATOR=<generator> [-DMAKE_PROGRAM=..]
#         [-DCXX_COMPILER=.. [-DCXX_COMPILER_ARG1=..]] [-DTOOLCHAIN_FILE=..] [-DSYSROOT=..] [-DPLATFORM=..]
#         [-DTOOLSET=..] [-DREQUIRE_RULE=ON] -P check.cmake

cmake_minimum_required(VERSION 3.24)
foreach(_required QB_CMAKE_MODULE_DIR WORK_DIR GENERATOR)
    if(NOT ${_required})
        message(FATAL_ERROR "sanitize-vptr-rtti: ${_required} is required")
    endif()
endforeach()
set(_fixture "${CMAKE_CURRENT_LIST_DIR}/fixture")
set(_failures "")
set(_refusal "-fsanitize=vptr' not allowed with '-fno-rtti'") # clang's words, both options named
set(_warning "vptr check needs RTTI and is NOT asked for")     # the module's

# The C++ compiler as this build has it, its argument split off (CMAKE_CXX_COMPILER_ARG1), as a list.
set(_cxx_command "")
if(CXX_COMPILER)
    set(_cxx_command "${CXX_COMPILER}")
    if(NOT "${CXX_COMPILER_ARG1}" STREQUAL "")
        separate_arguments(_arg1 NATIVE_COMMAND "${CXX_COMPILER_ARG1}")
        list(APPEND _cxx_command ${_arg1})
    endif()
endif()

# Configure the fixture with PLANT=<plant> in the tree <tree>, given what this build has; <argument> is appended to the
# compiler's own arguments. A tree is configured afresh the first time and again for each plant after it: what a plant
# sets lives in variables and properties of one configure, and the module's compiler checks are asked once a tree.
function(_configure tree plant argument out_rc out_text)
    set(_build "${WORK_DIR}/${tree}")
    set(_args -S "${_fixture}" -B "${_build}" -G "${GENERATOR}" "-DQB_CMAKE_MODULE_DIR=${QB_CMAKE_MODULE_DIR}"
              "-DPLANT=${plant}" -DCMAKE_BUILD_TYPE=Debug)
    if(NOT EXISTS "${_build}/CMakeCache.txt")
        set(_cxx "${_cxx_command}")
        if(argument)
            if(NOT _cxx)
                message(FATAL_ERROR "sanitize-vptr-rtti: CXX_COMPILER is required for the compiler's argument")
            endif()
            list(APPEND _cxx "${argument}")
        endif()
        if(_cxx) # through an initial cache: a list is one -D argument nowhere else
            file(WRITE "${WORK_DIR}/${tree}-init.cmake" "set(CMAKE_CXX_COMPILER [==[${_cxx}]==] CACHE STRING \"\")\n")
            list(APPEND _args -C "${WORK_DIR}/${tree}-init.cmake")
        endif()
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
    endif()
    file(REMOVE "${_build}/verdict.txt")
    execute_process(COMMAND "${CMAKE_COMMAND}" ${_args} RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _out)
    set(${out_rc} "${_rc}" PARENT_SCOPE)
    set(${out_text} "${_out}" PARENT_SCOPE)
endfunction()

# Compile the fixture's unit in <tree>, Debug, with the line the last configure gave it.
function(_compile tree out_rc out_text)
    execute_process(COMMAND "${CMAKE_COMMAND}" --build "${WORK_DIR}/${tree}" --target vptr_unit --config Debug
                    RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _out)
    set(${out_rc} "${_rc}" PARENT_SCOPE)
    set(${out_text} "${_out}" PARENT_SCOPE)
endfunction()

# How many of the four places the last configure of <tree> wrote hold `-fsanitize=vptr` as a word (the module's compile
# and link lists, the unit's compile options, the executable's link options), and whether the generator is multi-config.
function(_verdict tree out_places out_multi)
    set(${out_places} "unread" PARENT_SCOPE)
    set(${out_multi} "" PARENT_SCOPE)
    if(NOT EXISTS "${WORK_DIR}/${tree}/verdict.txt")
        return()
    endif()
    file(STRINGS "${WORK_DIR}/${tree}/verdict.txt" _lines)
    set(_places 0)
    set(_read 0)
    foreach(_line IN LISTS _lines)
        if(_line MATCHES "^(compile|link|unit|app-link)=(.*)$")
            math(EXPR _read "${_read} + 1")
            if(CMAKE_MATCH_2 MATCHES " -fsanitize=vptr ")
                math(EXPR _places "${_places} + 1")
            endif()
        elseif(_line MATCHES "^multi=(.*)$")
            set(${out_multi} "${CMAKE_MATCH_1}" PARENT_SCOPE)
        endif()
    endforeach()
    if(_read EQUAL 4)
        set(${out_places} "${_places}" PARENT_SCOPE)
    endif()
endfunction()

# One case: configure <plant> in <tree>, then compile the unit. <asked> is whether the vptr check must be asked for
# (ON: in the four places and no warning; OFF: in none and the warning), <compiles> whether the unit must compile; when
# it must not, clang's refusal is the only reason taken.
function(_case tree plant argument asked compiles)
    _configure("${tree}" "${plant}" "${argument}" _rc _text)
    if(NOT _rc EQUAL 0)
        list(APPEND _failures "${plant}: the configure failed (exit ${_rc}):\n${_text}")
        set(_failures "${_failures}" PARENT_SCOPE)
        return()
    endif()
    _verdict("${tree}" _places _multi)
    string(REGEX REPLACE "[ \t\r\n]+" " " _flat "${_text}") # CMake folds a warning's lines where it likes
    string(FIND "${_flat}" "${_warning}" _warned)
    if(asked)
        if(NOT _places STREQUAL "4")
            list(APPEND _failures "${plant}: -fsanitize=vptr is in ${_places} of the 4 places a line takes it from")
        endif()
        if(NOT _warned EQUAL -1)
            list(APPEND _failures "${plant}: the configure warns that vptr is not asked for, and asks for it")
        endif()
    elseif(NOT _places STREQUAL "0")
        list(APPEND _failures "${plant}: -fsanitize=vptr is in ${_places} of the 4 places, beside a -fno-rtti the "
                              "module is to read -- a line clang refuses")
    elseif(_warned EQUAL -1)
        list(APPEND _failures "${plant}: the vptr check is left out and the configure does not say so")
    endif()
    _compile("${tree}" _build_rc _build_text)
    if(compiles)
        if(NOT _build_rc EQUAL 0)
            list(APPEND _failures "${plant}: the unit does not compile with its line (exit ${_build_rc}):\n${_build_text}")
        endif()
    else()
        string(FIND "${_build_text}" "${_refusal}" _refused)
        if(_build_rc EQUAL 0 OR _refused EQUAL -1)
            list(APPEND _failures "${plant}: the unit was to be refused by clang, both options named, and its build "
                                  "exit ${_build_rc}:\n${_build_text}")
        endif()
    endif()
    message("sanitize-vptr-rtti: ${plant} -- vptr in ${_places} of 4 places, the unit's build exit ${_build_rc}")
    set(_failures "${_failures}" PARENT_SCOPE)
endfunction()

# No plant first: the compiler's kind, and under clang the rule's positive side.
_configure(shared none "" _rc _text)
if(NOT EXISTS "${WORK_DIR}/shared/kind.txt")
    message(FATAL_ERROR "sanitize-vptr-rtti: FAIL\n  the fixture's first configure wrote no compiler kind (exit "
                        "${_rc}):\n${_text}")
endif()
file(STRINGS "${WORK_DIR}/shared/kind.txt" _kind LIMIT_COUNT 1)
if(NOT _kind MATCHES "^(Clang|AppleClang)\\|(GNU|)\\|$")
    # Not clang's GNU driver for its own ABI: the rule adds nothing, and where the configure went through it shows it.
    _verdict(shared _places _multi)
    if(REQUIRE_RULE)
        message(FATAL_ERROR "sanitize-vptr-rtti: FAIL\n  REQUIRE_RULE is set and the compiler is '${_kind}', not clang's "
                            "GNU driver: the rule this lane holds is not exercised")
    endif()
    if(_rc EQUAL 0 AND NOT _places STREQUAL "0")
        message(FATAL_ERROR "sanitize-vptr-rtti: FAIL\n  the compiler is '${_kind}' and -fsanitize=vptr is in ${_places} "
                            "of 4 places: the rule is clang's alone")
    endif()
    message("sanitize-vptr-rtti: OK -- the compiler is '${_kind}', not clang's GNU driver: nothing is added (configure "
            "exit ${_rc}, -fsanitize=vptr in ${_places} place(s)); the rule's cases run under clang")
    return()
endif()

_verdict(shared _places _multi)
_case(shared none "" ON ON)
foreach(_plant IN ITEMS options-word options-list genex-language genex-nested genex-config genex-other-config
                        genex-beside genex-if shell-group directory-property flags flags-tab flags-config
                        flags-then-rtti)
    _case(shared "${_plant}" "" OFF ON)
endforeach()
if(_multi)
    _case(shared flags-other-config "" OFF ON) # the generator builds Release too, and its line carries the option
else()
    _case(shared flags-other-config "" ON ON)  # on no line of this tree
endif()
if(_cxx_command)
    _case(argument compiler-argument "-fno-rtti" OFF ON)
else()
    message("sanitize-vptr-rtti: compiler-argument -- not run, no CXX_COMPILER given")
endif()
_case(shared later-target "" ON OFF)
_case(shared later-target-remedy "" ON ON)

if(_failures)
    list(JOIN _failures "\n  " _failures)
    message(FATAL_ERROR "sanitize-vptr-rtti: FAIL\n  ${_failures}")
endif()
message("sanitize-vptr-rtti: OK -- no -fsanitize=vptr beside a -fno-rtti the configure can read, the check asked for "
        "by name everywhere else, and a line clang refuses told from one it takes")
