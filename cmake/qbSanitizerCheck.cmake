# qbSanitizerCheck.cmake -- QB_SANITIZE asked of the compiler before a target has it (Huly QB-1284).
#
# Included by qbCompiler.cmake under g++ and clang, where a value goes to the compiler as it is written, with the
# options qb's targets get in QB_SANITIZE_COMPILE_OPTS. A value no unit of qb compiles with -- a name the compiler does
# not know, a sanitizer it has not for the target (`leak` and `memory` with Apple's clang, `memory` with g++), two that
# exclude each other, a list with a space or a semicolon in it -- configured, was said to be enabled, and stopped every
# unit of the build. The configure stops instead, with the value, what it was asked with and the compiler's own words.
#
# One unit is compiled, by try_compile, so with the toolchain file, the target, the sysroot and CMAKE_CXX_FLAGS of the
# tree, and with exactly the options above. The compiler's exit status is the answer, not a word of its output: a
# warning about another flag of the tree refuses nothing. No program is linked: a tree that links none (bare metal, a
# cross toolchain with no runtime) is not refused for that, and a sanitizer whose runtime is not installed is the
# linker's to say.
#
# A no there is not yet qb's units': some sanitizers are taken only beside another option (clang's `cfi` beside -flto,
# `memtag-stack` beside -march=..+memtag), and a unit has more on its line than try_compile gives. So a no is asked
# again, a configuration of the tree at a time, beside what a unit of qb has there: the configuration's
# CMAKE_CXX_FLAGS_<CONFIG>, what CMake adds for a visibility preset and for interprocedural optimization, the options of
# the directory qb is in (a project's add_compile_options()) and qb's own (QB_ENABLE_LTO's -flto among them). One yes
# is a yes. Where that cannot be asked -- the directory gives an option by a generator expression, or by a library of
# link_libraries(), or the same line does not compile without the sanitizers either -- the configure warns and goes on.
# What it cannot see and does not know of: an option of add_definitions(), and one given to qb's targets once qb's
# directory is read. Put that one in CMAKE_CXX_FLAGS. A value with a generator expression has none to ask with here,
# and is not asked.
#
# A yes is kept in the cache with what was asked, so the same tree asks once; a no stops the configure and is not kept.

# Whether the unit compiles with the words of ARGN, and what the compiler printed.
function(_qb_sanitizer_unit compiles printed)
    # try_compile hands these words on to the command line as they are: one with a space in it needs its quotes, and
    # what stands behind SHELL: is several
    list(TRANSFORM ARGN REPLACE "^(.* .*)$" "\"\\1\"" OUTPUT_VARIABLE _words)
    list(TRANSFORM _words REPLACE "^\"?SHELL:([^\"]*)\"?$" "\\1")
    try_compile(_qb_sanitizer_unit_compiles "${CMAKE_BINARY_DIR}" "${_unit}" COMPILE_DEFINITIONS ${_words}
                OUTPUT_VARIABLE _output)
    set(${compiles} "${_qb_sanitizer_unit_compiles}" PARENT_SCOPE)
    set(${printed} "${_output}" PARENT_SCOPE)
    unset(_qb_sanitizer_unit_compiles CACHE)
endfunction()

# The compiler's first error in <printed>, or all of it from a compiler that says it in another language.
function(_qb_sanitizer_words out printed)
    string(REGEX MATCH "[^\n]*[Ee]rror:[^\n]*" _error "${printed}")
    if("${_error}" STREQUAL "")
        string(REPLACE "\n" "\n    " _error "${printed}")
    endif()
    set(${out} "${_error}" PARENT_SCOPE)
endfunction()

function(_qb_ask_for_sanitizers)
    if(QB_SANITIZE MATCHES "\\$<")
        return()
    endif()

    # What a unit of qb has beside CMAKE_CXX_FLAGS, _beside_<CONFIG> for each configuration, and what of it is not read.
    set(_unread "")
    get_directory_property(_given COMPILE_OPTIONS)
    string(GENEX_STRIP "${_given}" _directory) # whole expressions: one may hold a semicolon
    if(NOT "${_directory}" STREQUAL "${_given}")
        set(_unread "a generator expression among the options of qb's directory")
    endif()
    get_directory_property(_libraries LINK_LIBRARIES)
    foreach(_library IN LISTS _libraries)
        if(TARGET "${_library}")
            get_target_property(_options "${_library}" INTERFACE_COMPILE_OPTIONS)
            get_target_property(_behind "${_library}" INTERFACE_LINK_LIBRARIES)
            if(_options OR _behind)
                set(_unread "what ${_library}, a library of link_libraries(), gives qb's targets")
            endif()
        endif()
    endforeach()
    get_property(_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    if(_multi_config)
        set(_configs ${CMAKE_CONFIGURATION_TYPES})
    elseif(CMAKE_BUILD_TYPE)
        set(_configs "${CMAKE_BUILD_TYPE}")
    else()
        set(_configs None)
    endif()
    set(_asked "${CMAKE_CXX_COMPILER} ${CMAKE_CXX_COMPILER_VERSION} ${CMAKE_CXX_COMPILER_TARGET} ${CMAKE_CXX_FLAGS}")
    string(APPEND _asked " ${QB_SANITIZE_COMPILE_OPTS}")
    foreach(_config IN LISTS _configs)
        string(TOUPPER "${_config}" _upper)
        set(_beside "")
        set(_ipo "${CMAKE_INTERPROCEDURAL_OPTIMIZATION}")
        if(DEFINED CMAKE_INTERPROCEDURAL_OPTIMIZATION_${_upper})
            set(_ipo "${CMAKE_INTERPROCEDURAL_OPTIMIZATION_${_upper}}")
        endif()
        if(_ipo)
            list(APPEND _beside ${CMAKE_CXX_COMPILE_OPTIONS_IPO})
        endif()
        if(CMAKE_CXX_VISIBILITY_PRESET)
            list(APPEND _beside "${CMAKE_CXX_COMPILE_OPTIONS_VISIBILITY}${CMAKE_CXX_VISIBILITY_PRESET}")
        endif()
        list(APPEND _beside ${_directory} ${QB_CXX_FLAGS_BASE} ${QB_CXX_FLAGS_${_upper}})
        list(FILTER _beside EXCLUDE REGEX "^-[DU]") # changes no answer, and may hold any quote
        set(_beside_${_config} "${_beside}")
        string(APPEND _asked " | ${_config} ${CMAKE_CXX_FLAGS_${_upper}} ${_beside}")
    endforeach()
    if("$CACHE{QB_SANITIZE_TAKEN}" STREQUAL "${_asked}")
        return()
    endif()

    set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
    set(_unit "${CMAKE_BINARY_DIR}/CMakeFiles/qb-sanitizers.cpp")
    file(WRITE "${_unit}" "int main() { return 0; }\n")
    _qb_sanitizer_unit(_taken _printed ${QB_SANITIZE_COMPILE_OPTS})
    set(_beside_which "")
    if(NOT _taken)
        foreach(_config IN LISTS _configs)
            set(CMAKE_TRY_COMPILE_CONFIGURATION "${_config}") # so CMAKE_CXX_FLAGS_<CONFIG> is on the line
            set(_beside ${_beside_${_config}} -fdiagnostics-color=never) # the words are printed below
            _qb_sanitizer_unit(_taken _printed_beside ${_beside} ${QB_SANITIZE_COMPILE_OPTS})
            if(_taken)
                break()
            endif()
            _qb_sanitizer_unit(_compiles _printed_without ${_beside})
            if(NOT _compiles)
                _qb_sanitizer_words(_words "${_printed_without}")
                message(WARNING "[qb] the compiler was not asked for QB_SANITIZE='${QB_SANITIZE}': under this tree's "
                                "flags it does not compile an empty program either:\n    ${_words}")
                return()
            endif()
            if("${_beside_which}" STREQUAL "") # the first configuration's stand for all
                string(TOUPPER "${_config}" _upper)
                string(STRIP "${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${_upper}}" _flags)
                list(JOIN _beside_${_config} " " _options)
                set(_beside_which "${_flags} ${_options}")
                set(_printed "${_printed_beside}")
                set(_in "${_config}")
            endif()
        endforeach()
    endif()
    if(_taken)
        set(QB_SANITIZE_TAKEN "${_asked}" CACHE INTERNAL "what the compiler was asked of QB_SANITIZE, and took")
        return()
    endif()

    _qb_sanitizer_words(_words "${_printed}")
    list(JOIN QB_SANITIZE_COMPILE_OPTS " " _options)
    string(CONCAT _asked_and_said "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} was asked with\n"
                  "    ${_options}\nby itself, then beside what a unit of qb has in the ${_in} configuration,\n"
                  "    ${_beside_which}\nand answers:\n    ${_words}\n")
    if(_unread)
        message(WARNING "[qb] QB_SANITIZE='${QB_SANITIZE}' may stop every unit of qb. ${_asked_and_said}"
                        "One thing was not read, and may be what it wants: ${_unread}.")
        return()
    endif()
    message(FATAL_ERROR
            "QB_SANITIZE='${QB_SANITIZE}': no unit of qb compiles with it. ${_asked_and_said}"
            "QB_SANITIZE is one list, its names separated by commas alone, of sanitizers the compiler has for its "
            "target, as in address,undefined. Where the answer is that one is allowed only with another option, give "
            "that option in CMAKE_CXX_FLAGS, or to the directory that adds qb by add_compile_options() before it does: "
            "one given to qb's targets afterwards is not seen here.")
endfunction()

_qb_ask_for_sanitizers()
qb_status_message("Sanitizers enabled: ${QB_SANITIZE}")
