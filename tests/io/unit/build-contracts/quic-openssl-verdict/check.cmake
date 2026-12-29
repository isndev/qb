# qb-io-test-unit-quic-openssl-verdict (Huly QB-1185, QB-1190, QB-1213, QB-1262). The OpenSSL and QUIC decisions
# qbDependencies.cmake takes (cmake/qbOpenSSL.cmake) on libraries planted in a scratch root, through the fixture beside
# this file:
# - two OpenSSL majors disable QUIC with a warning, and QB_REQUIRE_FEATURES=ON makes that a configure error -- what the
#   qb CI lanes configure with -- while one major enables QUIC silently, two copies of one major keep it with a warning
#   and never fail, and an absent libngtcp2 fails only a required QUIC; a parent's FindNgtcp2 module that won the search
#   is not compared. Planted readings, on every platform.
# - a libngtcp2 found without a part qb needs is not found, its message naming the entries missing and what to install
#   for each, or the module that said so with every part set (Huly QB-1284); one older than 1.16.0, a snapshot of it
#   (1.16.0-DEV) included, is found and unusable when complete -- an error under QB_REQUIRE_FEATURES=ON, QUIC automatic
#   too -- and read as absent when it lacks its OpenSSL helper as well, its age named first. Planted headers and
#   libraries, on every platform.
# - qb's own headers, libssl and libcrypto not one major -- a half-cleared cache -- stop the configure, QUIC or not, with
#   the three majors and the remedy, which then works (POSIX: read through a stand-in tool that prints the planted
#   listing, as the module reads otool or readelf); a static or unread library takes its headers' major; LibreSSL, and
#   a system whose file names need not carry the release's major, are not compared; an OpenSSL older than qb's minimum,
#   3.0 -- by FindOpenSSL's version or the header's own -- is refused for that, its readings agreeing or not, with a
#   command printed on a line of its own that, run as printed on the build directory, finds another (QB-1213); so is one
#   whose opensslv.h, and what it includes with a relative quoted #include two levels deep, carries no version -- a file
#   not read deciding nothing, a warning naming it (QB-1262).
# - the files read are inputs of the configure: `cmake --build` re-runs it when a library is rewritten, when the link the
#   search found is moved onto a file older than the build -- as a package manager restores an archive's times -- and
#   the one it named removed (libngtcp2's, qb's libssl), when qb's opensslv.h changes, and when files vanish: a path the
#   search found is then searched again -- found where an upgrade put it, pkg-config asked again; found nowhere, the
#   configure stops and names it, never building on without it -- and the build converges, never re-running for ever,
#   while a path set by hand or never there (a library a superbuild builds) is kept and said. qb's OpenSSL is an input
#   with libngtcp2 or without it. In a Homebrew-shaped planted root searched by qb's FindNgtcp2.cmake and
#   CMake's FindOpenSSL, with Ninja and with Unix Makefiles, each where its tool is found (POSIX). On macOS, an upgrade
#   that keeps the old keg moves only the install name the found Cellar path carries: that re-runs it too when the new
#   keg's files are newer than the build directory (Homebrew relocates a bottle's dylibs as it pours them, so their
#   time is the upgrade's), and when the keg the link named is removed; the library read is the one the install name
#   names -- libngtcp2's, and qb's libssl for its own check. A file older than the build directory at a path read before,
#   that path still there, is not seen by the build tool: qb-io-test-unit-ngtcp2-openssl-listing reports it.
#
#   cmake -DQB_CMAKE_MODULE_DIR=<qb>/cmake -DWORK_DIR=<scratch directory> -DGENERATOR=<this build's>
#         [-DPLATFORM=..] [-DTOOLSET=..] [-DMAKE_PROGRAM=..] -P check.cmake

cmake_minimum_required(VERSION 3.24)
include("${CMAKE_CURRENT_LIST_DIR}/../../../../shared/bounded.cmake")
qb_bounded_contract(280)

foreach(_required QB_CMAKE_MODULE_DIR WORK_DIR GENERATOR)
    if(NOT ${_required})
        message(FATAL_ERROR "quic-openssl-verdict: ${_required} is required")
    endif()
endforeach()
set(_fixture "${CMAKE_CURRENT_LIST_DIR}/fixture")
file(REMOVE_RECURSE "${WORK_DIR}")
# FindOpenSSL would search OPENSSL_ROOT_DIR and nothing else, and every search a <package>_ROOT before a planted prefix;
# every fresh build tree takes a toolchain file (3.21 on): a cross one makes each a cross build. The test is registered
# with all of them set (Huly QB-1484).
foreach(_env OPENSSL_ROOT_DIR OpenSSL_ROOT OPENSSL_ROOT Ngtcp2_ROOT NGTCP2_ROOT CMAKE_TOOLCHAIN_FILE)
    unset(ENV{${_env}})
endforeach()
set(_env "") # an environment for the fixture's configures and builds: `cmake -E env` arguments

file(MAKE_DIRECTORY "${WORK_DIR}")

set(_posix FALSE)
if(NOT WIN32 AND EXISTS /bin/sh)
    set(_posix TRUE)
endif()

# A planted library is a file whose content is the listing the stand-in tool prints for it, in the host's format; its
# install name, for `otool -D`, is the content of <file>.id when there is one.
set(_tool "${WORK_DIR}/tool")
if(_posix)
    file(WRITE "${_tool}" "#!/bin/sh\necho \"$2:\"\nif [ \"$1\" = -D ]; then [ -f \"$2.id\" ] && cat \"$2.id\"; exit 0; fi\n"
                          "cat \"$2\"\n")
    file(CHMOD "${_tool}" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
endif()
function(plant file ssl_major crypto_major)
    set(_format ELF)
    if(APPLE)
        set(_format MACHO)
    endif()
    plant_as(${_format} "${file}" "${ssl_major}" "${crypto_major}")
endfunction()
function(plant_as format file ssl_major crypto_major) # plant(), in <format>: MACHO or ELF, whatever the host's
    set(_listing "")
    foreach(_name IN ITEMS ssl crypto)
        set(_major "${${_name}_major}")
        if("${_major}" STREQUAL "")
            continue()
        endif()
        if(format STREQUAL "MACHO")
            string(APPEND _listing "\t/opt/o${_major}/lib/lib${_name}.${_major}.dylib (compatibility version ${_major}.0.0)\n")
        else()
            string(APPEND _listing " 0x0000000000000001 (NEEDED)             Shared library: [lib${_name}.so.${_major}]\n")
        endif()
    endforeach()
    get_filename_component(_dir "${file}" DIRECTORY)
    file(MAKE_DIRECTORY "${_dir}")
    file(WRITE "${file}" "${_listing}")
endfunction()
function(escape text out_var) # <text> as a regex that matches it
    string(REGEX REPLACE "([][+.*()^$?|\\\\{}])" "\\\\\\1" _escaped "${text}")
    set(${out_var} "${_escaped}" PARENT_SCOPE)
endfunction()

# configure_fixture(<case> <build dir> OK|FAIL [AS_PRINTED] <-D...>... [MUST <regex>...] [NOT <regex>...]
#                   [HAS <line regex>...] [LINE <line regex>...]): configures the fixture, then checks its exit, its
# output (MUST hold each regex, NOT none) and verdict.txt (HAS a line matching each). The output's lines are joined
# first for MUST and NOT -- CMake wraps a message's text, two spaces after a sentence's period -- and not
# for LINE, a whole line of the output as printed. AS_PRINTED runs cmake with the arguments given and nothing of the
# harness's own -- no argument, no _env setting -- on a build directory a configure of the case made
# (printed_command()); the output is kept in <case>/output.txt.
set(_cases 0)
set(_failures "")
function(configure_fixture name build expect)
    set(_args -S "${_fixture}" -B "${build}" -G "${GENERATOR}" --no-warn-unused-cli
              "-DQB_CMAKE_MODULE_DIR=${QB_CMAKE_MODULE_DIR}"
              "-DRESULT_DIR=${WORK_DIR}/${name}" "-DPLANT_ROOT=${WORK_DIR}/${name}/root")
    if(PLATFORM)
        list(APPEND _args -A "${PLATFORM}")
    endif()
    if(TOOLSET)
        list(APPEND _args -T "${TOOLSET}")
    endif()
    if(MAKE_PROGRAM)
        list(APPEND _args "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}")
    endif()
    if(APPLE)
        list(APPEND _args "-DNGTCP2_OTOOL_EXECUTABLE=${_tool}")
    elseif(_posix)
        list(APPEND _args "-DCMAKE_READELF=${_tool}")
    endif()
    # A case that does not test the openssl command names one, as a parent project's variable does, which qb takes as
    # given: nothing searched, nothing run -- else each configure and each re-run tried the commands it found with an
    # RSA key and a certificate.
    if(NOT name MATCHES "^openssl-command")
        list(APPEND _args "-DPARENT_OPENSSL_EXECUTABLE=${WORK_DIR}/no-command/openssl")
    endif()
    set(_kind DEFINE)
    set(_checks "")
    if(ARGC GREATER 3 AND "${ARGV3}" STREQUAL "AS_PRINTED")
        set(_args "")
        set(_env "")
        list(REMOVE_AT ARGN 0)
    endif()
    foreach(_arg IN LISTS ARGN)
        if(_arg STREQUAL "MUST" OR _arg STREQUAL "NOT" OR _arg STREQUAL "HAS" OR _arg STREQUAL "LINE")
            set(_kind "${_arg}")
        elseif(_kind STREQUAL "DEFINE")
            list(APPEND _args "${_arg}")
        else()
            list(APPEND _checks "${_kind}" "${_arg}")
        endif()
    endforeach()
    execute_process(COMMAND "${CMAKE_COMMAND}" -E env ${_env} "${CMAKE_COMMAND}" ${_args}
                    RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _out)
    string(REGEX REPLACE "[ \t\r]*\n[ \t]*" " " _flat "${_out}")
    file(WRITE "${WORK_DIR}/${name}/output.txt" "${_out}")
    set(_verdict "")
    if(EXISTS "${WORK_DIR}/${name}/verdict.txt")
        file(READ "${WORK_DIR}/${name}/verdict.txt" _verdict)
    endif()
    math(EXPR _n "${_cases} + 1")
    set(_cases ${_n} PARENT_SCOPE)
    set(_wrong "")
    if(expect STREQUAL "OK" AND NOT _rc EQUAL 0)
        string(APPEND _wrong "\n    the configure failed (${_rc})")
    elseif(expect STREQUAL "FAIL" AND _rc EQUAL 0)
        string(APPEND _wrong "\n    the configure succeeded")
    endif()
    list(LENGTH _checks _length)
    set(_i 0)
    while(_i LESS _length)
        list(GET _checks ${_i} _kind)
        math(EXPR _i "${_i} + 1")
        list(GET _checks ${_i} _check)
        math(EXPR _i "${_i} + 1")
        if(_kind STREQUAL "MUST" AND NOT "${_flat}" MATCHES "${_check}")
            string(APPEND _wrong "\n    no '${_check}' in its output")
        elseif(_kind STREQUAL "NOT" AND "${_flat}" MATCHES "${_check}")
            string(APPEND _wrong "\n    '${_check}' in its output")
        elseif(_kind STREQUAL "HAS" AND NOT "\n${_verdict}" MATCHES "\n${_check}\n")
            string(APPEND _wrong "\n    verdict.txt has no line '${_check}'")
        elseif(_kind STREQUAL "LINE" AND NOT "\n${_out}\n" MATCHES "\n${_check}\n") # as printed: not wrapped
            string(APPEND _wrong "\n    no line '${_check}' in its output")
        endif()
    endwhile()
    if(_wrong)
        set(_failures "${_failures}\n  ${name}:${_wrong}\n    verdict.txt: ${_verdict}\n    output: ${_flat}" PARENT_SCOPE)
    endif()
endfunction()

# printed_command(<case> <OPENSSL_ROOT_DIR> <build dir> <out_var>): the remedy command the case's last configure printed
# on a line of its own (cmake -U ...), its <it> and <build directory> filled in, as configure_fixture(AS_PRINTED)'s
# arguments: what a user who copies it runs. Nothing printed: arguments cmake refuses, so the configure fails.
function(printed_command name root build out_var)
    file(READ "${WORK_DIR}/${name}/output.txt" _out)
    if(NOT "\n${_out}\n" MATCHES "\n +cmake (-U [^\n]*)\n")
        set(${out_var} "--no-remedy-command-printed" PARENT_SCOPE)
        return()
    endif()
    string(REPLACE "<build directory>" "@BUILD@" _line "${CMAKE_MATCH_1}")
    string(REPLACE "<it>" "@IT@" _line "${_line}")
    separate_arguments(_args UNIX_COMMAND "${_line}")
    list(TRANSFORM _args REPLACE "@IT@" "${root}")
    list(TRANSFORM _args REPLACE "^@BUILD@$" "${build}")
    set(${out_var} ${_args} PARENT_SCOPE)
endfunction()

# A planted libngtcp2 under <case>/root -- its headers and its core library; the crypto helper is each case's -- as the
# cache entries that make qb's FindNgtcp2.cmake find it, into <out_var>.
function(plant_ngtcp2 name out_var)
    set(_root "${WORK_DIR}/${name}/root")
    file(MAKE_DIRECTORY "${_root}/include/ngtcp2" "${_root}/lib")
    foreach(_header ngtcp2.h ngtcp2_crypto.h ngtcp2_crypto_ossl.h)
        file(WRITE "${_root}/include/ngtcp2/${_header}" "")
    endforeach()
    file(WRITE "${_root}/lib/libngtcp2.planted" "")
    set(${out_var} "-DNGTCP2_INCLUDE_DIR=${_root}/include" "-DNGTCP2_LIBRARY=${_root}/lib/libngtcp2.planted"
        "-DNGTCP2_CRYPTO_INCLUDE_DIR=${_root}/include" "-DNGTCP2_CRYPTO_OSSL_INCLUDE_DIR=${_root}/include" PARENT_SCOPE)
endfunction()
# plant_ngtcp2_without(<case> <version> <out_var> <part>...): a planted libngtcp2 under <case>/root whose headers carry
# <version> (ngtcp2/version.h) and which lacks each <part> named -- core (its core library), helper (the OpenSSL
# helper's library), crypto_h (ngtcp2/ngtcp2_crypto.h), ossl_h (ngtcp2/ngtcp2_crypto_ossl.h) --, as the cache entries
# that make qb's FindNgtcp2.cmake find the parts there: the search for a part left out finds nothing in the root.
function(plant_ngtcp2_without name version out_var)
    set(_root "${WORK_DIR}/${name}/root")
    file(MAKE_DIRECTORY "${_root}/include/ngtcp2" "${_root}/lib")
    file(WRITE "${_root}/include/ngtcp2/ngtcp2.h" "")
    file(WRITE "${_root}/include/ngtcp2/version.h" "#define NGTCP2_VERSION \"${version}\"\n")
    set(_args "-DNGTCP2_INCLUDE_DIR=${_root}/include")
    if(NOT "core" IN_LIST ARGN)
        file(WRITE "${_root}/lib/libngtcp2.planted" "")
        list(APPEND _args "-DNGTCP2_LIBRARY=${_root}/lib/libngtcp2.planted")
    endif()
    if(NOT "helper" IN_LIST ARGN)
        file(WRITE "${_root}/lib/helper" "")
        list(APPEND _args "-DNGTCP2_CRYPTO_OSSL_LIBRARY=${_root}/lib/helper")
    endif()
    if(NOT "crypto_h" IN_LIST ARGN)
        file(WRITE "${_root}/include/ngtcp2/ngtcp2_crypto.h" "")
        list(APPEND _args "-DNGTCP2_CRYPTO_INCLUDE_DIR=${_root}/include")
    endif()
    if(NOT "ossl_h" IN_LIST ARGN)
        file(WRITE "${_root}/include/ngtcp2/ngtcp2_crypto_ossl.h" "")
        list(APPEND _args "-DNGTCP2_CRYPTO_OSSL_INCLUDE_DIR=${_root}/include")
    endif()
    set(${out_var} ${_args} PARENT_SCOPE)
endfunction()

set(_majors "two OpenSSL majors in one process crash at the first QUIC handshake - QUIC support disabled")
set(_required "QB_REQUIRE_FEATURES=ON, so this downgrade is an error")
set(_unread "-DOPENSSL_SSL_LIBRARY=/nonexistent/libssl.so" "-DOPENSSL_CRYPTO_LIBRARY=/nonexistent/libcrypto.so"
            "-DOPENSSL_VERSION=3.5.9" "-DOPENSSL_INCLUDE_DIR=/nonexistent/include")

# Planted readings, every platform: qb's libraries are not there to read, so its side is its headers' major.
plant_ngtcp2(majors-required _ngtcp2)
file(WRITE "${WORK_DIR}/majors-required/root/lib/helper" "")
configure_fixture(majors-required "${WORK_DIR}/majors-required/build" FAIL ${_ngtcp2} ${_unread}
                  "-DNGTCP2_CRYPTO_OSSL_LIBRARY=${WORK_DIR}/majors-required/root/lib/helper"
                  "-DPLANTED_NGTCP2=4|/opt/o4/lib/libssl.4.dylib|4|/opt/o4/lib/libcrypto.4.dylib"
                  "-DQB_REQUIRE_FEATURES=ON"
                  MUST "CMake Error" "${_required}" "${_majors}"
                       "links OpenSSL 4 \\(/opt/o4/lib/libssl\\.4\\.dylib\\) and qb links OpenSSL 3 "
                       "Build qb against the OpenSSL libngtcp2 uses \\(-DOPENSSL_ROOT_DIR=/opt/o4\\)")
plant_ngtcp2(majors _ngtcp2)
file(WRITE "${WORK_DIR}/majors/root/lib/helper" "")
configure_fixture(majors "${WORK_DIR}/majors/build" OK ${_ngtcp2} ${_unread}
                  "-DNGTCP2_CRYPTO_OSSL_LIBRARY=${WORK_DIR}/majors/root/lib/helper"
                  "-DPLANTED_NGTCP2=4|/opt/o4/lib/libssl.4.dylib|4|/opt/o4/lib/libcrypto.4.dylib"
                  "-DQB_REQUIRE_FEATURES=OFF"
                  MUST "CMake Warning" "${_majors}" NOT "${_required}" "its TLS loads both"
                  HAS "QB_HAS_QUIC=FALSE" HAS "VERDICT=MAJORS" HAS "COMPARED=TRUE" HAS "LIBRARIES=")
plant_ngtcp2(one-major _ngtcp2)
file(WRITE "${WORK_DIR}/one-major/root/lib/helper" "")
configure_fixture(one-major "${WORK_DIR}/one-major/build" OK ${_ngtcp2} ${_unread}
                  "-DNGTCP2_CRYPTO_OSSL_LIBRARY=${WORK_DIR}/one-major/root/lib/helper" "-DPLANTED_NGTCP2=3||3|"
                  "-DQB_REQUIRE_FEATURES=ON"
                  NOT "CMake Warning" "OpenSSL majors"
                  MUST "Found libngtcp2 QUIC transport stack \\(its version is told by no ngtcp2/version\\.h under "
                  HAS "QB_HAS_QUIC=TRUE" HAS "VERDICT=" HAS "LIBRARIES=Ngtcp2::ngtcp2.Ngtcp2::crypto_ossl")
# The version of the libngtcp2 found is said when all is well -- the one its headers carry, which the floor is read
# against (Huly QB-1284): a configure log names what QUIC is built on. One older than the floor is refused in words, and
# the line that says QUIC was found is not printed; one whose headers carry no version (above) says so.
plant_ngtcp2(version-told _ngtcp2)
file(WRITE "${WORK_DIR}/version-told/root/lib/helper" "")
file(WRITE "${WORK_DIR}/version-told/root/include/ngtcp2/version.h" "#define NGTCP2_VERSION \"1.20.0\"\n")
configure_fixture(version-told "${WORK_DIR}/version-told/build" OK ${_ngtcp2} ${_unread}
                  "-DNGTCP2_CRYPTO_OSSL_LIBRARY=${WORK_DIR}/version-told/root/lib/helper" "-DPLANTED_NGTCP2=3||3|"
                  "-DQB_REQUIRE_FEATURES=ON"
                  MUST "Found libngtcp2 QUIC transport stack: 1\\.20\\.0 \\(" NOT "CMake Warning" "its version is told by no"
                  HAS "QB_HAS_QUIC=TRUE")
plant_ngtcp2(version-under-the-floor _ngtcp2)
file(WRITE "${WORK_DIR}/version-under-the-floor/root/lib/helper" "")
file(WRITE "${WORK_DIR}/version-under-the-floor/root/include/ngtcp2/version.h" "#define NGTCP2_VERSION \"1.15.0\"\n")
configure_fixture(version-under-the-floor "${WORK_DIR}/version-under-the-floor/build" OK ${_ngtcp2} ${_unread}
                  "-DNGTCP2_CRYPTO_OSSL_LIBRARY=${WORK_DIR}/version-under-the-floor/root/lib/helper"
                  "-DPLANTED_NGTCP2=3||3|" "-DQB_REQUIRE_FEATURES=OFF"
                  MUST "libngtcp2 1\\.15\\.0 \\([^)]*\\) is older than 1\\.16\\.0, the oldest qb's QUIC compiles with - QUIC support disabled"
                  NOT "Found libngtcp2 QUIC transport stack"
                  HAS "QB_HAS_QUIC=FALSE")
# A libngtcp2 found without a part qb needs is not found (Huly QB-1284): its message names the entries missing and what
# to install for them -- its core library; its OpenSSL helper, for the helper's library or its own header; the header
# every crypto helper includes, named as a file: ngtcp2 installs it with any of its helpers, and Debian's libngtcp2-dev
# ships it, not the OpenSSL helper's package. QUIC automatic says it and goes on, QB_REQUIRE_FEATURES or not;
# QB_WITH_QUIC=ON warns, and stops under QB_REQUIRE_FEATURES=ON, the same words first.
set(_auto "-DQB_WITH_QUIC=AUTO" "-DQB_REQUIRE_FEATURES=ON")
set(_found_without "libngtcp2 1\\.26\\.0 \\([^)]*\\) was found without")
set(_core "its core library \\(libngtcp2\\)")
set(_helper "its OpenSSL helper \\(libngtcp2_crypto_ossl\\)")
set(_shared "the header its crypto helpers share \\(ngtcp2/ngtcp2_crypto\\.h\\)")
plant_ngtcp2_without(without-core 1.26.0 _ngtcp2 core)
configure_fixture(without-core "${WORK_DIR}/without-core/build" OK ${_ngtcp2} ${_unread} ${_auto}
                  MUST "-- \\[qb\\] ${_found_without} NGTCP2_LIBRARY -- install ${_core} - QUIC transport auto-disabled"
                  NOT "CMake Warning" "OpenSSL helper" "ngtcp2_crypto\\.h"
                  HAS "QB_HAS_QUIC=FALSE" "NGTCP2=FALSE")
plant_ngtcp2_without(without-helper 1.26.0 _ngtcp2 helper)
configure_fixture(without-helper "${WORK_DIR}/without-helper/build" OK ${_ngtcp2} ${_unread} ${_auto}
                  MUST "-- \\[qb\\] ${_found_without} NGTCP2_CRYPTO_OSSL_LIBRARY -- install ${_helper} - QUIC transport auto-disabled"
                  NOT "CMake Warning" "core library" "ngtcp2_crypto\\.h"
                  HAS "QB_HAS_QUIC=FALSE" "NGTCP2=FALSE")
plant_ngtcp2_without(without-helper-header 1.26.0 _ngtcp2 ossl_h)
configure_fixture(without-helper-header "${WORK_DIR}/without-helper-header/build" OK ${_ngtcp2} ${_unread} ${_auto}
                  MUST "-- \\[qb\\] ${_found_without} NGTCP2_CRYPTO_OSSL_INCLUDE_DIR -- install ${_helper} - QUIC transport auto-disabled"
                  NOT "CMake Warning" "core library" "ngtcp2_crypto\\.h"
                  HAS "QB_HAS_QUIC=FALSE" "NGTCP2=FALSE")
plant_ngtcp2_without(without-shared-header 1.26.0 _ngtcp2 crypto_h)
configure_fixture(without-shared-header "${WORK_DIR}/without-shared-header/build" OK ${_ngtcp2} ${_unread} ${_auto}
                  MUST "-- \\[qb\\] ${_found_without} NGTCP2_CRYPTO_INCLUDE_DIR -- install ${_shared} - QUIC transport auto-disabled"
                  NOT "CMake Warning" "core library" "OpenSSL helper"
                  HAS "QB_HAS_QUIC=FALSE" "NGTCP2=FALSE")
# A libngtcp2 with no crypto helper at all (headers and core library alone): the helper and the shared header, one
# sentence; with the core library missing too, the three. QB_WITH_QUIC=ON asks for QUIC: a warning, then an error.
plant_ngtcp2_without(without-crypto 1.26.0 _ngtcp2 helper crypto_h ossl_h)
string(CONCAT _without_crypto "${_found_without} NGTCP2_CRYPTO_OSSL_LIBRARY, NGTCP2_CRYPTO_INCLUDE_DIR, "
                              "NGTCP2_CRYPTO_OSSL_INCLUDE_DIR -- install ${_helper} and ${_shared}")
configure_fixture(without-crypto "${WORK_DIR}/without-crypto/build" OK ${_ngtcp2} ${_unread} ${_auto}
                  MUST "-- \\[qb\\] ${_without_crypto} - QUIC transport auto-disabled" NOT "CMake Warning" "core library"
                  HAS "QB_HAS_QUIC=FALSE")
configure_fixture(without-crypto "${WORK_DIR}/without-crypto/build-on" OK ${_ngtcp2} ${_unread}
                  "-DQB_WITH_QUIC=ON" "-DQB_REQUIRE_FEATURES=OFF"
                  MUST "CMake Warning" "\\[qb\\] ${_without_crypto} - QUIC support disabled" NOT "${_required}"
                  HAS "QB_HAS_QUIC=FALSE")
plant_ngtcp2_without(without-all 1.26.0 _ngtcp2 core helper crypto_h ossl_h)
string(CONCAT _without_all "${_found_without} NGTCP2_LIBRARY, NGTCP2_CRYPTO_OSSL_LIBRARY, NGTCP2_CRYPTO_INCLUDE_DIR, "
                           "NGTCP2_CRYPTO_OSSL_INCLUDE_DIR -- install ${_core}, ${_helper} and ${_shared}")
configure_fixture(without-all "${WORK_DIR}/without-all/build" FAIL ${_ngtcp2} ${_unread}
                  "-DQB_WITH_QUIC=ON" "-DQB_REQUIRE_FEATURES=ON"
                  MUST "CMake Error" "${_required}" "\\[qb\\] ${_without_all} - QUIC support disabled")
# A parent project's FindNgtcp2 module that won the search and said not found, every entry qb reads of libngtcp2 set:
# nothing is missing to install, so the sentence names that module and what it must do.
plant_ngtcp2(parent-module-not-found _ngtcp2)
file(WRITE "${WORK_DIR}/parent-module-not-found/root/lib/helper" "")
file(WRITE "${WORK_DIR}/parent-module-not-found/modules/FindNgtcp2.cmake"
     "set(Ngtcp2_FOUND FALSE)\nset(Ngtcp2_VERSION 1.26.0)\n")
string(CONCAT _reported "libngtcp2 1\\.26\\.0 \\([^)]*\\) was reported not found by the FindNgtcp2 module that searched "
                        "for it, every entry qb reads of it set -- point that module \\(a parent project's, first on "
                        "CMAKE_MODULE_PATH\\) at a complete libngtcp2")
configure_fixture(parent-module-not-found "${WORK_DIR}/parent-module-not-found/build" OK ${_ngtcp2} ${_unread} ${_auto}
                  "-DNGTCP2_CRYPTO_OSSL_LIBRARY=${WORK_DIR}/parent-module-not-found/root/lib/helper"
                  "-DPARENT_MODULE_DIR=${WORK_DIR}/parent-module-not-found/modules"
                  MUST "-- \\[qb\\] ${_reported} - QUIC transport auto-disabled" NOT "CMake Warning" " -- install"
                  HAS "QB_HAS_QUIC=FALSE" "NGTCP2=FALSE")
# The floor's two classes (Huly QB-1284): a complete libngtcp2 older than 1.16.0 is found and unusable -- an error under
# QB_REQUIRE_FEATURES=ON with QUIC automatic too --, while one older AND without its OpenSSL helper (Ubuntu 24.04's
# 0.12.1, the image of the cmake lane's Linux rows, which configure QUIC automatic with QB_REQUIRE_FEATURES=ON) is not
# found: its age is named first, QUIC automatic says it and goes on, required features or not, and only QB_WITH_QUIC=ON
# makes it a downgrade -- a warning, an error under QB_REQUIRE_FEATURES=ON.
plant_ngtcp2(version-under-the-floor _ngtcp2_old) # the plant above, its version.h and helper kept: its entries again
configure_fixture(version-under-the-floor "${WORK_DIR}/version-under-the-floor/build-required" FAIL ${_ngtcp2_old}
                  ${_unread} "-DNGTCP2_CRYPTO_OSSL_LIBRARY=${WORK_DIR}/version-under-the-floor/root/lib/helper"
                  "-DPLANTED_NGTCP2=3||3|" "-DQB_WITH_QUIC=AUTO" "-DQB_REQUIRE_FEATURES=ON"
                  MUST "CMake Error" "${_required}"
                       "libngtcp2 1\\.15\\.0 \\([^)]*\\) is older than 1\\.16\\.0, the oldest qb's QUIC compiles with - QUIC")
plant_ngtcp2_without(older-without-helper 0.12.1 _ngtcp2 helper ossl_h)
string(CONCAT _older "libngtcp2 0\\.12\\.1 \\([^)]*\\) is older than 1\\.16\\.0, the oldest qb's QUIC compiles with -- "
                     "install libngtcp2 1\\.16\\.0 or later with its OpenSSL helper \\(not found beside it: "
                     "NGTCP2_CRYPTO_OSSL_LIBRARY, NGTCP2_CRYPTO_OSSL_INCLUDE_DIR\\)")
foreach(_require OFF ON)
    configure_fixture(older-without-helper "${WORK_DIR}/older-without-helper/auto-${_require}" OK ${_ngtcp2} ${_unread}
                      "-DQB_WITH_QUIC=AUTO" "-DQB_REQUIRE_FEATURES=${_require}"
                      MUST "-- \\[qb\\] ${_older} - QUIC transport auto-disabled" NOT "CMake Warning" "CMake Error"
                      HAS "QB_HAS_QUIC=FALSE" "NGTCP2=FALSE")
endforeach()
configure_fixture(older-without-helper "${WORK_DIR}/older-without-helper/on" OK ${_ngtcp2} ${_unread}
                  "-DQB_WITH_QUIC=ON" "-DQB_REQUIRE_FEATURES=OFF"
                  MUST "CMake Warning" "\\[qb\\] ${_older} - QUIC support disabled" NOT "${_required}"
                  HAS "QB_HAS_QUIC=FALSE")
configure_fixture(older-without-helper "${WORK_DIR}/older-without-helper/on-required" FAIL ${_ngtcp2} ${_unread}
                  "-DQB_WITH_QUIC=ON" "-DQB_REQUIRE_FEATURES=ON"
                  MUST "CMake Error" "${_required}" "\\[qb\\] ${_older} - QUIC support disabled")
# A development snapshot of the floor's release -- "1.16.0-DEV": ngtcp2's main branch carries the release it leads to
# -- is older than the floor (Huly QB-1284): VERSION_LESS took it for 1.16.0. Complete, it is refused as a complete
# 1.15.0 is; without its OpenSSL helper, its age is named first. A snapshot of a later release, and a distribution's
# revision of the floor ("1.16.0-1"), are found.
foreach(_snapshot "floor-snapshot;1.16.0-DEV" "later-snapshot;1.17.0-DEV" "floor-revision;1.16.0-1")
    list(GET _snapshot 0 _name)
    list(GET _snapshot 1 _version)
    plant_ngtcp2(${_name} _ngtcp2)
    file(WRITE "${WORK_DIR}/${_name}/root/lib/helper" "")
    file(WRITE "${WORK_DIR}/${_name}/root/include/ngtcp2/version.h" "#define NGTCP2_VERSION \"${_version}\"\n")
    escape("${_version}" _version_regex)
    if(_name STREQUAL "floor-snapshot")
        set(_checks MUST "CMake Warning" "libngtcp2 ${_version_regex} \\([^)]*\\) is older than 1\\.16\\.0, the oldest qb's QUIC compiles with - QUIC support disabled"
                    NOT "Found libngtcp2 QUIC transport stack" HAS "QB_HAS_QUIC=FALSE")
    else()
        set(_checks MUST "Found libngtcp2 QUIC transport stack: ${_version_regex} \\(" NOT "CMake Warning"
                    HAS "QB_HAS_QUIC=TRUE")
    endif()
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK ${_ngtcp2} ${_unread}
                      "-DNGTCP2_CRYPTO_OSSL_LIBRARY=${WORK_DIR}/${_name}/root/lib/helper" "-DPLANTED_NGTCP2=3||3|"
                      "-DQB_WITH_QUIC=AUTO" "-DQB_REQUIRE_FEATURES=OFF" ${_checks})
endforeach()
plant_ngtcp2_without(floor-snapshot-without-helper 1.16.0-DEV _ngtcp2 helper ossl_h)
string(CONCAT _older_snapshot "libngtcp2 1\\.16\\.0-DEV \\([^)]*\\) is older than 1\\.16\\.0, the oldest qb's QUIC compiles "
                              "with -- install libngtcp2 1\\.16\\.0 or later with its OpenSSL helper \\(not found beside "
                              "it: NGTCP2_CRYPTO_OSSL_LIBRARY, NGTCP2_CRYPTO_OSSL_INCLUDE_DIR\\)")
configure_fixture(floor-snapshot-without-helper "${WORK_DIR}/floor-snapshot-without-helper/build" OK ${_ngtcp2}
                  ${_unread} ${_auto} MUST "-- \\[qb\\] ${_older_snapshot} - QUIC transport auto-disabled"
                  NOT "CMake Warning" HAS "QB_HAS_QUIC=FALSE")
# No libngtcp2: a required QUIC is a downgrade, an AUTO one is not.
file(MAKE_DIRECTORY "${WORK_DIR}/absent-required/root" "${WORK_DIR}/absent-auto/root")
configure_fixture(absent-required "${WORK_DIR}/absent-required/build" FAIL ${_unread}
                  "-DQB_WITH_QUIC=ON" "-DQB_REQUIRE_FEATURES=ON"
                  MUST "libngtcp2 not found - QUIC support disabled" "${_required}")
configure_fixture(absent-auto "${WORK_DIR}/absent-auto/build" OK ${_unread} "-DQB_WITH_QUIC=AUTO" "-DQB_REQUIRE_FEATURES=ON"
                  MUST "libngtcp2 not found - QUIC transport auto-disabled" NOT "CMake Warning"
                  HAS "QB_HAS_QUIC=FALSE" HAS "COMPARED=FALSE")
# No OpenSSL from the start: the search finds nothing, nothing was had, nothing stops -- OpenSSL is not found.
file(MAKE_DIRECTORY "${WORK_DIR}/openssl-absent/root")
configure_fixture(openssl-absent "${WORK_DIR}/openssl-absent/build" OK "-DFIND_OPENSSL=ON"
                  NOT "is gone" HAS "OPENSSL=FALSE")
# An OpenSSL older than qb's minimum, 3.0, is refused on Windows too (QB-1213), nothing read there but the versions, and
# the remedy removes LIB_EAY* and SSL_EAY*: FindOpenSSL caches the libraries there under those names -- MSVC's with
# _DEBUG and _RELEASE -- which removing OPENSSL_SSL_LIBRARY does not reach. The command is a line of its own, which
# CMake prints unwrapped: copied as printed, it is one command.
set(_older "qb needs OpenSSL 3\\.0 or later, and the one found is older: ")
set(_posix_command "cmake -U OPENSSL_INCLUDE_DIR -U OPENSSL_SSL_LIBRARY -U OPENSSL_CRYPTO_LIBRARY -DOPENSSL_ROOT_DIR=<it> <build directory>")
set(_windows_command "cmake -U OPENSSL_INCLUDE_DIR -U \"LIB_EAY\\*\" -U \"SSL_EAY\\*\" -DOPENSSL_ROOT_DIR=<it> <build directory>")
set(_windows_remedy "entries removed: +${_windows_command} +FindOpenSSL caches the libraries here as LIB_EAY and SSL_EAY")
set(_lib "${WORK_DIR}/windows-1.1/root/lib")
file(WRITE "${_lib}/include/openssl/opensslv.h" "# define OPENSSL_VERSION_NUMBER  0x1010117fL\n")
configure_fixture(windows-1.1 "${WORK_DIR}/windows-1.1/build" FAIL "-DQB_WITH_QUIC=OFF" "-DCMAKE_SYSTEM_NAME=Windows"
                  "-DOPENSSL_SSL_LIBRARY=${_lib}/libssl.lib" "-DOPENSSL_CRYPTO_LIBRARY=${_lib}/libcrypto.lib"
                  "-DOPENSSL_VERSION=1.1.1w" "-DOPENSSL_INCLUDE_DIR=${_lib}/include"
                  MUST "${_older}FindOpenSSL reports OpenSSL 1\\.1\\.1w, and .*/opensslv\\.h says 1\\.1 \\(" "${_windows_remedy}"
                  LINE " +${_windows_command}"
                  NOT "-U OPENSSL_SSL_LIBRARY" "--fresh" "not one major")
# The command run as printed, on the refused build directory, finds the other OpenSSL's headers and libraries there
# -- MSVC's _DEBUG and _RELEASE libraries too (FindOpenSSL's MSVC branch, MSVC set by hand: the
# fixture enables no language). The three POSIX entries removed instead find its headers and keep the old libraries,
# which nothing compares on Windows: what the command is there for.
set(_root "${WORK_DIR}/windows-remedy/root")
foreach(_prefix "o111w;# define OPENSSL_VERSION_NUMBER  0x1010117fL\n" "o3w;# define OPENSSL_VERSION_STR \"3.0.13\"\n")
    list(GET _prefix 0 _name)
    list(GET _prefix 1 _header)
    file(WRITE "${_root}/${_name}/include/openssl/ssl.h" "")
    file(WRITE "${_root}/${_name}/include/openssl/opensslv.h" "${_header}")
    foreach(_library libssl libcrypto libssld libcryptod) # the last two: MSVC's debug names
        file(WRITE "${_root}/${_name}/lib/${_library}.lib" "")
    endforeach()
endforeach()
set(_refused "${_older}FindOpenSSL reports OpenSSL 1\\.1\\.1w?, and .*/o111w/include/openssl/opensslv\\.h says 1\\.1")
foreach(_msvc OFF ON)
    set(_build "${WORK_DIR}/windows-remedy/msvc-${_msvc}")
    configure_fixture(windows-remedy "${_build}" FAIL "-DQB_WITH_QUIC=OFF" "-DCMAKE_SYSTEM_NAME=Windows" "-DMSVC=${_msvc}"
                      "-DFIND_OPENSSL=ON" "-DOPENSSL_ROOT_DIR=/o111w" MUST "${_refused}" "${_windows_remedy}")
    if(_msvc)
        set(_moved "SSL_EAY_RELEASE=.*/o3w/lib/libssl\\.lib" "SSL_EAY_DEBUG=.*/o3w/lib/libssld\\.lib"
                   "LIB_EAY_RELEASE=.*/o3w/lib/libcrypto\\.lib" "LIB_EAY_DEBUG=.*/o3w/lib/libcryptod\\.lib")
    else()
        set(_moved "SSL_EAY=.*/o3w/lib/libssl\\.lib" "LIB_EAY=.*/o3w/lib/libcrypto\\.lib")
    endif()
    printed_command(windows-remedy /o3w "${_build}" _printed)
    configure_fixture(windows-remedy "${_build}" OK AS_PRINTED ${_printed} NOT "qb needs OpenSSL"
                      HAS "OPENSSL=TRUE" "OPENSSL_INCLUDE_DIR=.*/o3w/include" ${_moved})
endforeach()
set(_build "${WORK_DIR}/windows-remedy/posix-entries")
configure_fixture(windows-remedy "${_build}" FAIL "-DQB_WITH_QUIC=OFF" "-DCMAKE_SYSTEM_NAME=Windows" "-DFIND_OPENSSL=ON"
                  "-DOPENSSL_ROOT_DIR=/o111w" MUST "${_refused}")
configure_fixture(windows-remedy "${_build}" OK "-U" "OPENSSL_INCLUDE_DIR" "-U" "OPENSSL_SSL_LIBRARY"
                  "-U" "OPENSSL_CRYPTO_LIBRARY" "-DOPENSSL_ROOT_DIR=/o3w" NOT "qb needs OpenSSL"
                  HAS "OPENSSL_INCLUDE_DIR=.*/o3w/include" "SSL_EAY=.*/o111w/lib/libssl\\.lib") # the old one's, kept
# On Windows the helper is read from the DLL its import library names (Huly QB-1184): MSYS2's packages, or an
# installer's OpenSSL beside vcpkg's, can load libssl-3-x64.dll and libssl-4-x64.dll in one process. A helper importing
# OpenSSL 4 beside qb's OpenSSL 3 disables QUIC with a warning that names the import library and the DLL read, and the
# entries FindOpenSSL caches there (LIB_EAY*, SSL_EAY*, not OPENSSL_SSL_LIBRARY); QB_REQUIRE_FEATURES=ON makes it an
# error; one importing OpenSSL 3 says nothing, nor does one whose DLL is in neither place, which reads nothing. On
# Windows the DLLs this build planted with its own linker, read with dumpbin (the toolchain's objdump first, where it
# names one); elsewhere the same configure on a Windows target (CMAKE_SYSTEM_NAME), the import library planted as the
# text it records and its DLL's imports printed by the stand-in tool as objdump.
set(_pe_args "")
set(_pe_tool_args "")
if(WIN32)
    if(CMAKE_LINKER)
        list(APPEND _pe_tool_args "-DCMAKE_LINKER=${CMAKE_LINKER}")
    endif()
    if(CMAKE_OBJDUMP)
        list(APPEND _pe_tool_args "-DCMAKE_OBJDUMP=${CMAKE_OBJDUMP}")
    endif()
    string(REPLACE "|" ";" _planted_pe "${PLANTED_PE}")
    foreach(_planted_entry IN LISTS _planted_pe)
        if(_planted_entry MATCHES "^([0-9]+)=(.+)$")
            set(_planted_${CMAKE_MATCH_1} "${CMAKE_MATCH_2}")
        endif()
    endforeach()
    if(NOT EXISTS "${_planted_4}" OR NOT EXISTS "${_planted_3}")
        message(FATAL_ERROR "quic-openssl-verdict: a Windows build plants its DLLs for OpenSSL 4 and 3 (PLANTED_PE: "
                            "'${PLANTED_PE}')")
    endif()
elseif(_posix)
    set(_pe_tool_args "-DCMAKE_SYSTEM_NAME=Windows" "-DCMAKE_OBJDUMP=${_tool}")
endif()
# plant_pe(<case> <major>|NONE <out_var>): libngtcp2 under <case>/root, its helper an import library in lib/ whose DLL,
# in bin/, imports OpenSSL <major> (NONE: no DLL), as the cache entries that find it, the import library in
# <out_var>_LIB.
function(plant_pe name major out_var)
    plant_ngtcp2(${name} _entries)
    set(_root "${WORK_DIR}/${name}/root")
    if(WIN32) # the planted import library, its DLL beside it in bin/ unless NONE
        set(_from "${_planted_${major}}")
        if(major STREQUAL "NONE")
            set(_from "${_planted_4}")
        endif()
        get_filename_component(_from_dir "${_from}" DIRECTORY)
        file(COPY "${_from}" DESTINATION "${_root}/lib")
        if(NOT major STREQUAL "NONE")
            file(COPY "${_from_dir}/../bin/ngtcp2_crypto_ossl-0.dll" DESTINATION "${_root}/bin")
        endif()
        get_filename_component(_name "${_from}" NAME)
        set(_lib "${_root}/lib/${_name}")
    else()
        set(_lib "${_root}/lib/ngtcp2_crypto_ossl.lib")
        file(WRITE "${_lib}" "!<arch>\n__imp_ngtcp2_crypto_ossl\nngtcp2_crypto_ossl-0.dll\n")
        if(NOT major STREQUAL "NONE")
            file(WRITE "${_root}/bin/ngtcp2_crypto_ossl-0.dll" "ngtcp2.dll\nlibssl-${major}-x64.dll\nlibcrypto-${major}-x64.dll\n")
        endif()
    endif()
    set(${out_var} ${_entries} "-DNGTCP2_CRYPTO_OSSL_LIBRARY=${_lib}" PARENT_SCOPE)
    set(${out_var}_LIB "${_lib}" PARENT_SCOPE)
endfunction()
if(_pe_tool_args)
    set(_cached_windows "keeps OPENSSL_INCLUDE_DIR cached, and the libraries as LIB_EAY\\* and SSL_EAY\\*: remove them \\(cmake -U OPENSSL_INCLUDE_DIR -U \"LIB_EAY\\*\" -U \"SSL_EAY\\*\"\\), or configure with --fresh")
    plant_pe(windows-pe-majors 4 _pe)
    escape("${_pe_LIB}" _pe_lib)
    get_filename_component(_pe_root "${WORK_DIR}/windows-pe-majors/root" ABSOLUTE) # as the module names the DLL
    escape("${_pe_root}" _pe_root)
    configure_fixture(windows-pe-majors "${WORK_DIR}/windows-pe-majors/build" OK ${_pe} ${_unread} ${_pe_tool_args}
                      "-DQB_REQUIRE_FEATURES=OFF"
                      MUST "CMake Warning" "${_majors}"
                           "libngtcp2 \\(${_pe_lib}, whose DLL ${_pe_root}/bin/ngtcp2_crypto_ossl-0\\.dll was read\\) links OpenSSL 4 and qb links OpenSSL 3 "
                           "${_cached_windows}"
                      NOT "${_required}" "remove all three"
                      HAS "QB_HAS_QUIC=FALSE" HAS "VERDICT=MAJORS" HAS "COMPARED=TRUE" HAS "LIBRARIES=")
    plant_pe(windows-pe-majors-required 4 _pe)
    configure_fixture(windows-pe-majors-required "${WORK_DIR}/windows-pe-majors-required/build" FAIL ${_pe} ${_unread}
                      ${_pe_tool_args} "-DQB_REQUIRE_FEATURES=ON"
                      MUST "CMake Error" "${_required}" "${_majors}" "links OpenSSL 4 and qb links OpenSSL 3 ")
    plant_pe(windows-pe-one-major 3 _pe)
    configure_fixture(windows-pe-one-major "${WORK_DIR}/windows-pe-one-major/build" OK ${_pe} ${_unread} ${_pe_tool_args}
                      "-DQB_REQUIRE_FEATURES=ON"
                      NOT "CMake Warning" "OpenSSL majors"
                      HAS "QB_HAS_QUIC=TRUE" HAS "VERDICT=" HAS "COMPARED=TRUE"
                          HAS "LIBRARIES=Ngtcp2::ngtcp2.Ngtcp2::crypto_ossl")
    plant_pe(windows-pe-no-dll NONE _pe)
    configure_fixture(windows-pe-no-dll "${WORK_DIR}/windows-pe-no-dll/build" OK ${_pe} ${_unread} ${_pe_tool_args}
                      "-DQB_REQUIRE_FEATURES=ON"
                      NOT "CMake Warning" "OpenSSL majors"
                      HAS "QB_HAS_QUIC=TRUE" HAS "VERDICT=" HAS "COMPARED=TRUE")
endif()
# Paths that never existed -- libraries a superbuild builds after this configure -- are kept, never searched again.
plant_ngtcp2(not-yet-built _ngtcp2)
set(_later "${WORK_DIR}/not-yet-built/later")
escape("${_later}" _later_regex)
configure_fixture(not-yet-built "${WORK_DIR}/not-yet-built/build" OK ${_ngtcp2} ${_unread}
                  "-DNGTCP2_CRYPTO_OSSL_LIBRARY=${_later}/libngtcp2_crypto_ossl.so" "-DPLANTED_NGTCP2=3||3|"
                  "-DOPENSSL_CRYPTO_LIBRARY=${_later}/libcrypto.so"
                  HAS "NGTCP2=TRUE" HAS "NGTCP2_CRYPTO_OSSL_LIBRARY=${_later_regex}/libngtcp2_crypto_ossl\\.so"
                  HAS "OPENSSL_CRYPTO_LIBRARY=${_later_regex}/libcrypto\\.so")
# A parent project's FindNgtcp2 module won the search: it defines none of the readings qb's own does, so nothing is
# compared -- not qb's side alone against nothing -- and QUIC is enabled as found.
plant_ngtcp2(parent-module _ngtcp2)
file(WRITE "${WORK_DIR}/parent-module/modules/FindNgtcp2.cmake" "set(Ngtcp2_FOUND TRUE)\n")
configure_fixture(parent-module "${WORK_DIR}/parent-module/build" OK ${_unread}
                  "-DPARENT_MODULE_DIR=${WORK_DIR}/parent-module/modules"
                  NOT "CMake Warning"
                  HAS "NGTCP2=TRUE" HAS "COMPARED=FALSE" HAS "QB_HAS_QUIC=TRUE")
# ... and one that defines them -- an installed qb's FindNgtcp2 of an earlier version on the module path: compared, and
# nothing that only qb's own module defines is called (its functions-only include stops before _ngtcp2_held_file()).
plant_ngtcp2(parent-module-readings _ngtcp2)
file(WRITE "${WORK_DIR}/parent-module-readings/modules/FindNgtcp2.cmake"
     "set(Ngtcp2_FOUND TRUE)\nset(Ngtcp2_OPENSSL_MAJOR 3)\nset(Ngtcp2_OPENSSL_LIBRARY \"\")\n"
     "set(Ngtcp2_OPENSSL_CRYPTO_MAJOR 3)\nset(Ngtcp2_OPENSSL_CRYPTO_LIBRARY \"\")\n")
configure_fixture(parent-module-readings "${WORK_DIR}/parent-module-readings/build" OK ${_ngtcp2} ${_unread}
                  "-DPARENT_MODULE_DIR=${WORK_DIR}/parent-module-readings/modules"
                  NOT "CMake Warning"
                  HAS "NGTCP2=TRUE" HAS "COMPARED=TRUE" HAS "QB_HAS_QUIC=TRUE")

if(_posix)
    # Read through the stand-in tool. qb's own OpenSSL not one major (Huly QB-1190) stops the configure, naming the three
    # entries, their majors and the remedy -- before any QUIC decision, whatever QB_REQUIRE_FEATURES says: a cache that
    # contradicts itself, not a missing feature. A half-cleared cache: qb's libssl re-found on OpenSSL 4, its headers and
    # libcrypto still OpenSSL 3's -- beside a libngtcp2 on 4 that agrees with that libssl, without libngtcp2, QUIC off.
    escape("Remove all three -- cmake -U OPENSSL_INCLUDE_DIR -U OPENSSL_SSL_LIBRARY -U OPENSSL_CRYPTO_LIBRARY [-DOPENSSL_ROOT_DIR=<one OpenSSL>] <build directory> -- or configure with --fresh"
           _split_remedy)
    set(_split "qb's OpenSSL is not one major: OPENSSL_INCLUDE_DIR \\(")
    foreach(_case half-cleared half-cleared-no-quic half-cleared-quic-off)
        set(_lib "${WORK_DIR}/${_case}/root/lib")
        set(_quic "-DQB_WITH_QUIC=OFF")
        if(_case STREQUAL "half-cleared")
            plant_ngtcp2(${_case} _quic)
            plant("${_lib}/helper" 4 4)
            list(APPEND _quic "-DNGTCP2_CRYPTO_OSSL_LIBRARY=${_lib}/helper" "-DQB_REQUIRE_FEATURES=ON")
        elseif(_case STREQUAL "half-cleared-no-quic")
            set(_quic "-DQB_WITH_QUIC=AUTO")
        endif()
        plant("${_lib}/o4/libssl" 4 4)
        plant("${_lib}/o3/libcrypto" "" 3)
        escape("${_lib}" _lib_regex)
        configure_fixture(${_case} "${WORK_DIR}/${_case}/build" FAIL ${_quic}
                          "-DOPENSSL_SSL_LIBRARY=${_lib}/o4/libssl" "-DOPENSSL_CRYPTO_LIBRARY=${_lib}/o3/libcrypto"
                          "-DOPENSSL_VERSION=3.5.9" "-DOPENSSL_INCLUDE_DIR=${_lib}/o3/include"
                          MUST "CMake Error" "${_split}${_lib_regex}/o3/include\\) holds the headers of OpenSSL 3\\.5\\.9, for libraries of major 3; OPENSSL_SSL_LIBRARY \\(${_lib_regex}/o4/libssl\\) is a libssl of major 4; and OPENSSL_CRYPTO_LIBRARY \\(${_lib_regex}/o3/libcrypto\\) is a libcrypto of major 3\\."
                               "${_split_remedy}" "Huly QB-1190"
                          NOT "${_required}" "QUIC support disabled" "libngtcp2")
    endforeach()
    # The other shapes measured: a libcrypto ahead of its libssl and headers; headers ahead of both libraries; a static
    # libssl, and one no tool reads, taken as their headers' major beside a libcrypto of another.
    function(split_case name ssl_file ssl_major crypto_major version expected)
        set(_lib "${WORK_DIR}/${name}/root/lib")
        if(ssl_file MATCHES "\\.a$")
            file(MAKE_DIRECTORY "${_lib}")
            file(WRITE "${_lib}/${ssl_file}" "")
        else()
            plant("${_lib}/${ssl_file}" "${ssl_major}" "${ssl_major}")
        endif()
        plant("${_lib}/libcrypto" "" "${crypto_major}")
        configure_fixture(${name} "${WORK_DIR}/${name}/build" FAIL "-DQB_WITH_QUIC=OFF"
                          "-DOPENSSL_SSL_LIBRARY=${_lib}/${ssl_file}" "-DOPENSSL_CRYPTO_LIBRARY=${_lib}/libcrypto"
                          "-DOPENSSL_VERSION=${version}" "-DOPENSSL_INCLUDE_DIR=${_lib}/include"
                          MUST "${_split}[^)]*\\) ${expected}" "${_split_remedy}")
        set(_cases ${_cases} PARENT_SCOPE)
        set(_failures "${_failures}" PARENT_SCOPE)
    endfunction()
    split_case(crypto-ahead libssl 3 4 3.5.9 "holds the headers of OpenSSL 3\\.5\\.9, for libraries of major 3; OPENSSL_SSL_LIBRARY \\([^)]*\\) is a libssl of major 3; and OPENSSL_CRYPTO_LIBRARY \\([^)]*\\) is a libcrypto of major 4\\.")
    split_case(headers-ahead libssl 3 3 4.1.0 "holds the headers of OpenSSL 4\\.1\\.0, for libraries of major 4; OPENSSL_SSL_LIBRARY \\([^)]*\\) is a libssl of major 3; and OPENSSL_CRYPTO_LIBRARY \\([^)]*\\) is a libcrypto of major 3\\.")
    split_case(static-split libssl.a "" 4 3.5.9 "holds the headers of OpenSSL 3\\.5\\.9, for libraries of major 3; OPENSSL_SSL_LIBRARY \\([^)]*/libssl\\.a\\) is a static libssl, taken as major 3 like its headers; and OPENSSL_CRYPTO_LIBRARY \\([^)]*\\) is a libcrypto of major 4\\.")
    split_case(unread-split libssl "" 4 3.5.9 "holds the headers of OpenSSL 3\\.5\\.9, for libraries of major 3; OPENSSL_SSL_LIBRARY \\([^)]*/libssl\\) was not read, taken as major 3 like its headers; and OPENSSL_CRYPTO_LIBRARY \\([^)]*\\) is a libcrypto of major 4\\.")
    # The major the headers name their libraries with is OPENSSL_SHLIB_VERSION's first number (SHLIB_VERSION_NUMBER's
    # on 1.1), which a build may set apart from the release's: quictls names 3.1's libraries libssl.so.81.3. One OpenSSL
    # so numbered is not refused; its libcrypto beside another OpenSSL's is, by that number. OPENSSL_SHLIB_VERSION wins
    # over SHLIB_VERSION_NUMBER, wherever each stands in the file; an unreadable version still compares the libraries.
    function(numbered_case name expect version defines ssl crypto)
        set(_lib "${WORK_DIR}/${name}/root/lib")
        plant("${_lib}/libssl" "${ssl}" "${ssl}")
        plant("${_lib}/libcrypto" "" "${crypto}")
        file(WRITE "${_lib}/include/openssl/opensslv.h" "${defines}")
        configure_fixture(${name} "${WORK_DIR}/${name}/build" ${expect} "-DQB_WITH_QUIC=OFF"
                          "-DOPENSSL_SSL_LIBRARY=${_lib}/libssl" "-DOPENSSL_CRYPTO_LIBRARY=${_lib}/libcrypto"
                          "-DOPENSSL_VERSION=${version}" "-DOPENSSL_INCLUDE_DIR=${_lib}/include" ${ARGN})
        set(_cases ${_cases} PARENT_SCOPE)
        set(_failures "${_failures}" PARENT_SCOPE)
    endfunction()
    numbered_case(quictls OK 3.1.7 "# define OPENSSL_VERSION_MAJOR 3\n# define OPENSSL_SHLIB_VERSION 81.3\n" 81 81
                  NOT "not one major" HAS "OPENSSL_COMPARED=TRUE" HAS "OPENSSL_READ=81\\|81")
    numbered_case(quictls-split FAIL 3.1.7 "# define OPENSSL_SHLIB_VERSION 81.3\n" 81 3
                  MUST "${_split}[^)]*\\) holds the headers of OpenSSL 3\\.1\\.7, for libraries of major 81; OPENSSL_SSL_LIBRARY \\([^)]*\\) is a libssl of major 81; and OPENSSL_CRYPTO_LIBRARY \\([^)]*\\) is a libcrypto of major 3\\.")
    # An OpenSSL older than qb's minimum whose readings agree is refused at the configure, which names the version, the
    # path and the remedy (QB-1213): it configured, and failed at the compile, on OpenSSL 3.0's EVP_MAC API.
    numbered_case(openssl-1.1 FAIL 1.1.1w "# define SHLIB_VERSION_NUMBER \"1.1\"\n" 1 1
                  MUST "${_older}FindOpenSSL reports OpenSSL 1\\.1\\.1w \\(OPENSSL_INCLUDE_DIR .*/openssl-1\\.1/root/lib/include, OPENSSL_SSL_LIBRARY .*/libssl, OPENSSL_CRYPTO_LIBRARY .*/libcrypto\\)"
                       "three entries removed: +${_posix_command} +or configure without TLS \\(-DQB_WITH_SSL=OFF\\)"
                  LINE " +${_posix_command}"
                  NOT "not one major" "says" "--fresh")
    # ... by either reading: the header's own (OPENSSL_VERSION_NUMBER's 0xMNN... before 3.0) where the version reported
    # says otherwise -- set by hand, or empty -- and the version reported where the header says 3.0.
    numbered_case(header-1.1 FAIL 3.0.0 "# define OPENSSL_VERSION_NUMBER  0x1010117fL\n# define SHLIB_VERSION_NUMBER \"1.1\"\n" 1 1
                  MUST "${_older}.*/header-1\\.1/root/lib/include/openssl/opensslv\\.h says 1\\.1 \\("
                  NOT "FindOpenSSL reports" "not one major")
    numbered_case(header-1.0.2 FAIL "" "# define OPENSSL_VERSION_NUMBER 0x1000214fL\n# define SHLIB_VERSION_NUMBER \"1.0.0\"\n" 1 1
                  MUST "${_older}.*/opensslv\\.h says 1\\.0 \\(" NOT "FindOpenSSL reports" "not one major")
    numbered_case(reported-1.1 FAIL 1.1.1w "# define OPENSSL_VERSION_MAJOR 3\n# define OPENSSL_VERSION_MINOR 0\n# define OPENSSL_SHLIB_VERSION 3\n" 3 3
                  MUST "${_older}FindOpenSSL reports OpenSSL 1\\.1\\.1w \\(" NOT "says" "not one major")
    # 3.0 itself passes, read either way: FindOpenSSL's 3.0.0 beside a header that says nothing of it (3.0's own
    # OPENSSL_VERSION_NUMBER is an expression), or a header's 0x30000010L beside no version reported.
    numbered_case(openssl-3.0 OK 3.0.0 "# define OPENSSL_VERSION_MAJOR 3\n# define OPENSSL_VERSION_MINOR 0\n# define OPENSSL_SHLIB_VERSION 3\n" 3 3
                  NOT "qb needs OpenSSL" "not one major" HAS "OPENSSL_READ=3\\|3")
    numbered_case(hex-3.0 OK "" "# define OPENSSL_VERSION_NUMBER 0x30000010L\n# define OPENSSL_SHLIB_VERSION 3\n" 3 3
                  NOT "qb needs OpenSSL" "not one major" HAS "OPENSSL_READ=3\\|3")
    # ... and OpenSSL 3's own header, whose OPENSSL_VERSION_NUMBER is an expression continued over five lines: not read,
    # with a version reported or none.
    set(_expression "# define OPENSSL_VERSION_MAJOR  3\n# define OPENSSL_VERSION_MINOR  5\n# define OPENSSL_SHLIB_VERSION 3\n")
    string(APPEND _expression "# define OPENSSL_VERSION_NUMBER          \\\n    ( (OPENSSL_VERSION_MAJOR<<28)        \\\n"
                              "      |(OPENSSL_VERSION_MINOR<<20)       \\\n      |(OPENSSL_VERSION_PATCH<<4)        \\\n"
                              "      |0x0L )\n")
    numbered_case(real-3.5 OK 3.5.9 "${_expression}" 3 3 NOT "qb needs OpenSSL" "not one major" HAS "OPENSSL_READ=3\\|3")
    numbered_case(real-3.5-unread OK "" "${_expression}" 3 3 NOT "qb needs OpenSSL" "not one major")
    numbered_case(shlib-first OK 3.1.7 "# define OPENSSL_SHLIB_VERSION 81.3\n# define SHLIB_VERSION_NUMBER \"1.1\"\n" 81 81
                  NOT "not one major")
    numbered_case(shlib-last OK 3.1.7 "# define SHLIB_VERSION_NUMBER \"1.1\"\n# define OPENSSL_SHLIB_VERSION 81.3\n" 81 81
                  NOT "not one major")
    numbered_case(version-unread FAIL "" "# define OPENSSL_VERSION_MAJOR 3\n" 3 4 # one that says none: QB-1262's, below
                  MUST "${_split}[^)]*\\) holds OpenSSL headers whose version FindOpenSSL could not read; OPENSSL_SSL_LIBRARY \\([^)]*\\) is a libssl of major 3; and OPENSSL_CRYPTO_LIBRARY \\([^)]*\\) is a libcrypto of major 4\\.")
    # Headers older than qb's minimum, OpenSSL 3.0, whose readings disagree, are refused for that and the remedy names
    # it: RHEL 7 numbers 1.0.2k's libraries libssl.so.10 beside headers whose SHLIB_VERSION_NUMBER starts with 1 (its
    # own "1.0.2k" or upstream's "1.0.0", one reading), no cache cleared in part; nor is a 1.1 one beside OpenSSL 3's
    # libssl. One whose readings agree is refused too (openssl-1.1 above), not as a split.
    set(_minimum "qb needs OpenSSL 3\\.0 or later \\(FindOpenSSL reports OpenSSL [^)]*\\): OPENSSL_INCLUDE_DIR \\([^)]*\\) holds the headers of OpenSSL ")
    set(_minimum_remedy "three entries removed: +${_posix_command} +or configure without TLS \\(-DQB_WITH_SSL=OFF\\)")
    numbered_case(old-release FAIL 1.0.2k "# define SHLIB_VERSION_NUMBER \"1.0.2k\"\n" 10 10
                  MUST "${_minimum}1\\.0\\.2k, for libraries of major 1; OPENSSL_SSL_LIBRARY \\([^)]*\\) is a libssl of major 10; and OPENSSL_CRYPTO_LIBRARY \\([^)]*\\) is a libcrypto of major 10\\."
                       "${_minimum_remedy}"
                  NOT "not one major")
    numbered_case(header-old-split FAIL "" "# define OPENSSL_VERSION_NUMBER 0x1010117fL\n# define SHLIB_VERSION_NUMBER \"1.1\"\n" 3 1
                  MUST "qb needs OpenSSL 3\\.0 or later \\(.*/header-old-split/root/lib/include/openssl/opensslv\\.h says 1\\.1\\): OPENSSL_INCLUDE_DIR \\([^)]*\\) holds OpenSSL headers whose version FindOpenSSL could not read, for libraries of major 1; OPENSSL_SSL_LIBRARY \\([^)]*\\) is a libssl of major 3;"
                       "${_minimum_remedy}"
                  NOT "not one major")
    numbered_case(old-split FAIL 1.1.1w "# define SHLIB_VERSION_NUMBER \"1.1\"\n" 3 1
                  MUST "${_minimum}1\\.1\\.1w, for libraries of major 1; OPENSSL_SSL_LIBRARY \\([^)]*\\) is a libssl of major 3; and OPENSSL_CRYPTO_LIBRARY \\([^)]*\\) is a libcrypto of major 1\\."
                       "${_minimum_remedy}"
                  LINE " +${_posix_command}"
                  NOT "not one major" "--fresh")
    # One major, read: the readings are the libraries', not the headers' stood in.
    set(_lib "${WORK_DIR}/one-openssl/root/lib")
    plant("${_lib}/libssl" 3 3)
    plant("${_lib}/libcrypto" "" 3)
    configure_fixture(one-openssl "${WORK_DIR}/one-openssl/build" OK "-DQB_WITH_QUIC=OFF"
                      "-DOPENSSL_SSL_LIBRARY=${_lib}/libssl" "-DOPENSSL_CRYPTO_LIBRARY=${_lib}/libcrypto"
                      "-DOPENSSL_VERSION=3.5.9" "-DOPENSSL_INCLUDE_DIR=${_lib}/include"
                      NOT "CMake Warning" "not one major"
                      HAS "OPENSSL_COMPARED=TRUE" HAS "OPENSSL_READ=3\\|3")
    # LibreSSL numbers its libssl and libcrypto apart: never compared, said -- and, FindOpenSSL and its header reading it
    # as 2.0, refused for qb's minimum (QB-1213): its API is OpenSSL 1.1's.
    set(_lib "${WORK_DIR}/libressl/root/lib")
    plant("${_lib}/libssl" 55 52)
    plant("${_lib}/libcrypto" "" 52)
    file(WRITE "${_lib}/include/openssl/opensslv.h"
         "#define LIBRESSL_VERSION_NUMBER\t0x3080200fL\n#define OPENSSL_VERSION_NUMBER\t0x20000000L\n")
    configure_fixture(libressl "${WORK_DIR}/libressl/build" FAIL "-DQB_WITH_QUIC=OFF"
                      "-DOPENSSL_SSL_LIBRARY=${_lib}/libssl" "-DOPENSSL_CRYPTO_LIBRARY=${_lib}/libcrypto"
                      "-DOPENSSL_VERSION=2.0.0" "-DOPENSSL_INCLUDE_DIR=${_lib}/include"
                      MUST "OpenSSL majors not compared: LibreSSL numbers its libssl and libcrypto apart"
                           "${_older}FindOpenSSL reports OpenSSL 2\\.0\\.0, and .*/opensslv\\.h says 2\\.0, and the header is LibreSSL 3\\.8\\.2's, whose API is OpenSSL 1\\.1's \\("
                      NOT "not one major")
    # ... by its marker alone, its numbers unread: LibreSSL's API is OpenSSL 1.1's, whatever it says.
    set(_lib "${WORK_DIR}/libressl-marker/root/lib")
    plant("${_lib}/libssl" 55 52)
    plant("${_lib}/libcrypto" "" 52)
    file(WRITE "${_lib}/include/openssl/opensslv.h" "#define LIBRESSL_VERSION_NUMBER\t0x3080200fL\n")
    configure_fixture(libressl-marker "${WORK_DIR}/libressl-marker/build" FAIL "-DQB_WITH_QUIC=OFF"
                      "-DOPENSSL_SSL_LIBRARY=${_lib}/libssl" "-DOPENSSL_CRYPTO_LIBRARY=${_lib}/libcrypto"
                      "-DOPENSSL_VERSION=" "-DOPENSSL_INCLUDE_DIR=${_lib}/include"
                      MUST "${_older}the header is LibreSSL 3\\.8\\.2's, whose API is OpenSSL 1\\.1's \\("
                      NOT "FindOpenSSL reports" "says" "not one major")
    # An OpenSSL whose opensslv.h carries no version, FindOpenSSL reporting none, is refused at the configure with the
    # remedy (Huly QB-1262): BoringSSL's and AWS-LC's opensslv.h only include crypto.h, their version in base.h, which
    # crypto.h includes as <openssl/base.h> -- the compiler's to find, not followed. They configured and failed at the
    # compile on EVP_MAC_fetch(). A version is OPENSSL_VERSION_NUMBER, _STR or _MAJOR in opensslv.h or in what it includes
    # with a relative quoted #include, two levels deep: Node's installed opensslv.h is two levels from the version.
    function(headers_case name expect) # <relative path> <content> pairs under include/openssl, then configure_fixture's
        set(_lib "${WORK_DIR}/${name}/root/lib")
        plant("${_lib}/libssl" "" "")
        plant("${_lib}/libcrypto" "" "")
        set(_rest "${ARGN}")
        while(_rest)
            list(GET _rest 0 _file)
            if(_file MATCHES "^(NOT|MUST|LINE|HAS)$" OR _file MATCHES "^-")
                break()
            endif()
            list(GET _rest 1 _content)
            list(REMOVE_AT _rest 0 1)
            file(WRITE "${_lib}/include/openssl/${_file}" "${_content}")
        endwhile()
        configure_fixture(${name} "${WORK_DIR}/${name}/build" ${expect} "-DQB_WITH_QUIC=OFF"
                          "-DOPENSSL_SSL_LIBRARY=${_lib}/libssl" "-DOPENSSL_CRYPTO_LIBRARY=${_lib}/libcrypto"
                          "-DOPENSSL_VERSION=" "-DOPENSSL_INCLUDE_DIR=${_lib}/include" ${_rest})
        set(_cases ${_cases} PARENT_SCOPE)
        set(_failures "${_failures}" PARENT_SCOPE)
    endfunction()
    set(_unversioned "qb needs OpenSSL 3\\.0 or later, and the one found carries no version: ")
    set(_none "opensslv\\.h defines none of OPENSSL_VERSION_NUMBER, OPENSSL_VERSION_STR and OPENSSL_VERSION_MAJOR")
    set(_boring_wrapper "/* BoringSSL: provided to make compiling against code that expects OpenSSL easier. */\n#include \"crypto.h\"\n")
    headers_case(boringssl FAIL opensslv.h "${_boring_wrapper}" crypto.h "#include <openssl/base.h>\n"
                 base.h "#define OPENSSL_IS_BORINGSSL\n#define OPENSSL_VERSION_NUMBER 0x1010107f\n"
                 MUST "${_unversioned}.*/boringssl/root/lib/include/openssl/${_none}, nor does what it includes \\(.*/include/openssl/crypto\\.h\\) -- its angle includes, the compiler's to find, not followed: .*/crypto\\.h includes <openssl/base\\.h>, and FindOpenSSL reports none\\. "
                      "BoringSSL keeps its in base\\.h and is not supported, nor is AWS-LC: qb calls OpenSSL 3\\.0's EVP_MAC API, which neither has\\. +\\(OPENSSL_INCLUDE_DIR .*. Huly QB-1262\\.\\)"
                      "three entries removed: +${_posix_command} +or configure without TLS \\(-DQB_WITH_SSL=OFF\\)"
                 LINE " +${_posix_command}"
                 NOT "--fresh" "not one major" "is older")
    # AWS-LC's opensslv.h keeps a copy of base.h's OPENSSL_VERSION_NUMBER under #if 0: read, as 1.1, by the age check.
    headers_case(aws-lc FAIL opensslv.h "#include <openssl/crypto.h>\n#if 0\n#define OPENSSL_VERSION_NUMBER 0x1010107f\n#endif\n"
                 MUST "${_older}.*/aws-lc/root/lib/include/openssl/opensslv\\.h says 1\\.1 \\(" NOT "carries no version")
    headers_case(empty-header FAIL opensslv.h "/* nothing */\n" MUST "${_unversioned}.*/empty-header/root/lib/include/openssl/${_none}, and FindOpenSSL reports none")
    # Comments are not read: an include commented out is not followed, a define commented out is no version -- each at
    # the start of a line inside a /* */ block, where a reading that keeps comments would take it -- and a quoted name
    # in a // comment after an include is not the file it names.
    headers_case(commented-include FAIL opensslv.h "/*\n#include \"gone.h\"\n*/\n#include \"crypto.h\" // not \"gone2.h\"\n"
                 crypto.h "#include <openssl/base.h>\n" MUST "${_unversioned}" NOT "not read")
    headers_case(commented-define FAIL opensslv.h "${_boring_wrapper}/* the version is in\n# define OPENSSL_VERSION_MAJOR 3\n*/\n"
                 crypto.h "#include <openssl/base.h>\n" MUST "${_unversioned}")
    # A version found in an included file is held to the minimum (the age check reads opensslv.h only); BoringSSL's
    # marker in a file read refuses whatever version it says; an angle wrapper -- a multilib one -- is named.
    headers_case(included-old FAIL opensslv.h "# include \"./arch/opensslv.h\"\n" arch/opensslv.h "# define OPENSSL_VERSION_NUMBER 0x1010117fL\n"
                 MUST "${_older}.*/include/openssl/arch/opensslv\\.h says 1\\.1, read from .*/include/openssl/opensslv\\.h\\. +\\(OPENSSL_INCLUDE_DIR "
                 NOT "carries no version")
    headers_case(included-marker FAIL opensslv.h "#include \"crypto.h\"\n" crypto.h "#include \"base.h\"\n"
                 base.h "#define OPENSSL_IS_BORINGSSL\n#define OPENSSL_VERSION_NUMBER 0x1010107f\n"
                 MUST "qb needs OpenSSL 3\\.0 or later, and the one found is not OpenSSL: the header is BoringSSL's: .*/include/openssl/base\\.h defines OPENSSL_IS_BORINGSSL, read from "
                 NOT "carries no version")
    headers_case(angle-wrapper FAIL opensslv.h "# include <openssl/opensslv-x86_64.h>\n"
                 MUST "${_unversioned}.*${_none} -- its angle includes, the compiler's to find, not followed: .*/opensslv\\.h includes <openssl/opensslv-x86_64\\.h>")
    headers_case(str-only OK opensslv.h "# define OPENSSL_VERSION_STR \"3.2.1\"\n" NOT "carries no version" "not read" "qb needs OpenSSL")
    # The remedy on Windows, where FindOpenSSL caches the libraries under other names; and over a cache that would be
    # refused as split too, the version's refusal first.
    headers_case(windows-boringssl FAIL opensslv.h "${_boring_wrapper}" crypto.h "#include <openssl/base.h>\n" "-DCMAKE_SYSTEM_NAME=Windows"
                 MUST "${_unversioned}" "${_windows_remedy}" LINE " +${_windows_command}" NOT "-U OPENSSL_SSL_LIBRARY" "--fresh")
    set(_lib "${WORK_DIR}/unversioned-split/root/lib")
    plant("${_lib}/libssl" 3 3)
    plant("${_lib}/libcrypto" "" 4)
    file(WRITE "${_lib}/include/openssl/opensslv.h" "${_boring_wrapper}")
    file(WRITE "${_lib}/include/openssl/crypto.h" "#include <openssl/base.h>\n")
    configure_fixture(unversioned-split "${WORK_DIR}/unversioned-split/build" FAIL "-DQB_WITH_QUIC=OFF"
                      "-DOPENSSL_SSL_LIBRARY=${_lib}/libssl" "-DOPENSSL_CRYPTO_LIBRARY=${_lib}/libcrypto"
                      "-DOPENSSL_VERSION=" "-DOPENSSL_INCLUDE_DIR=${_lib}/include" MUST "${_unversioned}" NOT "not one major")
    # A path GLOB cannot list -- brackets in OPENSSL_INCLUDE_DIR -- still finds opensslv.h, by EXISTS.
    set(_lib "${WORK_DIR}/bracketed/root/lib")
    plant("${_lib}/libssl" "" "")
    plant("${_lib}/libcrypto" "" "")
    file(WRITE "${_lib}/in[1]/openssl/opensslv.h" "${_boring_wrapper}")
    file(WRITE "${_lib}/in[1]/openssl/crypto.h" "#include <openssl/base.h>\n")
    configure_fixture(bracketed "${WORK_DIR}/bracketed/build" FAIL "-DQB_WITH_QUIC=OFF"
                      "-DOPENSSL_SSL_LIBRARY=${_lib}/libssl" "-DOPENSSL_CRYPTO_LIBRARY=${_lib}/libcrypto"
                      "-DOPENSSL_VERSION=" "-DOPENSSL_INCLUDE_DIR=${_lib}/in[1]" MUST "${_unversioned}")
    # ... and never when FindOpenSSL reports a version, read wherever it was: the header then says nothing more.
    set(_lib "${WORK_DIR}/reported-only/root/lib")
    plant("${_lib}/libssl" 3 3)
    plant("${_lib}/libcrypto" "" 3)
    file(WRITE "${_lib}/include/openssl/opensslv.h" "/* nothing */\n")
    configure_fixture(reported-only "${WORK_DIR}/reported-only/build" OK "-DQB_WITH_QUIC=OFF"
                      "-DOPENSSL_SSL_LIBRARY=${_lib}/libssl" "-DOPENSSL_CRYPTO_LIBRARY=${_lib}/libcrypto"
                      "-DOPENSSL_VERSION=3.5.9" "-DOPENSSL_INCLUDE_DIR=${_lib}/include" NOT "carries no version" "not read")
    # Node's: opensslv.h selects ./openssl_opensslv_asm.h or ./openssl_opensslv_no-asm.h, which select the target's
    # ./archs/.../opensslv.h -- only some targets' installed here: one found carrying a version decides.
    set(_node "#if defined(OPENSSL_NO_ASM)\n# include \"./openssl_opensslv_no-asm.h\"\n#else\n# include \"./openssl_opensslv_asm.h\"\n#endif\n")
    set(_asm "#if defined(__linux__)\n# include \"./archs/linux-x86_64/asm/include/openssl/opensslv.h\"\n#elif defined(__APPLE__)\n# include \"./archs/darwin64-arm64-cc/asm/include/openssl/opensslv.h\"\n#endif\n")
    string(REPLACE "/asm/" "/no-asm/" _no_asm "${_asm}")
    set(_arch "# define OPENSSL_VERSION_MAJOR  4\n# define OPENSSL_VERSION_MINOR  1\n# define OPENSSL_VERSION_STR \"4.1.0\"\n")
    headers_case(node-wrapper OK opensslv.h "${_node}" openssl_opensslv_asm.h "${_asm}" openssl_opensslv_no-asm.h "${_no_asm}"
                 archs/darwin64-arm64-cc/asm/include/openssl/opensslv.h "${_arch}"
                 NOT "carries no version" "not read" "CMake Warning")
    headers_case(one-level-wrapper OK opensslv.h "# include \"./arch/opensslv.h\"\n" arch/opensslv.h "${_arch}"
                 NOT "carries no version" "not read" "CMake Warning")
    # A file not read decides nothing -- the configure goes on, a warning naming it: an include not there, one deeper than
    # two levels, an absolute one, a file that cannot be read.
    set(_not_read "CMake Warning .*Whether this OpenSSL carries a version was not read: ")
    headers_case(include-missing OK opensslv.h "#include \"./gone.h\"\n"
                 MUST "${_not_read}.*/include/openssl/opensslv\\.h includes \\./gone\\.h, which is not there \\(Huly QB-1262\\)"
                 NOT "carries no version")
    headers_case(include-too-deep OK opensslv.h "#include \"a.h\"\n" a.h "#include \"b.h\"\n" b.h "#include \"c.h\"\n"
                 c.h "${_arch}" MUST "${_not_read}.*/include/openssl/b\\.h includes c\\.h, deeper than the two levels followed"
                 NOT "carries no version")
    headers_case(include-absolute OK opensslv.h "#include \"/nowhere/opensslv.h\"\n"
                 MUST "${_not_read}.*/opensslv\\.h includes /nowhere/opensslv\\.h, an absolute path not followed"
                 NOT "carries no version")
    set(_locked "${WORK_DIR}/include-unreadable/root/lib/include/openssl/locked.h")
    file(WRITE "${_locked}" "/* no version */\n")
    execute_process(COMMAND chmod 200 "${_locked}")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E cat "${_locked}" RESULT_VARIABLE _locked_rc OUTPUT_QUIET ERROR_QUIET)
    if(NOT _locked_rc EQUAL 0) # a superuser reads it all the same: no case there
        headers_case(include-unreadable OK opensslv.h "#include \"locked.h\"\n"
                     MUST "${_not_read}.*/include/openssl/locked\\.h cannot be read" NOT "carries no version")
    else()
        message(STATUS "quic-openssl-verdict: include-unreadable not run, a file without read permission is read here")
    endif()
    execute_process(COMMAND chmod u+r "${_locked}") # file(CHMOD) takes a file it cannot read for one not there
    set(_locked "${WORK_DIR}/opensslv-unreadable/root/lib/include/openssl/opensslv.h")
    file(WRITE "${_locked}" "/* no version */\n")
    execute_process(COMMAND chmod 200 "${_locked}")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E cat "${_locked}" RESULT_VARIABLE _locked_rc OUTPUT_QUIET ERROR_QUIET)
    if(NOT _locked_rc EQUAL 0)
        headers_case(opensslv-unreadable OK MUST "${_not_read}.*/include/openssl/opensslv\\.h cannot be read"
                     NOT "carries no version")
    else()
        message(STATUS "quic-openssl-verdict: opensslv-unreadable not run, a file without read permission is read here")
    endif()
    execute_process(COMMAND chmod u+r "${_locked}")
    # A real OpenSSL 3 header, where the host has one, FindOpenSSL reporting no version: read, never refused.
    foreach(_real IN ITEMS /opt/homebrew/opt/openssl@3/include/openssl/opensslv.h /usr/include/openssl/opensslv.h
                           /usr/local/opt/openssl@3/include/openssl/opensslv.h)
        if(EXISTS "${_real}")
            file(STRINGS "${_real}" _real_major REGEX "define[ \t]+OPENSSL_VERSION_MAJOR[ \t]+3")
            if(_real_major)
                file(READ "${_real}" _real_text)
                headers_case(real-openssl-3 OK opensslv.h "${_real_text}" NOT "carries no version" "not read")
                break()
            endif()
        endif()
    endforeach()
    # A system whose base OpenSSL need not carry the release's major in its file names (FreeBSD's libssl.so.30 holds
    # OpenSSL 3): never compared, said. Read through the stand-in as readelf, whatever the host.
    set(_lib "${WORK_DIR}/elsewhere/root/lib")
    plant_as(ELF "${_lib}/libssl" 30 30)
    plant_as(ELF "${_lib}/libcrypto" "" 30)
    configure_fixture(elsewhere "${WORK_DIR}/elsewhere/build" OK "-DQB_WITH_QUIC=OFF" "-DCMAKE_SYSTEM_NAME=FreeBSD"
                      "-DCMAKE_READELF=${_tool}"
                      "-DOPENSSL_SSL_LIBRARY=${_lib}/libssl" "-DOPENSSL_CRYPTO_LIBRARY=${_lib}/libcrypto"
                      "-DOPENSSL_VERSION=3.0.12" "-DOPENSSL_INCLUDE_DIR=${_lib}/include"
                      MUST "OpenSSL majors not compared on FreeBSD: a library's file name need not carry its release's major there"
                      NOT "not one major"
                      HAS "OPENSSL_COMPARED=FALSE")
    # ... an OpenSSL older than qb's minimum is refused there all the same: the minimum holds on every platform.
    set(_lib "${WORK_DIR}/elsewhere-1.1/root/lib")
    plant_as(ELF "${_lib}/libssl" 11 11)
    plant_as(ELF "${_lib}/libcrypto" "" 11)
    configure_fixture(elsewhere-1.1 "${WORK_DIR}/elsewhere-1.1/build" FAIL "-DQB_WITH_QUIC=OFF" "-DCMAKE_SYSTEM_NAME=FreeBSD"
                      "-DCMAKE_READELF=${_tool}"
                      "-DOPENSSL_SSL_LIBRARY=${_lib}/libssl" "-DOPENSSL_CRYPTO_LIBRARY=${_lib}/libcrypto"
                      "-DOPENSSL_VERSION=1.1.1w" "-DOPENSSL_INCLUDE_DIR=${_lib}/include"
                      MUST "OpenSSL majors not compared on FreeBSD"
                           "qb needs OpenSSL 3\\.0 or later, and the one found is older: FindOpenSSL reports OpenSSL 1\\.1\\.1w \\("
                      NOT "not one major")
    # There, the QUIC decision still reads qb's libssl and libcrypto, and two majors refuse QUIC with the remedy that
    # fits when libngtcp2 read nothing.
    plant_ngtcp2(split-qb _ngtcp2)
    set(_lib "${WORK_DIR}/split-qb/root/lib")
    file(WRITE "${_lib}/helper" "")
    plant_as(ELF "${_lib}/libssl" 4 4)
    plant_as(ELF "${_lib}/libcrypto" "" 3)
    configure_fixture(split-qb "${WORK_DIR}/split-qb/build" OK ${_ngtcp2} "-DPLANTED_NGTCP2=|||"
                      "-DCMAKE_SYSTEM_NAME=FreeBSD" "-DCMAKE_READELF=${_tool}"
                      "-DNGTCP2_CRYPTO_OSSL_LIBRARY=${_lib}/helper" "-DOPENSSL_SSL_LIBRARY=${_lib}/libssl"
                      "-DOPENSSL_CRYPTO_LIBRARY=${_lib}/libcrypto" "-DOPENSSL_VERSION=4.1.0"
                      MUST "${_majors}" "links an OpenSSL no tool could read"
                           "qb links the libssl of OpenSSL 4 \\([^)]*\\) with the libcrypto of OpenSSL 3"
                           "Build qb against one OpenSSL in a new build directory"
                      HAS "VERDICT=MAJORS" HAS "OPENSSL_COMPARED=FALSE")
    # The same with headers that number their libraries 81 (quictls), beside a helper on libssl.so.81: two copies of
    # one, not two majors -- QUIC's comparison takes qb's static side as the check took its headers.
    plant_ngtcp2(copies-numbered _ngtcp2)
    set(_lib "${WORK_DIR}/copies-numbered/root/lib")
    plant("${_lib}/helper" 81 81)
    file(WRITE "${_lib}/libssl.a" "")
    file(WRITE "${_lib}/libcrypto.a" "")
    file(WRITE "${_lib}/include/openssl/opensslv.h" "# define OPENSSL_SHLIB_VERSION 81.3\n")
    configure_fixture(copies-numbered "${WORK_DIR}/copies-numbered/build" OK ${_ngtcp2}
                      "-DNGTCP2_CRYPTO_OSSL_LIBRARY=${_lib}/helper" "-DOPENSSL_SSL_LIBRARY=${_lib}/libssl.a"
                      "-DOPENSSL_CRYPTO_LIBRARY=${_lib}/libcrypto.a" "-DOPENSSL_VERSION=3.1.7"
                      "-DOPENSSL_INCLUDE_DIR=${_lib}/include" "-DQB_REQUIRE_FEATURES=ON"
                      MUST "two copies of OpenSSL 81 in one process" NOT "${_required}" "not one major"
                      HAS "QB_HAS_QUIC=TRUE" HAS "VERDICT=COPIES")
    # Two copies of one major -- a static libssl in qb -- warn and keep QUIC, even under QB_REQUIRE_FEATURES=ON; the
    # static archives read nothing and take their headers' major.
    plant_ngtcp2(copies _ngtcp2)
    set(_lib "${WORK_DIR}/copies/root/lib")
    plant("${_lib}/helper" 3 3)
    file(WRITE "${_lib}/libssl.a" "")
    file(WRITE "${_lib}/libcrypto.a" "")
    configure_fixture(copies "${WORK_DIR}/copies/build" OK ${_ngtcp2}
                      "-DNGTCP2_CRYPTO_OSSL_LIBRARY=${_lib}/helper" "-DOPENSSL_SSL_LIBRARY=${_lib}/libssl.a"
                      "-DOPENSSL_CRYPTO_LIBRARY=${_lib}/libcrypto.a" "-DOPENSSL_VERSION=3.5.9"
                      "-DOPENSSL_INCLUDE_DIR=${_lib}/include" "-DQB_REQUIRE_FEATURES=ON"
                      MUST "CMake Warning" "two copies of OpenSSL 3 in one process" "qb links OpenSSL 3 .* statically"
                           "shared \\(OPENSSL_USE_STATIC_LIBS off\\)" NOT "${_required}" "not one major"
                      HAS "QB_HAS_QUIC=TRUE" HAS "VERDICT=COPIES" HAS "OPENSSL_COMPARED=TRUE" HAS "OPENSSL_READ=\\|")
endif()
if(_failures)
    message(FATAL_ERROR "quic-openssl-verdict: ${_cases} configures, wrong ones:${_failures}")
endif()

# `cmake --build` re-runs the configure when a library it read changes, with each generator whose tool is found.
set(_builds 0)
set(_generators "")
if(_posix)
    find_program(_ninja NAMES ninja ninja-build)
    if("${GENERATOR}" STREQUAL "Ninja" AND MAKE_PROGRAM)
        set(_ninja "${MAKE_PROGRAM}")
    endif()
    if(_ninja)
        list(APPEND _generators "Ninja")
    endif()
    find_program(_make NAMES make gmake)
    if(_make)
        list(APPEND _generators "Unix Makefiles")
    endif()
    if(NOT _generators)
        message(FATAL_ERROR "quic-openssl-verdict: neither ninja nor make found on a POSIX host")
    endif()
endif()
# build_fixture(<case> <what changed> <configures wanted so far> <verdict wanted> [<line of verdict.txt wanted>...]
#               [OUT <regex its output must hold>...] [NOTOUT <regex it must not>...]); <configures wanted> FAILS: the
#               build must fail, on its output.
function(build_fixture name label want_count want_verdict)
    execute_process(COMMAND "${CMAKE_COMMAND}" -E env ${_env} "${CMAKE_COMMAND}" --build "${WORK_DIR}/${name}/build"
                    RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _out)
    string(REGEX REPLACE "[ \t\r]*\n[ \t]*" " " _flat "${_out}")
    file(STRINGS "${WORK_DIR}/${name}/configures.txt" _lines)
    list(LENGTH _lines _count)
    file(READ "${WORK_DIR}/${name}/verdict.txt" _verdict)
    math(EXPR _n "${_builds} + 1")
    set(_builds ${_n} PARENT_SCOPE)
    set(_wrong "")
    set(_checks "VERDICT=${want_verdict}" ${ARGN})
    if(want_count STREQUAL "FAILS")
        set(_checks ${ARGN})
        if(_rc EQUAL 0)
            string(APPEND _wrong " the build succeeded;")
        endif()
    elseif(NOT _rc EQUAL 0)
        string(APPEND _wrong " build exit ${_rc};")
    elseif(NOT _count EQUAL want_count)
        string(APPEND _wrong " ${_count} configures, want ${want_count};")
    endif()
    set(_kind LINE)
    foreach(_check IN LISTS _checks)
        if(_check STREQUAL "OUT" OR _check STREQUAL "NOTOUT")
            set(_kind "${_check}")
        elseif(_kind STREQUAL "OUT" AND NOT "${_flat}" MATCHES "${_check}")
            string(APPEND _wrong " no '${_check}' in its output;")
        elseif(_kind STREQUAL "NOTOUT" AND "${_flat}" MATCHES "${_check}")
            string(APPEND _wrong " '${_check}' in its output;")
        elseif(_kind STREQUAL "LINE" AND NOT "\n${_verdict}" MATCHES "\n${_check}\n")
            string(APPEND _wrong " no line '${_check}';")
        endif()
    endforeach()
    if(_wrong)
        string(APPEND _failures "\n  ${name}, ${label}:${_wrong}\n    verdict.txt: ${_verdict}\n    output: ${_out}")
        set(_failures "${_failures}" PARENT_SCOPE)
    endif()
endfunction()
# Waits for the clock to leave the second the build system of <case> was last written in, so that a file written next
# is newer on a file system that keeps whole seconds; no wait on one that keeps less.
function(after_configure name)
    set(_build "${WORK_DIR}/${name}/build")
    set(_newest 0)
    foreach(_file IN ITEMS build.ninja Makefile CMakeFiles/Makefile.cmake CMakeCache.txt)
        if(EXISTS "${_build}/${_file}")
            file(TIMESTAMP "${_build}/${_file}" _written "%s" UTC)
            if(_written GREATER _newest)
                set(_newest ${_written})
            endif()
        endif()
    endforeach()
    foreach(_attempt RANGE 30)
        string(TIMESTAMP _now "%s" UTC)
        if(_now GREATER _newest)
            break()
        endif()
        execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 0.1)
    endforeach()
endfunction()
# A Homebrew-shaped root the searches find their libraries in: libngtcp2 in versioned kegs behind an opt/ link, qb's
# OpenSSL with its libssl and libcrypto behind links as distributions install them.
set(_ext ".so")
if(APPLE)
    set(_ext ".dylib")
endif()
function(plant_keg keg major) # headers, libngtcp2 and its crypto helper on OpenSSL <major>
    file(MAKE_DIRECTORY "${keg}/include/ngtcp2")
    foreach(_header ngtcp2.h ngtcp2_crypto.h ngtcp2_crypto_ossl.h)
        file(WRITE "${keg}/include/ngtcp2/${_header}" "")
    endforeach()
    file(WRITE "${keg}/lib/libngtcp2${_ext}" "")
    plant("${keg}/lib/libngtcp2_crypto_ossl${_ext}" ${major} ${major})
endfunction()
function(plant_openssl prefix major file) # an OpenSSL <major> whose libssl and libcrypto are links to <file>s
    file(WRITE "${prefix}/include/openssl/ssl.h" "")
    file(WRITE "${prefix}/include/openssl/opensslv.h" "# define OPENSSL_VERSION_STR \"${major}.0.0\"\n")
    plant("${prefix}/lib/libssl.${file}" ${major} ${major})
    point("${prefix}/lib/libssl${_ext}" "${prefix}/lib/libssl.${file}")
    plant("${prefix}/lib/libcrypto.${file}" "" ${major})
    point("${prefix}/lib/libcrypto${_ext}" "${prefix}/lib/libcrypto.${file}")
endfunction()
function(point link target) # (re)points the link <link> at <target>
    file(REMOVE "${link}")
    get_filename_component(_dir "${link}" DIRECTORY)
    file(MAKE_DIRECTORY "${_dir}")
    file(CREATE_LINK "${target}" "${link}" SYMBOLIC)
endfunction()
function(backdate file) # as a package manager restores an archive's times
    execute_process(COMMAND touch -t 200006150000 "${file}" RESULT_VARIABLE _rc)
    file(TIMESTAMP "${file}" _year "%Y" UTC)
    if(NOT _rc EQUAL 0 OR NOT _year EQUAL 2000)
        message(FATAL_ERROR "quic-openssl-verdict: could not date ${file} back to 2000 (touch exit ${_rc}, year "
                            "'${_year}'): the older-file cases would prove nothing")
    endif()
endfunction()
function(entries out_var prefix) # the five lines of verdict.txt that name libngtcp2's cache entries under <prefix>
    set(_lines "")
    foreach(_entry IN ITEMS NGTCP2_INCLUDE_DIR NGTCP2_LIBRARY NGTCP2_CRYPTO_OSSL_LIBRARY NGTCP2_CRYPTO_INCLUDE_DIR
                            NGTCP2_CRYPTO_OSSL_INCLUDE_DIR)
        list(APPEND _lines "${_entry}=${prefix}/.*")
    endforeach()
    set(${out_var} ${_lines} PARENT_SCOPE)
endfunction()
function(use_generator generator) # sets GENERATOR and MAKE_PROGRAM in the caller for <generator>
    set(GENERATOR "${generator}" PARENT_SCOPE)
    if(generator STREQUAL "Ninja")
        set(MAKE_PROGRAM "${_ninja}" PARENT_SCOPE)
    else()
        set(MAKE_PROGRAM "" PARENT_SCOPE)
    endif()
endfunction()
# The remedy qb's OpenSSL check names works (Huly QB-1190): a search cleared in part -- one entry removed, OPENSSL_ROOT_DIR
# moved -- stops the configure; all three entries removed, or --fresh, find one OpenSSL where OPENSSL_ROOT_DIR points.
if(_posix)
    foreach(_remedy unset fresh)
        set(_name "remedy-${_remedy}")
        set(_root "${WORK_DIR}/${_name}/root")
        escape("${_root}" _root_regex)
        plant_openssl("${_root}/o3" 3 a)
        plant_openssl("${_root}/o4" 4 a)
        set(_build "${WORK_DIR}/${_name}/build")
        configure_fixture(${_name} "${_build}" OK "-DQB_WITH_QUIC=OFF" "-DOPENSSL_ROOT_DIR=/o3"
                          HAS "OPENSSL=TRUE" "OPENSSL_READ=3\\|3")
        configure_fixture(${_name} "${_build}" FAIL "-U" "OPENSSL_SSL_LIBRARY" "-DOPENSSL_ROOT_DIR=/o4"
                          MUST "${_split}${_root_regex}/o3/include\\) holds the headers of OpenSSL 3\\.0\\.0, for libraries of major 3; OPENSSL_SSL_LIBRARY \\(${_root_regex}/o4/lib/libssl${_ext}\\) is a libssl of major 4; and OPENSSL_CRYPTO_LIBRARY \\(${_root_regex}/o3/lib/libcrypto${_ext}\\) is a libcrypto of major 3\\.")
        if(_remedy STREQUAL "unset")
            set(_args "-U" "OPENSSL_INCLUDE_DIR" "-U" "OPENSSL_SSL_LIBRARY" "-U" "OPENSSL_CRYPTO_LIBRARY")
        else()
            set(_args "--fresh" "-DQB_WITH_QUIC=OFF")
        endif()
        configure_fixture(${_name} "${_build}" OK ${_args} "-DOPENSSL_ROOT_DIR=/o4"
                          NOT "not one major"
                          HAS "OPENSSL=TRUE" "OPENSSL_READ=4\\|4" "OPENSSL_INCLUDE_DIR=${_root_regex}/o4/include"
                              "OPENSSL_SSL_LIBRARY=${_root_regex}/o4/lib/libssl${_ext}"
                              "OPENSSL_CRYPTO_LIBRARY=${_root_regex}/o4/lib/libcrypto${_ext}")
    endforeach()
endif()
# The openssl command that makes the test certificates is the found OpenSSL's when it makes one, before one on PATH or
# under CMAKE_PREFIX_PATH; searched at every configure, it follows qb onto another OpenSSL, and falls back to the
# default search -- then PATH's -- once the prefix has none, or one that answers `version` but cannot make a
# certificate; cross-compiling, it never takes the target root's, nor one under CMAKE_PREFIX_PATH that does not run
# here. An OPENSSL_EXECUTABLE already set -- by hand (-DOPENSSL_EXECUTABLE), by a parent's variable, by a
# find_program() -- is taken as given, a find_program() entry said once, an empty one as no command; qb's choice is
# kept as the entry, which a later find_program() takes and the next configure chooses again (Huly QB-1175).
if(_posix)
    set(_name "openssl-command")
    set(_root "${WORK_DIR}/${_name}/root")
    escape("${_root}" _root_regex)
    escape("${WORK_DIR}/${_name}/path" _path_regex)
    plant_openssl("${_root}/qb-openssl" 3 a)
    # An openssl stand-in in <dir>: `req` (what makes a certificate) exits <req_rc>, default <rc>; anything else <rc>.
    function(command dir rc)
        set(_req_rc ${rc})
        if(ARGC GREATER 2)
            set(_req_rc ${ARGV2})
        endif()
        file(WRITE "${dir}/openssl" "#!/bin/sh\nif [ \"$1\" = req ]; then exit ${_req_rc}; fi\nexit ${rc}\n")
        file(CHMOD "${dir}/openssl" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
    endfunction()
    command("${_root}/qb-openssl/bin" 0)
    command("${WORK_DIR}/${_name}/path" 0)
    command("${_root}/other/bin" 0)
    # The default search takes CMAKE_PREFIX_PATH and CMAKE_PROGRAM_PATH from the environment too, ahead of PATH, and
    # the GitHub macOS runner exports one naming Homebrew's OpenSSL: the cases name their own, the environment's are
    # cleared.
    set(_env "--unset=CMAKE_PREFIX_PATH" "--unset=CMAKE_PROGRAM_PATH" "PATH=${WORK_DIR}/${_name}/path:$ENV{PATH}")
    set(_build "${WORK_DIR}/${_name}/build")
    configure_fixture(${_name} "${_build}" OK "-DOPENSSL_ROOT_DIR=/qb-openssl" "-DQB_WITH_QUIC=OFF"
                      "-DCMAKE_PREFIX_PATH=${_root}/other"
                      HAS "OPENSSL_COMMAND=${_root_regex}/qb-openssl/bin/openssl" "OPENSSL_COMMAND_BY_HAND=FALSE"
                          "OPENSSL_EXECUTABLE_ENTRY=${_root_regex}/qb-openssl/bin/openssl") # qb's choice, kept
    command("${_root}/qb-openssl/bin" 1)
    configure_fixture(${_name} "${_build}" OK HAS "OPENSSL_COMMAND=${_root_regex}/other/bin/openssl") # the default search
    configure_fixture(${_name} "${_build}" OK "-DCMAKE_PREFIX_PATH=" HAS "OPENSSL_COMMAND=${_path_regex}/openssl")
    command("${_root}/qb-openssl/bin" 0 1) # answers `version`, cannot make a certificate (no openssl.cnf)
    configure_fixture(${_name} "${_build}" OK HAS "OPENSSL_COMMAND=${_path_regex}/openssl")
    command("${_root}/qb-openssl/bin" 0)
    configure_fixture(${_name} "${_build}" OK HAS "OPENSSL_COMMAND=${_root_regex}/qb-openssl/bin/openssl")
    file(REMOVE "${_root}/qb-openssl/bin/openssl")
    configure_fixture(${_name} "${_build}" OK HAS "OPENSSL_COMMAND=${_path_regex}/openssl")
    configure_fixture(${_name} "${_build}" OK "-DOPENSSL_EXECUTABLE=/by/hand/openssl"
                      HAS "OPENSSL_COMMAND=/by/hand/openssl" "OPENSSL_COMMAND_BY_HAND=TRUE")
    # Named by hand as PATH's -- what qb's Linux CI lanes pass, `command -v openssl` -- is still named.
    command("${_root}/qb-openssl/bin" 0)
    configure_fixture(${_name} "${_build}" OK "-DOPENSSL_EXECUTABLE=${WORK_DIR}/${_name}/path/openssl"
                      HAS "OPENSSL_COMMAND=${_path_regex}/openssl" "OPENSSL_COMMAND_BY_HAND=TRUE")
    # qb moved onto another OpenSSL (the three entries removed, as QB-1190's remedy says): its command follows.
    set(_build "${WORK_DIR}/${_name}/moved")
    plant_openssl("${_root}/next-openssl" 3 b)
    command("${_root}/next-openssl/bin" 0)
    configure_fixture(${_name} "${_build}" OK "-DOPENSSL_ROOT_DIR=/qb-openssl" "-DQB_WITH_QUIC=OFF"
                      HAS "OPENSSL_COMMAND=${_root_regex}/qb-openssl/bin/openssl")
    configure_fixture(${_name} "${_build}" OK "-DOPENSSL_ROOT_DIR=/next-openssl" "-U" "OPENSSL_INCLUDE_DIR"
                      "-U" "OPENSSL_SSL_LIBRARY" "-U" "OPENSSL_CRYPTO_LIBRARY"
                      HAS "OPENSSL_COMMAND=${_root_regex}/next-openssl/bin/openssl" "OPENSSL_COMMAND_BY_HAND=FALSE")
    # A parent project's own find_program(OPENSSL_EXECUTABLE) is taken as given, as before -- with a command named by
    # hand, which that find_program() keeps under its own help string -- and its entry is left to it.
    configure_fixture(${_name} "${WORK_DIR}/${_name}/parent-search" OK "-DOPENSSL_ROOT_DIR=/qb-openssl"
                      "-DQB_WITH_QUIC=OFF" "-DPARENT_FINDS_OPENSSL=ON"
                      MUST "OPENSSL_EXECUTABLE \\(${_path_regex}/openssl\\) is a find_program\\(\\) entry"
                      HAS "OPENSSL_COMMAND=${_path_regex}/openssl" "OPENSSL_COMMAND_BY_HAND=TRUE"
                          "OPENSSL_EXECUTABLE_ENTRY=${_path_regex}/openssl")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/parent-named" OK "-DOPENSSL_ROOT_DIR=/qb-openssl"
                      "-DQB_WITH_QUIC=OFF" "-DPARENT_FINDS_OPENSSL=ON" "-DOPENSSL_EXECUTABLE=/by/hand/openssl"
                      HAS "OPENSSL_COMMAND=/by/hand/openssl" "OPENSSL_COMMAND_BY_HAND=TRUE")
    # A consumer's find_program(OPENSSL_EXECUTABLE) after qb takes qb's choice, at every configure.
    configure_fixture(${_name} "${WORK_DIR}/${_name}/late" OK "-DOPENSSL_ROOT_DIR=/qb-openssl" "-DQB_WITH_QUIC=OFF"
                      "-DLATE_FINDS_OPENSSL=ON"
                      HAS "OPENSSL_COMMAND=${_root_regex}/qb-openssl/bin/openssl" "OPENSSL_COMMAND_BY_HAND=FALSE"
                          "LATE_FOUND=${_root_regex}/qb-openssl/bin/openssl")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/late" OK NOT "is a find_program\\(\\) entry"
                      HAS "OPENSSL_COMMAND=${_root_regex}/qb-openssl/bin/openssl" "OPENSSL_COMMAND_BY_HAND=FALSE"
                          "LATE_FOUND=${_root_regex}/qb-openssl/bin/openssl")
    # An empty OPENSSL_EXECUTABLE makes no certificates, as find_program() kept it; NOTFOUND is none, searched for.
    configure_fixture(${_name} "${WORK_DIR}/${_name}/empty" OK "-DOPENSSL_ROOT_DIR=/qb-openssl" "-DQB_WITH_QUIC=OFF"
                      "-DOPENSSL_EXECUTABLE=" HAS "OPENSSL_COMMAND=" "OPENSSL_COMMAND_BY_HAND=TRUE")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/notfound" OK "-DOPENSSL_ROOT_DIR=/qb-openssl"
                      "-DQB_WITH_QUIC=OFF" "-DOPENSSL_EXECUTABLE=NOTFOUND"
                      HAS "OPENSSL_COMMAND=${_root_regex}/qb-openssl/bin/openssl" "OPENSSL_COMMAND_BY_HAND=FALSE"
                          "OPENSSL_EXECUTABLE_ENTRY=NOTFOUND") # another's entry, even NOTFOUND, left as it is
    # A parent project's find_program() that finds nothing: its NOTFOUND entry is left to it, at every configure.
    foreach(_time 1 2)
        configure_fixture(${_name} "${WORK_DIR}/${_name}/parent-nothing" OK "-DOPENSSL_ROOT_DIR=/qb-openssl"
                          "-DQB_WITH_QUIC=OFF" "-DPARENT_FINDS_NOTHING=ON"
                          HAS "OPENSSL_COMMAND=${_root_regex}/qb-openssl/bin/openssl" "OPENSSL_COMMAND_BY_HAND=FALSE"
                              "OPENSSL_EXECUTABLE_ENTRY=OPENSSL_EXECUTABLE-NOTFOUND")
    endforeach()
    # qb's choice edited in place -- ccmake, cmake-gui, an edited CMakeCache.txt keep qb's help string -- is named.
    set(_build "${WORK_DIR}/${_name}/edited")
    configure_fixture(${_name} "${_build}" OK "-DOPENSSL_ROOT_DIR=/qb-openssl" "-DQB_WITH_QUIC=OFF"
                      HAS "OPENSSL_COMMAND=${_root_regex}/qb-openssl/bin/openssl")
    file(READ "${_build}/CMakeCache.txt" _cache)
    string(REGEX REPLACE "\nOPENSSL_EXECUTABLE:FILEPATH=[^\n]*\n" "\nOPENSSL_EXECUTABLE:FILEPATH=/edited/openssl\n"
           _cache "${_cache}")
    file(WRITE "${_build}/CMakeCache.txt" "${_cache}")
    configure_fixture(${_name} "${_build}" OK
                      HAS "OPENSSL_COMMAND=/edited/openssl" "OPENSSL_COMMAND_BY_HAND=TRUE")
    # A variable that names no command, over another's cache entry: qb chooses, and leaves that entry as it is.
    configure_fixture(${_name} "${WORK_DIR}/${_name}/over-entry" OK "-DOPENSSL_ROOT_DIR=/qb-openssl"
                      "-DQB_WITH_QUIC=OFF" "-DOPENSSL_EXECUTABLE=/by/hand/openssl"
                      "-DPARENT_OPENSSL_EXECUTABLE=OPENSSL_EXECUTABLE-NOTFOUND"
                      HAS "OPENSSL_COMMAND=${_root_regex}/qb-openssl/bin/openssl" "OPENSSL_COMMAND_BY_HAND=FALSE"
                          "OPENSSL_EXECUTABLE_ENTRY=/by/hand/openssl")
    # A parent project's variable is taken as given, as find_program() took it.
    configure_fixture(${_name} "${WORK_DIR}/${_name}/parent" OK "-DOPENSSL_ROOT_DIR=/qb-openssl" "-DQB_WITH_QUIC=OFF"
                      "-DPARENT_OPENSSL_EXECUTABLE=/parent/openssl"
                      HAS "OPENSSL_COMMAND=/parent/openssl" "OPENSSL_COMMAND_BY_HAND=TRUE")
    # A build directory the old generator configured holds its find_program() entry -- PATH's it found, or a command
    # named by hand it kept, given the same help string: taken as given, as find_program() takes it, and said once,
    # with -U OPENSSL_EXECUTABLE to let qb choose; one that found nothing is no command, and qb's is searched for.
    set(_name "openssl-command-cached")
    set(_root "${WORK_DIR}/${_name}/root")
    escape("${_root}" _root_regex)
    plant_openssl("${_root}/qb-openssl" 3 a)
    command("${_root}/qb-openssl/bin" 0)
    foreach(_old "${WORK_DIR}/openssl-command/path/openssl" "/by/hand/openssl")
        string(MAKE_C_IDENTIFIER "${_old}" _case)
        file(WRITE "${WORK_DIR}/${_name}/${_case}.cmake"
             "set(OPENSSL_EXECUTABLE \"${_old}\" CACHE FILEPATH \"Path to a program.\")\n")
        escape("${_old}" _old_regex)
        set(_said "OPENSSL_EXECUTABLE \\(${_old_regex}\\) is a find_program\\(\\) entry -- [^:]* -- taken as given")
        configure_fixture(${_name} "${WORK_DIR}/${_name}/${_case}" OK -C "${WORK_DIR}/${_name}/${_case}.cmake"
                          "-DOPENSSL_ROOT_DIR=/qb-openssl" "-DQB_WITH_QUIC=OFF" MUST "${_said}"
                          HAS "OPENSSL_COMMAND=${_old_regex}" "OPENSSL_COMMAND_BY_HAND=TRUE"
                              "OPENSSL_EXECUTABLE_ENTRY=${_old_regex}")
        configure_fixture(${_name} "${WORK_DIR}/${_name}/${_case}" OK NOT "is a find_program\\(\\) entry"
                          HAS "OPENSSL_COMMAND=${_old_regex}")
        configure_fixture(${_name} "${WORK_DIR}/${_name}/${_case}" OK "-U" "OPENSSL_EXECUTABLE"
                          HAS "OPENSSL_COMMAND=${_root_regex}/qb-openssl/bin/openssl" "OPENSSL_COMMAND_BY_HAND=FALSE"
                              "OPENSSL_EXECUTABLE_ENTRY=${_root_regex}/qb-openssl/bin/openssl")
    endforeach()
    file(WRITE "${WORK_DIR}/${_name}/notfound.cmake"
         "set(OPENSSL_EXECUTABLE \"OPENSSL_EXECUTABLE-NOTFOUND\" CACHE FILEPATH \"Path to a program.\")\n")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/notfound" OK -C "${WORK_DIR}/${_name}/notfound.cmake"
                      "-DOPENSSL_ROOT_DIR=/qb-openssl" "-DQB_WITH_QUIC=OFF" NOT "is a find_program\\(\\) entry"
                      HAS "OPENSSL_COMMAND=${_root_regex}/qb-openssl/bin/openssl" "OPENSSL_COMMAND_BY_HAND=FALSE"
                          "OPENSSL_EXECUTABLE_ENTRY=OPENSSL_EXECUTABLE-NOTFOUND")
    # No command makes a certificate here, with a consumer's find_program() after qb: qb keeps an empty entry, which
    # that find_program() keeps -- the same at every configure, none -- and chooses again once one does.
    set(_name "openssl-command-none")
    set(_root "${WORK_DIR}/${_name}/root")
    escape("${_root}" _root_regex)
    plant_openssl("${_root}/qb-openssl" 3 a)
    command("${_root}/qb-openssl/bin" 0 1)
    command("${WORK_DIR}/${_name}/path" 0 1)
    set(_path_before "${_env}")
    set(_env "--unset=CMAKE_PREFIX_PATH" "--unset=CMAKE_PROGRAM_PATH" "PATH=${WORK_DIR}/${_name}/path:$ENV{PATH}")
    foreach(_time 1 2)
        configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DOPENSSL_ROOT_DIR=/qb-openssl" "-DQB_WITH_QUIC=OFF"
                          "-DLATE_FINDS_OPENSSL=ON" NOT "is a find_program\\(\\) entry"
                          HAS "OPENSSL_COMMAND=" "OPENSSL_COMMAND_BY_HAND=FALSE" "OPENSSL_EXECUTABLE_ENTRY="
                              "LATE_FOUND=")
    endforeach()
    command("${_root}/qb-openssl/bin" 0)
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK
                      HAS "OPENSSL_COMMAND=${_root_regex}/qb-openssl/bin/openssl" "OPENSSL_COMMAND_BY_HAND=FALSE"
                          "LATE_FOUND=${_root_regex}/qb-openssl/bin/openssl")
    set(_env "${_path_before}")
    # Cross-compiling: the found OpenSSL's command is the target's, and may not run here; nor is the target root's
    # taken, whatever the toolchain's CMAKE_FIND_ROOT_PATH_MODE_PROGRAM says, nor one under CMAKE_PREFIX_PATH that does
    # not run.
    set(_name "openssl-command-cross")
    set(_root "${WORK_DIR}/${_name}/root")
    plant_openssl("${_root}/qb-openssl" 3 a)
    command("${_root}/qb-openssl/bin" 0)
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DCMAKE_SYSTEM_NAME=FreeBSD" "-DCMAKE_READELF=${_tool}"
                      "-DOPENSSL_ROOT_DIR=/qb-openssl" "-DQB_WITH_QUIC=OFF"
                      HAS "OPENSSL=TRUE" "OPENSSL_COMMAND=${_path_regex}/openssl")
    command("${_root}/usr/bin" 0)
    configure_fixture(${_name} "${WORK_DIR}/${_name}/both" OK "-DCMAKE_SYSTEM_NAME=FreeBSD" "-DCMAKE_READELF=${_tool}"
                      "-DOPENSSL_ROOT_DIR=/qb-openssl" "-DQB_WITH_QUIC=OFF" "-DCMAKE_FIND_ROOT_PATH_MODE_PROGRAM=BOTH"
                      HAS "OPENSSL=TRUE" "OPENSSL_COMMAND=${_path_regex}/openssl")
    command("${_root}/target/bin" 126) # a binary for the target: not executable here
    configure_fixture(${_name} "${WORK_DIR}/${_name}/prefix" OK "-DCMAKE_SYSTEM_NAME=FreeBSD" "-DCMAKE_READELF=${_tool}"
                      "-DOPENSSL_ROOT_DIR=/qb-openssl" "-DQB_WITH_QUIC=OFF" "-DCMAKE_PREFIX_PATH=${_root}/target"
                      HAS "OPENSSL=TRUE" "OPENSSL_COMMAND=${_path_regex}/openssl")
    set(_env "")
endif()
foreach(_generator IN LISTS _generators)
    use_generator("${_generator}")
    string(REPLACE " " "-" _name "rebuild-${_generator}")
    set(_root "${WORK_DIR}/${_name}/root")
    set(_opt "${_root}/opt/homebrew/opt/libngtcp2")
    set(_ssl "${_root}/qb-openssl")
    escape("${_root}" _root_regex)
    plant_keg("${_root}/Cellar/libngtcp2/keg-1" 3)
    point("${_opt}" "${_root}/Cellar/libngtcp2/keg-1")
    plant_openssl("${_ssl}" 3 a)
    entries(_at_opt "${_root_regex}/opt/homebrew/opt/libngtcp2")
    set(_crypto_found "OPENSSL_CRYPTO_LIBRARY=${_root_regex}/qb-openssl/lib/libcrypto${_ext}")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DOPENSSL_ROOT_DIR=/qb-openssl"
                      HAS "VERDICT=" "QB_HAS_QUIC=TRUE" ${_at_opt} "${_crypto_found}")
    build_fixture(${_name} "nothing changed" 1 "")
    after_configure(${_name})
    plant("${_root}/Cellar/libngtcp2/keg-1/lib/libngtcp2_crypto_ossl${_ext}" 4 4)
    build_fixture(${_name} "libngtcp2 rebuilt in place against OpenSSL 4" 2 MAJORS "QB_HAS_QUIC=FALSE")
    build_fixture(${_name} "nothing changed since" 2 MAJORS)
    # An upgrade onto a keg whose files keep older times, the old keg removed: only the file read, gone, can tell.
    plant_keg("${_root}/Cellar/libngtcp2/keg-2" 3)
    backdate("${_root}/Cellar/libngtcp2/keg-2/lib/libngtcp2_crypto_ossl${_ext}")
    point("${_opt}" "${_root}/Cellar/libngtcp2/keg-2")
    file(REMOVE_RECURSE "${_root}/Cellar/libngtcp2/keg-1")
    build_fixture(${_name} "opt/ moved onto an older keg, the one read removed" 3 "" "QB_HAS_QUIC=TRUE" ${_at_opt})
    build_fixture(${_name} "nothing changed since" 3 "")
    # qb's libssl link moved onto an older file, the one it named removed: the same, on qb's side.
    plant("${_ssl}/lib/libssl.b" 3 3)
    backdate("${_ssl}/lib/libssl.b")
    point("${_ssl}/lib/libssl${_ext}" "${_ssl}/lib/libssl.b")
    file(REMOVE "${_ssl}/lib/libssl.a")
    build_fixture(${_name} "qb's libssl link moved onto an older file, the one read removed" 4 "")
    build_fixture(${_name} "nothing changed since" 4 "")
    # qb's own OpenSSL rewritten onto another major, its libcrypto then its headers: qb's check stops the configure
    # (Huly QB-1190), and keeps stopping until the file is back.
    after_configure(${_name})
    plant("${_ssl}/lib/libcrypto.a" "" 4)
    build_fixture(${_name} "qb's libcrypto rewritten onto OpenSSL 4" FAILS ""
                  OUT "qb's OpenSSL is not one major: .* is a libcrypto of major 4\\.")
    build_fixture(${_name} "built again, nothing done" FAILS "" OUT "qb's OpenSSL is not one major")
    plant("${_ssl}/lib/libcrypto.a" "" 3)
    build_fixture(${_name} "qb's libcrypto back on OpenSSL 3" 5 "")
    build_fixture(${_name} "nothing changed since" 5 "")
    after_configure(${_name})
    file(WRITE "${_ssl}/include/openssl/opensslv.h" "# define OPENSSL_VERSION_STR \"4.0.1\"\n")
    build_fixture(${_name} "qb's opensslv.h rewritten onto OpenSSL 4" FAILS ""
                  OUT "qb's OpenSSL is not one major: OPENSSL_INCLUDE_DIR \\([^)]*\\) holds the headers of OpenSSL 4\\.0\\.1")
    file(WRITE "${_ssl}/include/openssl/opensslv.h" "# define OPENSSL_VERSION_STR \"3.0.1\"\n")
    build_fixture(${_name} "qb's opensslv.h back on OpenSSL 3" 6 "")
    build_fixture(${_name} "nothing changed since" 6 "")
    # qb's libcrypto removed: what its search found is searched again, found nowhere else: the configure stops and names
    # it -- a build directory that had OpenSSL does not go on without it -- until it is back.
    file(REMOVE "${_ssl}/lib/libcrypto${_ext}" "${_ssl}/lib/libcrypto.a")
    build_fixture(${_name} "qb's libcrypto removed" FAILS ""
                  OUT "OPENSSL_CRYPTO_LIBRARY \\(${_root_regex}/qb-openssl/lib/libcrypto[^)]*\\) no longer exists: searched again"
                      "the OpenSSL this build directory found is gone and was found nowhere else -- OPENSSL_CRYPTO_LIBRARY")
    build_fixture(${_name} "built again, nothing done" FAILS ""
                  OUT "the OpenSSL this build directory found is gone and was found nowhere else -- OPENSSL_CRYPTO_LIBRARY")
    plant_openssl("${_ssl}" 3 c)
    build_fixture(${_name} "qb's libcrypto back" 7 "" "OPENSSL=TRUE" "${_crypto_found}")
    build_fixture(${_name} "nothing changed since" 7 "")
    # libngtcp2 removed: every entry its search found is searched again, found nowhere else: the configure stops.
    file(REMOVE_RECURSE "${_root}/Cellar/libngtcp2/keg-2")
    file(REMOVE "${_opt}")
    build_fixture(${_name} "libngtcp2 removed" FAILS ""
                  OUT "NGTCP2_CRYPTO_OSSL_LIBRARY \\(${_root_regex}/opt/homebrew/opt/libngtcp2/lib/[^)]*\\) no longer exists: searched again"
                      "the libngtcp2 this build directory found is gone and was found nowhere else -- NGTCP2_")
    build_fixture(${_name} "built again, nothing done" FAILS ""
                  OUT "the libngtcp2 this build directory found is gone and was found nowhere else -- NGTCP2_")
    plant_keg("${_root}/Cellar/libngtcp2/keg-3" 3)
    point("${_opt}" "${_root}/Cellar/libngtcp2/keg-3")
    build_fixture(${_name} "libngtcp2 back" 8 "" "NGTCP2=TRUE" ${_at_opt})
    build_fixture(${_name} "nothing changed since" 8 "")
endforeach()
# On Windows (Huly QB-1184) the helper's import library and the DLL it names are inputs of the configure too: the DLL
# rebuilt in place onto OpenSSL 4 re-runs it at the next build, and so does an import library that now names another
# DLL, as an update that renames one writes. Elsewhere on a Windows target, with the first generator found; on Windows
# with this build's own, Ninja's, on the planted DLLs.
set(_pe_rebuild FALSE)
if(_pe_tool_args AND _posix AND _generators)
    list(GET _generators 0 _generator)
    use_generator("${_generator}")
    set(_pe_rebuild TRUE)
elseif(_pe_tool_args AND WIN32 AND GENERATOR STREQUAL "Ninja")
    set(_pe_rebuild TRUE)
endif()
function(write_pe dll major) # <dll> rewritten, newer than the build, as a DLL that imports OpenSSL <major>
    if(WIN32)
        get_filename_component(_from "${_planted_${major}}" DIRECTORY)
        file(COPY_FILE "${_from}/../bin/ngtcp2_crypto_ossl-0.dll" "${dll}")
        file(TOUCH "${dll}")
    else()
        file(WRITE "${dll}" "ngtcp2.dll\nlibssl-${major}-x64.dll\nlibcrypto-${major}-x64.dll\n")
    endif()
endfunction()
if(_pe_rebuild)
    set(_name "windows-pe-rebuild")
    set(_root "${WORK_DIR}/${_name}/root")
    plant_pe(${_name} 3 _pe)
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK ${_pe} ${_unread} ${_pe_tool_args}
                      HAS "VERDICT=" "QB_HAS_QUIC=TRUE")
    build_fixture(${_name} "nothing changed" 1 "")
    after_configure(${_name})
    write_pe("${_root}/bin/ngtcp2_crypto_ossl-0.dll" 4)
    build_fixture(${_name} "its DLL rebuilt in place against OpenSSL 4" 2 MAJORS "QB_HAS_QUIC=FALSE")
    build_fixture(${_name} "nothing changed since" 2 MAJORS)
    after_configure(${_name})
    write_pe("${_root}/bin/ngtcp2_crypto_ossl-1.dll" 3)
    file(WRITE "${_pe_LIB}" "!<arch>\n__imp_ngtcp2_crypto_ossl\nngtcp2_crypto_ossl-1.dll\n")
    build_fixture(${_name} "its import library naming another DLL, of OpenSSL 3" 3 "" "QB_HAS_QUIC=TRUE")
    build_fixture(${_name} "nothing changed since" 3 "")
endif()
if(_generators)
    list(GET _generators 0 _generator)
    use_generator("${_generator}")
    # The Cellar shape, as pkg-config gives it: the searches find a versioned keg's own files. An upgrade puts the new
    # version elsewhere and removes the old keg: every entry is searched again and found there.
    set(_name "found-elsewhere")
    set(_root "${WORK_DIR}/${_name}/root")
    escape("${_root}" _root_regex)
    plant_keg("${_root}/Cellar/libngtcp2/keg-1" 3)
    plant_openssl("${_root}/usr/local" 3 a)
    entries(_in_keg "${_root_regex}/Cellar/libngtcp2/keg-1")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DCMAKE_PREFIX_PATH=/Cellar/libngtcp2/keg-1"
                      "-DFIND_OPENSSL=ON"
                      HAS "VERDICT=" ${_in_keg} "OPENSSL_SSL_LIBRARY=${_root_regex}/usr/local/lib/libssl${_ext}")
    build_fixture(${_name} "nothing changed" 1 "")
    plant_keg("${_root}/Cellar/libngtcp2/keg-2" 3)
    point("${_root}/opt/homebrew/opt/libngtcp2" "${_root}/Cellar/libngtcp2/keg-2")
    plant_openssl("${_root}/usr" 3 b)
    file(REMOVE_RECURSE "${_root}/Cellar/libngtcp2/keg-1" "${_root}/usr/local")
    entries(_at_opt "${_root_regex}/opt/homebrew/opt/libngtcp2")
    build_fixture(${_name} "both upgraded elsewhere, the old ones removed" 2 "" "NGTCP2=TRUE" ${_at_opt}
                  "OPENSSL_SSL_LIBRARY=${_root_regex}/usr/lib/libssl${_ext}"
                  "OPENSSL_CRYPTO_LIBRARY=${_root_regex}/usr/lib/libcrypto${_ext}"
                  "OPENSSL_INCLUDE_DIR=${_root_regex}/usr/include"
                  OUT "OPENSSL_SSL_LIBRARY \\([^)]*\\) no longer exists: searched again")
    build_fixture(${_name} "nothing changed since" 2 "")
    # Removed again: the record followed the library to where the upgrade put it, and the stop names that path.
    file(REMOVE_RECURSE "${_root}/usr")
    build_fixture(${_name} "the upgraded OpenSSL removed in turn" FAILS ""
                  OUT "found nowhere else -- OPENSSL_INCLUDE_DIR \\(${_root_regex}/usr/include\\), OPENSSL_SSL_LIBRARY \\(${_root_regex}/usr/lib/libssl")
    plant_openssl("${_root}/usr/local" 3 c)
    build_fixture(${_name} "an OpenSSL back elsewhere" 3 "" "OPENSSL=TRUE"
                  "OPENSSL_SSL_LIBRARY=${_root_regex}/usr/local/lib/libssl${_ext}")
    build_fixture(${_name} "nothing changed since" 3 "")
    # Moved again, but the new place has no libssl: FindOpenSSL still finds OpenSSL (it requires libcrypto and the
    # headers only), and the stop names libssl alone -- not the libcrypto and headers found again.
    file(REMOVE_RECURSE "${_root}/usr/local")
    plant_openssl("${_root}/usr" 3 d)
    file(REMOVE "${_root}/usr/lib/libssl${_ext}" "${_root}/usr/lib/libssl.d")
    build_fixture(${_name} "moved where there is no libssl" FAILS ""
                  OUT "found nowhere else -- OPENSSL_SSL_LIBRARY \\(${_root_regex}/usr/local/lib/libssl"
                  NOTOUT "found nowhere else -- [^:]*OPENSSL_CRYPTO_LIBRARY \\(" "found nowhere else -- [^:]*OPENSSL_INCLUDE_DIR \\(")
    plant_openssl("${_root}/usr" 3 e)
    build_fixture(${_name} "its libssl back" 4 "" "OPENSSL=TRUE" "OPENSSL_SSL_LIBRARY=${_root_regex}/usr/lib/libssl${_ext}")
    build_fixture(${_name} "nothing changed since" 4 "")
    # A search that finds libssl but no libcrypto finds no OpenSSL -- and still records the libssl it found: once
    # libcrypto is there and libssl is removed, the stop names it.
    set(_name "partial-first")
    set(_root "${WORK_DIR}/${_name}/root")
    escape("${_root}" _root_regex)
    plant_openssl("${_root}/usr" 3 a)
    file(REMOVE "${_root}/usr/lib/libcrypto${_ext}" "${_root}/usr/lib/libcrypto.a")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DFIND_OPENSSL=ON"
                      HAS "OPENSSL=FALSE" "OPENSSL_SSL_LIBRARY=${_root_regex}/usr/lib/libssl${_ext}")
    plant_openssl("${_root}/usr" 3 a)
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DFIND_OPENSSL=ON" HAS "OPENSSL=TRUE")
    file(REMOVE "${_root}/usr/lib/libssl${_ext}" "${_root}/usr/lib/libssl.a")
    build_fixture(${_name} "the libssl found first removed" FAILS ""
                  OUT "found nowhere else -- OPENSSL_SSL_LIBRARY \\(${_root_regex}/usr/lib/libssl")
    # An OpenSSL refused for its age (QB-1213) leaves "had" as it was: in a build directory that never had one, the
    # refused one removed is as one never found -- OpenSSL not found, the configure going on without it -- not one lost.
    set(_name "refused-then-removed")
    set(_root "${WORK_DIR}/${_name}/root")
    plant_openssl("${_root}/usr/local" 1 "1.1${_ext}")
    file(WRITE "${_root}/usr/local/include/openssl/opensslv.h"
         "# define OPENSSL_VERSION_NUMBER  0x1010117fL\n# define SHLIB_VERSION_NUMBER \"1.1\"\n")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" FAIL "-DFIND_OPENSSL=ON"
                      MUST "${_older}FindOpenSSL reports OpenSSL 1\\.1\\.1w?, and .*/opensslv\\.h says 1\\.1 \\(")
    file(REMOVE_RECURSE "${_root}/usr/local")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DFIND_OPENSSL=ON"
                      NOT "is gone" "qb needs OpenSSL" HAS "OPENSSL=FALSE")
    # ... and so is one refused for its age whose majors disagree: headers of 1.1 beside OpenSSL 3's libssl.
    set(_name "refused-split-then-removed")
    set(_root "${WORK_DIR}/${_name}/root")
    plant_openssl("${_root}/usr/local" 1 "1.1${_ext}")
    plant("${_root}/usr/local/lib/libssl.1.1${_ext}" 3 3)
    file(WRITE "${_root}/usr/local/include/openssl/opensslv.h"
         "# define OPENSSL_VERSION_NUMBER  0x1010117fL\n# define SHLIB_VERSION_NUMBER \"1.1\"\n")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" FAIL "-DFIND_OPENSSL=ON"
                      MUST "qb needs OpenSSL 3\\.0 or later \\(FindOpenSSL reports OpenSSL 1\\.1\\.1w?, and .*/opensslv\\.h says 1\\.1\\): OPENSSL_INCLUDE_DIR")
    file(REMOVE_RECURSE "${_root}/usr/local")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DFIND_OPENSSL=ON"
                      NOT "is gone" "qb needs OpenSSL" HAS "OPENSSL=FALSE")
    # The command a refusal prints, run as printed on the refused build directory, finds the OpenSSL it points at,
    # read again there: an OpenSSL 3.
    set(_name "posix-remedy")
    set(_root "${WORK_DIR}/${_name}/root")
    escape("${_root}" _root_regex)
    plant_openssl("${_root}/usr/local" 1 "1.1${_ext}")
    file(WRITE "${_root}/usr/local/include/openssl/opensslv.h"
         "# define OPENSSL_VERSION_NUMBER  0x1010117fL\n# define SHLIB_VERSION_NUMBER \"1.1\"\n")
    plant_openssl("${_root}/o3" 3 "3${_ext}")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" FAIL "-DFIND_OPENSSL=ON"
                      MUST "${_older}FindOpenSSL reports OpenSSL 1\\.1\\.1w?, and .*/opensslv\\.h says 1\\.1 \\("
                      LINE " +${_posix_command}")
    printed_command(${_name} /o3 "${WORK_DIR}/${_name}/build" _printed)
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK AS_PRINTED ${_printed} NOT "qb needs OpenSSL" "is gone"
                      HAS "OPENSSL=TRUE" "OPENSSL_INCLUDE_DIR=${_root_regex}/o3/include" "OPENSSL_READ=3\\|3")
    # The same through the search (Huly QB-1262): a BoringSSL-shaped OpenSSL, FindOpenSSL finding no version in its
    # opensslv.h, is refused with the remedy; the command run as printed finds the OpenSSL 3 it points at; and in a build
    # directory that never had one, the refused one removed is as one never found -- "had" left as it was.
    set(_name "boringssl-remedy")
    set(_root "${WORK_DIR}/${_name}/root")
    escape("${_root}" _root_regex)
    plant_openssl("${_root}/usr/local" 1 "1.1${_ext}")
    file(WRITE "${_root}/usr/local/include/openssl/opensslv.h" "${_boring_wrapper}")
    file(WRITE "${_root}/usr/local/include/openssl/crypto.h" "#include <openssl/base.h>\n")
    plant_openssl("${_root}/o3" 3 "3${_ext}")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" FAIL "-DFIND_OPENSSL=ON"
                      MUST "${_unversioned}${_root_regex}/usr/local/include/openssl/${_none}" LINE " +${_posix_command}")
    printed_command(${_name} /o3 "${WORK_DIR}/${_name}/build" _printed)
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK AS_PRINTED ${_printed} NOT "qb needs OpenSSL" "is gone"
                      HAS "OPENSSL=TRUE" "OPENSSL_INCLUDE_DIR=${_root_regex}/o3/include" "OPENSSL_READ=3\\|3")
    set(_name "boringssl-then-removed")
    set(_root "${WORK_DIR}/${_name}/root")
    plant_openssl("${_root}/usr/local" 1 "1.1${_ext}")
    file(WRITE "${_root}/usr/local/include/openssl/opensslv.h" "${_boring_wrapper}")
    file(WRITE "${_root}/usr/local/include/openssl/crypto.h" "#include <openssl/base.h>\n")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" FAIL "-DFIND_OPENSSL=ON" MUST "${_unversioned}")
    file(REMOVE_RECURSE "${_root}/usr/local")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DFIND_OPENSSL=ON"
                      NOT "is gone" "qb needs OpenSSL" HAS "OPENSSL=FALSE")
    # In one that had an OpenSSL 3, an update that removed it for a 1.1 found elsewhere is refused, and the 1.1 removed
    # in turn is still the OpenSSL 3 lost: the configure stops, naming it, rather than going on without TLS.
    set(_name "had-refused-removed")
    set(_root "${WORK_DIR}/${_name}/root")
    escape("${_root}" _root_regex)
    plant_openssl("${_root}/usr/local" 3 a)
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DFIND_OPENSSL=ON"
                      HAS "OPENSSL=TRUE" "OPENSSL_SSL_LIBRARY=${_root_regex}/usr/local/lib/libssl${_ext}")
    file(REMOVE_RECURSE "${_root}/usr/local")
    plant_openssl("${_root}/usr" 1 "1.1${_ext}")
    file(WRITE "${_root}/usr/include/openssl/opensslv.h"
         "# define OPENSSL_VERSION_NUMBER  0x1010117fL\n# define SHLIB_VERSION_NUMBER \"1.1\"\n")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" FAIL "-DFIND_OPENSSL=ON"
                      MUST "${_older}FindOpenSSL reports OpenSSL 1\\.1\\.1w?, and ${_root_regex}/usr/include/openssl/opensslv\\.h says 1\\.1 \\("
                      NOT "is gone")
    file(REMOVE_RECURSE "${_root}/usr")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" FAIL "-DFIND_OPENSSL=ON"
                      MUST "the OpenSSL this build directory found is gone and was found nowhere else -- OPENSSL_"
                      NOT "qb needs OpenSSL")
    # So in a build directory QB-1185's code configured, which recorded what it found and not whether it had an OpenSSL
    # (_QB_HAD_OpenSSL removed stands for one): what it recorded is what it had, and a refusal does not forget it.
    set(_name "recorded-refused-removed")
    set(_root "${WORK_DIR}/${_name}/root")
    plant_openssl("${_root}/usr/local" 3 a)
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DFIND_OPENSSL=ON" HAS "OPENSSL=TRUE")
    file(REMOVE_RECURSE "${_root}/usr/local")
    plant_openssl("${_root}/usr" 1 "1.1${_ext}")
    file(WRITE "${_root}/usr/include/openssl/opensslv.h"
         "# define OPENSSL_VERSION_NUMBER  0x1010117fL\n# define SHLIB_VERSION_NUMBER \"1.1\"\n")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" FAIL "-DFIND_OPENSSL=ON" "-U" "_QB_HAD_OpenSSL"
                      MUST "${_older}FindOpenSSL reports OpenSSL 1\\.1\\.1w?, and .*/opensslv\\.h says 1\\.1 \\(")
    file(REMOVE_RECURSE "${_root}/usr")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" FAIL "-DFIND_OPENSSL=ON"
                      MUST "the OpenSSL this build directory found is gone and was found nowhere else -- OPENSSL_")
    # A package removal that takes OpenSSL's headers from an include directory that stays -- a shared prefix -- leaves
    # OPENSSL_INCLUDE_DIR naming a directory without openssl/ssl.h: searched again too, and found where OpenSSL now is.
    set(_name "shared-include")
    set(_root "${WORK_DIR}/${_name}/root")
    escape("${_root}" _root_regex)
    plant_openssl("${_root}/usr/local" 3 a)
    file(WRITE "${_root}/usr/local/include/other.h" "")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DFIND_OPENSSL=ON" "-DQB_WITH_QUIC=OFF"
                      HAS "OPENSSL=TRUE" "OPENSSL_INCLUDE_DIR=${_root_regex}/usr/local/include")
    file(REMOVE_RECURSE "${_root}/usr/local/include/openssl")
    file(REMOVE "${_root}/usr/local/lib/libssl${_ext}" "${_root}/usr/local/lib/libssl.a"
         "${_root}/usr/local/lib/libcrypto${_ext}" "${_root}/usr/local/lib/libcrypto.a")
    plant_openssl("${_root}/usr" 3 b)
    build_fixture(${_name} "OpenSSL removed from the shared prefix, installed elsewhere" 2 "" "OPENSSL=TRUE"
                  "OPENSSL_INCLUDE_DIR=${_root_regex}/usr/include"
                  "OPENSSL_SSL_LIBRARY=${_root_regex}/usr/lib/libssl${_ext}"
                  OUT "OPENSSL_INCLUDE_DIR \\(${_root_regex}/usr/local/include\\) no longer holds openssl/ssl\\.h: searched again")
    build_fixture(${_name} "nothing changed since" 2 "")
    # Headers of an OpenSSL this build directory never had a library for -- strays in a shared prefix -- are searched
    # again once removed, and stop nothing (Huly QB-1192).
    set(_name "never-had")
    set(_root "${WORK_DIR}/${_name}/root")
    escape("${_root}" _root_regex)
    file(WRITE "${_root}/usr/local/include/openssl/ssl.h" "")
    file(WRITE "${_root}/usr/local/include/openssl/opensslv.h" "# define OPENSSL_VERSION_STR \"3.0.0\"\n")
    file(WRITE "${_root}/usr/local/include/other.h" "")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DFIND_OPENSSL=ON" "-DQB_WITH_QUIC=OFF"
                      HAS "OPENSSL=FALSE" "OPENSSL_INCLUDE_DIR=${_root_regex}/usr/local/include")
    file(REMOVE_RECURSE "${_root}/usr/local/include/openssl")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DFIND_OPENSSL=ON" "-DQB_WITH_QUIC=OFF"
                      MUST "OPENSSL_INCLUDE_DIR \\(${_root_regex}/usr/local/include\\) no longer holds openssl/ssl\\.h: searched again"
                      NOT "is gone" HAS "OPENSSL=FALSE")
    # An OpenSSL whose headers are an Apple framework: find_path() gives the framework, whose headers are under
    # Headers -- recorded and searched again like any other.
    if(APPLE)
        set(_name "framework-include")
        set(_root "${WORK_DIR}/${_name}/root")
        escape("${_root}" _root_regex)
        set(_framework "${_root_regex}/Library/Frameworks/openssl\\.framework")
        plant_openssl("${_root}/usr/local" 3 a)
        file(MAKE_DIRECTORY "${_root}/Library/Frameworks/openssl.framework")
        file(RENAME "${_root}/usr/local/include/openssl" "${_root}/Library/Frameworks/openssl.framework/Headers")
        configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DFIND_OPENSSL=ON" "-DQB_WITH_QUIC=OFF"
                          HAS "OPENSSL=TRUE" "OPENSSL_INCLUDE_DIR=${_framework}")
        configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DFIND_OPENSSL=ON" NOT "kept as given"
                          HAS "OPENSSL=TRUE")
        file(REMOVE_RECURSE "${_root}/Library/Frameworks/openssl.framework")
        configure_fixture(${_name} "${WORK_DIR}/${_name}/build" FAIL "-DFIND_OPENSSL=ON"
                          MUST "OPENSSL_INCLUDE_DIR \\(${_framework}\\) no longer exists: searched again"
                               "the OpenSSL this build directory found is gone and was found nowhere else -- OPENSSL_")
        # The same for libngtcp2's headers as a framework.
        set(_name "framework-include-ngtcp2")
        set(_root "${WORK_DIR}/${_name}/root")
        escape("${_root}" _root_regex)
        set(_framework "${_root_regex}/Library/Frameworks/ngtcp2\\.framework")
        plant_keg("${_root}/usr/local" 3)
        plant_openssl("${_root}/qb-openssl" 3 a)
        file(MAKE_DIRECTORY "${_root}/Library/Frameworks/ngtcp2.framework")
        file(RENAME "${_root}/usr/local/include/ngtcp2" "${_root}/Library/Frameworks/ngtcp2.framework/Headers")
        configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DOPENSSL_ROOT_DIR=/qb-openssl"
                          HAS "NGTCP2=TRUE" "NGTCP2_INCLUDE_DIR=${_framework}")
        configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK NOT "kept as given" HAS "NGTCP2=TRUE")
        file(REMOVE_RECURSE "${_root}/Library/Frameworks/ngtcp2.framework")
        configure_fixture(${_name} "${WORK_DIR}/${_name}/build" FAIL
                          MUST "NGTCP2_INCLUDE_DIR \\(${_framework}\\) no longer exists: searched again"
                               "the libngtcp2 this build directory found is gone and was found nowhere else -- NGTCP2_")
    endif()
    # A build directory QB-1185's code configured recorded the libraries its search found, not that it had OpenSSL: its
    # records stand in for that, and its OpenSSL lost still stops the configure.
    set(_name "recorded-before")
    set(_root "${WORK_DIR}/${_name}/root")
    plant_openssl("${_root}/usr/local" 3 a)
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DFIND_OPENSSL=ON" "-DQB_WITH_QUIC=OFF" HAS "OPENSSL=TRUE")
    file(REMOVE_RECURSE "${_root}/usr/local")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" FAIL "-DFIND_OPENSSL=ON" "-U" "_QB_HAD_OpenSSL"
                      MUST "the OpenSSL this build directory found is gone and was found nowhere else")
    # Libraries of an OpenSSL this build directory never found -- no headers beside them -- are recorded too, and their
    # removal stops nothing, however many configures saw them; nor does an OpenSSL it had once its search is turned off.
    set(_name "openssl-never-found")
    set(_root "${WORK_DIR}/${_name}/root")
    escape("${_root}" _root_regex)
    plant_openssl("${_root}/usr/local" 3 a)
    file(REMOVE_RECURSE "${_root}/usr/local/include")
    foreach(_time 1 2)
        configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DFIND_OPENSSL=ON" "-DQB_WITH_QUIC=OFF"
                          HAS "OPENSSL=FALSE" "OPENSSL_SSL_LIBRARY=${_root_regex}/usr/local/lib/libssl${_ext}")
    endforeach()
    file(REMOVE_RECURSE "${_root}/usr/local")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DFIND_OPENSSL=ON" "-DQB_WITH_QUIC=OFF"
                      MUST "OPENSSL_SSL_LIBRARY \\(${_root_regex}/usr/local/lib/libssl[^)]*\\) no longer exists: searched again"
                      NOT "is gone" HAS "OPENSSL=FALSE")
    plant_openssl("${_root}/usr/local" 3 b)
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DFIND_OPENSSL=ON" "-DQB_WITH_QUIC=OFF" HAS "OPENSSL=TRUE")
    file(REMOVE_RECURSE "${_root}/usr/local")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" FAIL "-DFIND_OPENSSL=ON" "-DQB_WITH_QUIC=OFF"
                      MUST "the OpenSSL this build directory found is gone")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DFIND_OPENSSL=ON" "-DQB_WITH_QUIC=OFF"
                      "-DCMAKE_DISABLE_FIND_PACKAGE_OpenSSL=ON" NOT "is gone" HAS "OPENSSL=") # nothing searched
    # Turned off by the configure that sees the loss: nothing is searched again, nor said.
    plant_openssl("${_root}/usr/local" 3 c)
    configure_fixture(${_name} "${WORK_DIR}/${_name}/at-once" OK "-DFIND_OPENSSL=ON" "-DQB_WITH_QUIC=OFF"
                      HAS "OPENSSL=TRUE")
    file(REMOVE_RECURSE "${_root}/usr/local")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/at-once" OK "-DCMAKE_DISABLE_FIND_PACKAGE_OpenSSL=ON"
                      NOT "is gone" "searched again" HAS "OPENSSL=")
    # The same for libngtcp2 (Huly QB-1192): its headers and core library without its crypto helper are no libngtcp2,
    # and their removal stops nothing; a build directory its earlier search configured had it when every entry finding
    # it needs was recorded or set.
    set(_name "ngtcp2-never-found")
    set(_root "${WORK_DIR}/${_name}/root")
    escape("${_root}" _root_regex)
    plant_keg("${_root}/usr/local" 3)
    file(REMOVE "${_root}/usr/local/lib/libngtcp2_crypto_ossl${_ext}")
    plant_openssl("${_root}/qb-openssl" 3 a)
    foreach(_time 1 2)
        configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DOPENSSL_ROOT_DIR=/qb-openssl"
                          HAS "NGTCP2=FALSE" "NGTCP2_LIBRARY=${_root_regex}/usr/local/lib/libngtcp2${_ext}")
    endforeach()
    file(REMOVE_RECURSE "${_root}/usr/local")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DOPENSSL_ROOT_DIR=/qb-openssl"
                      MUST "NGTCP2_LIBRARY \\(${_root_regex}/usr/local/lib/libngtcp2[^)]*\\) no longer exists: searched again"
                      NOT "is gone" HAS "NGTCP2=FALSE" "NGTCP2_VANISHED=")
    plant_keg("${_root}/usr/local" 3)
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DOPENSSL_ROOT_DIR=/qb-openssl" HAS "NGTCP2=TRUE")
    file(REMOVE_RECURSE "${_root}/usr/local")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" FAIL "-DOPENSSL_ROOT_DIR=/qb-openssl" "-U" "_NGTCP2_HAD"
                      "-U" "_QB_HAD_QUIC"
                      MUST "the libngtcp2 this build directory found is gone and was found nowhere else -- NGTCP2_")
    # A build directory the earlier searches configured recorded what they found, not that they found a package: it
    # had an OpenSSL when its headers and libcrypto were each recorded or set, a libngtcp2 when its five entries were --
    # libraries without the rest never counted (_QB_HAD_OpenSSL and _NGTCP2_HAD removed stand for such a directory).
    set(_name "partial-recorded-before")
    set(_root "${WORK_DIR}/${_name}/root")
    plant_openssl("${_root}/usr/local" 3 a)
    file(REMOVE_RECURSE "${_root}/usr/local/include")
    plant_keg("${_root}/usr/local" 3)
    file(REMOVE "${_root}/usr/local/lib/libngtcp2_crypto_ossl${_ext}")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DFIND_OPENSSL=ON" HAS "OPENSSL=FALSE" "NGTCP2=FALSE")
    file(REMOVE_RECURSE "${_root}/usr/local")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DFIND_OPENSSL=ON"
                      "-U" "_QB_HAD_OpenSSL" "-U" "_NGTCP2_HAD"
                      MUST "OPENSSL_SSL_LIBRARY \\([^)]*\\) no longer exists: searched again"
                           "NGTCP2_LIBRARY \\([^)]*\\) no longer exists: searched again"
                      NOT "is gone" HAS "OPENSSL=FALSE" "NGTCP2=FALSE" "NGTCP2_VANISHED=")
    # ... headers and libssl without libcrypto never were an OpenSSL either (FindOpenSSL requires libcrypto):
    set(_name "no-libcrypto-recorded-before")
    set(_root "${WORK_DIR}/${_name}/root")
    plant_openssl("${_root}/usr/local" 3 a)
    file(REMOVE "${_root}/usr/local/lib/libcrypto${_ext}" "${_root}/usr/local/lib/libcrypto.a")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DFIND_OPENSSL=ON" "-DQB_WITH_QUIC=OFF"
                      HAS "OPENSSL=FALSE" "OPENSSL_SSL_LIBRARY=.*/usr/local/lib/libssl.*")
    file(REMOVE "${_root}/usr/local/lib/libssl${_ext}" "${_root}/usr/local/lib/libssl.a")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DFIND_OPENSSL=ON" "-U" "_QB_HAD_OpenSSL"
                      MUST "OPENSSL_SSL_LIBRARY \\([^)]*\\) no longer exists: searched again" NOT "is gone"
                      HAS "OPENSSL=FALSE")
    # ... and an include directory set by hand, never recorded, counts as there: the libraries the search found, lost,
    # still stop such a directory.
    set(_name "hand-include-recorded-before")
    set(_root "${WORK_DIR}/${_name}/root")
    plant_openssl("${_root}/usr/local" 3 a)
    configure_fixture(${_name} "${WORK_DIR}/${_name}/openssl" OK "-DFIND_OPENSSL=ON" "-DQB_WITH_QUIC=OFF"
                      "-DOPENSSL_INCLUDE_DIR=${_root}/usr/local/include" HAS "OPENSSL=TRUE")
    plant_keg("${_root}/Cellar/libngtcp2/keg-1" 3)
    plant_openssl("${_root}/qb-openssl" 3 b)
    configure_fixture(${_name} "${WORK_DIR}/${_name}/ngtcp2" OK "-DOPENSSL_ROOT_DIR=/qb-openssl"
                      "-DCMAKE_PREFIX_PATH=/Cellar/libngtcp2/keg-1"
                      "-DNGTCP2_INCLUDE_DIR=${_root}/Cellar/libngtcp2/keg-1/include" HAS "NGTCP2=TRUE")
    file(REMOVE "${_root}/usr/local/lib/libssl${_ext}" "${_root}/usr/local/lib/libssl.a"
         "${_root}/usr/local/lib/libcrypto${_ext}" "${_root}/usr/local/lib/libcrypto.a"
         "${_root}/Cellar/libngtcp2/keg-1/lib/libngtcp2${_ext}"
         "${_root}/Cellar/libngtcp2/keg-1/lib/libngtcp2_crypto_ossl${_ext}")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/openssl" FAIL "-DFIND_OPENSSL=ON" "-U" "_QB_HAD_OpenSSL"
                      MUST "the OpenSSL this build directory found is gone and was found nowhere else")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/ngtcp2" FAIL "-U" "_NGTCP2_HAD"
                      MUST "the libngtcp2 this build directory found is gone and was found nowhere else -- NGTCP2_")
    # An include directory set by hand without its header is kept as given, and said once though the module runs twice.
    set(_name "ngtcp2-hand-include-twice")
    set(_root "${WORK_DIR}/${_name}/root")
    plant_keg("${_root}/usr/local" 3)
    plant_openssl("${_root}/qb-openssl" 3 a)
    file(MAKE_DIRECTORY "${_root}/hand")
    set(_said "NGTCP2_CRYPTO_INCLUDE_DIR \\([^)]*/hand\\) does not hold ngtcp2/ngtcp2_crypto\\.h")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DOPENSSL_ROOT_DIR=/qb-openssl" "-DFIND_NGTCP2_TWICE=ON"
                      "-DNGTCP2_CRYPTO_INCLUDE_DIR=${_root}/hand" MUST "${_said}" NOT "${_said}.*${_said}")
    # libngtcp2's core library is an input of the configure as well: removed alone, the next build re-runs it.
    set(_name "ngtcp2-core-removed")
    set(_root "${WORK_DIR}/${_name}/root")
    escape("${_root}" _root_regex)
    plant_keg("${_root}/usr/local" 3)
    plant_openssl("${_root}/qb-openssl" 3 a)
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DOPENSSL_ROOT_DIR=/qb-openssl" HAS "NGTCP2=TRUE")
    build_fixture(${_name} "nothing changed" 1 "")
    file(REMOVE "${_root}/usr/local/lib/libngtcp2${_ext}")
    build_fixture(${_name} "libngtcp2's core library removed" FAILS ""
                  OUT "NGTCP2_LIBRARY \\(${_root_regex}/usr/local/lib/libngtcp2[^)]*\\) no longer exists: searched again")
    # ... and not when set by hand: a library a parent project or a user names is kept as given, and its rebuilds re-run
    # nothing.
    set(_name "ngtcp2-hand-library")
    set(_root "${WORK_DIR}/${_name}/root")
    plant_keg("${_root}/usr/local" 3)
    plant_openssl("${_root}/qb-openssl" 3 a)
    file(WRITE "${_root}/hand/libngtcp2${_ext}" "")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DOPENSSL_ROOT_DIR=/qb-openssl"
                      "-DNGTCP2_LIBRARY=${_root}/hand/libngtcp2${_ext}" HAS "NGTCP2=TRUE")
    build_fixture(${_name} "nothing changed" 1 "")
    after_configure(${_name})
    file(WRITE "${_root}/hand/libngtcp2${_ext}" "rebuilt")
    build_fixture(${_name} "the library set by hand rebuilt" 1 "")
    # A libngtcp2 QUIC was off for -- it links another OpenSSL major than qb's -- is no loss once removed: the build
    # never linked it. FindNgtcp2 still reports it lost (its own record), as a consumer of an installed qb reads it.
    set(_name "majors-then-gone")
    set(_root "${WORK_DIR}/${_name}/root")
    plant_keg("${_root}/usr/local" 4)
    plant_openssl("${_root}/qb-openssl" 3 a)
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DOPENSSL_ROOT_DIR=/qb-openssl"
                      HAS "VERDICT=MAJORS" "QB_HAS_QUIC=FALSE")
    file(REMOVE_RECURSE "${_root}/usr/local")
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK NOT "is gone"
                      HAS "NGTCP2=FALSE" "QB_HAS_QUIC=FALSE" "NGTCP2_VANISHED=NGTCP2_[^\n]+")
    # A package removal that takes libngtcp2's header from an include directory that stays -- a shared prefix -- leaves
    # its include entry naming a directory without it: searched again, and found nowhere else, the libngtcp2 this build
    # directory had is gone, until it is found elsewhere. ngtcp2.h alone: each include entry's header is an input.
    set(_name "ngtcp2-shared-include")
    set(_root "${WORK_DIR}/${_name}/root")
    escape("${_root}" _root_regex)
    plant_keg("${_root}/usr/local" 3)
    file(WRITE "${_root}/usr/local/include/other.h" "")
    plant_openssl("${_root}/qb-openssl" 3 a)
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DOPENSSL_ROOT_DIR=/qb-openssl"
                      HAS "NGTCP2=TRUE" "NGTCP2_INCLUDE_DIR=${_root_regex}/usr/local/include")
    file(REMOVE "${_root}/usr/local/include/ngtcp2/ngtcp2.h")
    # The header is an input of the configure: the next build re-runs it, which searches the header's directory again.
    build_fixture(${_name} "libngtcp2's headers removed from the shared prefix" FAILS ""
                  OUT "NGTCP2_INCLUDE_DIR \\(${_root_regex}/usr/local/include\\) no longer holds ngtcp2/ngtcp2\\.h: searched again"
                      "found nowhere else -- NGTCP2_INCLUDE_DIR \\(${_root_regex}/usr/local/include\\)")
    plant_keg("${_root}/usr" 3)
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DOPENSSL_ROOT_DIR=/qb-openssl"
                      HAS "NGTCP2=TRUE" "NGTCP2_INCLUDE_DIR=${_root_regex}/usr/include")
    # An upgrade that leaves libngtcp2 without its crypto helper: the entries found again are not named as gone.
    set(_name "partial-upgrade")
    set(_root "${WORK_DIR}/${_name}/root")
    escape("${_root}" _root_regex)
    plant_keg("${_root}/Cellar/libngtcp2/keg-1" 3)
    plant("${_root}/lib/libssl" 3 3)
    plant("${_root}/lib/libcrypto" "" 3)
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DCMAKE_PREFIX_PATH=/Cellar/libngtcp2/keg-1"
                      "-DOPENSSL_SSL_LIBRARY=${_root}/lib/libssl" "-DOPENSSL_CRYPTO_LIBRARY=${_root}/lib/libcrypto"
                      "-DOPENSSL_VERSION=3.5.9" HAS "NGTCP2=TRUE")
    build_fixture(${_name} "nothing changed" 1 "")
    plant_keg("${_root}/Cellar/libngtcp2/keg-2" 3)
    file(REMOVE "${_root}/Cellar/libngtcp2/keg-2/lib/libngtcp2_crypto_ossl${_ext}")
    point("${_root}/opt/homebrew/opt/libngtcp2" "${_root}/Cellar/libngtcp2/keg-2")
    file(REMOVE_RECURSE "${_root}/Cellar/libngtcp2/keg-1")
    build_fixture(${_name} "upgraded without its crypto helper, the old keg removed" FAILS ""
                  OUT "found nowhere else -- NGTCP2_CRYPTO_OSSL_LIBRARY \\(${_root_regex}/Cellar/libngtcp2/keg-1/"
                  NOTOUT "found nowhere else -- [^:]*NGTCP2_LIBRARY \\(" "found nowhere else -- [^:]*NGTCP2_INCLUDE_DIR \\(")
    # A path set by hand -- as a superbuild names a library it builds, then removes with its own clean -- is never
    # searched again: the configure re-runs, keeps it, says how to search again, and the next build re-runs nothing.
    set(_name "set-by-hand")
    set(_root "${WORK_DIR}/${_name}/root")
    escape("${_root}" _root_regex)
    plant_keg("${_root}/Cellar/libngtcp2/keg-1" 3)
    point("${_root}/opt/homebrew/opt/libngtcp2" "${_root}/Cellar/libngtcp2/keg-1")
    plant_openssl("${_root}/qb-openssl" 3 a)
    plant("${_root}/hand/helper" 3 3)
    plant("${_root}/hand/libssl" 3 3)
    plant("${_root}/hand/libcrypto" "" 3)
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DOPENSSL_ROOT_DIR=/qb-openssl"
                      "-DNGTCP2_CRYPTO_OSSL_LIBRARY=${_root}/hand/helper" "-DOPENSSL_SSL_LIBRARY=${_root}/hand/libssl"
                      "-DOPENSSL_CRYPTO_LIBRARY=${_root}/hand/libcrypto"
                      HAS "VERDICT=")
    file(REMOVE_RECURSE "${_root}/hand")
    build_fixture(${_name} "the libraries set by hand removed" 2 "" "NGTCP2=TRUE"
                  "NGTCP2_CRYPTO_OSSL_LIBRARY=${_root_regex}/hand/helper" "OPENSSL_SSL_LIBRARY=${_root_regex}/hand/libssl"
                  "OPENSSL_CRYPTO_LIBRARY=${_root_regex}/hand/libcrypto"
                  OUT "OPENSSL_CRYPTO_LIBRARY \\(${_root_regex}/hand/libcrypto\\) does not exist; this build directory's search did not find it .*: kept as given"
                      "OPENSSL_SSL_LIBRARY \\(${_root_regex}/hand/libssl\\) does not exist; this build directory's search did not find it .*: kept as given"
                      "NGTCP2_CRYPTO_OSSL_LIBRARY \\(${_root_regex}/hand/helper\\) does not exist; this build directory's search did not find it .*: kept as given")
    build_fixture(${_name} "nothing changed since" 2 "")
    # qb's OpenSSL is an input of the configure with no libngtcp2 at all.
    set(_name "openssl-only")
    set(_root "${WORK_DIR}/${_name}/root")
    set(_ssl "${_root}/qb-openssl")
    plant_openssl("${_ssl}" 3 a)
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DOPENSSL_ROOT_DIR=/qb-openssl"
                      HAS "NGTCP2=FALSE" "OPENSSL=TRUE" "COMPARED=FALSE")
    build_fixture(${_name} "nothing changed" 1 "")
    after_configure(${_name})
    file(WRITE "${_ssl}/include/openssl/opensslv.h" "# define OPENSSL_VERSION_STR \"3.0.1\"\n")
    build_fixture(${_name} "opensslv.h rewritten" 2 "")
    plant("${_ssl}/lib/libssl.b" 3 3)
    backdate("${_ssl}/lib/libssl.b")
    point("${_ssl}/lib/libssl${_ext}" "${_ssl}/lib/libssl.b")
    file(REMOVE "${_ssl}/lib/libssl.a")
    build_fixture(${_name} "the libssl link moved onto an older file, the one read removed" 3 "")
    build_fixture(${_name} "nothing changed since" 3 "")
    # An entry set to NOTFOUND by hand, its recorded file still there, and a search narrowed to nowhere: nothing this
    # build directory had is gone, so nothing stops -- OpenSSL is not found.
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK
                      "-DOPENSSL_CRYPTO_LIBRARY=OPENSSL_CRYPTO_LIBRARY-NOTFOUND" "-DOPENSSL_ROOT_DIR=/nowhere"
                      NOT "is gone" HAS "OPENSSL=FALSE")
    # The searches take hints from pkg-config, whose answer FindPkgConfig keeps cached: a keg reachable through
    # pkg-config alone is found again only if the search asks it again (planted .pc files, PKG_CONFIG_LIBDIR naming
    # them alone) -- OpenSSL's and libngtcp2's.
    find_program(_pkg_config NAMES pkg-config pkgconf)
    if(_pkg_config)
        set(_name "pkg-config")
        set(_root "${WORK_DIR}/${_name}/root")
        escape("${_root}" _root_regex)
        function(plant_pc name keg libs) # <name>.pc naming <keg>, as the search sees it under the root
            file(WRITE "${_root}/pc/${name}.pc"
                 "prefix=${keg}\nlibdir=\${prefix}/lib\nincludedir=\${prefix}/include\nName: ${name}\n"
                 "Description: planted\nVersion: 3.0.0\nLibs: -L\${libdir} ${libs}\nCflags: -I\${includedir}\n")
        endfunction()
        function(plant_kegs suffix) # an OpenSSL and a libngtcp2 that pkg-config alone names
            plant_keg("${_root}/kegs/ngtcp2-${suffix}" 3)
            plant_openssl("${_root}/kegs/openssl-${suffix}" 3 ${suffix})
            plant_pc(openssl /kegs/openssl-${suffix} "-lssl -lcrypto")
            plant_pc(libngtcp2 /kegs/ngtcp2-${suffix} "-lngtcp2")
            plant_pc(libngtcp2_crypto_ossl /kegs/ngtcp2-${suffix} "-lngtcp2_crypto_ossl")
        endfunction()
        plant_kegs(a)
        # A prefix the environment names, as the GitHub macOS runner's CMAKE_PREFIX_PATH names Homebrew's OpenSSL and
        # libngtcp2: its pkg-config files name kegs outside the root, so a search that heeded them would find nothing.
        set(_decoy "${WORK_DIR}/${_name}/decoy")
        foreach(_pc IN ITEMS openssl libngtcp2 libngtcp2_crypto_ossl)
            file(WRITE "${_decoy}/lib/pkgconfig/${_pc}.pc"
                 "prefix=/decoy\nlibdir=\${prefix}/lib\nincludedir=\${prefix}/include\nName: ${_pc}\n"
                 "Description: decoy\nVersion: 3.0.0\nLibs: -L\${libdir}\nCflags: -I\${includedir}\n")
        endforeach()
        set(_env "PKG_CONFIG_LIBDIR=${_root}/pc" "PKG_CONFIG_PATH=" "PKG_CONFIG_SYSROOT_DIR="
                 "CMAKE_PREFIX_PATH=${_decoy}")
        configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DFIND_OPENSSL=ON" "-DUSE_PKG_CONFIG=ON"
                          "-DPKG_CONFIG_EXECUTABLE=${_pkg_config}"
                          HAS "OPENSSL=TRUE" "NGTCP2=TRUE"
                              "OPENSSL_SSL_LIBRARY=${_root_regex}/kegs/openssl-a/lib/libssl${_ext}"
                              "NGTCP2_CRYPTO_OSSL_LIBRARY=${_root_regex}/kegs/ngtcp2-a/lib/libngtcp2_crypto_ossl${_ext}")
        build_fixture(${_name} "nothing changed" 1 "")
        plant_kegs(b)
        file(REMOVE_RECURSE "${_root}/kegs/openssl-a" "${_root}/kegs/ngtcp2-a")
        entries(_at_b "${_root_regex}/kegs/ngtcp2-b")
        build_fixture(${_name} "upgrades pkg-config alone names, the old kegs removed" 2 "" "OPENSSL=TRUE" "NGTCP2=TRUE"
                      "OPENSSL_SSL_LIBRARY=${_root_regex}/kegs/openssl-b/lib/libssl${_ext}"
                      "OPENSSL_CRYPTO_LIBRARY=${_root_regex}/kegs/openssl-b/lib/libcrypto${_ext}" ${_at_b})
        build_fixture(${_name} "nothing changed since" 2 "")
        set(_env "")
    else()
        message(STATUS "quic-openssl-verdict: no pkg-config on this host: the pkg-config case is skipped")
    endif()
endif()
if(APPLE AND _generators)
    # The Cellar shape on macOS: the search finds the keg's own file, whose install name -- what a binary records and
    # dyld loads -- is the opt/ link. An upgrade that keeps the old keg moves only that link.
    list(GET _generators 0 _generator)
    use_generator("${_generator}")
    set(_name "install-name")
    set(_root "${WORK_DIR}/${_name}/root")
    set(_opt "${_root}/opt/homebrew/opt/libngtcp2")
    foreach(_keg 1 2 3)
        file(MAKE_DIRECTORY "${_root}/Cellar/libngtcp2/keg-${_keg}/lib")
        file(WRITE "${_root}/Cellar/libngtcp2/keg-${_keg}/lib/libngtcp2_crypto_ossl${_ext}.id"
             "${_opt}/lib/libngtcp2_crypto_ossl${_ext}\n")
    endforeach()
    plant_keg("${_root}/Cellar/libngtcp2/keg-1" 3)
    point("${_opt}" "${_root}/Cellar/libngtcp2/keg-1")
    plant("${_root}/lib/libssl" 3 3)
    plant("${_root}/lib/libcrypto" "" 3)
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DCMAKE_PREFIX_PATH=/Cellar/libngtcp2/keg-1"
                      "-DOPENSSL_SSL_LIBRARY=${_root}/lib/libssl" "-DOPENSSL_CRYPTO_LIBRARY=${_root}/lib/libcrypto"
                      "-DOPENSSL_VERSION=3.5.9"
                      HAS "VERDICT=" "NGTCP2_CRYPTO_OSSL_LIBRARY=.*/Cellar/libngtcp2/keg-1/lib/.*")
    build_fixture(${_name} "nothing changed" 1 "")
    after_configure(${_name})
    plant_keg("${_root}/Cellar/libngtcp2/keg-2" 4)
    point("${_opt}" "${_root}/Cellar/libngtcp2/keg-2")
    build_fixture(${_name} "opt/ moved onto a new keg, the old one kept" 2 MAJORS)
    build_fixture(${_name} "nothing changed since" 2 MAJORS)
    plant_keg("${_root}/Cellar/libngtcp2/keg-3" 3)
    backdate("${_root}/Cellar/libngtcp2/keg-3/lib/libngtcp2_crypto_ossl${_ext}")
    point("${_opt}" "${_root}/Cellar/libngtcp2/keg-3")
    file(REMOVE_RECURSE "${_root}/Cellar/libngtcp2/keg-2")
    build_fixture(${_name} "opt/ moved onto an older keg, the one it named removed" 3 "")
    build_fixture(${_name} "nothing changed since" 3 "")
    # qb's own libssl in that shape, no libngtcp2: its check reads the install name the Cellar file records, and that
    # link moved onto a keg of another major re-runs the configure through the check's own inputs, which stops it.
    set(_name "install-name-openssl")
    set(_root "${WORK_DIR}/${_name}/root")
    set(_opt "${_root}/opt/openssl")
    foreach(_keg 1 2 3 4)
        file(MAKE_DIRECTORY "${_root}/Cellar/openssl/keg-${_keg}/lib")
        file(WRITE "${_root}/Cellar/openssl/keg-${_keg}/lib/libssl.dylib.id" "${_opt}/lib/libssl.dylib\n")
    endforeach()
    plant("${_root}/Cellar/openssl/keg-1/lib/libssl.dylib" 3 3)
    point("${_opt}" "${_root}/Cellar/openssl/keg-1")
    plant("${_root}/lib/libcrypto" "" 3)
    configure_fixture(${_name} "${WORK_DIR}/${_name}/build" OK "-DQB_WITH_QUIC=OFF"
                      "-DOPENSSL_SSL_LIBRARY=${_root}/Cellar/openssl/keg-1/lib/libssl.dylib"
                      "-DOPENSSL_CRYPTO_LIBRARY=${_root}/lib/libcrypto" "-DOPENSSL_VERSION=3.5.9"
                      "-DOPENSSL_INCLUDE_DIR=${_root}/include"
                      HAS "OPENSSL_COMPARED=TRUE" "OPENSSL_READ=3\\|3")
    build_fixture(${_name} "nothing changed" 1 "")
    after_configure(${_name})
    plant("${_root}/Cellar/openssl/keg-2/lib/libssl.dylib" 4 4)
    point("${_opt}" "${_root}/Cellar/openssl/keg-2")
    build_fixture(${_name} "opt/ moved onto a keg of OpenSSL 4, the old one kept" FAILS ""
                  OUT "OPENSSL_SSL_LIBRARY \\([^)]*/keg-1/lib/libssl\\.dylib\\) is a libssl of major 4")
    plant("${_root}/Cellar/openssl/keg-3/lib/libssl.dylib" 3 3)
    point("${_opt}" "${_root}/Cellar/openssl/keg-3")
    build_fixture(${_name} "opt/ moved onto a keg of OpenSSL 3" 2 "" "OPENSSL_READ=3\\|3")
    build_fixture(${_name} "nothing changed since" 2 "")
    # Onto a keg whose files keep older times, the one the link named removed: only the file read, gone, can tell.
    plant("${_root}/Cellar/openssl/keg-4/lib/libssl.dylib" 3 3)
    backdate("${_root}/Cellar/openssl/keg-4/lib/libssl.dylib")
    point("${_opt}" "${_root}/Cellar/openssl/keg-4")
    file(REMOVE_RECURSE "${_root}/Cellar/openssl/keg-3")
    build_fixture(${_name} "opt/ moved onto an older keg, the one it named removed" 3 "" "OPENSSL_READ=3\\|3")
    build_fixture(${_name} "nothing changed since" 3 "")
endif()
if(_failures)
    message(FATAL_ERROR "quic-openssl-verdict: ${_builds} builds, wrong ones:${_failures}")
endif()
string(REPLACE ";" ", " _generators_shown "${_generators}")
if(NOT _generators AND _pe_rebuild)
    set(_generators_shown "${GENERATOR}, the Windows case only")
elseif(NOT _generators)
    set(_generators_shown "none: nothing is read on this host")
endif()
message(STATUS "quic-openssl-verdict: ${_cases} configures and ${_builds} builds right (rebuilt with: "
               "${_generators_shown})")
