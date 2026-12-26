/**
 * @file qb/tests/io/unit/core/stdout-log-fallback.cpp
 * @brief The `QB_STDOUT_LOGGING` fallback of the log macros keeps what derives from `std::exception` (Huly QB-1283): each
 *        statement is in a `try`, so such an exception thrown inside it -- by the stream's construction, or by a field --
 *        stays there, and a log line whose fields throw nothing else is safe in a `noexcept` frame as with nanolog. What
 *        else leaves it -- an object of another type, the unwinding that ends a thread -- goes through the statement, no
 *        handler of it entered (Huly QB-1284). The line writers it writes through --
 *        `qb::io::cout()`, `qb::io::cerr()` -- mark every cut, by a throw or by a failed stream: a line cut short is
 *        ended where it was cut with ` [cut]`, never left the unended start of a line the next one would continue, and
 *        a cut that left no line unended is the line `[cut]` of its own --
 *        nothing lost without a trace.
 *
 * This unit sees `qb/io.h` as a consumer built with `QB_STDOUT_LOGGING` and without `QB_WITH_LOGGING` does -- the two
 * flags gate whole definitions, never a member of a type both configurations have (`qb/utility/abi.h`), so the archive
 * it links is the ordinary one. No preset builds that configuration: this is the fallback's one build. A field whose
 * `operator<<` throws stands for every throw inside the statement; a `std::exception` out of it, from the `noexcept`
 * function below, would end the process.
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

#include <atomic>
#include <cstring>
#include <exception>
#include <ios>
#include <iostream>
#include <new>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <pthread.h>
#include <unistd.h>
#include <unwind.h>
#endif

#include <gtest/gtest.h>

#include <qb/io.h>

namespace stdout_log_fallback_test {

// A program's own error, a std::exception by its base only.
struct Unprintable : std::exception {};

// A field whose operator<< throws a std::exception, which one chosen per case.
struct Throws {
    enum What { runtime_error, derived, own, out_of_memory, bad_length };
    What what = runtime_error;
};

std::ostream &
operator<<([[maybe_unused]] std::ostream &os, Throws const &field) {
    switch (field.what) {
        case Throws::derived:
            throw std::ios_base::failure("this field cannot be written");
        case Throws::own:
            throw Unprintable();
        case Throws::out_of_memory:
            throw std::bad_alloc();
        case Throws::bad_length:
            throw std::bad_array_new_length();
        default:
            throw std::runtime_error("this field cannot be formatted");
    }
}

void
logs_fields_that_throw() noexcept {
    QB_LOG_WARN("[fallback] kept " << Throws{} << " after");
    QB_LOG_WARN(Throws{} << " after");            // cut before anything was written
    QB_LOG_WARN("[fallback] head\n" << Throws{}); // cut right after a newline
}

// One statement of the level asked for: each macro has a body of its own.
enum class Level { debug, verb, info, warn, crit };
constexpr Level levels[]{Level::debug, Level::verb, Level::info, Level::warn, Level::crit};

template <typename Field>
void
log_at(Level const level, Field const &field) {
    switch (level) {
        case Level::debug:
            QB_LOG_DEBUG("kept " << field << " after");
            break;
        case Level::verb:
            QB_LOG_VERB("kept " << field << " after");
            break;
        case Level::info:
            QB_LOG_INFO("kept " << field << " after");
            break;
        case Level::warn:
            QB_LOG_WARN("kept " << field << " after");
            break;
        case Level::crit:
            QB_LOG_CRIT("kept " << field << " after");
            break;
    }
}

// What the standard output is given while `run` runs, then what the error stream is: a critical line goes there. What
// `run` lets out goes on, the captures over: a second one could not begin inside it.
template <typename Run>
std::string
captured(Run const &run) {
    testing::internal::CaptureStdout();
    testing::internal::CaptureStderr();
    try {
        run();
    } catch (...) {
        testing::internal::GetCapturedStdout();
        testing::internal::GetCapturedStderr();
        throw;
    }
    std::string const out = testing::internal::GetCapturedStdout();
    return out + testing::internal::GetCapturedStderr();
}

// The text of an exception kept, "none" for none: two are compared by it, since a C++ runtime may give a copy of the one
// handled each time it is asked for it.
std::string
text_of(std::exception_ptr const &kept) {
    if (kept == nullptr)
        return "none";
    try {
        std::rethrow_exception(kept);
    } catch (std::exception const &e) {
        return e.what();
    }
}

// A program's class that is no std::exception, by the address it was thrown at.
struct Refusal {
    int            code;
    Refusal const *thrown;
    explicit Refusal(int const with)
        : code(with)
        , thrown(this) {}
    Refusal(Refusal const &) = default;
    virtual ~Refusal()       = default;
};

// A field whose operator<< throws what is no std::exception: itself, again from where it was kept, or with the exception
// handled there nested in it.
struct ThrowsAnother {
    enum How { number, object, kept_number, kept_object, nesting };
    How                how;
    std::exception_ptr kept{};

    friend std::ostream &
    operator<<([[maybe_unused]] std::ostream &os, ThrowsAnother const &field) {
        switch (field.how) {
            case number:
                throw 42;
            case object:
                throw Refusal(43);
            case nesting:
                std::throw_with_nested(Refusal(44));
            default:
                std::rethrow_exception(field.kept);
        }
    }
};

// A statement whose field throws what is no std::exception: the program's handler gets it, its thread handling what it
// handled, and the start of the line is written, its cut marked.
void
expect_to_leave(Level const level, ThrowsAnother const &field, int const code) {
    SCOPED_TRACE("level " + std::to_string(static_cast<int>(level)) + ", how " + std::to_string(static_cast<int>(field.how)));
    auto const        handled  = text_of(std::current_exception());
    int const         uncaught = std::uncaught_exceptions();
    bool              returned = false;
    bool              copied   = false;
    int               got      = 0;
    std::string       nested   = "nothing nested";
    std::string const out      = captured([&] {
        try {
            log_at(level, field);
            returned = true;
        } catch (int const number) {
            got = number;
        } catch (Refusal const &refusal) {
            got    = refusal.code;
            copied = &refusal != refusal.thrown;
            if (auto const *const with = dynamic_cast<std::nested_exception const *>(&refusal); with != nullptr)
                nested = text_of(with->nested_ptr());
        }
    });
    EXPECT_FALSE(returned) << "the statement kept what is no std::exception";
    EXPECT_EQ(got, code);
    EXPECT_FALSE(copied && field.how == ThrowsAnother::object) << "the program's handler got a copy";
    EXPECT_EQ(nested, field.how == ThrowsAnother::nesting ? handled : "nothing nested");
    EXPECT_EQ(out, "kept  [cut]\n");
    EXPECT_EQ(text_of(std::current_exception()), handled);
    EXPECT_EQ(std::uncaught_exceptions(), uncaught);
}

// A writer built in a destructor an unwinding runs: the exception in flight when it was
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

// A standard stream's buffer that counts the writes it is handed: one per insertion that reaches it.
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
 * @test A field's std::exception does not leave its statement, and every cut its throw makes is marked
 * @brief The field's exception stays inside its statement -- out of the `noexcept` function it would end the process --
 *        and what the line held is written, ended where it was cut with ` [cut]`; a cut before anything was written,
 *        or right after a newline, is the line `[cut]` of its own (there was no trace of either, where nanolog
 *        marks both). The next statement writes its whole line, at the start of one.
 */
TEST(StdoutLogFallback, AFieldsExceptionStaysInItsStatementAndEveryCutIsMarked) {
    testing::internal::CaptureStdout();
    stdout_log_fallback_test::logs_fields_that_throw();
    QB_LOG_INFO("[fallback] a whole line " << 42);
    std::string const out = testing::internal::GetCapturedStdout();
    EXPECT_EQ(out, "[fallback] kept  [cut]\n[cut]\n[fallback] head\n[cut]\n[fallback] a whole line 42\n")
        << "every cut of a statement's throw marked";
}

/**
 * @test What a field throws that derives from std::exception stays in its statement, whichever it is, at every level, in a
 *       catch block too; the thread still handles what it handled, and the next line is whole.
 */
TEST(StdoutLogFallback, EveryLevelKeepsWhateverDerivesFromStdException) {
    using namespace stdout_log_fallback_test;
    for (Level const level : levels)
        for (auto const what : {Throws::runtime_error, Throws::derived, Throws::own, Throws::out_of_memory, Throws::bad_length}) {
            SCOPED_TRACE("level " + std::to_string(static_cast<int>(level)) + ", what " + std::to_string(static_cast<int>(what)));
            std::string       handled;
            int               uncaught = -1;
            std::string const out      = captured([&] {
                log_at(level, Throws{what});
                try {
                    throw std::logic_error("outer");
                } catch (std::logic_error const &) {
                    log_at(level, Throws{what});
                    handled  = text_of(std::current_exception());
                    uncaught = std::uncaught_exceptions();
                }
                log_at(level, 42);
            });
            EXPECT_EQ(out, "kept  [cut]\nkept  [cut]\nkept 42 after\n");
            EXPECT_EQ(handled, "outer");
            EXPECT_EQ(uncaught, 0);
        }
}

/**
 * @test A critical line goes to the error stream, every other level's to the standard output: a program that collects its
 *       error stream alone has the line, as it has qbm-http's.
 */
TEST(StdoutLogFallback, ACriticalLineGoesToTheErrorStream) {
    using namespace stdout_log_fallback_test;
    for (Level const level : levels) {
        SCOPED_TRACE("level " + std::to_string(static_cast<int>(level)));
        testing::internal::CaptureStdout();
        testing::internal::CaptureStderr();
        log_at(level, 42);
        std::string const out = testing::internal::GetCapturedStdout();
        std::string const err = testing::internal::GetCapturedStderr();
        EXPECT_EQ(out, level == Level::crit ? "" : "kept 42 after\n");
        EXPECT_EQ(err, level == Level::crit ? "kept 42 after\n" : "");
    }
}

/**
 * @test What a field throws that is no std::exception leaves the statement as it was thrown, for the program's own handler,
 *       at every level, in a catch block too (Huly QB-1284): 3.3.0 let it, and a catch of everything kept it.
 */
TEST(StdoutLogFallback, WhatIsNoStdExceptionLeavesTheStatementAsItWasThrown) {
    using namespace stdout_log_fallback_test;
    std::vector<std::pair<ThrowsAnother, int>> const fields{
        {{ThrowsAnother::number}, 42},
        {{ThrowsAnother::object}, 43},
        {{ThrowsAnother::nesting}, 44},
        {{ThrowsAnother::kept_number, std::make_exception_ptr(45)}, 45},
        {{ThrowsAnother::kept_object, std::make_exception_ptr(Refusal(46))}, 46}
    };
    for (Level const level : levels)
        for (auto const &[field, code] : fields) {
            expect_to_leave(level, field, code);
            try {
                throw std::logic_error("outer");
            } catch (std::logic_error const &) {
                try {
                    throw std::range_error("inner");
                } catch (std::range_error const &) {
                    expect_to_leave(level, field, code);
                }
            }
        }
}

#ifndef _WIN32
namespace stdout_log_fallback_test {
// How a thread ends inside a field's operator<<: cancelled while it waits there; by its own pthread_exit(); or by an
// unwinding of its stack made here, which is how glibc ends it in the first two ways and no other C library does.
enum class End { cancelled, exits, unwound };

// Where the statement of that field runs: how many handlers it is inside.
enum class Place { plain, handler, nested_handlers };

struct EndingThread {
    Level const               level;
    Place const               place;
    End const                 end;
    mutable std::atomic<bool> entered{false};  // the field's operator<< runs: it is given its thread to read
    std::atomic<bool>         returned{false}; // the statement came back

    friend std::ostream &
    operator<<(std::ostream &os, EndingThread const &thread) {
        thread.entered.store(true, std::memory_order_release);
        if (thread.end == End::exits)
            ::pthread_exit(PTHREAD_CANCELED);
        if (thread.end == End::unwound) {
            static thread_local _Unwind_Exception unwinding;
            std::memset(&unwinding, 0, sizeof unwinding);
            ::_Unwind_ForcedUnwind(&unwinding, &EndingThread::go_on, nullptr);
        }
        // Short waits, and the question between two: macOS loses a cancellation that comes as its thread enters a wait.
        for (;;) {
            ::pthread_testcancel();
            ::usleep(1000);
        }
        return os;
    }

    // Asked at each frame of the stack: to its end.
    static _Unwind_Reason_Code
    go_on(int, _Unwind_Action const actions, _Unwind_Exception_Class, _Unwind_Exception *, _Unwind_Context *, void *) {
        if ((actions & _UA_END_OF_STACK) != 0)
            ::pthread_exit(PTHREAD_CANCELED);
        return _URC_NO_REASON;
    }

    void
    log() {
        log_at(level, *this);
        returned.store(true);
    }

    static void *
    run(void *const argument) {
        auto &thread = *static_cast<EndingThread *>(argument);
        struct Logs { // where the stack is unwound, a statement of an object it destroys, cut by its own field
            ~Logs() {
                QB_LOG_INFO("the thread ends" << Throws{});
            }
        } const logs;
        if (thread.place == Place::plain) {
            thread.log();
            return nullptr;
        }
        try {
            throw std::logic_error("outer");
        } catch (std::logic_error const &) {
            if (thread.place == Place::handler) {
                thread.log();
                return nullptr;
            }
            try {
                throw std::range_error("inner");
            } catch (std::range_error const &) {
                thread.log();
            }
        }
        return nullptr;
    }
};
} // namespace stdout_log_fallback_test

/**
 * @test A thread ended inside a field's operator<< ends there and its process goes on, at every level, in no handler, in a
 *       catch block and in one inside another (Huly QB-1284).
 * @brief A catch of everything around the statement was entered by the unwinding that ends a thread with glibc: it kept it,
 *        and the C++ runtime ended the process -- "exception not rethrown", or std::terminate() at that very entry when the
 *        thread was handling an exception. Where the stack is unwound, what the line held is written, with no mark: such an
 *        unwinding is no exception in flight. Elsewhere the line ends with its thread.
 */
TEST(StdoutLogFallback, AThreadEndsInsideAFieldWhereverItsStatementRuns) {
    using namespace stdout_log_fallback_test;
#ifdef __GLIBC__
    constexpr bool ends_by_unwinding = true;
#else
    constexpr bool ends_by_unwinding = false;
#endif
    for (Level const level : levels)
        for (Place const place : {Place::plain, Place::handler, Place::nested_handlers})
            for (End const end : {End::cancelled, End::exits, End::unwound}) {
                SCOPED_TRACE("level " + std::to_string(static_cast<int>(level)) + ", place " + std::to_string(static_cast<int>(place))
                             + ", end " + std::to_string(static_cast<int>(end)));
                EndingThread      state{level, place, end};
                void             *result = nullptr;
                std::string const out    = captured([&] {
                    pthread_t thread;
                    if (::pthread_create(&thread, nullptr, &EndingThread::run, &state) != 0)
                        throw std::runtime_error("no thread could be made");
                    while (!state.entered.load(std::memory_order_acquire))
                        std::this_thread::yield();
                    if (end == End::cancelled)
                        ::pthread_cancel(thread);
                    ::pthread_join(thread, &result);
                });
                EXPECT_EQ(result, PTHREAD_CANCELED);
                EXPECT_FALSE(state.returned.load()) << "the statement kept the thread's end";
                // The statement of the object destroyed is an info: on the standard output, given before the error stream.
                std::string const ended = level == Level::crit ? "the thread ends [cut]\nkept " : "kept the thread ends [cut]\n";
                EXPECT_EQ(out, ends_by_unwinding || end == End::unwound ? ended : "");
                EXPECT_EQ(captured([&] { log_at(level, 42); }), "kept 42 after\n");
            }
}
#endif

/**
 * @test A field that fails its stream without a throw: the lines before it whole, its own ended where it was cut
 * @brief A failed stream makes every insertion after it a no-op -- the newline too --, and the start of
 *        the line was written unended, continued by the next one. A streambuf with nothing to insert fails it, by the
 *        standard. A complete line before the failure is written whole.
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
 * @brief A named writer collects complete lines, and a
 *        throw after them left its scope -- all were once dropped; each is now written, and its unended tail ended with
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
 * @brief The mark written by a second insertion was a second write of the standard stream, and another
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
 * @brief The writers hand their caller the stream itself, which can be repositioned; a writer that read up
 *        to the put position dropped what lay past it with no trace, where `str()` -- what the writers wrote until
 *        then -- reads to the high-water mark. A text set with `str()` is written too.
 */
TEST(LineWriters, AWriterWritesAllItsStreamHoldsWhereverThePutPositionIs) {
    testing::internal::CaptureStdout();
    (qb::io::cout() << "[writer] 0123456789").seekp(11) << "X\n";
    (qb::io::cout() << "").str("[writer] replaced\n");
    EXPECT_EQ(testing::internal::GetCapturedStdout(), "[writer] 01X\n456789[writer] replaced\n");
}
