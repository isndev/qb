/**
 * @file system/async/kernel-events.cpp
 * @brief Kernel-event dispatch through the qb-io libev listener — high-level and raw watchers.
 *
 * These are SYSTEM tests for the lowest layer of the async stack: how `qb::io::async::listener`
 * surfaces kernel events to a handler. Two registration styles are exercised against a real (but
 * socket-free) event loop:
 *
 *   - the high-level `listener::registerEvent<event::{signal,timer,file,io}>` path, dispatched onto a
 *     plain `FakeActor::on(...)` overload set (signal delivery, repeating timer, `ev_stat` file-size
 *     notification, and a readable-fd `ev_io` wakeup);
 *   - the RAW libev watcher path used directly by framework internals — a self-managed `ev::timer`
 *     repeating watcher and a self-managed `ev::stat` file watcher attached straight to
 *     `listener::current.loop()` (absorbed from the dissolved system/test-async-io.cpp PeriodicTimer
 *     and FileWatcherFunctionality cases, which belong with the other kernel-watcher tests rather than
 *     in the timer/callback wrapper suites).
 *
 * The raw-watcher cases are de-flaked: their open-ended `for(i){run(EVRUN_ONCE)}` polls become bounded
 * deadline pumps so a dead watcher fails loudly instead of passing on a smoke `GE` count; the periodic
 * timer asserts it fired several times AND that it stops firing once stopped. `KernelEvents.File` waits
 * the same way on every platform since Huly QB-1270: on Windows it counted ten blocking passes (each ends
 * on its own cap, 0.74 s) around the ONE look a polling watcher takes at its default interval, 5.0 s, at
 * a file `cmd /c echo` was spawned to write -- on a loaded host the spawn outlasted that look and the
 * case failed with no event (7.24 s, the MSVC dev-cxx23 leg of the gate, 2026-11-15).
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

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/async/event/all.h>
#include <qb/io/async/listener.h>
#include <qb/io/protocol/text.h>
#include <qb/io/system/file.h>
#include <qb/utility/build_macros.h>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <process.h> // _getpid
#else
#include <unistd.h> // ::getpid
#endif

#include "../../shared/coroutine_test_support.h"

namespace {

// Process id, portably. Uniqueness ACROSS processes is the point: two ctest presets can have the
// same binary in flight at once, and a pid is the only qualifier here that is guaranteed to differ
// between them. (Sibling suites key on gtest's random_seed() instead — see io/unit/file/file-sys.cpp
// — which is fine within one process but is NOT load-bearing for cross-process isolation, since two
// runs are only as distinct as their seeds happen to be.)
[[nodiscard]] inline unsigned long long
current_pid() noexcept {
#if defined(_WIN32)
    return static_cast<unsigned long long>(::_getpid());
#else
    return static_cast<unsigned long long>(::getpid());
#endif
}

// Every file these cases touch lives in a private directory under the OS temp area, qualified by pid
// AND the running test's name — never the CWD.
//
// This suite used to write `./test.file`, `./test.file.tmp` and `./raw_file_watcher.tmp` relative to
// wherever the binary happened to start. Under ctest that is the shared `bin/tests` directory, so
// every one of those names was a cross-binary collision waiting to happen, and running the binary by
// hand dropped the files into the user's working directory. It has already cost one segfault:
// `KernelEvents.BasicIO` used to read the `test.file` that `KernelEvents.File` happened to leave in
// the CWD, so whenever it ran ALONE the file was absent, `sys::file` reported the failed open as
// `native_handle() == -1`, and `ev_io_start` indexed its `anfds` array with that negative fd (see
// the comment in that case). Both now create what they read, where nothing else can see it.
//
// The directory is created on first use per test and removed by ScopedTempDir's destructor.
class ScopedTempDir {
public:
    ScopedTempDir() {
        const auto *info = ::testing::UnitTest::GetInstance()->current_test_info();
        _dir             = std::filesystem::temp_directory_path()
                           / ("qb-kernel-events-" + std::to_string(current_pid()) + "-" + (info ? info->name() : "anon"));
        std::error_code ec;
        std::filesystem::remove_all(_dir, ec); // start clean
        std::filesystem::create_directories(_dir, ec);
    }

    ScopedTempDir(const ScopedTempDir &)            = delete;
    ScopedTempDir &operator=(const ScopedTempDir &) = delete;

    ~ScopedTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(_dir, ec);
    }

    // Absolute path of `leaf` inside this test's private directory.
    [[nodiscard]] std::string
    operator()(std::string_view leaf) const {
        return (_dir / leaf).string();
    }

private:
    std::filesystem::path _dir;
};

} // namespace

struct FakeActor {
    int           nb_events          = 0;
    int           fd_test            = 0;
    std::intmax_t expected_file_size = -1;
    std::intmax_t observed_file_size = -1;

    bool
    is_alive() {
        return true;
    }

    void
    on(qb::io::async::event::signal<SIGINT> const &event) {
        EXPECT_EQ(SIGINT, event.signum);
        ++nb_events;
    }

    void
    on(qb::io::async::event::io &event) {
        EXPECT_EQ(fd_test, event.fd);
        EXPECT_EQ(true, event._revents & EV_READ);
        event.stop();
        ++nb_events;
    }

    void
    on(qb::io::async::event::file const &event) {
        observed_file_size = static_cast<std::intmax_t>(event.attr.st_size);
        if (expected_file_size >= 0 && observed_file_size != expected_file_size)
            return;
        EXPECT_EQ(observed_file_size, 5); // "test\n", written in binary on every platform
        ++nb_events;
    }

    void
    on(qb::io::async::event::timer const &) {
        ++nb_events;
    }
};

// FakeActor is NOT an async::base, so it does not auto-unregister its kernel events the way a real
// actor's ~base does. listener::clear() only DETACHES non-owned wrappers (it relies on the owner to
// free them), so a raw registerEvent here leaks its RegisteredKernelEvent wrapper. This guard
// restores the owner-frees contract for the harness: it captures the wrapper (event._interface, set
// by registerEvent) and unregisters + frees it when the registration leaves scope.
struct ScopedEvent {
    qb::io::async::listener               &loop;
    qb::io::async::IRegisteredKernelEvent *wrapper;
    ScopedEvent(qb::io::async::listener &l, qb::io::async::IRegisteredKernelEvent *w) noexcept
        : loop(l)
        , wrapper(w) {}
    ScopedEvent(const ScopedEvent &)            = delete;
    ScopedEvent &operator=(const ScopedEvent &) = delete;
    ~ScopedEvent() {
        loop.unregisterEvent(wrapper);
    }
};

TEST(KernelEvents, Signal) {
    qb::io::async::init();
    qb::io::async::listener handler;
    FakeActor               actor;

    auto       &ev = handler.registerEvent<qb::io::async::event::signal<SIGINT>>(actor);
    ScopedEvent guard{handler, ev._interface};
    ev.start();

#ifdef _WIN32
    // On Windows, CRT signal() is per-thread: std::raise() from a background thread
    // is never delivered to libev's ev_sig watcher registered on this (main) thread.
    // Raise from the same thread as the event loop so the signal handler fires here.
    std::raise(SIGINT);
    for (auto i = 0; i < 10 && !actor.nb_events; ++i)
        handler.run(EVRUN_ONCE);
#else
    std::thread t([]() { std::raise(SIGINT); });
    for (auto i = 0; i < 10 && !actor.nb_events; ++i)
        handler.run(EVRUN_ONCE);
    t.join();
#endif
    EXPECT_EQ(actor.nb_events, 1);
}

TEST(KernelEvents, Timer) {
    qb::io::async::listener handler;
    FakeActor               actor;

    auto       &ev = handler.registerEvent<qb::io::async::event::timer>(actor, 1, 1);
    ScopedEvent guard{handler, ev._interface};
    ev.start();

    for (auto i = 0; i < 10 && actor.nb_events < 2; ++i)
        handler.run(EVRUN_ONCE);
    EXPECT_EQ(actor.nb_events, 2);
}

TEST(KernelEvents, File) {
    const ScopedTempDir tmp;
    const std::string   file     = tmp("test.file");
    const std::string   file_tmp = tmp("test.file.tmp");

#ifndef _WIN32
    {
        std::ofstream ofs(file, std::ios::binary);
        ofs << "old\n";
    }
#endif

    qb::io::async::listener handler;
    FakeActor               actor;
    actor.expected_file_size = 5;

    // Where the loop watches a path by looking at it again -- macOS, and Windows, whose default is one look every five
    // seconds -- the watcher is asked for its shortest interval; Linux is told by inotify and takes the default.
#if QB_PLATFORM_MACOS || defined(_WIN32)
    constexpr double kFileEventInterval = 0.1;
#else
    constexpr int kFileEventInterval = 0;
#endif

    auto       &ev = handler.registerEvent<qb::io::async::event::file>(actor, file.c_str(), kFileEventInterval);
    ScopedEvent guard{handler, ev._interface};
    ev.start();

    std::thread t([&file, &file_tmp]() {
        // Write atomically, on every platform: produce the full content in a temporary file,
        // close it (flushing all OS buffers), then rename it into place. The stat watcher sees
        // the file appear with its final size in a single notification, eliminating the race
        // where ev_stat fires on creation before the write completes (which would give
        // st_size == 0 instead of the expected 5). rename(2) replaces the old file on POSIX; on
        // Windows the path does not exist before, and this thread no longer spawns `cmd /c echo`
        // to write it: the spawn is what a loaded host delays past the watcher (Huly QB-1270).
        {
            std::ofstream ofs(file_tmp, std::ios::binary);
            ofs << "test\n"; // exactly 5 bytes — matches EXPECT_EQ below
        }
        EXPECT_EQ(std::rename(file_tmp.c_str(), file.c_str()), 0);
    });

    // A deadline, never a count of passes: the watcher is given every look it can take until then.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (std::chrono::steady_clock::now() < deadline && !actor.nb_events) {
        handler.run(EVRUN_NOWAIT);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(actor.nb_events, 1);
    EXPECT_EQ(actor.observed_file_size, actor.expected_file_size);
    t.join();
    // ScopedTempDir removes the whole directory — nothing is left anywhere, CWD included.
}

#ifndef _WIN32

TEST(KernelEvents, BasicIO) {
    // Self-sufficient: create the file this case reads instead of inheriting the one
    // `KernelEvents.File` happens to leave in the CWD. Relying on that ordering made this
    // case SEGFAULT whenever it ran alone (`--gtest_filter`, `--gtest_shuffle`, a sharded
    // run, or simply a clean working directory): `sys::file` reports a failed open as
    // `native_handle() == -1`, and `ev_io_start` indexes its `anfds` array by fd, so a
    // negative fd is an out-of-bounds access. libev guards it with
    // `EV_ASSERT_MSG(fd >= 0, ...)` (`src/qb/ev/qev.c`), but assertions are compiled out
    // under NDEBUG — so Debug asserted while Release crashed with EXC_BAD_ACCESS.
    const ScopedTempDir tmp;
    const std::string   file = tmp("test.file");
    {
        std::ofstream seed(file, std::ios::binary);
        seed << "test\n";
    }

    qb::io::async::listener handler;
    qb::io::sys::file       f(file);
    ASSERT_TRUE(f.is_open()) << "cannot open " << file
                             << " — registering an io watcher on a "
                                "negative fd is undefined behaviour, not a test failure";
    FakeActor actor;

    actor.fd_test = f.native_handle();

    auto       &ev = handler.registerEvent<qb::io::async::event::io>(actor, f.native_handle(), EV_READ);
    ScopedEvent guard{handler, ev._interface};
    ev.start();

    for (auto i = 0; i < 10 && !actor.nb_events; ++i)
        handler.run(EVRUN_ONCE);
    EXPECT_EQ(actor.nb_events, 1);

    f.close();
}

#endif

// ===========================================================================
// Raw libev watchers (absorbed from the dissolved test-async-io.cpp).
//
// These attach a self-managed ev::* watcher directly to the thread-local
// listener loop — the path framework internals use — rather than going through
// listener::registerEvent. They run on listener::current, so they init() it.
// ===========================================================================

namespace {

// A self-managed repeating ev::timer that counts every fire.
class RawPeriodicTimer {
public:
    std::atomic<int> count{0};

    explicit RawPeriodicTimer(double interval) {
        _watcher = new ev::timer(qb::io::async::listener::current.loop());
        _watcher->set<RawPeriodicTimer, &RawPeriodicTimer::on_timer>(this);
        _watcher->start(0.0, interval); // immediate first fire, then `interval` repeat
    }

    ~RawPeriodicTimer() {
        if (_watcher) {
            _watcher->stop();
            delete _watcher;
        }
    }

    void
    stop() noexcept {
        if (_watcher)
            _watcher->stop();
    }

    void
    on_timer(ev::timer &, int) {
        count.fetch_add(1);
    }

private:
    ev::timer *_watcher = nullptr;
};

// A self-managed ev::stat watcher that flips a flag when the watched file changes.
class RawFileWatcher {
public:
    std::atomic<bool> changed{false};

    explicit RawFileWatcher(std::string path)
        : _path(std::move(path)) {
        _watcher = new ev::stat(qb::io::async::listener::current.loop());
        _watcher->set<RawFileWatcher, &RawFileWatcher::on_change>(this);
        // Poll explicitly instead of taking libev's default. `ev_stat_set(..., 0.)` means
        // DEF_STAT_INTERVAL = 5.0074 s (ev.c), and with no inotify on macOS that default IS the
        // detection latency — this case spent 5.0 s of the suite waiting out one poll tick. 0.1 is
        // clamped up to MIN_STAT_INTERVAL (0.1075 s), which is what the watcher actually polls at.
        // The contract under test is unchanged: ev::stat still has to notice the rename.
        _watcher->set(_path.c_str(), 0.1);
        _watcher->start();
    }

    ~RawFileWatcher() {
        if (_watcher) {
            _watcher->stop();
            delete _watcher;
        }
    }

    void
    on_change(ev::stat &, int) {
        changed.store(true);
    }

private:
    std::string _path;
    ev::stat   *_watcher = nullptr;
};

} // namespace

// A raw repeating ev::timer fires multiple times, then stops firing once stopped.
TEST(KernelEvents, RawPeriodicTimerFiresThenStops) {
    qb::io::async::init();

    RawPeriodicTimer timer(0.02); // 20ms period

    // It must fire several times within a bounded budget.
    EXPECT_TRUE(qb::io::test::pump_until([&] { return timer.count.load() >= 3; })) << "raw ev::timer did not fire repeatedly";

    timer.stop();
    const int frozen = timer.count.load();

    // Once stopped, the count must not advance further.
    EXPECT_FALSE(qb::io::test::pump_until([&] { return timer.count.load() > frozen; }, std::chrono::milliseconds(200)))
        << "raw ev::timer kept firing after stop()";

    qb::io::async::listener::current.clear();
}

#ifndef _WIN32
// A raw ev::stat watcher detects an mtime/size change on its watched file.
TEST(KernelEvents, RawFileWatcherDetectsChange) {
    qb::io::async::init();

    const ScopedTempDir tmp;
    const std::string   path = tmp("raw_file_watcher.tmp");
    {
        std::ofstream ofs(path, std::ios::binary);
        ofs << "initial";
    }

    RawFileWatcher watcher(path);

    // Settle the watcher; it must not have fired on its own yet.
    qb::io::async::run_for(std::chrono::milliseconds(20));
    EXPECT_FALSE(watcher.changed.load());

    // ev_stat polls mtime, whose granularity is coarse — wait past one tick, then
    // rewrite atomically (write temp + rename) so the watcher sees a single change.
    std::this_thread::sleep_for(std::chrono::seconds(1));
    {
        std::ofstream ofs(path + ".tmp", std::ios::binary);
        ofs << "modified content";
    }
    ASSERT_EQ(std::rename((path + ".tmp").c_str(), path.c_str()), 0);

    EXPECT_TRUE(qb::io::test::pump_until([&] { return watcher.changed.load(); })) << "raw ev::stat watcher never detected the file change";

    qb::io::async::listener::current.clear();
}
#endif

// ===========================================================================
// file_watcher::read_all() under a read cap (Huly QB-86)
// ===========================================================================
//
// read_all() reads until a read returns nothing. A read the cap refuses -- the input buffer holds its cap and the
// protocol framed nothing of it -- returns neither nothing nor a failure, and read_all() took it for octets read: it
// read again, was refused again, and never returned. It answers -1 now, as for a read that fails, and its caller
// stops the watcher.

namespace kernel_events_test {

/// A file watcher over a file transport it inherits in the open, so that its read cap can be set. Its reads are
/// counted, and a watchdog ends a read_all() that would never return: past `kReadBudget` reads it fails the read.
class CappedFileReader
    : public qb::io::async::file_watcher<CappedFileReader>
    , public qb::io::transport::file {
public:
    static constexpr std::size_t kReadBudget = 10000u;

    std::size_t reads   = 0u;
    bool        runaway = false;

    int
    read() noexcept {
        if (++reads > kReadBudget) {
            runaway = true;
            return -1;
        }
        return qb::io::transport::file::read();
    }
};

/// A protocol that never finds a message: what is read stays in the input buffer.
class NeverAMessage : public qb::io::async::AProtocol<CappedFileReader> {
public:
    explicit NeverAMessage(CappedFileReader &io) noexcept
        : AProtocol(io) {}

    std::size_t
    getMessageSize() noexcept final {
        return 0u;
    }
    void
    onMessage(std::size_t) noexcept final {}
    void
    reset() noexcept final {}
};

} // namespace kernel_events_test

TEST(KernelEvents, ReadAllEndsWhenTheInputBufferHoldsItsCap) {
    qb::io::async::init();
    {
        const ScopedTempDir tmp;
        const std::string   path = tmp("capped.file");
        {
            std::ofstream seed(path, std::ios::binary);
            seed << std::string(5000u, 'x'); // five times the cap, and no message in it
        }

        kernel_events_test::CappedFileReader reader;
        ASSERT_NE(reader.switch_protocol<kernel_events_test::NeverAMessage>(reader), nullptr);
        ASSERT_GE(reader.transport().open(path), 0) << "cannot open " << path;
        reader.set_max_read_buffer_size(1024u);

        EXPECT_EQ(reader.read_all(), -1) << "a buffer that holds its cap with nothing framed ends read_all(), as a failed read does";
        EXPECT_FALSE(reader.runaway) << "read_all() went on reading a buffer that holds its cap: " << reader.reads << " reads";
        EXPECT_EQ(reader.reads, 2u) << "one read up to the cap, one refused";
        EXPECT_EQ(reader.pendingRead(), 1024u) << "what was read is kept";
        reader.close();
    }
    qb::io::async::listener::current.clear();
}

// ===========================================================================
// file_watcher::read_all() when a handler closes the file (Huly QB-1381)
// ===========================================================================
//
// `close()` empties the input the message is in: nothing is taken off it when the handler returns, nothing is framed
// behind the message, and the read of a closed file ends read_all().

namespace kernel_events_test {

class ClosingFileReader
    : public qb::io::async::file_watcher<ClosingFileReader>
    , public qb::io::transport::file {
public:
    using Protocol = qb::protocol::text::command<ClosingFileReader>;

    std::vector<std::string> lines;
    Protocol                *framer = nullptr;

    void
    on(Protocol::message &&message) {
        lines.emplace_back(message.text.substr(0, 32));
        if (lines.size() == 1u)
            close();
        else if (lines.size() > 16u)
            framer->not_ok(); // an input read past its end: the file has no such lines
    }
};

} // namespace kernel_events_test

TEST(KernelEvents, ReadAllEndsWithTheMessageWhoseHandlerClosedTheFile) {
    qb::io::async::init();
    {
        const ScopedTempDir tmp;
        const std::string   path = tmp("closed.file");
        {
            std::ofstream seed(path, std::ios::binary);
            seed << "one\n" << std::string(200u, 'y') << "\nthree\n";
        }

        kernel_events_test::ClosingFileReader reader;
        reader.framer = reader.switch_protocol<kernel_events_test::ClosingFileReader::Protocol>(reader);
        ASSERT_NE(reader.framer, nullptr);
        ASSERT_GE(reader.transport().open(path), 0) << "cannot open " << path;

        EXPECT_EQ(reader.read_all(), -1) << "the read of a closed file";
        EXPECT_EQ(reader.lines, std::vector<std::string>{"one"}) << "a line was framed in an input its handler emptied";
        EXPECT_EQ(reader.pendingRead(), 0u);
    }
    qb::io::async::listener::current.clear();
}

// ===========================================================================
// file_watcher::read_all() when a handler throws (Huly QB-1283)
// ===========================================================================
//
// read_all() handed each message to the protocol's onMessage(), noexcept, and a handler that threw terminated the
// process. A watcher reads ONE file that others write -- a log it tails -- so it goes on now, as a datagram object
// does: the message that threw is skipped (logged, consumed, the protocol reset to the next message's start) and the
// read goes on; an on(eof) that throws is logged and the read goes on. Its raw on(event::file) that throws no longer
// skips the read of the change that came with it.

namespace kernel_events_test {

// Every name below belongs to the application, not to the file component the watcher must use.
class SpelledFileReader : public qb::io::use<SpelledFileReader>::file {
public:
    using Protocol = qb::protocol::text::command<SpelledFileReader>;

    int  lines       = 0;
    int  read        = 0;
    int  flush       = 0;
    bool eof         = false;
    int  close       = 0;
    int  pendingRead = 0;
    int  ends        = 0; ///< `eof` events: a read that left nothing unread

    void
    on(Protocol::message &&) {
        ++lines;
    }
    void
    on(qb::io::async::event::eof &&) {
        ++ends;
    }
};

TEST(KernelEvents, AFileWatchReadsThroughItsComponentWhenTheApplicationNamesItsOwnOperations) {
    qb::io::async::init();
    {
        const ScopedTempDir tmp;
        const std::string   path = tmp("spelled.file");
        {
            std::ofstream seed(path, std::ios::binary);
            seed << "one\n";
        }

        SpelledFileReader reader;
        ASSERT_GE(reader.transport().open(path), 0);
        reader.start(path, std::chrono::milliseconds(10));
        {
            std::ofstream append(path, std::ios::binary | std::ios::app);
            append << "two\nthree\n";
        }
        EXPECT_TRUE(qb::io::test::pump_until([&] { return reader.lines == 3; }, std::chrono::seconds(5)))
            << "the file watcher did not deliver all three lines";
        EXPECT_EQ(reader.lines, 3);
        EXPECT_GT(reader.ends, 0) << "what is left unread was not asked of the file";
        reader.disconnect();
    }
    qb::io::async::listener::current.clear();
}

/// A line framer whose reset() is counted: the reader's state after a handler that threw.
template <typename Reader>
class CountedLines : public qb::io::async::AProtocol<Reader> {
public:
    struct message {
        std::string text;
    };

    std::size_t resets = 0u;

    explicit CountedLines(Reader &io) noexcept
        : qb::io::async::AProtocol<Reader>(io) {}

    std::size_t
    getMessageSize() noexcept final {
        auto      &in = this->_io.in();
        const auto at = std::find(in.cbegin(), in.cend(), '\n');
        return at == in.cend() ? 0u : static_cast<std::size_t>(at - in.cbegin()) + 1u;
    }
    void
    onMessage(std::size_t size) final {
        this->_io.on(message{std::string(this->_io.in().cbegin(), size - 1u)});
    }
    void
    reset() noexcept final {
        ++resets;
    }
};

/// A file reader that hands each line to its handler; "boom" makes it throw, and so does on(eof) -- or the raw
/// on(event::file) -- when asked.
class LineReader
    : public qb::io::async::file_watcher<LineReader>
    , public qb::io::transport::file {
public:
    using Protocol = CountedLines<LineReader>;

    std::vector<std::string> lines;
    std::size_t              eofs          = 0u;
    std::size_t              file_events   = 0u;
    bool                     throw_in_eof  = false;
    bool                     throw_in_file = false;

    [[nodiscard]] bool
    watches() const {
        return this->_async_event.is_active();
    }

    void
    on(Protocol::message &&message) {
        lines.push_back(message.text);
        if (message.text == "boom")
            throw std::runtime_error("reader: on(message) threw");
    }

    void
    on(qb::io::async::event::eof &&) {
        ++eofs;
        if (throw_in_eof)
            throw std::runtime_error("reader: on(eof) threw");
    }

    void
    on(qb::io::async::event::file const &) {
        ++file_events;
        if (throw_in_file)
            throw std::runtime_error("reader: on(event::file) threw");
    }
};

} // namespace kernel_events_test

TEST(KernelEvents, ReadAllSkipsTheMessageWhoseHandlerThrewAndGoesOn) {
    qb::io::async::init();
    {
        const ScopedTempDir tmp;
        const std::string   path = tmp("lines.file");
        {
            std::ofstream seed(path, std::ios::binary);
            seed << "okay\nboom\nnext\n";
        }

        kernel_events_test::LineReader reader;
        auto *const                    protocol = reader.switch_protocol<kernel_events_test::LineReader::Protocol>(reader);
        ASSERT_NE(protocol, nullptr);
        ASSERT_GE(reader.transport().open(path), 0) << "cannot open " << path;

        EXPECT_EQ(reader.read_all(), 0) << "a handler that threw ended the read";
        EXPECT_EQ(reader.lines, (std::vector<std::string>{"okay", "boom", "next"})) << "the line after the one that threw was not handed over";
        EXPECT_EQ(protocol->resets, 1u) << "the protocol the handler left part-way was not reset";
        EXPECT_EQ(reader.pendingRead(), 0u) << "the line that threw was not consumed";
        EXPECT_EQ(reader.eofs, 2u) << "one eof per read: the read of the lines, then the read that found nothing";
        reader.close();
    }
    {
        const ScopedTempDir tmp;
        const std::string   path = tmp("line.file");
        {
            std::ofstream seed(path, std::ios::binary);
            seed << "okay\n";
        }

        kernel_events_test::LineReader reader;
        reader.throw_in_eof = true;
        ASSERT_NE(reader.switch_protocol<kernel_events_test::LineReader::Protocol>(reader), nullptr);
        ASSERT_GE(reader.transport().open(path), 0) << "cannot open " << path;

        EXPECT_EQ(reader.read_all(), 0) << "an eof handler that threw ended the read";
        EXPECT_EQ(reader.lines, (std::vector<std::string>{"okay"}));
        EXPECT_EQ(reader.eofs, 2u) << "the eof that threw ended the read: the read that finds nothing never came";
        reader.close();
    }
    qb::io::async::listener::current.clear();
}

#ifndef _WIN32
TEST(KernelEvents, AWatcherWhoseRawFileHandlerThrowsStillReadsTheChange) {
    // The raw on(event::file) is forwarded before the read of the change: unwound to the listener, a throw there
    // skipped that read, and what was appended stayed unread until another change (Huly QB-1283).
    qb::io::async::init();
    {
        const ScopedTempDir tmp;
        const std::string   path = tmp("tail.file");
        {
            std::ofstream seed(path, std::ios::binary);
        }

        kernel_events_test::LineReader reader;
        reader.throw_in_file = true;
        ASSERT_NE(reader.switch_protocol<kernel_events_test::LineReader::Protocol>(reader), nullptr);
        ASSERT_GE(reader.transport().open(path), 0) << "cannot open " << path;
        reader.start(path);
        qb::io::async::run_for(std::chrono::milliseconds(20));

        {
            std::ofstream tail(path, std::ios::binary | std::ios::app);
            tail << "line\n";
        }
        EXPECT_TRUE(qb::io::test::pump_until([&] { return !reader.lines.empty(); }))
            << "the change whose raw handler threw was not read (" << reader.file_events << " file events)";
        EXPECT_EQ(reader.lines, (std::vector<std::string>{"line"}));
        EXPECT_GE(reader.file_events, 1u);
        reader.disconnect();
        reader.close();
    }
    qb::io::async::listener::current.clear();
}
#endif

// ===========================================================================
// A watched name the C library cannot be told (Huly QB-1284)
// ===========================================================================

namespace kernel_events_test {

/// A watcher that says whether it watches.
template <template <typename> class Watcher>
class Named : public Watcher<Named<Watcher>> {
public:
    bool changed = false;

    [[nodiscard]] bool
    watches() const {
        return this->_async_event.is_active();
    }
    void
    on(qb::io::async::event::file const &) {
        changed = true;
    }
    void
    close() {}
};

} // namespace kernel_events_test

// The loop polls the file by its narrow name, which the C library of Windows reads in the ANSI code page: a name that page
// lacks threw out of the noexcept start(), and ended the process. It is watched where it can be told -- every name on
// POSIX, the page's own on Windows, as before -- and is an error that start() leaves in errno where it cannot, the name
// watched before given up. No other file is watched in its place.
TEST(KernelEvents, AWatchedNameIsToldOrRefused) {
    qb::io::async::init();
    {
        const ScopedTempDir         tmp;
        const std::filesystem::path at      = tmp("");
        auto const                  watched = [&](auto &watcher, std::filesystem::path const &file) {
            SCOPED_TRACE(::testing::PrintToString(file.native()));
            bool told = true;
#ifdef _WIN32
            char const *const plain = "plain.txt";
            try {
                static_cast<void>(file.string());
            } catch (std::system_error const &) {
                told = false; // not in this process's code page
            }
            watcher.start(at / plain, std::chrono::milliseconds(110));
            ASSERT_TRUE(watcher.watches());
#endif
            errno = 0;
            watcher.start(file, std::chrono::milliseconds(110));
            EXPECT_EQ(watcher.watches(), told);
            if (!told) {
                EXPECT_EQ(errno, EILSEQ);
            }
            watcher.disconnect();
        };
        for (char16_t const *name : {u"caf\u00e9.txt", u"\u0141ukasz.txt", u"\u65e5\u672c.txt", u"\uff21.txt"}) {
            kernel_events_test::Named<qb::io::async::directory_watcher> directory;
            watched(directory, at / name);
        }
#ifdef _WIN32
        kernel_events_test::Named<qb::io::async::directory_watcher> half;
        watched(half, at / std::wstring(1, static_cast<wchar_t>(0xd800)));
#endif
        // file_watcher's start(), whose handlers read the file: a line appended to it arrives.
        for (char16_t const *name : {u"caf\u00e9.txt", u"\u0141ukasz.txt"}) {
            auto const file      = at / name;
            auto const file_name = file.u8string(); // printed as octets: a GoogleTest built before C++20 has no char8_t
            SCOPED_TRACE(std::string(file_name.begin(), file_name.end()));
            {
                std::ofstream seed(file, std::ios::binary);
            }
            kernel_events_test::LineReader reader;
            ASSERT_NE(reader.switch_protocol<kernel_events_test::LineReader::Protocol>(reader), nullptr);
            ASSERT_GE(reader.transport().open(file), 0);
            reader.start(file, std::chrono::milliseconds(110));
#ifdef _WIN32
            if (!reader.watches()) {
                EXPECT_EQ(errno, EILSEQ);
                continue; // refused, above
            }
#endif
            EXPECT_TRUE(reader.watches());
            {
                std::ofstream(file, std::ios::binary | std::ios::app) << "line\n";
            }
            EXPECT_TRUE(qb::io::test::pump_until([&] { return !reader.lines.empty(); }, std::chrono::seconds(10)));
            reader.disconnect();
            reader.close();
        }
    }
    qb::io::async::listener::current.clear();
}
