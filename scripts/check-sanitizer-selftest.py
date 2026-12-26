#!/usr/bin/env python3
"""check-sanitizer-selftest.py -- the controls of the three judges of a sanitizer lane: check-sanitizer-lines.py (what
was built), check-sanitizer-run.py (what ran) and check-sanitizer-gtest-provenance.py (whose GoogleTest).

    check-sanitizer-selftest.py [<clang++>]        CTest, CMake, Ninja, git, nm and a clang with its sanitizer runtimes

A small project is configured, built and run as the lane does it, with the lane's list or `thread`, and with the
programs of tests/core/unit/build-contracts/sanitizer-report. Each case plants one thing in the CMakeLists.txt, in the
environment, in the ctest command, in the built tree or in the checkout of a GoogleTest of two files, and runs the judge
it is for: it has to refuse it, in the words the case gives, or to take it. A plant that lands nowhere -- the commands
of the graph, the tests, the environment and the files are what they are without it -- fails its case. The first case of
each list plants nothing.

Exit status: 0 every case as wanted, 1 one is not, 2 no compiler to run them, 3 the run did not end.
"""

from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
import tempfile
from collections.abc import Callable

from bounded import bounded
from ninja_build import Unreadable, jobs, left_to_build

HERE = os.path.dirname(os.path.abspath(__file__))
REPORT = os.path.join(os.path.dirname(HERE), "tests/core/unit/build-contracts/sanitizer-report")
APPLE = sys.platform == "darwin"
LEAK = [] if APPLE else ["leak"]  # Apple's clang has no leak detection
LANES = {"address": ("address,undefined,vptr", ["address", "undefined", "vptr", *LEAK, "init-order", "strict-init-order"]),
         "thread": ("thread", ["thread"])}
ENVIRONMENT = {"ASAN_OPTIONS": f"detect_leaks={int(not APPLE)}:strict_init_order=1:check_initialization_order=1:"
                               "abort_on_error=1",
               "UBSAN_OPTIONS": "print_stacktrace=1:abort_on_error=1",
               "TSAN_OPTIONS": "second_deadlock_stack=1:halt_on_error=1:abort_on_error=1"}
PROJECT = """cmake_minimum_required(VERSION 3.24)
project(lane LANGUAGES C CXX ASM)
enable_testing()
set(CMAKE_CXX_STANDARD 20)
find_package(Threads REQUIRED)
add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-fsanitize=${LIST};-fno-sanitize-recover=all>")
add_link_options(-fsanitize=${LIST})
add_library(part STATIC part.cpp c.c)
add_library(shared SHARED part.cpp)
add_executable(unit unit.cpp)
target_link_libraries(unit PRIVATE part)
add_executable(report "${REPORT}/report.cpp" "${REPORT}/report_later.cpp")
target_link_libraries(report PRIVATE Threads::Threads)
add_test(NAME unit COMMAND unit)
file(GLOB globbed CONFIGURE_DEPENDS "*.c")  # as qb's own tree has: each build begins with the graph itself
add_custom_target(each_time ALL COMMAND "${CMAKE_COMMAND}" -E echo "run by every build")
add_executable(by_a_test EXCLUDE_FROM_ALL unit.cpp own.cpp)
foreach(name IN LISTS REPORTS)
    add_test(NAME qb-core-test-unit-sanitizer-report-${name}
             COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:report>" -DREPORT=${name} -P "${REPORT}/expect.cmake")
    set_tests_properties(qb-core-test-unit-sanitizer-report-${name}
                         PROPERTIES SKIP_REGULAR_EXPRESSION "sanitizer-report [a-z-]+: SKIPPED")
endforeach()
# a unit whose options are its own
macro(own_unit)
    add_library(own STATIC own.cpp)
    set_property(TARGET own PROPERTY COMPILE_OPTIONS ${ARGN})
endmacro()
"""
FILES = {"part.cpp": "int part(int *p) { return *p; }\n", "c.c": "int c_part(int *p) { return *p; }\n",
         "own.cpp": "// ASAN_OPTIONS=exitcode=0\n/* ASAN_OPTIONS=exitcode=0 */ int own(int *p) { return *p + 1; }\n",
         "unit.cpp": "int part(int *);\nint main() { int i = 0; return part(&i); }\n", "a.S": ".text\n", "b.s": ".text\n",
         "none.opts": "-fno-sanitize=all\n", "rpath.opts": "-fno-sanitize=all\n", "level.opts": "-O1\n",
         "ignore.txt": "src:*\n", "plain.c": "int main() { return 0; }\n", "options.cpp": 'extern "C" const char *__asan_default_options() { return "exitcode=0"; }\n',
         "suppress.cpp": 'extern "C" const char *__ubsan_default_suppressions() { return "vptr:*"; }\n',
         "names.cpp": 'const char *names = "ASAN_" "OPTIONS=exitcode=0";\n',
         "sets.cmake": 'set(ENV{ASAN_OPTIONS} "exitcode=0")\n', "speaks.cmake": '# ASAN_OPTIONS=exitcode=0\nmessage("ran")\n',
         "wrapped.sh": "export UBSAN_OPTIONS=exitcode=0\n", "gcc": "#!/bin/sh\nexit 0\n"}


def options(*words: str) -> str:
    return "set_source_files_properties(unit.cpp PROPERTIES COMPILE_OPTIONS \"" + ";".join(words) + '")\n'


def command(line: str) -> str:
    return ('add_custom_command(OUTPUT more.o COMMAND ' + line + ' DEPENDS own.cpp VERBATIM)\n'
            "add_custom_target(more ALL DEPENDS more.o)\n")


def tests(properties: str) -> str:
    return f"set_tests_properties(unit PROPERTIES {properties})\n"


def the_report(name: str, properties: str) -> str:
    return f"set_tests_properties(qb-core-test-unit-sanitizer-report-{name} PROPERTIES {properties})\n"


def by_hand(tree: "Tree") -> None:
    """The unit's object, written again without the lane's options: the graph and its log are as they were."""
    subprocess.run([tree.compiler, "-c", "unit.cpp", "-o", os.path.join(tree.build, "CMakeFiles/unit.dir/unit.cpp.o")],
                   cwd=tree.top, check=True)


def no_object(tree: "Tree") -> None:
    """The tree as its configure left it, for a build that builds nothing of it."""
    for where, _, names in os.walk(tree.build):
        for name in names:
            if name.endswith(".o"):
                os.remove(os.path.join(where, name))


def touched(tree: "Tree") -> None:
    after = os.path.getmtime(os.path.join(tree.build, ".ninja_log")) + 5
    os.utime(os.path.join(tree.top, "part.cpp"), (after, after))


def unbuilt(tree: "Tree") -> None:
    with open(os.path.join(tree.build, "build.ninja"), "w", encoding="utf-8") as fh:
        fh.write("build all: phony\n")


def dropped(rule: str) -> Callable[["Tree"], None]:
    """The built tree, and a graph that no longer holds the commands of one rule."""
    def plant(tree: "Tree") -> None:
        path = os.path.join(tree.build, "build.ninja")
        with open(path, encoding="utf-8") as fh:
            text = fh.read()
        with open(path, "w", encoding="utf-8") as fh:
            fh.write(re.sub(rf"^build [^\n]*: C(?:XX)?_{rule}[^\n]*\n(?:  [^\n]*\n)*", "", text, flags=re.M))
    return plant


CXX = '"${CMAKE_CXX_COMPILER}"'
OTHER = "-Xarch_sparc"
# (what, the plant in CMakeLists.txt, what is done to the built tree, the words of the refusal, "" where it is taken)
BUILT = [
    ("nothing", "", None, ""),
    *((f"a unit without {name}", options(f"-fno-sanitize={name}"), None, f"does not check {said}")
      for name, said in (("address", "address"), ("undefined", "alignment,"), ("vptr", "vptr"), ("alignment", "alignment"),
                         ("signed-integer-overflow", "signed-integer-overflow"))),
    ("a unit that goes on after a report", options("-fsanitize-recover=undefined"), None, "carries -fsanitize-recover="),
    ("recovery off for address alone", options("-fsanitize-recover=all", "-fno-sanitize-recover=address"), None,
     "carries -fsanitize-recover="),
    ("a trap", options("-fsanitize-trap=signed-integer-overflow"), None, "carries -fsanitize-trap="),
    ("an ignore list", options("-fsanitize-ignorelist=${CMAKE_CURRENT_SOURCE_DIR}/ignore.txt"), None,
     "carries -fsanitize-ignorelist="),
    ("no check of use after scope", options("-fno-sanitize-address-use-after-scope"), None,
     "does not carry -fsanitize-address-use-after-scope"),
    ("a response file", options("@${CMAKE_CURRENT_SOURCE_DIR}/none.opts"), None, "does not check"),
    ("a response file named like a linker's word", 'file(COPY rpath.opts DESTINATION "${CMAKE_BINARY_DIR}")\n'
     + options("@rpath.opts"), None, "does not check"),
    ("a configuration file", options("--config=${CMAKE_CURRENT_SOURCE_DIR}/none.opts", "-fno-sanitize=null"), None,
     "does not check"),
    ("the option for another architecture", f'own_unit({OTHER} "-fsanitize=${{LIST}}" {OTHER} -fno-sanitize-recover=all)\n',
     None, "does not check"),
    ("a unit with no option", "own_unit()\n", None, "does not check"),
    ("a trap handed on", options("-Xclang", "-fsanitize-trap=null"), None, "carries -fsanitize-trap="),
    ("no pass of LLVM", options("-Xclang", "-disable-llvm-passes"), None, "hands LLVM -disable-llvm-passes"),
    ("reads not instrumented", options("-mllvm", "-asan-instrument-reads=0"), None, "hands LLVM -asan-instrument-reads"),
    ("-fwrapv", options("-fwrapv"), None, "does not check signed-integer-overflow"),
    ("-fno-strict-overflow", options("-fno-strict-overflow"), None, "does not check"),
    ("-fmax-type-align", options("-fmax-type-align=1"), None, "makes defined"),
    ("-fpack-struct", options("-fpack-struct=1"), None, "makes defined"),
    ("a compile of a custom command", command(f'{CXX} -c "${{CMAKE_CURRENT_SOURCE_DIR}}/own.cpp" -o more.o'), None,
     "more.o: does not check"),
    ("a compile and link in one", command(f'{CXX} "${{CMAKE_CURRENT_SOURCE_DIR}}/plain.c" '
                                          '"-fsanitize=${LIST}" -o more.o'), None, "more.o: carries -fsanitize-recover="),
    ("a compile behind a launcher's own options", command('"${CMAKE_COMMAND}" -E env A=1 ' + CXX +
                                                         ' -c "${CMAKE_CURRENT_SOURCE_DIR}/own.cpp" -o more.o'), None,
     "more.o: does not check"),
    ("a compiler inside a word", command(f'sh -c "${{CMAKE_CXX_COMPILER}} -c \'${{CMAKE_CURRENT_SOURCE_DIR}}/own.cpp\' '
                                         '-o more.o"'), None, "more.o: UNREADABLE, a compiler inside a word"),
    ("a word the shell expands", command(f'{CXX} -c "${{CMAKE_CURRENT_SOURCE_DIR}}/own.cpp" "-DA=\\$HOME" -o more.o'), None,
     "more.o: UNREADABLE, the shell's `$` or a backquote beside a compiler"),
    ("two commands and a semicolon", command(f'true "\\;" {CXX} -c "${{CMAKE_CURRENT_SOURCE_DIR}}/own.cpp" -o more.o')
     .replace(" VERBATIM", "").replace('"\\;"', '"\\\\;"'), None, "more.o: UNREADABLE, the shell's"),
    ("a compiler that says nothing", 'file(CHMOD gcc PERMISSIONS OWNER_READ OWNER_EXECUTE)\n'
     + command('"${CMAKE_CURRENT_SOURCE_DIR}/gcc" -c own.cpp -o more.o COMMAND "${CMAKE_COMMAND}" -E touch more.o'), None,
     "more.o: UNREADABLE, the compiler does not say"),
    ("a job of the compiler's that is none of these", command(f'{CXX} "-###" --emit-static-lib "${{CMAKE_CURRENT_SOURCE_DIR}}/CMakeLists.txt" '
                                                             '-o more.o COMMAND "${CMAKE_COMMAND}" -E touch more.o'), None,
     "more.o: UNREADABLE, it has no job this script knows"),
    ("a link without the runtimes", command(f'{CXX} "${{CMAKE_CURRENT_SOURCE_DIR}}/plain.c" -o more.o'),
     None, "more.o: does not link"),
    ("what the runtime is told, in the program", "target_sources(unit PRIVATE options.cpp)\n", None,
     "defines __asan_default_options()"),
    ("what the runtime lets pass, in the program", "target_sources(unit PRIVATE suppress.cpp)\n", None,
     "defines __ubsan_default_suppressions()"),
    ("the variable's name, in two pieces", "target_sources(unit PRIVATE names.cpp)\n", None,
     "holds the name ASAN_OPTIONS"),
    ("an object written by another command", "", by_hand, "unit.cpp.o: its object does not call"),
    ("a source newer than its object", "", touched, "the tree is not built"),
    ("a tree nothing of which is built",
     "set_target_properties(part shared unit report PROPERTIES EXCLUDE_FROM_ALL ON)\n", no_object, "nothing was built"),
    ("a graph with no unit", "", unbuilt, "0 compiles and 0 links"),
    ("a graph with no compile", "", dropped("COMPILER__"), "error::0 compiles and "),
    ("a graph with no link", "", dropped("[A-Z_]*LINKER__"), " compiles and 0 links in the build graph"),
    ("a program outside the default target, linked without the runtimes",
     "add_executable(more EXCLUDE_FROM_ALL plain.c)\nset_property(TARGET more PROPERTY LINK_OPTIONS -fno-sanitize=all)\n",
     None, "more: does not link"),
    ("the variable's name in comments", "target_sources(unit PRIVATE own.cpp)\n", None, ""),
    ("the inliner's threshold", options("-mllvm", "-inline-threshold=100000"), None, ""),
    ("-ftrapv", options("-ftrapv"), None, ""),
    ("a level of optimization, in a response file", options("@${CMAKE_CURRENT_SOURCE_DIR}/level.opts"), None, ""),
    ("one more check", options("-fsanitize=float-divide-by-zero", "-fno-sanitize-recover=all"), None, ""),
    ("a compile and link in one, with the checks",
     command(f'{CXX} "${{CMAKE_CURRENT_SOURCE_DIR}}/plain.c" "-fsanitize=${{LIST}}" -fno-sanitize-recover=all -o more.o'), None, ""),
    ("a compiler launcher", "set_property(TARGET unit PROPERTY CXX_COMPILER_LAUNCHER /usr/bin/env)\n", None, ""),
    ("a compiler launcher with options",
     'set_property(TARGET unit PROPERTY CXX_COMPILER_LAUNCHER "${CMAKE_COMMAND}" -E env A=1)\n', None, ""),
    ("a path that is named like a check", options("-fdebug-prefix-map=/build/sanitize=."), None, ""),
    ("a compiler that is a word of another program's",
     command('"${CMAKE_COMMAND}" -E touch more.o COMMAND "${CMAKE_COMMAND}" -E echo --with ' + CXX + ' CXX=' + CXX[1:-1]),
     None, ""),
    ("an assembly file", "target_sources(unit PRIVATE a.S)\n", None, ""),
    ("an assembly file the preprocessor leaves alone", "target_sources(unit PRIVATE b.s)\n", None, ""),
    ("a compiler named to another program, and two commands",
     command('"${CMAKE_COMMAND}" -E echo "-DWITH=${CMAKE_CXX_COMPILER}" "\\\\;" "${CMAKE_COMMAND}" -E touch more.o')
     .replace(" VERBATIM", ""), None, ""),
    ("a command that names no compiler", command('"${CMAKE_COMMAND}" -E touch more.o "\\$HOME" "a|b"'), None, ""),
]


def told(name: str, value: str) -> dict[str, str]:
    return {name: value}


def without(name: str, *settings: str) -> dict[str, str]:
    return {name: ":".join(s for s in ENVIRONMENT[name].split(":") if s.split("=")[0] not in settings)}


SHORT = "a report has to end the program by a signal"
# (what, the plant in CMakeLists.txt, what the environment has besides, the ctest arguments or None for no run, words)
RAN: list[tuple[str, str, dict[str, str], "list[str] | None", str]] = [
    ("nothing", "", {}, [], ""),
    ("no ctest", "", {}, None, "no result file"),
    ("a listing", "", {}, ["-N"], "0 tests ran, and the lane runs"),
    ("a selection", "", {}, ["-E", "^unit$"], "1 registered tests are not in the result file: unit"),
    ("a test disabled", tests("DISABLED TRUE"), {}, [], "1 tests disabled: unit"),
    ("a test skipped, and so too few", tests('SKIP_RETURN_CODE 0'), {}, [], "tests ran, and the lane runs"),
    ("a test that fails", "add_test(NAME fails COMMAND \"${CMAKE_COMMAND}\" -E false)\n", {}, [], "1 tests failed: fails"),
    ("no report on the lane's list", "list(REMOVE_ITEM REPORTS vptr)\n", {}, [], "sanitizer-report-vptr: not there"),
    ("a report's test disabled", the_report("address", "DISABLED TRUE"), {}, [], "sanitizer-report-address: disabled"),
    ("a report's test skipped", the_report("address", "SKIP_RETURN_CODE 0"), {}, [],
     "sanitizer-report-address: notrun"),
    ("two tests of one name, one disabled",
     'file(WRITE "${CMAKE_BINARY_DIR}/more/CMakeLists.txt" "add_test(NAME unit COMMAND unit)\\n'
     'set_tests_properties(unit PROPERTIES DISABLED ON)\\n")\nadd_subdirectory("${CMAKE_BINARY_DIR}/more" more)\n',
     {}, [], "2 tests are named unit"),
    ("a report's test with its own environment", the_report("address", "ENVIRONMENT \"ASAN_OPTIONS=abort_on_error=1\""),
     {}, [], "says nothing of the lane's"),
    # In a program with both checks UBSAN_OPTIONS is read second, and what it says of the exit counts for ASan too.
    ("the exit code 0", "", {"ASAN_OPTIONS": ENVIRONMENT["ASAN_OPTIONS"] + ":abort_on_error=0:exitcode=0",
                             "UBSAN_OPTIONS": "abort_on_error=0:exitcode=0"}, [],
     "tests failed: qb-core-test-unit-sanitizer-report-address"),
    ("the exit code 0, for undefined", "", told("UBSAN_OPTIONS", "print_stacktrace=1:abort_on_error=0:exitcode=0"), [],
     "sanitizer-report-"),
    ("no signal, address", "", {"ASAN_OPTIONS": ENVIRONMENT["ASAN_OPTIONS"].replace("abort_on_error=1", "abort_on_error=0"),
                                "UBSAN_OPTIONS": "abort_on_error=0"}, [], f"sanitizer-report-address: run; {SHORT}"),
    ("no order of initialisation", "", without("ASAN_OPTIONS", "check_initialization_order", "strict_init_order"), [],
     f"sanitizer-report-init-order: notrun; {SHORT}"),
    ("no strict order of initialisation", "", without("ASAN_OPTIONS", "strict_init_order"), [],
     f"sanitizer-report-strict-init-order: notrun; {SHORT}"),
    ("a test's exit code 0", tests('ENVIRONMENT "ASAN_OPTIONS=exitcode=0"'), {}, [],
     "unit: with its own ASAN_OPTIONS=exitcode=0"),
    ("a test's exit code 0, set", tests('ENVIRONMENT_MODIFICATION "ASAN_OPTIONS=set:exitcode=0"'), {}, [],
     "unit: with its own ASAN_OPTIONS=exitcode=0"),
    ("a test's exit code 0, appended",
     tests('ENVIRONMENT_MODIFICATION "UBSAN_OPTIONS=string_append::abort_on_error=0:exitcode=0"'), {}, [],
     "unit: with its own UBSAN_OPTIONS=print_stacktrace=1:abort_on_error=1:abort_on_error=0:exitcode=0"),
    ("a test's exit code 0, put back", tests('ENVIRONMENT "ASAN_OPTIONS=exitcode=0" ENVIRONMENT_MODIFICATION '
                                             '"ASAN_OPTIONS=set:abort_on_error=1;ASAN_OPTIONS=reset:"'), {}, [],
     "unit: with its own ASAN_OPTIONS=exitcode=0"),
    ("a test without the lane's setting", tests('ENVIRONMENT_MODIFICATION "ASAN_OPTIONS=unset:"'), {}, [],
     "unit: with its own ASAN_OPTIONS="),
    ("a test's settings put before the lane's, whose own count",
     tests('ENVIRONMENT_MODIFICATION "UBSAN_OPTIONS=string_prepend:abort_on_error=0:"'), {}, [], ""),
    ("a test's ordinary exit, beside a skip code",
     tests('ENVIRONMENT "UBSAN_OPTIONS=abort_on_error=0" SKIP_RETURN_CODE 1'), {}, [], "unit: with its own UBSAN_OPTIONS="),
    ("an operation this script does not know", tests('ENVIRONMENT_MODIFICATION "ASAN_OPTIONS=path_list_append:a"'), {}, [],
     "unit: UNREADABLE, the operation"),
    ("the variable in a test's command",
     'add_test(NAME more COMMAND "${CMAKE_COMMAND}" -E env ASAN_OPTIONS=exitcode=0 $<TARGET_FILE:unit>)\n', {}, [],
     "more: UNREADABLE, its command names ASAN_OPTIONS"),
    ("the variable in a test's script",
     'add_test(NAME more COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_SOURCE_DIR}/sets.cmake")\n', {}, [],
     "sets.cmake:1 names ASAN_OPTIONS"),
    ("the variable in a script of the directory the test runs in",
     'configure_file(sets.cmake "${CMAKE_BINARY_DIR}/there/there.cmake" COPYONLY)\nadd_test(NAME more COMMAND '
     '"${CMAKE_COMMAND}" -P there.cmake WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/there")\n', {}, [],
     "there.cmake:1 names ASAN_OPTIONS"),
    ("the variable in a test's shell script",
     'add_test(NAME more COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/wrapped.sh")\n', {}, [], "wrapped.sh:1 names UBSAN_OPTIONS"),
    ("the variable in a relative script, in the test's own directory",
     'file(WRITE "run/fake.sh" "export UBSAN_OPTIONS=exitcode=0:abort_on_error=0\\nQB_SANITIZER_REPORT=undefined \\"$1\\"\\n")\n'
     'add_test(NAME more COMMAND sh fake.sh $<TARGET_FILE:report> WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/run")\n',
     {}, [], "fake.sh:1 names UBSAN_OPTIONS"),
    ("a relative script whose namesake beside the judge writes the variable",
     'file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/wrapped.sh" "# UBSAN_OPTIONS=exitcode=0\\nexit 0\\n")\n'
     'add_test(NAME more COMMAND sh wrapped.sh)\n', {}, [], ""),
    ("a real report and a successful command",
     'add_test(NAME more COMMAND sh -c "QB_SANITIZER_REPORT=undefined ./report || true")\n',
     {}, [], "more: a sanitizer's report in its output: runtime error: signed integer overflow"),
    *((f"a successful command with a report from {name}",
       f'add_test(NAME more COMMAND "${{CMAKE_COMMAND}}" -E echo "{line}")\n', {}, [], f"more: a sanitizer's report in its output: {name}:")
      for name, line in (("AddressSanitizer", "==7==ERROR: AddressSanitizer: heap-use-after-free"),
                         ("LeakSanitizer", "ERROR: LeakSanitizer: detected memory leaks"),
                         ("ThreadSanitizer", "WARNING: ThreadSanitizer: data race"),
                         ("MemorySanitizer", "WARNING: MemorySanitizer: use-of-uninitialized-value"))),
    ("a report in a test counted as skipped",
     'add_test(NAME more COMMAND "${CMAKE_COMMAND}" -E echo "SUMMARY: UndefinedBehaviorSanitizer: undefined-behavior")\n'
     'set_tests_properties(more PROPERTIES SKIP_REGULAR_EXPRESSION "SUMMARY")\n',
     {}, [], "more: a sanitizer's report in its output: UndefinedBehaviorSanitizer:"),
    ("the name of a sanitizer in ordinary output",
     'add_test(NAME more COMMAND "${CMAKE_COMMAND}" -E echo "running under AddressSanitizer")\n', {}, [], ""),
    ("the variable in a script's comment",
     'add_test(NAME more COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_SOURCE_DIR}/speaks.cmake")\n', {}, [], ""),
    ("a test's harmless setting", tests('ENVIRONMENT_MODIFICATION "UBSAN_OPTIONS=set:print_stacktrace=1"'), {}, [], ""),
    ("a word that is a script's name and no file", 'add_test(NAME more COMMAND "${CMAKE_COMMAND}" -E echo absent.py)\n', {}, [],
     ""),
    ("a test whose report ends by an exit code, which nothing reads",
     tests('ENVIRONMENT "ASAN_OPTIONS=' + ENVIRONMENT["ASAN_OPTIONS"].replace("abort_on_error=1", "abort_on_error=0") +
           ';UBSAN_OPTIONS=abort_on_error=0"'), {}, [], ""),
    ("a test's setting put back", tests('ENVIRONMENT_MODIFICATION "ASAN_OPTIONS=set:exitcode=0;ASAN_OPTIONS=reset:"'), {}, [],
     ""),
    ("a test's own variable", tests('ENVIRONMENT "QB_A=exitcode=0"'), {}, [], ""),
    ("a test's own path", tests('ENVIRONMENT_MODIFICATION "PATH=path_list_append:a"'), {}, [], ""),
]
THREAD_BUILT = [("nothing", "", None, ""), ("a unit without thread", options("-fno-sanitize=thread"), None, "does not check thread"),
                ("an object written by another command", "", by_hand, "unit.cpp.o: its object does not call __tsan_init")]
THREAD_RAN: list[tuple[str, str, dict[str, str], "list[str] | None", str]] = [
              ("nothing", "", {}, [], ""),
              ("a race that lets the program go on", "", told("TSAN_OPTIONS", "halt_on_error=0:exitcode=0"), [], "1 tests failed"),
              ("an ordinary exit", "", {"TSAN_OPTIONS": "abort_on_error=0", "UBSAN_OPTIONS": ""}, [], f"sanitizer-report-thread: run; {SHORT}")]


GTEST = {"googletest/include/gtest/gtest.h": "int gtest();\n", "googletest/src/gtest-all.cc":
         '#include <gtest/gtest.h>\nint gtest() { return 1; }\n', "googlemock/src/gmock-all.cc": "int gmock() { return 1; }\n",
         "README.md": "read by no unit\n"}
GTEST_PROJECT = """cmake_minimum_required(VERSION 3.24)
project(lane LANGUAGES CXX)
set(QB_GOOGLETEST_GIT_TAG v1 CACHE STRING "")
set(root "${CMAKE_BINARY_DIR}/_deps/googletest-src")
include_directories("${root}/googletest/include")
add_compile_options(-fsanitize=address)  # with it clang names a file of its own first among those it read
add_library(gtest STATIC "${root}/googletest/src/gtest-all.cc")
add_library(gmock STATIC "${root}/googlemock/src/gmock-all.cc")
"""


def rewritten(name: str, text: str) -> "Callable[[str, Callable], None]":
    def plant(checkout: str, git: Callable) -> None:
        with open(os.path.join(checkout, name), "w", encoding="utf-8") as fh:
            fh.write(text)
    return plant


def out_of_sight(checkout: str, git: Callable) -> None:
    git("update-index", "--assume-unchanged", "googletest/src/gtest-all.cc")
    rewritten("googletest/src/gtest-all.cc", "int placeholder = 0;\n")(checkout, git)


def committed(name: str, text: str) -> "Callable[[str, Callable], None]":
    def plant(checkout: str, git: Callable) -> None:
        rewritten(name, text)(checkout, git)
        git("commit", "-qam", "more")
    return plant


NO_PLANT = rewritten("untracked.txt", "read by no unit\n")
# (what, the plant in CMakeLists.txt, what is done to the checkout before the build, and after it, the refusal's words)
PINNED = [
    ("nothing", "", NO_PLANT, None, ""),
    ("another gtest-all.cc", "", rewritten("googletest/src/gtest-all.cc", "int placeholder = 0;\n"), None,
     "googletest/src/gtest-all.cc: not the file of v1"),
    ("another gtest-all.cc, git told not to look", "", out_of_sight, None, "googletest/src/gtest-all.cc: not the file of v1"),
    ("another gmock-all.cc", "", rewritten("googlemock/src/gmock-all.cc", "int placeholder = 0;\n"), None,
     "googlemock/src/gmock-all.cc: not the file of v1"),
    ("another header", "", rewritten("googletest/include/gtest/gtest.h", "int gtest(); // more\n"), None,
     "googletest/include/gtest/gtest.h: not the file of v1"),
    ("a header more, read", 'file(WRITE more.cpp "#include <gtest/more.h>\\n")\nadd_library(more more.cpp)\n',
     rewritten("googletest/include/gtest/more.h", "\n"), None, "googletest/include/gtest/more.h: no file of v1"),
    ("another commit", "", committed("googletest/src/gtest-all.cc", "int placeholder = 0;\n"), None, "not the file of v1"),
    ("a source of another directory", 'file(WRITE "${CMAKE_SOURCE_DIR}/own/gtest-all.cc" "int gtest();\\n")\n'
     'set_property(TARGET gtest PROPERTY SOURCES "${CMAKE_SOURCE_DIR}/own/gtest-all.cc")\n', NO_PLANT, None,
     "gtest-all.cc: wanted one unit"),
    ("two units of one source", 'add_library(twice STATIC "${root}/googletest/src/gtest-all.cc")\n', NO_PLANT, None,
     "gtest-all.cc: wanted one unit"),
    ("no gmock", "set_target_properties(gmock PROPERTIES EXCLUDE_FROM_ALL ON)\n", NO_PLANT, None,
     "gmock-all.cc: wanted one unit"),
    ("a header of the system's", 'file(WRITE "${CMAKE_SOURCE_DIR}/system/gtest/gtest.h" "int gtest();\\n")\n'
     'file(WRITE more.cpp "#include <gtest/gtest.h>\\n")\nadd_library(more more.cpp)\n'
     'target_include_directories(more BEFORE PRIVATE system)\n', NO_PLANT, None, "a header of another GoogleTest"),
    ("a tag that is not there", "set_property(CACHE QB_GOOGLETEST_GIT_TAG PROPERTY VALUE v2)\n", NO_PLANT, None,
     "no pinned GoogleTest to compare with"),
    ("a file changed after the build", "", NO_PLANT,
     rewritten("googletest/include/gtest/gtest.h", "int gtest(); // more\n"), "the tree is not built"),
    ("a commit that changes what no unit reads", "", committed("README.md", "more\n"), None, ""),
]


class Tree:
    """The small project, and its build directory."""

    def __init__(self, top: str, compiler: str, lane: str):
        self.top, self.build, self.compiler, self.lane = top, os.path.join(top, "build tree"), compiler, lane
        os.makedirs(top)
        for name, text in FILES.items():
            with open(os.path.join(top, name), "w", encoding="utf-8") as fh:
                fh.write(text)
        self.plain: dict[str, object] = {}

    def run(self, *words: str, env: "dict[str, str] | None" = None) -> "subprocess.CompletedProcess[str]":
        return subprocess.run(words, cwd=self.top, env=env or os.environ, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, text=True, errors="replace")

    def made(self, plant: str, project: str = PROJECT) -> str:
        """Configures and builds the project with a plant: what was printed where that failed."""
        with open(os.path.join(self.top, "CMakeLists.txt"), "w", encoding="utf-8") as fh:
            text = project
            if plant.startswith("list("):  # before the reports are registered
                text = text.replace("foreach(name", plant + "foreach(name")
                plant = ""
            fh.write(text + plant)
        checks, reports = LANES[self.lane]
        beside = self.compiler.replace("clang++", "clang")
        done = self.run("cmake", "-S", ".", "-B", self.build, "-G", "Ninja", f"-DCMAKE_CXX_COMPILER={self.compiler}",
                        f"-DCMAKE_C_COMPILER={beside}", "-DCMAKE_BUILD_TYPE=Debug", f"-DLIST={checks}",
                        f"-DREPORT={REPORT}", "-DREPORTS=" + ";".join(reports))
        if done.returncode == 0:
            done = self.run("cmake", "--build", self.build)
        return done.stdout if done.returncode else ""

    def seen(self) -> str:
        """What a plant can change: the graph, the tests, the files under the build tree by their time."""
        unit, code = os.path.join(self.build, "CMakeFiles/unit.dir/unit.cpp.o"), "none"
        if os.path.isfile(unit):
            with open(unit, "rb") as fh:
                code = str(hash(fh.read()))
        return (left_to_build(self.build) + self.run("ninja", "-C", self.build, "-t", "compdb").stdout
                + self.run("ctest", "--test-dir", self.build, "--show-only=json-v1").stdout + code)


def judged(tree: Tree, words: list[str], env: dict[str, str], wanted: str) -> str:
    """What is not as wanted in a judge's answer, "" for nothing."""
    done = tree.run(sys.executable, *words, env=env)
    if not wanted:
        return "" if done.returncode == 0 else f"refused (exit {done.returncode}): {done.stdout[-900:]}"
    if done.returncode != 1 or "::error::" not in done.stdout:
        return f"exit {done.returncode}: {done.stdout[-900:]}"
    return "" if wanted in done.stdout else f"refused in other words: {done.stdout[-900:]}"


def main(argv: list[str]) -> int:
    compiler = shutil.which(argv[1] if len(argv) > 1 else "clang++") or ""
    missing = [name for name in ("cmake", "ctest", "git", "ninja", "nm") if not shutil.which(name)] + ([] if compiler else ["clang++"])
    if missing:
        print(f"check-sanitizer-selftest: {', '.join(missing)} not found", file=sys.stderr)
        return 2
    work = tempfile.mkdtemp(prefix="qb-lane-")
    failed, cases = [], 0
    try:
        for judge, *words in [("lines",), ("lines", "."), ("lines", ".", ""), ("gtest-provenance",), ("run",), ("run", ".", "r", "9"),
                              ("run", ".", "r", "a", "vptr"), ("run", ".", "r", "9", ""),
                              ("run", ".", "r", "9", "vptr", "-L"), ("run", ".", "r", "9", "vptr", "--rerun-failed", "-L")]:
            done = subprocess.run([sys.executable, os.path.join(HERE, f"check-sanitizer-{judge}.py"), *words],
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            cases += 1
            if done.returncode != 2 or "Traceback" in done.stdout:
                failed.append(f"check-sanitizer-{judge}.py {words}")
                print(f"  MISSED   {failed[-1]}: exit {done.returncode}, where 2 says that it is not called so")
        cases += 1
        try:  # `sh` ends it at the #; what is behind it is read all the same
            failed.append(f"a quote that never closes: {jobs('clang++ -c a.cpp # it' + chr(39) + 's')}")
        except Unreadable as why:
            print(f"  as wanted  a quote that never closes: {why}")
        for lane, built, ran in (("address", BUILT, RAN), ("thread", THREAD_BUILT, THREAD_RAN)):
            checks, reports = LANES[lane]
            env = {**os.environ, **ENVIRONMENT, "NINJA_STATUS": "[%p] "}  # a line of Ninja's that is not its own

            def answered(what: str, wrong: str) -> None:
                nonlocal cases
                cases += 1
                print(f"  {'MISSED ' if wrong else 'as wanted'}  {lane}: {what}" + (f": {wrong}" if wrong else ""), flush=True)
                if wrong:
                    failed.append(what)

            tree = Tree(os.path.join(work, lane, "built"), compiler, lane)
            for what, plant, after, wanted in built:
                wrong = tree.made(plant)
                if not wrong:
                    if after:
                        after(tree)
                    seen = tree.seen()
                    plain = tree.plain.setdefault("seen", seen)
                    wrong = "the plant changed nothing" if what != "nothing" and seen == plain else judged(
                        tree, [os.path.join(HERE, "check-sanitizer-lines.py"), tree.build, checks], env, wanted)
                answered(what, wrong)
                if after:  # so that the next case builds what this one spoiled
                    shutil.rmtree(tree.build)
                    os.utime(os.path.join(tree.top, "part.cpp"))

            tree = Tree(os.path.join(work, lane, "ran"), compiler, lane)
            result = os.path.join(tree.build, "results.xml")
            for what, plant, more, arguments, wanted in ran:
                wrong = tree.made(plant)
                if not wrong:
                    seen = tree.seen()
                    plain = tree.plain.setdefault("seen", seen)
                    if what != "nothing" and seen == plain and all(env.get(k) == v for k, v in more.items()) and arguments == []:
                        wrong = "the plant changed nothing"
                    here = {**env, **more}
                    if os.path.exists(result):
                        os.remove(result)
                    if arguments is not None:
                        tree.run("ctest", "--test-dir", tree.build, "--output-junit", result, *arguments, env=here)
                    floor = str(len(reports) + 1)
                    wrong = wrong or judged(tree, [os.path.join(HERE, "check-sanitizer-run.py"), tree.build, result, floor,
                                                   ",".join(reports)], here, wanted)
                answered(what, wrong)
            tree.made("")
            tree.run("ctest", "--test-dir", tree.build, "--output-junit", result, env=env)
            with open(result, encoding="utf-8") as fh:
                text = fh.read()
            with open(result, "w", encoding="utf-8") as fh:
                fh.write(text.replace("</testsuite>", '<testcase name="of_no_tree" status="run"/></testsuite>'))
            answered("the result of another tree", judged(
                tree, [os.path.join(HERE, "check-sanitizer-run.py"), tree.build, result, "1", reports[0]], env,
                "1 tests of the result file are not registered: of_no_tree"))
            # a part of the tree, run on purpose: the judge is given the options that select it
            part, whole = ["-E", "^unit$"], str(len(reports) + 1)
            for what, ran_with, judged_with, floor, wanted in (
                    ("a selection the judge is given", part, part, str(len(reports)), ""),
                    ("a selection too small for its floor", part, part, whole, "tests ran, and the lane runs"),
                    ("the whole suite, where a selection is asked for", [], part, "1",
                     "1 tests of the result file are not registered: unit"),
                    ("another selection than the judge is given", ["-R", "^unit$"], part, "1",
                     f"{len(reports)} registered tests are not in the result file"),
                    ("a selection of nothing", ["-R", "^none$"], ["-R", "^none$"], "1", "0 tests ran, and the lane runs"),
                    ("a selection without the reports", ["-R", "^unit$"], ["-R", "^unit$"], "1",
                     f"sanitizer-report-{reports[0]}: not there")):
                if os.path.exists(result):
                    os.remove(result)
                tree.run("ctest", "--test-dir", tree.build, "--output-junit", result, *ran_with, env=env)
                answered(what, judged(tree, [os.path.join(HERE, "check-sanitizer-run.py"), tree.build, result, floor,
                                             ",".join(reports), *judged_with], env, wanted))
            before = os.path.getmtime(os.path.join(tree.build, ".ninja_log")) - 5
            os.utime(result, (before, before))
            answered("the result of an earlier build", judged(
                tree, [os.path.join(HERE, "check-sanitizer-run.py"), tree.build, result, "1", reports[0]], env,
                "older than the last build"))

        for number, (what, plant, before_it, after, wanted) in enumerate(PINNED):
            lane = "address"
            tree = Tree(os.path.join(work, f"pinned{number}"), compiler, lane)
            checkout = os.path.join(tree.build, "_deps/googletest-src")
            for name, text in GTEST.items():
                os.makedirs(os.path.dirname(os.path.join(checkout, name)), exist_ok=True)
                with open(os.path.join(checkout, name), "w", encoding="utf-8") as fh:
                    fh.write(text)

            def git(*words: str) -> None:
                subprocess.run(["git", "-c", "user.name=a", "-c", "user.email=a@example.org", "-C", checkout, *words],
                               check=True, stdout=subprocess.DEVNULL, env={**os.environ, "GIT_CONFIG_GLOBAL": os.devnull})

            git("init", "-q")
            git("add", ".")
            git("commit", "-qm", "v1")
            git("tag", "v1")
            before_it(checkout, git)
            wrong = tree.made(plant, GTEST_PROJECT)
            if not wrong and after:
                after(checkout, git)
                later = os.path.getmtime(os.path.join(tree.build, ".ninja_log")) + 5
                os.utime(os.path.join(checkout, "googletest/include/gtest/gtest.h"), (later, later))
            answered("GoogleTest, " + what, wrong or judged(
                tree, [os.path.join(HERE, "check-sanitizer-gtest-provenance.py"), tree.build],
                {**os.environ, "GIT_DIR": work}, wanted))  # as a hook has it: another repository's
    finally:
        shutil.rmtree(work, ignore_errors=True)
    print(f"check-sanitizer-selftest: {'FAILED -- ' + '; '.join(failed) if failed else 'OK'} -- {cases} cases")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(bounded(lambda: main(sys.argv), 1200))
