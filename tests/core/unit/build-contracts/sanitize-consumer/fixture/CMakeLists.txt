# A project that has qb in its tree (Huly QB-1284): qb_part stands for one of qb's libraries, built through the module
# itself (cmake/qbCompiler.cmake, not a copy of its rules) with QB_SANITIZE, and app/ is the project's own code, which
# knows nothing of the module and gives its targets APP_SANITIZE. check.cmake, beside this directory, says what each
# configure proves.
#   QB_SANITIZE    the sanitizers qb is given
#   LIB_KIND       STATIC or SHARED: what qb_part is
#   APP_SANITIZE   the sanitizers the project gives its own targets
#   PROJECT_FLAGS  C++ flags of the whole project, set before qb is added
cmake_minimum_required(VERSION 3.24)
project(qb_sanitize_consumer LANGUAGES CXX)
set(CMAKE_POSITION_INDEPENDENT_CODE ON) # a plugin links a static qb_part
set(QB_CXX_STANDARD 20)
string(APPEND CMAKE_CXX_FLAGS " ${PROJECT_FLAGS}")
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
add_library(qb_part ${LIB_KIND} unit.cpp)
qb_apply_compiler_flags(qb_part)
qb_apply_linker_flags(qb_part)

list(JOIN QB_SANITIZE_COMPILE_OPTS " " _compile)
list(JOIN QB_SANITIZE_LINK_OPTS " " _link)
get_target_property(_interface qb_part INTERFACE_LINK_OPTIONS)
get_target_property(_public qb_part INTERFACE_COMPILE_OPTIONS)
file(WRITE "${CMAKE_BINARY_DIR}/verdict.txt"
     "compile=${_compile}\nlink=${_link}\ninterface=${_interface}\npublic=${_public}\n"
     "compiler=${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} ${CMAKE_EXECUTABLE_FORMAT}\n")

add_subdirectory(app)
