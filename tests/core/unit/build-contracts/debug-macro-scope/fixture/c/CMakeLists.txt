project(qb_debug_macro_scope_c LANGUAGES C) # C here alone, as src/qb/ev's project(qev ... LANGUAGES C)
add_library(scope_c STATIC c_unit.c)
if(PLANT STREQUAL "msvc")
    set(CMAKE_C_COMPILER_ID MSVC) # this directory's C compiler, of the Microsoft kind
    set(CMAKE_C_COMPILER_FRONTEND_VARIANT MSVC)
elseif(PLANT STREQUAL "gnu")
    set(CMAKE_C_COMPILER_ID GNU) # of the GNU kind: the other kind than cl's, where the C++ compiler is cl
    set(CMAKE_C_COMPILER_FRONTEND_VARIANT GNU)
elseif(PLANT STREQUAL "no-id")
    set(CMAKE_C_COMPILER_ID "")
endif()
file(WRITE "${CMAKE_BINARY_DIR}/kind-C.txt"
     "${CMAKE_C_COMPILER}|${CMAKE_C_COMPILER_ID}|${CMAKE_C_COMPILER_FRONTEND_VARIANT}")
