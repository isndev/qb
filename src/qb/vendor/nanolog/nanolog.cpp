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

#include "nanolog.h"
#include <algorithm>
#include <atomic>
#include <new> // std::align_val_t for the over-aligned ring allocation
#include <cerrno> // qb fork (Huly QB-1284): why a log file did not take a line
#include <chrono>
#include <cstddef>
#include <cstring>
#include <ctime>
#include <limits>
#include <locale>
#include <mutex> // qb fork (Huly QB-1207)
#include <qb/system/cpu.h> // qb fork (Huly QB-1376): spin_loop_pause
#include <qb/system/time.h>
#include <qb/utility/branch_hints.h>
#include <qb/utility/build_macros.h>
#include <ostream>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <system_error> // qb fork (Huly QB-1246): the writer thread's start and join errors
#include <thread>
#include <tuple>
#include <utility>
#include <fcntl.h> // qb fork (Huly QB-1284), with the next four: a log file is a descriptor (see SystemFile)
#include <sys/stat.h>
#ifdef _WIN32
#include <io.h>
#include <memory> // qb fork (Huly QB-1331), with <windows.h>: the end of a writer thread (see WriterThread)
#include <share.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <pthread.h> // qb fork (Huly QB-1246): pthread_atfork, and the writer thread
#include <unistd.h>
#endif

#ifndef NANOLOG_TEST_HOOK
#define NANOLOG_TEST_HOOK(phase, index) ((void) 0)
#endif
// qb fork (Huly QB-1284): what opens and writes a log file: a test names a class of its own, whose calls fail as a full
// disk's or a process's at its descriptor limit do.
#ifndef NANOLOG_TEST_FILE
#define NANOLOG_TEST_FILE SystemFile
#endif
// qb fork (Huly QB-1415): how a thread that waits for another one's Buffer gives its CPU up: a test counts it.
#ifndef NANOLOG_TEST_YIELD
#define NANOLOG_TEST_YIELD() std::this_thread::yield()
#endif

namespace {

// qb fork (Huly QB-1246): how many fork()s separate this process from the one that loaded nanolog, counted in each
// child by a pthread_atfork handler that only increments an integer -- it takes no lock (Huly QB-1193). fork() copies
// the calling thread only: a logger records the generation its writer thread started in, and a child, one generation
// further, never joins, drains or takes back a logger of its parent. Registered by the first call, which comes before
// any logger exists; a generation, unlike a process id, is never reused. Windows has no fork(): always 0. Not counted:
// a child of _Fork() or of a raw clone (no handler runs), and every child if pthread_atfork failed -- the old behaviour.
std::atomic<unsigned long> fork_generation{0};

#ifndef _WIN32
void
count_fork_in_child() noexcept {
    fork_generation.fetch_add(1, std::memory_order_relaxed);
}
#endif

unsigned long
current_fork_generation() noexcept {
#ifndef _WIN32
    static bool const counted = ::pthread_atfork(nullptr, nullptr, &count_fork_in_child) == 0;
    (void) counted;
#endif
    return fork_generation.load(std::memory_order_relaxed);
}

/* Returns microseconds since epoch -- qb fork (Huly QB-1283): a SIGNED count, under 0 for a clock before
 * 1970, carried in the record's unsigned field as its two's complement; format_timestamp() reads it back as signed. */
uint64_t
timestamp_now() noexcept {
    return static_cast<uint64_t>(qb::unix_micros(qb::wall_now()));
}

/* I want [2016-10-13 00:01:23.528514] */
void
format_timestamp(std::ostream &os, uint64_t timestamp) {
    // The next 3 lines do not work on MSVC!
    // auto duration = std::chrono::microseconds(timestamp);
    // std::chrono::high_resolution_clock::time_point time_point(duration);
    // std::time_t time_t = std::chrono::high_resolution_clock::to_time_t(time_point);
    // qb fork (Huly QB-1283): the count is the two's complement of a signed one (timestamp_now()), and
    // the second that CONTAINS the instant is a floor, the microseconds what is left of it, never under 0. Divided as
    // unsigned, a clock one microsecond before 1970 printed [586524-01-19 08:01:49.551615] -- and through strftime(),
    // before, the Microsoft C library ended the process on that year (it takes none past 9999).
    const auto   count       = static_cast<std::int64_t>(timestamp);
    std::int64_t seconds     = count / 1000000;
    std::int64_t microsecond = count % 1000000;
    if (microsecond < 0) {
        microsecond += 1000000;
        --seconds;
    }
    // qb fork (Huly QB-1283): exact on every platform qb supports -- x86-64 and arm64 Linux, macOS and
    // Windows, whose time_t is 64 bits (Microsoft's unless _USE_32BIT_TIME_T, which no qb build defines); a 32-bit one
    // would cut the seconds of years past 2038 or before 1901 here.
    std::time_t const time_t = static_cast<std::time_t>(seconds); // qb fork (Huly QB-1207), with the next lines
    // qb fork (Huly QB-1207): two writer threads can format at once -- a replaced logger's last drain and the new
    // logger's writer -- so the breakdown is qb's re-entrant one: std::gmtime returns one static object on glibc.
    std::tm gmtime{};
    (void) qb::safe_gmtime(time_t, gmtime);
    // qb fork (Huly QB-1283): the breakdown's fields are printed here -- the bytes strftime()'s
    // "%Y-%m-%d %T." gives them for the years 1970 to 9999, where every C library writes the same, and outside them
    // the text qb-io-test-unit-nanolog-record pins as written. strftime() is the C library's door to the time zone: on
    // macOS this writer thread's first one opened /etc/localtime and /var/db/timezone/zoneinfo/posixrules and closed
    // them (an open() interposer in qb's macOS CI; Apple's strftime() calls tzset(), read in its source),
    // for a line that prints UTC and needs none of it. The text is 23 characters at most (the year -290308,
    // the first a signed count of microseconds names); the buffer holds what six ints can print at their widest,
    // which is all a compiler can be told (-Wformat-truncation), and the microseconds' what a long long can.
    char buffer[80];
    snprintf(buffer, sizeof buffer, "%04d-%02d-%02d %02d:%02d:%02d.", gmtime.tm_year + 1900, gmtime.tm_mon + 1, gmtime.tm_mday,
             gmtime.tm_hour, gmtime.tm_min, gmtime.tm_sec);
    char microseconds[24];
    snprintf(microseconds, sizeof microseconds, "%06lld", static_cast<long long>(microsecond));
    os << '[' << buffer << microseconds << ']';
}

// qb fork (Huly QB-1284): kept as bytes and a flag, zero until the thread's first record: a thread_local with a
// constructor is read through a second thread-local variable, the compiler's guard, at every record.
std::thread::id
this_thread_id() noexcept {
    static_assert(std::is_trivially_copyable_v<std::thread::id>);
    struct Known {
        unsigned char id[sizeof(std::thread::id)];
        bool          known;
    };
    static constinit thread_local Known current{};
    std::thread::id                     id;
    if (!current.known) [[unlikely]] {
        id = std::this_thread::get_id();
        std::memcpy(current.id, &id, sizeof(id));
        current.known = true;
    } else {
        std::memcpy(&id, current.id, sizeof(id));
    }
    return id;
}

template <typename T, typename Tuple>
struct TupleIndex;

template <typename T, typename... Types>
struct TupleIndex<T, std::tuple<T, Types...>> {
    static constexpr const std::size_t value = 0;
};

template <typename T, typename U, typename... Types>
struct TupleIndex<T, std::tuple<U, Types...>> {
    static constexpr const std::size_t value = 1 + TupleIndex<T, std::tuple<Types...>>::value;
};

} // anonymous namespace

namespace nanolog {
typedef std::tuple<char, uint32_t, uint64_t, int32_t, int64_t, double, NanoLogLine::string_literal_t, char *> SupportedTypes;

char const *
to_string(LogLevel loglevel) {
    switch (loglevel) {
        case log_level_debug: // qb fork (Huly QB-1284): a DEBUG macro of the build rewrites LogLevel::DEBUG
            return "DEBUG";
        case LogLevel::VERBOSE:
            return "VERB";
        case LogLevel::INFO:
            return "INFO";
        case LogLevel::WARN:
            return "WARN";
        case LogLevel::CRIT:
            return "CRIT";
    }
    return "XXXX";
}

namespace {
// What NanoLogLine's constructor writes before the first field.
constexpr std::size_t header_size =
    sizeof(uint64_t) + sizeof(std::thread::id) + 2 * sizeof(NanoLogLine::string_literal_t) + sizeof(uint32_t) + sizeof(LogLevel);

template <typename T>
char *
put(char *b, T const &value) {
    std::memcpy(b, &value, sizeof(T));
    return b + sizeof(T);
}
} // namespace

NanoLogLine::NanoLogLine(LogLevel level, char const *file, char const *function, uint32_t line) noexcept
    : m_bytes_used(0)
    , m_buffer_size(sizeof(m_stack_buffer)) {
    // The header, straight into the stack buffer -- a new record has no heap buffer, and the header always fits -- in
    // the order stringify(std::ostream &) reads it back (Huly QB-1004: it was six encodes, each selecting the buffer).
    static_assert(header_size <= sizeof(m_stack_buffer), "the record header fits the stack buffer");
    char *b      = m_stack_buffer;
    b            = put(b, timestamp_now());
    b            = put(b, this_thread_id());
    b            = put(b, string_literal_t(file));
    b            = put(b, string_literal_t(function));
    b            = put(b, line);
    b            = put(b, level);
    m_bytes_used = static_cast<size_t>(b - m_stack_buffer);
}

void
NanoLogLine::stringify(std::ostream &os) {
    char             *b   = !m_heap_buffer ? m_stack_buffer : m_heap_buffer.get();
    char const *const end = b + m_bytes_used;
    uint64_t          timestamp;
    std::memcpy(&timestamp, b, sizeof(timestamp));
    b += sizeof(uint64_t);
    std::thread::id threadid;
    std::memcpy(&threadid, b, sizeof(threadid));
    b += sizeof(std::thread::id);
    // string_literal_t file = *reinterpret_cast < string_literal_t * >(b);
    b += sizeof(string_literal_t);
    string_literal_t function(nullptr);
    std::memcpy(&function, b, sizeof(function));
    b += sizeof(string_literal_t);
    uint32_t line;
    std::memcpy(&line, b, sizeof(line));
    b += sizeof(uint32_t);
    LogLevel loglevel;
    std::memcpy(&loglevel, b, sizeof(loglevel));
    b += sizeof(LogLevel);

    format_timestamp(os, timestamp);

    os << '[' << to_string(loglevel) << ']' << '[' << threadid << ']'
       << '['
       //<< file.m_s << ':'
       << function.m_s << ':' << line << "] ";

    stringify(os, b, end);

    // qb fork (Huly QB-1283): a record cut short says so, and why -- what it holds is the line up to the cut.
    if (m_buffer_size == cut_memory)
        os << " [cut: memory exhausted]";
    else if (m_buffer_size == cut_format)
        os << " [cut: a field could not be formatted]";

    os << std::endl;

    if (loglevel >= LogLevel::CRIT)
        os.flush();
}

template <typename Arg>
char *
decode(std::ostream &os, char *b, Arg *) {
    Arg arg;
    std::memcpy(&arg, b, sizeof(arg));
    os << arg;
    return b + sizeof(Arg);
}

template <>
char *
decode(std::ostream &os, char *b, NanoLogLine::string_literal_t *) {
    NanoLogLine::string_literal_t s(nullptr);
    std::memcpy(&s, b, sizeof(s));
    os << s.m_s;
    return b + sizeof(NanoLogLine::string_literal_t);
}

// A text field: its 32-bit length, then exactly that many bytes, NUL bytes included (see encode_c_string).
template <>
char *
decode(std::ostream &os, char *b, char **) {
    uint32_t length;
    std::memcpy(&length, b, sizeof(length));
    b += sizeof(length);
    os.write(b, static_cast<std::streamsize>(length));
    return b + length;
}

void
NanoLogLine::stringify(std::ostream &os, char *start, char const *const end) {
    if (start == end)
        return;

    int type_id = static_cast<int>(*start);
    start++;

    switch (type_id) {
        case 0:
            stringify(os, decode(os, start, static_cast<std::tuple_element<0, SupportedTypes>::type *>(nullptr)), end);
            return;
        case 1:
            stringify(os, decode(os, start, static_cast<std::tuple_element<1, SupportedTypes>::type *>(nullptr)), end);
            return;
        case 2:
            stringify(os, decode(os, start, static_cast<std::tuple_element<2, SupportedTypes>::type *>(nullptr)), end);
            return;
        case 3:
            stringify(os, decode(os, start, static_cast<std::tuple_element<3, SupportedTypes>::type *>(nullptr)), end);
            return;
        case 4:
            stringify(os, decode(os, start, static_cast<std::tuple_element<4, SupportedTypes>::type *>(nullptr)), end);
            return;
        case 5:
            stringify(os, decode(os, start, static_cast<std::tuple_element<5, SupportedTypes>::type *>(nullptr)), end);
            return;
        case 6:
            stringify(os, decode(os, start, static_cast<std::tuple_element<6, SupportedTypes>::type *>(nullptr)), end);
            return;
        case 7:
            stringify(os, decode(os, start, static_cast<std::tuple_element<7, SupportedTypes>::type *>(nullptr)), end);
            return;
    }
}

namespace {
// qb fork (Huly QB-1283): where a record's next field goes, its `bytes` bytes counted in `used` -- in a larger buffer when
// the record's does not hold them, as is nearly always so here. Null when that one cannot be allocated: the record's buffer
// and `used` stand, and cut() writes over the capacity it never had. qb fork (Huly QB-1284): inline in the two writers
// below -- as a call it saved and restored registers that a long text did not pay for in 3.3.
QB_GNU_ALWAYS_INLINE char *
make_room(size_t const bytes, size_t &used, size_t &capacity, std::unique_ptr<char[]> &heap, char *const stack) noexcept {
    char *const  own      = heap.get();
    size_t const before   = used;
    size_t const required = before + bytes;
    if (required <= capacity) [[unlikely]] {
        used = required;
        return (own ? own : stack) + before;
    }
    capacity = std::max(own ? 2 * capacity : size_t{512}, required);
    char *larger;
    try {
        NANOLOG_TEST_HOOK(allocating, 2);
        larger = new char[capacity];
    } catch (...) { // std::bad_alloc
        return nullptr;
    }
    used = required;
    (void) heap.release(); // `own`, read below, then freed
    heap.reset(larger);
    std::memcpy(larger, own ? own : stack, before);
    delete[] own;
    return larger + before;
}
} // namespace

// The out-of-line writer of a scalar field: the buffer could not hold it (append_scalar, nanolog.h).
void
NanoLogLine::encode_scalar(void const *value, size_t size, Tag tag) noexcept {
    // The header's tags are the indices of SupportedTypes, which stringify() switches on.
    static_assert(TupleIndex<char, SupportedTypes>::value == tag_char, "tag_char");
    static_assert(TupleIndex<uint32_t, SupportedTypes>::value == tag_uint32, "tag_uint32");
    static_assert(TupleIndex<uint64_t, SupportedTypes>::value == tag_uint64, "tag_uint64");
    static_assert(TupleIndex<int32_t, SupportedTypes>::value == tag_int32, "tag_int32");
    static_assert(TupleIndex<int64_t, SupportedTypes>::value == tag_int64, "tag_int64");
    static_assert(TupleIndex<double, SupportedTypes>::value == tag_double, "tag_double");
    static_assert(TupleIndex<string_literal_t, SupportedTypes>::value == tag_literal, "tag_literal");
    static_assert(TupleIndex<char *, SupportedTypes>::value == tag_text, "tag_text");
    if (is_cut())
        return; // qb fork (Huly QB-1283): a cut record takes no field
    char *const b = make_room(1 + size, m_bytes_used, m_buffer_size, m_heap_buffer, m_stack_buffer);
    if (b == nullptr) {
        cut(cut_memory);
        return;
    }
    b[0] = static_cast<char>(tag);
    std::memcpy(b + 1, value, size);
}

// qb fork (Huly QB-367): a text field is its type tag, its length on 32 bits, then its bytes -- all of them, NUL bytes
// included. It was NUL-terminated and decoded up to the first NUL, so a std::string holding one cut the record there
// and the decoder read the rest of the text as type tags. A text past 4 GiB is written as consecutive fields, which
// read back as the same bytes. Out of line: the buffer could not hold the field (append_text, nanolog.h).
void
NanoLogLine::encode_c_string(char const *arg, size_t length) noexcept {
    if (length > max_text_field) [[unlikely]] {
        encode_c_string(arg, max_text_field);
        encode_c_string(arg + max_text_field, length - max_text_field);
        return;
    }
    if (is_cut())
        return; // qb fork (Huly QB-1283): a cut record takes no field
    char *const b = make_room(text_field_overhead + length, m_bytes_used, m_buffer_size, m_heap_buffer, m_stack_buffer);
    if (b == nullptr) {
        cut(cut_memory); // the text's earlier fields, past 4 GiB, stand: the line says where it was cut
        return;
    }
    auto const field = static_cast<uint32_t>(length);
    b[0]             = static_cast<char>(tag_text);
    std::memcpy(b + 1, &field, sizeof(field));
    std::memcpy(b + text_field_overhead, arg, length);
}

namespace {
// qb fork (Huly QB-1283): the line that says how many lines were dropped, and why, at CRIT, which every level shows --
// built in the record's own buffer, nothing allocated. NanoLogLine::lines() knows it by the address of this text.
constexpr char dropped_prefix[] = "[nanolog] ";

NanoLogLine
dropped_record(std::uint64_t const dropped, char const *const why) noexcept {
    NanoLogLine record(LogLevel::CRIT, __FILE__, __func__, __LINE__);
    record << NanoLogLine::string_literal_t(dropped_prefix) << dropped << NanoLogLine::string_literal_t(why);
    return record;
}
} // namespace

// qb fork (Huly QB-1284): a record that says N lines were dropped stands for them: dropped in its turn, where the log file
// does not take it, it counts for N.
std::uint64_t
NanoLogLine::lines() const noexcept {
    char const      *b = (m_heap_buffer ? m_heap_buffer.get() : m_stack_buffer) + header_size;
    string_literal_t text(nullptr);
    std::uint64_t    dropped = 1;
    if (m_bytes_used < header_size + 1 + sizeof(text) + 1 + sizeof(dropped) || b[0] != static_cast<char>(tag_literal))
        return 1;
    std::memcpy(&text, b + 1, sizeof(text));
    if (text.m_s != dropped_prefix)
        return 1;
    std::memcpy(&dropped, b + 1 + sizeof(text) + 1, sizeof(dropped));
    return dropped;
}

struct BufferBase {
    virtual ~BufferBase()                              = default;
    virtual void push(NanoLogLine &&logline) noexcept = 0; // qb fork (Huly QB-1283): never throws
    virtual bool try_pop(NanoLogLine &logline)         = 0;
};

struct SpinLock {
    SpinLock(std::atomic_flag &flag)
        : m_flag(flag) {
        while (m_flag.test_and_set(std::memory_order_acquire))
            ;
    }

    ~SpinLock() {
        m_flag.clear(std::memory_order_release);
    }

private:
    std::atomic_flag &m_flag;
};

/* Multi Producer Single Consumer Ring Buffer */
// qb fork (Huly QB-1284): each slot says which record it holds, by its number in the order the producers claimed them. It
// said only that it held one not read yet: once the producers had passed the reader by a lap, the reader took the
// newest records for the oldest ones, out of their order, then waited at a slot no producer had come back to while the
// lines behind it -- the last of a burst, those before a crash -- stayed in the ring, at the exit too. The reader sees now
// that it was passed, and goes on from the oldest record the ring still holds.
class RingBuffer : public BufferBase {
public:
    struct alignas(64) Item {
        // The number of the record held, plus 1; 0 before the first; `held` while a thread reads or writes the slot.
        std::atomic<std::uint64_t> stamp{0};
        NanoLogLine                logline{LogLevel::INFO, nullptr, nullptr, 0};
    };

    RingBuffer(size_t const size)
        : m_size(size)
        // `Item` is alignas(64) to keep producers off each other's cache lines. std::malloc only
        // guarantees __STDCPP_DEFAULT_NEW_ALIGNMENT__ (16 here), so placement-new'ing an
        // over-aligned type into malloc'd storage is undefined behaviour — it merely happened to
        // work because this allocator returns 64-aligned blocks for large requests (measured:
        // 200/200 at the ring's real size, but 8/400 for small ones, and Windows' allocator is a
        // different implementation entirely). The aligned operator new states the requirement
        // instead of relying on the allocator's luck.
        , m_ring(static_cast<Item *>(::operator new(size * sizeof(Item), std::align_val_t{alignof(Item)})))
        , m_write_index(0)
        , m_read_index(0) {
        for (size_t i = 0; i < m_size; ++i) {
            new (&m_ring[i]) Item();
        }
        static_assert(sizeof(Item) == 256, "Unexpected size != 256");
    }

    ~RingBuffer() {
        for (size_t i = 0; i < m_size; ++i) {
            m_ring[i].~Item();
        }
        ::operator delete(m_ring, std::align_val_t{alignof(Item)}); // UNSIZED: the sized+aligned global needs __cpp_sized_deallocation
    }

    void
    push(NanoLogLine &&logline) noexcept override {
        std::uint64_t const number = m_write_index.fetch_add(1, std::memory_order_relaxed);
        Item               &item   = m_ring[number % m_size];
        std::uint64_t const before = hold(item);
        if (before <= number) {
            item.logline = std::move(logline);
            item.stamp.store(number + 1, std::memory_order_release);
        } else { // passed by a lap since its number was taken: the newer record stays
            item.stamp.store(before, std::memory_order_release);
        }
    }

    bool
    try_pop(NanoLogLine &logline) override {
        for (std::uint64_t ahead = 0;; ahead = std::min(2 * ahead + 1, std::uint64_t{m_size / 2})) {
            Item               &item  = m_ring[m_read_index % m_size];
            std::uint64_t const stamp = hold(item);
            bool const          mine  = stamp == m_read_index + 1;
            if (mine)
                logline = std::move(item.logline);
            item.stamp.store(stamp, std::memory_order_release);
            if (mine) {
                ++m_read_index;
                return true;
            }
            if (stamp <= m_read_index)
                return false; // not written yet
            // Passed by a lap. The oldest record the ring still holds is the next one the producers write over: passed
            // again before it is read, the reader looks 1, 3, 7... records further, up to half the ring.
            m_read_index = m_write_index.load(std::memory_order_relaxed) - m_size + ahead;
            NANOLOG_TEST_HOOK(ring_passed, 0);
        }
    }

    RingBuffer(RingBuffer const &)            = delete;
    RingBuffer &operator=(RingBuffer const &) = delete;

private:
    static constexpr std::uint64_t held = std::numeric_limits<std::uint64_t>::max();

    // Takes the slot from every other thread, until its stamp is stored again: returned, the stamp it had.
    static std::uint64_t
    hold(Item &item) noexcept {
        std::uint64_t stamp;
        while ((stamp = item.stamp.exchange(held, std::memory_order_acquire)) == held)
            ;
        return stamp;
    }

    size_t const               m_size;
    Item                      *m_ring;
    std::atomic<std::uint64_t> m_write_index; // the next record's number
    QB_UNUSED_VAR char         pad[64];
    std::uint64_t              m_read_index;
};

class Buffer {
public:
    struct Item {
        Item(NanoLogLine &&nanologline)
            : logline(std::move(nanologline)) {}
        char        padding[256 - sizeof(NanoLogLine)];
        NanoLogLine logline;
    };

    static constexpr const size_t size = 32768; // 8MB. Helps reduce memory fragmentation

    // qb fork (Huly QB-1283): the records through operator new, which throws std::bad_alloc -- std::malloc's null was
    // never checked, and the first record pushed into the Buffer wrote through it.
    Buffer()
        : m_buffer((NANOLOG_TEST_HOOK(allocating, 1), static_cast<Item *>(::operator new(size * sizeof(Item))))) {
        for (size_t i = 0; i <= size; ++i) {
            m_write_state[i].store(0, std::memory_order_relaxed);
        }
        static_assert(sizeof(Item) == 256, "Unexpected size != 256");
    }

    ~Buffer() {
        unsigned int write_count = m_write_state[size].load();
        for (size_t i = 0; i < write_count; ++i) {
            m_buffer[i].~Item();
        }
        ::operator delete(m_buffer); // qb fork (Huly QB-1283): UNSIZED, as the ring's (no __cpp_sized_deallocation needed)
        NANOLOG_TEST_HOOK(destroyed, 0);
    }

    // Returns true if we need to switch to next buffer
    bool
    push(NanoLogLine &&logline, unsigned int const write_index) {
        new (&m_buffer[write_index]) Item(std::move(logline));
        NANOLOG_TEST_HOOK(before_publish, write_index);
        // The ready store is the last access to this Buffer. A consumer may retire the whole
        // Buffer as soon as it acquires the final ready slot, even before this call returns.
        bool const rotate = m_write_state[size].fetch_add(1, std::memory_order_acquire) + 1 == size;
        m_write_state[write_index].store(1, std::memory_order_release);
        NANOLOG_TEST_HOOK(after_publish, write_index);
        return rotate;
    }

    bool
    try_pop(NanoLogLine &logline, unsigned int const read_index) {
        if (m_write_state[read_index].load(std::memory_order_acquire)) {
            Item &item = m_buffer[read_index];
            logline    = std::move(item.logline);
            return true;
        }
        return false;
    }

    Buffer(Buffer const &)            = delete;
    Buffer &operator=(Buffer const &) = delete;

    // qb fork (Huly QB-1283): the next Buffer of its QueueBuffer, under that queue's lock -- the queue allocates
    // nothing but its Buffers (a std::queue allocated a node at some rotations, a failure there the Buffer's own had
    // not had).
    Buffer *next = nullptr;

private:
    Item                     *m_buffer;
    std::atomic<unsigned int> m_write_state[size + 1];
};

class QueueBuffer : public BufferBase {
public:
    QueueBuffer(QueueBuffer const &)            = delete;
    QueueBuffer &operator=(QueueBuffer const &) = delete;

    QueueBuffer()
        : m_current_read_buffer{nullptr}
        , m_write_index(0)
        , m_read_index(0) {
        setup_next_write_buffer(); // the first Buffer: a failure throws, as the logger's construction does
    }

    ~QueueBuffer() override {
        while (Buffer *const buffer = m_first) {
            m_first = buffer->next;
            delete buffer;
        }
    }

    // qb fork (Huly QB-1283): never throws, never waits for an allocation that failed. A record the queue cannot take
    // -- its Buffer full, and the next one cannot be allocated -- is dropped and counted (await_rotation()). qb fork
    // (Huly QB-1284): all but one record in 32768 leaves by the first line, which calls nothing -- what follows is out of
    // line, or every record would save and restore the registers it takes.
    void
    push(NanoLogLine &&logline) noexcept override {
        if (!claim_and_push(std::move(logline))) [[unlikely]]
            push_after_rotation(std::move(logline), 1);
    }

    bool
    try_pop(NanoLogLine &logline) override {
        if (m_current_read_buffer == nullptr)
            m_current_read_buffer = get_next_read_buffer();

        Buffer *read_buffer = m_current_read_buffer;

        if (read_buffer == nullptr)
            return false;

        if (read_buffer->try_pop(logline, m_read_index)) {
            m_read_index++;
            if (m_read_index == Buffer::size) {
                m_read_index          = 0;
                m_current_read_buffer = nullptr;
                {
                    SpinLock spinlock(m_flag);
                    m_first = read_buffer->next;
                    if (m_first == nullptr)
                        m_last = nullptr;
                }
                delete read_buffer;
            }
            return true;
        }

        return false;
    }

private:
    // qb fork (Huly QB-1283): the record in the next slot of the current Buffer, or false, the record untouched, when it has
    // none left. Claimed by an acquiring fetch_add: see the reset, in setup_next_write_buffer().
    bool
    claim_and_push(NanoLogLine &&logline) noexcept {
        unsigned int const write_index = m_write_index.fetch_add(1, std::memory_order_acquire);
        if (write_index >= Buffer::size) [[unlikely]]
            return false;
        if (m_current_write_buffer.load(std::memory_order_acquire)->push(std::move(logline), write_index)) [[unlikely]]
            rotate_after_the_last();
        return true;
    }

    // qb fork (Huly QB-1283): the record that fills its Buffer makes the next one current; when that cannot be allocated,
    // the rotation is left pending, and the next record tries again.
    QB_NOINLINE QB_COLD void
    rotate_after_the_last() noexcept {
        if (!rotate())
            m_rotation_pending.store(true, std::memory_order_release);
    }

    // qb fork (Huly QB-1283): push(), for a record that found its Buffer full, and which stands for `lines` lines if it is
    // dropped -- a log line for one, the line that reports a count for that count: dropped, it puts the count back (it
    // counted one, and the lines it reported were never said).
    QB_NOINLINE QB_COLD void
    push_after_rotation(NanoLogLine &&logline, std::uint64_t const lines) noexcept {
        while (await_rotation(lines))
            if (claim_and_push(std::move(logline)))
                return;
    } // dropped, and counted

    // qb fork (Huly QB-1283): the Buffer is full. True once the next one is current -- made by the writer that filled
    // it, or here, by the first record that finds the rotation pending when that writer could not allocate it; false
    // when this record's own attempt fails too: it is dropped, and the rotation left pending for the next record. A
    // std::bad_alloc out of the rotation left the queue full for good, and every later push spun here for ever.
    bool
    await_rotation(std::uint64_t const lines) noexcept {
        for (unsigned spins = 0;; ++spins) {
            if (m_write_index.load(std::memory_order_acquire) < Buffer::size)
                return true;
            if (m_rotation_pending.load(std::memory_order_relaxed) && m_rotation_pending.exchange(false, std::memory_order_acquire)) {
                // The claims past the end made while rotations failed are forgotten: the index stays far from wrapping
                // back under Buffer::size, into a Buffer the writer thread may have retired already.
                m_write_index.store(Buffer::size, std::memory_order_relaxed);
                if (rotate())
                    return true;
                // Counted before the rotation is left pending again: the one that succeeds next takes it after this
                // store, and its count holds this record.
                m_dropped.fetch_add(lines, std::memory_order_relaxed);
                m_rotation_pending.store(true, std::memory_order_release);
                return false;
            }
            // qb fork (Huly QB-1376): the thread that makes the Buffer, 8 MB of it, may want this CPU.
            if (spins < 64)
                qb::spin_loop_pause();
            else
                NANOLOG_TEST_YIELD();
        }
    }

    // qb fork (Huly QB-1283): the next Buffer made current, or false when it cannot be allocated -- the caller then
    // leaves the rotation pending. Its allocation is made by one thread at a time: the writer that filled the Buffer,
    // or the one that took the pending rotation. A rotation that succeeds then writes how many records were dropped
    // since the last one, as one of the new Buffer's first records -- a push like any other, beside the other threads'
    // pushes.
    bool
    rotate() noexcept {
        try {
            setup_next_write_buffer();
        } catch (...) { // std::bad_alloc: the Buffer, or its records
            return false;
        }
        NANOLOG_TEST_HOOK(rotated, 0);
        if (std::uint64_t const dropped = m_dropped.exchange(0, std::memory_order_relaxed); dropped != 0)
            push_after_rotation(dropped_record(dropped, " log line(s) dropped: the memory of the logger's next buffer could not be had"),
                                dropped);
        return true;
    }

    // The only allocation of a rotation is its Buffer: nothing is published before it succeeded.
    void
    setup_next_write_buffer() {
        NANOLOG_TEST_HOOK(allocating, 0);
        Buffer *const next_write_buffer = new Buffer();
        {
            SpinLock spinlock(m_flag);
            if (m_last != nullptr)
                m_last->next = next_write_buffer;
            else
                m_first = next_write_buffer;
            m_last = next_write_buffer;
        }
        m_current_write_buffer.store(next_write_buffer, std::memory_order_release);
        // qb fork (Huly QB-1283): released, and claimed by an acquiring fetch_add: a writer whose claim reads this
        // reset -- or a later claim -- reads the new Buffer above. A relaxed reset let it read the old one, retired
        // since.
        m_write_index.store(0, std::memory_order_release);
    }

    Buffer *
    get_next_read_buffer() {
        SpinLock spinlock(m_flag);
        return m_first;
    }

private:
    Buffer                    *m_first = nullptr; // the oldest Buffer, the writer thread's next, under m_flag
    Buffer                    *m_last  = nullptr; // the newest, under m_flag
    std::atomic<Buffer *>      m_current_write_buffer;
    Buffer                    *m_current_read_buffer;
    std::atomic<unsigned int>  m_write_index;
    std::atomic_flag           m_flag{};
    unsigned int               m_read_index;
    std::atomic<bool>          m_rotation_pending{false}; // qb fork (Huly QB-1283)
    std::atomic<std::uint64_t> m_dropped{0};              // qb fork (Huly QB-1283)
};

// qb fork (Huly QB-368): the items of a NonGuaranteedLogger ring of `ring_buffer_size_mb` megabytes, at least one --
// 4096 items of 256 bytes per MB, on 64 bits. The product was taken in 32 bits and wrapped to ZERO at 1048576 MB: an
// empty ring, whose writer thread computed `index % 0`. A ring of 2^32 items or more -- a TiB -- is refused here: before
// its slots are allocated, its file opened or its writer thread started.
static std::size_t
ring_buffer_items(uint32_t ring_buffer_size_mb) {
    constexpr std::uint64_t items_per_mb = 1024 * 1024 / sizeof(RingBuffer::Item);
    std::uint64_t const     items        = std::uint64_t{std::max(1u, ring_buffer_size_mb)} * items_per_mb;
    if (items > std::numeric_limits<unsigned int>::max())
        throw std::length_error("nanolog: a NonGuaranteedLogger ring of " + std::to_string(ring_buffer_size_mb)
                                + " MB has more items than a ring may have (at most "
                                + std::to_string(std::numeric_limits<unsigned int>::max() / items_per_mb) + " MB)");
    return static_cast<std::size_t>(items);
}

// qb fork (Huly QB-1284): the system's file calls. A log file is written on a descriptor of its own, no longer through a
// std::ofstream: a stream whose write failed can only be thrown away -- cleared and written again, libstdc++'s filebuf
// writes past its buffer --, and its file then has to be found again by its name, which names another file, or none, once
// the program called chdir() (qb's own log has a relative name), changed its user, or has no descriptor left. A
// descriptor stays what it is: the write after the one that failed is like any other.
struct SystemFile {
    // `name`, emptied, open for writing -- with the mode, the sharing and the text translation std::ofstream gave it, and
    // left as it left it to a child that execs --, or -1. Not noexcept, nor what calls it: a thread cancelled inside
    // initialize() is ended in open(), by an unwinding of its stack on glibc (see CancellationHeld).
    static int
    open(std::filesystem::path const &name) {
#ifdef _WIN32
        int file = -1;
        return ::_wsopen_s(&file, name.c_str(), _O_WRONLY | _O_CREAT | _O_TRUNC, _SH_DENYNO, _S_IREAD | _S_IWRITE) == 0 ? file : -1;
#else
#if defined(__BIONIC__) && defined(_LIBCPP_VERSION)
        constexpr int on_exec = O_CLOEXEC; // Android, where libc++ closes its files in such a child; no other library does
#else
        constexpr int on_exec = 0;
#endif
        int file;
        do
            file = ::open(name.c_str(), O_WRONLY | O_CREAT | O_TRUNC | on_exec, 0666);
        while (file < 0 && errno == EINTR);
        return file;
#endif
    }

    // How many of the first `size` bytes of `text` the file took, or -1 and errno.
    static std::ptrdiff_t
    write(int const file, char const *const text, std::size_t const size) noexcept {
#ifdef _WIN32
        return ::_write(file, text, static_cast<unsigned int>(size));
#else
        return ::write(file, text, size);
#endif
    }

    // Whether `file` is a file on a disk: not a pipe, a terminal or /dev/null, which have no size to roll at.
    static bool
    on_disk(int const file) noexcept {
#ifdef _WIN32
        struct _stat64 status;
        return ::_fstat64(file, &status) == 0 && (status.st_mode & _S_IFMT) == _S_IFREG;
#else
        struct stat status;
        return ::fstat(file, &status) == 0 && S_ISREG(status.st_mode);
#endif
    }

    static void
    close(int const file) noexcept {
#ifdef _WIN32
        ::_close(file);
#else
        ::close(file);
#endif
    }
};

// qb fork (Huly QB-1284): the buffer a log line is formatted into, and the file it goes to. The stream over it never sees
// a write fail: from the first one that does, what is formatted is thrown away, until failure() is asked -- once a line.
class LogFile final : public std::streambuf {
public:
    LogFile() {
        setp(m_buffer, m_buffer + sizeof m_buffer);
    }

    ~LogFile() override {
        close();
    }

    LogFile(LogFile const &)            = delete;
    LogFile &operator=(LogFile const &) = delete;

    bool
    is_open() const noexcept {
        return m_file >= 0;
    }

    // `name` in the place of the current file, which is closed once the other is open: false, and the current file kept,
    // when it cannot be.
    bool
    open(std::filesystem::path const &name) {
        int const file = NANOLOG_TEST_FILE::open(name);
        if (file < 0)
            return false;
        if (file != m_file) // the same number: the program had closed the current file's, and the next one was given it
            close();
        m_file    = file;
        m_on_disk = NANOLOG_TEST_FILE::on_disk(file);
        m_size    = 0;
        m_ended   = true;
        m_failure = 0;
        return true;
    }

    // Why the file did not take all that was flushed since the last call -- an errno --, or 0: it did.
    int
    failure() noexcept {
        if (m_failure == 0)
            m_ended = true;
        return std::exchange(m_failure, 0);
    }

    bool
    on_disk() const noexcept {
        return m_on_disk;
    }

    // What was written to a file on a disk, 0 for any other.
    std::uint64_t
    size() const noexcept {
        return m_size;
    }

    // Whether the file ends with a whole line, as of failure(): a write that failed may have left the beginning of one.
    bool
    ended() const noexcept {
        return m_ended;
    }

protected:
    std::streamsize
    xsputn(char const *const text, std::streamsize const count) override {
        auto const size = static_cast<std::size_t>(count);
        if (size > static_cast<std::size_t>(epptr() - pptr())) {
            sync();
            if (size >= sizeof m_buffer) {
                write(text, size);
                return count;
            }
        }
        std::memcpy(pptr(), text, size);
        pbump(static_cast<int>(size));
        return count;
    }

    int_type
    overflow(int_type const next) override {
        sync();
        if (!traits_type::eq_int_type(next, traits_type::eof()))
            sputc(traits_type::to_char_type(next));
        return traits_type::not_eof(next);
    }

    int
    sync() override {
        write(pbase(), static_cast<std::size_t>(pptr() - pbase()));
        setp(m_buffer, m_buffer + sizeof m_buffer);
        return 0;
    }

private:
    void
    write(char const *text, std::size_t size) noexcept {
        while (size != 0 && m_failure == 0) {
            // At most 1 GiB a call: macOS refuses one past INT_MAX bytes, and Windows counts them on 32 bits.
            errno                        = 0;
            std::ptrdiff_t const written = NANOLOG_TEST_FILE::write(m_file, text, std::min(size, std::size_t{1} << 30));
            if (written > 0) {
                text += written;
                size -= static_cast<std::size_t>(written);
                m_ended = false; // until failure() finds none
                if (m_on_disk)
                    m_size += static_cast<std::uint64_t>(written);
#ifdef _WIN32
                if (m_on_disk) // a text file: each '\n' is written as two bytes
                    m_size += static_cast<std::uint64_t>(std::count(text - written, text, '\n'));
#endif
            } else if (errno != EINTR) {
                m_failure = errno != 0 ? errno : ENOSPC; // nothing written, no reason given: taken for a full disk
            }
        }
    }

    void
    close() noexcept {
        if (m_file >= 0)
            NANOLOG_TEST_FILE::close(m_file);
    }

    int           m_file    = -1;
    int           m_failure = 0;
    bool          m_on_disk = false;
    bool          m_ended   = true;
    std::uint64_t m_size    = 0;
    char          m_buffer[8192]; // most lines are one write
};

class FileWriter {
public:
    FileWriter(std::filesystem::path log_file_path, uint32_t log_file_roll_size_mb)
        // 64-bit multiply + storage: log_file_roll_size_mb * 1024 * 1024 would
        // overflow uint32_t for roll sizes >= 4096 MB, wrapping to a tiny (or
        // zero) byte budget that rolls the file on almost every write.
        : m_log_file_roll_size_bytes(static_cast<uint64_t>(log_file_roll_size_mb) * 1024 * 1024)
        , m_name(std::move(log_file_path))
        , m_os(&m_file) {
        open_next(); // the first file: a failed allocation throws, as the logger's construction does
    }

    // qb fork (Huly QB-327): whether the file being written was opened. The constructor opens the first one.
    bool
    is_open() const noexcept {
        return m_file.is_open();
    }

    // qb fork (Huly QB-1284): a line the file does not take -- the disk or a quota full; leave_file() has the others -- is
    // dropped and counted, and so is each one after it until the file takes the count, which is all a line tries then: one
    // record formatted, one write. Until 3.4 a failed write was counted as bytes, under 0, which read as unsigned is past
    // every roll size: each line opened a next file, or, where that file could not be opened, ended the log.
    void
    write(NanoLogLine &logline) {
        if (!m_file.is_open())
            return; // the first file was not opened, as log_file_opened() says: every line is discarded
        while (!tell_dropped() || !put(logline)) {
            if (!leave_file()) {
                m_dropped += logline.lines();
                return;
            }
        }
        m_holds_a_line = true;
        if (m_file.size() > m_roll_at)
            roll_file();
    }

    // qb fork (Huly QB-1284): writes how many lines the file did not take, if any, where they are missing -- after the
    // end of the one it took the beginning of. False when it does not take that either: the count is kept.
    bool
    tell_dropped() {
        if (m_dropped == 0)
            return true;
        if (!m_file.ended())
            m_os << " [cut: the log file could not be written]\n";
        NanoLogLine count = dropped_record(m_dropped, " log line(s) dropped: the log file could not be written, errno ");
        count << m_failure;
        if (!put(count))
            return false;
        m_dropped = 0;
        return true;
    }

private:
    // Formats the line into the file; false when the file did not take all of it.
    bool
    put(NanoLogLine &logline) {
        logline.stringify(m_os);
        if (!m_os) { // the stream's own verdict on a field: what failed in it is not the file
            m_os.clear();
            m_os << " [cut: a field could not be formatted]" << std::endl;
        }
        int const failure = m_file.failure();
        if (failure != 0)
            m_failure = failure;
        return failure == 0;
    }

    // qb fork (Huly QB-1284): after a write that failed, the next file, unless a full disk or quota is why, which the next
    // file would share: any other trouble may be the current file's own -- its descriptor closed by the program, its server
    // gone, an input/output error, or its size limit (`ulimit -f`) in a program that ignores or handles SIGXFSZ, whose
    // default ends the process at that write. Never from a file that took no line, so files are not made in a row where
    // none can be written; nor from a pipe or a device, whose reader may come back.
    bool
    leave_file() noexcept {
        if (!m_holds_a_line || !m_file.on_disk() || m_failure == ENOSPC)
            return false;
#ifdef EDQUOT
        if (m_failure == EDQUOT)
            return false;
#endif
        return roll_file();
    }

    // qb fork (Huly QB-1284): the next file is opened before the current one is closed, and one that cannot be -- no
    // descriptor left, its directory gone, held by another process on Windows, no memory for its name (Huly QB-1283) --
    // leaves the current one written on: the roll is tried again 64 KiB further.
    bool
    roll_file() noexcept {
        try {
            if (open_next())
                return true;
        } catch (...) { // std::bad_alloc
        }
        m_roll_at = std::max(m_roll_at, m_file.size() + 64 * 1024); // never sooner than the size it rolls at
        return false;
    }

    // `<name>.<n>.log`, n the next file's number, made the current file. The number moves only then: a roll tried again
    // tries the same name.
    bool
    open_next() {
        NANOLOG_TEST_HOOK(allocating, 3);
        std::filesystem::path log_file_name = m_name;
        log_file_name += ".";
        log_file_name += std::to_string(m_file_number + 1);
        log_file_name += ".log";
        if (!m_file.open(log_file_name))
            return false;
        ++m_file_number;
        m_roll_at      = m_log_file_roll_size_bytes;
        m_holds_a_line = false;
        m_os.imbue(std::locale()); // the program's of that moment, as a new std::ofstream took it
        return true;
    }

private:
    uint32_t                    m_file_number = 0;
    uint64_t const              m_log_file_roll_size_bytes;
    uint64_t                    m_roll_at = 0; // the size past which a roll is tried
    std::filesystem::path const m_name;
    LogFile                     m_file;
    std::ostream                m_os;                   // over m_file
    std::uint64_t               m_dropped      = 0;     // lines the file did not take, not told yet
    int                         m_failure      = 0;     // the errno of its last write that failed
    bool                        m_holds_a_line = false; // the current file took one whole
};

class NanoLogger {
public:
    NanoLogger(NonGuaranteedLogger ngl, std::filesystem::path const &log_file_path, uint32_t log_file_roll_size_mb)
        : m_state(State::INIT)
        , m_buffer_base(new RingBuffer(ring_buffer_items(ngl.ring_buffer_size_mb)))
        , m_file_writer(std::make_unique<FileWriter>(log_file_path, std::max(1u, log_file_roll_size_mb))) // qb fork (Huly QB-1207)
        , m_file_opened(m_file_writer->is_open())                  // qb fork (Huly QB-1207): through the pointer
        , m_ring_items(ring_buffer_items(ngl.ring_buffer_size_mb)) // qb fork (Huly QB-1207)
        , m_writer_generation(current_fork_generation())           // qb fork (Huly QB-1246)
        , m_writer_line(LogLevel::INFO, nullptr, nullptr, 0) {     // qb fork (Huly QB-1246)
        start_writer();                                            // qb fork (Huly QB-1246): was m_thread's initialiser
        m_state.store(State::READY, std::memory_order_release);
    }

    NanoLogger(GuaranteedLogger, std::filesystem::path const &log_file_path, uint32_t log_file_roll_size_mb)
        : m_state(State::INIT)
        , m_buffer_base(new QueueBuffer())
        , m_file_writer(std::make_unique<FileWriter>(log_file_path, std::max(1u, log_file_roll_size_mb))) // qb fork (Huly QB-1207)
        , m_file_opened(m_file_writer->is_open())              // qb fork (Huly QB-1207): through the pointer
        , m_ring_items(0)                                      // qb fork (Huly QB-1207)
        , m_writer_generation(current_fork_generation())       // qb fork (Huly QB-1246)
        , m_writer_line(LogLevel::INFO, nullptr, nullptr, 0) { // qb fork (Huly QB-1246)
        start_writer();                                        // qb fork (Huly QB-1246): was m_thread's initialiser
        m_state.store(State::READY, std::memory_order_release);
    }

    // qb fork (Huly QB-1207): whether the first file of this logger's current life -- its constructor's, or restart()'s
    // -- was opened: taken before that writer thread writes, so never torn by a roll.
    bool
    file_opened() const noexcept {
        return m_file_opened;
    }

    ~NanoLogger() {
        // qb fork (Huly QB-1207): a logger initialize() created is never destroyed; one built directly is. qb fork (Huly
        // QB-1246): destroyed in a child of fork(), its members close the copy of its parent's file, writing nothing to
        // it (Huly QB-1284), and free the copy of its writer's record -- consistent only if the fork did not catch that
        // writer inside a record, which no inherited logger survives either (see initialize(), nanolog.h).
        stop();
    }

    void
    add(NanoLogLine &&logline) noexcept { // qb fork (Huly QB-1283): the push never throws
        m_buffer_base->push(std::move(logline));
    }

    // qb fork (Huly QB-1207): the writer thread drains what the queue holds into the file, the file is closed, and the
    // logger stays: a thread that read it before initialize() published the next one may still be inside add(), so its
    // queue must outlive that call. What such a thread leaves in the queue is written when restart() takes it back.
    void
    stop() {
        m_state.store(State::SHUTDOWN);
#ifndef _WIN32 // qb fork (Huly QB-1246): no fork() on Windows, where every logger is owned here
        if (!owned_here()) {
            // qb fork (Huly QB-1246): a child of fork() stops a logger of its parent -- at its exit, or replacing it.
            // The writer thread is the parent's, absent here: it is forgotten, never joined -- a join of a thread this
            // process does not have is undefined (libc++ on macOS refuses it, and the child died of std::terminate),
            // and so is a pthread_detach. The queue and the file writer are left as copied -- the parent writes them
            // -- so the child neither drains the parent's records nor flushes the parent's buffered bytes.
            m_writer_started = false;
            return;
        }
#endif
        NANOLOG_TEST_HOOK(stopping, 0); // the exit test releases the writer here: it sees SHUTDOWN, only the drain is left
        join_writer();                  // qb fork (Huly QB-1246)
        m_file_writer.reset();
    }

    // qb fork (Huly QB-1207): a stopped logger writes to a new file, with a new writer thread; what its queue holds is
    // written there first. The file is opened, then the thread started: a throw from either leaves the logger stopped,
    // its queue as it was (the file, created by then, stays).
    void
    restart(std::filesystem::path const &log_file_path, uint32_t log_file_roll_size_mb) {
        auto       writer = std::make_unique<FileWriter>(log_file_path, std::max(1u, log_file_roll_size_mb));
        bool const opened = writer->is_open();
        m_state.store(State::INIT, std::memory_order_relaxed);
        m_writer_generation = current_fork_generation(); // qb fork (Huly QB-1246): the new writer's generation
        try {
            start_writer(); // waits for READY, below -- qb fork (Huly QB-1246): through start_writer()
        } catch (...) {
            m_state.store(State::SHUTDOWN, std::memory_order_relaxed);
            throw;
        }
        m_file_writer = std::move(writer);
        m_file_opened = opened;
        m_state.store(State::READY, std::memory_order_release);
    }

    // qb fork (Huly QB-1246): whether this process started the writer thread -- false in a child of fork() for every
    // logger its parent created. Such a logger is never joined, drained or taken back here.
    bool
    owned_here() const noexcept {
        return m_writer_generation == current_fork_generation();
    }

    // qb fork (Huly QB-1207): the queue initialize() can reuse this logger for: 0 is a GuaranteedLogger's, any other value
    // a ring of that many items.
    std::size_t
    ring_items() const noexcept {
        return m_ring_items;
    }

    void
    pop() {
        // Wait for constructor to complete and pull all stores done there to this thread
        // / core.
        while (m_state.load(std::memory_order_acquire) == State::INIT)
            std::this_thread::sleep_for(std::chrono::microseconds(50));

        NanoLogLine &logline = m_writer_line; // qb fork (Huly QB-1246): the logger's (see m_writer_line)

        while (m_state.load() == State::READY) {
            if (m_buffer_base->try_pop(logline)) {
                m_file_writer->write(logline);      // qb fork (Huly QB-1207): through the pointer restart() replaces
                NANOLOG_TEST_HOOK(writer_wrote, 0); // qb fork (Huly QB-1207): the exit test holds the writer here
            } else
                std::this_thread::sleep_for(std::chrono::microseconds(50));
        }

        // Pop and log all remaining entries
        NANOLOG_TEST_HOOK(writer_draining, 0); // qb fork (Huly QB-1207): the test holds a replaced logger here
        while (m_buffer_base->try_pop(logline)) {
            m_file_writer->write(logline); // qb fork (Huly QB-1207): through the pointer restart() replaces
        }
        m_file_writer->tell_dropped(); // qb fork (Huly QB-1284): the last time: a file still full keeps no trace of them
        // qb fork (Huly QB-1246): a stopped logger keeps no record's buffer, as when the record was pop()'s own.
        logline = NanoLogLine(LogLevel::INFO, nullptr, nullptr, 0);
    }

private:
    enum class State { INIT, READY, SHUTDOWN };

#ifdef _WIN32
    // qb fork (Huly QB-1331): how far a writer thread is, held by the logger and by the thread: one that was not awaited
    // reads it after the logger may have gone on without it.
    enum class WriterThread { created, writing, done, not_needed };
#endif

    // qb fork (Huly QB-1246): starts pop() on the writer thread, or throws std::system_error as std::thread does.
    void
    start_writer() {
#ifdef _WIN32
        auto progress = std::make_shared<std::atomic<WriterThread>>(WriterThread::created);
        m_thread      = std::thread([this, progress] {
            auto created = WriterThread::created;
            if (!progress->compare_exchange_strong(created, WriterThread::writing))
                return; // join_writer() wrote in its place: the logger is no longer this thread's to touch
            pop();
            progress->store(WriterThread::done); // the last this thread has to do with the logger
        });
        m_progress    = std::move(progress);
#else
        if (m_writer_started)
            std::terminate(); // a writer never joined, as std::thread's assignment over a joinable thread does
        int const error = ::pthread_create(&m_thread, nullptr, &NanoLogger::run_writer, this);
        if (error != 0)
            throw std::system_error(error, std::generic_category(), "nanolog: the writer thread did not start");
        m_writer_started = true;
#endif
    }

    // qb fork (Huly QB-1246): joins the writer thread this process started, or throws std::system_error as
    // std::thread::join does. qb fork (Huly QB-1331): on Windows it waits for the thread's work, not for its end. No thread
    // starts nor ends there while another one loads a library, and the constructors of the library's global objects run
    // during that load: initialize() called twice by one of them waited for ever for the first writer. One that has not
    // started is not needed: this thread writes what the queue holds, and that one finds nothing to do.
    void
    join_writer() {
#ifdef _WIN32
        if (!m_thread.joinable())
            return;
        auto created = WriterThread::created;
        if (m_progress->compare_exchange_strong(created, WriterThread::not_needed)) {
            m_thread.detach();
            pop();
            return;
        }
        // Its work, or its end: ExitProcess() ends a thread anywhere, before the static objects of a library are destroyed.
        while (::WaitForSingleObject(m_thread.native_handle(), 1) == WAIT_TIMEOUT)
            if (m_progress->load() == WriterThread::done) {
                m_thread.detach();
                return;
            }
        m_thread.join();
#else
        if (!m_writer_started)
            return;
        int const error = ::pthread_join(m_thread, nullptr);
        if (error != 0)
            throw std::system_error(error, std::generic_category(), "nanolog: the writer thread was not joined");
        m_writer_started = false;
#endif
    }

#ifndef _WIN32
    // qb fork (Huly QB-1246): the writer thread's entry; an exception out of pop() ends the program, as it did under
    // std::thread.
    static void *
    run_writer(void *logger) noexcept {
        static_cast<NanoLogger *>(logger)->pop();
        return nullptr;
    }
#endif

    std::atomic<State>          m_state;
    std::unique_ptr<BufferBase> m_buffer_base;
    std::unique_ptr<FileWriter> m_file_writer; // qb fork (Huly QB-1207): replaced by restart(), so on the heap
    // qb fork (Huly QB-1207): m_file_opened is no longer const, restart() sets it.
    bool              m_file_opened;       // after m_file_writer, before m_thread: initialisation order matters
    std::size_t const m_ring_items;        // qb fork (Huly QB-1207)
    unsigned long     m_writer_generation; // qb fork (Huly QB-1246): the fork generation of the writer thread
    // qb fork (Huly QB-1246): the writer thread owns no memory; the logger does. fork() copies the calling thread only,
    // so in a child whatever only the parent's writer pointed to has no owner left, and LeakSanitizer reported it at
    // the child's exit: the record that writer last wrote when it had outgrown the record's own buffer (a local of pop()
    // held its heap buffer), and the state std::thread allocates for the function it runs (the running thread owns it;
    // in a child, LeakSanitizer reached it only through its own record of that thread's start argument, until the first
    // thread the child started took the parent writer's handle -- the C library reuses its cached stack -- and replaced
    // that record). The record is this member, and on POSIX the writer is started by pthread_create with the logger
    // itself as its argument: nothing is allocated for it. An inherited logger, which a child keeps reachable, points to
    // all of it. Windows has no fork(): std::thread.
    NanoLogLine m_writer_line; // the writer thread's alone, between its start and its join; freed with the logger
#ifdef _WIN32
    std::thread                                m_thread;
    std::shared_ptr<std::atomic<WriterThread>> m_progress; // qb fork (Huly QB-1331): m_thread's
#else
    pthread_t m_thread{};
    bool      m_writer_started = false; // a writer this process started and has not joined
#endif

public:
    // qb fork (Huly QB-1207): initialize()'s bookkeeping, touched under its lock only.
    NanoLogger   *next       = nullptr; // the logger initialize() created before this one (see `loggers`)
    std::uint64_t stopped_at = 0;       // when initialize() stopped it, in replacements: the oldest is taken back first
};

// qb fork (Huly QB-1207): initialize() REPLACES the published logger, and a thread may log while it does. It used to
// destroy the old logger -- its writer, its queue -- and only then publish the new one: a thread that had read the old
// pointer, or read it during the destruction, pushed into freed memory, and every thread kept pushing into the old one
// while it drained, so a thread logging faster than the writer kept initialize() from returning. Now the new logger is
// published first and the old one then stopped: it drains what it already holds -- every record up to the first one a
// thread is still writing -- and closes its file before initialize() returns. No logger initialize() created is ever
// freed: a thread can hold one from its read of `atomic_nanologger` to the end of add() for as long as it is preempted,
// and nothing on that path may pay to say so. A stopped logger is taken back by a later initialize() for the same queue
// instead -- the one stopped longest ago first -- so a process holds at most two loggers per queue it asked for (a
// child of fork() holds its parent's too); a record a late thread left in one is written then, into that call's file,
// and lost if no later call takes it back.
std::atomic<NanoLogger *> atomic_nanologger;

namespace {
// qb fork (Huly QB-1207): initialize() against itself, and log_file_opened(). Never destroyed: a static destructor
// that runs after StopAtExit's may still call either.
std::mutex &
initialize_mutex() noexcept {
    alignas(std::mutex) static unsigned char storage[sizeof(std::mutex)];
    static std::mutex *const                 mutex = new (storage) std::mutex();
    return *mutex;
}

// qb fork (Huly QB-1284): while it lives, a pthread_cancel() of the thread waits. In open() -- of a pipe nobody reads yet,
// of a file on a slow disk --, one ended the process when the open was a log line's, whose statement is noexcept; and where
// the C library ends a thread without unwinding its stack -- macOS, musl --, it left initialize_mutex() locked for ever.
// One that came meanwhile ends the thread at its next cancellation point on glibc, and where this dies on the others:
// macOS shows it to pthread_testcancel(), and to no read() nor pause() that waits after it.
class CancellationHeld {
public:
    explicit CancellationHeld([[maybe_unused]] bool const in_a_statement) noexcept {
#ifdef PTHREAD_CANCEL_DISABLE // POSIX, but for Android, which has no pthread_cancel()
#ifdef __GLIBC__
        if (!in_a_statement)
            return; // the unwinding unlocks it, and goes through initialize()
#endif
        ::pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &m_before);
#endif
    }

    ~CancellationHeld() {
#ifdef PTHREAD_CANCEL_DISABLE
        if (m_before == none)
            return;
        ::pthread_setcancelstate(m_before, nullptr);
#ifndef __GLIBC__
        ::pthread_testcancel();
#endif
#endif
    }

    CancellationHeld(CancellationHeld const &)            = delete;
    CancellationHeld &operator=(CancellationHeld const &) = delete;

private:
#ifdef PTHREAD_CANCEL_DISABLE
    static constexpr int none     = -1;
    int                  m_before = none;
#endif
};

NanoLogger   *loggers      = nullptr; // every logger initialize() created, the newest first, linked by `next`
std::uint64_t replacements = 0;       // the clock of NanoLogger::stopped_at

// What log_file_opened() answers on a thread that called initialize(): that call's open, not a racing call's (-1: none).
thread_local int last_open = -1;
// qb fork (Huly QB-1246): the fork generation last_open was answered in -- a child's copy of it is its parent's.
thread_local unsigned long last_open_generation = 0;

// qb fork (Huly QB-1207): at exit the published logger is stopped, so that its file is complete -- what destroying it
// did. It is not freed: a static destructor that runs later and logs pushes into a queue nobody writes, where it used
// to write into freed memory.
// It only tries the lock: when qb-io's statics live in a Windows DLL (qb-io built as one, or linked into one), they are
// destroyed after ExitProcess ended every other thread, and one may have died holding it -- the writer too, so nothing
// is drained there, as before. Anywhere else, a thread inside initialize() or log_file_opened() at that moment leaves
// the published logger running.
struct StopAtExit {
    constexpr StopAtExit() noexcept = default;
    ~StopAtExit() {
        std::unique_lock<std::mutex> lock(initialize_mutex(), std::try_to_lock);
        if (!lock.owns_lock())
            return;
        if (NanoLogger *const published = atomic_nanologger.load(std::memory_order_relaxed))
            published->stop();
    }
};
StopAtExit stop_at_exit;
} // namespace

namespace {
// qb fork (Huly QB-1284): the default log, opened by a line that finds no logger; null when it cannot be -- no memory, no
// thread for its writer --, and the line is dropped: the next one tries again.
QB_NOINLINE QB_COLD NanoLogger *
open_default_logger() noexcept {
    try {
        initialize_default();
    } catch (...) {
    }
    return atomic_nanologger.load(std::memory_order_acquire);
}
} // namespace

bool
NanoLog::operator==(NanoLogLine &logline) noexcept {
    NanoLogger *logger = atomic_nanologger.load(std::memory_order_acquire);
    if (logger == nullptr) [[unlikely]] { // qb fork (Huly QB-1284): before any initialize() (see initialize_default())
        logger = open_default_logger();
        if (logger == nullptr)
            return true;
    }
    logger->add(std::move(logline));
    return true;
}

namespace {
bool default_published = false; // qb fork (Huly QB-1284): the published logger is initialize_default()'s, under the lock

// qb fork (Huly QB-1207): the logger for a queue of `ring_items` (0: guaranteed) -- the stopped one stopped longest ago
// taken back, or a new one `make` builds -- published, then the one it replaces stopped. A throw before the publication
// leaves the published logger as it was (the new file, created by then, stays). qb fork (Huly QB-1284): the default one
// (`is_default`) replaces none: it is published only when there is no logger yet. True when the published one is it.
template <typename Make>
bool
publish_logger(std::size_t const ring_items, Make const &make, std::filesystem::path const &log_file_path,
               uint32_t const log_file_roll_size_mb, bool const is_default = false) {
    CancellationHeld const      held(is_default); // released after the lock
    std::lock_guard<std::mutex> lock(initialize_mutex());
    NanoLogger *const           replaced = atomic_nanologger.load(std::memory_order_relaxed);
    if (is_default && replaced != nullptr)
        return default_published;
    NanoLogger                 *next     = nullptr;
    for (NanoLogger *logger = loggers; logger != nullptr; logger = logger->next)
        if (logger != replaced && logger->ring_items() == ring_items && logger->owned_here() // qb fork (Huly QB-1246)
            && (next == nullptr || logger->stopped_at < next->stopped_at))
            next = logger;
    if (next != nullptr) {
        next->restart(log_file_path, log_file_roll_size_mb);
    } else {
        next       = make();
        next->next = loggers;
        loggers    = next;
    }
    last_open            = next->file_opened() ? 1 : 0;
    last_open_generation = current_fork_generation(); // qb fork (Huly QB-1246)
    default_published    = is_default;
    atomic_nanologger.store(next, std::memory_order_seq_cst);
    if (replaced != nullptr) {
        replaced->stop();
        replaced->stopped_at = ++replacements;
    }
    return is_default;
}
} // namespace

// qb fork (Huly QB-1207): both overloads publish through publish_logger(), which replaces the logger safely.
void
initialize(NonGuaranteedLogger ngl, std::filesystem::path const &log_file_path, uint32_t log_file_roll_size_mb) {
    publish_logger(
        ring_buffer_items(ngl.ring_buffer_size_mb), [&] { return new NanoLogger(ngl, log_file_path, log_file_roll_size_mb); }, log_file_path,
        log_file_roll_size_mb);
}

void
initialize(GuaranteedLogger gl, std::filesystem::path const &log_file_path, uint32_t log_file_roll_size_mb) {
    publish_logger(0, [&] { return new NanoLogger(gl, log_file_path, log_file_roll_size_mb); }, log_file_path, log_file_roll_size_mb);
}

// qb fork (Huly QB-1284)
bool
initialize_default() {
    std::filesystem::path const path = default_log_file_path;
    return publish_logger(
        0, [&] { return new NanoLogger(GuaranteedLogger(), path, default_log_file_roll_size_mb); }, path, default_log_file_roll_size_mb, true);
}

bool
log_file_opened() {
    // qb fork (Huly QB-1207): this thread's last initialize(), whatever another thread did since -- qb fork (Huly
    // QB-1246): made in this process, not copied from a parent by fork()
    if (last_open >= 0 && last_open_generation == current_fork_generation())
        return last_open == 1;
    std::lock_guard<std::mutex> lock(initialize_mutex()); // qb fork (Huly QB-1207): ordered after restart()'s write
    NanoLogger const *const     logger = atomic_nanologger.load(std::memory_order_relaxed); // qb fork (Huly QB-1207): the lock orders it
    return logger && logger->owned_here() && logger->file_opened(); // qb fork (Huly QB-1246): a parent's writes nothing here
}

// qb fork (Huly QB-1284): what qb logs until the program sets a level -- INFO in a build with NDEBUG, DEBUG in any other --
// from the start: a constant, so a global object's constructor reads it, and the one it sets is not set over. constinit
// (Huly QB-1331): the compiler refuses any other.
#ifdef NDEBUG
constinit std::atomic<unsigned int> loglevel = {static_cast<unsigned int>(LogLevel::INFO)};
#else
constinit std::atomic<unsigned int> loglevel = {static_cast<unsigned int>(log_level_debug)};
#endif

void
set_log_level(LogLevel level) noexcept {
    loglevel.store(static_cast<unsigned int>(level), std::memory_order_release);
}

bool
is_logged(LogLevel level) noexcept {
    return static_cast<unsigned int>(level) >= loglevel.load(std::memory_order_relaxed);
}
} // namespace nanolog

#undef NANOLOG_TEST_HOOK
#undef NANOLOG_TEST_FILE
