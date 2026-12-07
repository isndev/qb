/**
 * @file qb/tests/io/system/async/timer-resolution.cpp
 * @brief A process no one sees waits the millisecond qb-io asks for (Windows 11; Huly QB-1283).
 *
 * qb-io's static initialisation asks for a 1 ms timer resolution (`timeBeginPeriod(1)`, sys__socket.cpp). Since
 * Windows 11 a process that is fully occluded, minimized or otherwise invisible to the user is not guaranteed a
 * resolution finer than the system's default, 15.625 ms, unless it opts out of that power throttling
 * (`SetProcessInformation(ProcessPowerThrottling)`, `PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION` in the control
 * mask, not in the state mask). Measured on the machine this was found on (Windows 11 Enterprise LTSC 2024, 10.0.26100)
 * in a process with no window, one with a hidden console window of its own and one on a hidden console it inherited:
 * `Sleep(1)` lasted 2 ms for the first 2.3 s of each, then 15.7 ms from 3.3 s on, the system's resolution back at its
 * default -- the request ignored; with the opt-out, 2 ms all along. Three spawn-on cases that sleep 150 us per event ran
 * into the engine's watchdog there, in every preset of the gate.
 *
 * One case. The opt-out is this process's state after qb-io's static initialisation, read back with
 * `GetProcessInformation` where the system answers that class (Windows 11), and the behaviour holds everywhere: two
 * children of this binary -- one with a console window of its own that is never shown, one with no window
 * (`CREATE_NO_WINDOW`), started together -- each time 1 ms `Sleep` calls and 1 ms timers of their thread's loop in
 * batches of 25 for 8 s, and the median of the batches begun past 4 s (the throttling came at about 3 s) must be under
 * 4 ms: 1 to 2 ms at the millisecond asked for, 15.6 ms at the default tick. A system that honours the request without
 * the opt-out (Windows 10, a Windows Server that does not throttle) holds the behaviour either way. A child is this case
 * itself, run again with `QB_TIMER_RESOLUTION_CHILD` set: it prints what it measured and returns. Registered on Windows
 * alone (tests/io/system/CMakeLists.txt), `serial`: a measured wait.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup Tests
 */

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <qb/io/async.h>

#ifndef _WIN32
#error "a Windows property: registered on WIN32 alone (qb/tests/io/system/CMakeLists.txt)"
#endif
#include <windows.h>

namespace timer_resolution_test {

using steady = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr char kChildVariable[] = "QB_TIMER_RESOLUTION_CHILD";
constexpr char kMarker[]        = "QB-TIMER-RESOLUTION";
constexpr char kCase[]          = "TimerResolution.AProcessNoOneSeesWaitsTheMillisecondQbIoAsksFor";
constexpr int  kPerBatch        = 25;
constexpr auto kChildRun        = 8s;   ///< how long a child measures
constexpr auto kJudgedFrom      = 4s;   ///< the batches begun from here are judged: the throttling came at about 3 s
constexpr long kBoundUs         = 4000; ///< a 1 ms wait at the 1 ms resolution: 1-2 ms; at the default tick: 15.6 ms

/// This value of the timer-resolution bit, as winnt.h names it since the Windows 11 SDK.
constexpr ULONG kIgnoreTimerResolution = 0x4;

/// The process's power-throttling state, or the error the system answered when it does not know the class.
struct Throttling {
    bool  answered = false;
    DWORD error    = 0;
    ULONG control  = 0;
    ULONG state    = 0;
};

Throttling
throttling_of_this_process() {
    PROCESS_POWER_THROTTLING_STATE s{};
    s.Version = 1; // PROCESS_POWER_THROTTLING_CURRENT_VERSION
    Throttling out;
    if (!::GetProcessInformation(::GetCurrentProcess(), ProcessPowerThrottling, &s, sizeof(s))) {
        out.error = ::GetLastError();
        return out;
    }
    out.answered = true;
    out.control  = s.ControlMask;
    out.state    = s.StateMask;
    return out;
}

/// The mean, in microseconds, of `wait()` timed `kPerBatch` times.
template <typename Wait>
long
batch_mean_us(Wait &&wait) {
    const auto start = steady::now();
    for (int i = 0; i < kPerBatch; ++i)
        wait();
    return static_cast<long>(std::chrono::duration_cast<std::chrono::microseconds>(steady::now() - start).count() / kPerBatch);
}

long
median_of(std::vector<long> values) {
    if (values.empty())
        return -1;
    std::sort(values.begin(), values.end());
    return values[values.size() / 2];
}

/// The child's part: batches of 1 ms sleeps and of 1 ms timers of the loop for `kChildRun`, the median of those begun
/// past `kJudgedFrom` printed on one line the parent reads, with the first batches' (the process's first moments).
void
measure_as_the_child() {
    std::vector<long> sleeps, timers;
    long              first_sleep = -1, first_timer = -1;
    const auto        begin = steady::now();
    while (steady::now() - begin < kChildRun) {
        const bool judged = steady::now() - begin >= kJudgedFrom;
        const long sleep  = batch_mean_us([] { ::Sleep(1); });
        const long timer  = batch_mean_us([] {
            bool fired = false;
            qb::io::async::callback([&fired] { fired = true; }, 1ms);
            while (!fired)
                qb::io::async::run(EVRUN_ONCE);
        });
        if (first_sleep < 0) {
            first_sleep = sleep;
            first_timer = timer;
        }
        if (judged) {
            sleeps.push_back(sleep);
            timers.push_back(timer);
        }
    }
    qb::io::async::listener::current.clear();
    const Throttling t = throttling_of_this_process();
    std::printf("%s answered=%d error=%lu control=0x%lx state=0x%lx sleep_us=%ld timer_us=%ld batches=%zu first_sleep_us=%ld "
                "first_timer_us=%ld\n",
                kMarker, t.answered ? 1 : 0, static_cast<unsigned long>(t.error), static_cast<unsigned long>(t.control),
                static_cast<unsigned long>(t.state), median_of(sleeps), median_of(timers), sleeps.size(), first_sleep, first_timer);
    std::fflush(stdout);
}

/// How a child is started: with a console window of its own that is never shown, or with no window at all
/// (`CREATE_NO_WINDOW`) -- two processes no one sees, both throttled by Windows 11 after about 3 s (measured).
enum class Launch { hidden_console, no_window };

/// A child started: its process, and the read end of the pipe that holds its stdout and stderr.
struct Child {
    bool                started = false;
    DWORD               error   = 0; ///< GetLastError() of the step that failed to start it
    PROCESS_INFORMATION process{};
    HANDLE              read_end = nullptr;
};

/// This binary again, started as `launch` says, running this case alone with `kChildVariable` set.
Child
start_child(Launch const launch) {
    Child       child;
    wchar_t     path[MAX_PATH * 4];
    const DWORD n = ::GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    if (n == 0 || n >= std::size(path)) {
        child.error = ::GetLastError();
        return child;
    }
    SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE              write_end = nullptr;
    if (!::CreatePipe(&child.read_end, &write_end, &inherit, 0)) {
        child.error = ::GetLastError();
        return child;
    }
    ::SetHandleInformation(child.read_end, HANDLE_FLAG_INHERIT, 0);
    std::wstring command = L"\"" + std::wstring(path) + L"\" --gtest_filter=";
    for (char const *c = kCase; *c; ++c)
        command += static_cast<wchar_t>(*c);
    STARTUPINFOW start{};
    start.cb         = sizeof(start);
    start.dwFlags    = STARTF_USESTDHANDLES;
    start.hStdInput  = nullptr;
    start.hStdOutput = write_end;
    start.hStdError  = write_end;
    DWORD flags      = CREATE_NO_WINDOW;
    if (launch == Launch::hidden_console) {
        flags = CREATE_NEW_CONSOLE;
        start.dwFlags |= STARTF_USESHOWWINDOW;
        start.wShowWindow = SW_HIDE;
    }
    ::SetEnvironmentVariableA(kChildVariable, "1");
    child.started = ::CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, flags, nullptr, nullptr, &start, &child.process) != FALSE;
    if (!child.started)
        child.error = ::GetLastError();
    ::SetEnvironmentVariableA(kChildVariable, nullptr);
    ::CloseHandle(write_end); // the child holds the only writer: its end is the pipe's end
    return child;
}

/// What a child printed, its exit code, and whether it ended in time.
struct ChildRun {
    bool        ended = false;
    DWORD       exit  = 0;
    std::string output;
};

ChildRun
collect(Child &child) {
    ChildRun run;
    char     buffer[4096];
    DWORD    got = 0;
    while (::ReadFile(child.read_end, buffer, sizeof(buffer), &got, nullptr) && got > 0)
        run.output.append(buffer, got);
    run.ended = ::WaitForSingleObject(child.process.hProcess, 60000) == WAIT_OBJECT_0;
    if (!run.ended)
        ::TerminateProcess(child.process.hProcess, 1);
    ::GetExitCodeProcess(child.process.hProcess, &run.exit);
    ::CloseHandle(child.process.hThread);
    ::CloseHandle(child.process.hProcess);
    ::CloseHandle(child.read_end);
    return run;
}

/// The value after `key=` on the child's line, or -1.
long
field_of(std::string const &line, char const *const key) {
    const std::string needle = std::string(" ") + key + "=";
    const auto        at     = line.find(needle);
    if (at == std::string::npos)
        return -1;
    return std::strtol(line.c_str() + at + needle.size(), nullptr, 0);
}

TEST(TimerResolution, AProcessNoOneSeesWaitsTheMillisecondQbIoAsksFor) {
    if (std::getenv(kChildVariable) != nullptr) { // the child: measure, print, return
        measure_as_the_child();
        return;
    }
    // This process, after qb-io's static initialisation: opted out of the timer-resolution throttling, where the
    // system answers the class.
    const Throttling self = throttling_of_this_process();
    if (self.answered) {
        EXPECT_NE(self.control & kIgnoreTimerResolution, 0u)
            << "qb-io did not take this process out of the timer-resolution throttling (control 0x" << std::hex << self.control << ")";
        EXPECT_EQ(self.state & kIgnoreTimerResolution, 0u)
            << "this process asks for its timer resolution to be IGNORED (state 0x" << std::hex << self.state << ")";
    } else {
        std::printf("GetProcessInformation(ProcessPowerThrottling): not answered here (error %lu) -- the behaviour "
                    "below holds the property\n",
                    static_cast<unsigned long>(self.error));
    }

    // Two children together, two forms of a process no one sees: one whose console window is never shown, one with no
    // window at all.
    Launch const launches[] = {Launch::hidden_console, Launch::no_window};
    Child        children[] = {start_child(launches[0]), start_child(launches[1])};
    for (std::size_t i = 0; i < std::size(children); ++i) {
        char const *const kind = launches[i] == Launch::hidden_console ? "a hidden console" : "no window";
        SCOPED_TRACE(kind);
        ASSERT_TRUE(children[i].started) << "the child could not be started (error " << children[i].error << ")";
        const ChildRun child = collect(children[i]);
        ASSERT_TRUE(child.ended) << "the child did not end within 60 s:\n" << child.output;
        EXPECT_EQ(child.exit, 0u) << child.output;
        const auto at = child.output.find(kMarker);
        ASSERT_NE(at, std::string::npos) << "the child printed no measurement:\n" << child.output;
        const std::string line = child.output.substr(at, child.output.find('\n', at) - at);
        std::printf("child with %s: %s\n", kind, line.c_str());
        const long sleep_us = field_of(line, "sleep_us");
        const long timer_us = field_of(line, "timer_us");
        ASSERT_GE(sleep_us, 0) << "no batch begun past " << kJudgedFrom.count() << " s: " << line;
        ASSERT_GE(timer_us, 0) << line;
        EXPECT_LT(sleep_us, kBoundUs) << "Sleep(1) in a process no one sees lasts a tick: " << line;
        EXPECT_LT(timer_us, kBoundUs) << "a 1 ms timer of the loop in a process no one sees lasts a tick: " << line;
        if (field_of(line, "answered") == 1) {
            EXPECT_NE(field_of(line, "control") & static_cast<long>(kIgnoreTimerResolution), 0) << line;
            EXPECT_EQ(field_of(line, "state") & static_cast<long>(kIgnoreTimerResolution), 0) << line;
        }
    }
}

} // namespace timer_resolution_test
