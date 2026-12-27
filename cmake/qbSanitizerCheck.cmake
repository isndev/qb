# qbSanitizerCheck.cmake -- what the compiler answers to QB_SANITIZE, said at configure (Huly QB-1284).
#
# Included by qbCompiler.cmake under g++ and clang, where QB_SANITIZE goes to the compiler as it is written, in
# QB_SANITIZE_COMPILE_OPTS. A value the compiler refuses -- a name it does not know, a sanitizer it has not for the
# target (`leak` and `memory` with Apple's clang, `memory` with g++), two that exclude each other, a list with a space in
# it -- stops every unit of the build. This module asks beforehand and warns, with the value and the compiler's own
# words. It takes nothing back and stops nothing: every unit of qb is given the value as it is written, and the build
# judges. A no here is an answer about one empty program, not about qb's units: a sanitizer may want another option
# beside it (clang's `cfi` -flto, `pointer-compare` -fsanitize=address), and a project may give that option where no
# configure of qb sees it, to qb's targets once qb is added.
#
# The question is a separate configure and build of an empty program under the tree's toolchain file, target, sysroot and
# CMAKE_CXX_FLAGS, with what a unit of qb has on its line besides: CMAKE_CXX_FLAGS_<CONFIG>, what CMake adds for a
# visibility preset and for interprocedural optimization, the options of qb's directory (a project's
# add_compile_options()), qb's own for the configuration, then the sanitizers. The options go to that program as they go
# to a target, in its own project so that no target or cache entry belongs to the caller. A tree with no
# build type is asked with none; one with several configurations, in each until one takes the value. No program is
# linked: a tree that links none (bare metal, a cross toolchain with no runtime) is asked the same, and a sanitizer
# whose runtime is not installed is the linker's to say. Nothing is kept from one configure to the next: the answer
# belongs to a compiler, an SDK and flags that can change under the same name, and the project builds only an object.
#
# A missing input may be relative to the real build. One exception is a bare word of QB_SANITIZE itself, such
# as the second word of "undefined;address": the driver treats it as an input file. Keep its actual diagnosis.
function(_qb_missing_input diagnostic result)
    foreach(_arg IN LISTS QB_SANITIZE_COMPILE_OPTS)
        if(NOT _arg MATCHES "^-" AND NOT EXISTS "${CMAKE_BINARY_DIR}/${_arg}")
            string(FIND "${diagnostic}" "${_arg}" _found)
            if(NOT _found EQUAL -1)
                set(${result} FALSE PARENT_SCOPE)
                return()
            endif()
        endif()
    endforeach()
    set(${result} TRUE PARENT_SCOPE)
endfunction()

# Use a separate process even for configuration. A failed generation must not stop the caller. In particular,
# try_compile at the project's floor stores its answer in the caller's cache.
# Each of the two steps takes under a second on a quiet machine, and has gone past thirty on one whose every core is busy:
# the bound stands far above, for what hangs and not for what is slow (Huly QB-1366).
function(_qb_compile_unit config options)
    set(_seconds 180)
    while(TRUE)
        string(RANDOM LENGTH 16 _id)
        set(_scratch "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/qb-sanitizers-${_id}")
        if(NOT EXISTS "${_scratch}" AND NOT IS_SYMLINK "${_scratch}")
            break()
        endif()
    endwhile()
    set(_platform "")
    if(_multi_config)
        list(APPEND _platform "-DCMAKE_CONFIGURATION_TYPES=${config}")
    endif()
    foreach(_var IN ITEMS CMAKE_MAKE_PROGRAM CMAKE_TOOLCHAIN_FILE CMAKE_CXX_COMPILER CMAKE_CXX_COMPILER_ARG1
                          CMAKE_CXX_COMPILER_TARGET CMAKE_CXX_COMPILER_EXTERNAL_TOOLCHAIN CMAKE_SYSROOT
                          CMAKE_SYSROOT_COMPILE CMAKE_OSX_ARCHITECTURES CMAKE_OSX_SYSROOT CMAKE_OSX_DEPLOYMENT_TARGET
                          CMAKE_CXX_STANDARD CMAKE_CXX_STANDARD_REQUIRED CMAKE_CXX_EXTENSIONS
                          ${CMAKE_TRY_COMPILE_PLATFORM_VARIABLES})
        if(DEFINED ${_var})
            string(REPLACE ";" "\;" _value "${${_var}}")
            list(APPEND _platform "-D${_var}=${_value}")
        endif()
    endforeach()
    string(TOUPPER "${config}" _upper)
    execute_process(COMMAND "${CMAKE_COMMAND}" -S "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/sanitizer" -B "${_scratch}"
                            -G "${CMAKE_GENERATOR}" ${_platform} "-DCMAKE_BUILD_TYPE=${config}" "-DCONFIG=${config}"
                            "-DFLAGS=${CMAKE_CXX_FLAGS}" "-DCONFIG_FLAGS=${CMAKE_CXX_FLAGS_${_upper}}" "-DOPTIONS=${options}"
                    RESULT_VARIABLE _rc OUTPUT_VARIABLE _printed ERROR_VARIABLE _printed TIMEOUT ${_seconds})
    if(_rc STREQUAL "0")
        execute_process(COMMAND "${CMAKE_COMMAND}" --build "${_scratch}" --config "${config}" --target unit
                        RESULT_VARIABLE _rc OUTPUT_VARIABLE _printed ERROR_VARIABLE _printed TIMEOUT ${_seconds})
    endif()
    set(_answer UNAVAILABLE)
    set(_why "")
    if(_rc STREQUAL "0")
        set(_answer COMPILES)
    elseif(EXISTS "${_scratch}/compiler.txt")
        file(READ "${_scratch}/compiler.txt" _printed)
        string(REGEX MATCH "[^\n]*[Ee]rror:[^\n]*" _why "${_printed}")
        # A generator error cannot supply this file. Signals, missing inputs and filesystem failures are
        # inconclusive even when the compiler itself printed an error.
        string(TOLOWER "${_why}" _lower)
        set(_missing FALSE)
        if(_lower MATCHES "no such file|file not found|cannot find")
            _qb_missing_input("${_why}" _missing)
        endif()
        if(_printed MATCHES "^[1-9][0-9]*\n" AND NOT _why STREQUAL "" AND NOT _missing
           AND NOT _lower MATCHES "permission denied|no space left|cannot open|unable to open|internal compiler error")
            set(_answer REFUSED)
        endif()
    endif()
    if(_answer STREQUAL "UNAVAILABLE" AND _why STREQUAL "")
        # Keep the actual failure, even when there was no compiler diagnostic.
        string(STRIP "${_printed}" _why)
        if(_rc MATCHES "timeout")
            set(_why "the probe did not end in ${_seconds} s: ${_why}")
        else()
            set(_why "probe exited with ${_rc}: ${_why}")
        endif()
    endif()
    file(REMOVE_RECURSE "${_scratch}")
    set(_answer "${_answer}" PARENT_SCOPE)
    set(_why "${_why}" PARENT_SCOPE)
endfunction()

function(_qb_ask_for_sanitizers)
    set(_unread "")
    get_directory_property(_given COMPILE_OPTIONS)
    string(GENEX_STRIP "${_given}" _directory) # whole expressions: one may hold a semicolon
    if(NOT "${_directory}" STREQUAL "${_given}")
        list(APPEND _unread "the generator expressions among the options of qb's directory")
    endif()
    get_directory_property(_libraries LINK_LIBRARIES)
    if(NOT "${_libraries}" STREQUAL "")
        list(JOIN _libraries ", " _libraries)
        list(APPEND _unread "what link_libraries() gives qb's targets (${_libraries})")
    endif()
    list(JOIN _unread " and " _unread)
    set(_scope "Excludes add_definitions(), compiler launchers and options added later. The build judges.")
    if(QB_SANITIZE MATCHES "\\$<")
        qb_status_message("Sanitizers: the compiler was not asked for a generator expression in QB_SANITIZE. ${_scope}")
        return()
    endif()
    if(NOT _unread STREQUAL "")
        set(_scope "The compiler was asked without ${_unread}. ${_scope}")
    endif()

    get_property(_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    set(_configs "${CMAKE_BUILD_TYPE}")
    if(_multi_config)
        set(_configs "${CMAKE_CONFIGURATION_TYPES}")
    endif()
    if("${_configs}" STREQUAL "")
        set(_configs "-") # a tree with no build type: no flags of a configuration on its lines
    endif()
    set(_words "")
    set(_unavailable FALSE)
    foreach(_config IN LISTS _configs)
        string(REGEX REPLACE "^-$" "" _type "${_config}")
        string(TOUPPER "${_type}" _upper)
        set(_line "${_directory}")
        set(_ipo "${CMAKE_INTERPROCEDURAL_OPTIMIZATION}")
        if(DEFINED CMAKE_INTERPROCEDURAL_OPTIMIZATION_${_upper})
            set(_ipo "${CMAKE_INTERPROCEDURAL_OPTIMIZATION_${_upper}}")
        endif()
        if(_ipo)
            list(APPEND _line ${CMAKE_CXX_COMPILE_OPTIONS_IPO})
        endif()
        if(CMAKE_CXX_VISIBILITY_PRESET)
            list(APPEND _line "${CMAKE_CXX_COMPILE_OPTIONS_VISIBILITY}${CMAKE_CXX_VISIBILITY_PRESET}")
        endif()
        list(APPEND _line ${QB_CXX_FLAGS_BASE} ${QB_CXX_FLAGS_${_upper}} ${QB_SANITIZE_COMPILE_OPTS}
                          -fdiagnostics-color=never) # the words are printed below
        _qb_compile_unit("${_type}" "${_line}")
        if(_type STREQUAL "")
            set(_type "no build type")
        endif()
        if(_answer STREQUAL "COMPILES")
            qb_status_message("Sanitizers: flags compile for the probe (${_type}). ${_scope}")
            return()
        elseif(_answer STREQUAL "UNAVAILABLE")
            set(_unavailable TRUE)
            qb_status_message("Sanitizers: could not ask about QB_SANITIZE='${QB_SANITIZE}' (${_type}). ${_why}. ${_scope}")
        elseif(_words STREQUAL "")
            set(_words "${_why}")
        endif()
    endforeach()
    if(_unavailable)
        return()
    endif()

    list(JOIN QB_SANITIZE_COMPILE_OPTS " " _options)
    message(WARNING
            "[qb] QB_SANITIZE='${QB_SANITIZE}': ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} does not compile "
            "an empty program with\n    ${_options}\nalongside the other flags tested, and says:\n    ${_words}\n"
            "${_scope} The value goes to every unit of qb as it is written. QB_SANITIZE is one "
            "list, its names separated by commas alone, of sanitizers the compiler has for its target, as in "
            "address,undefined; an option that one of them wants beside it goes in CMAKE_CXX_FLAGS, or to the directory "
            "that adds qb by add_compile_options().")
endfunction()

_qb_ask_for_sanitizers()
qb_status_message("Sanitizers enabled: ${QB_SANITIZE}")
