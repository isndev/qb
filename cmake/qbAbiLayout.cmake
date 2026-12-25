# qbAbiLayout.cmake -- the compiled layout oracle of the build-mode macros (Huly QB-1284).
#
# Included from qbFunctions.cmake, last, beside qbRuntimeDlls.cmake, qbSymbolPrefix.cmake and qbBuildContract.cmake:
# appending keeps every line of qbFunctions.cmake that the docs cite where it was.
#
# A header must not change a record's layout with a build-mode macro (NDEBUG, _DEBUG, DEBUG, the optimizer's
# __OPTIMIZE__, __OPTIMIZE_SIZE__, __NO_INLINE__): a library built in one mode and a consumer in another then disagree
# on every object between them. scripts/check-abi-layout-modes.py compiles ONE translation unit of a library's headers in
# seven modes, each a build (-DNDEBUG -O2, -O0, -DNDEBUG -Os: CMake's four configurations; -D_DEBUG, -DDEBUG and both at
# -O0; -O2 without NDEBUG), the control expecting what the compiler predefines in each, with
# clang's dump of every complete record's layout, canonical types, and probes of the enumerations the records' members
# hold (through decltype of the member), and compares the layouts record by record -- after a planted positive control
# that must come out exactly. Every record present in every mode that differs is a finding, whoever owns it; so is a
# record of a project namespace that exists in some modes only -- a template specialization too, whether a mode
# selects it or only those modes instantiate it (the safe side: the finding says the way out) --, and a member that
# may be an enumeration and that no probe reaches. It is the authority for the layouts the TU lays out, and its reach
# is the compiler's: with BODY_FLOOR, the AST of the same compile names every body of the tree's headers that becomes a
# record only by instantiation, and one that can hold storage and is laid out in no mode it is defined in fails the
# entry (below); scripts/check-abi-macro-split.py, the reader of qb's own headers' text (not the vendored ones), is the
# early warning.
# A vtable is NOT compared: clang lays one out only for code generation, none under -fsyntax-only, and a virtual
# function added to a class that already has a vtable moves no byte of its record -- the text reader refuses the line
# that adds it under a build-mode conditional in qb's own headers, unless a reason is pinned to it (the docstring).
#
#   qb_add_abi_layout_test(MODULE <module> NAME <name> TARGET <target> FLOOR <n>
#                          [HEADERS <header>...] [INCLUDE_ROOT <dir> TREES <subdirectory>...] [EXCLUDE <regex>...]
#                          [NAMESPACES <namespace>...] [LABELS <label>...] [SELF_TEST]
#                          [INSTANTIATIONS <header>] [NOT_LAID_OUT <file>] [DEFAULT_ARGUMENTS <file>] [BODY_FLOOR <n>]
#                          [FLOORS <file> [REQUIRE_FLOORS <bool>]])
#
# The entry is <module>-test-unit-<name>. The TU includes HEADERS (as `#include <header>`, in order), then every .h and
# .hpp under INCLUDE_ROOT/<subdirectory> of each of TREES, sorted, less those an EXCLUDE regex matches in the path
# relative to INCLUDE_ROOT -- an EXCLUDE that matches nothing fails the entry. Its flags are TARGET's own, read when the
# build is generated (the list below, in the body); the script itself sets each mode's macros, after them. FLOOR is
# the number of records of the project's namespaces (NAMESPACES, default qb -- the namespace of qb and of every qbm
# module; qb's own call adds the vendored nanolog, ska and uuids) the compare must reach in every mode: under it, the
# entry fails, and so does a mode the headers do not compile in. A qbm module calls it for its own headers with its own
# target and qb's namespaces, whose vendored records its headers reach too -- qb_add_abi_layout_test(MODULE qbm-http
# NAME abi-layout-modes TARGET qbm-http INCLUDE_ROOT <its src> TREES qbm/http NAMESPACES qb nanolog ska uuids FLOOR
# <n>) -- once qb is configured (this file is qb's source tree's, never installed). A class template has no layout until a
# specialization of it is laid out, nor a member class until one of its own is: BODY_FLOOR turns the census on -- the
# compiler's AST of the TU, read in every mode, names each body of the tree's headers that becomes a record only by
# instantiation (a class template's definition, a partial specialization, a member template, a member class of one, by
# the place of its definition) and what it holds; one that holds a data member, a base, a virtual function or an
# alignment in some mode and is laid out in no mode it is defined in fails the entry, saying what to add, and so do
# fewer such bodies laid out than BODY_FLOOR. INSTANTIATIONS names the header, of the test tree, included after the
# tree's, that lays them out with stub arguments (qb's call: tests/core/unit/build-contracts/abi-layout/
# instantiations.h) and instantiates whole every specialization keyed by its stubs that has a virtual function (the
# census checks that too). DEFAULT_ARGUMENTS names the list of the tree's class and alias templates with a default
# template argument, `<header> <qualified name> <use> [<fact> ...]`: the run writes each use (the template with every
# default left out) and fails where what it names differs between modes. NOT_LAID_OUT names the list of the bodies no
# record can be made from (`<header>:<line> <qualified name> <digest> -- <reason>`): one that names no body holding
# storage, one laid out, or one whose body's lines lost its digest, fails the entry. It needs INCLUDE_ROOT, where a
# body's place is read. A module's call gives its own. FLOORS, in
# place of FLOOR and BODY_FLOOR, names the floors MEASURED in each configuration (scripts/abi-layout-floors.py prints
# the file): the script takes the row of the configuration the COMPILER and its standard library say -- the standard,
# SSL, compression, logging, the jthread and the `expected` the headers use, asked with the release mode's flags --,
# never the build system's idea of it; a configuration with no row is not checked, said among the run's first lines
# and in its last, unless REQUIRE_FLOORS is true: then it fails, naming the key and the command (qb's registration
# passes its option QB_ABI_LAYOUT_REQUIRE_FLOORS, OFF unless the cmake workflow's four clang rows turn it ON).
# SELF_TEST registers <module>-test-unit-<name>-refusals-<i>-of-8 beside it, eight entries: the script's --self-test
# --shard i/8, the self-test dealt to eight (each under two thirds of its TIMEOUT, measured below), its refusals on
# planted cases (a missing compiler, a mode that does not compile, a floor not met, an exclusion that excludes nothing,
# an enumeration no probe reaches, a probe that names another entity, the census and the body floor, a header entered by
# two spellings of its path, a compiler that dumps nothing, one blind to the macros, under which the control must fail;
# the flags a target may carry, a -DNDEBUG and a warning made an error; on macOS two architectures) with the same
# compiler and flags -- qb's call has it.
#
# Where it cannot run, the entry is registered all the same and SKIPS, saying why: a compiler that is not clang (GCC,
# MSVC), a compiler on the Microsoft ABI -- clang-cl, or clang++ on an MSVC target, by CMAKE_CXX_SIMULATE_ID: their
# layouts are dumped in another format, and _DEBUG selects MSVC's standard library's own layouts --, no Python 3.9. A
# clang that does not take -Xclang -fdump-record-layouts-complete makes the script exit 77, a skip too, and so does a
# clean compare whose census the compiler's AST dumper crashed on (Apple clang 21 on qbm-http's headers). PROCESSORS and
# the script's --jobs are the machine's logical cores, seven at most -- one compiler a mode at once, never more than
# the cores; TIMEOUT 300: two compiles a mode, once per architecture.
#
# qb_add_debug_macro_build_test (below) registers the other half of the DEBUG macro's contract: every unit of a
# library compiled -- for syntax -- with DEBUG defined, as a parent that embeds the library at directory scope does.

# Script mode: the check of qb_add_debug_macro_build_test (below), every unit the entry lists.
if(CMAKE_SCRIPT_MODE_FILE AND DEFINED QB_DEBUG_MACRO_UNITS)
    # `cmake -P` sets no policy: CMake 3.x then takes each one's OLD behaviour (`IN_LIST` is no operator, CMP0057),
    # CMake 4 has none older than 3.5 -- so a check green on CMake 4 failed on every 3.x runner. The project's floor.
    cmake_minimum_required(VERSION 3.24)
    # Every exit of the check leaves nothing: its working directory (_qb_dm_cwd, below) and that directory's lock are
    # removed, then the failure said -- one way out (_qb_dm_fail), used by every failure of this mode.
    function(_qb_dm_leave)
        if(_qb_dm_cwd)
            file(REMOVE_RECURSE "${_qb_dm_cwd}")
            file(LOCK "${_qb_dm_cwd}.lock" RELEASE)
            file(REMOVE "${_qb_dm_cwd}.lock")
        endif()
    endfunction()
    function(_qb_dm_fail)
        _qb_dm_leave()
        set(_said "")
        math(EXPR _last "${ARGC} - 1")
        foreach(_i RANGE 0 ${_last})
            string(APPEND _said "${ARGV${_i}}")
        endforeach()
        message(FATAL_ERROR "${_said}")
    endfunction()
    # One file's flags, one argument a line (`SHELL:a b` split as a shell would), less every definition of NDEBUG.
    function(_qb_dm_read_flags _file _out)
        if(NOT EXISTS "${_file}")
            _qb_dm_fail("debug-macro build: no flags file ${_file} (the configuration tested is not one built)")
        endif()
        file(STRINGS "${_file}" _lines ENCODING UTF-8) # a path may hold any character: read whole, not cut at one
        set(_flags "")
        set(_drop_next FALSE)
        foreach(_line IN LISTS _lines)
            if(_line MATCHES "^SHELL:(.*)$")
                separate_arguments(_split NATIVE_COMMAND "${CMAKE_MATCH_1}")
            else()
                set(_split "${_line}")
            endif()
            foreach(_arg IN LISTS _split)
                if(_drop_next)
                    set(_drop_next FALSE)
                    if(_arg MATCHES "^NDEBUG(=.*)?$")
                        continue()
                    endif()
                    list(APPEND _flags "${_held}")
                endif()
                if(_arg MATCHES "^[-/]DNDEBUG(=.*)?$")
                    continue()
                elseif(_arg MATCHES "^[-/]D$")
                    set(_drop_next TRUE)
                    set(_held "${_arg}")
                    continue()
                endif()
                list(APPEND _flags "${_arg}")
            endforeach()
        endforeach()
        set(${_out} "${_flags}" PARENT_SCOPE)
    endfunction()
    # A compile of the Microsoft kind (cl, clang-cl) is given no debug-information option: /Zi, /ZI, /Z7, /FS and
    # every /Fd<...>, in either spelling (`-Zi`), exact tokens -- /Zs, /Zc:..., /Zp<n>, /Zl, /Zo, /Fo, /FI, /FA and
    # the rest are kept. They define no macro, a syntax check has no object to describe, and /Zi with no /Fd opens
    # the default program database, vc140.pdb, in the working directory: two checks at once on one database fail
    # (C1041, Windows' Debug presets), and a check must never write into a build's products. A token that is the
    # ARGUMENT of the option before it is no option, whatever it begins with (`-imsvc /Fdata/sdk/include`, clang-cl on
    # a POSIX host): the options that take their argument separate are cl's (Microsoft's documentation: /D /U /I /FI
    # /AI /external:I /Tc /Tp /link) and clang-cl's (`clang-cl /?` of LLVM 22: those, /imsvc /o /diasdkdir
    # /vctoolsdir /vctoolsversion /winsdkdir /winsdkversion /winsysroot in either spelling, and -Xclang -Xclangas
    # -Xcuda-ptxas -Xflang -Xlinker -mllvm -darwin-target-variant -meabi -mthread-model -resource-dir -vfsoverlay -x
    # -G).
    string(CONCAT _qb_dm_separate
                  "^[-/](D|U|I|FI|AI|external:I|Tc|Tp|link|imsvc|o|diasdkdir|vctoolsdir|vctoolsversion|winsdkdir|"
                  "winsdkversion|winsysroot)$|^-(Xclang|Xclangas|Xcuda-ptxas|Xflang|Xlinker|mllvm|"
                  "darwin-target-variant|meabi|mthread-model|resource-dir|vfsoverlay|x|G)$")
    function(_qb_dm_no_debug_information _flags _out)
        set(_kept "")
        set(_argument FALSE)
        foreach(_arg IN LISTS _flags)
            if(_argument) # the argument of the option before it
                list(APPEND _kept "${_arg}")
                set(_argument FALSE)
            elseif(NOT _arg MATCHES "^[-/](Zi|ZI|Z7|FS|Fd.*)$")
                list(APPEND _kept "${_arg}")
                if(_arg MATCHES "${_qb_dm_separate}")
                    set(_argument TRUE)
                endif()
            endif()
        endforeach()
        set(${_out} "${_kept}" PARENT_SCOPE)
    endfunction()
    # One unit checked for syntax, in a working directory of the check's own (_qb_dm_cwd): what a compiler writes beside
    # its working directory -- a program database, a listing, browse information -- lands there, never in a build
    # directory, nor in one another check shares. A relative path in a unit's flags was never the build's: the check ran
    # in its ctest entry's directory, never where Ninja (the build's root) or Visual Studio (the project's directory)
    # compiles; CMake writes the include directories absolute. A compiler that says it ignored an option (cl's D9002 on
    # a GNU option, a GNU driver's "unknown argument") did not do what was asked -- it may have compiled and linked: a
    # failure. The check ends within 280 s, under its entry's CTest TIMEOUT: a compile that does not is stopped and said
    # (by CTest alone, under a CMake whose timeout would not end what the compiler started: qbChildTimeout.cmake).
    string(TIMESTAMP _qb_dm_from "%s")
    include("${CMAKE_CURRENT_LIST_DIR}/qbChildTimeout.cmake")
    function(_qb_dm_compile _compiler _syntax _flags _source _rc _text)
        string(TIMESTAMP _now "%s")
        math(EXPR _left "280 - (${_now} - ${_qb_dm_from})")
        if(_left LESS 1)
            set(_left 1)
        endif()
        qb_child_timeout(_bound ${_left} "debug-macro build")
        execute_process(COMMAND "${_compiler}" ${_flags} -UNDEBUG -DDEBUG=1 -w ${_syntax} "${_source}"
                        WORKING_DIRECTORY "${_qb_dm_cwd}" ${_bound}
                        RESULT_VARIABLE _result OUTPUT_VARIABLE _output ERROR_VARIABLE _output)
        if(_result MATCHES "timeout")
            _qb_dm_fail("debug-macro build: DID NOT END -- 280 s are over, at ${_source}")
        endif()
        if(_output MATCHES "D9002|[Ii]gnoring unknown option|unknown argument|unrecognized command[- ]line option")
            set(_result "an option ignored")
        endif()
        set(${_rc} "${_result}" PARENT_SCOPE)
        set(${_text} "${_output}" PARENT_SCOPE)
    endfunction()

    file(STRINGS "${QB_DEBUG_MACRO_UNITS}" _dm_units ENCODING UTF-8)
    if(NOT _dm_units)
        _qb_dm_fail("debug-macro build: no unit listed in ${QB_DEBUG_MACRO_UNITS}")
    endif()
    set(_dm_failed "")
    set(_dm_controlled "")
    # The check's working directory, cwd-<random> under its own directory, locked BEFORE it exists (cwd-<random>.lock,
    # held while this process lives, released by the system when it dies). What a killed check left -- a cwd-* whose
    # lock this check takes at once -- is removed first; one whose lock a live check holds (two entries run at once) is
    # never touched. Why that never removes a live check's directory: a check takes its lock before it makes its
    # directory and keeps it to its end, so a live directory's lock is never free; the system frees a dead check's
    # lock, so what a killed check left is always swept. The START is one check at a time (start.lock, waited for):
    # between a lock file's creation and its lock another check's sweep would see it free -- two checks starting at
    # once under one directory, one of them refused (1 run in 1200). The directory's path is made
    # literal for the glob: `[`, `*` and `?` in it are glob characters (a build under `build[x64]` swept nothing).
    string(RANDOM LENGTH 12 _qb_dm_random)
    set(_dm_cwd "${QB_DEBUG_MACRO_DIR}/cwd-${_qb_dm_random}")
    file(MAKE_DIRECTORY "${QB_DEBUG_MACRO_DIR}")
    file(LOCK "${QB_DEBUG_MACRO_DIR}/start.lock" GUARD PROCESS TIMEOUT 300 RESULT_VARIABLE _dm_started)
    if(NOT _dm_started EQUAL 0)
        _qb_dm_fail("debug-macro build: the check cannot take its start lock ${QB_DEBUG_MACRO_DIR}/start.lock: "
                    "${_dm_started}")
    endif()
    file(LOCK "${_dm_cwd}.lock" GUARD PROCESS TIMEOUT 0 RESULT_VARIABLE _dm_locked)
    if(NOT _dm_locked EQUAL 0)
        _qb_dm_fail("debug-macro build: the check cannot lock its working directory ${_dm_cwd}: ${_dm_locked}")
    endif()
    set(_qb_dm_cwd "${_dm_cwd}")
    string(REGEX REPLACE "([][*?])" "[\\1]" _dm_literal "${QB_DEBUG_MACRO_DIR}")
    file(GLOB _dm_left LIST_DIRECTORIES true "${_dm_literal}/cwd-*")
    foreach(_dm_one IN LISTS _dm_left)
        string(REGEX REPLACE "\\.lock$" "" _dm_one "${_dm_one}")
        if(_dm_one STREQUAL _qb_dm_cwd OR NOT EXISTS "${_dm_one}.lock" AND NOT IS_DIRECTORY "${_dm_one}")
            continue()
        endif()
        file(LOCK "${_dm_one}.lock" GUARD PROCESS TIMEOUT 0 RESULT_VARIABLE _dm_free)
        if(_dm_free EQUAL 0)  # no live check holds it
            file(REMOVE_RECURSE "${_dm_one}")
            file(LOCK "${_dm_one}.lock" RELEASE)
            file(REMOVE "${_dm_one}.lock")
        endif()
    endforeach()
    file(MAKE_DIRECTORY "${_qb_dm_cwd}")
    file(LOCK "${QB_DEBUG_MACRO_DIR}/start.lock" RELEASE)
    foreach(_dm_unit IN LISTS _dm_units)
        string(REPLACE "|" ";" _dm_unit "${_dm_unit}")
        list(GET _dm_unit 0 _dm_lang)
        list(GET _dm_unit 1 _dm_target)
        list(GET _dm_unit 2 _dm_source)
        list(GET _dm_unit 3 _dm_compiler) # where the unit's target is defined: its language enabled there
        list(GET _dm_unit 4 _dm_syntax)
        separate_arguments(_dm_syntax UNIX_COMMAND "${_dm_syntax}") # `-Zs -TP --` for clang-cl
        set(_dm_flags_file "${QB_DEBUG_MACRO_DIR}/${_dm_target}/flags-${QB_DEBUG_MACRO_CONFIG}-${_dm_lang}.txt")
        _qb_dm_read_flags("${_dm_flags_file}" _dm_flags)
        list(GET _dm_syntax 0 _dm_first)
        if(_dm_first STREQUAL "-Zs") # the Microsoft kind
            _qb_dm_no_debug_information("${_dm_flags}" _dm_flags)
        endif()
        if(NOT _dm_lang IN_LIST _dm_controlled)
            # The control, once per language, with the flags of its first unit: the macro reaches the compile, NDEBUG
            # does not, and a unit that refuses DEBUG is refused.
            list(APPEND _dm_controlled ${_dm_lang})
            if(_dm_lang STREQUAL "C")
                set(_dm_ext c)
            else()
                set(_dm_ext cpp)
            endif()
            file(WRITE "${QB_DEBUG_MACRO_DIR}/control/defines.${_dm_ext}"
                 "#if !defined(DEBUG) || DEBUG != 1\n#error the unit is not compiled with DEBUG=1\n#endif\n"
                 "#if defined(NDEBUG)\n#error the unit is compiled with NDEBUG\n#endif\nint qb_debug_macro_control;\n")
            file(WRITE "${QB_DEBUG_MACRO_DIR}/control/refuses.${_dm_ext}"
                 "#ifdef DEBUG\n#error planted: a unit that refuses DEBUG\n#endif\nint qb_debug_macro_control;\n")
            set(_dm_control "${QB_DEBUG_MACRO_DIR}/control")
            # Each failure says what failed: the macros (the control's own #error), an option ignored, or a compile that
            # failed for another reason -- the compiler's, said as such, never as the macros' verdict.
            _qb_dm_compile("${_dm_compiler}" "${_dm_syntax}" "${_dm_flags}" "${_dm_control}/defines.${_dm_ext}" _dm_rc
                           _dm_text)
            if(_dm_rc STREQUAL "an option ignored")
                _qb_dm_fail("debug-macro build: the ${_dm_lang} control's compile says it ignored an option: "
                            "its syntax check cannot be trusted (exit ${_dm_rc})\n${_dm_text}")
            elseif(NOT _dm_rc EQUAL 0
                   AND _dm_text MATCHES "the unit is (not compiled with DEBUG=1|compiled with NDEBUG)")
                _qb_dm_fail("debug-macro build: the ${_dm_lang} control is not compiled with DEBUG=1 and "
                            "NDEBUG undefined (exit ${_dm_rc}): the check cannot be trusted\n${_dm_text}")
            elseif(NOT _dm_rc EQUAL 0)
                _qb_dm_fail("debug-macro build: the compiler could not compile the ${_dm_lang} control (exit "
                            "${_dm_rc}), for another reason than the macros: the check cannot be trusted"
                            "\n${_dm_text}")
            endif()
            _qb_dm_compile("${_dm_compiler}" "${_dm_syntax}" "${_dm_flags}" "${_dm_control}/refuses.${_dm_ext}" _dm_rc
                           _dm_text)
            if(_dm_rc EQUAL 0)
                _qb_dm_fail("debug-macro build: the ${_dm_lang} unit planted to refuse DEBUG compiled: the "
                            "check cannot be trusted")
            elseif(NOT _dm_text MATCHES "planted: a unit that refuses DEBUG")
                _qb_dm_fail("debug-macro build: the ${_dm_lang} unit planted to refuse DEBUG failed for "
                            "another reason than its #error (exit ${_dm_rc}): the check cannot be trusted\n"
                            "${_dm_text}")
            endif()
            list(JOIN _dm_syntax " " _dm_said)
            message("debug-macro build: ${_dm_lang} control (${_dm_compiler} ${_dm_said}) -- DEBUG=1 reaches the "
                    "unit, NDEBUG does not, a unit that refuses DEBUG is refused")
        endif()
        _qb_dm_compile("${_dm_compiler}" "${_dm_syntax}" "${_dm_flags}" "${_dm_source}" _dm_rc _dm_text)
        if(_dm_rc EQUAL 0)
            message("debug-macro build: ${_dm_target}: ${_dm_source} -- compiles with DEBUG=1")
        else()
            message("debug-macro build: ${_dm_target}: ${_dm_source} -- does NOT compile with DEBUG=1 "
                    "(exit ${_dm_rc}):\n${_dm_text}")
            list(APPEND _dm_failed "${_dm_source}")
        endif()
    endforeach()
    list(LENGTH _dm_units _dm_count)
    _qb_dm_leave()
    if(_dm_failed)
        list(LENGTH _dm_failed _dm_failures)
        _qb_dm_fail("debug-macro build: FAIL -- ${_dm_failures} of ${_dm_count} unit(s) do not compile with "
                    "DEBUG defined")
    endif()
    message("debug-macro build: OK -- ${_dm_count} unit(s) compile with DEBUG=1 and NDEBUG undefined")
    return()
endif()

function(qb_add_abi_layout_test)
    set(_al_one MODULE NAME TARGET FLOOR INCLUDE_ROOT INSTANTIATIONS NOT_LAID_OUT DEFAULT_ARGUMENTS BODY_FLOOR FLOORS
        REQUIRE_FLOORS)
    cmake_parse_arguments(PARSE_ARGV 0 AL "SELF_TEST" "${_al_one}"
                          "HEADERS;TREES;EXCLUDE;NAMESPACES;LABELS")
    if(DEFINED AL_UNPARSED_ARGUMENTS)
        qb_error_message("qb_add_abi_layout_test: arguments that follow no keyword: '${AL_UNPARSED_ARGUMENTS}'")
    endif()
    set(_al_requires MODULE NAME TARGET FLOOR)
    if(DEFINED AL_FLOORS)
        set(_al_requires MODULE NAME TARGET FLOORS INCLUDE_ROOT)
        if(DEFINED AL_FLOOR OR DEFINED AL_BODY_FLOOR)
            qb_error_message("qb_add_abi_layout_test: FLOORS gives both floors, not with FLOOR or BODY_FLOOR")
        endif()
        if(DEFINED AL_FLOORS AND NOT EXISTS "${AL_FLOORS}")
            qb_error_message("qb_add_abi_layout_test: FLOORS '${AL_FLOORS}' does not exist")
        endif()
    endif()
    if(AL_REQUIRE_FLOORS AND NOT DEFINED AL_FLOORS)
        qb_error_message("qb_add_abi_layout_test: REQUIRE_FLOORS goes with FLOORS, the table it requires a row of")
    endif()
    foreach(_al_required IN LISTS _al_requires)
        if(NOT DEFINED AL_${_al_required} OR "${AL_${_al_required}}" STREQUAL "")
            qb_error_message("qb_add_abi_layout_test: ${_al_required} is required, with a value")
        endif()
    endforeach()
    if(NOT AL_HEADERS AND NOT AL_TREES)
        qb_error_message("qb_add_abi_layout_test: give HEADERS or TREES, the TU has nothing to include")
    endif()
    if(AL_TREES AND NOT AL_INCLUDE_ROOT)
        qb_error_message("qb_add_abi_layout_test: TREES needs INCLUDE_ROOT")
    endif()
    if(NOT AL_FLOORS AND NOT AL_FLOOR MATCHES "^[1-9][0-9]*$")
        qb_error_message("qb_add_abi_layout_test: FLOOR must be a positive number, not '${AL_FLOOR}'")
    endif()
    if(DEFINED AL_BODY_FLOOR AND NOT AL_BODY_FLOOR MATCHES "^[1-9][0-9]*$")
        qb_error_message("qb_add_abi_layout_test: BODY_FLOOR must be a positive number, not '${AL_BODY_FLOOR}'")
    endif()
    if(DEFINED AL_INSTANTIATIONS AND NOT EXISTS "${AL_INSTANTIATIONS}")
        qb_error_message("qb_add_abi_layout_test: INSTANTIATIONS '${AL_INSTANTIATIONS}' does not exist")
    endif()
    if(DEFINED AL_NOT_LAID_OUT AND NOT EXISTS "${AL_NOT_LAID_OUT}")
        qb_error_message("qb_add_abi_layout_test: NOT_LAID_OUT '${AL_NOT_LAID_OUT}' does not exist")
    endif()
    if(DEFINED AL_DEFAULT_ARGUMENTS AND NOT EXISTS "${AL_DEFAULT_ARGUMENTS}")
        qb_error_message("qb_add_abi_layout_test: DEFAULT_ARGUMENTS '${AL_DEFAULT_ARGUMENTS}' does not exist")
    endif()
    if(AL_BODY_FLOOR AND NOT AL_INCLUDE_ROOT)
        qb_error_message("qb_add_abi_layout_test: BODY_FLOOR needs INCLUDE_ROOT, where the census places a body in the "
                         "tree's headers")
    endif()
    if(NOT TARGET ${AL_TARGET})
        qb_error_message("qb_add_abi_layout_test: no target '${AL_TARGET}'")
    endif()
    if(NOT QB_BUILD_TESTS)
        return()
    endif()

    set(_al_test ${AL_MODULE}-test-unit-${AL_NAME})
    set(_al_labels tier:unit module:${AL_MODULE} ${AL_LABELS})
    set(_al_skip "")
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "^(Apple)?Clang$")
        set(_al_skip "the compiler is ${CMAKE_CXX_COMPILER_ID}: the layouts are dumped by clang's -fdump-record-layouts-complete")
    elseif(MSVC OR CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC")
        # By the ABI, not the driver: clang-cl, and clang++ with the GNU driver on an MSVC target, both lay records out
        # by the Microsoft ABI -- dumped in another format -- over MSVC's standard library, whose layouts _DEBUG selects.
        set(_al_skip "the compiler targets the Microsoft ABI (${CMAKE_CXX_COMPILER_ID}, simulating ${CMAKE_CXX_SIMULATE_ID}): its records are laid out and dumped otherwise, and _DEBUG selects its standard library's own layouts")
    else()
        find_package(Python3 3.9 COMPONENTS Interpreter QUIET)
        if(NOT Python3_Interpreter_FOUND)
            set(_al_skip "no Python 3.9 or later was found to run scripts/check-abi-layout-modes.py")
        endif()
    endif()
    # The self-test is dealt to _al_shards entries, <name>-refusals-<i>-of-<n> (the script's --shard i/n: every shard
    # checking the whole deal first): the case that compiles qb's own headers takes the last shard alone (the script's
    # SHARD_ALONE, placed by name for what it compiles, not for a timing; a second such case must be listed the same way
    # -- every shard refuses a deal where one shares its shard), the others are dealt in turn to the shards left. The
    # margin: an entry stays under two thirds of its TIMEOUT on the slowest row CI measured -- 200 s of 300 for a shard,
    # 240 s of 360 for the compare. Measured with six shards (CI run 49542454616: 276 cases, 55 a dealt shard), the
    # dearest shard and the compare: macOS (Apple clang) 220.5 s and 78.2 s, clang 22 C++20 115.0 and 82.4, clang 19
    # 113.9 and 79.6, clang 22 C++23 101.2 and 76.3; on two more runs of the same script (49543445166, 49545767686) the
    # dearest shard took 189.5 and 185.6 s on macOS, 93.2 and 196.8 s on clang 22 C++23: one row's time moves twofold
    # from run to run. 220.5 s is past the margin: eight shards, seven dealt (about 40 cases each, near 160 s at that
    # run's time a case -- arithmetic, not measured); the last shard, qb's headers alone, took 20 to 48 s. The census's
    # dumps go to the temporary directory, each removed once read: at most _al_jobs at once, the release mode's whole
    # (about 400 MB for qb's unit, 531 MB for qbm-http's), the others filtered (53 MB, 117 MB) -- about 720 MB at peak
    # for qb's entry, 1.2 GB for qbm-http's.
    set(_al_shards 8)
    set(_al_tests ${_al_test})
    if(AL_SELF_TEST)
        foreach(_al_i RANGE 1 ${_al_shards})
            list(APPEND _al_tests ${_al_test}-refusals-${_al_i}-of-${_al_shards})
        endforeach()
    endif()
    if(_al_skip)
        qb_status_message("${_al_test} skips: ${_al_skip}")
        foreach(_al_each IN LISTS _al_tests)
            add_test(NAME ${_al_each} COMMAND "${CMAKE_COMMAND}" -E echo "${_al_each}: SKIPPED -- ${_al_skip}")
            set_tests_properties(${_al_each} PROPERTIES LABELS "${_al_labels}" SKIP_REGULAR_EXPRESSION "${_al_each}: SKIPPED")
        endforeach()
        return()
    endif()

    # The target's flags, one argument a line, for each configuration (_qb_abi_compile_flags, below). One file per
    # configuration and per language: file(GENERATE) evaluates once per enabled language (C is, for the loop), and a
    # target whose options carry $<COMPILE_LANGUAGE:CXX> would write one file twice, differently.
    set(_al_dir "${CMAKE_CURRENT_BINARY_DIR}/${_al_test}")
    _qb_abi_compile_flags(${AL_TARGET} CXX _al_content)
    file(GENERATE OUTPUT "${_al_dir}/flags-$<CONFIG>-$<COMPILE_LANGUAGE>.txt" CONTENT "${_al_content}"
         TARGET ${AL_TARGET})
    set(_al_flags_file "${_al_dir}/flags-$<CONFIG>-CXX.txt")

    # As many compilers at once as the modes, never more than the machine's cores: ctest reserves as many slots.
    cmake_host_system_information(RESULT _al_jobs QUERY NUMBER_OF_LOGICAL_CORES)
    if(NOT _al_jobs MATCHES "^[1-9][0-9]*$")
        set(_al_jobs 1)
    elseif(_al_jobs GREATER 7)
        set(_al_jobs 7)
    endif()
    set(_al_args --compiler "${CMAKE_CXX_COMPILER}" --flags-file "${_al_flags_file}" --jobs ${_al_jobs})
    if(AL_FLOORS)
        list(APPEND _al_args --floors "${AL_FLOORS}")
        if(AL_REQUIRE_FLOORS)
            list(APPEND _al_args --require-floors)
        endif()
    else()
        list(APPEND _al_args --floor ${AL_FLOOR})
    endif()
    if(AL_INCLUDE_ROOT)
        list(APPEND _al_args --include-root "${AL_INCLUDE_ROOT}")
    endif()
    if(AL_INSTANTIATIONS)
        list(APPEND _al_args --instantiations "${AL_INSTANTIATIONS}")
    endif()
    if(AL_NOT_LAID_OUT)
        list(APPEND _al_args --not-laid-out "${AL_NOT_LAID_OUT}")
    endif()
    if(AL_DEFAULT_ARGUMENTS)
        list(APPEND _al_args --default-arguments "${AL_DEFAULT_ARGUMENTS}")
    endif()
    if(AL_BODY_FLOOR)
        list(APPEND _al_args --body-floor ${AL_BODY_FLOOR})
    endif()
    foreach(_al_kind HEADERS:header TREES:tree EXCLUDE:exclude NAMESPACES:namespace)
        string(REPLACE ":" ";" _al_kind "${_al_kind}")
        list(GET _al_kind 0 _al_key)
        list(GET _al_kind 1 _al_option)
        foreach(_al_value IN LISTS AL_${_al_key})
            list(APPEND _al_args --${_al_option} "${_al_value}")
        endforeach()
    endforeach()
    set(_al_script "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../scripts/check-abi-layout-modes.py")
    add_test(NAME ${_al_test} COMMAND "${Python3_EXECUTABLE}" -I "${_al_script}" ${_al_args})
    if(AL_SELF_TEST)
        foreach(_al_i RANGE 1 ${_al_shards})
            add_test(NAME ${_al_test}-refusals-${_al_i}-of-${_al_shards}
                     COMMAND "${Python3_EXECUTABLE}" -I "${_al_script}" --self-test --shard ${_al_i}/${_al_shards}
                             --compiler "${CMAKE_CXX_COMPILER}" --flags-file "${_al_flags_file}" --jobs ${_al_jobs})
        endforeach()
    endif()
    foreach(_al_each IN LISTS _al_tests)  # every shard registered: one left out would run its cases nowhere
        if(NOT TEST ${_al_each})
            qb_error_message("qb_add_abi_layout_test: ${_al_each} is not registered: the self-test's cases dealt to it "
                             "would run nowhere")
        endif()
    endforeach()
    set_tests_properties(${_al_tests} PROPERTIES LABELS "${_al_labels}" TIMEOUT 300 PROCESSORS ${_al_jobs}
                                                 SKIP_RETURN_CODE 77)
    set_tests_properties(${_al_test} PROPERTIES TIMEOUT 360)  # the compare: 76.3 to 82.4 s on the run read above
endfunction()

# _qb_abi_compile_flags(<target> <C|CXX> <variable>): the content of a file of <target>'s flags for <language>, one
# argument a line, for file(GENERATE ... TARGET <target>) -- its include directories, definitions and options, the
# flags of each configuration (per $<CONFIG>), the standard and the toolchain's own flags.
# _qb_abi_scope_language(<directory> <C|CXX>): in the caller's scope, every CMAKE_<LANG>_* variable this file reads, as
# <directory> has it -- where the language is enabled: qb configured on its own enables C in src/qb/ev alone
# (project(qev ... LANGUAGES C)), and a C variable read anywhere else is empty (Huly QB-1284).
macro(_qb_abi_scope_language _sl_dir _sl_lang)
    set(_sl_names COMPILER COMPILER_ID COMPILER_FRONTEND_VARIANT COMPILER_ARG1 FLAGS COMPILER_TARGET
                  COMPILER_EXTERNAL_TOOLCHAIN IMPLICIT_INCLUDE_DIRECTORIES STANDARD_INCLUDE_DIRECTORIES
                  OSX_DEPLOYMENT_TARGET_FLAG EXTENSIONS SOURCE_FILE_EXTENSIONS IGNORE_EXTENSIONS)
    foreach(_sl_config IN ITEMS ${CMAKE_CONFIGURATION_TYPES} ${CMAKE_BUILD_TYPE}
                                Debug Release RelWithDebInfo MinSizeRel)
        string(TOUPPER "${_sl_config}" _sl_config)
        list(APPEND _sl_names FLAGS_${_sl_config})
    endforeach()
    foreach(_sl_name IN LISTS _sl_names)
        get_directory_property(_sl_value DIRECTORY "${_sl_dir}" DEFINITION CMAKE_${_sl_lang}_${_sl_name})
        if(_sl_value STREQUAL "")
            unset(CMAKE_${_sl_lang}_${_sl_name})
        else()
            set(CMAKE_${_sl_lang}_${_sl_name} "${_sl_value}")
        endif()
    endforeach()
    foreach(_sl_std IN ITEMS 90 98 99 11 14 17 20 23 26)
        foreach(_sl_kind IN ITEMS STANDARD EXTENSION)
            get_directory_property(_sl_value DIRECTORY "${_sl_dir}"
                                   DEFINITION CMAKE_${_sl_lang}${_sl_std}_${_sl_kind}_COMPILE_OPTION)
            set(CMAKE_${_sl_lang}${_sl_std}_${_sl_kind}_COMPILE_OPTION "${_sl_value}")
        endforeach()
    endforeach()
endmacro()

function(_qb_abi_compile_flags _af_target _af_lang _af_out)
    get_target_property(_af_scope ${_af_target} SOURCE_DIR)
    _qb_abi_scope_language("${_af_scope}" ${_af_lang})
    set(_af_inc "$<TARGET_PROPERTY:${_af_target},INCLUDE_DIRECTORIES>")
    # Less the compiler's own directories, as CMake leaves them off a compile line: one written -I is searched before
    # the standard library's C++ headers, whose #include_next then finds nothing.
    set(_af_implicit "")
    foreach(_af_implicit_dir IN LISTS CMAKE_${_af_lang}_IMPLICIT_INCLUDE_DIRECTORIES)
        string(REGEX REPLACE "([][+.*?()^$|\\{}])" "\\\\\\1" _af_implicit_dir "${_af_implicit_dir}")
        list(APPEND _af_implicit "${_af_implicit_dir}")
    endforeach()
    if(_af_implicit)
        list(JOIN _af_implicit "|" _af_implicit)
        set(_af_inc "$<FILTER:${_af_inc},EXCLUDE,^(${_af_implicit})/?$>")
    endif()
    set(_af_def "$<TARGET_PROPERTY:${_af_target},COMPILE_DEFINITIONS>")
    # A shared or module library's own unit is compiled with its export symbol (DEFINE_SYMBOL, <target>_EXPORTS by
    # default), which an export macro keys on.
    set(_af_export "")
    get_target_property(_af_type ${_af_target} TYPE)
    if(_af_type MATCHES "^(SHARED|MODULE)_LIBRARY$")
        get_target_property(_af_symbol ${_af_target} DEFINE_SYMBOL)
        if(_af_symbol STREQUAL "_af_symbol-NOTFOUND")
            string(MAKE_C_IDENTIFIER "${_af_target}_EXPORTS" _af_symbol)
        endif()
        if(_af_symbol)
            set(_af_export "-D${_af_symbol}\n")
        endif()
    endif()
    set(_af_opt "$<TARGET_PROPERTY:${_af_target},COMPILE_OPTIONS>")
    # The standard as CMake writes it for this compiler (c++2b on a clang older than 17), the target's extensions as
    # CMake defaults them (on, unless CMAKE_<LANG>_EXTENSIONS or the property says otherwise). C++ always has one (qb's
    # when the target sets none); C only when the target sets one, as CMake writes none otherwise.
    set(_af_std_option "")
    get_target_property(_af_std ${_af_target} ${_af_lang}_STANDARD)
    if(NOT _af_std AND _af_lang STREQUAL "CXX")
        set(_af_std ${QB_CXX_STANDARD})
    endif()
    if(_af_std)
        get_target_property(_af_ext ${_af_target} ${_af_lang}_EXTENSIONS)
        if(_af_ext STREQUAL "_af_ext-NOTFOUND")
            if(DEFINED CMAKE_${_af_lang}_EXTENSIONS)
                set(_af_ext ${CMAKE_${_af_lang}_EXTENSIONS})
            else()
                set(_af_ext ON)
            endif()
        endif()
        if(_af_ext)
            set(_af_std_option "${CMAKE_${_af_lang}${_af_std}_EXTENSION_COMPILE_OPTION}")
        else()
            set(_af_std_option "${CMAKE_${_af_lang}${_af_std}_STANDARD_COMPILE_OPTION}")
        endif()
        if(NOT _af_std_option AND _af_lang STREQUAL "CXX")
            set(_af_std_option "-std=$<IF:$<BOOL:${_af_ext}>,gnu++,c++>${_af_std}")
        endif()
    endif()
    # What the compiler is given on every line of this build: first CMAKE_<LANG>_COMPILER_ARG1 -- the rest of a
    # compiler given with an argument (`CXX="ccache clang++"`: the compiler is ccache, its first argument clang++),
    # which belongs right after it --, then CMAKE_<LANG>_FLAGS, the flags of the configuration (per $<CONFIG>), the
    # toolchain's target, its GCC toolchain, sysroot, standard include directories, and on Apple the deployment target,
    # the SDK and every architecture (the layout oracle runs once per architecture). NOT carried: the SYSTEM-ness of an
    # include directory (each is written -I, in the target's order), an SDK given by its name that CMake has not
    # resolved to a path, CMAKE_<LANG>_COMPILER_LAUNCHER, the runtime library CMake adds of its own for MSVC
    # (MSVC_RUNTIME_LIBRARY), and anything a generator adds of its own. A flag has its `,` `>` and `;` escaped for the
    # expression.
    set(_af_arg1 "")
    if(CMAKE_${_af_lang}_COMPILER_ARG1)
        separate_arguments(_af_split NATIVE_COMMAND "${CMAKE_${_af_lang}_COMPILER_ARG1}")
        list(JOIN _af_split "\n" _af_arg1)
        string(REPLACE ">" "$<ANGLE-R>" _af_arg1 "${_af_arg1}")
        string(REPLACE "," "$<COMMA>" _af_arg1 "${_af_arg1}")
        string(APPEND _af_arg1 "\n")
    endif()
    set(_af_toolchain "")
    if(CMAKE_${_af_lang}_FLAGS)
        separate_arguments(_af_split NATIVE_COMMAND "${CMAKE_${_af_lang}_FLAGS}")
        list(APPEND _af_toolchain ${_af_split})
    endif()
    if(CMAKE_${_af_lang}_COMPILER_TARGET)
        list(APPEND _af_toolchain "--target=${CMAKE_${_af_lang}_COMPILER_TARGET}")
    endif()
    if(CMAKE_${_af_lang}_COMPILER_EXTERNAL_TOOLCHAIN)
        list(APPEND _af_toolchain "--gcc-toolchain=${CMAKE_${_af_lang}_COMPILER_EXTERNAL_TOOLCHAIN}")
    endif()
    if(CMAKE_SYSROOT)
        list(APPEND _af_toolchain "--sysroot=${CMAKE_SYSROOT}")
    endif()
    foreach(_af_std_inc IN LISTS CMAKE_${_af_lang}_STANDARD_INCLUDE_DIRECTORIES)
        list(APPEND _af_toolchain -isystem "${_af_std_inc}")
    endforeach()
    if(APPLE)
        if(CMAKE_OSX_DEPLOYMENT_TARGET AND CMAKE_${_af_lang}_OSX_DEPLOYMENT_TARGET_FLAG)
            list(APPEND _af_toolchain "${CMAKE_${_af_lang}_OSX_DEPLOYMENT_TARGET_FLAG}${CMAKE_OSX_DEPLOYMENT_TARGET}")
        endif()
        if(IS_ABSOLUTE "${CMAKE_OSX_SYSROOT}") # as CMake writes it: only when the build names one
            list(APPEND _af_toolchain -isysroot "${CMAKE_OSX_SYSROOT}")
        elseif(CMAKE_OSX_SYSROOT AND IS_ABSOLUTE "${_CMAKE_OSX_SYSROOT_PATH}")
            list(APPEND _af_toolchain -isysroot "${_CMAKE_OSX_SYSROOT_PATH}")
        endif()
        foreach(_af_arch IN LISTS CMAKE_OSX_ARCHITECTURES)
            list(APPEND _af_toolchain -arch ${_af_arch})
        endforeach()
    endif()
    list(JOIN _af_toolchain "\n" _af_toolchain)
    string(REPLACE ">" "$<ANGLE-R>" _af_toolchain "${_af_toolchain}")
    string(REPLACE "," "$<COMMA>" _af_toolchain "${_af_toolchain}")
    set(_af_configs ${CMAKE_CONFIGURATION_TYPES} ${CMAKE_BUILD_TYPE} Debug Release RelWithDebInfo MinSizeRel)
    list(REMOVE_DUPLICATES _af_configs)
    set(_af_config_flags "")
    foreach(_af_config IN LISTS _af_configs)
        string(TOUPPER "${_af_config}" _af_config_upper)
        if(CMAKE_${_af_lang}_FLAGS_${_af_config_upper})
            separate_arguments(_af_split NATIVE_COMMAND "${CMAKE_${_af_lang}_FLAGS_${_af_config_upper}}")
            list(JOIN _af_split "\n" _af_split)
            string(REPLACE ">" "$<ANGLE-R>" _af_split "${_af_split}")
            string(REPLACE "," "$<COMMA>" _af_split "${_af_split}")
            string(REPLACE ";" "$<SEMICOLON>" _af_split "${_af_split}")
            string(APPEND _af_config_flags "$<$<CONFIG:${_af_config}>:${_af_split}\n>")
        endif()
    endforeach()
    if(_af_std_option)
        string(APPEND _af_std_option "\n")
    endif()
    set(${_af_out} "${_af_arg1}$<$<BOOL:${_af_inc}>:-I$<JOIN:${_af_inc},\n-I>\n>$<$<BOOL:${_af_def}>:-D$<JOIN:${_af_def},\n-D>\n>${_af_export}${_af_config_flags}$<$<BOOL:${_af_opt}>:$<JOIN:${_af_opt},\n>\n>${_af_std_option}${_af_toolchain}\n" PARENT_SCOPE)
endfunction()

#   qb_add_debug_macro_build_test(MODULE <module> NAME <name>
#                                 (LIBRARIES_UNDER <dir> | TARGETS <library>...) [LABELS <label>...])
#
# TARGETS checks the named libraries only. A module defines its library at its root, alongside tests that may
# intentionally fail to compile. Select its library and a consumer of its headers without those negative fixtures.
#
# The entry <module>-test-unit-<name>: every C and C++ unit of every library target the build defines under <dir>
# (qb's call: src/qb -- the loop, qb-io, qb-core and any library added there later), checked for syntax --
# -fsyntax-only, -Zs where the unit's compiler is MSVC's or takes its options -- with its target's own flags of the
# configuration tested, DEBUG=1 defined and NDEBUG undefined, as a parent that embeds the library with a
# directory-scope DEBUG compiles it (Huly QB-1284: until 3.4, nanolog's LogLevel::DEBUG broke such a build). The
# targets of LIBRARIES_UNDER are derived: at the end of the configure (cmake_language(DEFER) in the top-level directory, when
# every target exists), every STATIC, SHARED, MODULE or OBJECT library whose SOURCE_DIR lies under <dir>, of every
# directory of the build. A unit's language is its LANGUAGE property or its extension (the language's
# CMAKE_<LANG>_SOURCE_FILE_EXTENSIONS); its compiler, the compiler's id and frontend variant -- hence -Zs or
# -fsyntax-only -- and every CMAKE_<LANG>_* variable its flags are written from are read in its TARGET's directory,
# where the language is enabled: qb configured on its own enables C in src/qb/ev alone, and a C variable read where
# the check is registered is empty (cl was handed -fsyntax-only, compiled and linked). A unit with no
# compiler id there stops the configure, naming it; a source given as a generator expression stops it too (the check
# cannot evaluate one at configure), but for `$<TARGET_OBJECTS:lib>` of a library under <dir>, whose units are that
# library's, checked as its own; a relative source the build generates (GENERATED) is read in the target's binary
# directory, as CMake reads it; a HEADER_FILE_ONLY source is no unit; another language's source is named and not
# checked; a library with no C or C++ unit of its own is named and skipped; none at all leaves the entry nothing to
# check, and it fails saying so. A shared or module library's unit has its export symbol defined (DEFINE_SYMBOL).
# The units and flags files are read as UTF-8: a path may hold any character. The flags are written with qb's
# _qb_abi_compile_flags (above); every -DNDEBUG of them is taken off before the compiler is run, so that no compiler's
# order of -D and -U is relied on (MSVC's is not documented), and -UNDEBUG -DDEBUG=1 -w follow them. NOT carried: a
# source's own COMPILE_DEFINITIONS and COMPILE_OPTIONS. A control first, for each language: a planted unit that fails
# unless DEBUG is 1 and NDEBUG undefined must pass, one that refuses DEBUG must fail -- the units are compiled, with the
# macro --, and a compiler that says it ignored an option (cl's D9002, a GNU driver's "unknown argument") fails a unit
# or a control; a control that fails for another reason is said as the compiler's failure. A compile of the Microsoft
# kind is given no debug-information option (/Zi, /ZI, /Z7, /FS, /Fd..., exact tokens), and every compile runs in a
# working directory of the check's own: /Zi opened one vc140.pdb in the directory two entries shared (C1041). That
# directory is locked while its check lives and removed at every exit, failures included; a check sweeps what a killed
# one left. Every compiler runs it; no code is generated. In script mode (cmake -P this file, QB_DEBUG_MACRO_UNITS
# defined), the check itself; clang-cl is given `-Zs --` (what follows `--` is a source: `/Users/...` is no option).
# qb-core-test-unit-debug-macro-scope holds it on a fixture: C enabled in a subdirectory, its compiler of the other kind
# than the C++ compiler's there and with no id (a stop); an object library's objects through an ALIAS, a generated
# unit, a shared library's export symbol, a compiler given with an argument; an IMPORTED library's objects (a stop);
# a path beyond ASCII; a compiler that refuses any definition of NDEBUG, which the check takes off.
function(qb_add_debug_macro_build_test)
    cmake_parse_arguments(PARSE_ARGV 0 DM "" "MODULE;NAME;LIBRARIES_UNDER" "LABELS;TARGETS")
    if(DEFINED DM_UNPARSED_ARGUMENTS)
        qb_error_message("qb_add_debug_macro_build_test: arguments that follow no keyword: '${DM_UNPARSED_ARGUMENTS}'")
    endif()
    foreach(_dm_required MODULE NAME)
        if(NOT DM_${_dm_required})
            qb_error_message("qb_add_debug_macro_build_test: ${_dm_required} is required, with a value")
        endif()
    endforeach()
    set(_dm_root "")
    if(DM_TARGETS)
        if(DEFINED DM_LIBRARIES_UNDER)
            qb_error_message("qb_add_debug_macro_build_test: choose TARGETS or LIBRARIES_UNDER")
        endif()
        foreach(_dm_target IN LISTS DM_TARGETS)
            if(NOT TARGET "${_dm_target}")
                qb_error_message("qb_add_debug_macro_build_test: no target '${_dm_target}'")
            endif()
            get_target_property(_dm_type ${_dm_target} TYPE)
            get_target_property(_dm_imported ${_dm_target} IMPORTED)
            if(_dm_imported OR NOT _dm_type MATCHES "^(STATIC|SHARED|MODULE|OBJECT)_LIBRARY$")
                qb_error_message("qb_add_debug_macro_build_test: '${_dm_target}' must be a library built here")
            endif()
        endforeach()
        list(REMOVE_DUPLICATES DM_TARGETS)
    elseif(IS_DIRECTORY "${DM_LIBRARIES_UNDER}")
        cmake_path(ABSOLUTE_PATH DM_LIBRARIES_UNDER NORMALIZE OUTPUT_VARIABLE _dm_root)
    else()
        qb_error_message("qb_add_debug_macro_build_test: supply TARGETS or a directory in LIBRARIES_UNDER")
    endif()
    if(NOT QB_BUILD_TESTS)
        return()
    endif()
    set(_dm_test ${DM_MODULE}-test-unit-${DM_NAME})
    set(_dm_dir "${CMAKE_CURRENT_BINARY_DIR}/${_dm_test}")
    add_test(NAME ${_dm_test}
             COMMAND "${CMAKE_COMMAND}" "-DQB_DEBUG_MACRO_UNITS=${_dm_dir}/units.txt" "-DQB_DEBUG_MACRO_DIR=${_dm_dir}"
                     "-DQB_DEBUG_MACRO_CONFIG=$<CONFIG>" -P "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/qbAbiLayout.cmake")
    set(_dm_labels tier:unit module:${DM_MODULE} ${DM_LABELS})
    set_tests_properties(${_dm_test} PROPERTIES LABELS "${_dm_labels}" TIMEOUT 300)
    # (A deferred call reads its arguments when it runs, in the top-level directory's scope: written in now.)
    cmake_language(EVAL CODE "cmake_language(DEFER DIRECTORY [==[${CMAKE_SOURCE_DIR}]==]
                              CALL _qb_debug_macro_build_units
                              [==[${_dm_dir}]==] [==[${_dm_root}]==] [==[${_dm_test}]==] [==[${DM_TARGETS}]==])")
endfunction()

# Every directory of the build, depth first.
function(_qb_debug_macro_directories _dd_dir _dd_out)
    set(_dd_all "${_dd_dir}")
    get_property(_dd_subs DIRECTORY "${_dd_dir}" PROPERTY SUBDIRECTORIES)
    foreach(_dd_sub IN LISTS _dd_subs)
        _qb_debug_macro_directories("${_dd_sub}" _dd_below)
        list(APPEND _dd_all ${_dd_below})
    endforeach()
    set(${_dd_out} "${_dd_all}" PARENT_SCOPE)
endfunction()

# Discover all libraries for LIBRARIES_UNDER after the last subdirectory has been configured.
function(_qb_debug_macro_libraries _du_root _du_out)
    _qb_debug_macro_directories("${CMAKE_SOURCE_DIR}" _du_directories)
    set(_du_targets "")
    foreach(_du_directory IN LISTS _du_directories)
        get_property(_du_here DIRECTORY "${_du_directory}" PROPERTY BUILDSYSTEM_TARGETS)
        foreach(_du_target IN LISTS _du_here)
            get_target_property(_du_type ${_du_target} TYPE)
            get_target_property(_du_source_dir ${_du_target} SOURCE_DIR)
            cmake_path(IS_PREFIX _du_root "${_du_source_dir}" NORMALIZE _du_under)
            if(_du_under AND _du_type MATCHES "^(STATIC|SHARED|MODULE|OBJECT)_LIBRARY$")
                list(APPEND _du_targets ${_du_target})
            endif()
        endforeach()
    endforeach()
    set(${_du_out} "${_du_targets}" PARENT_SCOPE)
endfunction()

# Both selections use each target's actual sources, compiler and flags.
function(_qb_debug_macro_build_units _du_dir _du_root _du_test _du_targets)
    get_property(_du_languages GLOBAL PROPERTY ENABLED_LANGUAGES)
    if(_du_root)
        _qb_debug_macro_libraries("${_du_root}" _du_targets)
        if(NOT _du_targets)
            qb_status_message("${_du_test}: no library target is defined under ${_du_root}: the check will fail")
        endif()
    endif()
    set(_du_units "")
    set(_du_checked "")
    foreach(_du_target IN LISTS _du_targets)
        get_target_property(_du_sources ${_du_target} SOURCES)
        get_target_property(_du_source_dir ${_du_target} SOURCE_DIR)
        set(_du_content "")
        foreach(_du_lang IN ITEMS C CXX)
            if(_du_lang IN_LIST _du_languages)
                _qb_abi_compile_flags(${_du_target} ${_du_lang} _du_flags)
                string(APPEND _du_content "$<$<COMPILE_LANGUAGE:${_du_lang}>:${_du_flags}>")
            endif()
        endforeach()
        file(GENERATE OUTPUT "${_du_dir}/${_du_target}/flags-$<CONFIG>-$<COMPILE_LANGUAGE>.txt" CONTENT "${_du_content}"
             TARGET ${_du_target})
        set(_du_count 0)
        get_target_property(_du_binary_dir ${_du_target} BINARY_DIR)
        foreach(_du_source IN LISTS _du_sources)
            # $<BUILD_INTERFACE:x> is x in the build tree; $<INSTALL_INTERFACE:x> is nothing there.
            if(_du_source MATCHES "^\\$<BUILD_INTERFACE:(.*)>$")
                set(_du_source "${CMAKE_MATCH_1}")
            elseif(_du_source MATCHES "^\\$<INSTALL_INTERFACE:.*>$")
                continue()
            endif()
            if(_du_source MATCHES "^\\$<TARGET_OBJECTS:([^>]+)>$")
                # Another library's objects: its units are that library's, checked as its own when it is under the root
                # (an ALIAS is its target's). An IMPORTED library's objects are prebuilt: no unit of them can be checked.
                set(_du_objects "${CMAKE_MATCH_1}")
                set(_du_imported FALSE)
                if(TARGET ${_du_objects})
                    get_target_property(_du_aliased ${_du_objects} ALIASED_TARGET)
                    if(_du_aliased)
                        set(_du_objects "${_du_aliased}")
                    endif()
                    get_target_property(_du_imported ${_du_objects} IMPORTED)
                else()
                    # An IMPORTED library is seen in the directory that makes it and below it, and this call runs in
                    # the top-level one: it is looked for where the target's directory sees it.
                    set(_du_scope "${_du_source_dir}")
                    while(NOT _du_imported AND NOT _du_scope STREQUAL "")
                        get_directory_property(_du_imports DIRECTORY "${_du_scope}" IMPORTED_TARGETS)
                        if(_du_objects IN_LIST _du_imports)
                            set(_du_imported TRUE)
                        endif()
                        get_directory_property(_du_scope DIRECTORY "${_du_scope}" PARENT_DIRECTORY)
                    endwhile()
                endif()
                if(_du_imported)
                    string(CONCAT _du_message "${_du_test}: ${_du_target} takes the objects of ${_du_objects}, an "
                                  "IMPORTED library: prebuilt objects have no unit this check can compile -- list "
                                  "${_du_target} out of the root, or the units its objects are built from")
                    qb_error_message("${_du_message}")
                endif()
                set(CMAKE_MATCH_1 "${_du_objects}")
                if(NOT CMAKE_MATCH_1 IN_LIST _du_targets)
                    string(CONCAT _du_message "${_du_test}: ${_du_target} takes the objects of ${CMAKE_MATCH_1}, "
                                  "which is no library under ${_du_root}: its units would go unchecked")
                    qb_error_message("${_du_message}")
                endif()
                qb_status_message("${_du_test}: ${_du_target} takes the objects of ${CMAKE_MATCH_1}, checked there")
                continue()
            elseif(_du_source MATCHES "\\$<")
                string(CONCAT _du_message "${_du_test}: ${_du_target}'s source ${_du_source} is a generator "
                              "expression, which this check cannot evaluate at configure: list the unit plainly")
                qb_error_message("${_du_message}")
            endif()
            # A source's properties are found by its full path: a relative one is read against the CURRENT directory
            # -- the top-level one, here --, not the one DIRECTORY names. A relative name CMake finds in the target's
            # BINARY directory, a unit the build generates (GENERATED), is that one.
            set(_du_relative "${_du_source}")
            cmake_path(ABSOLUTE_PATH _du_source BASE_DIRECTORY "${_du_source_dir}" NORMALIZE)
            if(NOT IS_ABSOLUTE "${_du_relative}" AND NOT EXISTS "${_du_source}")
                cmake_path(ABSOLUTE_PATH _du_relative BASE_DIRECTORY "${_du_binary_dir}" NORMALIZE OUTPUT_VARIABLE
                           _du_generated)
                get_source_file_property(_du_is_generated "${_du_generated}" DIRECTORY "${_du_source_dir}" GENERATED)
                if(_du_is_generated)
                    set(_du_source "${_du_generated}")
                endif()
            endif()
            get_source_file_property(_du_header "${_du_source}" DIRECTORY "${_du_source_dir}" HEADER_FILE_ONLY)
            if(_du_header)
                continue() # not compiled by the build either
            endif()
            # The unit's language (its LANGUAGE property, computed from the extension when none is given), and the
            # language its extension alone says: a unit whose two differ is compiled with its language's option.
            get_source_file_property(_du_lang "${_du_source}" DIRECTORY "${_du_source_dir}" LANGUAGE)
            get_filename_component(_du_ext "${_du_source}" LAST_EXT)
            string(REGEX REPLACE "^\\." "" _du_ext "${_du_ext}")
            set(_du_ext_lang "")
            foreach(_du_candidate IN ITEMS C CXX)
                if(_du_candidate IN_LIST _du_languages)
                    get_directory_property(_du_exts DIRECTORY "${_du_source_dir}"
                                           DEFINITION CMAKE_${_du_candidate}_SOURCE_FILE_EXTENSIONS)
                    if(_du_ext IN_LIST _du_exts)
                        set(_du_ext_lang ${_du_candidate})
                    endif()
                endif()
            endforeach()
            if(NOT _du_lang)
                set(_du_lang "${_du_ext_lang}")
            endif()
            set(_du_explicit FALSE)
            if(NOT _du_lang STREQUAL _du_ext_lang)
                set(_du_explicit TRUE)
            endif()
            if(NOT _du_lang MATCHES "^(C|CXX)$")
                set(_du_ignored "")
                foreach(_du_candidate IN LISTS _du_languages)
                    get_directory_property(_du_ignore DIRECTORY "${_du_source_dir}"
                                           DEFINITION CMAKE_${_du_candidate}_IGNORE_EXTENSIONS)
                    list(APPEND _du_ignored ${_du_ignore})
                endforeach()
                if(NOT _du_ext IN_LIST _du_ignored) # a header: no unit
                    qb_status_message("${_du_test}: not a C or C++ unit, not checked: ${_du_source} (${_du_target})")
                endif()
                continue()
            endif()
            # The compiler of the unit's language, and its kind, as the target's directory has them: where it is
            # enabled -- C in src/qb/ev alone when qb is configured on its own.
            get_directory_property(_du_compiler DIRECTORY "${_du_source_dir}" DEFINITION CMAKE_${_du_lang}_COMPILER)
            get_directory_property(_du_id DIRECTORY "${_du_source_dir}" DEFINITION CMAKE_${_du_lang}_COMPILER_ID)
            get_directory_property(_du_variant DIRECTORY "${_du_source_dir}"
                                   DEFINITION CMAKE_${_du_lang}_COMPILER_FRONTEND_VARIANT)
            if(NOT _du_compiler OR NOT _du_id)
                string(CONCAT _du_message "${_du_test}: no ${_du_lang} compiler id known where ${_du_target} is "
                              "defined (${_du_source_dir}), for its unit ${_du_source}: the check cannot choose its "
                              "options")
                qb_error_message("${_du_message}")
            endif()
            # The syntax check of the kind, then the unit's language as the build gives it -- cl's and clang-cl's
            # compile rule passes -TP to every C++ unit; a source given a LANGUAGE gets the language's explicit option
            # (`-x c++`, -TC) --, and for clang-cl `--`: what follows it is a source, never an option (`/Users/...`).
            if(_du_id STREQUAL "MSVC" OR _du_variant STREQUAL "MSVC")
                set(_du_syntax -Zs)
            else()
                set(_du_syntax -fsyntax-only)
            endif()
            get_directory_property(_du_explicit_option DIRECTORY "${_du_source_dir}"
                                   DEFINITION CMAKE_${_du_lang}_COMPILE_OPTIONS_EXPLICIT_LANGUAGE)
            if(_du_syntax STREQUAL "-Zs" AND _du_lang STREQUAL "CXX")
                string(APPEND _du_syntax " -TP")
            elseif(_du_explicit AND _du_explicit_option)
                list(JOIN _du_explicit_option " " _du_explicit_option)
                string(APPEND _du_syntax " ${_du_explicit_option}")
            endif()
            if(_du_variant STREQUAL "MSVC" AND NOT _du_id STREQUAL "MSVC")
                string(APPEND _du_syntax " --")
            endif()
            string(APPEND _du_units "${_du_lang}|${_du_target}|${_du_source}|${_du_compiler}|${_du_syntax}\n")
            math(EXPR _du_count "${_du_count} + 1")
        endforeach()
        if(_du_count EQUAL 0)
            qb_status_message("${_du_test}: ${_du_target} has no C or C++ unit of its own")
        else()
            list(APPEND _du_checked ${_du_target})
        endif()
    endforeach()
    file(WRITE "${_du_dir}/units.txt" "${_du_units}")
    list(JOIN _du_checked ", " _du_named)
    qb_status_message("${_du_test}: the units of ${_du_named}")
endfunction()
