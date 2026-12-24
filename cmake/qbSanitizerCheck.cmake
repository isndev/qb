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
# The question is one try_compile of an empty program, so under the tree's toolchain file, target, sysroot and
# CMAKE_CXX_FLAGS, with what a unit of qb has on its line besides: CMAKE_CXX_FLAGS_<CONFIG>, what CMake adds for a
# visibility preset and for interprocedural optimization, the options of qb's directory (a project's
# add_compile_options()), qb's own for the configuration, then the sanitizers. The options go to that program as they go
# to a target, by the usage requirements of an imported library: CMake does the quoting, here as there. A tree with no
# build type is asked with none; one with several configurations, in each until one takes the value. No program is
# linked: a tree that links none (bare metal, a cross toolchain with no runtime) is asked the same, and a sanitizer
# whose runtime is not installed is the linker's to say. Nothing is kept from one configure to the next: the answer
# belongs to a compiler, an SDK and flags that can change under the same name, and asking costs one compile.
#
# Not asked, and said in one line: a generator expression in QB_SANITIZE or among the directory's options, and what the
# libraries of link_libraries() give. An option of add_definitions() is not shown to this module by CMake.

function(_qb_ask_for_sanitizers)
    set(_unread "")
    get_directory_property(_given COMPILE_OPTIONS)
    string(GENEX_STRIP "${_given}" _directory) # whole expressions: one may hold a semicolon
    if(NOT "${_directory}" STREQUAL "${_given}")
        list(APPEND _unread "the generator expressions among the options of qb's directory")
    endif()
    get_directory_property(_libraries LINK_LIBRARIES)
    if(_libraries)
        list(JOIN _libraries ", " _libraries)
        list(APPEND _unread "what link_libraries() gives qb's targets (${_libraries})")
    endif()
    list(JOIN _unread " and " _unread)
    if(QB_SANITIZE MATCHES "\\$<")
        qb_status_message("Sanitizers: the compiler was not asked for a generator expression; the build judges")
        return()
    endif()

    get_property(_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    set(_configs "${CMAKE_BUILD_TYPE}")
    if(_multi_config)
        set(_configs "${CMAKE_CONFIGURATION_TYPES}")
    endif()
    if("${_configs}" STREQUAL "")
        set(_configs "-") # a tree with no build type: no flags of a configuration on its lines
    endif()
    set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
    set(_unit "${CMAKE_BINARY_DIR}/CMakeFiles/qb-sanitizers.cpp")
    file(WRITE "${_unit}" "int main() { return 0; }\n")
    set(_words "")
    foreach(_config IN LISTS _configs)
        string(REGEX REPLACE "^-$" "" CMAKE_TRY_COMPILE_CONFIGURATION "${_config}")
        string(TOUPPER "${CMAKE_TRY_COMPILE_CONFIGURATION}" _upper)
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
        string(MAKE_C_IDENTIFIER "_qb_sanitizers_${_config}" _library)
        if(NOT TARGET ${_library}) # this module read twice in one tree
            add_library(${_library} INTERFACE IMPORTED)
        endif()
        set_property(TARGET ${_library} PROPERTY INTERFACE_COMPILE_OPTIONS "${_line}")
        try_compile(_qb_sanitizer_unit_compiles "${CMAKE_BINARY_DIR}" "${_unit}" LINK_LIBRARIES ${_library}
                    OUTPUT_VARIABLE _printed)
        set(_taken "${_qb_sanitizer_unit_compiles}")
        unset(_qb_sanitizer_unit_compiles CACHE)
        if(_taken)
            if(_unread)
                qb_status_message("Sanitizers: the compiler was asked without ${_unread}; the build judges")
            endif()
            return()
        endif()
        if("${_words}" STREQUAL "") # the first configuration's stand for all: the first error, or all of it from a
            string(REGEX MATCH "[^\n]*[Ee]rror:[^\n]*" _words "${_printed}") # compiler that says it otherwise
            if("${_words}" STREQUAL "")
                string(REPLACE "\n" "\n    " _words "${_printed}")
            endif()
        endif()
    endforeach()

    list(JOIN QB_SANITIZE_COMPILE_OPTS " " _options)
    set(_besides "")
    if(_unread)
        set(_besides "It was asked without ${_unread}, which may hold what the value wants. ")
    endif()
    message(WARNING
            "[qb] QB_SANITIZE='${QB_SANITIZE}': ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} does not compile "
            "an empty program with\n    ${_options}\nbeside the other options of a unit of qb, and says:\n    ${_words}\n"
            "${_besides}The value goes to every unit of qb as it is written, and the build judges. QB_SANITIZE is one "
            "list, its names separated by commas alone, of sanitizers the compiler has for its target, as in "
            "address,undefined; an option that one of them wants beside it goes in CMAKE_CXX_FLAGS, or to the directory "
            "that adds qb by add_compile_options().")
endfunction()

_qb_ask_for_sanitizers()
qb_status_message("Sanitizers enabled: ${QB_SANITIZE}")
