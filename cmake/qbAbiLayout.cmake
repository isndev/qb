# qbAbiLayout.cmake -- the compiled layout oracle of the build-mode macros (Huly QB-1284).
#
# Included from qbFunctions.cmake, last, beside qbRuntimeDlls.cmake, qbSymbolPrefix.cmake and qbBuildContract.cmake:
# appending keeps every line of qbFunctions.cmake that the docs cite where it was.
#
# A header must not change a record's layout with a build-mode macro (NDEBUG, _DEBUG, DEBUG): a library built in one
# mode and a consumer in another then disagree on every object between them. scripts/check-abi-layout-modes.py compiles
# ONE translation unit of a library's headers in each mode with clang's dump of every complete record's layout, and
# compares the layouts record by record -- after a planted positive control that must come out exactly. It is the
# completeness authority for record layouts; scripts/check-abi-macro-split.py, the reader of the headers' text, is the
# early warning (its docstring and the script's say what each sees).
#
#   qb_add_abi_layout_test(MODULE <module> NAME <name> TARGET <target> FLOOR <n>
#                          [HEADERS <header>...] [INCLUDE_ROOT <dir> TREES <subdirectory>...] [EXCLUDE <regex>...]
#                          [NAMESPACES <namespace>...] [KNOWN_FAILING <mode>=<reason>...] [LABELS <label>...]
#                          [SELF_TEST])
#
# The entry is <module>-test-unit-<name>. The TU includes HEADERS (as `#include <header>`, in order), then every .h and
# .hpp under INCLUDE_ROOT/<subdirectory> of each of TREES, sorted, less those an EXCLUDE regex matches in the path
# relative to INCLUDE_ROOT -- an EXCLUDE that matches nothing fails the entry. Its flags are TARGET's own, read when the
# build is generated: the include directories (as -I, in the target's order), the compile definitions and options
# (transitively, from what it links), the standard, CMAKE_CXX_FLAGS and the toolchain's target, sysroot and Apple
# architectures; the script itself sets each mode's macros. FLOOR is the number of records of the project's namespaces
# (NAMESPACES, default qb -- the namespace of qb and of every qbm module) the compare must reach in every mode: under
# it, the entry fails. KNOWN_FAILING declares a mode the headers do not compile in, with the reason: the entry
# requires it to fail, prints the reason at every run, and fails the day it compiles. A qbm module calls it for its
# own headers with its own target -- qb_add_abi_layout_test(MODULE qbm-http NAME abi-layout-modes TARGET qbm-http
# INCLUDE_ROOT <its src> TREES qbm/http FLOOR <n>) -- once qb is configured (this file is qb's source tree's, never
# installed). SELF_TEST registers <module>-test-unit-<name>-refusals beside it: the script's --self-test, its refusals on
# planted cases (a missing compiler, a mode that does not compile, a floor not met, an exclusion that excludes nothing, a
# declared failing mode either way, a compiler that dumps nothing, one blind to the macros, under which the control must
# fail; and the flags a target may carry, a -DNDEBUG and a warning made an error) with the same compiler and flags --
# qb's call has it.
#
# Where it cannot run, the entry is registered all the same and SKIPS, saying why: a compiler that is not clang with
# the GNU driver (GCC, MSVC, clang-cl: their layouts are not dumped by this option, or are dumped in another format),
# no Python 3.9. A clang that does not take -Xclang -fdump-record-layouts-complete makes the script exit 77, a skip too.
# PROCESSORS 4: the script runs its four modes at once.

function(qb_add_abi_layout_test)
    cmake_parse_arguments(PARSE_ARGV 0 AL "SELF_TEST" "MODULE;NAME;TARGET;FLOOR;INCLUDE_ROOT"
                          "HEADERS;TREES;EXCLUDE;NAMESPACES;KNOWN_FAILING;LABELS")
    if(DEFINED AL_UNPARSED_ARGUMENTS)
        qb_error_message("qb_add_abi_layout_test: arguments that follow no keyword: '${AL_UNPARSED_ARGUMENTS}'")
    endif()
    foreach(_al_required MODULE NAME TARGET FLOOR)
        if(NOT DEFINED AL_${_al_required} OR "${AL_${_al_required}}" STREQUAL "")
            qb_error_message("qb_add_abi_layout_test: ${_al_required} is required, with a value")
        endif()
    endforeach()
    if(NOT AL_HEADERS AND NOT AL_TREES)
        qb_error_message("qb_add_abi_layout_test: give HEADERS or TREES, the TU has nothing to include")
    endif()
    if(AL_TREES AND NOT AL_INCLUDE_ROOT)
        qb_error_message("qb_add_abi_layout_test: TREES needs INCLUDE_ROOT")
    endif()
    if(NOT AL_FLOOR MATCHES "^[1-9][0-9]*$")
        qb_error_message("qb_add_abi_layout_test: FLOOR must be a positive number, not '${AL_FLOOR}'")
    endif()
    if(NOT TARGET ${AL_TARGET})
        qb_error_message("qb_add_abi_layout_test: no target '${AL_TARGET}'")
    endif()
    if(NOT QB_BUILD_TESTS)
        return()
    endif()

    set(_al_test ${AL_MODULE}-test-unit-${AL_NAME})
    set(_al_labels tier:unit module:${AL_MODULE} ${AL_LABELS})
    set(_al_skip "")
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "^(Apple)?Clang$")
        set(_al_skip "the compiler is ${CMAKE_CXX_COMPILER_ID}: the layouts are dumped by clang's -fdump-record-layouts-complete")
    elseif(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        set(_al_skip "the compiler is clang-cl: its record layouts are the Microsoft ABI's, dumped in another format, and _DEBUG selects its standard library's own")
    else()
        find_package(Python3 3.9 COMPONENTS Interpreter QUIET)
        if(NOT Python3_Interpreter_FOUND)
            set(_al_skip "no Python 3.9 or later was found to run scripts/check-abi-layout-modes.py")
        endif()
    endif()
    set(_al_tests ${_al_test})
    if(AL_SELF_TEST)
        list(APPEND _al_tests ${_al_test}-refusals)
    endif()
    if(_al_skip)
        qb_status_message("${_al_test} skips: ${_al_skip}")
        foreach(_al_each IN LISTS _al_tests)
            add_test(NAME ${_al_each} COMMAND "${CMAKE_COMMAND}" -E echo "${_al_each}: SKIPPED -- ${_al_skip}")
            set_tests_properties(${_al_each} PROPERTIES LABELS "${_al_labels}" SKIP_REGULAR_EXPRESSION "${_al_each}: SKIPPED")
        endforeach()
        return()
    endif()

    # The target's flags, one argument a line, for each configuration.
    set(_al_dir "${CMAKE_CURRENT_BINARY_DIR}/${_al_test}")
    set(_al_inc "$<TARGET_PROPERTY:${AL_TARGET},INCLUDE_DIRECTORIES>")
    # Less the compiler's own directories, as CMake leaves them off a compile line: one written -I is searched before
    # the standard library's C++ headers, whose #include_next then finds nothing.
    set(_al_implicit "")
    foreach(_al_implicit_dir IN LISTS CMAKE_CXX_IMPLICIT_INCLUDE_DIRECTORIES)
        string(REGEX REPLACE "([][+.*?()^$|\\{}])" "\\\\\\1" _al_implicit_dir "${_al_implicit_dir}")
        list(APPEND _al_implicit "${_al_implicit_dir}")
    endforeach()
    if(_al_implicit)
        list(JOIN _al_implicit "|" _al_implicit)
        set(_al_inc "$<FILTER:${_al_inc},EXCLUDE,^(${_al_implicit})/?$>")
    endif()
    set(_al_def "$<TARGET_PROPERTY:${AL_TARGET},COMPILE_DEFINITIONS>")
    set(_al_opt "$<TARGET_PROPERTY:${AL_TARGET},COMPILE_OPTIONS>")
    set(_al_std "$<TARGET_PROPERTY:${AL_TARGET},CXX_STANDARD>")
    set(_al_ext "$<TARGET_PROPERTY:${AL_TARGET},CXX_EXTENSIONS>")
    set(_al_toolchain "")
    if(CMAKE_CXX_FLAGS)
        separate_arguments(_al_cxx_flags NATIVE_COMMAND "${CMAKE_CXX_FLAGS}")
        list(APPEND _al_toolchain ${_al_cxx_flags})
    endif()
    if(CMAKE_CXX_COMPILER_TARGET)
        list(APPEND _al_toolchain "--target=${CMAKE_CXX_COMPILER_TARGET}")
    endif()
    if(CMAKE_SYSROOT)
        list(APPEND _al_toolchain "--sysroot=${CMAKE_SYSROOT}")
    endif()
    if(APPLE AND CMAKE_OSX_SYSROOT)
        list(APPEND _al_toolchain -isysroot "${CMAKE_OSX_SYSROOT}")
    endif()
    if(APPLE)
        foreach(_al_arch IN LISTS CMAKE_OSX_ARCHITECTURES)
            list(APPEND _al_toolchain -arch ${_al_arch})
        endforeach()
    endif()
    list(JOIN _al_toolchain "\n" _al_toolchain)
    file(GENERATE OUTPUT "${_al_dir}/flags-$<CONFIG>.txt" CONTENT
         "$<$<BOOL:${_al_inc}>:-I$<JOIN:${_al_inc},\n-I>\n>$<$<BOOL:${_al_def}>:-D$<JOIN:${_al_def},\n-D>\n>$<$<BOOL:${_al_opt}>:$<JOIN:${_al_opt},\n>\n>-std=$<IF:$<BOOL:${_al_ext}>,gnu++,c++>$<IF:$<BOOL:${_al_std}>,${_al_std},${QB_CXX_STANDARD}>\n${_al_toolchain}\n"
         TARGET ${AL_TARGET})

    set(_al_args --compiler "${CMAKE_CXX_COMPILER}" --flags-file "${_al_dir}/flags-$<CONFIG>.txt" --floor ${AL_FLOOR})
    if(AL_INCLUDE_ROOT)
        list(APPEND _al_args --include-root "${AL_INCLUDE_ROOT}")
    endif()
    foreach(_al_kind HEADERS:header TREES:tree EXCLUDE:exclude NAMESPACES:namespace KNOWN_FAILING:known-failing)
        string(REPLACE ":" ";" _al_kind "${_al_kind}")
        list(GET _al_kind 0 _al_key)
        list(GET _al_kind 1 _al_option)
        foreach(_al_value IN LISTS AL_${_al_key})
            list(APPEND _al_args --${_al_option} "${_al_value}")
        endforeach()
    endforeach()
    set(_al_script "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../scripts/check-abi-layout-modes.py")
    add_test(NAME ${_al_test} COMMAND "${Python3_EXECUTABLE}" -I "${_al_script}" ${_al_args})
    if(AL_SELF_TEST)
        add_test(NAME ${_al_test}-refusals
                 COMMAND "${Python3_EXECUTABLE}" -I "${_al_script}" --self-test --compiler "${CMAKE_CXX_COMPILER}"
                         --flags-file "${_al_dir}/flags-$<CONFIG>.txt")
    endif()
    set_tests_properties(${_al_tests} PROPERTIES LABELS "${_al_labels}" TIMEOUT 120 PROCESSORS 4 SKIP_RETURN_CODE 77)
endfunction()
