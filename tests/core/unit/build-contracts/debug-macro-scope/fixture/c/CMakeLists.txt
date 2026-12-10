project(qb_debug_macro_scope_c LANGUAGES C) # C here alone, as src/qb/ev's project(qev ... LANGUAGES C)
add_library(scope_c STATIC c_unit.c)
if(PLANT STREQUAL "msvc")
    set(CMAKE_C_COMPILER_ID MSVC) # this directory's C compiler, of the Microsoft kind
    set(CMAKE_C_COMPILER_FRONTEND_VARIANT MSVC)
elseif(PLANT STREQUAL "gnu")
    set(CMAKE_C_COMPILER_ID GNU) # this directory's C compiler, of the GNU kind: the plant where the host's is cl's
    set(CMAKE_C_COMPILER_FRONTEND_VARIANT GNU)
elseif(PLANT STREQUAL "no-id")
    set(CMAKE_C_COMPILER_ID "")
endif()
