# The question of qbSanitizerCheck.cmake, in its own configure. The parent has already identified the compiler.
# Even a compiler that has stopped working since then must be asked about the unit itself.
cmake_minimum_required(VERSION 3.24)
set(CMAKE_CXX_COMPILER_FORCED TRUE)
project(qb_sanitizer_check LANGUAGES CXX)

# Apply the flags after compiler detection. As in the caller, CMake quotes and de-duplicates the target's options.
set(CMAKE_CXX_FLAGS "${FLAGS}")
string(TOUPPER "${CONFIG}" _upper)
set(CMAKE_CXX_FLAGS_${_upper} "${CONFIG_FLAGS}")
set(CMAKE_CXX_COMPILER_LAUNCHER "${CMAKE_COMMAND};-P;${CMAKE_CURRENT_LIST_DIR}/compile.cmake;--")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/qb-sanitizers.cpp" "int main() { return 0; }\n")
add_library(unit OBJECT "${CMAKE_CURRENT_BINARY_DIR}/qb-sanitizers.cpp")
target_compile_options(unit PRIVATE ${OPTIONS})
