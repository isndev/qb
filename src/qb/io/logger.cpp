/**
 * @file qb/io/logger.cpp
 * @brief Implementation of the logging system
 *
 * This file contains the implementation of the logging system for the QB framework.
 * It provides functionality for initializing the logger, setting log levels,
 * and thread-safe console output.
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
 * @ingroup IO
 */

#include <atomic>
#include <cstddef>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <ios>
#include <new>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <qb/io.h>
#include <qb/io/async/coroutine/cancellation.h> // cancelled_error — the one exception NOT reported
#include <qb/io/async/coroutine/task.h>         // declares report_detached_coroutine_exception
#include <qb/io/system/path_octets.h>
#ifdef QB_WITH_LOGGING
namespace {
// nanolog writes every line to a file it may have failed to open, and says nothing: the lines are discarded in
// silence. Whether the open SUCCEEDED is nanolog's answer (nanolog::log_file_opened(), the vendor's one status hook)
// -- that the path exists is not the question: a directory of that name exists and cannot be opened (Huly QB-327).
// One line on qb::io::cerr when it failed; `QB_LOG_*` would route the complaint into the log that is not working.
bool
open_log(std::string const &file_path, uint32_t const roll_MB) {
    nanolog::initialize(nanolog::GuaranteedLogger(), file_path, roll_MB);
    return nanolog::log_file_opened();
}

void
warn_log_not_opened(std::string const &first_roll, char const *const subject, char const *const advice) noexcept {
    try {
        std::error_code cwd_ec;
        const auto      cwd = std::filesystem::current_path(cwd_ec);
        std::string     at  = "<unknown cwd>";
        // As the C library names it, or in UTF-8 where Windows' code page has no name for it (Huly QB-1393).
        if (!cwd_ec && qb::detail::path_octets(cwd, qb::detail::path_reader::watcher, at) != std::errc{})
            at = qb::detail::utf8_name(cwd);
        qb::io::cerr() << "WARNING: qb logging is enabled (QB_WITH_LOGGING) but " << subject << " '" << first_roll
                       << "' could not be opened in '" << at
                       << "' -- every log line is DISCARDED until qb::io::log::init() names a file that opens." << advice << std::endl;
    } catch (...) {
        // Reporting must never become the failure.
    }
}
} // namespace

void
qb::io::log::init(std::string const &file_path, uint32_t const roll_MB) {
    if (!open_log(file_path, roll_MB))
        warn_log_not_opened(file_path + ".1.log", "the log file qb::io::log::init named", "");
}

void
qb::io::log::setLevel(io::log::Level lvl) {
    nanolog::set_log_level(lvl);
}
#endif
// The two destructors below are where a `qb::io::cout() << ...` / `qb::io::cerr() << ...` line is written, and a
// destructor is implicitly noexcept: whatever they throw is std::terminate, BEFORE any try/catch around the statement
// that built the line can see it. Three things can throw there -- the mutex (std::system_error), the copy of the
// buffer (std::bad_alloc), and the write itself when the program enabled exceptions on the standard stream
// (std::cerr.exceptions(std::ios::badbit) with a failing stream) -- and the report paths that write through
// qb::io::cerr exist precisely for the moment something already went wrong (a coroutine's escaped exception).
// Writing a line is best-effort: a line that cannot be written is lost, the process is not
// (Huly QB-388). `ss.view()` would read the text with no copy, but it is not in every libc++ qb supports.
namespace {
// What a line writer writes when it dies (Huly QB-1283): all it holds, then the mark of a cut when it was cut short --
// an exception thrown since the writer was built still in flight where it dies (its statement, or its scope, left by a
// throw), or its stream failed (an inserter could not insert, and every insertion after it -- the newline too -- did
// nothing). Every cut is marked, as nanolog marks a line it cuts: an unended line is ended there with ` [cut]` and a
// newline -- left unended, the next line written would continue it --, and a cut that left no line unended -- before
// anything was written, or right after a newline -- is the line `[cut]` of its own. Nothing is lost without a trace;
// the crash reporters write through cerr when something already went wrong.
// The text and its mark are ONE string, written by ONE insertion -- one write of the standard stream's buffer: written
// in two, another writer of that stream outside qb's lock (printf, a direct std::cerr, the runtime's terminate message)
// could land between a line and its mark and continue the unended line the mark is there to end. What
// writes to the descriptor itself (a sanitizer's report), or a C library that writes an unbuffered stream in pieces (a
// line longer than one of them), can still split it. The text is read out of the stream's buffer into a
// string sized for it -- and for the longest mark when the writer was cut short, decided first: an uncut line is the
// one allocation the copy `ss.str()` was, held inline when short, and a cut one grows nothing on the path where a
// stream fails because its own growth could not be had. Read to the high-water mark, as `str()`
// reads: all the stream holds, whatever a caller's seekp left the put position at. The count of
// exceptions in flight is the thread's: a statement a coroutine left mid-way -- its frame destroyed while suspended --,
// or a writer that lives across a suspension and dies under another unwinding than the one it was built under, is not
// told apart.
std::string
line_to_write(std::stringstream &ss, int const unwinding) try {
    constexpr std::string_view marked = " [cut]\n";
    bool const                 cut    = std::uncaught_exceptions() > unwinding || ss.fail();
    auto *const                buf    = ss.rdbuf();
    std::streamoff const       end    = buf->pubseekoff(0, std::ios_base::end, std::ios_base::out); // the high-water mark
    std::size_t const          held   = end > 0 ? static_cast<std::size_t>(end) : 0;
    std::string                line(held + (cut ? marked.size() : 0), '\0');
    buf->pubseekpos(0, std::ios_base::in);
    std::streamsize const got  = held != 0 ? buf->sgetn(line.data(), static_cast<std::streamsize>(held)) : 0;
    std::size_t const     size = got > 0 ? static_cast<std::size_t>(got) : 0;
    std::string_view      mark;
    if (cut)
        mark = size == 0 || line[size - 1] == '\n' ? marked.substr(1) : marked;
    mark.copy(line.data() + size, mark.size());
    line.resize(size + mark.size());
    return line;
} catch (std::bad_alloc const &) {
    // No room for the line itself: the mark alone, which a string holds in place.
    return "[cut]\n";
}
} // namespace

std::mutex qb::io::cout::io_lock;

qb::io::cout::~cout() {
    try {
        auto const                  line = line_to_write(ss, _unwinding);
        std::lock_guard<std::mutex> lock(io_lock);
        std::cout << line << std::flush;
    } catch (...) {
        // best-effort: the line is lost, never the process
    }
}

std::mutex qb::io::cerr::io_lock;

qb::io::cerr::~cerr() {
    try {
        auto const                  line = line_to_write(ss, _unwinding);
        std::lock_guard<std::mutex> lock(io_lock);
        std::cerr << line << std::flush;
    } catch (...) {
        // best-effort: the line is lost, never the process
    }
}

// Declared in qb/io/async/coroutine/task.h; see the note there for WHEN it is called. Defined
// here, with the `qb::io::cerr` it reports through, so the policy lives in one place and the
// coroutine headers pull in no I/O machinery — the same arrangement as
// `qb::detail::report_unhandled_coroutine_exception` in Actor.cpp, whose text this mirrors so the
// two paths read alike in a log. `QB_LOG_*` is deliberately NOT used: it compiles to nothing
// unless QB_WITH_LOGGING is on, and a message that disappears in ordinary builds is the very
// failure being fixed. Nothing here is on a hot path — reaching it means a coroutine body threw.
void
qb::io::async::report_detached_coroutine_exception(std::exception_ptr ep) noexcept {
    const auto emit = [](char const *const what) {
        qb::io::cerr() << "CRITICAL: a DETACHED qb coroutine let an exception escape, and it was DISCARDED: " << what
                       << " -- it was spawned with no owner (qb::io::async::coro_scheduler().spawn(...)), so nothing "
                          "awaits it and nothing can receive the exception. Catch it in the coroutine body."
                       << std::endl;
    };
    // noexcept, and reached from a coroutine's final_suspend: it must not throw. The outer try
    // also covers a throw out of the inner HANDLER, which the inner catch clauses cannot take.
    try {
        try {
            std::rethrow_exception(ep);
        } catch (qb::io::async::cancelled_error const &) {
            // Cancellation is the teardown protocol, not a failure — the same exemption
            // `actor_coro_wrapper` makes (VirtualCore.h:1728-1736). A `when_any` loser or a
            // cancelled scope must not print a CRITICAL line.
            return;
        } catch (std::exception const &e) {
            // Emit from INSIDE the handler and never carry `e.what()` out of it: MSVC's
            // `rethrow_exception` throws a fresh COPY, so a `char const *` taken out of this
            // block dangles on Windows only — the platform with no CI.
            emit(e.what());
        } catch (...) {
            emit("<exception not derived from std::exception>");
        }
    } catch (...) {
        // Reporting must never become the failure.
    }
}

namespace {
// Every thread's scheduler adds to it at its own teardown, and a reader may be on any thread.
std::atomic<std::size_t> g_abandoned_coroutine_frames{0};
} // namespace

// The same place as the detached-exception report above and its rule, on another channel: one line on
// `stderr` in EVERY build, never `QB_LOG_*` (which compiles to nothing without
// QB_WITH_LOGGING -- the very silence Huly QB-84 removes), and the number kept where a test or an
// operator can read it back after the frames are gone.
void
qb::io::async::report_abandoned_coroutine_frames(std::size_t const count, void const *const scheduler,
                                                 coroutine_abandon_reason const why) noexcept {
    g_abandoned_coroutine_frames.fetch_add(count, std::memory_order_relaxed);
    // The order it was destroyed in, and why its coroutines could not be destroyed in that order.
    char const *order  = "AFTER its thread's event loop (listener::current)";
    char const *reason = "the loop they waited on is gone and nothing can run on that thread any more. Destroy a "
                         "scheduler before its thread's listener";
    switch (why) {
        case coroutine_abandon_reason::loop_gone:
            break;
        case coroutine_abandon_reason::draining:
            order  = "FROM INSIDE one of its own coroutines";
            reason = "one of them is executing. Leave the coroutine before its scheduler goes (exit() in a coroutine "
                     "body ends its thread's listener from inside it)";
            break;
        case coroutine_abandon_reason::foreign_thread:
            order  = "ON ANOTHER THREAD than the one that built it";
            reason = "they wait on that thread's loop, which may be running. Destroy a scheduler on the thread that "
                     "built it (exit() on another thread destroys the ones with static storage there)";
            break;
        case coroutine_abandon_reason::respawning:
            order  = "while its coroutines' destructors kept spawning on it";
            reason = "each teardown pass left it new ones. A coroutine local's destructor must not spawn on, and "
                     "pump, a scheduler that is being destroyed";
            break;
    }
    // One preformatted line, written to `stderr` with `fputs`, in every order: `qb::io::cerr()` locks a mutex that has
    // static storage and goes through `std::cerr`, and this line is printed above all among the destructors of the
    // objects with static storage -- the scheduler destroyed after its thread's loop -- where neither may be there
    // any more. No lock of qb's, no C++ stream, no allocation; nothing here throws (Huly QB-1246).
    char line[768];
    std::snprintf(line, sizeof line,
                  "WARNING: qb coroutine scheduler %p destroyed %s with %zu coroutine(s) it owns -- ABANDONED, not "
                  "destroyed: %s. Process total so far: %zu\n",
                  scheduler, order, count, reason, g_abandoned_coroutine_frames.load(std::memory_order_relaxed));
    std::fputs(line, stderr);
    std::fflush(stderr);
}

std::size_t
qb::io::async::abandoned_coroutine_frames_total() noexcept {
    return g_abandoned_coroutine_frames.load(std::memory_order_relaxed);
}

#ifdef QB_WITH_LOGGING
// WHAT THIS OBJECT DOES, STATED RATHER THAN IMPLIED
// ------------------------------------------------
// `initializer` is a namespace-scope static, so this constructor runs during STATIC
// INITIALISATION — before `main()`, in every binary that links qb-io with QB_WITH_LOGGING
// (QB_WITH_LOGGING defaults ON in qbConfig.cmake). Two visible side effects follow from that, and both are
// deliberate:
//
//   * a log file is created in the process's CURRENT WORKING DIRECTORY. The path is the fixed
//     relative `"./qb"`, to which nanolog appends `.<n>.log` (`FileWriter::open_next` in
//     nanolog.cpp), so the file is `./qb.1.log`. It is emptied when it exists.
//   * nanolog's writer THREAD is started, from the NanoLogger constructor.
//
// Both happen whether or not the program ever logs a line. Calling `qb::io::log::init()` later
// with your own path does not undo them — this file already exists by the time `main()` begins.
// A global object whose constructor runs before this one opens the same log at its first line, or its
// own with `qb::io::log::init()`, which this one then leaves in place (Huly QB-1284).
//
// THE SILENT FAILURE, MADE LOUD
// -----------------------------
// nanolog writes to a file it may have failed to open, so in a read-only working directory -- or
// one holding a DIRECTORY named qb.1.log -- logging is simply discarded. The warning follows the
// OPEN, as nanolog reports it (`open_log` above), never the existence of the path: until 3.3 it
// asked whether `./qb.1.log` existed, and a directory of that name does (Huly QB-327). One line
// on `qb::io::cerr` when the open failed; the constructor stays `noexcept`.
struct LogInitializer {
    static LogInitializer initializer;
    LogInitializer() noexcept {
        if (nanolog::initialize_default() && !nanolog::log_file_opened())
            warn_log_not_opened(std::string{nanolog::default_log_file_path} + ".1.log", "its log file",
                                " qb opens this file during static initialisation, before main(), so run from a writable "
                                "directory or build with QB_WITH_LOGGING=OFF.");
    }
};

LogInitializer LogInitializer::initializer = {};
#endif
