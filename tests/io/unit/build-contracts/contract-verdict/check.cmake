# qb-io-test-unit-build-contract-verdict (Huly QB-1248): the build contracts' verdict, cmake/check_build_contract.cmake,
# judged on outputs planted here -- nothing compiled. A build contract passes when the verdict accepts its build: a
# verdict that accepted a unit that builds, a second error, another reason or an output it read nothing of would turn
# every contract green, and no contract could tell. Each case is a target of the fixture beside this file that prints
# its planted output and fails (`built` prints the expected error and succeeds); the verdict judges it as it judges a
# contract's, through a nested `cmake --build`, and the case passes only when the verdict says what it must, for the
# reason it must, about the output planted for it (a line naming the case, which the verdict prints with the output):
# - accepted: the one error the message matches, in GCC's form; coloured, as GCC writes it under Make or a forced Ninja
#   (the escape bytes must reach the verdict); MSVC's (`error C2338`); beside the instantiation context (of a type
#   named `ns::error::probe`), a note and a source excerpt whose code holds a label `error:`; ending with a backslash,
#   a note after it;
# - refused, each for its own reason: a target that builds, the expected error in its output (BUILT); the message
#   twice, or beside another error -- a plain one, one holding an unbalanced `]`, one after a template context holding
#   `[with T = int]`, a `fatal error`, one after a note that ends with a backslash, one holding `operator|`, GCC's
#   `sorry, unimplemented`, an `error:` that starts its line (the count);
#   another error alone, the message in a note beside another error, or only in a source excerpt -- code that, read as
#   a diagnostic, would be the error -- beside another (another reason); a failure that printed no error line, the
#   message as a warning, a `#warning` whose text holds `error:`, a severity word in a language the verdict does not
#   read, alone or beside a note and a remark whose text holds `; error:` and `error:` after their own word -- a
#   line's first diagnostic word is its severity, and a `;` splits no line (no error line read: a red the log
#   explains, never a pass);
# - built in the configuration it is asked (--config): in a multi-config fixture (Ninja Multi-Config: this tree's Ninja,
#   else one on the PATH) a target printing the expected error in the configuration asked and another in the default
#   one is accepted when that configuration is asked, and refused for the other error when none is (the premise).
# - a build that does not end: stopped at the verdict's LIMIT, what it started with it, and said to DID NOT END -- no
#   refusal, whatever error it printed before.
# Every output planted is judged, and only those. The bound of the contracts themselves (tests/shared/bounded.cmake) is
# held too, on one that does not end, one that ends and one that fails (hang.cmake).
# Where a timeout does not end what a child started (cmake/qbChildTimeout.cmake: CMake 3.29 to 4.1, and Windows) nothing
# that does not end is planted -- nothing would stop it. What is held there, and everywhere else by naming one of those
# to the scripts, is that neither the verdict nor a contract gives a bound: each says so, and runs once.
# The verdict's LANGUAGE=C cannot be held by a planted output (none is translated by it).
# The fixture's generator: this build's when it is Ninja or GNU make (their `FAILED:` and `*** [...] Error 1` are no
# error line); otherwise a Ninja found on the PATH -- MSBuild adds `error MSB8066` and NMake `fatal error U1077` to a
# custom command that fails (measured), and no other tool's output is taken to add none -- or none, and the entry is
# skipped and says so. CLICOLOR_FORCE=1 is set here, as the contracts' entries set it: without it Ninja strips the
# colours the coloured case plants. A multi-config fixture gets the one configuration CONFIG names.
#
#   cmake -DVERDICT=<qb>/cmake/check_build_contract.cmake -DWORK_DIR=<scratch directory> -DGENERATOR=<this build's>
#         [-DPLATFORM=..] [-DTOOLSET=..] [-DMAKE_PROGRAM=..] [-DCONFIG=..] -P check.cmake

cmake_minimum_required(VERSION 3.24)
include("${CMAKE_CURRENT_LIST_DIR}/../../../../shared/bounded.cmake")
qb_bounded_contract(110)

foreach(_required VERDICT WORK_DIR GENERATOR)
    if(NOT ${_required})
        message(FATAL_ERROR "build-contract-verdict: ${_required} is required")
    endif()
endforeach()
cmake_path(IS_ABSOLUTE WORK_DIR _bcv_absolute) # strict: `D:rel`, `/rel` on Windows and `~/rel` are not
if(NOT _bcv_absolute) # the fixture reads OUT_DIR from its own build directory
    message(FATAL_ERROR "build-contract-verdict: WORK_DIR must be an absolute path (${WORK_DIR})")
endif()
# What the entry made there before, and nothing else: WORK_DIR may be a directory a hand run names.
file(REMOVE_RECURSE "${WORK_DIR}/out" "${WORK_DIR}/build" "${WORK_DIR}/build-configs" "${WORK_DIR}/out.path"
     "${WORK_DIR}/contract.alive" "${WORK_DIR}/contract.alive.on" "${WORK_DIR}/contract.alive.go")
file(MAKE_DIRECTORY "${WORK_DIR}/out")
unset(ENV{CMAKE_TOOLCHAIN_FILE}) # every fresh build tree takes it (3.21 on): the fixture has no language to cross-build
qb_child_timeout(_ends 1 "build-contract-verdict") # whether a bound ends what was started, under this CMake
set(_unending)
set(_bounding)
if(_ends)
    set(_unending hanging)
    set(_bounding 3.28.9 4.2.0)
endif()
set(ENV{CLICOLOR_FORCE} 1)

set(_gen_args)
set(_fixture_generator "${GENERATOR}")
if(GENERATOR MATCHES "^(Ninja|Ninja Multi-Config|Unix Makefiles|MinGW Makefiles|MSYS Makefiles)$")
    list(APPEND _gen_args -G "${GENERATOR}")
    if(PLATFORM)
        list(APPEND _gen_args -A "${PLATFORM}")
    endif()
    if(TOOLSET)
        list(APPEND _gen_args -T "${TOOLSET}")
    endif()
    if(MAKE_PROGRAM)
        list(APPEND _gen_args "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}")
    endif()
    if(GENERATOR STREQUAL "Ninja Multi-Config" AND CONFIG)
        list(APPEND _gen_args "-DCMAKE_CONFIGURATION_TYPES=${CONFIG}") # a configuration the defaults may not hold
    endif()
else()
    find_program(_bcv_ninja NAMES ninja ninja-build)
    set(_bcv_runs 1)
    if(_bcv_ninja)
        execute_process(COMMAND "${_bcv_ninja}" --version RESULT_VARIABLE _bcv_runs OUTPUT_QUIET ERROR_QUIET)
    endif()
    if(NOT _bcv_ninja OR NOT _bcv_runs EQUAL 0)
        message("build-contract-verdict: SKIPPED -- the fixture is built with Ninja or GNU make (the ${GENERATOR} "
                "generator's tool is not known to add no error line of its own to a failed command), and no Ninja "
                "that runs is on the PATH")
        return()
    endif()
    list(APPEND _gen_args -G Ninja "-DCMAKE_MAKE_PROGRAM=${_bcv_ninja}")
    set(_fixture_generator "Ninja, found on the PATH (the ${GENERATOR} generator's tool is not used)")
endif()

# The planted outputs, each led by a line naming its case. MESSAGE is matched as a regular expression by the verdict:
# plain words.
set(_msg "the one message this contract expects")
set(_out "${WORK_DIR}/out")
string(ASCII 27 _esc)
set(_expected "unit.cpp:5:3: error: static assertion failed: ${_msg}\n")
set(_accepted one coloured msvc context trailing)
set(_refused twice beside bracket instance fatal continued piped sorry bare other noted quoted silent warned hashwarn
             semi translated)
# Each file written from quoted arguments alone: a list would drop the `;` and the brackets would hold it.
set(_c "contract-verdict case")
file(WRITE "${_out}/one.txt" "${_c} one\n" "${_expected}")
file(WRITE "${_out}/coloured.txt" "${_c} coloured\n"
     "${_esc}[01m${_esc}[Kunit.cpp:5:3:${_esc}[m${_esc}[K ${_esc}[01;31m${_esc}[Kerror: ${_esc}[m${_esc}[K"
     "static assertion failed: ${_msg}\n")
file(WRITE "${_out}/msvc.txt" "${_c} msvc\n" "unit.cpp(5,3): error C2338: static_assert failed: '${_msg}'\n")
file(WRITE "${_out}/context.txt" "${_c} context\n" "unit.cpp: In instantiation of 'struct ns::error::probe<int>':\n"
     "unit.cpp:8:16:   required from here\n" "${_expected}" "    5 |   retry: error: goto retry\n" "      |   ^~~~~\n"
     "unit.cpp:5:3: note: the expression evaluates to false\n")
file(WRITE "${_out}/trailing.txt" "${_c} trailing\n" "unit.cpp:5:3: error: static assertion failed: ${_msg} \\\n"
     "unit.cpp:3:9: note: in expansion of macro 'REFUSE'\n")
file(WRITE "${_out}/built.txt" "${_c} built\n" "${_expected}")
if(_ends)
    file(WRITE "${_out}/hanging.txt" "${_c} hanging\n" "${_expected}")
endif()
file(WRITE "${_out}/twice.txt" "${_c} twice\n" "${_expected}" "${_expected}")
file(WRITE "${_out}/beside.txt" "${_c} beside\n" "${_expected}"
     "unit.cpp:9:1: error: expected unqualified-id before 'return'\n")
file(WRITE "${_out}/bracket.txt" "${_c} bracket\n" "unit.cpp:4:12: error: expected ']' before ';' token\n"
     "${_expected}")
file(WRITE "${_out}/instance.txt" "${_c} instance\n"
     "unit.cpp: In instantiation of 'struct probe<T> [with T = int]':\n" "unit.cpp:8:16:   required from here\n"
     "${_expected}" "unit.cpp:9:1: error: expected primary-expression before 'return'\n")
file(WRITE "${_out}/fatal.txt" "${_c} fatal\n" "${_expected}"
     "unit.cpp:7:10: fatal error: missing.h: No such file or directory\n")
file(WRITE "${_out}/continued.txt" "${_c} continued\n" "${_expected}"
     "unit.cpp:3:9: note: in expansion of macro 'REFUSE' \\\n"
     "unit.cpp:9:1: error: expected primary-expression before 'return'\n")
file(WRITE "${_out}/piped.txt" "${_c} piped\n" "${_expected}"
     "unit.cpp:7:5: error: no match for 'operator|' (operand types are 'flags' and 'int')\n")
file(WRITE "${_out}/sorry.txt" "${_c} sorry\n" "${_expected}"
     "unit.cpp:7:5: sorry, unimplemented: non-trivial designated initializers not supported\n")
file(WRITE "${_out}/bare.txt" "${_c} bare\n" "${_expected}" "error: the toolchain stopped\n")
file(WRITE "${_out}/other.txt" "${_c} other\n" "unit.cpp:5:3: error: 'timer' was not declared in this scope\n")
file(WRITE "${_out}/noted.txt" "${_c} noted\n" "unit.cpp:2:8: note: ${_msg}\n"
     "unit.cpp:9:1: error: expected primary-expression before 'return'\n")
file(WRITE "${_out}/quoted.txt" "${_c} quoted\n" "unit.cpp:9:1: error: no member named 'timer' in 'session'\n"
     "    5 |   fail: error: ${_msg}\n" "      |   ^~~~\n")
file(WRITE "${_out}/silent.txt" "${_c} silent\n" "the build stopped: subcommand failed.\n")
file(WRITE "${_out}/warned.txt" "${_c} warned\n" "unit.cpp:5:3: warning: ${_msg}\n")
file(WRITE "${_out}/hashwarn.txt" "${_c} hashwarn\n" "unit.cpp:5:3: warning: #warning error: ${_msg} [-Wcpp]\n")
file(WRITE "${_out}/translated.txt" "${_c} translated\n" "unit.cpp:5:3: erreur: static assertion failed: ${_msg}\n")
file(WRITE "${_out}/semi.txt" "${_c} semi\n" "unit.cpp:5:3: erreur: static assertion failed: ${_msg}\n"
     "unit.cpp:3:9: note: in expansion of macro 'REFUSE'; error: ${_msg}\n"
     "unit.cpp:3:9: remark: not inlined: error: ${_msg}\n")

set(_cases ${_accepted} ${_refused})
list(JOIN _cases "|" _case_arg)
execute_process(COMMAND "${CMAKE_COMMAND}" -S "${CMAKE_CURRENT_LIST_DIR}/fixture" -B "${WORK_DIR}/build" ${_gen_args}
                        --no-warn-unused-cli "-DOUT_DIR=${_out}" "-DCASES=${_case_arg}"
                RESULT_VARIABLE _rc OUTPUT_VARIABLE _log ERROR_VARIABLE _log)
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "build-contract-verdict: the fixture did not configure (${_rc}):\n${_log}")
endif()

# What the verdict must say of each case: its own words (matched on its output with every run of blanks made one, so
# that CMake's folding of a long message does not matter); a refusal for another reason names the line it read.
set(_why_accepted "refused, its one error the expected one")
set(_why_built "BUILT -- the refusal it holds is gone")
foreach(_case twice beside bracket instance fatal continued piped sorry bare)
    set(_why_${_case} "failed with 2 errors, one expected")
endforeach()
set(_why_other "was refused for another reason: unit.cpp:5:3: error: 'timer' was not declared in this scope")
set(_why_noted "was refused for another reason: unit.cpp:9:1: error: expected primary-expression before 'return'")
set(_why_quoted "was refused for another reason: unit.cpp:9:1: error: no member named 'timer' in 'session'")
foreach(_case silent warned hashwarn semi translated)
    set(_why_${_case} "no error line was read")
endforeach()
set(_why_hanging "hanging DID NOT END")

set(_config_arg)
if(CONFIG)
    set(_config_arg "-DCONFIG=${CONFIG}")
endif()
set(_wrong "") # a string, not a list: an output holds `;` and square brackets, which a list would split or keep open
set(_judged)
set(_bounds 2 8 25) # for what does not end, in seconds: the next one where a busy host had not begun it by then
foreach(_case IN LISTS _accepted _refused ITEMS built ${_unending})
    set(_limits 0) # the verdict's own
    if(_case STREQUAL "hanging")
        set(_limits ${_bounds})
    endif()
    foreach(_seconds IN LISTS _limits)
        execute_process(COMMAND "${CMAKE_COMMAND}" "-DBUILD_DIR=${WORK_DIR}/build" "-DTARGET=${_case}" ${_config_arg}
                                "-DMESSAGE=${_msg}" -DLIMIT=${_seconds} -P "${VERDICT}"
                        RESULT_VARIABLE _rc OUTPUT_VARIABLE _said ERROR_VARIABLE _said)
        if(EXISTS "${_out}/hanging.alive.on")
            break()
        endif()
    endforeach()
    list(APPEND _judged ${_case})
    string(REGEX REPLACE "[ \t\r\n]+" " " _flat "${_said}")
    if(_case IN_LIST _accepted)
        set(_why "${_why_accepted}")
    else()
        set(_why "${_why_${_case}}")
    endif()
    if(_why STREQUAL "") # string(FIND) finds an empty string anywhere: a case with no reason would pass any refusal
        message(FATAL_ERROR "build-contract-verdict: the case ${_case} has no reason to be judged by")
    endif()
    string(FIND "${_flat}" "${_why}" _says_why)
    string(FIND "${_said}" "contract-verdict case ${_case}" _saw_planted)
    if(_saw_planted EQUAL -1 AND NOT _case STREQUAL "hanging") # Ninja prints what a command says when it ends
        string(APPEND _wrong "\n${_case}: its planted output never reached the verdict (rc ${_rc}):\n${_said}")
    elseif(_case IN_LIST _accepted AND NOT _rc EQUAL 0)
        string(APPEND _wrong "\n${_case} (to be accepted) -- refused, rc ${_rc}:\n${_said}")
    elseif(NOT _case IN_LIST _accepted AND _rc EQUAL 0)
        string(APPEND _wrong "\n${_case} (to be refused: ${_why}) -- ACCEPTED:\n${_said}")
    elseif(_says_why EQUAL -1)
        string(APPEND _wrong "\n${_case} (to be judged: ${_why}) -- judged otherwise, rc ${_rc}:\n${_said}")
    endif()
    if(_case STREQUAL "coloured") # the planted sequence itself: Ninja colours its own `FAILED:` under CLICOLOR_FORCE
        string(FIND "${_said}" "${_esc}[01;31m${_esc}[Kerror" _saw_colour)
        if(_saw_colour EQUAL -1)
            string(APPEND _wrong "\ncoloured: its colours did not reach the verdict -- the strip was not exercised")
        endif()
    endif()
endforeach()
# Every output planted was judged, and every case judged was planted: a case dropped from the lists above, its output
# and its reason kept, would otherwise go unnoticed.
# The directory's own `[`, `*` and `?` -- a build path may hold them -- are escaped, or the glob reads them as a pattern
# and finds nothing (a binary directory holding `[x]`). The path globbed is the one the outputs were
# written through, as the system resolved it (on POSIX the directory's physical path), which a child cmake run in it
# reads as its working directory and writes to a file (cwd.cmake): nothing of it is decoded on the way (a console code
# page mangled a path holding `é` read from the child's output). file(TO_CMAKE_PATH) splits a POSIX
# path at `:`; the glob walks no `.` or `..` that follows a pattern character; cmake_path(NORMALIZE), and
# file(REAL_PATH) under the policies of 3.24 (CMP0152 is 3.28's), collapse a `<symlink>/..` before resolving the
# symlink, elsewhere than the kernel.
execute_process(COMMAND "${CMAKE_COMMAND}" -E env --unset=PWD --
                        "${CMAKE_COMMAND}" "-DFILE=${WORK_DIR}/out.path" -P "${CMAKE_CURRENT_LIST_DIR}/cwd.cmake"
                WORKING_DIRECTORY "${_out}" RESULT_VARIABLE _rc OUTPUT_VARIABLE _log ERROR_VARIABLE _log)
set(_out_cmake "")
if(_rc EQUAL 0 AND EXISTS "${WORK_DIR}/out.path")
    file(READ "${WORK_DIR}/out.path" _out_cmake)
endif()
if(NOT _rc EQUAL 0 OR NOT IS_DIRECTORY "${_out_cmake}")
    message(FATAL_ERROR "build-contract-verdict: the output directory's physical path was not read (${_rc}): "
                        "'${_out_cmake}'\n${_log}")
endif()
string(REGEX REPLACE "([[*?])" "[\\1]" _out_glob "${_out_cmake}")
file(GLOB _planted RELATIVE "${_out_cmake}" "${_out_glob}/*.txt")
list(TRANSFORM _planted REPLACE "\\.txt$" "")
list(SORT _planted)
set(_judged_sorted ${_judged})
list(SORT _judged_sorted)
if(NOT _accepted OR NOT _refused OR NOT "${_planted}" STREQUAL "${_judged_sorted}")
    message(FATAL_ERROR "build-contract-verdict: the cases judged (${_judged_sorted}) are not the outputs planted "
                        "(${_planted})")
endif()

# The verdict's --config: a multi-config fixture (Ninja Multi-Config) whose `configured` target prints the expected
# error in the configuration asked, Wanted, and another error in the default one, Plain (the first listed): asked
# Wanted, the verdict must accept it; asked nothing, it must refuse it for that other error -- the premise, without
# which a verdict that dropped --config would pass. The Ninja is this
# tree's own under a Ninja generator, else one found on the PATH; one that does not run, older than Ninja
# Multi-Config's 1.10, or none, leaves the configuration not held, which the last line says.
set(_mc_ninja "")
if(GENERATOR MATCHES "^Ninja" AND MAKE_PROGRAM)
    set(_mc_ninja "${MAKE_PROGRAM}")
else()
    find_program(_bcv_ninja_mc NAMES ninja ninja-build)
    if(_bcv_ninja_mc)
        set(_mc_ninja "${_bcv_ninja_mc}")
    endif()
endif()
set(_config_check "the configuration asked: not held (no Ninja on the PATH)")
if(_mc_ninja)
    execute_process(COMMAND "${_mc_ninja}" --version RESULT_VARIABLE _rc OUTPUT_VARIABLE _mc_version ERROR_QUIET
                    OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT _rc EQUAL 0)
        set(_config_check "the configuration asked: not held (${_mc_ninja} does not run)")
        set(_mc_ninja "")
    elseif(_mc_version VERSION_LESS 1.10)
        set(_config_check "the configuration asked: not held (Ninja ${_mc_version}: Ninja Multi-Config needs 1.10)")
        set(_mc_ninja "")
    endif()
endif()
if(_mc_ninja)
    file(WRITE "${_out}/configured-Wanted.txt" "${_c} configured\n" "${_expected}")
    file(WRITE "${_out}/configured-Plain.txt" "${_c} configured\n"
         "unit.cpp:5:3: error: built in the default configuration, not the one asked\n")
    execute_process(COMMAND "${CMAKE_COMMAND}" -S "${CMAKE_CURRENT_LIST_DIR}/fixture" -B "${WORK_DIR}/build-configs"
                            -G "Ninja Multi-Config" "-DCMAKE_MAKE_PROGRAM=${_mc_ninja}" --no-warn-unused-cli
                            "-DOUT_DIR=${_out}" "-DCONFIG_TYPES=Plain|Wanted" -DCONFIG_CASE=configured
                    RESULT_VARIABLE _rc OUTPUT_VARIABLE _log ERROR_VARIABLE _log)
    if(NOT _rc EQUAL 0)
        message(FATAL_ERROR "build-contract-verdict: the multi-config fixture did not configure (${_rc}):\n${_log}")
    endif()
    foreach(_asked Wanted default)
        set(_asked_arg)
        set(_why "was refused for another reason: unit.cpp:5:3: error: built in the default configuration")
        if(_asked STREQUAL "Wanted")
            set(_asked_arg -DCONFIG=Wanted)
            set(_why "${_why_accepted}")
        endif()
        execute_process(COMMAND "${CMAKE_COMMAND}" "-DBUILD_DIR=${WORK_DIR}/build-configs" -DTARGET=configured
                                ${_asked_arg} "-DMESSAGE=${_msg}" -P "${VERDICT}"
                        RESULT_VARIABLE _rc OUTPUT_VARIABLE _said ERROR_VARIABLE _said)
        string(REGEX REPLACE "[ \t\r\n]+" " " _flat "${_said}")
        string(FIND "${_flat}" "${_why}" _says_why)
        string(FIND "${_said}" "contract-verdict case configured" _saw_planted)
        if(_saw_planted EQUAL -1 OR _says_why EQUAL -1 OR (_asked STREQUAL "Wanted" AND NOT _rc EQUAL 0))
            string(APPEND _wrong "\nconfigured, asked ${_asked} (to be judged: ${_why}) -- rc ${_rc}:\n${_said}")
        endif()
    endforeach()
    set(_config_check "the configuration asked held (Ninja Multi-Config, ${_mc_ninja})")
endif()

# A contract's own bound: hang.cmake as one, its command line holding what a list would split, its output read as
# CTest reads it.
set(_hang "${CMAKE_CURRENT_LIST_DIR}/hang.cmake")
unset(ENV{QB_CONTRACT_UNDER_A_BOUND}) # this contract's own: a contract started here gets its own bound
set(_why_pass "said: a;b[c")
set(_why_fail "hang.cmake: failed (1), for what is said above")
set(_ending)
if(_ends)
    set(_ending pass fail never)
endif()
foreach(_case IN LISTS _ending)
    set(_limits 60)
    if(_case STREQUAL "never")
        set(_limits ${_bounds})
    endif()
    foreach(_seconds IN LISTS _limits)
        execute_process(COMMAND "${CMAKE_COMMAND}" "-DALIVE=${WORK_DIR}/contract.alive" -DCONTRACT=${_seconds}
                                "-DSAYS=a;b[c" -DENDS=${_case} -P "${_hang}"
                        RESULT_VARIABLE _rc OUTPUT_VARIABLE _said ERROR_VARIABLE _said)
        set(_why_never "hang.cmake: DID NOT END -- ${_seconds} s are over")
        if(EXISTS "${WORK_DIR}/contract.alive.on")
            break()
        endif()
    endforeach()
    string(REGEX REPLACE "[ \t\r\n]+" " " _flat "${_said}")
    string(FIND "${_flat}" "${_why_pass}" _says)
    string(FIND "${_flat}" "${_why_${_case}}" _says_why)
    if(_says EQUAL -1 OR _says_why EQUAL -1 OR (_case STREQUAL "pass" AND NOT _rc EQUAL 0)
       OR (NOT _case STREQUAL "pass" AND _rc EQUAL 0))
        string(APPEND _wrong "\na contract to end: ${_case} (to say: ${_why_${_case}}) -- rc ${_rc}:\n${_said}")
    endif()
endforeach()
# Both runs were stopped: a child of theirs that is still there now writes its file.
if(_ends)
    file(TOUCH "${_out}/hanging.alive.go" "${WORK_DIR}/contract.alive.go")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 3)
    foreach(_alive "${_out}/hanging.alive" "${WORK_DIR}/contract.alive")
        if(NOT EXISTS "${_alive}.on")
            string(APPEND _wrong "\n${_alive}.on: the run was stopped before it started a child, so its end proves "
                                 "nothing")
        elseif(EXISTS "${_alive}")
            string(APPEND _wrong "\n${_alive}: a child of a run that was stopped went on")
        endif()
    endforeach()
endif()
# No bound where a timeout would not end what a child started: a contract runs once, as it is -- what it says of its
# end is its own, not a bound's -- and the verdict judges as without one. Each says that it gives none, and for what.
# The first and the last release that are named so, and one between, and Windows; where a bound is given, the releases
# on either side too, which keep it.
set(_no_bound "no bound of its own -- CMake")
foreach(_as_of 3.29.0 3.31.6 4.1.9 Windows)
    string(REPLACE "Windows" "on Windows" _for "${_as_of}")
    foreach(_case pass fail)
        execute_process(COMMAND "${CMAKE_COMMAND}" -DCONTRACT=60 -DQB_CHILD_TIMEOUT_AS_OF=${_as_of} "-DSAYS=a;b[c"
                                -DENDS=${_case} -P "${_hang}"
                        RESULT_VARIABLE _rc OUTPUT_VARIABLE _said ERROR_VARIABLE _said)
        string(REGEX REPLACE "[ \t\r\n]+" " " _flat "${_said}")
        string(FIND "${_flat}" "hang.cmake: ${_no_bound} ${_for} " _says)
        string(FIND "${_flat}" "${_why_pass}" _says_its_own)
        string(FIND "${_flat}" "for what is said above" _under_a_bound)
        if(_says EQUAL -1 OR _says_its_own EQUAL -1 OR NOT _under_a_bound EQUAL -1
           OR (_case STREQUAL "pass" AND NOT _rc EQUAL 0) OR (_case STREQUAL "fail" AND _rc EQUAL 0))
            string(APPEND _wrong "\na contract that has no bound to give (as CMake ${_as_of}): ${_case} -- rc ${_rc}:\n"
                                 "${_said}")
        endif()
    endforeach()
endforeach()
# The same, named in the environment, as a whole run names it (`QB_CHILD_TIMEOUT_AS_OF=<version> ctest ...`): a
# release that does not exist, so that no CMake that runs is taken for it.
set(_run_as_of "$ENV{QB_CHILD_TIMEOUT_AS_OF}")
set(ENV{QB_CHILD_TIMEOUT_AS_OF} 4.1.9)
execute_process(COMMAND "${CMAKE_COMMAND}" -DCONTRACT=60 "-DSAYS=a;b[c" -DENDS=pass -P "${_hang}"
                RESULT_VARIABLE _rc OUTPUT_VARIABLE _said ERROR_VARIABLE _said)
unset(ENV{QB_CHILD_TIMEOUT_AS_OF})
if(_run_as_of)
    set(ENV{QB_CHILD_TIMEOUT_AS_OF} "${_run_as_of}")
endif()
string(REGEX REPLACE "[ \t\r\n]+" " " _flat "${_said}")
string(FIND "${_flat}" "hang.cmake: ${_no_bound} 4.1.9 " _says)
if(_says EQUAL -1 OR NOT _rc EQUAL 0)
    string(APPEND _wrong "\na contract whose run is named a CMake that gives no bound (4.1.9, in the environment) -- "
                         "rc ${_rc}:\n${_said}")
endif()
# A contract that starts a contract: the question is asked once for both and said once -- what a contract started says
# is read by the one that started it (installed-quic-openssl's consumers) -- and it leaves nothing in the scope of
# either, which hang.cmake refuses by itself. With no bound to give, as with one.
foreach(_as_of 3.29.0 3.31.6 4.1.9 Windows ${_bounding})
    execute_process(COMMAND "${CMAKE_COMMAND}" -DCONTRACT=60 -DQB_CHILD_TIMEOUT_AS_OF=${_as_of} "-DSAYS=a;b[c"
                            -DENDS=starts-one -P "${_hang}"
                    RESULT_VARIABLE _rc OUTPUT_VARIABLE _said ERROR_VARIABLE _said)
    string(REGEX MATCHALL "${_no_bound}" _times "${_said}")
    list(LENGTH _times _times)
    string(FIND "${_said}" "said: second" _second)
    set(_once 1)
    if(_as_of IN_LIST _bounding)
        set(_once 0)
    endif()
    if(NOT _rc EQUAL 0 OR NOT _times EQUAL _once OR _second EQUAL -1)
        string(APPEND _wrong "\na contract that starts a contract (as ${_as_of}): said ${_times} time(s) that it gives "
                             "no bound, ${_once} wanted -- rc ${_rc}:\n${_said}")
    endif()
endforeach()
foreach(_as_of IN LISTS _bounding)
    execute_process(COMMAND "${CMAKE_COMMAND}" -DCONTRACT=60 -DQB_CHILD_TIMEOUT_AS_OF=${_as_of} "-DSAYS=a;b[c"
                            -DENDS=fail -P "${_hang}"
                    RESULT_VARIABLE _rc OUTPUT_VARIABLE _said ERROR_VARIABLE _said)
    string(REGEX REPLACE "[ \t\r\n]+" " " _flat "${_said}")
    string(FIND "${_flat}" "${_no_bound}" _says)
    string(FIND "${_flat}" "${_why_fail}" _under_a_bound)
    if(NOT _says EQUAL -1 OR _under_a_bound EQUAL -1 OR _rc EQUAL 0)
        string(APPEND _wrong "\na contract that has a bound to give (as CMake ${_as_of}): fail -- rc ${_rc}:\n${_said}")
    endif()
endforeach()
list(GET _accepted 0 _case)
execute_process(COMMAND "${CMAKE_COMMAND}" "-DBUILD_DIR=${WORK_DIR}/build" "-DTARGET=${_case}" ${_config_arg}
                        "-DMESSAGE=${_msg}" -DQB_CHILD_TIMEOUT_AS_OF=3.31.6 -P "${VERDICT}"
                RESULT_VARIABLE _rc OUTPUT_VARIABLE _said ERROR_VARIABLE _said)
string(FIND "${_said}" "check_build_contract: ${_no_bound} 3.31.6" _says)
if(_says EQUAL -1 OR NOT _rc EQUAL 0)
    string(APPEND _wrong "\nthe verdict that has no bound to give, on ${_case} (accepted above) -- rc ${_rc}:\n"
                         "${_said}")
endif()

list(LENGTH _accepted _n_accepted)
list(LENGTH _refused _n_refused)
list(LENGTH _judged _n_judged)
if(NOT _wrong STREQUAL "")
    message(FATAL_ERROR "build-contract-verdict: the verdict judged wrong:${_wrong}")
endif()
set(_bound_check "`hanging` refused as a build that did not end, a contract's own bound held")
if(NOT _ends)
    set(_bound_check "nothing that does not end planted, no bound being given here (CMake ${CMAKE_VERSION})")
endif()
message(STATUS "build-contract-verdict: ${_n_judged} cases -- ${_n_accepted} accepted, ${_n_refused} refused for their "
               "reason, `built` refused as built, the fixture built with ${_fixture_generator}; ${_config_check}; "
               "${_bound_check}; no bound given where a timeout would not end what was started")
