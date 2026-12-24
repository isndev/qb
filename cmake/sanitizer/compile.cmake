# The probe's own launcher. Keep the compiler's failure separate from a failure of the generator or build program.
cmake_minimum_required(VERSION 3.24)
set(_command "")
math(EXPR _last "${CMAKE_ARGC} - 1")
foreach(_i RANGE 4 ${_last}) # cmake -P this-file -- compiler ...
    string(REPLACE ";" "\;" _arg "${CMAKE_ARGV${_i}}")
    list(APPEND _command "${_arg}")
endforeach()
execute_process(COMMAND ${_command} RESULT_VARIABLE _rc OUTPUT_VARIABLE _text ERROR_VARIABLE _text)
if(NOT _rc STREQUAL "0")
    file(WRITE compiler.txt "${_rc}\n${_text}")
    message(FATAL_ERROR "the compiler exited with ${_rc}")
endif()
