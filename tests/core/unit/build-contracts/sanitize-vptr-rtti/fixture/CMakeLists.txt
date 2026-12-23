# The vptr rule of cmake/qbCompiler.cmake (Huly QB-1284) on a project that gives its C++ units -fno-rtti the way PLANT
# names, with QB_SANITIZE=address,undefined: the module itself is included, not a copy of its rule, and an object
# library and an executable take its flags through qb_apply_compiler_flags() / qb_apply_linker_flags(), as every target
# of qb does. What the rule decided is written to verdict.txt -- the two option lists, the unit's compile options, the
# executable's link options -- and check.cmake (beside this directory) compiles the unit: its line is the proof.
#   none                 no -fno-rtti anywhere
#   options-word         add_compile_options(-fno-rtti)
#   options-list         the option between two others
#   genex-language       $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>, as a project with C sources writes it
#   genex-nested         a condition made of two expressions
#   genex-config         $<$<CONFIG:Debug>:-fno-rtti>
#   genex-other-config   $<$<CONFIG:Release>:-fno-rtti>: not on a Debug line, and no configure can tell
#   genex-beside         three options in one expression
#   genex-if             $<IF:..,-fno-rtti,..>
#   shell-group          "SHELL:-Wall -fno-rtti"
#   directory-property   the directory's COMPILE_OPTIONS property, appended to
#   flags                CMAKE_CXX_FLAGS
#   flags-tab            CMAKE_CXX_FLAGS, a tab before the option
#   flags-config         CMAKE_CXX_FLAGS_DEBUG
#   flags-other-config   CMAKE_CXX_FLAGS_RELEASE: on no line of a Debug tree, on a Release line of a multi-config one
#   flags-then-rtti      CMAKE_CXX_FLAGS "-fno-rtti -frtti": RTTI is on, and the text is there
#   compiler-argument    nothing here: check.cmake gives the compiler with -fno-rtti as its argument
#   later-target         the unit's target given -fno-rtti AFTER it took qb's options: nothing a configure of the module
#                        can read
#   later-target-remedy  the same, with -fno-sanitize=vptr after it
cmake_minimum_required(VERSION 3.24)
project(qb_sanitize_vptr_rtti LANGUAGES CXX)
set(QB_SANITIZE "address,undefined")
set(QB_CXX_STANDARD 20)
function(qb_error_message)
    message(FATAL_ERROR "[qb] ${ARGN}")
endfunction()
function(qb_warning_message)
    message(WARNING "[qb] ${ARGN}")
endfunction()
function(qb_status_message)
    message(STATUS "[qb] ${ARGN}")
endfunction()
function(qb_debug_message)
endfunction()
file(WRITE "${CMAKE_BINARY_DIR}/kind.txt"
     "${CMAKE_CXX_COMPILER_ID}|${CMAKE_CXX_COMPILER_FRONTEND_VARIANT}|${CMAKE_CXX_SIMULATE_ID}\n")

set(_expect_rtti 0) # what the plant leaves of RTTI on the unit's Debug line
if(PLANT STREQUAL "none")
    set(_expect_rtti 1)
elseif(PLANT STREQUAL "options-word")
    add_compile_options(-fno-rtti)
elseif(PLANT STREQUAL "options-list")
    add_compile_options(-Wall -fno-rtti -Wextra)
elseif(PLANT STREQUAL "genex-language")
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>)
elseif(PLANT STREQUAL "genex-nested")
    add_compile_options($<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CXX_COMPILER_ID:Clang,AppleClang>>:-fno-rtti>)
elseif(PLANT STREQUAL "genex-config")
    add_compile_options($<$<CONFIG:Debug>:-fno-rtti>)
elseif(PLANT STREQUAL "genex-other-config")
    add_compile_options($<$<CONFIG:Release>:-fno-rtti>)
    set(_expect_rtti 1)
elseif(PLANT STREQUAL "genex-beside")
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:-Wshadow;-fno-rtti;-Wextra>")
elseif(PLANT STREQUAL "genex-if")
    add_compile_options($<IF:$<COMPILE_LANGUAGE:CXX>,-fno-rtti,-Wall>)
elseif(PLANT STREQUAL "shell-group")
    add_compile_options("SHELL:-Wall -fno-rtti")
elseif(PLANT STREQUAL "directory-property")
    set_property(DIRECTORY APPEND PROPERTY COMPILE_OPTIONS -fno-rtti)
elseif(PLANT STREQUAL "flags")
    string(APPEND CMAKE_CXX_FLAGS " -fno-rtti")
elseif(PLANT STREQUAL "flags-tab")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}\t-fno-rtti")
elseif(PLANT STREQUAL "flags-config")
    string(APPEND CMAKE_CXX_FLAGS_DEBUG " -fno-rtti")
elseif(PLANT STREQUAL "flags-other-config")
    string(APPEND CMAKE_CXX_FLAGS_RELEASE " -fno-rtti")
    set(_expect_rtti 1)
elseif(PLANT STREQUAL "flags-then-rtti")
    string(APPEND CMAKE_CXX_FLAGS " -fno-rtti -frtti")
    set(_expect_rtti 1)
elseif(PLANT STREQUAL "compiler-argument" OR PLANT STREQUAL "later-target" OR PLANT STREQUAL "later-target-remedy")
else()
    message(FATAL_ERROR "sanitize-vptr-rtti: no plant named '${PLANT}'")
endif()

include("${QB_CMAKE_MODULE_DIR}/qbCompiler.cmake")

add_library(vptr_unit OBJECT unit.cpp)
qb_apply_compiler_flags(vptr_unit)
add_executable(vptr_app app.cpp)
qb_apply_compiler_flags(vptr_app)
qb_apply_linker_flags(vptr_app)
if(PLANT STREQUAL "later-target")
    target_compile_options(vptr_unit PRIVATE -fno-rtti)
elseif(PLANT STREQUAL "later-target-remedy")
    target_compile_options(vptr_unit PRIVATE -fno-rtti -fno-sanitize=vptr)
endif()
target_compile_definitions(vptr_unit PRIVATE EXPECT_RTTI=${_expect_rtti})

get_target_property(_unit_options vptr_unit COMPILE_OPTIONS)
get_target_property(_app_link_options vptr_app LINK_OPTIONS)
get_property(_multi GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
list(JOIN QB_SANITIZE_COMPILE_OPTS " " _compile)
list(JOIN QB_SANITIZE_LINK_OPTS " " _link)
list(JOIN _unit_options " " _unit_options)
list(JOIN _app_link_options " " _app_link_options)
file(WRITE "${CMAKE_BINARY_DIR}/verdict.txt"
     "compile= ${_compile} \nlink= ${_link} \nunit= ${_unit_options} \napp-link= ${_app_link_options} \nmulti=${_multi}\n")
