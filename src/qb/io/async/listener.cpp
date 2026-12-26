/**
 * @file qb/io/async/listener.cpp
 * @brief Implementation of asynchronous network listener functionality
 *
 * This file contains the implementation of asynchronous network listener operations
 * in the QB framework. It provides the functionality for accepting incoming connections
 * without blocking, using platform-specific event notification mechanisms to efficiently
 * handle multiple connection attempts.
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

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <qb/io/async/listener.h>
#include <qb/io/config.h> // the system's socket headers: set_killed_error(), never in listener.h
#if defined(_WIN32)
#include <windows.h> // GetCurrentThreadStackLimits(): where a refused frame lies
#else
#include <pthread.h> // the calling thread's stack: where a refused frame lies
#endif
// ASan's fake stack holds a function's locals when it detects a use after return (by default on Linux): a frame there
// is on the stack all the same.
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define QB_IO_REFUSAL_FAKE_STACK 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) && !defined(_MSC_VER) && !defined(QB_IO_REFUSAL_FAKE_STACK)
#define QB_IO_REFUSAL_FAKE_STACK 1
#endif
#if defined(QB_IO_REFUSAL_FAKE_STACK)
#include <sanitizer/asan_interface.h>
#endif

namespace qb::io::async {

// `thread_local listener listener::current = {};` used to live HERE, and that is the whole
// content this translation unit ever had. It moved to `qb/io/async/listener.h` in 3.0.0, as an
// `inline` definition annotated `QB_ABI_ANCHOR`, and it must not come back: an out-of-line
// definition emits a `non-external` TLS descriptor, so a host executable and a plugin that each
// statically link `libqb-io.a` get *two* `listener::current` on the same thread and everything
// the plugin registers goes into a loop nobody runs. Measured, both dlopen modes, no diagnostic
// from any tool. The definition site in the header carries the numbers and the symbol-table
// evidence.
//
// The file itself stays: it is a member of `libqb-io.a` (the amalgamation includes it), and it is
// where a future non-inline `listener` member belongs.

// Out of line on purpose: `scheduler.h` cannot see `listener`, and this is the cold path (once per
// thread, at the first coroutine that needs a scheduler) behind `CoroutineScheduler::current()` and
// the `*_via_current` helpers, so the hot paths stay one TLS load and a predicted branch.
// `coro_scheduler()` binds only the scheduler it creates; binding here as well covers a thread
// whose loop scheduler exists but was unbound (`set_current(nullptr)`), which would otherwise
// take this cold path on every call.
//
// Never on a listener whose destructor has run (Huly QB-1246). A wake and a completed frame's hand-over are
// dropped before they get here (`schedule_via_current()`, `defer_frame_destruction()`); what is left is coroutine
// code RUNNING on a thread whose loop is destroyed and asking to suspend, to yield or to spawn.
CoroutineScheduler &
detail::bind_thread_scheduler() {
    if (detail::thread_loop_gone()) [[unlikely]]
        detail::refuse_after_thread_loop("its thread's scheduler (a coroutine suspending, yielding or spawning)");
    auto &sched = listener::current.coro_scheduler();
    CoroutineScheduler::set_current(&sched);
    return sched;
}

// A first wake can bind the thread scheduler with no allocation. Its
// listener owns this storage even if the thread never binds it.
void
detail::prepare_thread_scheduler() {
    (void) listener::current;
    wake_budget::standby = new CoroutineScheduler;
    track_live_scheduler(wake_budget::standby, false);
}

// The named stop of every request made after the thread's `listener::current` is destroyed. Written to `stderr`
// with `fputs`, not through `qb::io::cerr()`: it runs among the destructors of the objects with static storage and
// is the last thing the process says, so it takes no lock and builds no stream. Until 3.4 these requests read the
// destroyed listener and reached its freed loop -- a crash in `ev_now_update`, or a scheduler rebuilt inside the
// destroyed object.
void
detail::refuse_after_thread_loop(char const *const request) noexcept {
    std::fputs("qb: ", stderr);
    std::fputs(request, stderr);
    std::fputs(" was requested after that thread's event loop (listener::current) was destroyed -- nothing can run "
               "on that thread any more\n",
               stderr);
    std::fflush(stderr);
    std::terminate();
}

// The error an object whose watcher its loop killed ends with (`detail::set_killed_error()`, documented there): EBADF
// (WSAENOTSOCK) for a descriptor gone, else ENOMEM (WSAENOBUFS), set as the thread's last error and answered. Here,
// not in listener.h: the system's socket headers stay out of every qb-core translation unit (root run 48443537651).
int
detail::set_killed_error(unsigned long long const handle) noexcept {
    auto const socket = static_cast<socket_type>(handle);
    int        type   = 0;
    socklen_t  size   = static_cast<socklen_t>(sizeof(type));
#ifdef _WIN32
    if (::getsockopt(socket, SOL_SOCKET, SO_TYPE, reinterpret_cast<char *>(&type), &size) != 0 && ::WSAGetLastError() == WSAENOTSOCK)
        return qb::io::socket_error_not_a_socket;      // the socket is gone: the error asking it answered (WSAENOTSOCK)
    ::WSASetLastError(qb::io::socket_error_no_memory); // what qb::io::socket::set_last_errno() does there
    return qb::io::socket_error_no_memory;
#else
    if (::getsockopt(socket, SOL_SOCKET, SO_TYPE, reinterpret_cast<char *>(&type), &size) != 0 && errno == EBADF)
        return qb::io::socket_error_not_a_socket; // the descriptor is gone: the error asking it answered (EBADF)
    errno = qb::io::socket_error_no_memory;
    return qb::io::socket_error_no_memory;
#endif
}

// The named stop of `listener::_drain_queued()`: a deferred callback destroyed the listener that was draining it, and
// returned. The drain is in a member function of the destroyed object, and so is the `run()` under it; a blocking
// run has libev's own frames on the loop that went with it. Nothing can be read, so nothing is: the line, and the
// stop. A callback that ENDS the process (`exit()`) never comes here -- it does not return. `fputs`, like the stop
// above.
void
detail::refuse_listener_destroyed_under_its_drain() noexcept {
    std::fputs("qb: a listener was destroyed by one of its own deferred callbacks, which then returned into the drain "
               "that was running it -- that drain, and the run() under it, are member functions of the destroyed "
               "listener. Destroy a listener after its run() has returned\n",
               stderr);
    std::fflush(stderr);
    std::terminate();
}

// The one line of a `listener::reset_coro_scheduler()` asked while one of that scheduler's coroutines is executing.
// `fputs`, like the named stop above: a reset is asked from anywhere, a static destructor included.
void
detail::report_refused_scheduler_reset(void const *const scheduler) noexcept {
    char line[320];
    std::snprintf(line, sizeof line,
                  "WARNING: qb listener::reset_coro_scheduler() was asked from inside one of its scheduler's own "
                  "coroutines (scheduler %p) -- IGNORED, nothing is reset: one of them is executing. Leave the "
                  "coroutine before its scheduler is reset\n",
                  scheduler);
    std::fputs(line, stderr);
    std::fflush(stderr);
}

// What a pipeline's transform or its send threw (coroutine/channel.h): said, never thrown on -- such a line throws
// nothing (Huly QB-1283).
namespace detail {
void
log_pipeline_failure() noexcept {
    try {
        throw;
    } catch ([[maybe_unused]] std::exception const &e) {
        QB_LOG_WARN("[qb-io] a pipeline's transform or its send threw: " << e.what() << " -- the pipeline ends, both channels closed");
    } catch (...) {
        QB_LOG_WARN("[qb-io] a pipeline's transform or its send threw a non-std exception -- the pipeline ends, both channels "
                    "closed");
    }
}
} // namespace detail

// The named stop of a QUIC endpoint destroyed from inside one of its own frames (Huly QB-1284): made by that frame when
// control returns to it (`detail::endpoint_frame::leave()`, `detail::endpoint_own_frame::returned()`), before anything of
// the endpoint is read -- every frame of the endpoint reads its mark once the program's code under it returns: each
// handler of the drain's batch, the drain's guard, the call's scope, the facade's registry. A frame that never returns
// -- `std::exit()` from a handler -- makes no stop. The line first, on
// stderr, written and flushed before anything else; the log line after it, where logging is built, is queued to the
// logger, whose exit drain an abort skips. `std::terminate()` is called, not reached by an exception: a noexcept frame on
// the stack changes nothing.
namespace quic::detail {
namespace {

/// Where a refused frame lies, read on the refusal's path alone -- nothing on a call's: on the calling thread's stack, a
/// frame of a function the endpoint was destroyed under; off it, a frame held in a coroutine's frame across a suspension
/// -- the endpoint destroyed meanwhile, from anywhere --; unknown where the system does not say. A coroutine's frame the
/// compiler placed on its caller's stack (its allocation elided, the coroutine's start and end seen by that caller) is on
/// the stack, and reads as a handler's.
enum class frame_place { stack, off_stack, unknown };

frame_place
place_of(void const *frame) noexcept {
    const auto at = reinterpret_cast<std::uintptr_t>(frame);
#if defined(QB_IO_REFUSAL_FAKE_STACK)
    if (void *const fake = __asan_get_current_fake_stack();
        fake && __asan_addr_is_in_fake_stack(fake, const_cast<void *>(frame), nullptr, nullptr))
        return frame_place::stack;
#endif
    std::uintptr_t low = 0, high = 0;
#if defined(_WIN32)
#if defined(_WIN32_WINNT) && _WIN32_WINNT >= 0x0602
    ULONG_PTR stack_low = 0, stack_high = 0;
    ::GetCurrentThreadStackLimits(&stack_low, &stack_high);
    low  = stack_low;
    high = stack_high;
#else
    return frame_place::unknown;
#endif
#elif defined(__APPLE__)
    pthread_t const self = ::pthread_self();
    high                 = reinterpret_cast<std::uintptr_t>(::pthread_get_stackaddr_np(self));
    low                  = high - ::pthread_get_stacksize_np(self);
#elif defined(__linux__)
    pthread_attr_t attributes;
    if (::pthread_getattr_np(::pthread_self(), &attributes) != 0)
        return frame_place::unknown;
    void       *base = nullptr;
    std::size_t size = 0;
    const int   read = ::pthread_attr_getstack(&attributes, &base, &size);
    ::pthread_attr_destroy(&attributes);
    if (read != 0)
        return frame_place::unknown;
    low  = reinterpret_cast<std::uintptr_t>(base);
    high = low + size;
#else
    return frame_place::unknown;
#endif
    return at >= low && at < high ? frame_place::stack : frame_place::off_stack;
}

} // namespace

[[noreturn]] void
refuse_endpoint_destroyed_under_its_frames(void const *frame) noexcept {
    static constexpr char under_a_handler[] =
        "qb: a QUIC endpoint was destroyed from inside one of its own handlers or calls, and control returned to one of its "
        "frames, which reads it next: refused there. Destroy it after the handler has returned: hand it to "
        "qb::io::async::defer(), or keep a std::shared_ptr to it across the dispatch (std::exit() from a handler exits: "
        "its frames never return)";
    static constexpr char across_a_suspension[] =
        "qb: a QUIC endpoint was destroyed while a coroutine held one of its frames across a suspension -- a handler_frame "
        "or a call kept in a coroutine's frame over a co_await --, and control returned to that frame, which reads it next: "
        "refused there. A frame of the endpoint does not span a suspension: end it before the co_await, or keep the "
        "endpoint alive until the coroutine has resumed past it or been destroyed";
    static constexpr char either[] =
        "qb: a QUIC endpoint was destroyed from inside one of its own handlers or calls, or while a coroutine held one of "
        "its frames across a co_await, and control returned to that frame, which reads it next: refused there. Destroy it "
        "after the handler has returned -- qb::io::async::defer(), or a std::shared_ptr kept across the dispatch -- and "
        "end a frame before a co_await";
    const auto  place = place_of(frame);
    char const *line  = place == frame_place::stack ? under_a_handler : place == frame_place::off_stack ? across_a_suspension : either;
    std::fputs(line, stderr);
    std::fputs("\n", stderr);
    std::fflush(stderr);
#ifdef QB_WITH_LOGGING // else the line above is the one
    try {
        QB_LOG_CRIT(line);
    } catch (...) {
        // the log line could not be queued: the stderr line is written
    }
#endif
    std::terminate();
}
} // namespace quic::detail

} // namespace qb::io::async
