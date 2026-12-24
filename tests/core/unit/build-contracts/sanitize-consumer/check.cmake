# sanitize-consumer (Huly QB-1284): a project that builds qb with QB_SANITIZE and gives its OWN programs the same
# -fsanitize= links and runs. qb's targets take the sanitizers QB_SANITIZE names, no other, and
# ask nothing of the project's link lines: a sanitizer added beside the list stops a program that was not given it --
# clang's vptr check, no longer in `undefined` since clang 21, needs a runtime that clang links on an ELF system only
# into a program whose own line names it. The fixture beside this file puts the module in a small project
# (fixture/CMakeLists.txt); it is configured once a case, in the Debug configuration, and for each:
# - the module's two option lists hold `-fsanitize=<QB_SANITIZE>` and no other -fsanitize option, and qb's library has
#   no interface sanitizer option;
# - a sanitizer build with QB_INSTALL names the flag the final link needs exactly once. With either option off
#   there is no such line;
# - the configure says that `undefined` has no vptr check when that is so, clang 21 or later with a list that names
#   `undefined` and not `vptr`, and says it at no other time;
# - the project builds and its three programs each print 2: an executable, one behind a shared library of the
#   project's, one that opens a plugin.
# With every compiler, six projects: qb's library static and shared, `address,undefined` and `undefined`, plus
# two static installs with and without sanitizers. With clang 21
# or later on an ELF system five more, over a static library alone: a project compiled without RTTI
# (`address,undefined`), one with the minimal runtime and one that traps (`undefined`), and the control's two. The
# control names vptr for qb and not for the project, and each of the three programs, built by itself, wants for
# `__ubsan_vptr_type_cache`: the first two at their link, the third, whose plugin links with the symbol left undefined,
# when it opens the plugin -- so "it links and runs" above is a verdict each of them can refuse --; with vptr named on
# both sides the programs run. REQUIRE_CONTROL=ON (the sanitizer lane, whose compiler is such a clang)
# fails where the control cannot be made.
# LIMIT, 280 s where none is given, bounds the whole run, whoever starts it: a child that is still running then is
# killed with its own, and the run says DID NOT END. Under a CMake whose timeout would not end what the child started
# (cmake/qbChildTimeout.cmake) no child is given one: the run stops between two of them, and CTest ends one that hangs.
#
#   cmake -DQB_CMAKE_MODULE_DIR=<qb>/cmake -DWORK_DIR=<scratch> -DGENERATOR=<a single-configuration generator>
#         [-DMAKE_PROGRAM=..] [-DCXX_COMPILER=..] [-DREQUIRE_CONTROL=ON] [-DLIMIT=280] -P check.cmake

cmake_minimum_required(VERSION 3.24)
foreach(_required QB_CMAKE_MODULE_DIR WORK_DIR GENERATOR)
    if(NOT ${_required})
        message(FATAL_ERROR "sanitize-consumer: ${_required} is required")
    endif()
endforeach()
include("${QB_CMAKE_MODULE_DIR}/qbChildTimeout.cmake")
if(NOT LIMIT)
    set(LIMIT 280) # under the 300 s of CTest's entry
endif()
string(TIMESTAMP _started "%s")
set(_failures "")
set(_cases 0)
set(_control "__ubsan_vptr_type_cache")
set(_notice "has no vptr check since clang 21")

# The command of ARGN, in what is left of LIMIT: its exit code in _rc, what it printed in _out and _err.
function(_run)
    string(TIMESTAMP _now "%s")
    math(EXPR _left "${LIMIT} - (${_now} - ${_started})")
    set(_rc "timeout")
    if(_left GREATER 0)
        qb_child_timeout(_bound ${_left} "sanitize-consumer")
        execute_process(COMMAND ${ARGN} ${_bound} RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _err)
    endif()
    if(_rc MATCHES "timeout")
        list(JOIN ARGN " " _command)
        message(FATAL_ERROR "sanitize-consumer: DID NOT END -- ${LIMIT} s are over, in project ${_cases}, at: ${_command}")
    endif()
    foreach(_name IN ITEMS _rc _out _err)
        set(${_name} "${${_name}}" PARENT_SCOPE)
    endforeach()
endfunction()

# One case: qb is given <qb_sanitize> as a <kind> library, the project <app_sanitize> on its own targets and
# <project_flags> everywhere. <links> is whether the project's programs must link and run; when they must not, the
# missing runtime is the only reason taken, of each program. What the configure wrote of the compiler goes to _compiler.
function(_case qb_sanitize kind app_sanitize project_flags links)
    set(_label "qb ${kind} with ${qb_sanitize}, the project with ${app_sanitize}")
    set(_install OFF)
    if(ARGV5 STREQUAL "INSTALL")
        set(_install ON)
        string(APPEND _label " with install")
    endif()
    if(project_flags)
        string(APPEND _label " and ${project_flags}")
    endif()
    math(EXPR _cases "${_cases} + 1")
    set(_cases "${_cases}" PARENT_SCOPE)
    set(_build "${WORK_DIR}/build")
    set(_wrong "")
    set(_args -S "${CMAKE_CURRENT_LIST_DIR}/fixture" -B "${_build}" -G "${GENERATOR}" -DCMAKE_BUILD_TYPE=Debug
              "-DQB_CMAKE_MODULE_DIR=${QB_CMAKE_MODULE_DIR}" "-DQB_SANITIZE=${qb_sanitize}" "-DLIB_KIND=${kind}"
              "-DAPP_SANITIZE=${app_sanitize}" "-DPROJECT_FLAGS=${project_flags}" "-DQB_INSTALL=${_install}")
    if(MAKE_PROGRAM)
        list(APPEND _args "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}")
    endif()
    if(CXX_COMPILER)
        list(APPEND _args "-DCMAKE_CXX_COMPILER=${CXX_COMPILER}")
    endif()
    file(REMOVE_RECURSE "${_build}")
    _run("${CMAKE_COMMAND}" ${_args})
    set(_text "${_out}${_err}")
    if(NOT _rc STREQUAL "0" OR NOT EXISTS "${_build}/verdict.txt")
        list(APPEND _failures "${_label}: the configure failed (exit ${_rc}):\n${_text}")
        set(_failures "${_failures}" PARENT_SCOPE)
        return()
    endif()
    file(READ "${_build}/verdict.txt" _verdict)
    set(_flag "")
    if(qb_sanitize)
        set(_flag "-fsanitize=${qb_sanitize}")
    endif()
    string(REGEX MATCHALL "-- \\[qb\\] Installed qb[^\n]*" _lines "${_text}")
    list(LENGTH _lines _count)
    if(_install AND qb_sanitize)
        string(FIND "${_lines}" "pass ${_flag} on the final link line" _found)
        if(NOT _count EQUAL 1 OR _found EQUAL -1)
            string(APPEND _wrong "\n    wanted one install notice with ${_flag}, got '${_lines}'")
        endif()
    elseif(_count)
        string(APPEND _wrong "\n    unexpected install notice '${_lines}'")
    endif()
    foreach(_list IN ITEMS compile link)
        string(REGEX MATCH "(^|\n)${_list}=([^\n]*)" _ "${_verdict}")
        string(REGEX MATCHALL "-fsanitize[^ ]*" _options "${CMAKE_MATCH_2}")
        if(NOT "${_options}" STREQUAL "${_flag}")
            string(APPEND _wrong "\n    the module's ${_list} list has '${_options}'")
        endif()
    endforeach()
    if(NOT _verdict MATCHES "\ninterface=[^\n]*NOTFOUND\n")
        string(APPEND _wrong "\n    qb's library has an interface link option")
    endif()
    if(_verdict MATCHES "\npublic=[^\n]*fsanitize")
        string(APPEND _wrong "\n    qb's library exports a sanitizer compile option")
    endif()
    string(REGEX MATCH "\ncompiler=([^\n]*)" _ "${_verdict}")
    set(_compiler "${CMAKE_MATCH_1}")
    set(_compiler "${_compiler}" PARENT_SCOPE)
    set(_due OFF) # whether the configure has to say that vptr is not checked
    if(_compiler MATCHES "^(Clang|AppleClang) ([0-9.]+)" AND CMAKE_MATCH_2 VERSION_GREATER_EQUAL 21
       AND ",${qb_sanitize}," MATCHES ",undefined," AND NOT ",${qb_sanitize}," MATCHES ",vptr,")
        set(_due ON)
    endif()
    string(FIND "${_text}" "${_notice}" _said)
    if((_due AND _said EQUAL -1) OR (NOT _due AND NOT _said EQUAL -1))
        string(APPEND _wrong "\n    the configure's word on the vptr check: due ${_due}, found at ${_said}")
    endif()
    if(links)
        _run("${CMAKE_COMMAND}" --build "${_build}")
        if(NOT _rc STREQUAL "0")
            string(APPEND _wrong "\n    the project does not build (exit ${_rc}):\n${_out}${_err}")
        else()
            foreach(_program IN ITEMS plain through host)
                _run("${_build}/app/${_program}")
                if(NOT _rc STREQUAL "0" OR NOT _out STREQUAL "2\n")
                    string(APPEND _wrong "\n    ${_program}: exit ${_rc}, printed '${_out}' '${_err}'")
                endif()
            endforeach()
        endif()
    else()
        _run("${CMAKE_COMMAND}" --build "${_build}" --target qb_part) # so that what stops below is a link of the project's
        if(NOT _rc STREQUAL "0")
            string(APPEND _wrong "\n    qb's library does not build (exit ${_rc}):\n${_out}${_err}")
        endif()
        foreach(_program IN ITEMS plain through host)
            _run("${CMAKE_COMMAND}" --build "${_build}" --target ${_program})
            set(_stopped "at its link")
            if(_rc STREQUAL "0")
                _run("${_build}/app/${_program}")
                set(_stopped "when it runs")
            endif()
            set(_wanted "at its link")
            if(_program STREQUAL "host")
                set(_wanted "when it runs")
            endif()
            string(FIND "${_out}${_err}" "${_control}" _named)
            if(_rc STREQUAL "0" OR _named EQUAL -1 OR NOT _stopped STREQUAL "${_wanted}")
                string(APPEND _wrong "\n    ${_program}: it was to stop ${_wanted}, for ${_control}, and ${_stopped} its "
                                     "exit is ${_rc}:\n${_out}${_err}")
            endif()
        endforeach()
    endif()
    if(_wrong)
        list(APPEND _failures "${_label}: ${_wrong}")
        set(_failures "${_failures}" PARENT_SCOPE)
        message("sanitize-consumer: FAILED -- ${_label}")
    else()
        message("sanitize-consumer: as wanted -- ${_label}")
    endif()
endfunction()

foreach(_sanitize IN ITEMS "address,undefined" "undefined")
    foreach(_kind IN ITEMS STATIC SHARED)
        _case("${_sanitize}" ${_kind} "${_sanitize}" "" ON)
    endforeach()
endforeach()
_case("address,undefined" STATIC "address,undefined" "" ON INSTALL)
_case("" STATIC "" "" ON INSTALL)
set(_with_control OFF)
if(_compiler MATCHES "^Clang ([0-9.]+) ELF$" AND CMAKE_MATCH_1 VERSION_GREATER_EQUAL 21)
    set(_with_control ON)
    _case("address,undefined" STATIC "address,undefined" "-fno-rtti" ON)
    _case("undefined" STATIC "undefined" "-fsanitize-minimal-runtime" ON)
    _case("undefined" STATIC "undefined" "-fsanitize-trap=undefined" ON)
    _case("address,undefined,vptr" STATIC "address,undefined" "" OFF)
    _case("address,undefined,vptr" STATIC "address,undefined,vptr" "" ON)
elseif(REQUIRE_CONTROL)
    list(APPEND _failures "REQUIRE_CONTROL is set and the compiler is '${_compiler}', not clang 21 or later on an ELF "
                          "system: nothing here shows that a program can fail to link")
endif()

if(_failures)
    list(JOIN _failures "\n  " _failures)
    message(FATAL_ERROR "sanitize-consumer: FAIL\n  ${_failures}")
endif()
if(NOT _with_control)
    set(_said " (${_compiler}: the control needs clang 21 or later on an ELF system, not made)")
endif()
message("sanitize-consumer: OK -- ${_cases} projects, each as wanted${_said}")
