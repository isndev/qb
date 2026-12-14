/**
 * @file qb/tests/io/system/tls/tls-module-unload.cpp
 * @brief A module that carries qb-io, loaded with dlopen() and closed again: OpenSSL keeps nothing of it (Huly QB-1284).
 *
 * qb-io registered a handler with OpenSSL's `OPENSSL_atexit()` where it initialized OpenSSL (OpenSSL 3). A module that
 * carries qb-io registers it when it is loaded. Where OpenSSL pins the handler's module (macOS, OpenSSL 3.5: measured,
 * the module stays loaded after its dlclose()), that module can never be unloaded; where it does not, the module is
 * unloaded and OpenSSL's exit handler later calls a function that is no longer mapped. qb-io registers nothing with
 * OpenSSL now: it asks `OPENSSL_init_crypto()` whether OpenSSL's strings are there.
 *
 * The case, in a child: the module is loaded, a "qb.ssl" message read through its own copy of qb-io, the module closed,
 * whether its image is still mapped read (`dlopen(RTLD_NOLOAD)`) and said, then `std::exit(0)` -- OpenSSL's exit handler
 * runs there. The verdict: the child exits 0 (a handler left in a module that is gone would crash it). Where the image
 * stayed mapped, nothing of it could dangle and the exit proves nothing: the entry says by name that its precondition
 * does not hold. macOS keeps loaded any image that holds thread-local variables (dyld; measured: a module with one
 * `thread_local` and nothing else stays), qb-io holds some.
 *
 * Measured on the CI rows (OpenSSL 3.0.13): built with clang on Linux the module is unmapped and the case runs -- with
 * a handler registered with OpenSSL again, the child died at exit (SIGSEGV in OpenSSL's exit handler); without it, exit
 * 0. Built with g++ on Linux the loader keeps the module: g++ marks a template's static data, an inline function's
 * static local and an inline variable STB_GNU_UNIQUE, and glibc never unloads an image holding one -- measured under
 * WSL, 2026-12-12: g++ 14.2.0 gave the module 68 of them and it stayed mapped; built with `-fno-gnu-unique`, or with
 * clang 19.1.7, it was unloaded. On macOS dyld keeps it (thread-local variables). There the case skips by name.
 *
 * Platforms: POSIX (dlopen); not built on Windows. Verdict rows: clang on Linux.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *         http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 * @ingroup Tests
 */

#include <dlfcn.h>
#include <sys/wait.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <ostream>
#include <string>

#include <gtest/gtest.h>
#include <openssl/crypto.h>

// LeakSanitizer, where it runs (with AddressSanitizer, or alone under clang): the child does not leak-check what the
// module allocates (load_read_close_and_exit() says why).
#if defined(__SANITIZE_ADDRESS__)
#define QB_MODULE_UNLOAD_LSAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(leak_sanitizer)
#define QB_MODULE_UNLOAD_LSAN 1
#endif
#endif
#ifdef QB_MODULE_UNLOAD_LSAN
#include <sanitizer/lsan_interface.h>
#endif

namespace tls_module_unload_test {

/// The child's stderr, kept by the matcher below for the parent to read after EXPECT_EXIT.
std::string g_child_said;

/// The child's wait status, kept by the predicate below. EXPECT_EXIT reads the child's stderr only when its predicate
/// holds: a predicate that judged the end would leave a child that died unheard, and the case would then say that the
/// module read nothing. The predicate holds for any end; the case judges the status itself, after the child's lines.
int g_child_status = -1;

/// Holds for any end of the child, and keeps its wait status.
bool
keeps_how_the_child_ended(int status) {
    g_child_status = status;
    return true;
}

/// A wait status in words: "exited with 0", "was killed by signal 11 (Segmentation fault)".
std::string
how_it_ended(int status) {
    if (WIFEXITED(status))
        return "exited with " + std::to_string(WEXITSTATUS(status));
    if (WIFSIGNALED(status)) {
        const char *name = ::strsignal(WTERMSIG(status));
        return "was killed by signal " + std::to_string(WTERMSIG(status)) + (name ? std::string(" (") + name + ")" : std::string());
    }
    return "ended with the wait status " + std::to_string(status);
}

/// Accepts any stderr and keeps it: the case decides by the child's own lines.
class keeps_what_the_child_said : public ::testing::MatcherInterface<const std::string &> {
public:
    bool
    MatchAndExplain(const std::string &err, ::testing::MatchResultListener *) const override {
        g_child_said = err;
        return true;
    }
    void
    DescribeTo(std::ostream *os) const override {
        *os << "anything, kept for the case to read";
    }
};

/// In the child: load the module, read a message through it, close it, say whether its image is still mapped, exit.
[[noreturn]] void
load_read_close_and_exit() {
#ifdef QB_MODULE_UNLOAD_LSAN
    // Under LeakSanitizer, this child does not leak-check what it allocates from the module's load to its close: the
    // qb-io the module carries makes its log at its static initialization (nanolog's guaranteed logger) and never
    // frees it, by design; the pointer that holds it goes with the module's image, and the leak check at exit would
    // report the log as an orphan. Unloading an image that carries qb is not supported (readme/7_reference/building.md):
    // the verdict stays on what the case asserts, how the child ends. What this thread allocates in between is ignored,
    // and what it reaches with it; the parent and the rest of the child are checked as before.
    __lsan_disable();
#endif
    void *module = ::dlopen(QB_TEST_MODULE, RTLD_NOW | RTLD_LOCAL);
    if (module == nullptr) {
        std::fprintf(stderr, "[child] dlopen: %s\n", ::dlerror());
        std::_Exit(2);
    }
    auto read = reinterpret_cast<void (*)()>(::dlsym(module, "qb_test_module_read_a_message"));
    if (read == nullptr) {
        std::fprintf(stderr, "[child] dlsym: %s\n", ::dlerror());
        std::_Exit(2);
    }
    read();
    std::fprintf(stderr, "[child] dlclose() = %d\n", ::dlclose(module));
#ifdef QB_MODULE_UNLOAD_LSAN
    __lsan_enable();
#endif
    void *again = ::dlopen(QB_TEST_MODULE, RTLD_NOW | RTLD_NOLOAD);
    std::fprintf(stderr, "[child] after dlclose() the module is %s\n", again ? "still mapped" : "unmapped");
    if (again)
        ::dlclose(again);
    std::fprintf(stderr, "[child] exit(0): OpenSSL's exit handler runs\n");
    std::fflush(stderr);
    std::exit(0);
}

void
show_what_the_child_said() {
    std::size_t at = 0;
    while (at < g_child_said.size()) {
        std::size_t end = g_child_said.find('\n', at);
        if (end == std::string::npos)
            end = g_child_said.size();
        const std::string line = g_child_said.substr(at, end - at);
        if (!line.empty() && line.front() == '[')
            std::cout << "[  CHILD   ] " << line << '\n';
        at = end + 1;
    }
    std::cout << std::flush;
}

} // namespace tls_module_unload_test

// A module that reads a TLS error text through its copy of qb-io -- it builds no TLS context --, loaded and closed: the
// process exits 0 after it -- OpenSSL calls nothing of a module that is gone. Where the module stayed mapped, the entry
// says by name that this was not shown. A module that built a context leaves an ex-data index registered with OpenSSL:
// unloading it stays unsupported (readme/7_reference/building.md).
TEST(TlsModuleUnload, AModuleThatReadsATlsErrorTextClosedLeavesOpenSslNothingToCallAtExit) {
    namespace t = tls_module_unload_test;
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    EXPECT_EXIT(t::load_read_close_and_exit(), t::keeps_how_the_child_ended, ::testing::MakeMatcher(new t::keeps_what_the_child_said));
    std::cout << "[  OPENSSL ] " << OpenSSL_version(OPENSSL_VERSION) << std::endl;
    t::show_what_the_child_said();
    const bool the_child_exited_with_0 = WIFEXITED(t::g_child_status) && WEXITSTATUS(t::g_child_status) == 0;
    ASSERT_TRUE(the_child_exited_with_0) << "the child " << t::how_it_ended(t::g_child_status)
                                         << " where it should exit 0 -- OpenSSL calls nothing of a module that is gone; "
                                         << "it said:\n"
                                         << t::g_child_said;
    ASSERT_NE(t::g_child_said.find("[module] qb.ssl \"certificate verify failed\""), std::string::npos)
        << "the module did not read OpenSSL's reason:\n"
        << t::g_child_said;
    ASSERT_NE(t::g_child_said.find("exit(0): OpenSSL's exit handler runs"), std::string::npos) << t::g_child_said;
    if (t::g_child_said.find("the module is still mapped") != std::string::npos)
        GTEST_SKIP() << "observed: the module stayed mapped after its dlclose() -- its loader kept it (glibc keeps an image "
                     << "holding STB_GNU_UNIQUE symbols, which g++ emits and clang does not; macOS's dyld one with thread-local "
                     << "variables; both measured) --: no handler of it could dangle, the exit shows nothing";
}
