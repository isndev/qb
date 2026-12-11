project(qb_debug_macro_scope_c LANGUAGES C) # C here alone, as src/qb/ev's project(qev ... LANGUAGES C)
add_library(scope_c STATIC c_unit.c lang_c.cpp)
set_source_files_properties(lang_c.cpp PROPERTIES LANGUAGE C) # a C unit whatever its extension
if(PLANT STREQUAL "msvc")
    set(CMAKE_C_COMPILER_ID MSVC) # this directory's C compiler, of the Microsoft kind
    set(CMAKE_C_COMPILER_FRONTEND_VARIANT MSVC)
elseif(PLANT STREQUAL "clang-cl")
    set(CMAKE_C_COMPILER_ID Clang) # clang-cl: Clang's id, the Microsoft frontend variant
    set(CMAKE_C_COMPILER_FRONTEND_VARIANT MSVC)
elseif(PLANT STREQUAL "gnu")
    set(CMAKE_C_COMPILER_ID GNU) # of the GNU kind: the other kind than cl's, where the C++ compiler is cl
    set(CMAKE_C_COMPILER_FRONTEND_VARIANT GNU)
elseif(PLANT STREQUAL "no-id")
    set(CMAKE_C_COMPILER_ID "")
elseif(PLANT STREQUAL "imported")
    add_library(scope_prebuilt OBJECT IMPORTED) # seen here and below only: not where the check is derived
    set_property(TARGET scope_prebuilt
                 PROPERTY IMPORTED_OBJECTS "${CMAKE_CURRENT_SOURCE_DIR}/prebuilt${CMAKE_C_OUTPUT_EXTENSION}")
    add_library(scope_c_prebuilt STATIC c_unit.c $<TARGET_OBJECTS:scope_prebuilt>)
endif()
file(WRITE "${CMAKE_BINARY_DIR}/kind-C.txt"
     "${CMAKE_C_COMPILER}|${CMAKE_C_COMPILER_ID}|${CMAKE_C_COMPILER_FRONTEND_VARIANT}")
