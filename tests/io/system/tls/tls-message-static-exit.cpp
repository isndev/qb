/**
 * @file qb/tests/io/system/tls/tls-message-static-exit.cpp
 * @brief The TLS categories read after OpenSSL's own teardown (Huly QB-1284, review X-SEAMS-L, d3).
 *
 * A static of the application built BEFORE qb-io's own initializer -- this object file comes before qb-io's archive on
 * the link line -- may be destroyed AFTER OpenSSL's teardown (`OPENSSL_cleanup()`), which on OpenSSL 3 frees the error
 * strings and their lock: a "qb.ssl" message asked of OpenSSL there crashed (SIGSEGV in a read lock OpenSSL freed,
 * measured by the review on 3.5.9). qb-io registers a handler with `OPENSSL_atexit()`; once it ran, the messages are
 * qb's own text with the code.
 *
 * One rule, decided at run time by what the child OBSERVED: the child registers a handler of its own with
 * `OPENSSL_atexit()` and its late reader says whether it ran first. Where the teardown ran before the reader, the entry
 * asserts qb's text; where it did not -- OpenSSL 4 tears nothing down at exit (no `OPENSSL_atexit()`); a libcrypto that
 * is a DLL runs its exit handler at its detach, after the program's statics -- the at-exit entry says by name that its
 * precondition does not hold (exit 0, no crash, the messages OpenSSL's), and the explicit-cleanup entry asserts
 * OpenSSL's own reason after it.
 *
 * Platforms: compiled wherever qb-io is built with SSL -- Linux, macOS, Windows (registered `REQUIRES ssl network`);
 * nothing in it is POSIX-only. Measured on macOS (OpenSSL 4.1.0: the at-exit entry skipped by name, the explicit one
 * run; 3.5.9: both asserting qb's text); Linux and Windows read from their gates.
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
/// Set by the child's own handler of OpenSSL's teardown: whether that teardown ran before a reader.
bool g_torn_down = false;

void
note_the_teardown() {
    g_torn_down = true;
}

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
    std::fprintf(stderr, "[%s] OpenSSL torn down before this read: %s\n", who, g_torn_down ? "yes" : "no");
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
#if OPENSSL_VERSION_MAJOR < 4
    static_cast<void>(OPENSSL_atexit(&note_the_teardown)); // OpenSSL is up: the handler runs with qb-io's, at its teardown
#endif
}

} // namespace tls_message_static_exit_test

// A static destroyed after OpenSSL's exit handler reads both categories and a socket's record: exit 0, the messages qb's
// text with the code where the child saw the teardown run first; where it did not, the entry says so by name.
TEST(TlsMessageStaticExit, AStaticDestroyedAfterOpenSslsTeardownReadsTheMessagesWithoutACrash) {
    namespace t = tls_message_static_exit_test;
    EXPECT_EXIT(
        {
            t::record_a_failure();
            t::g_armed = true;
            std::exit(0);
        },
        ::testing::ExitedWithCode(0), t::keep_what_the_child_said());
    ASSERT_TRUE(t::said({{"[late] read, no crash"}})) << "the late reader never finished:\n" << t::g_child_said;
    const int first = t::teardown_first();
    ADD_FAILURE() << "PROBE static-exit: OpenSSL " << OPENSSL_VERSION_TEXT << " teardown_first=" << t::teardown_first() << " child said:\n" << t::g_child_said;
    ASSERT_NE(first, -1) << "the child said nothing of OpenSSL's teardown:\n" << t::g_child_said;
    if (first == 1) {
        EXPECT_TRUE(t::said(t::qbs_text)) << "the teardown ran first, the messages are not qb's text:\n" << t::g_child_said;
        return;
    }
    EXPECT_TRUE(t::said(t::openssls_reason)) << t::g_child_said;
    GTEST_SKIP() << "observed: the late reader ran before OpenSSL's teardown (OpenSSL " << OPENSSL_VERSION_MAJOR
                 << "; none at exit on OpenSSL 4, a libcrypto DLL's at its detach): the precondition does not hold here -- "
                 << "exit 0, no crash, the messages OpenSSL's";
}

// An application that calls OPENSSL_cleanup() itself, before its exit: where the teardown's handlers ran there (the
// child's own among them) a message asked after it is qb's text with the code; where none ran (OpenSSL 4 registers none,
// and keeps its reasons readable after its cleanup, measured on 4.1.0) OpenSSL's own reason. No crash either way.
TEST(TlsMessageStaticExit, AMessageAskedAfterAnExplicitOpenSslCleanupIsReadWithoutACrash) {
    namespace t = tls_message_static_exit_test;
    EXPECT_EXIT(
        {
            t::record_a_failure();
            OPENSSL_cleanup();
            t::read_the_messages("after OPENSSL_cleanup()");
            std::_Exit(0);
        },
        ::testing::ExitedWithCode(0), t::keep_what_the_child_said());
    ASSERT_TRUE(t::said({{"read, no crash"}})) << "the reader never finished:\n" << t::g_child_said;
    const int first = t::teardown_first();
    ADD_FAILURE() << "PROBE static-exit: OpenSSL " << OPENSSL_VERSION_TEXT << " teardown_first=" << t::teardown_first() << " child said:\n" << t::g_child_said;
    ASSERT_NE(first, -1) << "the child said nothing of OpenSSL's teardown:\n" << t::g_child_said;
    EXPECT_TRUE(t::said(first == 1 ? t::qbs_text : t::openssls_reason)) << t::g_child_said;
}
