# qbAbiLayout.cmake -- the compiled layout oracle of the build-mode macros (Huly QB-1284).
#
# Included from qbFunctions.cmake, last, beside qbRuntimeDlls.cmake, qbSymbolPrefix.cmake and qbBuildContract.cmake:
# appending keeps every line of qbFunctions.cmake that the docs cite where it was.
#
# A header must not change a record's layout with a build-mode macro (NDEBUG, _DEBUG, DEBUG): a library built in one
# mode and a consumer in another then disagree on every object between them. scripts/check-abi-layout-modes.py compiles
# ONE translation unit of a library's headers in five modes (-DNDEBUG, none, -D_DEBUG, -DDEBUG, -D_DEBUG -DDEBUG) with
# clang's dump of every complete record's layout, canonical types, and probes of the enumerations the records' members
# hold (through decltype of the member), and compares the layouts record by record -- after a planted positive control
# that must come out exactly. Every record present in every mode that differs is a finding, whoever owns it; a record
# of a project namespace that exists in some modes only is one too, but for a template specialization only some modes
# instantiate with one layout in all -- not one a mode selects. It is the completeness authority for record layouts;
# scripts/check-abi-macro-split.py, the reader of qb's own headers' text (not the vendored ones), is the early warning.
# A vtable is NOT compared: clang lays one out only for code generation, none under -fsyntax-only, and a virtual
# function added to a class that already has a vtable moves no byte of its record -- the text reader's rule 5 guards it
# in qb's own headers (the script's docstring says what it does not see).
#
#   qb_add_abi_layout_test(MODULE <module> NAME <name> TARGET <target> FLOOR <n>
#                          [HEADERS <header>...] [INCLUDE_ROOT <dir> TREES <subdirectory>...] [EXCLUDE <regex>...]
#                          [NAMESPACES <namespace>...] [LABELS <label>...] [SELF_TEST])
#
# The entry is <module>-test-unit-<name>. The TU includes HEADERS (as `#include <header>`, in order), then every .h and
# .hpp under INCLUDE_ROOT/<subdirectory> of each of TREES, sorted, less those an EXCLUDE regex matches in the path
# relative to INCLUDE_ROOT -- an EXCLUDE that matches nothing fails the entry. Its flags are TARGET's own, read when the
# build is generated (the list below, in the body); the script itself sets each mode's macros, after them. FLOOR is
# the number of records of the project's namespaces (NAMESPACES, default qb -- the namespace of qb and of every qbm
# module; qb's own call adds the vendored nanolog, ska and uuids) the compare must reach in every mode: under it, the
# entry fails, and so does a mode the headers do not compile in. A qbm module calls it for its own headers with its own
# target and qb's namespaces, whose vendored records its headers reach too -- qb_add_abi_layout_test(MODULE qbm-http
# NAME abi-layout-modes TARGET qbm-http INCLUDE_ROOT <its src> TREES qbm/http NAMESPACES qb nanolog ska uuids FLOOR
# <n>) -- once qb is configured (this file is qb's source tree's, never installed). SELF_TEST registers
# <module>-test-unit-<name>-refusals beside it: the script's --self-test, its refusals on planted cases (a missing
# compiler, a mode that does not compile, a floor not met, an exclusion that excludes nothing, an enumeration no probe
# reaches, a header entered by two spellings of its path, a compiler that dumps nothing, one blind to the macros, under
# which the control must fail; the flags a target may carry, a -DNDEBUG and a warning made an error; on macOS two
# architectures) with the same compiler and flags -- qb's call has it.
#
# Where it cannot run, the entry is registered all the same and SKIPS, saying why: a compiler that is not clang (GCC,
# MSVC), a compiler on the Microsoft ABI -- clang-cl, or clang++ on an MSVC target, by CMAKE_CXX_SIMULATE_ID: their
# layouts are dumped in another format, and _DEBUG selects MSVC's standard library's own layouts --, no Python 3.9. A
# clang that does not take -Xclang -fdump-record-layouts-complete makes the script exit 77, a skip too. PROCESSORS 5:
# the script runs its five modes at once; TIMEOUT 300: two compiles a mode, once per architecture.

function(qb_add_abi_layout_test)
    cmake_parse_arguments(PARSE_ARGV 0 AL "SELF_TEST" "MODULE;NAME;TARGET;FLOOR;INCLUDE_ROOT"
                          "HEADERS;TREES;EXCLUDE;NAMESPACES;LABELS")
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
    elseif(MSVC OR CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC")
        # By the ABI, not the driver: clang-cl, and clang++ with the GNU driver on an MSVC target, both lay records out
        # by the Microsoft ABI -- dumped in another format -- over MSVC's standard library, whose layouts _DEBUG selects.
        set(_al_skip "the compiler targets the Microsoft ABI (${CMAKE_CXX_COMPILER_ID}, simulating ${CMAKE_CXX_SIMULATE_ID}): its records are laid out and dumped otherwise, and _DEBUG selects its standard library's own layouts")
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
    # The standard as CMake writes it for this compiler (c++2b on a clang older than 17), the target's extensions as
    # CMake defaults them (on, unless CMAKE_CXX_EXTENSIONS or the property says otherwise).
    get_target_property(_al_std ${AL_TARGET} CXX_STANDARD)
    if(NOT _al_std)
        set(_al_std ${QB_CXX_STANDARD})
    endif()
    get_target_property(_al_ext ${AL_TARGET} CXX_EXTENSIONS)
    if(_al_ext STREQUAL "_al_ext-NOTFOUND")
        if(DEFINED CMAKE_CXX_EXTENSIONS)
            set(_al_ext ${CMAKE_CXX_EXTENSIONS})
        else()
            set(_al_ext ON)
        endif()
    endif()
    if(_al_ext)
        set(_al_std_option "${CMAKE_CXX${_al_std}_EXTENSION_COMPILE_OPTION}")
    else()
        set(_al_std_option "${CMAKE_CXX${_al_std}_STANDARD_COMPILE_OPTION}")
    endif()
    if(NOT _al_std_option)
        set(_al_std_option "-std=$<IF:$<BOOL:${_al_ext}>,gnu++,c++>${_al_std}")
    endif()
    # What the compiler is given on every line of this build: CMAKE_CXX_COMPILER_ARG1, CMAKE_CXX_FLAGS, the flags of
    # the configuration (per $<CONFIG>), the toolchain's target, its GCC toolchain, sysroot, standard include
    # directories, and on Apple the deployment target, the SDK and every architecture (the script runs once per
    # architecture). NOT carried: the SYSTEM-ness of an include directory (each is written -I, in the target's order),
    # an SDK given by its name that CMake has not resolved to a path, CMAKE_<LANG>_COMPILER_LAUNCHER, and anything a
    # generator adds of its own. A flag of the configuration has its `,` `>` and `;` escaped for the expression.
    set(_al_toolchain "")
    foreach(_al_flags IN ITEMS CMAKE_CXX_COMPILER_ARG1 CMAKE_CXX_FLAGS)
        if(${_al_flags})
            separate_arguments(_al_split NATIVE_COMMAND "${${_al_flags}}")
            list(APPEND _al_toolchain ${_al_split})
        endif()
    endforeach()
    if(CMAKE_CXX_COMPILER_TARGET)
        list(APPEND _al_toolchain "--target=${CMAKE_CXX_COMPILER_TARGET}")
    endif()
    if(CMAKE_CXX_COMPILER_EXTERNAL_TOOLCHAIN)
        list(APPEND _al_toolchain "--gcc-toolchain=${CMAKE_CXX_COMPILER_EXTERNAL_TOOLCHAIN}")
    endif()
    if(CMAKE_SYSROOT)
        list(APPEND _al_toolchain "--sysroot=${CMAKE_SYSROOT}")
    endif()
    foreach(_al_std_inc IN LISTS CMAKE_CXX_STANDARD_INCLUDE_DIRECTORIES)
        list(APPEND _al_toolchain -isystem "${_al_std_inc}")
    endforeach()
    if(APPLE)
        if(CMAKE_OSX_DEPLOYMENT_TARGET AND CMAKE_CXX_OSX_DEPLOYMENT_TARGET_FLAG)
            list(APPEND _al_toolchain "${CMAKE_CXX_OSX_DEPLOYMENT_TARGET_FLAG}${CMAKE_OSX_DEPLOYMENT_TARGET}")
        endif()
        if(IS_ABSOLUTE "${CMAKE_OSX_SYSROOT}") # as CMake writes it: only when the build names one
            list(APPEND _al_toolchain -isysroot "${CMAKE_OSX_SYSROOT}")
        elseif(CMAKE_OSX_SYSROOT AND IS_ABSOLUTE "${_CMAKE_OSX_SYSROOT_PATH}")
            list(APPEND _al_toolchain -isysroot "${_CMAKE_OSX_SYSROOT_PATH}")
        endif()
        foreach(_al_arch IN LISTS CMAKE_OSX_ARCHITECTURES)
            list(APPEND _al_toolchain -arch ${_al_arch})
        endforeach()
    endif()
    list(JOIN _al_toolchain "\n" _al_toolchain)
    set(_al_configs ${CMAKE_CONFIGURATION_TYPES} ${CMAKE_BUILD_TYPE} Debug Release RelWithDebInfo MinSizeRel)
    list(REMOVE_DUPLICATES _al_configs)
    set(_al_config_flags "")
    foreach(_al_config IN LISTS _al_configs)
        string(TOUPPER "${_al_config}" _al_config_upper)
        if(CMAKE_CXX_FLAGS_${_al_config_upper})
            separate_arguments(_al_split NATIVE_COMMAND "${CMAKE_CXX_FLAGS_${_al_config_upper}}")
            list(JOIN _al_split "\n" _al_split)
            string(REPLACE ">" "$<ANGLE-R>" _al_split "${_al_split}")
            string(REPLACE "," "$<COMMA>" _al_split "${_al_split}")
            string(REPLACE ";" "$<SEMICOLON>" _al_split "${_al_split}")
            string(APPEND _al_config_flags "$<$<CONFIG:${_al_config}>:${_al_split}\n>")
        endif()
    endforeach()
    # One file per configuration and per language: file(GENERATE) evaluates once per enabled language (C is, for the
    # loop), and a target whose options carry $<COMPILE_LANGUAGE:CXX> would write one file twice, differently.
    file(GENERATE OUTPUT "${_al_dir}/flags-$<CONFIG>-$<COMPILE_LANGUAGE>.txt" CONTENT
         "$<$<BOOL:${_al_inc}>:-I$<JOIN:${_al_inc},\n-I>\n>$<$<BOOL:${_al_def}>:-D$<JOIN:${_al_def},\n-D>\n>${_al_config_flags}$<$<BOOL:${_al_opt}>:$<JOIN:${_al_opt},\n>\n>${_al_std_option}\n${_al_toolchain}\n"
         TARGET ${AL_TARGET})
    set(_al_flags_file "${_al_dir}/flags-$<CONFIG>-CXX.txt")

    set(_al_args --compiler "${CMAKE_CXX_COMPILER}" --flags-file "${_al_flags_file}" --floor ${AL_FLOOR})
    if(AL_INCLUDE_ROOT)
        list(APPEND _al_args --include-root "${AL_INCLUDE_ROOT}")
    endif()
    foreach(_al_kind HEADERS:header TREES:tree EXCLUDE:exclude NAMESPACES:namespace)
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
                         --flags-file "${_al_flags_file}")
    endif()
    set_tests_properties(${_al_tests} PROPERTIES LABELS "${_al_labels}" TIMEOUT 300 PROCESSORS 5 SKIP_RETURN_CODE 77)
endfunction()
