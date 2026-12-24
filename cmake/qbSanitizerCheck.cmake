# qbSanitizerCheck.cmake -- QB_SANITIZE asked of the compiler before a target has it (Huly QB-1284).
#
# Included by qbCompiler.cmake under g++ and clang, where a value goes to the compiler as it is written, with the
# options qb's targets get in QB_SANITIZE_COMPILE_OPTS. A value the compiler refuses -- a name it does not know, a
# sanitizer it has not for the target (`leak` and `memory` with Apple's clang, `memory` with g++), two that exclude each
# other, a list with a space or a semicolon in it -- configured, was said to be enabled, and stopped every unit of the
# build. The configure stops instead, with the value and the compiler's own words.
#
# One unit is compiled, by try_compile, so with the toolchain file, the target, the sysroot and CMAKE_CXX_FLAGS of the
# tree, and with exactly the options above. The compiler's exit status is the answer, not a word of its output: a
# warning about another flag of the tree refuses nothing. No program is linked: a tree that links none (bare metal, a
# cross toolchain with no runtime) is not refused for that, and a sanitizer whose runtime is not installed is the
# linker's to say. Where the same unit fails WITHOUT the options too, the failure is not the value's: a warning, and the
# configure goes on. A value with a generator expression has none to ask with here, and is not asked.
#
# A yes is kept in the cache with what was asked, so the same tree asks once; a no stops the configure and is not kept.

function(_qb_ask_for_sanitizers)
    set(_asked "${CMAKE_CXX_COMPILER} ${CMAKE_CXX_COMPILER_VERSION} ${CMAKE_CXX_COMPILER_TARGET} ${CMAKE_CXX_FLAGS}")
    string(APPEND _asked " ${QB_SANITIZE_COMPILE_OPTS}")
    if("$CACHE{QB_SANITIZE_TAKEN}" STREQUAL _asked OR QB_SANITIZE MATCHES "\\$<")
        return()
    endif()

    set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
    set(_unit "${CMAKE_BINARY_DIR}/CMakeFiles/qb-sanitizers.cpp")
    file(WRITE "${_unit}" "int main() { return 0; }\n")
    # try_compile hands these words on to the command line as they are: one with a space in it needs its quotes
    list(TRANSFORM QB_SANITIZE_COMPILE_OPTS REPLACE "^(.* .*)$" "\"\\1\"" OUTPUT_VARIABLE _options)
    try_compile(_qb_sanitizers_taken "${CMAKE_BINARY_DIR}" "${_unit}" COMPILE_DEFINITIONS ${_options}
                OUTPUT_VARIABLE _said)
    set(_taken "${_qb_sanitizers_taken}")
    unset(_qb_sanitizers_taken CACHE)
    if(_taken)
        set(QB_SANITIZE_TAKEN "${_asked}" CACHE INTERNAL "what the compiler was asked of QB_SANITIZE, and took")
        return()
    endif()

    try_compile(_qb_sanitizers_unit "${CMAKE_BINARY_DIR}" "${_unit}" OUTPUT_VARIABLE _said_without)
    set(_unit_compiles "${_qb_sanitizers_unit}")
    unset(_qb_sanitizers_unit CACHE)
    if(NOT _unit_compiles)
        set(_said "${_said_without}")
    endif()
    string(REGEX MATCH "[^\n]*[Ee]rror:[^\n]*" _words "${_said}")
    if("${_words}" STREQUAL "") # a compiler that says it in another language
        string(REPLACE "\n" "\n  " _words "${_said}")
    endif()
    if(_unit_compiles)
        message(FATAL_ERROR "QB_SANITIZE='${QB_SANITIZE}' is refused by the compiler (${CMAKE_CXX_COMPILER_ID} "
                            "${CMAKE_CXX_COMPILER_VERSION}):\n"
                            "  ${_words}\n"
                            "QB_SANITIZE is one list, its names separated by commas alone, of sanitizers the compiler "
                            "has for its target, as in address,undefined.")
    endif()
    message(WARNING "[qb] the compiler was not asked for QB_SANITIZE='${QB_SANITIZE}': under this tree's flags it "
                    "does not compile an empty program either:\n  ${_words}")
endfunction()

_qb_ask_for_sanitizers()
qb_status_message("Sanitizers enabled: ${QB_SANITIZE}")
