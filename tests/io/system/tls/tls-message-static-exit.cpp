/**
 * @file qb/tests/io/system/tls/tls-message-static-exit.cpp
 * @brief The TLS categories read after OpenSSL's own teardown (Huly QB-1284, review X-SEAMS-L, d3).
 *
 * A static of the application built BEFORE qb-io's own initializer -- this object file comes before qb-io's archive on
 * the link line -- may be destroyed AFTER OpenSSL's teardown (`OPENSSL_cleanup()`), which on OpenSSL 3 frees the error
 * strings and their lock: a "qb.ssl" message asked of OpenSSL there crashed (SIGSEGV in a read lock OpenSSL freed,
 * measured on 3.5.9). qb-io asks OpenSSL whether its strings are there -- OPENSSL_init_crypto(), which fails once the
 * library is deinitialized -- and gives qb's own text with the code when they are not.
 *
 * One rule, decided at run time by the same question: the child's reader asks OpenSSL whether it is up, and says it.
 * Where it is not, the entry asserts qb's text; where it is -- OpenSSL 4 deinitializes only in its library destructor,
 * after the program's statics, and keeps its strings readable after a cleanup asked for (measured on 4.1.0 and 4.1.1);
 * a libcrypto that is a DLL runs its exit handler at its detach, after the program's statics -- the at-exit entry says
 * by name that its precondition does not hold (exit 0, no crash, the messages OpenSSL's), and the explicit-cleanup
 * entry asserts OpenSSL's own reason.
 *
 * Platforms: compiled wherever qb-io is built with SSL -- Linux, macOS, Windows (registered `REQUIRES ssl network`);
 * nothing in it is POSIX-only. Measured on macOS (OpenSSL 4.1.0 and 4.1.1: the at-exit entry skipped by name, the explicit
 * one asserting OpenSSL's reason; 3.5.9 and 3.5.10: both asserting qb's text); Linux and Windows read from their gates.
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

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <ostream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <openssl/crypto.h>
#include <openssl/opensslv.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/ssl/error.h>
#include <qb/io/tcp/ssl/socket.h>

namespace tls_message_static_exit_test {

/// Armed in the child before it exits: the parent's own exit says nothing.
bool g_armed = false;

/// The child's stderr, kept by the matcher below for the parent to read after EXPECT_EXIT: what the child observed.
std::string g_child_said;

/// Accepts any stderr and keeps it: the case decides by the child's own line, not by a platform it assumes.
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

inline ::testing::Matcher<const std::string &>
keep_what_the_child_said() {
    return ::testing::MakeMatcher(new keeps_what_the_child_said);
}

/// What the child said of the teardown: 1 it ran before the reader, 0 it did not, -1 the child said nothing of it.
int
teardown_first() {
    if (g_child_said.find("torn down before this read: yes") != std::string::npos)
        return 1;
    return g_child_said.find("torn down before this read: no") != std::string::npos ? 0 : -1;
}

/// What the child said, written to the parent's output on every run: a green row is a reading, not a silence.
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

/// A piece of the child's text; one marked `numbered` is followed by digits and a quote.
struct piece {
    std::string text;
    bool        numbered = false;
};

/// Whether the child's kept text holds each piece in this order. Read by ordered pieces, never a regular expression: on
/// Windows GoogleTest's are its "simple" ones, with no group, alternation or bracket, where `(.|\n)*` and `[0-9]+` are
/// syntax errors.
bool
said(std::vector<piece> const &pieces) {
    std::size_t at = 0;
    for (auto const &p : pieces) {
        at = g_child_said.find(p.text, at);
        if (at == std::string::npos)
            return false;
        at += p.text.size();
        if (!p.numbered)
            continue;
        const std::size_t digits = at;
        while (at < g_child_said.size() && std::isdigit(static_cast<unsigned char>(g_child_said[at])))
            ++at;
        if (at == digits || at == g_child_said.size() || g_child_said[at] != '"')
            return false;
    }
    return true;
}

/// qb's text with the code, then a socket's record in qb's text, then the reader's end.
const std::vector<piece> qbs_text = {{"qb.ssl \"qb.ssl error 167772294\""}, {"tls_failure_message \"qb.ssl error ", true}, {"read, no crash"}};
/// OpenSSL's own reason, then the reader's end.
const std::vector<piece> openssls_reason = {{"qb.ssl \"certificate verify failed\""}, {"read, no crash"}};
/// A socket that recorded a failure OpenSSL gave a reason for: never destroyed, read by the late static.
qb::io::tcp::ssl::socket *g_recorded = nullptr;

/// What a late reader sees: whether OpenSSL's teardown ran before it, both categories' names and messages, and
/// `tls_failure_message()` of a socket whose record OpenSSL gave a reason for.
void
read_the_messages(char const *who) {
    const std::error_code certificate(167772294, qb::io::ssl::openssl_category()); // "certificate verify failed"
    const int             answer = OPENSSL_init_crypto(0, nullptr);                // the question qb-io asks: are OpenSSL's strings there
    std::fprintf(stderr, "[%s] OPENSSL_init_crypto(0, nullptr) answered %d: OpenSSL torn down before this read: %s\n", who, answer,
                 answer == 1 ? "no" : "yes");
    std::fprintf(stderr, "[%s] names %s %s\n", who, certificate.category().name(), qb::io::ssl::stream_category().name());
    std::fprintf(stderr, "[%s] qb.ssl.stream \"%s\"\n", who, std::error_code(qb::io::ssl::error::stream_truncated).message().c_str());
    std::fprintf(stderr, "[%s] qb.ssl \"%s\"\n", who, certificate.message().c_str());
    if (g_recorded)
        std::fprintf(stderr, "[%s] tls_failure_message \"%s\"\n", who, g_recorded->tls_failure_message().c_str());
    std::fprintf(stderr, "[%s] read, no crash\n", who);
    std::fflush(stderr);
}

/// Built before qb-io's own initializer (this object file is linked first): destroyed after OpenSSL's exit handler.
struct late_reader {
    ~late_reader() {
        if (g_armed)
            read_the_messages("late");
    }
} g_late;

/// A socket with a record OpenSSL gave a reason for: an SNI name past its bound refused at the TLS setup.
void
record_a_failure() {
    static qb::io::tcp::listener listener;
    if (listener.listen_v4(0, "127.0.0.1") != 0)
        return;
    g_recorded = new qb::io::tcp::ssl::socket;
    g_recorded->set_insecure();
    static_cast<void>(g_recorded->connect(qb::io::endpoint{"127.0.0.1", listener.local_endpoint().port()}, std::string(300, 'a')));
}

} // namespace tls_message_static_exit_test

// A static destroyed after OpenSSL's exit handler reads both categories and a socket's record: exit 0, the messages qb's
// text with the code where the child saw the teardown run first. Its premise is the link order: this object file before
// qb-io's archive, so the late reader is built before qb-io's initializer starts OpenSSL, and destroyed after OpenSSL's
// exit handler (registered at that start: exit handlers and destructors run in the reverse order of their
// registration). Where OpenSSL tears down at exit and is no DLL -- OpenSSL 3, not Windows -- a reader that found it up
// says the premise broke (the order changed): a failure, never a skip. Where it does not -- OpenSSL 4, a libcrypto DLL
// that tears down at its detach, after the program's statics --, the entry says by name that its premise does not hold.
TEST(TlsMessageStaticExit, AStaticDestroyedAfterOpenSslsTeardownReadsTheMessagesWithoutACrash) {
    namespace t = tls_message_static_exit_test;
    EXPECT_EXIT(
        {
            t::record_a_failure();
            t::g_armed = true;
            std::exit(0);
        },
        ::testing::ExitedWithCode(0), t::keep_what_the_child_said());
    t::show_what_the_child_said();
    ASSERT_TRUE(t::said({{"[late] read, no crash"}})) << "the late reader never finished:\n" << t::g_child_said;
    const int first = t::teardown_first();
    ASSERT_NE(first, -1) << "the child said nothing of OpenSSL's teardown:\n" << t::g_child_said;
    if (first == 1) {
        EXPECT_TRUE(t::said(t::qbs_text)) << "the teardown ran first, the messages are not qb's text:\n" << t::g_child_said;
        return;
    }
    EXPECT_TRUE(t::said(t::openssls_reason)) << t::g_child_said;
#if OPENSSL_VERSION_MAJOR < 4 && !defined(_WIN32)
    FAIL() << "OpenSSL " << OPENSSL_VERSION_MAJOR << " was up at the late reader, where its exit handler should have run "
           << "first: the premise -- this object file linked before qb-io's archive -- no longer holds here";
#endif
    GTEST_SKIP() << "observed: the late reader ran before OpenSSL's teardown (OpenSSL " << OPENSSL_VERSION_MAJOR
                 << "; none at exit on OpenSSL 4, a libcrypto DLL's at its detach): the precondition does not hold here -- "
                 << "exit 0, no crash, the messages OpenSSL's";
}

// An application that calls OPENSSL_cleanup() itself, before its exit: where OpenSSL then says it is deinitialized
// (OpenSSL 3) a message asked after it is qb's text with the code; where it says it is still up (OpenSSL 4 only asks
// for the deinitialization, its destructor making it after exit -- its strings readable until then, measured on 4.1.0
// and 4.1.1) OpenSSL's own reason. No crash either way: the message follows what OpenSSL says, not its version.
TEST(TlsMessageStaticExit, AMessageAskedAfterAnExplicitOpenSslCleanupFollowsWhatOpenSslSaysOfItsStrings) {
    namespace t = tls_message_static_exit_test;
    EXPECT_EXIT(
        {
            t::record_a_failure();
            OPENSSL_cleanup();
            t::read_the_messages("after OPENSSL_cleanup()");
            std::_Exit(0);
        },
        ::testing::ExitedWithCode(0), t::keep_what_the_child_said());
    t::show_what_the_child_said();
    ASSERT_TRUE(t::said({{"read, no crash"}})) << "the reader never finished:\n" << t::g_child_said;
    const int first = t::teardown_first();
    ASSERT_NE(first, -1) << "the child said nothing of OpenSSL's teardown:\n" << t::g_child_said;
    EXPECT_TRUE(t::said(first == 1 ? t::qbs_text : t::openssls_reason)) << t::g_child_said;
}
