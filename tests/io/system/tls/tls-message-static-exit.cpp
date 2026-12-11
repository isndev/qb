/**
 * @file qb/tests/io/system/tls/tls-message-static-exit.cpp
 * @brief The TLS categories read after OpenSSL's own teardown (Huly QB-1284, review X-SEAMS-L, d3).
 *
 * A static of the application built BEFORE qb-io's own initializer -- this object file comes before qb-io's archive on
 * the link line -- is destroyed AFTER OpenSSL's exit handler (`OPENSSL_cleanup()`), which on OpenSSL 3 frees the error
 * strings and their lock: a "qb.ssl" message asked of OpenSSL there crashed (SIGSEGV in a read lock OpenSSL freed,
 * measured by the review on 3.5.9). qb-io registers a handler with `OPENSSL_atexit()`; once it ran, the messages are
 * qb's own text with the code -- which is what the entry reads: on OpenSSL 3 a late message that is qb's text proves the
 * teardown ran first; OpenSSL 4 tears nothing down at exit, its message is OpenSSL's reason, and the entry says by name
 * that its precondition does not hold there.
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
/// A socket that recorded a failure OpenSSL gave a reason for: never destroyed, read by the late static.
qb::io::tcp::ssl::socket *g_recorded = nullptr;

/// What a late reader sees: whether OpenSSL's teardown ran before it, both categories' names and messages, and
/// `tls_failure_message()` of a socket whose record OpenSSL gave a reason for.
void
read_the_messages(char const *who) {
    const std::error_code certificate(167772294, qb::io::ssl::openssl_category()); // "certificate verify failed"
    std::fprintf(stderr, "[%s] names %s %s\n", who, certificate.category().name(), qb::io::ssl::stream_category().name());
    std::fprintf(stderr, "[%s] qb.ssl.stream \"%s\"\n", who, std::error_code(qb::io::ssl::error::stream_truncated).message().c_str());
    std::fprintf(stderr, "[%s] qb.ssl \"%s\"\n", who, certificate.message().c_str());
    if (g_recorded)
        std::fprintf(stderr, "[%s] tls_failure_message \"%s\"\n", who, g_recorded->tls_failure_message().c_str());
    std::fprintf(stderr, "[%s] read, no crash\n", who);
    std::fflush(stderr);
}

/// The child's stderr holds each line piece in this order; a piece marked `numbered` is followed by digits and a quote.
/// A matcher, never a regular expression: on Windows GoogleTest's are its "simple" ones, with no group, alternation or
/// bracket, where `(.|\n)*` and `[0-9]+` are syntax errors and the death test fails whatever the child printed.
class prints_in_order_matcher : public ::testing::MatcherInterface<std::string const &> {
public:
    struct piece {
        std::string text;
        bool        numbered = false;
    };
    explicit prints_in_order_matcher(std::vector<piece> pieces)
        : _pieces(std::move(pieces)) {}

    bool
    MatchAndExplain(std::string const &actual, ::testing::MatchResultListener *) const override {
        std::size_t at = 0;
        for (auto const &p : _pieces) {
            at = actual.find(p.text, at);
            if (at == std::string::npos)
                return false;
            at += p.text.size();
            if (!p.numbered)
                continue;
            const std::size_t digits = at;
            while (at < actual.size() && std::isdigit(static_cast<unsigned char>(actual[at])))
                ++at;
            if (at == digits || at == actual.size() || actual[at] != '"')
                return false;
        }
        return true;
    }

    void
    DescribeTo(std::ostream *os) const override {
        *os << "holds, in this order:";
        for (auto const &p : _pieces)
            *os << " [" << p.text << (p.numbered ? "<digits>\"" : "") << "]";
    }

private:
    std::vector<piece> _pieces;
};

::testing::Matcher<std::string const &>
prints_in_order(std::vector<prints_in_order_matcher::piece> pieces) {
    return ::testing::MakeMatcher(new prints_in_order_matcher(std::move(pieces)));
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

#if OPENSSL_VERSION_MAJOR < 4
#define QB_TLS_TEARDOWN_TOLD 1
#endif

// A static destroyed after OpenSSL's exit handler reads both categories and a socket's record: exit 0, the messages
// qb's text with the code on OpenSSL 3; OpenSSL 4 tears nothing down, and the entry says so by name.
TEST(TlsMessageStaticExit, AStaticDestroyedAfterOpenSslsTeardownReadsTheMessagesWithoutACrash) {
    namespace t = tls_message_static_exit_test;
#ifdef QB_TLS_TEARDOWN_TOLD
    EXPECT_EXIT(
        {
            t::record_a_failure();
            t::g_armed = true;
            std::exit(0);
        },
        ::testing::ExitedWithCode(0),
        t::prints_in_order(
            {{"[late] qb.ssl \"qb.ssl error 167772294\""}, {"tls_failure_message \"qb.ssl error ", true}, {"[late] read, no crash"}}));
#else
    EXPECT_EXIT(
        {
            t::record_a_failure();
            t::g_armed = true;
            std::exit(0);
        },
        ::testing::ExitedWithCode(0), t::prints_in_order({{"[late] qb.ssl \"certificate verify failed\""}, {"[late] read, no crash"}}));
    GTEST_SKIP() << "OpenSSL " << OPENSSL_VERSION_MAJOR << " tears nothing down at exit (no OPENSSL_atexit()): the precondition -- this "
                 << "destructor after OpenSSL's teardown -- does not hold here; the messages read are OpenSSL's";
#endif
}

// An application that calls OPENSSL_cleanup() itself, before its exit: the handler runs there too, and a message asked
// after it is qb's text with the code, no crash (OpenSSL 3; OpenSSL 4 registers no handler).
TEST(TlsMessageStaticExit, AMessageAskedAfterAnExplicitOpenSslCleanupIsQbsOwn) {
#ifdef QB_TLS_TEARDOWN_TOLD
    namespace t = tls_message_static_exit_test;
    EXPECT_EXIT(
        {
            t::record_a_failure();
            OPENSSL_cleanup();
            t::read_the_messages("after OPENSSL_cleanup()");
            std::_Exit(0);
        },
        ::testing::ExitedWithCode(0), t::prints_in_order({{"qb.ssl \"qb.ssl error 167772294\""}, {"read, no crash"}}));
#else
    GTEST_SKIP() << "OpenSSL " << OPENSSL_VERSION_MAJOR << " has no OPENSSL_atexit(): no handler is told of an explicit OPENSSL_cleanup()";
#endif
}
