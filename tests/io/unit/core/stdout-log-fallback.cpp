/**
 * @file qb/tests/io/unit/core/stdout-log-fallback.cpp
 * @brief The `QB_STDOUT_LOGGING` fallback of the log macros never throws (Huly QB-1283, review 30, d7): each statement
 *        is in a `try`, so what is thrown inside it -- by the stream's construction, or by a field -- stays there, and
 *        a log line is safe in a `noexcept` frame as with nanolog. The line writers it writes through --
 *        `qb::io::cout()`, `qb::io::cerr()` -- mark every cut, by a throw or by a failed stream: a line cut short is
 *        ended where it was cut with ` [cut]`, never left the unended start of a line the next one would continue, and
 *        a cut that left no line unended is the line `[cut]` of its own -- nothing lost without a trace (reviews 31 d2,
 *        32, 33 and 34).
 *
 * This unit sees `qb/io.h` as a consumer built with `QB_STDOUT_LOGGING` and without `QB_WITH_LOGGING` does -- the two
 * flags gate whole definitions, never a member of a type both configurations have (`qb/utility/abi.h`), so the archive
 * it links is the ordinary one. No preset builds that configuration: this is the fallback's one build. A field whose
 * `operator<<` throws stands for every throw inside the statement; one out of it, from the `noexcept` function below,
 * would end the process.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup IO
 */

#ifdef QB_WITH_LOGGING
#undef QB_WITH_LOGGING
#endif
#ifndef QB_STDOUT_LOGGING
#define QB_STDOUT_LOGGING 1
#endif

#include <iostream>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <string>

#include <gtest/gtest.h>

#include <qb/io.h>

namespace stdout_log_fallback_test {

struct Throws {};

std::ostream &
operator<<([[maybe_unused]] std::ostream &os, Throws const &) {
    throw std::runtime_error("this field cannot be formatted");
}

void
logs_fields_that_throw() noexcept {
    QB_LOG_WARN("[fallback] kept " << Throws{} << " after");
    QB_LOG_WARN(Throws{} << " after");            // cut before anything was written (review 34, m2)
    QB_LOG_WARN("[fallback] head\n" << Throws{}); // cut right after a newline
}

// A writer built in a destructor an unwinding runs (review 32 m5, review 34 m3): the exception in flight when it was
// built does not cut it -- its line is written as it is, no newline and no mark --, and a second throw in that
// destructor does: a writer it leaves is marked as any other. `cout` or `cerr`.
template <bool ToCerr>
struct WritesWhenDestroyed {
    WritesWhenDestroyed()                                       = default;
    WritesWhenDestroyed(WritesWhenDestroyed const &)            = delete;
    WritesWhenDestroyed &operator=(WritesWhenDestroyed const &) = delete;
    ~WritesWhenDestroyed() {
        try {
            line() << "[writer] in it, " << Throws{};
        } catch (std::runtime_error const &) {
        }
        line() << "[writer] from a destructor";
    }

    static auto
    line() {
        if constexpr (ToCerr)
            return qb::io::cerr();
        else
            return qb::io::cout();
    }
};

// A standard stream's buffer that counts the writes it is handed: one per insertion that reaches it (review 35, m4).
struct CountsWrites : std::streambuf {
    std::string text;
    int         writes = 0;

protected:
    std::streamsize
    xsputn(char const *s, std::streamsize n) override {
        ++writes;
        text.append(s, static_cast<std::size_t>(n));
        return n;
    }

    int_type
    overflow(int_type c) override {
        if (!traits_type::eq_int_type(c, traits_type::eof())) {
            ++writes;
            text.push_back(traits_type::to_char_type(c));
        }
        return traits_type::not_eof(c);
    }
};

// Puts a stream's buffer back, whatever the case does.
struct BufferSwap {
    std::ostream   &stream;
    std::streambuf *was;

    BufferSwap(std::ostream &s, std::streambuf *b)
        : stream(s)
        , was(s.rdbuf(b)) {}
    BufferSwap(BufferSwap const &)            = delete;
    BufferSwap &operator=(BufferSwap const &) = delete;
    ~BufferSwap() {
        stream.rdbuf(was);
    }
};

} // namespace stdout_log_fallback_test

/**
 * @test A statement of the fallback never throws, and every cut its throw makes is marked
 * @brief The field's exception stays inside its statement -- out of the `noexcept` function it would end the process --
 *        and what the line held is written, ended where it was cut with ` [cut]`; a cut before anything was written,
 *        or right after a newline, is the line `[cut]` of its own (review 34, m2: no trace of either, where nanolog
 *        marks both). The next statement writes its whole line, at the start of one.
 */
TEST(StdoutLogFallback, AStatementNeverThrowsAndAWholeLineIsWritten) {
    testing::internal::CaptureStdout();
    stdout_log_fallback_test::logs_fields_that_throw();
    QB_LOG_INFO("[fallback] a whole line " << 42);
    std::string const out = testing::internal::GetCapturedStdout();
    EXPECT_EQ(out, "[fallback] kept  [cut]\n[cut]\n[fallback] head\n[cut]\n[fallback] a whole line 42\n")
        << "every cut of a statement's throw marked";
}

/**
 * @test A field that fails its stream without a throw: the lines before it whole, its own ended where it was cut
 * @brief Review 32 (m2): a failed stream makes every insertion after it a no-op -- the newline too --, and the start of
 *        the line was written unended, continued by the next one. A streambuf with nothing to insert fails it, by the
 *        standard. A complete line before the failure is written whole (review 33, m2).
 */
TEST(StdoutLogFallback, AFieldThatFailsItsStreamEndsItsLineWhereItWasCut) {
    std::stringbuf empty;
    testing::internal::CaptureStdout();
    QB_LOG_WARN("[fallback] first\n[fallback] kept " << &empty << " after");
    QB_LOG_INFO("[fallback] a whole line " << 42);
    EXPECT_EQ(testing::internal::GetCapturedStdout(), "[fallback] first\n[fallback] kept  [cut]\n[fallback] a whole line 42\n");
}

/**
 * @test A line writer cut short writes what it holds, and marks the cut -- cout and cerr
 * @brief Review 32 (m1, m4, m5), review 33 (m1, m2), review 34 (m2, m3): a named writer collects complete lines, and a
 *        throw after them left its scope -- round 32 dropped them all; each is written, and its unended tail ended with
 *        ` [cut]`, a cut after a complete line marked `[cut]` on a line of its own. A writer built in a destructor an
 *        unwinding runs writes its line as it is, the exception in flight already when it was built -- and one a second
 *        throw cuts there is marked. `cerr` the same, a failed stream included: both writers share one rule.
 */
TEST(LineWriters, AWriterCutShortWritesWhatItHoldsEndedWhereItWasCut) {
    std::stringbuf empty;
    testing::internal::CaptureStdout();
    try {
        auto out = qb::io::cout();
        out << "[writer] one\n" << "[writer] two\n" << "[writer] tail";
        throw std::runtime_error("later");
    } catch (std::runtime_error const &) {
    }
    try {
        stdout_log_fallback_test::WritesWhenDestroyed<false> const writes;
        throw std::runtime_error("unwinding");
    } catch (std::runtime_error const &) {
    }
    EXPECT_EQ(testing::internal::GetCapturedStdout(),
              "[writer] one\n[writer] two\n[writer] tail [cut]\n[writer] in it,  [cut]\n[writer] from a destructor");

    testing::internal::CaptureStderr();
    try {
        auto err = qb::io::cerr();
        err << "[writer] one\n" << "[writer] tail";
        throw std::runtime_error("later");
    } catch (std::runtime_error const &) {
    }
    try {
        qb::io::cerr() << "[writer] kept " << stdout_log_fallback_test::Throws{};
    } catch (std::runtime_error const &) {
    }
    qb::io::cerr() << "[writer] whole\n" << "[writer] failed " << &empty << " after" << std::endl;
    try {
        auto err = qb::io::cerr();
        err << "[writer] complete\n"; // cut short with no line unended: the cut is a line of its own
        throw std::runtime_error("later");
    } catch (std::runtime_error const &) {
    }
    try {
        stdout_log_fallback_test::WritesWhenDestroyed<true> const writes;
        throw std::runtime_error("unwinding");
    } catch (std::runtime_error const &) {
    }
    EXPECT_EQ(testing::internal::GetCapturedStderr(),
              "[writer] one\n[writer] tail [cut]\n[writer] kept  [cut]\n[writer] whole\n[writer] failed  [cut]\n"
              "[writer] complete\n[cut]\n[writer] in it,  [cut]\n[writer] from a destructor");
}

/**
 * @test A line and its mark reach the standard stream as one write -- cout and cerr
 * @brief Review 35 (m4): the mark written by a second insertion was a second write of the standard stream, and another
 *        writer of that stream outside qb's lock (printf, a direct std::cerr) could land between a line and its mark.
 *        The standard streams' buffers are swapped for one that counts the writes it is handed.
 */
TEST(LineWriters, ALineAndItsMarkAreOneWrite) {
    stdout_log_fallback_test::CountsWrites out;
    stdout_log_fallback_test::CountsWrites err;
    {
        stdout_log_fallback_test::BufferSwap const to_out{std::cout, &out};
        stdout_log_fallback_test::BufferSwap const to_err{std::cerr, &err};
        try {
            qb::io::cout() << "[writer] tail" << stdout_log_fallback_test::Throws{};
        } catch (std::runtime_error const &) {
        }
        try {
            qb::io::cerr() << "[writer] head\n" << stdout_log_fallback_test::Throws{};
        } catch (std::runtime_error const &) {
        }
    }
    EXPECT_EQ(out.text, "[writer] tail [cut]\n");
    EXPECT_EQ(out.writes, 1) << "cout: the line and its mark in more than one write";
    EXPECT_EQ(err.text, "[writer] head\n[cut]\n");
    EXPECT_EQ(err.writes, 1) << "cerr: the line and its mark in more than one write";
}

/**
 * @test A line writer writes all its stream holds, whatever a caller's seekp left the put position at
 * @brief Review 36 (m2): the writers hand their caller the stream itself, which can be repositioned; round 36 read up
 *        to the put position and dropped what lay past it with no trace, where `str()` -- what the writers wrote until
 *        then -- reads to the high-water mark. A text set with `str()` is written too.
 */
TEST(LineWriters, AWriterWritesAllItsStreamHoldsWhereverThePutPositionIs) {
    testing::internal::CaptureStdout();
    (qb::io::cout() << "[writer] 0123456789").seekp(11) << "X\n";
    (qb::io::cout() << "").str("[writer] replaced\n");
    EXPECT_EQ(testing::internal::GetCapturedStdout(), "[writer] 01X\n456789[writer] replaced\n");
}
