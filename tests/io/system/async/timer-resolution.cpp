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
 * Two cases. In the first, the opt-out is this process's state after qb-io's static initialisation, read back with
 * `GetProcessInformation` where the system answers that class (Windows 11 here) -- the bit in its control mask, written
 * by qb-io or set by its launcher before it ran and kept (the bit in its state mask too: a launcher's explicit choice,
 * said, never a failure) --, and the behaviour holds everywhere:
 * two children of this binary -- one with a console window of its own that is never shown, one with no window
 * (`CREATE_NO_WINDOW`), started together -- each time 1 ms `Sleep` calls and 1 ms timers of their thread's loop in
 * batches of 25 for 8 s, and of the time spent in the batches begun past 4 s (the throttling came at about 3 s) at most
 * a quarter may be in batches whose mean is 4 ms or more (1 to 2 ms at the millisecond asked for, 15.6 ms at the default
 * tick). The share of the TIME, not of the batches: a batch at the tick lasts 0.4 s and one at the millisecond 0.05 s, so
 * a median of the batches would pass a throttling that began past 4.4 s, and the share catches one that begins before
 * 7 s. A system that honours the request without the opt-out (Windows 10, a Windows Server that does not throttle) holds
 * the behaviour either way, and so does one that does not throttle at the moment: a third child, the CONTROL, undoes
 * the opt-out once qb-io's initialisation made it (every mechanism the system's again, {1, 0, 0}) and measures as the
 * two do -- this case prints whether it was throttled, `timing half: LIVE` (the host throttles a process no one sees
 * now: the two verdicts test the opt-out) or `timing half: VACUOUS` ("the timing half is vacuous here": it does not,
 * and they test nothing of it), never a failure for that; its undo must hold. The three measure on a thread at the
 * highest priority of its class (`THREAD_PRIORITY_TIME_CRITICAL`), the loop's timers on that same thread: a wait that
 * ends is then run before the threads of every busy process of the host. At the ordinary priority a host whose
 * processors are all busy made each of them wait for a processor, and a batch of such waits reads as one at the tick --
 * the control said LIVE, and the two children, their opt-out in place, failed (seen under a suite and two builds: the
 * control 36 % of its time in such batches, the children 25 to 30 %). The throttling judged here is the process's, its
 * timer requests ignored, which no priority of a thread lifts -- and the case holds that in every run, by the fourth
 * measuring child below. The priority each measured at is on its line, and a measure taken at another fails the case.
 * Two more children have a launcher's
 * choice set on their handle before qb-io's initialisation runs in them: their execution-speed throttling (EcoQoS),
 * which qb-io's opt-out must keep -- a call replaces the process's whole power-throttling state --, and their timer
 * requests IGNORED (the timer bit in both masks), an explicit choice qb-io must leave as it is. That last child also
 * measures, as the three do and at their priority: a process the system throttles on demand, whose 1 ms waits must last
 * to the tick (three quarters of its judged time or more in batches at the tick; 15.6 ms a wait, measured). It is the
 * measure's own proof that it sees a throttle on this host, in this run -- printed, `timing half: the measure sees a
 * throttle`, and without it the two children's waits at the millisecond would prove nothing on a host that throttles no
 * one by itself (the control VACUOUS); a child that claims the state and is not at the tick fails the case, the measure
 * blind -- but on a system set to keep ONE timer resolution for every process, the finest any asks for
 * (`GlobalTimerResolutionRequests`; GitHub's hosted Windows Server 2025 machines are): that child then waits the millisecond
 * the others ask for, this process first, which is said and never judged. All of it where the system answers
 * the class -- and where it also knows the bit (this process's control mask holds it), a choice that could not be set or
 * a child whose state is not answered fails the case, never a printed skip. Every child is created suspended, and its
 * state read through its handle before anything is set on it: what a process this one creates starts with, printed. A
 * child is this case itself, run again with `QB_TIMER_RESOLUTION_CHILD` set (`measure`, `control` or `state`): it prints
 * what it found and returns. Each child inherits its pipe's write end alone, and a child that does not end within 60 s
 * is terminated. The second case feeds the first one's judgements -- the control's verdict, this process's state
 * against the rule, a launcher's choice judged, skipped or failed -- states and lines no host gives on demand: LIVE,
 * VACUOUS and NOT KNOWN held under ctest on any host. Registered on Windows alone (tests/io/system/CMakeLists.txt),
 * `serial`: a measured wait.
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
#include <cstring>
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
constexpr auto kChildRun        = 8s;    ///< how long a measuring child measures
constexpr auto kJudgedFrom      = 4s;    ///< the batches begun from here are judged: the throttling came at about 3 s
constexpr long kBoundUs         = 4000;  ///< a 1 ms wait at the 1 ms resolution: 1-2 ms; at the default tick: 15.6 ms
constexpr long kStoppedUs       = 50000; ///< past a wait of three default ticks: the host stopped the thread
constexpr auto kChildrenEnd     = 60s;   ///< every child has ended by then, or is terminated

// processthreadsapi.h's names, spelled here as sys__socket.cpp spells them: PROCESS_POWER_THROTTLING_STATE, the class
// ProcessPowerThrottling (4), PROCESS_POWER_THROTTLING_CURRENT_VERSION and the two mechanisms' bits -- the test builds
// with any SDK qb-io builds with, and reaches the two functions as qb-io does (kernel32, at run time).
struct PowerThrottlingState {
    ULONG Version;
    ULONG ControlMask;
    ULONG StateMask;
};
constexpr int   kProcessPowerThrottling = 4;
constexpr ULONG kThrottlingVersion      = 1;
constexpr ULONG kExecutionSpeed         = 0x1; ///< PROCESS_POWER_THROTTLING_EXECUTION_SPEED (EcoQoS)
constexpr ULONG kIgnoreTimerResolution  = 0x4; ///< PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION
using ProcessInformation                = BOOL(WINAPI *)(HANDLE, int, LPVOID, DWORD);

ProcessInformation
kernel32_function(char const *const name) {
    HMODULE const kernel32 = ::GetModuleHandleW(L"kernel32.dll");
    return kernel32 == nullptr ? nullptr : reinterpret_cast<ProcessInformation>(reinterpret_cast<void (*)()>(::GetProcAddress(kernel32, name)));
}

/// A process's power-throttling state, or the error the system answered when it does not know the class.
struct Throttling {
    bool  answered = false;
    DWORD error    = 0;
    ULONG control  = 0;
    ULONG state    = 0;
};

Throttling
throttling_of(HANDLE const process) {
    Throttling               out;
    ProcessInformation const get = kernel32_function("GetProcessInformation");
    PowerThrottlingState     s{kThrottlingVersion, 0, 0};
    if (get == nullptr) {
        out.error = ERROR_PROC_NOT_FOUND;
        return out;
    }
    if (!get(process, kProcessPowerThrottling, &s, sizeof(s))) {
        out.error = ::GetLastError();
        return out;
    }
    out.answered = true;
    out.control  = s.ControlMask;
    out.state    = s.StateMask;
    return out;
}

Throttling
throttling_of_this_process() {
    return throttling_of(::GetCurrentProcess());
}

/// A state as a line reads it.
std::string
described(Throttling const &t) {
    char text[96];
    if (t.answered)
        std::snprintf(text, sizeof(text), "control=0x%lx state=0x%lx", static_cast<unsigned long>(t.control),
                      static_cast<unsigned long>(t.state));
    else
        std::snprintf(text, sizeof(text), "not answered (error %lu)", static_cast<unsigned long>(t.error));
    return text;
}

/// Whether a kind of wait spent a quarter of its judged time or more in batches at the tick: the measuring children's
/// judgement, and the control's verdict -- one rule.
bool
spent_at_the_tick(long long const slow_ms, long long const time_ms) {
    return slow_ms * 4 >= time_ms;
}

/// The mean, in microseconds, of `wait()` timed `kPerBatch` times, and how long the batch's waits lasted. A wait of
/// `kStoppedUs` or more is made again: longer than any tick, it says the host stopped this thread, nothing of the timer.
struct Batch {
    long mean_us  = 0;
    long total_us = 0;
};

template <typename Wait>
Batch
batch_of(Wait &&wait) {
    Batch b;
    for (int i = 0; i < kPerBatch;) {
        const auto start = steady::now();
        wait();
        const auto took = static_cast<long>(std::chrono::duration_cast<std::chrono::microseconds>(steady::now() - start).count());
        if (took >= kStoppedUs)
            continue;
        b.total_us += took;
        ++i;
    }
    b.mean_us = b.total_us / kPerBatch;
    return b;
}

long
median_of(std::vector<long> values) {
    if (values.empty())
        return -1;
    std::sort(values.begin(), values.end());
    return values[values.size() / 2];
}

/// The judged batches of one kind of wait: their means, the time they took, and the time taken by those at the tick.
struct Judged {
    std::vector<long> means;
    long long         time_us = 0;
    long long         slow_us = 0;

    void
    add(Batch const &b) {
        means.push_back(b.mean_us);
        time_us += b.total_us;
        if (b.mean_us >= kBoundUs)
            slow_us += b.total_us;
    }
};

/// The state child's part: what qb-io's initialisation left of the state its launcher set, printed on one line.
void
report_the_state() {
    const Throttling t = throttling_of_this_process();
    std::printf("%s answered=%d error=%lu control=0x%lx state=0x%lx\n", kMarker, t.answered ? 1 : 0, static_cast<unsigned long>(t.error),
                static_cast<unsigned long>(t.control), static_cast<unsigned long>(t.state));
    std::fflush(stdout);
}

/// The measuring child's part: batches of 1 ms sleeps and of 1 ms timers of the loop for `kChildRun`; of those begun past
/// `kJudgedFrom`, the time each kind took and the time its batches at the tick took, printed on one line the parent
/// reads, with their medians and the first batches' (the process's first moments), then `extra`.
void
measure_as_the_child(char const *const extra = "") {
    // The highest priority of the process's class, for this thread, which runs the sleeps and the loop's timers: a wait
    // that ends runs at once, whatever else the host runs. What it read back is printed, and judged by the parent.
    ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    const int  priority = ::GetThreadPriority(::GetCurrentThread());
    Judged     sleeps, timers;
    long       first_sleep = -1, first_timer = -1;
    const auto begin = steady::now();
    while (steady::now() - begin < kChildRun) {
        const bool  judged = steady::now() - begin >= kJudgedFrom;
        const Batch sleep  = batch_of([] { ::Sleep(1); });
        const Batch timer  = batch_of([] {
            bool fired = false;
            qb::io::async::callback([&fired] { fired = true; }, 1ms);
            while (!fired)
                qb::io::async::run(EVRUN_ONCE);
        });
        if (first_sleep < 0) {
            first_sleep = sleep.mean_us;
            first_timer = timer.mean_us;
        }
        if (judged) {
            sleeps.add(sleep);
            timers.add(timer);
        }
    }
    qb::io::async::listener::current.clear();
    const Throttling t = throttling_of_this_process();
    std::printf("%s answered=%d error=%lu control=0x%lx state=0x%lx sleep_us=%ld timer_us=%ld batches=%zu sleep_ms=%lld "
                "sleep_slow_ms=%lld timer_ms=%lld timer_slow_ms=%lld first_sleep_us=%ld first_timer_us=%ld priority=%d%s\n",
                kMarker, t.answered ? 1 : 0, static_cast<unsigned long>(t.error), static_cast<unsigned long>(t.control),
                static_cast<unsigned long>(t.state), median_of(sleeps.means), median_of(timers.means), sleeps.means.size(),
                sleeps.time_us / 1000, sleeps.slow_us / 1000, timers.time_us / 1000, timers.slow_us / 1000, first_sleep, first_timer, priority,
                extra);
    std::fflush(stdout);
}

/// The control's part: qb-io's opt-out undone -- every mechanism the system's again, as in a process that never opted out
/// -- then measured as the others are; whether the undo was written ends its line.
void
undo_the_opt_out_then_measure() {
    ProcessInformation const set = kernel32_function("SetProcessInformation");
    PowerThrottlingState     system{kThrottlingVersion, 0, 0};
    const bool               undone = set != nullptr && set(::GetCurrentProcess(), kProcessPowerThrottling, &system, sizeof(system));
    const DWORD              error  = undone ? 0 : (set == nullptr ? ERROR_PROC_NOT_FOUND : ::GetLastError());
    char                     extra[64];
    std::snprintf(extra, sizeof(extra), " undone=%d undo_error=%lu", undone ? 1 : 0, static_cast<unsigned long>(error));
    measure_as_the_child(extra);
}

/// How a child is started: with a console window of its own that is never shown, or with no window at all
/// (`CREATE_NO_WINDOW`) -- two processes no one sees, both throttled by Windows 11 after about 3 s (measured) --; the
/// control, with no window, which undoes the opt-out; or with no window and a launcher's choice set on its handle before
/// it runs: its execution-speed throttling, or its timer requests ignored. Every child is created suspended, its state
/// read, the launcher's choice set where there is one, then resumed.
enum class Launch { hidden_console, no_window, control, eco_preset, ignore_preset };

/// A child started: its process, the read end of the pipe that holds its stdout and stderr, its state at its creation
/// (suspended, nothing set on it yet), and whether its launcher's choice was set on it (eco_preset, ignore_preset).
struct Child {
    bool                started = false;
    DWORD               error   = 0; ///< GetLastError() of the step that failed to start it
    PROCESS_INFORMATION process{};
    HANDLE              read_end = nullptr;
    Throttling          at_creation{};
    bool                preset       = false;
    DWORD               preset_error = 0;
};

/// This binary again, started as `launch` says, running this case alone with `kChildVariable` set (`state` for the
/// children whose launcher's choice is set, `control` for the control, `measure` for the others); it inherits the write
/// end of its pipe and nothing else (an explicit handle list).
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
    if (!::CreatePipe(&child.read_end, &write_end, &inherit, 1 << 16)) {
        child.error = ::GetLastError();
        return child;
    }
    ::SetHandleInformation(child.read_end, HANDLE_FLAG_INHERIT, 0);
    SIZE_T list_size = 0;
    ::InitializeProcThreadAttributeList(nullptr, 1, 0, &list_size);
    std::vector<unsigned char> list_bytes(list_size);
    auto const                 list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(list_bytes.data());
    if (!::InitializeProcThreadAttributeList(list, 1, 0, &list_size)
        || !::UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &write_end, sizeof(write_end), nullptr, nullptr)) {
        child.error = ::GetLastError();
        ::CloseHandle(write_end);
        return child;
    }
    std::wstring command = L"\"" + std::wstring(path) + L"\" --gtest_filter=";
    for (char const *c = kCase; *c; ++c)
        command += static_cast<wchar_t>(*c);
    STARTUPINFOEXW start{};
    start.StartupInfo.cb         = sizeof(start);
    start.StartupInfo.dwFlags    = STARTF_USESTDHANDLES;
    start.StartupInfo.hStdInput  = nullptr;
    start.StartupInfo.hStdOutput = write_end;
    start.StartupInfo.hStdError  = write_end;
    start.lpAttributeList        = list;
    DWORD flags                  = EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | CREATE_SUSPENDED;
    if (launch == Launch::hidden_console) {
        flags = EXTENDED_STARTUPINFO_PRESENT | CREATE_NEW_CONSOLE | CREATE_SUSPENDED;
        start.StartupInfo.dwFlags |= STARTF_USESHOWWINDOW;
        start.StartupInfo.wShowWindow = SW_HIDE;
    }
    const bool chosen = launch == Launch::eco_preset || launch == Launch::ignore_preset;
    // The child whose timer requests are ignored measures too: the process this case can have throttled on demand.
    ::SetEnvironmentVariableA(kChildVariable, launch == Launch::eco_preset ? "state" : launch == Launch::control ? "control" : "measure");
    child.started =
        ::CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, flags, nullptr, nullptr, &start.StartupInfo, &child.process) != FALSE;
    if (!child.started)
        child.error = ::GetLastError();
    ::SetEnvironmentVariableA(kChildVariable, nullptr);
    ::DeleteProcThreadAttributeList(list);
    ::CloseHandle(write_end); // the child holds the only writer: its end is the pipe's end
    if (!child.started)
        return child;
    // What the child starts with, nothing set on it yet: whatever it inherited from this process.
    child.at_creation = throttling_of(child.process.hProcess);
    if (chosen) {
        // What a launcher may set on a process before it runs (the bit in both masks): EcoQoS on, or its timer requests
        // ignored. qb-io's static initialisation runs once the thread is resumed.
        ULONG const              bit = launch == Launch::eco_preset ? kExecutionSpeed : kIgnoreTimerResolution;
        ProcessInformation const set = kernel32_function("SetProcessInformation");
        PowerThrottlingState     choice{kThrottlingVersion, bit, bit};
        child.preset = set != nullptr && set(child.process.hProcess, kProcessPowerThrottling, &choice, sizeof(choice));
        if (!child.preset)
            child.preset_error = set == nullptr ? ERROR_PROC_NOT_FOUND : ::GetLastError();
    }
    ::ResumeThread(child.process.hThread);
    return child;
}

/// What a child printed, its exit code, and whether it ended by `deadline`.
struct ChildRun {
    bool        ended = false;
    DWORD       exit  = 0;
    std::string output;
};

/// Whatever the pipe holds now, never waiting for more; false once no writer is left and it is empty.
bool
drain(HANDLE const read_end, std::string &output) {
    char  buffer[4096];
    DWORD available = 0;
    while (::PeekNamedPipe(read_end, nullptr, 0, nullptr, &available, nullptr)) {
        if (available == 0)
            return true;
        DWORD got = 0;
        if (!::ReadFile(read_end, buffer, static_cast<DWORD>(std::min<std::size_t>(available, sizeof(buffer))), &got, nullptr) || got == 0)
            return false;
        output.append(buffer, got);
    }
    return false; // ERROR_BROKEN_PIPE: the child's end is closed and nothing is left
}

/// The child's output until it ends, or until `deadline`, when it is terminated: never a read that waits on a child
/// that does not end.
ChildRun
collect(Child &child, steady::time_point const deadline) {
    ChildRun run;
    for (;;) {
        drain(child.read_end, run.output);
        if (::WaitForSingleObject(child.process.hProcess, 20) == WAIT_OBJECT_0) {
            run.ended = true;
            break;
        }
        if (steady::now() >= deadline) {
            ::TerminateProcess(child.process.hProcess, 1);
            ::WaitForSingleObject(child.process.hProcess, 5000);
            break;
        }
    }
    // The child is gone, and its end of the pipe with it: what it wrote is there (a pipe that still has a writer, which
    // the handle list leaves none, is read for half a second more).
    for (int i = 0; i < 50 && drain(child.read_end, run.output); ++i)
        ::Sleep(10);
    ::GetExitCodeProcess(child.process.hProcess, &run.exit);
    ::CloseHandle(child.process.hThread);
    ::CloseHandle(child.process.hProcess);
    ::CloseHandle(child.read_end);
    return run;
}

/// The value after `key=` on the child's line, or -1.
long long
field_of(std::string const &line, char const *const key) {
    const std::string needle = std::string(" ") + key + "=";
    const auto        at     = line.find(needle);
    if (at == std::string::npos)
        return -1;
    return std::strtoll(line.c_str() + at + needle.size(), nullptr, 0);
}

/// The child's line, or "" when it printed none.
std::string
line_of(ChildRun const &run) {
    const auto at = run.output.find(kMarker);
    return at == std::string::npos ? std::string{} : run.output.substr(at, run.output.find('\n', at) - at);
}

char const *
kind_of(Launch const launch) {
    switch (launch) {
        case Launch::hidden_console:
            return "a hidden console";
        case Launch::no_window:
            return "no window";
        case Launch::control:
            return "the control, its opt-out undone";
        case Launch::eco_preset:
            return "EcoQoS set before it ran";
        case Launch::ignore_preset:
            return "timer requests ignored before it ran";
    }
    return "?";
}

/// Whether a kind of wait lasted to the tick: three quarters of its judged time or more in batches at the tick. The
/// rule of the child whose timer requests are ignored, which is throttled from its first wait.
bool
was_at_the_tick(long long const slow_ms, long long const time_ms) {
    return time_ms > 0 && slow_ms * 4 >= time_ms * 3;
}

/// Whether this system is set to keep ONE timer resolution for every process, the finest any of them asks for, as
/// Windows did before Windows 10 2004: a process whose own requests are ignored waits what the others ask for.
bool
one_resolution_for_every_process() {
    DWORD value = 0, size = sizeof(value);
    return ::RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\kernel", L"GlobalTimerResolutionRequests",
                          RRF_RT_REG_DWORD, nullptr, &value, &size)
               == ERROR_SUCCESS
           && value != 0;
}

/// What the timing half rests on, from the child whose launcher ignored its timer requests (`judged`: its choice was
/// set and its state answered): the measure sees a throttle here when that child's state reads back the bit and its
/// waits lasted to the tick at the others' priority; it is BLIND when the child holds the state and waited the
/// millisecond; it is not proven where the system does not know the bit, nor where it keeps one resolution for every
/// process (`one_for_all`) and the child waited the millisecond another asks for.
std::string
measure_proof_of(bool const judged, std::string const &line, bool const one_for_all) {
    if (!judged || line.empty())
        return "timing half: the measure is not proven here -- the child whose launcher ignores its timer requests could not be "
               "given that state, or did not answer: nothing shows that a throttle would be seen";
    const long long   sleep_ms = field_of(line, "sleep_ms"), sleep_slow = field_of(line, "sleep_slow_ms");
    const long long   timer_ms = field_of(line, "timer_ms"), timer_slow = field_of(line, "timer_slow_ms");
    const std::string spent = " (its Sleep(1) " + std::to_string(sleep_slow) + " of " + std::to_string(sleep_ms)
                              + " ms in batches at the tick, its loop's 1 ms timer " + std::to_string(timer_slow) + " of "
                              + std::to_string(timer_ms) + " ms, at priority " + std::to_string(field_of(line, "priority")) + ")";
    if ((field_of(line, "state") & static_cast<long long>(kIgnoreTimerResolution)) == 0)
        return "timing half: the measure is not proven here -- the child whose launcher ignores its timer requests does not "
               "hold that state"
               + spent;
    if (was_at_the_tick(sleep_slow, sleep_ms) && was_at_the_tick(timer_slow, timer_ms))
        return "timing half: the measure sees a throttle -- the child whose timer requests are ignored waited to the tick" + spent
               + ": the two measuring children's waits at the millisecond are their opt-out's or the host's doing, never a "
                 "measure that sees none";
    if (one_for_all)
        return "timing half: the measure is not proven here -- this system keeps one timer resolution for every process "
               "(GlobalTimerResolutionRequests), and the child whose timer requests are ignored waited what the others ask for"
               + spent;
    return "timing half: BLIND -- the child whose timer requests are ignored did not wait to the tick" + spent
           + ": the measure sees no throttle here, and the two measuring children's verdicts prove nothing";
}

/// Whether the host throttles a process no one sees NOW, by the control: a child whose opt-out is undone, measured as
/// the two are and judged by their rule. Never a failure: Windows decides when it throttles.
std::string
timing_half_of(Child const &control, ChildRun const &run) {
    const std::string line = line_of(run);
    if (!control.started || line.empty())
        return "timing half: NOT KNOWN -- the control printed no line";
    if (field_of(line, "undone") != 1)
        return "timing half: NOT KNOWN -- the control could not undo the opt-out: " + line;
    if (field_of(line, "answered") == 1 && (field_of(line, "control") & static_cast<long long>(kIgnoreTimerResolution)) != 0)
        return "timing half: NOT KNOWN -- the control is still out of the timer's throttling: " + line;
    const long long sleep_ms = field_of(line, "sleep_ms"), sleep_slow = field_of(line, "sleep_slow_ms");
    const long long timer_ms = field_of(line, "timer_ms"), timer_slow = field_of(line, "timer_slow_ms");
    if (sleep_ms <= 0 || timer_ms <= 0)
        return "timing half: NOT KNOWN -- the control judged no batch: " + line;
    const std::string spent = " (its Sleep(1) " + std::to_string(sleep_slow) + " of " + std::to_string(sleep_ms)
                              + " ms in batches at the tick, its loop's 1 ms timer " + std::to_string(timer_slow) + " of "
                              + std::to_string(timer_ms) + " ms)";
    if (spent_at_the_tick(sleep_slow, sleep_ms) || spent_at_the_tick(timer_slow, timer_ms))
        return "timing half: LIVE -- the control, its opt-out undone, was throttled" + spent
               + ": this host throttles a process no one sees now, so the two measuring children's timing verdicts test the "
                 "opt-out";
    return "timing half: VACUOUS -- the timing half is vacuous here: the control, its opt-out undone, was not throttled" + spent
           + ": this host does not throttle a process no one sees now, so the two measuring children's timing verdicts say "
             "nothing of the opt-out (never a failure: the state half holds it where the class is answered)";
}

/// What is wrong with this process's state, read after qb-io's static initialisation, against the rule qb-io's opt-out
/// keeps (sys__socket.cpp), or "" when it holds: where the system answers the class, the timer bit is in the control
/// mask -- written there by qb-io, its state bit cleared, or set by a launcher before the process ran and kept as it
/// was. The state bit is the launcher's choice then (set: its timer requests IGNORED on purpose) and this process
/// cannot know its launcher's: the bit there is said by the caller, never judged -- the children,
/// whose launcher is this case, hold it.
std::string
opt_out_problem(Throttling const &self) {
    if (!self.answered || (self.control & kIgnoreTimerResolution) != 0)
        return {};
    char text[128];
    std::snprintf(text, sizeof(text), "qb-io did not take this process out of the timer-resolution throttling (control 0x%lx)",
                  static_cast<unsigned long>(self.control));
    return text;
}

/// Whether a child whose launcher's choice was set before it ran (eco_preset, ignore_preset) is judged: when its choice
/// was set and its state is answered; else a failure where this process's state is answered and its control mask holds
/// the timer bit -- the system answers the class and knows the bit, so the choice can be set and read back, and a case
/// green without it would rest on a premise that does not hold --; else skipped, said.
enum class Premise { judged, skipped, failed };

Premise
premise_of(Throttling const &self, Child const &child, std::string const &line) {
    if (child.preset && field_of(line, "answered") == 1)
        return Premise::judged;
    return self.answered && (self.control & kIgnoreTimerResolution) != 0 ? Premise::failed : Premise::skipped;
}

/// What a process this one creates starts with, read through its handle while it was suspended, nothing set on it yet.
std::string
inheritance_of(Throttling const &self, Child const *const children, std::size_t const count) {
    if (!self.answered)
        return "not known: this process's state is not answered";
    bool every_same = true, every_none = true;
    for (std::size_t i = 0; i < count; ++i) {
        if (!children[i].started)
            continue;
        Throttling const &t = children[i].at_creation;
        if (!t.answered)
            return "not known: a child's state at its creation is not answered (" + described(t) + ")";
        every_same = every_same && t.control == self.control && t.state == self.state;
        every_none = every_none && t.control == 0 && t.state == 0;
    }
    if (every_same)
        return "a process this one creates starts with its state (inherited): every child " + described(self) + " at its creation";
    if (every_none)
        return "a process this one creates starts with none of it (not inherited): every child control=0x0 state=0x0 at its "
               "creation";
    return "the children started with different states: each child's line says it";
}

TEST(TimerResolution, AProcessNoOneSeesWaitsTheMillisecondQbIoAsksFor) {
    if (char const *const mode = std::getenv(kChildVariable)) { // a child: measure or report, print, return
        if (std::strcmp(mode, "state") == 0)
            report_the_state();
        else if (std::strcmp(mode, "control") == 0)
            undo_the_opt_out_then_measure();
        else
            measure_as_the_child();
        return;
    }
    // This process, after qb-io's static initialisation: out of the timer-resolution throttling, where the system
    // answers the class -- by qb-io's opt-out, or by its launcher's explicit choice, kept.
    const Throttling self = throttling_of_this_process();
    if (self.answered) {
        EXPECT_EQ(opt_out_problem(self), "");
        if ((self.state & kIgnoreTimerResolution) != 0)
            std::printf("this process: its launcher set its timer requests to be IGNORED before it ran (control 0x%lx state "
                        "0x%lx) -- an explicit choice, kept as qb-io keeps it; the children measure without it\n",
                        static_cast<unsigned long>(self.control), static_cast<unsigned long>(self.state));
    } else {
        std::printf("GetProcessInformation(ProcessPowerThrottling): not answered here (error %lu) -- the behaviour "
                    "below holds the property\n",
                    static_cast<unsigned long>(self.error));
    }

    // Five children together: two forms of a process no one sees, one whose console window is never shown and one with
    // no window at all, which measure; the control, which measures with its opt-out undone; two whose launcher made a
    // choice before they ran, its EcoQoS or its timer requests ignored, which report their state.
    Launch const launches[] = {Launch::hidden_console, Launch::no_window, Launch::control, Launch::eco_preset, Launch::ignore_preset};
    Child        children[std::size(launches)];
    for (std::size_t i = 0; i < std::size(launches); ++i)
        children[i] = start_child(launches[i]);
    const auto deadline = steady::now() + kChildrenEnd;
    ChildRun   runs[std::size(children)];
    for (std::size_t i = 0; i < std::size(children); ++i) {
        if (children[i].started)
            runs[i] = collect(children[i], deadline);
        else if (children[i].read_end != nullptr)
            ::CloseHandle(children[i].read_end);
    }
    for (std::size_t i = 0; i < std::size(children); ++i) {
        if (children[i].started)
            std::printf("child with %s: at its creation (suspended, nothing set on it): %s\n", kind_of(launches[i]),
                        described(children[i].at_creation).c_str());
    }
    std::printf("inheritance: this process %s; %s\n", described(self).c_str(), inheritance_of(self, children, std::size(children)).c_str());
    std::printf("%s\n", timing_half_of(children[2], runs[2]).c_str());
    const bool one_for_all = one_resolution_for_every_process();
    std::printf("%s\n",
                measure_proof_of(premise_of(self, children[4], line_of(runs[4])) == Premise::judged, line_of(runs[4]), one_for_all).c_str());
    std::fflush(stdout);
    for (std::size_t i = 0; i < std::size(children); ++i) {
        char const *const kind = kind_of(launches[i]);
        SCOPED_TRACE(kind);
        ASSERT_TRUE(children[i].started) << "the child could not be started (error " << children[i].error << ")";
        ChildRun const &child = runs[i];
        ASSERT_TRUE(child.ended) << "the child did not end within " << kChildrenEnd.count() << " s (terminated):\n" << child.output;
        EXPECT_EQ(child.exit, 0u) << child.output;
        const std::string line = line_of(child);
        ASSERT_FALSE(line.empty()) << "the child printed no line:\n" << child.output;
        std::printf("child with %s: %s\n", kind, line.c_str());
        if (launches[i] == Launch::ignore_preset || launches[i] == Launch::eco_preset) {
            // Judged when its launcher's choice was set and its state answered; else a failure where the system answers
            // the class and knows the bit, a skip said where it does not.
            const Premise premise = premise_of(self, children[i], line);
            if (premise != Premise::judged) {
                const std::string why = !children[i].preset
                                            ? "its choice could not be set (error " + std::to_string(children[i].preset_error) + ")"
                                            : std::string("its state is not answered");
                if (premise == Premise::failed)
                    ADD_FAILURE() << "child with " << kind << ": " << why << ", where this process's state is answered and holds the "
                                  << "timer bit (" << described(self) << "): the case's premise does not hold";
                else
                    std::printf("child with %s: %s, and this process's state does not say the system knows the bit -- not judged\n", kind,
                                why.c_str());
                continue;
            }
        }
        if (launches[i] == Launch::ignore_preset) {
            // An explicit choice -- the timer bit in the control mask, here its requests ignored on purpose -- is kept:
            // qb-io's opt-out writes nothing over it.
            EXPECT_NE(field_of(line, "control") & static_cast<long long>(kIgnoreTimerResolution), 0)
                << "qb-io's opt-out took the timer back from the choice its launcher made: " << line;
            EXPECT_NE(field_of(line, "state") & static_cast<long long>(kIgnoreTimerResolution), 0)
                << "qb-io's opt-out overrode its launcher's explicit choice to ignore its timer requests: " << line;
            // The measure's own proof: this process is throttled, by that choice, and measured as the others did.
            EXPECT_EQ(field_of(line, "priority"), THREAD_PRIORITY_TIME_CRITICAL)
                << "the child whose timer requests are ignored did not measure at the others' priority: " << line;
            // Where one resolution serves every process, its waits are the others' -- the line above says it.
            if ((field_of(line, "state") & static_cast<long long>(kIgnoreTimerResolution)) != 0 && !one_for_all) {
                EXPECT_TRUE(was_at_the_tick(field_of(line, "sleep_slow_ms"), field_of(line, "sleep_ms")))
                    << "Sleep(1) in a process whose timer requests are ignored did not last to the tick: the measure sees no "
                       "throttle here, and the two measuring children's verdicts prove nothing: "
                    << line;
                EXPECT_TRUE(was_at_the_tick(field_of(line, "timer_slow_ms"), field_of(line, "timer_ms")))
                    << "a 1 ms timer of the loop in a process whose timer requests are ignored did not last to the tick: the "
                       "measure sees no throttle here: "
                    << line;
            }
            continue;
        }
        if (launches[i] == Launch::control) {
            // A control only once its undo holds: it then measures a process that never opted out. Its timing is the
            // verdict printed above, never judged here.
            const long long sleep_ms = field_of(line, "sleep_ms"), timer_ms = field_of(line, "timer_ms");
            ASSERT_GT(sleep_ms, 0) << "no batch begun past " << kJudgedFrom.count() << " s: " << line;
            ASSERT_GT(timer_ms, 0) << line;
            EXPECT_EQ(field_of(line, "priority"), THREAD_PRIORITY_TIME_CRITICAL)
                << "the control did not measure at the raised priority: its verdict would read a busy host as a throttle: " << line;
            if (self.answered) {
                EXPECT_EQ(field_of(line, "undone"), 1) << "the control could not undo the opt-out: " << line;
                EXPECT_EQ(field_of(line, "control") & static_cast<long long>(kIgnoreTimerResolution), 0)
                    << "the control did not undo the opt-out: it measured a process out of the timer's throttling: " << line;
            }
            continue;
        }
        if (launches[i] == Launch::eco_preset) {
            // qb-io's opt-out kept what was set before it -- a call replaces the whole state -- and added its own bit.
            const long long control = field_of(line, "control"), state = field_of(line, "state");
            EXPECT_NE(control & static_cast<long long>(kExecutionSpeed), 0)
                << "qb-io's opt-out gave the execution-speed throttling its launcher set back to the system: " << line;
            EXPECT_NE(state & static_cast<long long>(kExecutionSpeed), 0) << "the EcoQoS its launcher set is lost: " << line;
            EXPECT_NE(control & static_cast<long long>(kIgnoreTimerResolution), 0) << line;
            EXPECT_EQ(state & static_cast<long long>(kIgnoreTimerResolution), 0) << line;
            continue;
        }
        const long long sleep_ms = field_of(line, "sleep_ms"), sleep_slow = field_of(line, "sleep_slow_ms");
        const long long timer_ms = field_of(line, "timer_ms"), timer_slow = field_of(line, "timer_slow_ms");
        ASSERT_GT(sleep_ms, 0) << "no batch begun past " << kJudgedFrom.count() << " s: " << line;
        ASSERT_GT(timer_ms, 0) << line;
        EXPECT_EQ(field_of(line, "priority"), THREAD_PRIORITY_TIME_CRITICAL)
            << "the child did not measure at the raised priority: a busy host would read as a throttle: " << line;
        EXPECT_FALSE(spent_at_the_tick(sleep_slow, sleep_ms))
            << "Sleep(1) in a process no one sees spent a quarter of the judged time or more in batches at the tick: " << line;
        EXPECT_FALSE(spent_at_the_tick(timer_slow, timer_ms))
            << "a 1 ms timer of the loop in a process no one sees spent a quarter of the judged time or more in batches at the "
               "tick: "
            << line;
        if (field_of(line, "answered") == 1) {
            EXPECT_NE(field_of(line, "control") & static_cast<long long>(kIgnoreTimerResolution), 0) << line;
            EXPECT_EQ(field_of(line, "state") & static_cast<long long>(kIgnoreTimerResolution), 0) << line;
        }
    }
}

bool
starts_with(std::string const &text, char const *const prefix) {
    return text.rfind(prefix, 0) == 0;
}

/// What the control prints, its line's fields `fields` after the marker, between two lines of gtest's.
ChildRun
control_run(std::string const &fields) {
    ChildRun run;
    run.ended  = true;
    run.output = std::string("[ RUN      ] the control\n") + kMarker + " " + fields + "\n[       OK ]\n";
    return run;
}

// The first case's judgements, fed what no host gives on demand: the control's verdict from a
// line it could print -- LIVE, VACUOUS, NOT KNOWN --, this process's state against the rule, and whether a child whose
// launcher's choice was set is judged, skipped or a failure. Pure functions: no child, no wait.
TEST(TimerResolution, ItsJudgementsReadWhatTheyAreGiven) {
    Child control;
    control.started            = true;
    const std::string stateful = "answered=1 error=0 control=0x0 state=0x0 sleep_us=2000 timer_us=2000 batches=40 ";
    const auto        verdict  = [&](std::string const &timing, std::string const &tail = "undone=1 undo_error=0") {
        return timing_half_of(control, control_run(stateful + timing + " first_sleep_us=2000 first_timer_us=2000 " + tail));
    };
    // throttled, both waits: LIVE
    std::string v = verdict("sleep_ms=4000 sleep_slow_ms=4000 timer_ms=4000 timer_slow_ms=4000");
    EXPECT_TRUE(starts_with(v, "timing half: LIVE -- ")) << v;
    // the loop's timer alone, a quarter of its time at the tick -- the boundary, one rule with the children's: LIVE
    v = verdict("sleep_ms=4000 sleep_slow_ms=0 timer_ms=4000 timer_slow_ms=1000");
    EXPECT_TRUE(starts_with(v, "timing half: LIVE -- ")) << v;
    // not throttled, or under a quarter: VACUOUS
    v = verdict("sleep_ms=4000 sleep_slow_ms=0 timer_ms=4000 timer_slow_ms=0");
    EXPECT_TRUE(starts_with(v, "timing half: VACUOUS -- ")) << v;
    v = verdict("sleep_ms=4000 sleep_slow_ms=999 timer_ms=4000 timer_slow_ms=999");
    EXPECT_TRUE(starts_with(v, "timing half: VACUOUS -- ")) << v;
    // the undo failed, the control still out of the throttling, no batch judged, no line, not started: NOT KNOWN
    v = verdict("sleep_ms=4000 sleep_slow_ms=4000 timer_ms=4000 timer_slow_ms=4000", "undone=0 undo_error=5");
    EXPECT_TRUE(starts_with(v, "timing half: NOT KNOWN -- the control could not undo the opt-out")) << v;
    v = timing_half_of(control, control_run("answered=1 error=0 control=0x4 state=0x0 sleep_ms=4000 sleep_slow_ms=4000 timer_ms=4000 "
                                            "timer_slow_ms=4000 undone=1"));
    EXPECT_TRUE(starts_with(v, "timing half: NOT KNOWN -- the control is still out of the timer's throttling")) << v;
    v = verdict("sleep_ms=0 sleep_slow_ms=0 timer_ms=4000 timer_slow_ms=4000");
    EXPECT_TRUE(starts_with(v, "timing half: NOT KNOWN -- the control judged no batch")) << v;
    ChildRun silent;
    silent.ended  = true;
    silent.output = "[ RUN      ] the control\n";
    v             = timing_half_of(control, silent);
    EXPECT_TRUE(starts_with(v, "timing half: NOT KNOWN -- the control printed no line")) << v;
    Child never;
    v = timing_half_of(never, control_run(stateful + "sleep_ms=4000 sleep_slow_ms=4000 timer_ms=4000 timer_slow_ms=4000 undone=1"));
    EXPECT_TRUE(starts_with(v, "timing half: NOT KNOWN -- the control printed no line")) << v;
    // the class not answered (Windows 11 before 22H2): the state not read, the timing judged -- LIVE
    v = timing_half_of(control, control_run("answered=0 error=87 control=0x0 state=0x0 sleep_ms=4000 sleep_slow_ms=4000 "
                                            "timer_ms=4000 timer_slow_ms=4000 undone=1"));
    EXPECT_TRUE(starts_with(v, "timing half: LIVE -- ")) << v;

    // this process's state against the rule: the bit in the control mask, whoever wrote it
    const auto with = [](bool answered, ULONG control_mask, ULONG state_mask) {
        Throttling t;
        t.answered = answered;
        t.control  = control_mask;
        t.state    = state_mask;
        return t;
    };
    EXPECT_EQ(opt_out_problem(with(true, kIgnoreTimerResolution, 0)), "");                                 // qb-io's opt-out
    EXPECT_EQ(opt_out_problem(with(true, kIgnoreTimerResolution, kIgnoreTimerResolution)), "");            // a launcher's "ignore", kept
    EXPECT_EQ(opt_out_problem(with(true, kIgnoreTimerResolution | kExecutionSpeed, kExecutionSpeed)), ""); // EcoQoS kept
    EXPECT_EQ(opt_out_problem(with(false, 0, 0)), "");                                                     // the class not answered
    EXPECT_TRUE(starts_with(opt_out_problem(with(true, kExecutionSpeed, kExecutionSpeed)), "qb-io did not take this process out"));
    EXPECT_TRUE(starts_with(opt_out_problem(with(true, 0, 0)), "qb-io did not take this process out"));

    // a child whose launcher's choice was set: judged, a failure where the system answers the class and knows the bit,
    // else skipped
    Child set, unset;
    set.preset                 = true;
    unset.preset_error         = 87;
    const std::string answered = std::string(kMarker) + " answered=1 error=0 control=0x5 state=0x1";
    const std::string unread   = std::string(kMarker) + " answered=0 error=87 control=0x0 state=0x0";
    const Throttling  knows    = with(true, kIgnoreTimerResolution, 0);
    EXPECT_EQ(premise_of(knows, set, answered), Premise::judged);
    EXPECT_EQ(premise_of(knows, unset, answered), Premise::failed);
    EXPECT_EQ(premise_of(knows, set, unread), Premise::failed);
    EXPECT_EQ(premise_of(with(false, 0, 0), unset, unread), Premise::skipped);
    EXPECT_EQ(premise_of(with(false, 0, 0), set, unread), Premise::skipped);
    EXPECT_EQ(premise_of(with(true, 0, 0), unset, answered), Premise::skipped); // the bit not known: the first check fails there

    // what the timing half rests on, from the child whose launcher ignored its timer requests: at the tick -- three
    // quarters is the boundary --, not at the tick, without the state, not judged; and where one resolution serves every
    // process, the child at the millisecond proves nothing either way, the child at the tick what it proves elsewhere
    const std::string ignored = std::string(kMarker) + " answered=1 error=0 control=0x4 state=0x4 ";
    v = measure_proof_of(true, ignored + "sleep_ms=4000 sleep_slow_ms=4000 timer_ms=4000 timer_slow_ms=3000 priority=15", false);
    EXPECT_TRUE(starts_with(v, "timing half: the measure sees a throttle -- ")) << v;
    v = measure_proof_of(true, ignored + "sleep_ms=4000 sleep_slow_ms=4000 timer_ms=4000 timer_slow_ms=2999 priority=15", false);
    EXPECT_TRUE(starts_with(v, "timing half: BLIND -- ")) << v;
    v = measure_proof_of(true, ignored + "sleep_ms=4000 sleep_slow_ms=0 timer_ms=4000 timer_slow_ms=0 priority=15", false);
    EXPECT_TRUE(starts_with(v, "timing half: BLIND -- ")) << v;
    v = measure_proof_of(true, ignored + "sleep_ms=4000 sleep_slow_ms=0 timer_ms=4000 timer_slow_ms=0 priority=15", true);
    EXPECT_TRUE(starts_with(v, "timing half: the measure is not proven here -- this system keeps one timer resolution")) << v;
    v = measure_proof_of(true, ignored + "sleep_ms=4000 sleep_slow_ms=4000 timer_ms=4000 timer_slow_ms=4000 priority=15", true);
    EXPECT_TRUE(starts_with(v, "timing half: the measure sees a throttle -- ")) << v;
    v = measure_proof_of(true,
                         std::string(kMarker)
                             + " answered=1 error=0 control=0x4 state=0x0 sleep_ms=4000 sleep_slow_ms=0 "
                               "timer_ms=4000 timer_slow_ms=0 priority=15",
                         false);
    EXPECT_TRUE(starts_with(v, "timing half: the measure is not proven here -- ")) << v;
    v = measure_proof_of(false, ignored + "sleep_ms=4000 sleep_slow_ms=4000 timer_ms=4000 timer_slow_ms=4000 priority=15", false);
    EXPECT_TRUE(starts_with(v, "timing half: the measure is not proven here -- ")) << v;
    v = measure_proof_of(true, "", false);
    EXPECT_TRUE(starts_with(v, "timing half: the measure is not proven here -- ")) << v;
}

} // namespace timer_resolution_test
