# qb's compiler module on its own (Huly QB-1284), with QB_SANITIZE as check.cmake gives it: the two option lists are
# written out, nothing is built. PLANT is what the tree has around the module:
#   nothing        a compiler that works
#   no-link        a tree that links no program
#   no-compile     a flag of the project's no unit compiles with
cmake_minimum_required(VERSION 3.24)
project(qb_sanitize_refused LANGUAGES CXX)
set(QB_CXX_STANDARD 20)
if(PLANT STREQUAL "no-link")
    set(CMAKE_EXE_LINKER_FLAGS "--no-linker-has-this-option")
elseif(PLANT STREQUAL "no-compile")
    string(APPEND CMAKE_CXX_FLAGS " --no-compiler-has-this-option")
endif()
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

include("${QB_CMAKE_MODULE_DIR}/qbCompiler.cmake")
file(WRITE "${CMAKE_BINARY_DIR}/verdict.txt" "compile=${QB_SANITIZE_COMPILE_OPTS}\nlink=${QB_SANITIZE_LINK_OPTS}\n")
