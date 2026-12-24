/*

Distributed under the MIT License (MIT)

    Copyright (c) 2016 Karthik Iyengar

Permission is hereby granted, free of charge, to any person obtaining a copy of
this software and associated documentation files (the "Software"), to deal in the
Software without restriction, including without limitation the rights to
use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
of the Software, and to permit persons to whom the Software is furnished
to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included
in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS
OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

*/

#ifndef NANO_LOG_HEADER_GUARD
#define NANO_LOG_HEADER_GUARD
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <iosfwd>
#include <limits>
#include <memory>
#include <new>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>

namespace nanolog {
// qb fork (Huly QB-1284): a consumer's Debug build often defines DEBUG (Xcode's Debug configuration: DEBUG=1), which
// rewrote this enumerator and every QB_LOG_DEBUG naming it: no translation unit that defines DEBUG compiled <qb/io.h>.
// The enumeration is declared out of the macro's reach, and QB_LOG_DEBUG names the level through log_level_debug.
#pragma push_macro("DEBUG")
#undef DEBUG
enum class LogLevel : uint8_t { DEBUG, VERBOSE, INFO, WARN, CRIT };
inline constexpr LogLevel log_level_debug = LogLevel::DEBUG;
#pragma pop_macro("DEBUG")

// qb fork (Huly QB-1283): a log statement never throws and never waits for memory. A record is built in place and
// pushed without a throw: a field the record cannot hold (memory exhausted) or format (its operator<< threw, or left
// its stream failed) CUTS the line there -- no later field is recorded, and the line ends with what cut it
// (see stringify()) --, and a line the queue cannot take is dropped, counted, and the count written when it can take
// one again (see GuaranteedLogger). Only the evaluation of a field's own expression -- the caller's code -- can still
// throw out of a statement. qb fork (Huly QB-1284): what ends a thread is no exception: where the C library unwinds a
// cancelled thread's stack -- glibc's pthread_cancel(), pthread_exit() --, that unwinding goes through a statement whose
// field's operator<< it caught, in a catch block too, and the line is not logged. (From a destructor that another
// unwinding runs none can go on, whatever the destructor calls: C++ ends the process.)
class NanoLogLine {
public:
    NanoLogLine(LogLevel level, char const *file, char const *function, uint32_t line) noexcept;
    ~NanoLogLine() = default;

    NanoLogLine(NanoLogLine &&)            = default;
    NanoLogLine &operator=(NanoLogLine &&) = default;

    void stringify(std::ostream &os);

    // qb fork (Huly QB-1284): how many log lines this record stands for: 1, or N for the logger's own that says N were
    // dropped.
    std::uint64_t lines() const noexcept;

    // qb fork (Huly QB-1284): not noexcept, nor its specializations below, though no exception leaves it: a noexcept would
    // stop a cancelled thread's unwinding, and end the process; and a program's own specialization, written without one,
    // would not compile.
    template <typename T>
    NanoLogLine &
    operator<<(T const &data) {
        if (is_cut())
            return *this; // cut: its operator<< is not run for a field that would not be recorded
        Handled handled;
        try {
            Handled::Leaving   leaving{handled};
            std::ostringstream os;
            os << data;
            if (os)
                *this << os.str();
            else // the stream's own verdict: an exception its inserter caught, or a value it could not insert
                cut(cut_format);
            leaving.unwound = false;
        } catch (std::bad_alloc const &) {
            cut(cut_memory);
        } catch (...) {
            if (std::current_exception() == nullptr) {
                // no C++ exception: the thread is being ended, and a catch that kept that would end the process
                Handled::resume();
                throw;
            }
            cut(cut_format);
        }
        return *this;
    }

    // qb fork (Huly QB-366): a char ARRAY is copied into the record, up to its first NUL and never past its end -- the
    // record is written out later, on the writer thread. Every `const char (&)[N]` used to be stored as a POINTER, the
    // form meant for string literals, which the type cannot tell from a char buffer filled by snprintf, a const local
    // array or an array member: the writer read them after they had changed or died. Borrowing static text is
    // explicit: `string_literal_t`, below.
    // The copy is written inline, by append_text (Huly QB-1004): for a literal the compiler knows the length and the
    // bytes, so the field is a few stores -- what the borrowed pointer cost -- and no call. The length is read in the
    // form every compiler folds for a literal: an array whose last byte is NUL (a literal always, and the compiler
    // knows it) is measured by strlen, which stops inside the array -- g++ and MSVC both fold it, where MSVC calls
    // memchr for char_traits::find; only an array whose last byte is not NUL is searched, bounded by its N bytes.
    template <size_t N>
    NanoLogLine &
    operator<<(const char (&arg)[N]) noexcept {
        static_assert(N > 0, "an array has at least one element");
        size_t length;
        if (arg[N - 1] == '\0') {
            length = std::char_traits<char>::length(arg);
        } else {
            char const *const nul = std::char_traits<char>::find(arg, N, '\0');
            length                = nul ? static_cast<size_t>(nul - arg) : N;
        }
        append_text(arg, length);
        return *this;
    }

    // Text of STATIC storage duration, borrowed: the record stores the pointer and the writer thread reads the text
    // when it writes the record out, so the caller vouches that it outlives the logger (a string literal does).
    struct string_literal_t {
        explicit string_literal_t(char const *s)
            : m_s(s) {}
        char const *m_s;
    };

    NanoLogLine &
    operator<<(string_literal_t arg) noexcept {
        append_scalar(arg, tag_literal);
        return *this;
    }

private:
    // A field on the wire is its type tag, then its value: the tag is the index of the type in nanolog.cpp's
    // SupportedTypes (asserted there), which stringify() switches on when the writer thread decodes the record. A text
    // field (Huly QB-367) is tag_text, its length on 32 bits, then exactly that many bytes.
    enum Tag : uint8_t { tag_char = 0, tag_uint32 = 1, tag_uint64 = 2, tag_int32 = 3, tag_int64 = 4, tag_double = 5, tag_literal = 6, tag_text = 7 };
    static constexpr size_t text_field_overhead = 1 + sizeof(uint32_t);
#ifdef NANOLOG_TEST_TEXT_FIELD // qb fork (Huly QB-1284): a test's, whose texts of several fields then take no 4 GiB
    static constexpr size_t max_text_field = NANOLOG_TEST_TEXT_FIELD;
#else
    static constexpr size_t max_text_field = std::numeric_limits<uint32_t>::max();
#endif

    // Out of line, in nanolog.cpp: the two writers that grow the buffer first, and the decoder. qb fork (Huly QB-1283):
    // the buffer grows -- or the record is cut, memory exhausted -- without a throw.
    void encode_scalar(void const *value, size_t size, Tag tag) noexcept;
    void encode_c_string(char const *arg, size_t length) noexcept;
    void stringify(std::ostream &os, char *start, char const *const end);

    // qb fork (Huly QB-1284): the exceptions the thread is handling where the statement runs -- in a catch block --, out of
    // the C++ runtime's sight from the moment an unwinding leaves the field until it leaves the statement. The unwinding
    // that ends a thread enters the statement's catch of everything as it enters any, and every runtime that has one ends
    // the process at that entry when the thread is handling an exception already. The field itself still sees them.
    struct Handled {
        void *exceptions = nullptr; // the runtime's stack of them, once set aside

        ~Handled() {
            if (exceptions != nullptr)
                put_back(exceptions);
        }

        // In the try block, before all it holds: destroyed last there, just before a handler is entered.
        struct Leaving {
            Handled &handled;
            bool     unwound = true;

            ~Leaving() {
                if (unwound)
                    handled.exceptions = set_aside();
            }
        };

        // In nanolog.cpp. resume() goes on with the unwinding the catch got, where `throw;` does not; it returns elsewhere.
        static void *set_aside() noexcept;
        static void  put_back(void *exceptions) noexcept;
        static void  resume();
    };

    // qb fork (Huly QB-1283): why the record was cut, which stringify() writes at its end. A cut record takes no field.
    // qb fork (Huly QB-1284): the reason is its capacity, which nothing else needs any more: under the size of every
    // record, so every inline path below goes out of line, where the cut is read.
    enum Cut : size_t { cut_memory = 0, cut_format = 1 };

    bool
    is_cut() const noexcept {
        return m_buffer_size <= cut_format;
    }

    // Of a record that is not: the one that is takes nothing that could cut it again.
    void
    cut(Cut why) noexcept {
        m_buffer_size = why;
    }

    char *
    cursor() noexcept {
        return (m_heap_buffer ? m_heap_buffer.get() : m_stack_buffer) + m_bytes_used;
    }

    // The fast paths (Huly QB-1004): a field the buffer holds is written here, inline in the caller -- a capacity
    // check, the tag, the value -- so a scalar is a few stores and a literal's copy a few more (the compiler knows its
    // length and its bytes). A field the buffer cannot hold goes out of line, where the buffer grows; so does a text
    // past 4 GiB, written as consecutive fields. An empty text writes no field, as there.
    template <typename Arg>
    void
    append_scalar(Arg const &arg, Tag tag) noexcept {
        static_assert(std::is_trivially_copyable_v<Arg>, "a scalar field is its bytes");
        if (m_bytes_used + 1 + sizeof(Arg) <= m_buffer_size) [[likely]] {
            char *const b = cursor();
            b[0]          = static_cast<char>(tag);
            std::memcpy(b + 1, &arg, sizeof(Arg));
            m_bytes_used += 1 + sizeof(Arg);
        } else {
            encode_scalar(&arg, sizeof(Arg), tag);
        }
    }

    void
    append_text(char const *text, size_t length) noexcept {
        if (length == 0)
            return;
        if (length <= max_text_field && m_bytes_used + text_field_overhead + length <= m_buffer_size) [[likely]] {
            char *const    b     = cursor();
            uint32_t const field = static_cast<uint32_t>(length);
            b[0]                 = static_cast<char>(tag_text);
            std::memcpy(b + 1, &field, sizeof(field));
            std::memcpy(b + text_field_overhead, text, length);
            m_bytes_used += text_field_overhead + length;
        } else {
            encode_c_string(text, length);
        }
    }

private:
    size_t                  m_bytes_used;
    size_t                  m_buffer_size; // qb fork (Huly QB-1284): or the reason of its cut (see Cut)
    std::unique_ptr<char[]> m_heap_buffer;
    char                    m_stack_buffer[256 - 2 * sizeof(size_t) - sizeof(decltype(m_heap_buffer)) - 8 /* Reserved */];
};

// The fields the record encodes directly -- the rest go through the ostringstream of the primary template. Inline, so
// that a field is written in the caller (Huly QB-1004); they were defined in nanolog.cpp, a call per field.
template <>
inline NanoLogLine &
NanoLogLine::operator<< <char>(char const &arg) {
    append_scalar(arg, tag_char);
    return *this;
}
template <>
inline NanoLogLine &
NanoLogLine::operator<< <int32_t>(int32_t const &arg) {
    append_scalar(arg, tag_int32);
    return *this;
}
template <>
inline NanoLogLine &
NanoLogLine::operator<< <uint32_t>(uint32_t const &arg) {
    append_scalar(arg, tag_uint32);
    return *this;
}
template <>
inline NanoLogLine &
NanoLogLine::operator<< <int64_t>(int64_t const &arg) {
    append_scalar(arg, tag_int64);
    return *this;
}
template <>
inline NanoLogLine &
NanoLogLine::operator<< <uint64_t>(uint64_t const &arg) {
    append_scalar(arg, tag_uint64);
    return *this;
}
template <>
inline NanoLogLine &
NanoLogLine::operator<< <double>(double const &arg) {
    append_scalar(arg, tag_double);
    return *this;
}
// A C string is copied up to its NUL; a null pointer writes nothing.
template <>
inline NanoLogLine &
NanoLogLine::operator<< <char const *>(char const *const &arg) {
    if (arg != nullptr)
        append_text(arg, std::strlen(arg));
    return *this;
}
template <>
inline NanoLogLine &
NanoLogLine::operator<< <char *>(char *const &arg) {
    if (arg != nullptr)
        append_text(arg, std::strlen(arg));
    return *this;
}
template <>
inline NanoLogLine &
NanoLogLine::operator<< <std::string>(std::string const &arg) {
    append_text(arg.data(), arg.size());
    return *this;
}
template <>
inline NanoLogLine &
NanoLogLine::operator<< <std::string_view>(std::string_view const &arg) {
    append_text(arg.data(), arg.size());
    return *this;
}

struct NanoLog {
    /*
     * Ideally this should have been operator+=
     * Could not get that to compile, so here we are...
     */
    bool operator==(NanoLogLine &) noexcept; // qb fork (Huly QB-1283): pushes without a throw (see GuaranteedLogger)
};

void set_log_level(LogLevel level) noexcept;

bool is_logged(LogLevel level) noexcept;

/*
 * Non guaranteed logging. Uses a ring buffer to hold log lines.
 * When the ring gets full, the previous log line in the slot will be dropped.
 * Does not block producer even if the ring buffer is full.
 * qb fork (Huly QB-1284): what an overrun leaves in the ring, its newest lines, is written in their order -- as soon as
 * the writer thread comes to them, and at exit.
 * ring_buffer_size_mb - LogLines are pushed into a mpsc ring buffer whose size
 * is determined by this parameter. Since each LogLine is 256 bytes,
 * ring_buffer_size = ring_buffer_size_mb * 1024 * 1024 / 256
 * qb fork (Huly QB-368): at least 1 MB, at most 1048575 MB, under 2^32 items: initialize() refuses a larger ring with
 * std::length_error before it allocates the ring's slots.
 */
struct NonGuaranteedLogger {
    NonGuaranteedLogger(uint32_t ring_buffer_size_mb_)
        : ring_buffer_size_mb(ring_buffer_size_mb_) {}
    uint32_t ring_buffer_size_mb;
};

/*
 * Provides a guarantee log lines will not be dropped -- qb fork (Huly QB-1207): with exceptions (see initialize()
 * below): a record still being written when its logger is stopped (replaced, or at exit), and those after it, unless
 * a later initialize() takes that logger back; a line logged after the exit drain; and what is queued or unflushed at
 * exit when that drain is skipped. qb fork (Huly QB-1283): and a line logged while the memory of the queue's next
 * buffer (8 MiB of records and 128 KiB of write flags, allocated when one fills) cannot be had: that line is dropped
 * and counted -- the push never throws, and never waits for an allocation that failed -- and the next line that can
 * allocate that buffer writes the count as one of its first lines, at CRIT (a count line dropped in its turn puts its
 * count back). The queue wedged there: the allocation's std::bad_alloc left it
 * full for good, and every later push, on any thread, spun for ever. A roll of the log file whose next file cannot be
 * opened -- no descriptor left (qb fork, Huly QB-1284), no memory -- keeps writing into the current file, and is tried
 * again 64 KiB further, until it can be: it ended the log, or the program. qb fork (Huly QB-1284), for either queue: a
 * line the log file does not take -- its disk or its quota full -- is dropped and counted, at one attempt to write a line,
 * and the file, once it takes a line again, first says how many, at CRIT, where they are missing: after the end of the
 * one it took in part, marked [cut]. After a write that fails for any other reason (its descriptor closed, its server gone,
 * an input/output error), a file that holds a line is left for the next one, which the line goes to: the next is left in
 * its turn only after it took a line. When the logger stops it tries a last time to say how many. It made a next file for
 * each line, or ended the log.
 */
struct GuaranteedLogger {};

/*
 * Ensure initialize() is called prior to any log statements -- qb fork (Huly QB-1284): or the first one opens the default
 * log (see initialize_default()).
 * log_directory - where to create the logs. For example - "/tmp/"
 * log_file_name - root of the file name. For example - "nanolog"
 * This will create log files of the form -
 * /tmp/nanolog.1.log
 * /tmp/nanolog.2.log
 * etc.
 * log_file_roll_size_mb - mega bytes after which we roll to next log file.
 * qb fork (Huly QB-1207): initialize() may be called again, from any thread, while other threads log. It publishes
 * the new logger first and then stops the one it replaces, which writes what it already holds -- every record up to
 * the first one a thread is still writing -- and closes its file before initialize() returns. Give the new logger
 * another path: the same path is truncated by the new file. A replaced logger is never freed -- a thread still
 * inside a log statement may finish into it -- but kept, with its queue (a GuaranteedLogger's 8 MiB buffer, touched
 * where it was written, and its 128 KiB of write flags, or a ring, all of it), and taken back by a later
 * initialize() for the same queue (a GuaranteedLogger, or a ring of the same size), the one stopped longest ago
 * first: a process holds at most two loggers per queue it asks for. The records it still held -- the late one and
 * those after it -- are written by that later call, into its file, and lost if none comes. At exit the published
 * logger is stopped the same way (unless another thread holds nanolog's lock then, inside initialize() or
 * log_file_opened(); and with qb-io's statics in a Windows DLL -- qb-io built as one, or linked into one -- the
 * writer thread is gone by then, so nothing is drained, as before), and a line logged after that is not written; a
 * thread that keeps logging faster than the writer holds exit in that drain, as before. qb fork (Huly QB-1246): in a
 * child of fork() that does not exec, a logger its parent created -- whose writer thread runs in the parent -- is
 * stopped without a join, its queue and its file left as copied, and never taken back; the child holds its parent's
 * loggers beside its own, with all they hold -- the parent's writer thread owns no memory, so LeakSanitizer finds
 * nothing of it lost in the child. Call initialize() in the child before it logs: a line logged into an inherited
 * logger is never written, stays in memory, and can block for ever if the fork caught the parent's writer, or another
 * of its logging threads, inside the queue's lock; initialize() itself waits for ever if the fork caught another of the
 * parent's threads inside initialize() or log_file_opened(). A child of vfork() must _exit().
 */
void initialize(GuaranteedLogger gl, std::filesystem::path const &log_file_path, uint32_t log_file_roll_size_mb);
void initialize(NonGuaranteedLogger ngl, std::filesystem::path const &log_file_path, uint32_t log_file_roll_size_mb);

/*
 * qb fork (Huly QB-1284): the default log -- a GuaranteedLogger on default_log_file_path, `./qb.1.log` its first file --,
 * opened unless there is a logger already. qb-io calls it during static initialisation; so does a line logged before
 * that, or before the program's own initialize(): the constructor of a global object may run first -- their order from one
 * translation unit to another is the linker's -- and its line went through a null pointer. The line is kept, not dropped:
 * whether it is logged does not hang on the order of a link line, and the file is one the process opens anyway. A logger
 * such a constructor initialize()d itself stays: the default one does not replace it, and is not opened. True when the
 * published logger is the default one. Throws as initialize() does.
 */
inline constexpr char     default_log_file_path[]       = "./qb";
inline constexpr uint32_t default_log_file_roll_size_mb = 512;
bool                      initialize_default();

/*
 * qb fork (Huly QB-327): whether the log file of the last initialize() -- its first roll, <log_file_path>.1.log, which
 * initialize() opens before it returns -- was OPENED. False before any initialize(). A file that cannot be opened (a
 * read-only directory, a directory of that name) leaves every line logged through it discarded. qb fork (Huly
 * QB-1207): on a thread that called initialize(), the answer is that thread's last call, whatever another thread
 * initialized since; on any other thread, the published logger's. qb fork (Huly QB-1246): in a child of fork(), a call
 * its thread made in the parent does not count, and an inherited logger answers false (it writes nothing there); that
 * answer takes nanolog's lock, so it waits for ever when the fork caught another of the parent's threads holding it.
 */
bool log_file_opened();

} // namespace nanolog

#define NANO_LOG(LEVEL) nanolog::NanoLog() == nanolog::NanoLogLine(LEVEL, __FILE__, __func__, __LINE__)
// The macros qb's own 127 call sites use. They are QB_-prefixed since 3.0.0: `LOG_INFO`,
// `LOG_DEBUG` and `LOG_CRIT` are also POSIX <syslog.h> names, and this header reaches every
// consumer of <qb/io.h>, <qb/main.h>, <qb/actor.h> and every qbm umbrella -- so the unprefixed
// spellings used to REPLACE a consumer's own, with zero warnings under the -isystem line qb's
// CMake package exports (measured: the consumer's LOG_INFO stopped being called, silently).
// The unprefixed names still work; qb/io.h defines them as aliases, guarded so that a consumer
// who has their own keeps theirs.
#ifdef QB_WITH_LOGGING
#define QB_LOG_DEBUG(X) (void) (nanolog::is_logged(nanolog::log_level_debug) && NANO_LOG(nanolog::log_level_debug) << X)
#define QB_LOG_VERB(X) (void) (nanolog::is_logged(nanolog::LogLevel::VERBOSE) && NANO_LOG(nanolog::LogLevel::VERBOSE) << X)
#define QB_LOG_INFO(X) (void) (nanolog::is_logged(nanolog::LogLevel::INFO) && NANO_LOG(nanolog::LogLevel::INFO) << X)
#define QB_LOG_WARN(X) (void) (nanolog::is_logged(nanolog::LogLevel::WARN) && NANO_LOG(nanolog::LogLevel::WARN) << X)
#define QB_LOG_CRIT(X) (void) (nanolog::is_logged(nanolog::LogLevel::CRIT) && NANO_LOG(nanolog::LogLevel::CRIT) << X)
#endif
#endif /* NANO_LOG_HEADER_GUARD */
