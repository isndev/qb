/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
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
 */

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <ios>
#include <limits>
#include <locale>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <csignal>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <gtest/gtest.h>

#include "qb_test_private_member.h" // a queue's next record number: what says that a thread claimed one

namespace guaranteed_logger_buffer_test {
enum Phase { before_publish, after_publish, destroyed, writer_draining, writer_wrote, stopping, allocating, rotated, ring_passed };
void hook(int phase, unsigned int index);
/// How this copy's waiting threads give their CPU up: as the logger does, and counted.
void give_the_cpu_up() noexcept;

// Logs from its destructor once armed (Huly QB-1207). Defined BEFORE nanolog.cpp's globals below, so it is
// destroyed after them, at exit: what a static destructor of a program that logs looks like to the logger.
struct LogsAtExit {
    bool armed = false;
    ~LogsAtExit();
};
LogsAtExit logs_at_exit;

// The disk nanolog.cpp opens and writes its log files on (Huly QB-1284): the system's, until a case makes its calls fail.
struct Disk {
    static int            open(std::filesystem::path const &name) noexcept;
    static std::ptrdiff_t write(int file, char const *text, std::size_t size) noexcept;
    static bool           on_disk(int file) noexcept;
    static void           close(int file) noexcept;
};
} // namespace guaranteed_logger_buffer_test

// Compile the private queue in this test translation unit so the pause lands exactly between
// publishing the final slot and the producer's next access to the old Buffer. The GuaranteedLoggerBuffer cases use no
// logger global, file writer or scheduling guess; the GuaranteedLoggerReplacement cases (Huly QB-1207) drive this copy's
// global logger, never qb-io's. The production build compiles these hooks away.
#define NANOLOG_TEST_HOOK(phase, index) ::guaranteed_logger_buffer_test::hook(::guaranteed_logger_buffer_test::phase, index)
#define NANOLOG_TEST_FILE ::guaranteed_logger_buffer_test::Disk
#define NANOLOG_TEST_YIELD() ::guaranteed_logger_buffer_test::give_the_cpu_up()
#include <qb/vendor/nanolog/nanolog.cpp>

namespace guaranteed_logger_buffer_test {
/// The door to the number a queue gives its next record.
struct next_record_number {
    using type = std::atomic<unsigned int> nanolog::QueueBuffer::*;
};
} // namespace guaranteed_logger_buffer_test
template struct qb::io::test::private_member_door<guaranteed_logger_buffer_test::next_record_number, &nanolog::QueueBuffer::m_write_index>;

namespace guaranteed_logger_buffer_test {
// Every nanolog::Buffer destroyed so far, gate or no gate (the `destroyed` hook).
std::atomic<int> buffers_destroyed{0};

// The fork test's parent (Huly QB-1246): a child of it that reaches `stopping` stops a logger of its parent the way
// the parent does -- before the join of a thread the child does not have. Exits 4 there, on every C library.
std::atomic<long> fork_test_parent{0};

// The allocations nanolog survives (Huly QB-1283), each announced by `allocating` with its kind -- 0 a
// Buffer, 1 its records, 2 a record's growth, 3 the next log file's stream: while its kind is armed, the next `count`
// of them throw std::bad_alloc, as the allocation would, on whatever thread makes it. Each one thrown is counted.
constexpr unsigned int    a_buffer = 1u << 0, its_records = 1u << 1, a_log_file = 1u << 3;
std::atomic<unsigned int> failing_kinds{0};
std::atomic<int>          failing_left{0};
std::atomic<int>          failed_allocations{0};

void
fail_allocations(unsigned int const kinds, int const count) noexcept {
    failing_left.store(count, std::memory_order_relaxed);
    failing_kinds.store(kinds, std::memory_order_release);
}

// Run once by the `rotated` hook -- a rotation that allocated its Buffer, before it writes what was dropped -- when
// set.
std::atomic<void (*)()> once_rotated{nullptr};

// The Buffers a rotation went to allocate, and the next of them held there until released (Huly QB-1376): 8 MB take
// their time, and the other threads' records come meanwhile.
struct HeldAllocation {
    std::atomic<bool> reached{false};
    std::atomic<bool> released{false};
};
std::atomic<int>              buffers_asked{0};
std::atomic<HeldAllocation *> held_allocation{nullptr};

// Whatever a case that arms these hooks ends with -- an ASSERT that returns, an exception out of its body --, they are
// disarmed when it ends: armed, they would fail the next case's allocations, or run its step from another case's
// rotation, on a queue gone with the case's frame.
struct hooks_disarmed_at_exit {
    hooks_disarmed_at_exit()                                          = default;
    hooks_disarmed_at_exit(hooks_disarmed_at_exit const &)            = delete;
    hooks_disarmed_at_exit &operator=(hooks_disarmed_at_exit const &) = delete;
    ~hooks_disarmed_at_exit() {
        fail_allocations(0, 0);
        once_rotated.store(nullptr);
        held_allocation.store(nullptr);
    }
};

// The disk's state: how many bytes it still takes (under 0: all of them) and the errno of a write past them, how many it
// takes at once (0: all), how many writes fail with that errno before the next ones succeed, whether a signal interrupts
// every other write, the errno an open() fails with (0: none does);
// and the calls made since a case began to count them, the last descriptor opened.
std::atomic<long long> disk_room{-1};
std::atomic<int>       disk_write_error{ENOSPC};
std::atomic<int>       disk_at_once{0};
std::atomic<int>       disk_failures{0};
std::atomic<bool>      disk_interrupted{false};
std::atomic<int>       disk_open_error{0};
std::atomic<int>       disk_writes{0};
std::atomic<int>       disk_opens{0};
std::atomic<int>       disk_last_opened{-1};

int
Disk::open(std::filesystem::path const &name) noexcept {
    disk_opens.fetch_add(1);
    if (int const error = disk_open_error.load()) {
        errno = error;
        return -1;
    }
    int const file = nanolog::SystemFile::open(name);
    disk_last_opened.store(file);
    return file;
}

std::ptrdiff_t
Disk::write(int const file, char const *const text, std::size_t size) noexcept {
    if (disk_writes.fetch_add(1) % 2 == 0 && disk_interrupted.load()) {
        errno = EINTR;
        return -1;
    }
    if (disk_failures.load() != 0) {
        disk_failures.fetch_sub(1);
        errno = disk_write_error.load();
        return -1;
    }
    if (int const most = disk_at_once.load(); most != 0)
        size = std::min(size, static_cast<std::size_t>(most));
    if (long long const room = disk_room.load(); room >= 0) {
        if (room == 0) {
            errno = disk_write_error.load();
            return -1;
        }
        size = std::min(size, static_cast<std::size_t>(room));
        disk_room.fetch_sub(static_cast<long long>(size));
    }
    return nanolog::SystemFile::write(file, text, size);
}

bool
Disk::on_disk(int const file) noexcept {
    return nanolog::SystemFile::on_disk(file);
}

void
Disk::close(int const file) noexcept {
    nanolog::SystemFile::close(file);
}

// The disk takes everything again when a case ends, whatever it ended with.
struct disk_mended_at_exit {
    disk_mended_at_exit() {
        disk_opens.store(0);
        disk_writes.store(0);
    }
    disk_mended_at_exit(disk_mended_at_exit const &)            = delete;
    disk_mended_at_exit &operator=(disk_mended_at_exit const &) = delete;
    ~disk_mended_at_exit() {
        disk_room.store(-1);
        disk_write_error.store(ENOSPC);
        disk_at_once.store(0);
        disk_failures.store(0);
        disk_interrupted.store(false);
        disk_open_error.store(0);
    }
};

// How many records a writer thread has written, or dropped, since the program began (the `writer_wrote` hook).
std::atomic<std::uint64_t> records_handled{0};

// The exit test's hold (Huly QB-1207): armed, the writer waits after its first write until a logger begins to stop.
// Atomics only, so trivially destructible: defined after nanolog.cpp's statics, they are destroyed before StopAtExit
// runs, which still releases through them.
std::atomic<bool> hold_writer{false};
std::atomic<bool> writer_released{false};

LogsAtExit::~LogsAtExit() {
    if (!armed)
        return;
    if (buffers_destroyed.load(std::memory_order_acquire) != 0)
        std::_Exit(3); // the logger was destroyed at exit: what follows would write into it, in any build
    NANO_LOG(nanolog::LogLevel::INFO) << "logged by a static destructor after the logger stopped";
}

struct Gate {
    std::mutex              mutex;
    std::condition_variable cv;
    Phase                   pause_phase = after_publish;
    unsigned int            pause_index = nanolog::Buffer::size - 1;
    bool                    paused      = false;
    bool                    released    = false;
    bool                    marked_only = false; // pause the thread that marked itself, at any index (Huly QB-1207)
    std::atomic<int>        destroyed_count{0};
};

std::atomic<Gate *> active_gate{nullptr};
thread_local bool   marked_thread = false;

void
hook(int phase, unsigned int index) {
    if (phase == rotated) {
        if (auto *const step = once_rotated.exchange(nullptr))
            step();
        return;
    }
    if (phase == allocating) {
        if (index == 0) {
            buffers_asked.fetch_add(1, std::memory_order_relaxed);
            if (auto *const held = held_allocation.exchange(nullptr)) {
                held->reached.store(true, std::memory_order_release);
                while (!held->released.load(std::memory_order_acquire))
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        if ((failing_kinds.load(std::memory_order_acquire) & (1u << index)) == 0)
            return;
        for (int left = failing_left.load(std::memory_order_relaxed); left > 0;)
            if (failing_left.compare_exchange_weak(left, left - 1, std::memory_order_relaxed)) {
                failed_allocations.fetch_add(1, std::memory_order_release);
                throw std::bad_alloc();
            }
        return;
    }
#if !defined(_WIN32)
    if (phase == stopping && fork_test_parent.load(std::memory_order_relaxed) != 0
        && fork_test_parent.load(std::memory_order_relaxed) != static_cast<long>(::getpid()))
        std::_Exit(4);
#endif
    if (phase == writer_wrote)
        records_handled.fetch_add(1, std::memory_order_release);
    if (phase == stopping || phase == writer_wrote) {
        if (!hold_writer.load(std::memory_order_acquire))
            return;
        if (phase == stopping)
            writer_released.store(true, std::memory_order_release);
        while (!writer_released.load(std::memory_order_acquire))
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return;
    }
    if (phase == destroyed)
        buffers_destroyed.fetch_add(1, std::memory_order_release);
    Gate *gate = active_gate.load(std::memory_order_acquire);
    if (gate == nullptr)
        return;
    if (phase == destroyed) {
        gate->destroyed_count.fetch_add(1, std::memory_order_release);
        return;
    }
    if (phase != gate->pause_phase || (gate->marked_only ? !marked_thread : index != gate->pause_index))
        return;
    std::unique_lock lock(gate->mutex);
    gate->paused = true;
    gate->cv.notify_one();
    gate->cv.wait(lock, [&] { return gate->released; });
}

nanolog::NanoLogLine
line(std::uint64_t sequence = 0) {
    nanolog::NanoLogLine result{nanolog::LogLevel::INFO, "guaranteed-logger-buffer.cpp", "line", 0};
    result << sequence;
    return result;
}

// What a record writes, `[time][level][thread][fn:line] fields\n`.
std::string
text_of(nanolog::NanoLogLine &record) {
    std::ostringstream output;
    record.stringify(output);
    return output.str();
}

// The number line() put in a record, read where the record holds it -- its first field, behind its header -- and none when
// that field is no number: the queue's own line, of a count. Under g++'s AddressSanitizer the text of one takes 80 us.
std::optional<std::uint64_t>
number_in(nanolog::NanoLogLine const &record) {
    constexpr std::size_t members  = 2 * sizeof(std::size_t) + sizeof(std::unique_ptr<char[]>); // before its buffer
    char const *const     field    = reinterpret_cast<char const *>(&record) + members + nanolog::header_size;
    constexpr char        a_number = 2; // the tag of an uint64_t
    if (*field != a_number)
        return std::nullopt;
    std::uint64_t number;
    std::memcpy(&number, field + 1, sizeof(number));
    return number;
}

std::uint64_t
sequence_of(nanolog::NanoLogLine const &record) {
    return number_in(record).value_or(std::numeric_limits<std::uint64_t>::max());
}

// Pushes `count` records numbered `filler`: one record again and again, which a move leaves as it was, nothing of it being on
// the heap. A new one for each of a Buffer's 32 768 takes seconds under g++'s AddressSanitizer.
constexpr std::uint64_t filler = std::numeric_limits<std::uint64_t>::max() - 1;

void
fill(nanolog::QueueBuffer &queue, std::size_t const count) {
    auto record = line(filler);
    for (std::size_t i = 0; i < count; ++i)
        queue.push(std::move(record));
}

// Waits for `condition`, however long it takes: a case says what is written or lost, never how fast. What never comes is
// ended by the time ctest gives the unit.
template <typename Condition>
void
wait_until(Condition const &condition) {
    while (!condition())
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

// Gives `take` every record of `queue` until `done` says that nothing more is pushed and the queue gives nothing more.
template <typename Take>
void
take_all(nanolog::QueueBuffer &queue, std::atomic<bool> const &done, Take const &take) {
    nanolog::NanoLogLine out = line();
    for (;;) {
        bool const last = done.load(std::memory_order_acquire); // read before the queue is
        if (queue.try_pop(out))
            take(out);
        else if (last)
            return;
        else
            std::this_thread::yield();
    }
}

/**
 * @test The two readings of a record in this file agree: the number where the record holds it, and its text.
 */
TEST(GuaranteedLoggerBuffer, ARecordsNumberIsTheOneItWrites) {
    for (std::uint64_t const number : {std::uint64_t{0}, std::uint64_t{65536}, std::numeric_limits<std::uint64_t>::max() - 1}) {
        auto       record = line(number);
        auto const text   = text_of(record);
        EXPECT_EQ(text.substr(text.rfind("] ") + 2), std::to_string(sequence_of(record)) + '\n');
        EXPECT_EQ(sequence_of(record), number);
    }
    EXPECT_FALSE(number_in(nanolog::dropped_record(7, " log line(s) dropped"))) << "a count was read as a record's number";
}

TEST(GuaranteedLoggerBuffer, LastRecordCannotReachFreedCompletionCounter) {
    nanolog::QueueBuffer queue;
    nanolog::NanoLogLine out = line();

    // Leave only the final record in the first Buffer. Its consumer can immediately retire it.
    fill(queue, nanolog::Buffer::size - 1);
    for (std::size_t i = 0; i < nanolog::Buffer::size - 1; ++i)
        ASSERT_TRUE(queue.try_pop(out));

    Gate gate;
    active_gate.store(&gate, std::memory_order_release);
    std::thread producer([&] { queue.push(line()); });

    {
        std::unique_lock lock(gate.mutex);
        gate.cv.wait(lock, [&] { return gate.paused; });
    }
    EXPECT_TRUE(queue.try_pop(out));
    EXPECT_EQ(gate.destroyed_count.load(std::memory_order_acquire), 1);

    {
        std::lock_guard lock(gate.mutex);
        gate.released = true;
    }
    gate.cv.notify_one();
    producer.join();
    active_gate.store(nullptr, std::memory_order_release);
}

TEST(GuaranteedLoggerBuffer, RolloverPreservesRecordsInOrder) {
    nanolog::QueueBuffer  queue;
    constexpr std::size_t groups = nanolog::Buffer::size * 2 / 7 + 3, others = 6; // a numbered record, then six others
    for (std::size_t group = 0; group < groups; ++group) {
        queue.push(line(group));
        fill(queue, others);
    }

    nanolog::NanoLogLine out = line();
    for (std::size_t i = 0; i < groups * (1 + others); ++i) {
        ASSERT_TRUE(queue.try_pop(out)) << "missing record " << i;
        ASSERT_EQ(sequence_of(out), i % (1 + others) == 0 ? i / (1 + others) : filler) << "record " << i;
    }
    EXPECT_FALSE(queue.try_pop(out));
}

TEST(GuaranteedLoggerBuffer, EarlierSlowProducerBlocksRetirement) {
    nanolog::QueueBuffer queue;
    Gate                 gate;
    gate.pause_phase = before_publish;
    gate.pause_index = 0;
    active_gate.store(&gate, std::memory_order_release);
    std::thread earlier([&] { queue.push(line(0)); });

    {
        std::unique_lock lock(gate.mutex);
        gate.cv.wait(lock, [&] { return gate.paused; });
    }
    fill(queue, nanolog::Buffer::size - 1);

    nanolog::NanoLogLine out = line();
    EXPECT_FALSE(queue.try_pop(out));
    EXPECT_EQ(gate.destroyed_count.load(std::memory_order_acquire), 0);

    {
        std::lock_guard lock(gate.mutex);
        gate.released = true;
    }
    gate.cv.notify_one();
    earlier.join();

    for (std::size_t i = 0; i < nanolog::Buffer::size; ++i) {
        ASSERT_TRUE(queue.try_pop(out));
        ASSERT_EQ(sequence_of(out), i == 0 ? 0 : filler);
    }
    EXPECT_EQ(gate.destroyed_count.load(std::memory_order_acquire), 1);
    active_gate.store(nullptr, std::memory_order_release);
}

// Four threads that push `per_thread` records each, numbered from `first` on, from the same moment.
void
push_from_four_threads(nanolog::QueueBuffer &queue, std::size_t const first, std::size_t const per_thread) {
    std::atomic<bool>        start{false};
    std::vector<std::thread> writers;
    for (std::size_t t = 0; t < 4; ++t)
        writers.emplace_back([&, t] {
            while (!start.load(std::memory_order_acquire))
                std::this_thread::yield();
            for (std::size_t i = 0; i < per_thread; ++i)
                queue.push(line(first + t * per_thread + i));
        });
    start.store(true, std::memory_order_release);
    for (auto &writer : writers)
        writer.join();
}

/**
 * @test Four producers that cross a rollover together, and a consumer behind them, lose no record and read none twice:
 *       two rollovers.
 */
TEST(GuaranteedLoggerBuffer, ConcurrentProducersCrossRolloverWithoutLoss) {
    nanolog::QueueBuffer  queue;
    constexpr std::size_t rollovers = 2, before = 500, per_thread = 531, a_crossing = 4 * per_thread;
    std::vector<bool>     seen(rollovers * a_crossing, false);
    std::size_t           fillers = 0, received_fillers = 0;
    std::atomic<bool>     done{false};

    std::thread consumer([&] {
        take_all(queue, done, [&](nanolog::NanoLogLine const &record) {
            auto const sequence = sequence_of(record);
            if (sequence == filler)
                ++received_fillers;
            else if (sequence >= seen.size() || seen[sequence])
                ADD_FAILURE() << "duplicate or invalid record " << sequence;
            else
                seen[sequence] = true;
        });
    });
    for (std::size_t n = 0; n < rollovers; ++n) { // each time, the Buffer has room for `before` records more
        std::size_t const count = nanolog::Buffer::size - before - (n == 0 ? 0 : a_crossing - before);
        fill(queue, count);
        fillers += count;
        push_from_four_threads(queue, n * a_crossing, per_thread);
    }
    done.store(true, std::memory_order_release);
    consumer.join();

    EXPECT_EQ(received_fillers, fillers);
    for (std::size_t i = 0; i < seen.size(); ++i)
        ASSERT_TRUE(seen[i]) << "missing record " << i;
}

/**
 * @test A rotation that cannot allocate the next Buffer loses a line, never the queue (Huly QB-1283).
 * @brief The record that fills a Buffer rotates to the next one. That allocation threw std::bad_alloc out of its push,
 *        the index left past the Buffer's end and no next Buffer made: every later push, on any thread, spun for ever
 *        waiting for a reset that never came -- a core thread inside its log line, and Main::join() never returned.
 *        Now the filling record stays in and the rotation is left pending; the next push takes it, and drops ITSELF
 *        when it fails again -- at the records this time, the Buffer itself allocated and freed --; the one after, with
 *        memory back, rotates, writes at CRIT how many were dropped, then itself.
 */
TEST(GuaranteedLoggerBuffer, ARotationThatCannotAllocateLosesALineNeverTheQueue) {
    hooks_disarmed_at_exit const disarm;
    failed_allocations.store(0);
    nanolog::QueueBuffer queue;
    fill(queue, nanolog::Buffer::size - 1);

    fail_allocations(a_buffer, 1);
    queue.push(line(nanolog::Buffer::size - 1)); // fills the Buffer: its rotation fails at the Buffer
    EXPECT_EQ(failed_allocations.load(), 1) << "the push that filled the Buffer allocated no next one";

    fail_allocations(its_records, 1);
    queue.push(line(nanolog::Buffer::size)); // takes the pending rotation, which fails again: dropped, and never waits
    EXPECT_EQ(failed_allocations.load(), 2) << "the next push did not take the pending rotation";
    fail_allocations(0, 0);

    queue.push(line(nanolog::Buffer::size + 1)); // memory back: the rotation succeeds

    nanolog::NanoLogLine out = line();
    for (std::size_t i = 0; i < nanolog::Buffer::size; ++i) {
        ASSERT_TRUE(queue.try_pop(out)) << "missing record " << i;
        ASSERT_EQ(sequence_of(out), i + 1 < nanolog::Buffer::size ? filler : i);
    }
    ASSERT_TRUE(queue.try_pop(out)) << "nothing after the full Buffer";
    auto const dropped = text_of(out);
    EXPECT_NE(dropped.find("[CRIT]"), std::string::npos) << dropped;
    EXPECT_NE(dropped.find("[nanolog] 1 log line(s) dropped"), std::string::npos) << "no line says what was dropped: " << dropped;
    ASSERT_TRUE(queue.try_pop(out)) << "the line pushed with memory back is missing";
    EXPECT_EQ(sequence_of(out), nanolog::Buffer::size + 1);
    EXPECT_FALSE(queue.try_pop(out)) << "the dropped line was queued after all";
}

/**
 * @test Producers that meet failing rotations lose only the lines that were dropped, and those are counted; none waits
 *       for ever (Huly QB-1283).
 * @brief Four producers cross the first rollover while 40 rotations in a row cannot allocate their records (the Buffer
 *        itself allocated, then freed): the push that filled the Buffer keeps its record, each of the 39 later attempts
 *        drops its own, then one succeeds and writes the count. Every record is read once, or counted once.
 */
TEST(GuaranteedLoggerBuffer, ProducersThroughFailingRotationsLoseOnlyTheLinesTheyCount) {
    hooks_disarmed_at_exit const disarm;
    failed_allocations.store(0);
    nanolog::QueueBuffer  queue;
    constexpr std::size_t before = 500, per_thread = 1031, total = 4 * per_thread;
    constexpr int         failures = 40;
    std::vector<bool>     seen(total, false);
    std::size_t           received = 0, received_fillers = 0;
    std::uint64_t         dropped = 0;
    std::atomic<bool>     done{false};

    fail_allocations(its_records, failures); // each rotation allocates its Buffer, then fails at its records
    std::thread consumer([&] {
        take_all(queue, done, [&](nanolog::NanoLogLine &record) {
            auto const sequence = number_in(record);
            if (!sequence) {
                auto const text = text_of(record);
                auto const at   = text.find("[nanolog] ");
                ASSERT_NE(at, std::string::npos) << text;
                dropped += std::stoull(text.substr(at + 10));
            } else if (*sequence == filler) {
                ++received_fillers;
            } else if (*sequence >= total || seen[*sequence]) {
                ADD_FAILURE() << "duplicate or invalid record " << *sequence;
            } else {
                seen[*sequence] = true;
                ++received;
            }
        });
    });
    fill(queue, nanolog::Buffer::size - before);
    push_from_four_threads(queue, 0, per_thread);
    done.store(true, std::memory_order_release);
    consumer.join();
    fail_allocations(0, 0);

    EXPECT_EQ(failed_allocations.load(), failures);
    EXPECT_EQ(dropped, static_cast<std::uint64_t>(failures - 1)) << "the filling push drops nothing, each later failure one";
    EXPECT_EQ(received + dropped, total) << "a line was lost without being counted, or counted and read";
    EXPECT_EQ(received_fillers, nanolog::Buffer::size - before);
}

// How often a thread that waits for a Buffer gave its CPU up: a thread counts it while it has set this.
thread_local std::atomic<int> *yields_of_this_thread = nullptr;

void
give_the_cpu_up() noexcept {
    if (yields_of_this_thread != nullptr)
        yields_of_this_thread->fetch_add(1, std::memory_order_release);
    std::this_thread::yield();
}

/// Lets a held allocation go and waits for the threads it holds, whatever a case ends with.
struct let_go_at_exit {
    HeldAllocation            &held;
    std::vector<std::thread *> threads;
    ~let_go_at_exit() {
        held.released.store(true, std::memory_order_release);
        for (auto *const thread : threads)
            if (thread->joinable())
                thread->join();
    }
};

/**
 * @test A record that finds the Buffer full while another thread allocates the next one waits for that Buffer: it makes
 *       none of its own, gives its CPU up, and is written after the record that filled the full one (Huly QB-1376).
 * @brief The thread that filled the Buffer is held inside its allocation; the other's record is seen past the Buffer's
 *        end by the number it claimed. With that allocation refused in the end, the thread that waits takes the pending
 *        rotation over: its record is written all the same, nothing is dropped.
 */
TEST(GuaranteedLoggerBuffer, ARecordThatMeetsTheAllocationOfTheNextBufferWaitsForIt) {
    for (bool const refused : {false, true}) {
        SCOPED_TRACE(refused ? "the allocation is refused in the end" : "the allocation succeeds");
        hooks_disarmed_at_exit const disarm;
        nanolog::QueueBuffer         queue;
        auto const                  &next_number = queue.*qb::io::test::private_member<next_record_number>::pointer;
        fill(queue, nanolog::Buffer::size - 1);

        HeldAllocation held;
        buffers_asked.store(0);
        failed_allocations.store(0);
        fail_allocations(a_buffer, refused ? 1 : 0);
        held_allocation.store(&held);
        std::atomic<int>  yields{0};
        std::atomic<bool> pushed{false};
        std::thread       filling, waiting;
        {
            let_go_at_exit const let_go{held, {&filling, &waiting}};
            filling = std::thread([&] { queue.push(line(1)); });
            wait_until([&] { return held.reached.load(std::memory_order_acquire); });
            waiting = std::thread([&] {
                yields_of_this_thread = &yields;
                queue.push(line(2));
                pushed.store(true, std::memory_order_release);
            });
            wait_until([&] { return next_number.load(std::memory_order_acquire) > nanolog::Buffer::size; });
            // A thread that gives its CPU up does it at once and for as long as it waits: only one that never does takes a minute.
            auto const until = std::chrono::steady_clock::now() + std::chrono::minutes(1);
            while (yields.load(std::memory_order_acquire) <= 100 && !pushed.load(std::memory_order_acquire)
                   && std::chrono::steady_clock::now() < until)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            EXPECT_GT(yields.load(std::memory_order_acquire), 100) << "a record waits for its Buffer without giving its CPU up";
            EXPECT_FALSE(pushed.load(std::memory_order_acquire)) << "a record was let go with no Buffer to take it";
        }

        EXPECT_EQ(failed_allocations.load(), refused ? 1 : 0);
        EXPECT_EQ(buffers_asked.load(), refused ? 2 : 1) << "two threads allocated the next Buffer";
        nanolog::NanoLogLine out = line();
        for (std::size_t i = 0; i < nanolog::Buffer::size - 1; ++i) {
            ASSERT_TRUE(queue.try_pop(out)) << "missing record " << i;
            ASSERT_EQ(sequence_of(out), filler);
        }
        for (std::uint64_t const number : {1u, 2u}) {
            ASSERT_TRUE(queue.try_pop(out)) << "record " << number << " was dropped";
            EXPECT_EQ(sequence_of(out), number) << text_of(out);
        }
        EXPECT_FALSE(queue.try_pop(out)) << "a record more: " << text_of(out);
    }
}

namespace {
nanolog::QueueBuffer *count_case_queue = nullptr;
}

/**
 * @test A count line that cannot be queued keeps its count (Huly QB-1283)
 * @brief Two lines are dropped while rotations fail. The rotation that then succeeds writes their count; before it
 *        does, other records fill the new Buffer, whose own rotation fails: the count line finds the rotation pending,
 *        tries it, fails, and is dropped. Dropped, it counted ONE -- and the two lines it reported were never said. It
 *        puts its two back: the next rotation that succeeds writes 2. (The hook stands for the other threads: it runs
 *        between the rotation's success and its count.)
 */
TEST(GuaranteedLoggerBuffer, ACountLineThatCannotBeQueuedKeepsItsCount) {
    failed_allocations.store(0);
    nanolog::QueueBuffer queue;
    count_case_queue = &queue;
    hooks_disarmed_at_exit const disarm; // destroyed before the queue: no step runs on it once the case ended
    fill(queue, nanolog::Buffer::size - 1);
    fail_allocations(a_buffer, 3);
    queue.push(line(nanolog::Buffer::size - 1)); // fills the first Buffer: its rotation fails, left pending
    queue.push(line(1000000));                   // dropped
    queue.push(line(1000001));                   // dropped
    ASSERT_EQ(failed_allocations.load(), 3);
    once_rotated.store(+[] {
        // The rotation the next push makes succeeded: fill its Buffer before the count goes in, the last record's own
        // rotation failing; the count line's attempt fails too.
        fill(*count_case_queue, nanolog::Buffer::size - 1);
        fail_allocations(a_buffer, 2);
        count_case_queue->push(line(2000000 + nanolog::Buffer::size - 1));
    });
    queue.push(line(3000000)); // its rotation succeeds; the count line dropped; then it rotates again, and goes in
    EXPECT_EQ(failed_allocations.load(), 5);
    fail_allocations(0, 0);
    EXPECT_EQ(once_rotated.load(), nullptr) << "no rotation succeeded";

    nanolog::NanoLogLine out = line();
    for (std::size_t i = 0; i < nanolog::Buffer::size; ++i) {
        ASSERT_TRUE(queue.try_pop(out)) << "missing record " << i;
        ASSERT_EQ(sequence_of(out), i + 1 < nanolog::Buffer::size ? filler : i);
    }
    for (std::size_t i = 0; i < nanolog::Buffer::size; ++i) {
        ASSERT_TRUE(queue.try_pop(out)) << "missing record " << i << " of the second Buffer";
        ASSERT_EQ(sequence_of(out), i + 1 < nanolog::Buffer::size ? filler : 2000000 + i);
    }
    ASSERT_TRUE(queue.try_pop(out)) << "no line says what was dropped";
    auto const count = text_of(out);
    EXPECT_NE(count.find("[nanolog] 2 log line(s) dropped"), std::string::npos)
        << "the count line dropped took the count it carried with it: " << count;
    ASSERT_TRUE(queue.try_pop(out));
    EXPECT_EQ(sequence_of(out), 3000000u);
    EXPECT_FALSE(queue.try_pop(out));
    count_case_queue = nullptr;
}

// =============================================================================
// THE LOGGER initialize() REPLACES (Huly QB-1207)
// =============================================================================
// initialize() destroyed the logger it replaced -- its writer thread, its queue and the queue's Buffers -- and only
// THEN published the new one. A thread that had read the old logger and was still inside its log statement wrote into
// the freed queue; and while the old one drained, every other thread kept pushing into it, so a thread logging faster
// than the writer drained kept initialize() from ever returning. These cases drive the global logger of this private
// copy of nanolog.cpp (no qb-io archive, no LogInitializer), through NANO_LOG as a program does.

// A unique, empty directory per test and per run, removed afterwards.
class LogDir {
public:
    LogDir() {
        const auto *info = ::testing::UnitTest::GetInstance()->current_test_info();
        _path            = std::filesystem::temp_directory_path()
                           / (std::string("qb-guaranteed-logger-") + info->name() + "-" + std::to_string(std::random_device{}()));
        std::error_code ec;
        std::filesystem::remove_all(_path, ec);
        std::filesystem::create_directories(_path);
    }
    ~LogDir() {
        // The published logger writes into this directory: point it elsewhere first, or its open file keeps the
        // directory from being removed on Windows. The sink is one file per machine, truncated each time.
        std::error_code ec;
        auto const      sink = std::filesystem::temp_directory_path() / "qb-guaranteed-logger-sink";
        std::filesystem::create_directories(sink, ec);
        nanolog::initialize(nanolog::GuaranteedLogger(), sink / "sink", 1);
        std::filesystem::remove_all(_path, ec);
    }
    std::filesystem::path const &
    path() const noexcept {
        return _path;
    }

private:
    std::filesystem::path _path;
};

std::string
read_file(std::filesystem::path const &path) {
    std::ifstream      in(path); // as text: a line of the log ends as the platform's text files do
    std::ostringstream content;
    content << in.rdbuf();
    return content.str();
}

// How many times each `line <n>`, n < count, was written to the files of `dir`; a line of another shape counts at count.
std::vector<int>
lines_written(std::filesystem::path const &dir, std::size_t const count) {
    std::vector<int> seen(count + 1, 0);
    for (auto const &entry : std::filesystem::directory_iterator(dir)) {
        std::istringstream text(read_file(entry.path()));
        for (std::string line; std::getline(text, line);) {
            auto const at = line.rfind("] line ");
            ++seen[at == std::string::npos ? count : std::min<std::size_t>(std::stoull(line.substr(at + 7)), count)];
        }
    }
    return seen;
}

/**
 * @test A thread inside its log statement when initialize() replaces the logger finishes into memory that is still
 *       there, and its line is not lost.
 * @brief The hook holds the thread in the replaced logger's Buffer, its slot filled and not yet published -- what a
 *        thread preempted inside NANO_LOG looks like. initialize() used to free that Buffer (`destroyed` fired) before
 *        it returned, and the thread then published into freed memory: AddressSanitizer reports the use after free.
 *        The held line is written by the next initialize() of the same kind, which takes the replaced logger back.
 */
TEST(GuaranteedLoggerReplacement, AThreadStillInsideTheReplacedLoggerNeverReachesFreedMemory) {
    LogDir const dir;
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "first", 1);
    // Once it is in the file (every line is flushed as it is written), the writer has passed its slot: a Buffer that
    // slot retired is gone before the gate counts.
    NANO_LOG(nanolog::LogLevel::INFO) << "before the replacement";
    wait_until([&] { return read_file(dir.path() / "first.1.log").find("before the replacement") != std::string::npos; });

    Gate gate;
    gate.pause_phase = before_publish; // its slot filled, not yet published
    gate.marked_only = true;
    active_gate.store(&gate, std::memory_order_release);
    std::thread straggler([] {
        marked_thread = true;
        NANO_LOG(nanolog::LogLevel::INFO) << "held inside the replaced logger";
    });
    {
        std::unique_lock lock(gate.mutex);
        gate.cv.wait(lock, [&] { return gate.paused; });
    }

    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "second", 1);
    EXPECT_EQ(gate.destroyed_count.load(std::memory_order_acquire), 0)
        << "initialize() freed the replaced logger's Buffer under a thread still writing into it";

    {
        std::lock_guard lock(gate.mutex);
        gate.released = true;
    }
    gate.cv.notify_one();
    straggler.join();
    active_gate.store(nullptr, std::memory_order_release);

    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "third", 1);  // takes the first logger back
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "fourth", 1); // completes third.1.log
    EXPECT_NE(read_file(dir.path() / "third.1.log").find("held inside the replaced logger"), std::string::npos)
        << "the line of the thread held across the replacement was lost";
    EXPECT_EQ(read_file(dir.path() / "second.1.log"), "") << "nothing was logged while the second logger was published";
}

/**
 * @test A line logged while initialize() waits for the replaced logger to drain goes to the new logger.
 * @brief The hook holds the replaced logger's writer at the start of its last drain -- inside initialize(). The
 *        replaced logger used to stay published until it was destroyed, so every thread kept pushing into it while
 *        it drained: a thread that logged faster than the writer wrote kept initialize() from returning at all
 *        (measured on the base: one call took 2.2 s, and returned only when its producer stopped). The new logger is
 *        published first, so this line lands in it, and the replaced one drains only what it already held.
 */
TEST(GuaranteedLoggerReplacement, ALineLoggedWhileTheReplacedLoggerDrainsGoesToTheNewOne) {
    LogDir const dir;
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "old", 1);

    Gate gate;
    gate.pause_phase = writer_draining;
    gate.pause_index = 0;
    active_gate.store(&gate, std::memory_order_release);
    std::thread replacer([&] { nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "new", 1); });
    {
        std::unique_lock lock(gate.mutex);
        gate.cv.wait(lock, [&] { return gate.paused; });
    }
    NANO_LOG(nanolog::LogLevel::INFO) << "logged while the replaced logger drains";
    {
        std::lock_guard lock(gate.mutex);
        gate.released = true;
    }
    gate.cv.notify_one();
    replacer.join();
    active_gate.store(nullptr, std::memory_order_release);

    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "after", 1); // completes new.1.log
    EXPECT_NE(read_file(dir.path() / "new.1.log").find("logged while the replaced logger drains"), std::string::npos)
        << "a line logged during the replacement went to the logger being replaced";
    EXPECT_EQ(read_file(dir.path() / "old.1.log"), "");
}

/**
 * @test Replacing the logger again and again, from two threads, while a third logs, loses no line and writes none
 *       twice.
 * @brief The producer logs slower than the writer writes, so each replaced logger drains at once and the producer is
 *        still logging when the replaced logger used to be destroyed: its next line went into freed memory
 *        (AddressSanitizer, ThreadSanitizer). Two replacing threads also race initialize() against itself, which
 *        reset one std::unique_ptr from both. Each replacement waits for the producer to log a whole line after the
 *        one before it, so every logger replaced had one. The count is exact: a line a producer left in a replaced logger is
 *        written when that logger is taken back, as the last two replacements do once nobody logs.
 */
TEST(GuaranteedLoggerReplacement, ReplacementsUnderLoggingLoseNoLine) {
    LogDir const dir;
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "0", 1);

    std::atomic<bool>          stop{false};
    std::atomic<std::uint64_t> logged{0};
    std::thread                producer([&] {
        for (std::uint64_t n = 0; !stop.load(std::memory_order_relaxed); ++n) {
            NANO_LOG(nanolog::LogLevel::INFO) << "line " << n;
            logged.fetch_add(1, std::memory_order_release);
            std::this_thread::sleep_for(std::chrono::microseconds(20)); // slower than the writer: it never lags
        }
    });
    while (logged.load(std::memory_order_acquire) == 0)
        std::this_thread::yield();

    std::atomic<int> next_file{1};
    auto const       replace = [&] {
        for (int i = 0; i < 8; ++i) {
            nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / std::to_string(next_file.fetch_add(1)), 1);
            // The line in flight, then one begun after the replacement. Relaxed: the wait orders nothing for a race to hide behind.
            for (auto const at = logged.load(std::memory_order_relaxed); logged.load(std::memory_order_relaxed) < at + 2;)
                std::this_thread::yield();
        }
    };
    std::thread first(replace);
    std::thread second(replace);
    first.join();
    second.join();
    stop.store(true, std::memory_order_relaxed);
    producer.join();

    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "flush-a", 1);
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "flush-b", 1);
    std::uint64_t const count = logged.load();
    auto const          seen  = lines_written(dir.path(), count);
    for (std::uint64_t n = 0; n < count; ++n)
        ASSERT_EQ(seen[n], 1) << "line " << n << " was written " << seen[n] << " times";
    EXPECT_EQ(seen[count], 0) << "lines that are none of the producer's";
}

/**
 * @test A logger initialize() takes back reports whether ITS file opened, not the file of its first life.
 * @brief log_file_opened() is how qb::io::log::init() knows to warn that every line is discarded (Huly QB-327); the
 *        third initialize() below takes back the first logger, whose own first file opened, for a path that cannot be
 *        opened -- a directory of that name.
 */
TEST(GuaranteedLoggerReplacement, ALoggerTakenBackReportsWhetherItsNewFileOpened) {
    LogDir const dir;
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "a", 1);
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "b", 1);
    EXPECT_TRUE(nanolog::log_file_opened());
    std::filesystem::create_directories(dir.path() / "blocked.1.log"); // a directory where the file would go
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "blocked", 1);
    EXPECT_FALSE(nanolog::log_file_opened()) << "a logger taken back reported the file of its previous life";
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "c", 1);
    EXPECT_TRUE(nanolog::log_file_opened());
}

/**
 * @test log_file_opened() answers, on a thread that called initialize(), for that thread's last call -- not for a call
 *       another thread made since.
 * @brief qb::io::log::init() opens, then asks: with two init calls racing, the answer was the other call's, so one init
 *        warned about the wrong file and the other's failure went unreported (the first thread's open failed, the
 *        second's succeeded, and the first was told its file opened).
 */
TEST(GuaranteedLoggerReplacement, LogFileOpenedAnswersForTheCallingThreadsLastInitialize) {
    LogDir const dir;
    std::filesystem::create_directories(dir.path() / "blocked.1.log"); // a directory where the file would go
    bool        reported = true;
    std::thread first([&] {
        nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "blocked", 1); // cannot be opened
        std::thread second([&] { nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "fine", 1); });
        second.join(); // another thread's initialize(), which opened its file, since
        reported = nanolog::log_file_opened();
    });
    first.join();
    EXPECT_FALSE(reported) << "log_file_opened() answered for another thread's initialize()";
}

/**
 * @test On a thread that never called initialize(), log_file_opened() answers for the published logger.
 * @brief The calling thread's own answer is a thread_local; any other thread reads the published logger, under the lock.
 */
TEST(GuaranteedLoggerReplacement, LogFileOpenedAnswersForThePublishedLoggerOnAnotherThread) {
    LogDir const dir;
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "open", 1);
    bool answer = false;
    std::thread([&] { answer = nanolog::log_file_opened(); }).join();
    EXPECT_TRUE(answer) << "the published logger's file opened";
    std::filesystem::create_directories(dir.path() / "blocked.1.log"); // a directory where the file would go
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "blocked", 1);
    std::thread([&] { answer = nanolog::log_file_opened(); }).join();
    EXPECT_FALSE(answer) << "another thread was told the published logger's file opened";
}

/**
 * @test log_file_opened() on a thread that never called initialize() races no initialize() (ThreadSanitizer).
 * @brief Such a thread reads the published logger's opened flag, which restart() writes when it takes a logger back --
 *        perhaps the one that thread read just before: the read is under initialize()'s lock, so ordered after it.
 *        The thread is known to read between two calls of initialize(), and goes on reading during them.
 */
TEST(GuaranteedLoggerReplacement, LogFileOpenedOnAnotherThreadRacesNoInitialize) {
    LogDir const dir;
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "start", 1); // a logger whose file opened, alone too
    ASSERT_TRUE(nanolog::log_file_opened()) << "the setup's own file did not open";
    std::atomic<bool> done{false};
    std::atomic<int>  wrong{0};
    std::atomic<int>  reads{0}; // relaxed throughout: it orders nothing for a race to hide behind
    std::thread       reader([&] {
        do {
            if (!nanolog::log_file_opened())
                wrong.fetch_add(1, std::memory_order_relaxed);
            reads.fetch_add(1, std::memory_order_relaxed);
            std::this_thread::yield();
        } while (!done.load(std::memory_order_acquire));
    });
    for (int i = 0; i < 100; ++i) {
        nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / std::to_string(i), 1);
        // The read in flight, then one begun after this call.
        for (int const at = reads.load(std::memory_order_relaxed); reads.load(std::memory_order_relaxed) < at + 2;)
            std::this_thread::yield();
    }
    done.store(true, std::memory_order_release);
    reader.join();
    EXPECT_EQ(wrong.load(), 0) << "the published logger's file opened every time";
}

/**
 * @test A roll of the log file that cannot allocate its next stream writes on into the current file, and rolls a little
 *       further (Huly QB-1283).
 * @brief The roll closed the current file, then allocated the next stream: std::bad_alloc out of the writer thread
 *        ended the program -- its entry is noexcept. The next stream is allocated first now, and the current file kept
 *        when it cannot be: every line is written once, and the roll happens.
 */
TEST(GuaranteedLoggerReplacement, ARollThatCannotAllocateWritesOnIntoTheCurrentFile) {
    hooks_disarmed_at_exit const disarm;
    failed_allocations.store(0);
    LogDir const dir;
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "roll", 1); // a roll past 1 MiB
    fail_allocations(a_log_file, 1);
    std::string const       padding(1000, 'p');
    constexpr std::uint64_t count = 2500; // about 2.6 MiB
    for (std::uint64_t n = 0; n < count; ++n)
        NANO_LOG(nanolog::LogLevel::INFO) << "line " << n << ' ' << padding;
    // The writer reaches its roll on its own thread: the armed failure is its, never the next logger's file -- which
    // initialize() opens on this thread, and whose failure would throw out of it.
    wait_until([] { return failed_allocations.load(std::memory_order_acquire) != 0; });
    fail_allocations(0, 0);
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "flush", 1); // drained: every file complete, closed

    EXPECT_EQ(failed_allocations.load(), 1) << "no roll allocated its next file";
    auto const seen = lines_written(dir.path(), count);
    for (std::uint64_t n = 0; n < count; ++n)
        ASSERT_EQ(seen[n], 1) << "line " << n << " was written " << seen[n] << " times";
    EXPECT_EQ(seen[count], 0) << "lines that are none of this case's";
    EXPECT_TRUE(std::filesystem::exists(dir.path() / "roll.2.log")) << "the roll was not tried again";
}

/**
 * @test The stopped logger taken back first is the one stopped longest ago, so what a late thread left in it is written
 *       even while other initialize() calls alternate queues.
 * @brief A thread is held inside logger P when initialize() replaces it by Q; a ring logger then replaces Q. The next
 *        guaranteed initialize() must take P back -- stopped first -- and write the held line; taking the newest
 *        stopped logger (Q) instead would leave P, and its line, waiting for ever while calls alternate. The second
 *        round holds a line in Q, created after P: it rejects a choice by creation order, either way.
 */
TEST(GuaranteedLoggerReplacement, TheLoggerStoppedLongestAgoIsTakenBackFirst) {
    LogDir const dir;
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "p", 1);
    Gate gate;
    gate.pause_phase = before_publish;
    gate.marked_only = true;
    active_gate.store(&gate, std::memory_order_release);
    std::thread straggler([] {
        marked_thread = true;
        NANO_LOG(nanolog::LogLevel::INFO) << "held inside P";
    });
    {
        std::unique_lock lock(gate.mutex);
        gate.cv.wait(lock, [&] { return gate.paused; });
    }
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "q", 1); // P stopped, holding the line
    {
        std::lock_guard lock(gate.mutex);
        gate.released = true;
    }
    gate.cv.notify_one();
    straggler.join();
    active_gate.store(nullptr, std::memory_order_release);

    nanolog::initialize(nanolog::NonGuaranteedLogger(1), dir.path() / "ring", 1); // Q stopped, after P
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "c", 1);        // takes P back
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "d", 1);        // takes Q back; completes c.1.log
    EXPECT_NE(read_file(dir.path() / "c.1.log").find("held inside P"), std::string::npos)
        << "the newest stopped logger was taken back, and the line held in the older one is still waiting";

    Gate again;
    again.pause_phase = before_publish;
    again.marked_only = true;
    active_gate.store(&again, std::memory_order_release);
    std::thread late([] {
        marked_thread = true;
        NANO_LOG(nanolog::LogLevel::INFO) << "held inside Q";
    });
    {
        std::unique_lock lock(again.mutex);
        again.cv.wait(lock, [&] { return again.paused; });
    }
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "e", 1); // takes P back; Q stopped, holding the line
    {
        std::lock_guard lock(again.mutex);
        again.released = true;
    }
    again.cv.notify_one();
    late.join();
    active_gate.store(nullptr, std::memory_order_release);

    nanolog::initialize(nanolog::NonGuaranteedLogger(1), dir.path() / "ring-again", 1); // P stopped, after Q
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "f", 1);              // takes Q back
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "g", 1);              // completes f.1.log
    EXPECT_NE(read_file(dir.path() / "f.1.log").find("held inside Q"), std::string::npos)
        << "the oldest logger was taken back instead of the one stopped longest ago";
}

// =============================================================================
// A LOG FILE THAT CANNOT BE OPENED, OR DOES NOT TAKE A LINE (Huly QB-1284)
// =============================================================================
// A roll opened its next file before it closed the current one and never asked whether it was open: at the descriptor
// limit the log was lost for good. A failed write was counted as bytes, under 0, read as unsigned past every roll size:
// each line opened a next file, or, where that one could not be opened, ended the log.

// The lines of a log file, without their header; a line with none is given whole.
std::vector<std::string>
texts_of(std::filesystem::path const &file) {
    std::vector<std::string> texts;
    std::istringstream       in(read_file(file));
    for (std::string text; std::getline(in, text);) {
        auto const at = text.find("] ");
        texts.push_back(at == std::string::npos ? text : text.substr(at + 2));
    }
    return texts;
}

std::size_t
files_in(std::filesystem::path const &dir) {
    return static_cast<std::size_t>(std::distance(std::filesystem::directory_iterator(dir), std::filesystem::directory_iterator()));
}

/**
 * @test A roll whose next file cannot be opened loses no line: the current file is written on, the roll is tried again
 *       64 KiB further, and made once it can be.
 * @brief The refusal is the descriptor limit's. Tried again a line, a next file that never opens would cost a call a
 *        line for ever.
 */
TEST(GuaranteedLoggerFile, ARollThatCannotOpenItsNextFileWritesOnAndIsTriedAgainLater) {
    LogDir const              dir;
    disk_mended_at_exit const mended;
    nanolog::FileWriter       log(dir.path() / "log", 1);
    std::string const         padding(1000, 'x');
    std::uint64_t             n    = 0;
    auto const                logs = [&](std::uint64_t const count) {
        for (std::uint64_t const end = n + count; n < end; ++n) {
            auto record = line();
            record << ' ' << padding << "] line " << n;
            log.write(record);
        }
    };
    logs(900);
    ASSERT_EQ(disk_opens.exchange(0), 1) << "the first file, and no roll yet";
    disk_open_error.store(EMFILE);
    logs(500); // past 1 MiB, then about 300 lines of 1 KiB further: a try each 64 KiB
    EXPECT_GE(disk_opens.load(), 2) << "the roll was not tried again";
    EXPECT_LE(disk_opens.load(), 8) << "the roll was tried at each line";
    EXPECT_EQ(files_in(dir.path()), 1u);
    disk_open_error.store(0);
    logs(100);
    EXPECT_TRUE(std::filesystem::exists(dir.path() / "log.2.log")) << "the roll was never made";
    EXPECT_EQ(files_in(dir.path()), 2u);
    auto const seen = lines_written(dir.path(), n);
    for (std::uint64_t i = 0; i < n; ++i)
        ASSERT_EQ(seen[i], 1) << "line " << i << " was written " << seen[i] << " times";
    EXPECT_EQ(seen[n], 0) << "lines that are none of this case's";
}

/**
 * @test While the disk is full, a line costs one write that fails, and no file; the lines not written are counted, and
 *       told once there is room again -- after the end of the one the disk took the beginning of --; every later line is
 *       written.
 */
TEST(GuaranteedLoggerFile, AFullDiskDropsLinesAndTheLogSaysHowManyOnceItWritesAgain) {
    LogDir const              dir;
    disk_mended_at_exit const mended;
    nanolog::FileWriter       log(dir.path() / "log", 1);
    auto const                logs = [&](std::uint64_t const from, std::uint64_t const to) {
        for (std::uint64_t n = from; n < to; ++n) {
            auto record = line(n);
            log.write(record);
        }
    };
    logs(0, 3);
    disk_writes.store(0);
    disk_opens.store(0);
    // The beginning of a line, and no more: cut inside its timestamp. Further on, the cut falls right after the thread's
    // number for a number of four digits, as Windows gives, and the mark would be read as the end of the header.
    disk_room.store(20);
    logs(3, 1003);
    EXPECT_EQ(disk_opens.load(), 0) << "a full disk was asked for more files";
    EXPECT_EQ(disk_writes.load(), 1001) << "one write a line, two for the one written in part";
    EXPECT_EQ(files_in(dir.path()), 1u);
    EXPECT_NE(read_file(dir.path() / "log.1.log").back(), '\n') << "the case wrote no line in part";

    disk_room.store(-1);
    logs(1003, 1006);
    auto const texts = texts_of(dir.path() / "log.1.log");
    ASSERT_EQ(texts.size(), 8u) << read_file(dir.path() / "log.1.log");
    EXPECT_EQ(texts[2], "2");
    std::string const cut = " [cut: the log file could not be written]";
    ASSERT_EQ(texts[3].size(), 20 + cut.size()) << texts[3];
    EXPECT_EQ(texts[3].substr(20), cut) << "a line written in part is not said to be: " << texts[3];
    EXPECT_EQ(texts[4], "[nanolog] 1000 log line(s) dropped: the log file could not be written, errno " + std::to_string(ENOSPC));
    EXPECT_EQ(texts[5], "1003");
    EXPECT_EQ(texts[6], "1004");
    EXPECT_EQ(texts[7], "1005");
}

/**
 * @test A line taken in part is said to be, wherever it was cut: right after a newline of its own text too.
 */
TEST(GuaranteedLoggerFile, ALineCutAtANewlineOfItsOwnTextIsMarkedToo) {
    LogDir const              dir;
    disk_mended_at_exit const mended;
    nanolog::FileWriter       log(dir.path() / "log", 1);
    std::ostringstream        header;
    line().stringify(header);
    auto two = line(), next = line(2);
    two << "first\nsecond";
    disk_room.store(static_cast<long long>(header.str().size() - 1 + std::strlen("first\n")));
    log.write(two);
    disk_room.store(-1);
    log.write(next);
    auto const texts = texts_of(dir.path() / "log.1.log");
    ASSERT_EQ(texts.size(), 4u) << read_file(dir.path() / "log.1.log");
    EXPECT_EQ(texts[0], "0first");
    EXPECT_EQ(texts[1], " [cut: the log file could not be written]");
    EXPECT_NE(texts[2].find("[nanolog] 1 log line(s) dropped"), std::string::npos) << texts[2];
    EXPECT_EQ(texts[3], "2");
}

/**
 * @test A line is written whole whatever its length and however few bytes a write takes, interrupted or not.
 */
TEST(GuaranteedLoggerFile, ALineOfAnyLengthIsWrittenWhole) {
    LogDir const              dir;
    disk_mended_at_exit const mended;
    nanolog::FileWriter       log(dir.path() / "log", 64);
    std::string               expected;
    auto const                logs = [&](std::size_t const length) {
        std::string text(length, ' ');
        for (std::size_t i = 0; i < length; ++i)
            text[i] = static_cast<char>('a' + (i * 7 + length) % 26);
        auto record = line();
        record << text << length;
        std::ostringstream whole;
        record.stringify(whole);
        expected += whole.str();
        log.write(record);
    };
    for (std::size_t length = 7900; length < 8300; ++length) // the buffer's 8192 bytes, header, text and number
        logs(length);
    logs(100000);
    disk_interrupted.store(true);
    for (int const at_once : {1, 7, 8191}) {
        disk_at_once.store(at_once);
        logs(50);
        logs(20000);
    }
    EXPECT_EQ(read_file(dir.path() / "log.1.log"), expected);
}

/**
 * @test The count of the lines a file did not take is told in it when its logger stops, no line logged since.
 */
TEST(GuaranteedLoggerFile, TheLinesAFullDiskDroppedAreToldWhenTheLoggerStops) {
    LogDir const              dir;
    disk_mended_at_exit const mended;
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "log", 1);
    disk_room.store(0);
    std::uint64_t const handled = records_handled.load();
    for (int i = 0; i < 5; ++i)
        NANO_LOG(nanolog::LogLevel::INFO) << "line " << i;
    wait_until([&] { return records_handled.load(std::memory_order_acquire) >= handled + 5; });
    disk_room.store(-1);
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "after", 1); // stops the first
    auto const texts = texts_of(dir.path() / "log.1.log");
    ASSERT_EQ(texts.size(), 1u) << read_file(dir.path() / "log.1.log");
    EXPECT_NE(texts[0].find("[nanolog] 5 log line(s) dropped"), std::string::npos) << texts[0];
}

/**
 * @test A record that says N lines were dropped, dropped in its turn, counts for N.
 */
TEST(GuaranteedLoggerFile, ACountTheFileDoesNotTakeStandsForItsLines) {
    LogDir const              dir;
    disk_mended_at_exit const mended;
    EXPECT_EQ(line(7).lines(), 1u);
    auto same_text = nanolog::NanoLogLine{nanolog::LogLevel::CRIT, "", "line", 0};
    same_text << nanolog::NanoLogLine::string_literal_t("a literal") << std::uint64_t{7} << " log line(s) dropped";
    EXPECT_EQ(same_text.lines(), 1u) << "a line of the program was read as a count";
    nanolog::FileWriter log(dir.path() / "log", 1);
    disk_room.store(0);
    auto first = line(1), count = nanolog::dropped_record(41, " log line(s) dropped: by the queue"), last = line(2);
    log.write(first);
    log.write(count);
    disk_room.store(-1);
    log.write(last);
    auto const texts = texts_of(dir.path() / "log.1.log");
    ASSERT_EQ(texts.size(), 2u) << read_file(dir.path() / "log.1.log");
    EXPECT_NE(texts[0].find("[nanolog] 42 log line(s) dropped"), std::string::npos) << texts[0];
}

/**
 * @test A file whose own trouble refuses a line -- not its disk's -- is left for the next one, which the line goes to;
 *       a file that took no line is not left, so no file is made for each line where none can be written.
 */
TEST(GuaranteedLoggerFile, AFileThatFailsAloneIsLeftForTheNextOneOnceAndOnlyWhenItHoldsALine) {
    LogDir const              dir;
    disk_mended_at_exit const mended;
    disk_write_error.store(EIO);
    nanolog::FileWriter log(dir.path() / "log", 1);
    for (std::uint64_t n = 0; n < 2; ++n) {
        auto record = line(n);
        log.write(record);
    }
    disk_opens.store(0);
    disk_room.store(0); // and the next file fails too
    for (std::uint64_t n = 2; n < 1002; ++n) {
        auto record = line(n);
        log.write(record);
    }
    EXPECT_EQ(disk_opens.load(), 1) << "a file that took no line was left";
    EXPECT_EQ(files_in(dir.path()), 2u);
    disk_room.store(-1);
    auto record = line(1002);
    log.write(record);
    auto const texts = texts_of(dir.path() / "log.2.log");
    ASSERT_EQ(texts.size(), 2u) << read_file(dir.path() / "log.2.log");
    EXPECT_NE(texts[0].find("[nanolog] 1000 log line(s) dropped"), std::string::npos) << texts[0];
    EXPECT_EQ(texts[1], "1002");

    // A next file that cannot be opened leaves the size the log rolls at where it was.
    disk_open_error.store(EMFILE);
    disk_room.store(0);
    auto refused = line(1003);
    log.write(refused);
    disk_room.store(-1);
    disk_open_error.store(0);
    disk_opens.store(0);
    for (std::uint64_t n = 0; n < 2000; ++n) { // about 100 KiB, under the 1 MiB
        auto more = line(n);
        log.write(more);
    }
    EXPECT_EQ(disk_opens.load(), 0) << "the log rolled before its size";
}

namespace {
// Formats no floating number: what std::num_put throws, the stream that called it takes for its own failure.
struct RefusesNumbers : std::num_put<char> {
    iter_type
    do_put(iter_type, std::ios_base &, char_type, double) const override {
        throw std::runtime_error("no number here");
    }
};
} // namespace

/**
 * @test A field the writer's stream fails on cuts its line, marked, and nothing else: the file is not at fault.
 */
TEST(GuaranteedLoggerFile, AFieldTheWriterCannotFormatCutsItsLineOnly) {
    LogDir const              dir;
    disk_mended_at_exit const mended;
    std::locale const         before = std::locale::global(std::locale(std::locale(), new RefusesNumbers));
    nanolog::FileWriter       log(dir.path() / "log", 1);
    std::locale::global(before);
    auto cut = line(1), whole = line(2);
    cut << ' ' << 2.5 << " after";
    log.write(cut);
    log.write(whole);
    auto const texts = texts_of(dir.path() / "log.1.log");
    ASSERT_EQ(texts.size(), 2u) << read_file(dir.path() / "log.1.log");
    EXPECT_EQ(texts[0], "1  [cut: a field could not be formatted]");
    EXPECT_EQ(texts[1], "2");
    EXPECT_EQ(files_in(dir.path()), 1u);
}

#if !defined(_WIN32)
namespace {
// A limit of the process lowered to `soft`, put back when it goes.
class Limit {
public:
    Limit(int const which, rlim_t const soft)
        : _which(which) {
        ::getrlimit(which, &_before);
        rlimit lowered   = _before;
        lowered.rlim_cur = soft;
        EXPECT_EQ(::setrlimit(which, &lowered), 0) << std::generic_category().message(errno);
    }
    Limit(Limit const &)            = delete;
    Limit &operator=(Limit const &) = delete;
    ~Limit() {
        ::setrlimit(_which, &_before);
    }

private:
    int    _which;
    rlimit _before{};
};

// Waits until the writer has handled `count` records more than `before`.
void
await_records(std::uint64_t const before, std::uint64_t const count) {
    wait_until([&] { return records_handled.load(std::memory_order_acquire) >= before + count; });
}
} // namespace

/**
 * @test The system's own refusals, not the case's: a roll in a process with no descriptor left loses no line, and is made
 *       once descriptors are given back.
 */
TEST(GuaranteedLoggerFile, ARollAtTheProcesssDescriptorLimitLosesNoLine) {
    LogDir const dir;
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "log", 1);
    std::string const padding(1000, 'x');
    std::uint64_t     n    = 0;
    auto const        logs = [&](std::uint64_t const count) {
        std::uint64_t const before = records_handled.load();
        for (std::uint64_t const end = n + count; n < end; ++n)
            NANO_LOG(nanolog::LogLevel::INFO) << padding << "] line " << n;
        await_records(before, count);
    };
    {
        int const lowest = ::open("/dev/null", O_RDONLY);
        ASSERT_GE(lowest, 0);
        ::close(lowest);
        Limit const      full(RLIMIT_NOFILE, static_cast<rlim_t>(lowest) + 8);
        std::vector<int> taken;
        for (int file; (file = ::open("/dev/null", O_RDONLY)) >= 0;)
            taken.push_back(file);
        logs(1200);
        for (int const file : taken)
            ::close(file);
    }
    logs(200);
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "flush", 1);
    auto const seen = lines_written(dir.path(), n);
    for (std::uint64_t i = 0; i < n; ++i)
        ASSERT_EQ(seen[i], 1) << "line " << i << " was written " << seen[i] << " times";
    EXPECT_TRUE(std::filesystem::exists(dir.path() / "log.2.log")) << "the roll was never made";
    EXPECT_FALSE(std::filesystem::exists(dir.path() / "log.3.log"));
}

/**
 * @test At the process's file size limit, its SIGXFSZ ignored, the log goes on in its next file and loses no line; under
 *       a limit no file can hold a line under, it makes one file more, not one a line, and writes again once the limit
 *       is raised.
 */
TEST(GuaranteedLoggerFile, AtTheProcesssFileSizeLimitTheLogGoesOnInItsNextFile) {
    LogDir const dir;
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "log", 1);
    auto *const signal = std::signal(SIGXFSZ, SIG_IGN); // the limit's default end is the process's
    auto const  logs   = [](std::uint64_t const from, std::uint64_t const to) {
        std::uint64_t const before = records_handled.load();
        for (std::uint64_t n = from; n < to; ++n)
            NANO_LOG(nanolog::LogLevel::INFO) << "] line " << n;
        await_records(before, to - from);
    };
    {
        Limit const small(RLIMIT_FSIZE, 32 * 1024);
        logs(0, 1000);
    }
    std::size_t const files = files_in(dir.path());
    EXPECT_GE(files, 2u);
    EXPECT_LE(files, 6u) << "about 90 KiB, 32 KiB a file";
    {
        Limit const none(RLIMIT_FSIZE, 0);
        logs(100000, 101000);
        EXPECT_LE(files_in(dir.path()), files + 1);
    }
    logs(1000, 1010);
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "flush", 1);
    std::signal(SIGXFSZ, signal);
    std::string all;
    for (auto const &entry : std::filesystem::directory_iterator(dir.path()))
        all += read_file(entry.path());
    for (int n = 0; n < 1010; ++n) {
        std::string const text = "] line " + std::to_string(n) + '\n';
        ASSERT_NE(all.find(text), std::string::npos) << "line " << n << " was not written";
        ASSERT_EQ(all.find(text), all.rfind(text)) << "line " << n << " was written twice";
    }
    EXPECT_NE(all.find("[nanolog] 1000 log line(s) dropped"), std::string::npos) << "the lines no file could hold are not told";
}

/**
 * @test A program that closes every descriptor it does not know, as a daemon does, closes the log's: the next line goes
 *       to the next log file, which the system gives the same number, and that file stays open.
 */
TEST(GuaranteedLoggerFile, ALogWhoseDescriptorTheProgramClosedGoesOnInItsNextFile) {
    LogDir const              dir;
    disk_mended_at_exit const mended;
    nanolog::FileWriter       log(dir.path() / "log", 1);
    auto                      first = line(0);
    log.write(first);
    int const closed = disk_last_opened.load();
    ASSERT_EQ(::close(closed), 0);
    for (std::uint64_t n = 1; n < 10; ++n) {
        auto record = line(n);
        log.write(record);
    }
    EXPECT_EQ(disk_last_opened.load(), closed) << "the case is the one of the same number";
    EXPECT_EQ(texts_of(dir.path() / "log.1.log"), std::vector<std::string>{"0"});
    EXPECT_EQ(texts_of(dir.path() / "log.2.log"), (std::vector<std::string>{"1", "2", "3", "4", "5", "6", "7", "8", "9"}));
    EXPECT_EQ(files_in(dir.path()), 2u);
}

/**
 * @test A child that execs has the log's descriptor where it has a std::ofstream's, which the log was written on through 3.3
 *       (Huly QB-1284): everywhere but on Android, where libc++ closes its files in such a child.
 */
TEST(GuaranteedLoggerFile, AChildThatExecsHasTheLogsFileWhereItHasAStreams) {
    LogDir const  dir;
    auto const    name = dir.path() / "stream";
    std::ofstream stream(name, std::ofstream::out | std::ofstream::trunc);
    int const     log = nanolog::SystemFile::open(dir.path() / "log");
    struct stat   wanted{};
    int           of_the_stream = -1;
    ASSERT_GE(log, 0);
    ASSERT_EQ(::stat(name.c_str(), &wanted), 0);
    for (int file = 0; file < 1024 && of_the_stream < 0; ++file) {
        struct stat found{};
        if (::fstat(file, &found) == 0 && found.st_dev == wanted.st_dev && found.st_ino == wanted.st_ino)
            of_the_stream = file;
    }
    ASSERT_GE(of_the_stream, 0) << "the stream's descriptor was not found";
    EXPECT_EQ(::fcntl(log, F_GETFD) & FD_CLOEXEC, ::fcntl(of_the_stream, F_GETFD) & FD_CLOEXEC);
    nanolog::SystemFile::close(log);
}

/**
 * @test A write that fails once makes a file that holds a line give its place to the next one, which takes the line -- one
 *       more file at each such failure --, unless a full disk or quota is why: the same file then says what it misses.
 */
TEST(GuaranteedLoggerFile, OnlyAFullDiskOrQuotaKeepsTheFileAWriteFailedOn) {
    std::vector<std::pair<int, bool>> causes{{ENOSPC, true}, {EIO, false}, {EFBIG, false}, {EBADF, false}, {EACCES, false}};
#ifdef EDQUOT
    causes.emplace_back(EDQUOT, true);
#endif
    for (auto const &[cause, kept] : causes) {
        LogDir const              dir;
        disk_mended_at_exit const mended;
        nanolog::FileWriter       log(dir.path() / "log", 1);
        disk_write_error.store(cause);
        for (std::uint64_t n = 0; n < 8; ++n) {
            disk_failures.store(static_cast<int>(n % 2)); // lines 1, 3, 5 and 7
            auto record = line(n);
            log.write(record);
        }
        EXPECT_EQ(files_in(dir.path()), kept ? 1u : 5u) << "errno " << cause;
        std::string text;
        for (auto file = 1; std::filesystem::exists(dir.path() / ("log." + std::to_string(file) + ".log")); ++file)
            for (auto const &each : texts_of(dir.path() / ("log." + std::to_string(file) + ".log")))
                text += each.substr(0, std::strlen("[nanolog] 1")) + ' ';
        EXPECT_EQ(text, kept ? "0 [nanolog] 1 2 [nanolog] 1 4 [nanolog] 1 6 " : "0 1 2 3 4 5 6 7 ") << "errno " << cause;
    }
}

namespace {
// A program's encoding of its files, in upper case.
struct Shouts : std::codecvt<char, char, std::mbstate_t> {
protected:
    result
    do_out(std::mbstate_t &, char const *from, char const *from_end, char const *&from_next, char *to, char *to_end,
           char *&to_next) const override {
        for (; from != from_end && to != to_end; ++from, ++to)
            *to = static_cast<char>(std::toupper(static_cast<unsigned char>(*from)));
        from_next = from;
        to_next   = to;
        return from == from_end ? ok : partial;
    }
    bool
    do_always_noconv() const noexcept override {
        return false;
    }
};
} // namespace

/**
 * @test The log's bytes are the ones its fields wrote: the std::codecvt of the global locale, which a program's own files
 *       go through, is not the log's.
 */
TEST(GuaranteedLoggerFile, TheGlobalLocalesEncodingIsNotTheLogs) {
    LogDir const      dir;
    std::locale const before = std::locale::global(std::locale(std::locale(), new Shouts));
    {
        std::ofstream(dir.path() / "own") << "a text";
        nanolog::FileWriter log(dir.path() / "log", 1);
        auto                record = line();
        record << "a text";
        log.write(record);
    }
    std::locale::global(before);
    EXPECT_EQ(read_file(dir.path() / "own"), "A TEXT") << "the locale has no such encoding here";
    auto const texts = texts_of(dir.path() / "log.1.log");
    ASSERT_EQ(texts.size(), 1u);
    EXPECT_EQ(texts[0], "0a text");
}

/**
 * @test A log file that is not on a disk -- a link to /dev/null -- never rolls: it has no size.
 */
TEST(GuaranteedLoggerFile, ALogThatIsNoDiskFileNeverRolls) {
    LogDir const dir;
    std::filesystem::create_symlink("/dev/null", dir.path() / "log.1.log");
    nanolog::FileWriter log(dir.path() / "log", 1);
    ASSERT_TRUE(log.is_open());
    std::string const padding(100000, 'x');
    for (int i = 0; i < 30; ++i) {
        auto record = line();
        record << padding;
        log.write(record);
    }
    EXPECT_EQ(files_in(dir.path()), 1u);
}
#endif

// `line <n>` for each n < count, through NANO_LOG -- out of EXPECT_EXIT, whose statement would leave the
// comparison NANO_LOG expands to unused (-Wunused-comparison).
void
log_lines(std::uint64_t const count) {
    for (std::uint64_t n = 0; n < count; ++n)
        NANO_LOG(nanolog::LogLevel::INFO) << "line " << n;
}

/**
 * @test At exit the published logger's file is complete, and a static destructor that logs after it is not a crash.
 * @brief The global logger was a std::unique_ptr, destroyed at exit while `atomic_nanologger` still named it: a static
 *        destructor that ran later and logged -- `logs_at_exit`, constructed before nanolog's globals -- pushed into the
 *        destroyed logger. It is now stopped at exit, as destroying it did (its file is complete), and not freed: the
 *        later line goes into a queue nobody writes. The child's writer is held after its first line until a logger
 *        begins to stop, and the child logs less than a Buffer's worth (none retires, none is destroyed): every line is
 *        in the files only if the logger was drained at exit. The child process inherits the directory through the
 *        environment (a "threadsafe" death test runs the test body again in a fresh process).
 */
TEST(GuaranteedLoggerReplacementDeathTest, AtExitTheLoggerFileIsCompleteAndALaterLineIsNoCrash) {
    std::string const style = GTEST_FLAG_GET(death_test_style);
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    constexpr std::uint64_t count = nanolog::Buffer::size / 16; // of one Buffer: none is retired, none destroyed
    // Wide on Windows, so a temporary path outside the ANSI code page goes through.
#ifdef _WIN32
    constexpr wchar_t const *variable  = L"QB_GUARANTEED_LOGGER_EXIT_DIR";
    wchar_t const *const     inherited = ::_wgetenv(variable);
#else
    constexpr char const *variable  = "QB_GUARANTEED_LOGGER_EXIT_DIR";
    char const *const     inherited = std::getenv(variable);
#endif
    std::unique_ptr<LogDir>     owned;
    std::filesystem::path const dir = inherited ? std::filesystem::path(inherited) : (owned = std::make_unique<LogDir>())->path();
#ifdef _WIN32
    ::_wputenv_s(variable, dir.c_str());
#else
    ::setenv(variable, dir.c_str(), 1);
#endif
    EXPECT_EXIT(
        {
            hold_writer.store(true, std::memory_order_release);
            nanolog::initialize(nanolog::GuaranteedLogger(), dir / "exit", 1);
            log_lines(count);
            logs_at_exit.armed = true;
            std::exit(0);
        },
        ::testing::ExitedWithCode(0), "");
#ifdef _WIN32
    ::_wputenv_s(variable, L"");
#else
    ::unsetenv(variable);
#endif
    GTEST_FLAG_SET(death_test_style, style);
    auto const seen = lines_written(dir, count);
    for (std::uint64_t n = 0; n < count; ++n)
        ASSERT_EQ(seen[n], 1) << "line " << n << " was written " << seen[n] << " times: the logger was not drained at exit";
    EXPECT_EQ(seen[count], 0) << "a line logged after the logger stopped was written";
}

#if !defined(_WIN32)
// The forked child's whole life in the test below: destroy the logger its parent built directly, log one line into
// the published one it inherited, then exit().
void
destroy_log_and_exit(nanolog::NanoLogger *direct) {
    delete direct; // its writer is the parent's, absent here: the delete must neither join it nor terminate
    NANO_LOG(nanolog::LogLevel::INFO) << "logged by the forked child";
    std::exit(0);
}

/**
 * @test A child of fork() that calls exit() exits without joining its parent's writer (Huly QB-1246).
 * @brief The "fast" death-test style forks and does not exec: the child inherits the published logger, whose writer
 *        thread exists only in the parent, and its exit() ran StopAtExit, which joined that thread -- undefined; libc++
 *        on macOS refuses the join and terminates. The hook makes the stop itself the failure, on every C library: a
 *        child that reaches it exits 4. The parent's writer is idle when the child is forked
 *        (its line is in the file), so the fork meets no line being written (Huly QB-1193). The child writes nothing
 *        into its parent's file, and the parent's logger still writes its own lines. The child also destroys a logger
 *        its parent built directly, never published, whose writer thread, absent there, it must not join.
 */
TEST(GuaranteedLoggerForkDeathTest, AForkedChildExitsWithoutJoiningItsParentsWriter) {
    std::string const style = GTEST_FLAG_GET(death_test_style);
    LogDir const      dir;
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "parent", 1);
    NANO_LOG(nanolog::LogLevel::INFO) << "logged before the fork";
    wait_until([&] { return read_file(dir.path() / "parent.1.log").find("logged before the fork") != std::string::npos; });
    auto *const direct = new nanolog::NanoLogger(nanolog::GuaranteedLogger(), dir.path() / "direct", 1); // never published

    GTEST_FLAG_SET(death_test_style, "fast"); // fork, no exec: the child keeps the parent's logger
    fork_test_parent.store(static_cast<long>(::getpid()), std::memory_order_relaxed);
    EXPECT_EXIT(destroy_log_and_exit(direct), ::testing::ExitedWithCode(0), "") << "4: the child stopped a logger of its parent";
    fork_test_parent.store(0, std::memory_order_relaxed);
    GTEST_FLAG_SET(death_test_style, style);
    delete direct; // here, the writer is this process's: joined
    // Read before this process writes again: its stream writes at the offset it remembers, over a line the child
    // would have appended to the file they share.
    EXPECT_EQ(read_file(dir.path() / "parent.1.log").find("logged by the forked child"), std::string::npos)
        << "the child wrote into its parent's file";

    NANO_LOG(nanolog::LogLevel::INFO) << "logged after the fork";
    nanolog::initialize(nanolog::GuaranteedLogger(), dir.path() / "after", 1); // completes parent.1.log
    std::string const text = read_file(dir.path() / "parent.1.log");
    EXPECT_NE(text.find("logged after the fork"), std::string::npos) << "the parent's logger lost a line after the fork";
    EXPECT_EQ(text.find("logged before the fork"), text.rfind("logged before the fork")) << "a line was written twice";
    EXPECT_EQ(text.find("logged by the forked child"), std::string::npos) << "the child wrote into its parent's file";
}
#endif
} // namespace guaranteed_logger_buffer_test
