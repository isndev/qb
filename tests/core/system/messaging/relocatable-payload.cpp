/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/messaging/relocatable-payload.cpp
 * @brief Cross-core delivery relocates events with memcpy — pin what that requires of a payload.
 *
 * The cross-core transport is byte-based end to end and never runs a destructor on the source:
 *
 *   1. `push`/`send` placement-new the event inside the sender's outbound pipe (address A);
 *   2. `try_send` → `spsc::enqueue<_All=true>` **memcpy**s the whole bucket run into the peer's
 *      MPSC ring (address B), splitting it in two segments when it straddles the ring wrap;
 *   3. the sender consumes the published range out of its segmented pipe
 *      (`segmented_pipe::consume_front()` / `free_back()`) — **no destructor**;
 *   4. the consumer **memcpy**s the batch out of the ring into `_event_buffer` (address C);
 *   5. the handler runs on the copy at C, and `router::dispose` destroys it there.
 *
 * So every cross-core event is relocated twice and destroyed at an address it was never
 * constructed at. That is only correct for a **trivially relocatable** payload — one holding no
 * pointer into itself. `std::vector`, `std::unique_ptr`, `std::shared_ptr`, `qb::string<N>` and
 * every POD qualify. A libstdc++ **short** `std::string` does NOT: its `_M_p` points at its own
 * inline `_M_local_buf`, so after the memcpy it still addresses the *sender's* pipe buffer —
 * the handler reads freed/reused memory, and `~basic_string()` then calls `operator delete` on a
 * pointer that never came from the heap.
 *
 * libc++ recomputes a short string's `data()` from `this`, so macOS cannot observe any of this:
 * the trap is structurally invisible on the development platform and fires only on the primary
 * deployment one. Hence this file asserts the *behaviour* (bytes survive the hop) rather than a
 * platform-specific layout, so it fails loudly wherever relocation is unsound.
 *
 * Same-core delivery is NOT affected: `__receive__` swaps the mono pipe and routes the event in
 * place, so nothing is ever relocated. Both are exercised.
 *
 * COVERAGE OF THE DEBUG GUARD (`SharedCoreCommunication::send`, `src/Main.cpp`) — what the death
 * tests at the bottom do and do not prove, because a guard nothing exercises is indistinguishable
 * from a guard that does not work:
 *
 *   - positive control, EVERY stdlib: `SelfReferentialEventIsRejectedCrossCoreInDebug` pushes an
 *     event with an explicit interior cursor and requires the process to die *with the guard's own
 *     diagnostic* — not merely to die, which any unrelated crash would satisfy;
 *   - negative control, EVERY stdlib: `CrossCorePayloadSurvivesMemcpyRelocation` drives the
 *     sanctioned payload set through the same guarded path in-process, so a guard that fired on a
 *     safe payload would abort the runner;
 *   - the REAL-WORLD shape (a by-value short `std::string`) can only be rejected where the stdlib
 *     actually makes it self-referential. On libstdc++ the death test covers it; on libc++ there is
 *     nothing to reject, and `ShortStdStringEventCrossesCoresWithoutTrippingTheGuard` asserts the
 *     complement instead — that the guard does not false-positive on it.
 *
 * All of that is Debug-only: the guard is `#ifndef NDEBUG`, so a Release build runs the five
 * relocation tests and none of the guard tests.
 */

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <future>
#include <gtest/gtest.h>
#include <memory>
#include <new>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>
#include <qb/actor.h>
#include <qb/main.h>
#include <qb/string.h>

#include "../../../io/shared/log_writer_drain.h"

namespace {

constexpr const char *kShort = "short-sso"; ///< <= 15 chars: inside every SSO buffer.

std::atomic<int> g_ok{0};
std::atomic<int> g_bad{0};
std::atomic<int> g_seen{0};

/// Every member here must survive a raw byte relocation.
struct RelocEvent : public qb::Event {
    qb::string<32>               inline_str; ///< the framework's own heap-free string
    std::vector<int>             vec;        ///< heap-owned: no self-pointer
    std::shared_ptr<std::string> boxed;      ///< heap-owned: no self-pointer

    RelocEvent()
        : inline_str(kShort)
        , vec{1, 2, 3, 4, 5}
        , boxed(std::make_shared<std::string>(kShort)) {}
};

class RelocRecv final : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<RelocEvent>(*this);
        co_return true;
    }
    void
    on(RelocEvent const &e) {
        g_seen.fetch_add(1, std::memory_order_relaxed);
        const bool ok =
            std::strcmp(e.inline_str.c_str(), kShort) == 0 && e.vec.size() == 5u && e.vec[4] == 5 && e.boxed != nullptr && *e.boxed == kShort;
        (ok ? g_ok : g_bad).fetch_add(1, std::memory_order_relaxed);
        kill();
    }
};

class RelocSend final : public qb::Actor {
    const qb::ActorId _to;

public:
    explicit RelocSend(qb::ActorId to)
        : _to(to) {}
    qb::io::async::task<bool>
    onInit() override {
        push<RelocEvent>(_to);
        kill();
        co_return true;
    }
};

[[nodiscard]] bool
run(qb::CoreId sender_core, qb::CoreId receiver_core, std::chrono::seconds budget) {
    g_ok = g_bad = g_seen = 0;
    auto        done      = std::make_shared<std::promise<void>>();
    auto        future    = done->get_future();
    std::thread worker([sender_core, receiver_core, done] {
        {
            qb::Main main;
            auto     rcv = main.addActor<RelocRecv>(receiver_core);
            main.addActor<RelocSend>(sender_core, rcv);
            main.start();
            main.join();
        } // destroyed inside the budget: a wedged teardown fails the deadline below, not the join after it
        done->set_value();
    });
    if (future.wait_for(budget) != std::future_status::ready) {
        ADD_FAILURE() << "engine deadline expired; stopping this test process before the still-running worker can contaminate later cases";
        std::fflush(nullptr);
        std::_Exit(EXIT_FAILURE);
    }
    worker.join(); // no thread of this case outlives it: a death test may fork next (Huly QB-1206)
    return true;
}

} // namespace

// Control: same-core routes in place, so relocation is not involved at all.
TEST(RelocatablePayload, SameCorePayloadArrivesIntact) {
    ASSERT_TRUE(run(0, 0, std::chrono::seconds(30)));
    EXPECT_EQ(g_seen.load(), 1);
    EXPECT_EQ(g_bad.load(), 0);
    EXPECT_EQ(g_ok.load(), 1);
}

// The real subject: two memcpy relocations and a destructor at a third address. In a Debug build
// this is also the debug guard's negative control — the sanctioned payload goes through the guarded
// path in THIS process, so a guard that fired on a safe event would abort the runner here.
TEST(RelocatablePayload, CrossCorePayloadSurvivesMemcpyRelocation) {
    if (std::thread::hardware_concurrency() < 2u)
        GTEST_SKIP() << "requires-multicore: relocation only happens on the cross-core path";

    ASSERT_TRUE(run(0, 1, std::chrono::seconds(30)));
    EXPECT_EQ(g_seen.load(), 1);
    EXPECT_EQ(g_bad.load(), 0) << "a payload member did not survive the cross-core memcpy relocation: it holds a "
                                  "pointer into itself, so after the hop it still addresses the sender's pipe";
    EXPECT_EQ(g_ok.load(), 1);
}

// --- A container that is walked ----------------------------------------------------------------
// The event above is read by index. A handler that WALKS the vector, or changes it, goes through the checks of a debug
// library: Microsoft's gives each container of a Debug build a link back to its own address, which the byte copy leaves
// on the sender's pipe. So the build turns those checks off (QB_ENABLE_MSVC_ITERATOR_DEBUG, qb/cmake/qbConfig.cmake),
// and this case reads the vector once its old place holds other bytes: left as it was, that place answers right by luck.
#if defined(_ITERATOR_DEBUG_LEVEL) && !defined(QB_TEST_KEEPS_ITERATOR_CHECKS)
static_assert(_ITERATOR_DEBUG_LEVEL == 0, "every target that links qb is compiled without the iterator checks of Microsoft's library");
#ifdef _DEBUG
static_assert(_MSVC_STL_HARDENING == 1, "a Debug build keeps the checks that need no link to the container");
#endif
#endif

namespace {

struct WalkedEvent : public qb::Event {
    std::vector<int>         numbers{1, 2, 3, 4, 5};
    std::vector<std::string> names{kShort, std::string(512, 'L')};
};
/// As wide as `WalkedEvent`, every byte of its payload set: what overwrites the place it was built in.
struct OverwriteEvent : public qb::Event {
    unsigned char bytes[sizeof(WalkedEvent) - sizeof(qb::Event)];
    OverwriteEvent() noexcept {
        std::memset(bytes, 0xDD, sizeof bytes);
    }
};
struct NextPassEvent : public qb::Event {};
static_assert(sizeof(OverwriteEvent) == sizeof(WalkedEvent));

std::atomic<bool> g_overwritten{false};
std::atomic<int>  g_walked{0};

class WalkedRecv final : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<WalkedEvent>(*this);
        registerEvent<OverwriteEvent>(*this);
        co_return true;
    }
    void
    on(WalkedEvent &e) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!g_overwritten.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::yield();
        int         sum   = 0;
        std::size_t chars = 0;
        for (int const n : e.numbers)
            sum += n;
        for (std::string const &name : e.names)
            chars += name.size();
        e.numbers.erase(e.numbers.begin());
        e.numbers.insert(e.numbers.end(), {6, 7});
        e.names.emplace_back("one more");
        g_walked.store(sum == 15 && chars == 9 + 512 && e.numbers.size() == 6 && *(e.numbers.end() - 1) == 7 && e.names.size() == 3 ? 1 : -1);
        kill();
    }
    void
    on(OverwriteEvent const &) {}
};

class WalkedSend final : public qb::Actor {
    const qb::ActorId _to;
    void const       *_place = nullptr; ///< where the event was built, in the pipe to the other core
    int               _left  = 1000;    ///< the passes it may take the pipe to give that place again

public:
    explicit WalkedSend(qb::ActorId to)
        : _to(to) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<NextPassEvent>(*this);
        _place = &push<WalkedEvent>(_to);
        push<NextPassEvent>(id());
        co_return true;
    }
    void
    on(NextPassEvent const &) {
        void const *const at = &push<OverwriteEvent>(_to);
        if (at == _place) {
            g_overwritten.store(true, std::memory_order_release);
            kill();
        } else if (--_left)
            push<NextPassEvent>(id());
        else
            kill();
    }
};

} // namespace

TEST(RelocatablePayload, AVectorIsWalkedAndChangedOnTheOtherCoreOnceItsOldPlaceIsOverwritten) {
#ifdef QB_TEST_KEEPS_ITERATOR_CHECKS
    GTEST_SKIP() << "QB_ENABLE_MSVC_ITERATOR_DEBUG is ON: no event that crosses cores may hold a container by value";
#else
    if (std::thread::hardware_concurrency() < 2u)
        GTEST_SKIP() << "requires-multicore: relocation only happens on the cross-core path";
    g_overwritten      = false;
    g_walked           = 0;
    auto        done   = std::make_shared<std::promise<void>>();
    auto        future = done->get_future();
    std::thread worker([done] {
        {
            qb::Main   main;
            auto const to = main.addActor<WalkedRecv>(1);
            main.addActor<WalkedSend>(0, to);
            main.start();
            main.join();
        }
        done->set_value();
    });
    if (future.wait_for(std::chrono::seconds(30)) != std::future_status::ready) {
        ADD_FAILURE() << "engine deadline expired; stopping this test process before the still-running worker can contaminate later cases";
        std::fflush(nullptr);
        std::_Exit(EXIT_FAILURE);
    }
    worker.join();
    EXPECT_TRUE(g_overwritten.load()) << "the pipe never gave the event's place again: nothing was tested";
    EXPECT_EQ(g_walked.load(), 1);
#endif
}

// --- Self-reference detector -----------------------------------------------------------------
// The property the transport actually requires, checked directly on a value so it holds on every
// platform and in Release too. This is a TYPE-level probe, not the shipped guard: it decides the
// same question by the same rule, but the guard itself lives in an anonymous namespace in
// `src/Main.cpp` and is exercised end to end by the death tests at the bottom of this file.
//
// Deliberately NOT routed through a live `qb::Main` in Release: with the debug guard compiled out,
// delivering a self-referential payload cross-core makes the receiver's destructor free a pointer
// that never came from the heap, which aborts the process under ASan.
namespace {

/// True iff a freshly built `T` contains a pointer-sized word addressing its own storage — i.e.
/// the value would dangle after the engine memcpy-relocates it to another address.
template <typename T, typename Factory>
[[nodiscard]] bool
is_self_referential(Factory make) {
    // Zeroed: any padding byte the constructor does not write would otherwise hold whatever this
    // stack frame held before, and a stale word landing inside `storage` reads as a false positive.
    // `make()` returns a `T` prvalue, so guaranteed elision builds the object directly in here —
    // no copy constructor runs, hence nothing can drag indeterminate padding back in.
    alignas(T) unsigned char storage[sizeof(T)]{};
    auto *const              obj  = new (storage) T(make());
    const auto *const        base = reinterpret_cast<const unsigned char *>(obj);
    const auto               lo   = reinterpret_cast<std::uintptr_t>(base);
    const auto               hi   = lo + sizeof(T);

    bool found = false;
    // Same stride and same read-into-an-integer as the shipped guard: words are copied into a
    // `uintptr_t`, so no pointer is ever *formed* from padding bytes.
    for (std::size_t off = 0; off + sizeof(std::uintptr_t) <= sizeof(T); off += alignof(std::uintptr_t)) {
        // Read through `volatile unsigned char` rather than memcpy'ing the word directly. The
        // placement-new above starts T's lifetime, which makes every byte the constructor does not
        // write INDETERMINATE again -- the zero-init before it no longer counts. For a
        // `qb::string<32>` that is the whole unused tail, and gcc-14 rightly reports
        // `-Wmaybe-uninitialized` on a `uintptr_t` pulled straight out of it. Byte-wise access
        // through a volatile lvalue of narrow character type is the well-defined way to inspect
        // such storage, and scanning the padding is the POINT here: the shipped guard in
        // `SharedCoreCommunication::send` looks at the same bytes.
        std::uintptr_t word = 0;
        for (std::size_t b = 0; b < sizeof(word); ++b) {
            const auto byte = static_cast<const volatile unsigned char *>(base)[off + b];
            word |= static_cast<std::uintptr_t>(byte) << (b * 8u); // little-endian, matching memcpy
        }
        if (word >= lo && word < hi) {
            found = true;
            break;
        }
    }
    obj->~T();
    return found;
}

} // namespace

// Every payload type the framework sanctions for events must survive a raw byte relocation.
TEST(RelocatablePayload, SanctionedPayloadTypesHoldNoPointerIntoThemselves) {
    EXPECT_FALSE(is_self_referential<qb::string<32>>([] { return qb::string<32>(kShort); }))
        << "qb::string<N> is the sanctioned inline string for events precisely because it stores "
           "its characters with no pointer at all";
    EXPECT_FALSE(is_self_referential<std::vector<int>>([] { return std::vector<int>{1, 2, 3}; }));
    EXPECT_FALSE(is_self_referential<std::shared_ptr<std::string>>([] { return std::make_shared<std::string>(kShort); }));
    EXPECT_FALSE(is_self_referential<std::unique_ptr<int>>([] { return std::make_unique<int>(7); }));
}

// The trap, characterised rather than asserted: a SHORT std::string is self-referential on
// libstdc++ (its `_M_p` addresses its own `_M_local_buf`) and not on libc++ (which recomputes
// `data()` from `this`). Putting one in an event and pushing it CROSS-CORE therefore corrupts
// the heap on Linux while passing every macOS test — which is exactly why it went unnoticed.
// The answer is `qb::string<N>` or heap-owned data behind a pointer; never a by-value
// std::string. This test records the platform's answer instead of asserting one, so it stays
// green everywhere while keeping the fact visible in the test log.
TEST(RelocatablePayload, ShortStdStringSelfReferenceIsPlatformDependent) {
    const bool self_ref = is_self_referential<std::string>([] { return std::string(kShort); });
    RecordProperty("short_std_string_is_self_referential", self_ref ? "yes" : "no");
    std::printf("[relocation] short std::string is self-referential on this stdlib: %s\n", self_ref ? "YES (unsafe in an event)" : "no");
    // A LONG string is heap-backed on every implementation, hence always relocatable.
    EXPECT_FALSE(is_self_referential<std::string>([] { return std::string(512, 'L'); }))
        << "a heap-backed string must never be self-referential";
}

#ifndef NDEBUG
// --- The debug guard ---------------------------------------------------------------------------
// Debug builds refuse to relocate a self-referential event instead of silently corrupting the
// peer's heap. This is what restores visibility on macOS, where libc++ makes the underlying
// defect unobservable. Death-tested so the abort is exercised without killing this process.
namespace {

/// Substring of the guard's own `assert` expression (`SharedCoreCommunication::send`, `src/Main.cpp`).
/// `assert` stringises its argument onto **stderr**, which is exactly what `EXPECT_DEATH` matches;
/// the guard's companion `QB_LOG_CRIT` cannot serve here — it writes to stdout and compiles to a no-op
/// unless logging is enabled. Matching this text instead of `""` is the whole point of the death
/// test: `""` accepts a death from ANY cause, so it cannot tell the guard firing apart from an
/// unrelated crash on the same path. If the guard ever stops asserting, or stops saying why, these
/// tests fail loudly instead of passing on someone else's abort.
constexpr const char *kGuardDiagnostic = "not trivially relocatable";

/// Drive one whole `qb::Main` to completion on its own thread and report whether it finished
/// inside @p budget — same shape as `run()` above, so a wedged engine fails the test instead of
/// hanging the ctest slot.
[[nodiscard]] bool
run_engine(void (*body)(), std::chrono::seconds budget) {
    auto        done   = std::make_shared<std::promise<void>>();
    auto        future = done->get_future();
    std::thread worker([body, done] {
        body();
        done->set_value();
    });
    if (future.wait_for(budget) != std::future_status::ready) {
        ADD_FAILURE() << "engine deadline expired; stopping this test process before the still-running worker can contaminate later cases";
        std::fflush(nullptr);
        std::_Exit(EXIT_FAILURE);
    }
    worker.join(); // no thread of this case outlives it: a death test may fork next (Huly QB-1206)
    return true;
}

struct SelfRefEvent : public qb::Event {
    char  buf[32]{};
    char *cursor; ///< points INTO this object: exactly what memcpy relocation cannot preserve
    SelfRefEvent()
        : cursor(buf) {
        std::strcpy(buf, kShort);
    }
};

class SelfRefRecv final : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<SelfRefEvent>(*this);
        co_return true;
    }
    void
    on(SelfRefEvent const &) {
        kill();
    }
};

class SelfRefSend final : public qb::Actor {
    const qb::ActorId _to;

public:
    explicit SelfRefSend(qb::ActorId to)
        : _to(to) {}
    qb::io::async::task<bool>
    onInit() override {
        push<SelfRefEvent>(_to);
        kill();
        co_return true;
    }
};

void
push_self_referential_cross_core() {
    qb::Main main;
    auto     rcv = main.addActor<SelfRefRecv>(1);
    main.addActor<SelfRefSend>(0, rcv);
    main.start();
    main.join();
}

} // namespace

// The guard's positive control, and the only one that runs on EVERY platform: an explicit interior
// cursor is self-referential whatever the standard library does. Requiring the guard's own
// diagnostic — not merely a death — is what makes this a test of the guard rather than a test that
// something, somewhere, crashed.
TEST(RelocatablePayloadDeathTest, SelfReferentialEventIsRejectedCrossCoreInDebug) {
    if (std::thread::hardware_concurrency() < 2u)
        GTEST_SKIP() << "requires-multicore: the guard sits on the cross-core relocation path";
    // The statement starts a whole engine, so the child must re-exec rather than fork a process
    // that already holds core threads.
    ::testing::FLAGS_gtest_death_test_style = "threadsafe";
    qb::io::test::drain_log_writer_before_fork(); // a --gtest_repeat pass follows this binary's engines (Huly QB-1206)
    EXPECT_DEATH(push_self_referential_cross_core(), kGuardDiagnostic)
        << "the debug relocation guard did not reject an event holding a cursor into its own storage: "
           "either it no longer runs on the cross-core path, or it no longer reports why";
}

// The real-world shape: a by-value short std::string. Whether the guard must reject it depends on
// the standard library, so the two possible answers are BOTH asserted, one test each — it is
// rejected where it is genuinely self-referential (libstdc++, exactly where it used to corrupt the
// peer's heap in silence), and it is delivered untouched where it is not (libc++). Neither platform
// is left with nothing to check.
namespace {

struct StdStringEvent : public qb::Event {
    std::string text{kShort}; // <= 15 chars: lives in the SSO buffer
};

class StrRecv final : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<StdStringEvent>(*this);
        co_return true;
    }
    void
    on(StdStringEvent const &) {
        kill();
    }
};

class StrSend final : public qb::Actor {
    const qb::ActorId _to;

public:
    explicit StrSend(qb::ActorId to)
        : _to(to) {}
    qb::io::async::task<bool>
    onInit() override {
        push<StdStringEvent>(_to);
        kill();
        co_return true;
    }
};

void
push_short_std_string_cross_core() {
    qb::Main main;
    auto     rcv = main.addActor<StrRecv>(1);
    main.addActor<StrSend>(0, rcv);
    main.start();
    main.join();
}

} // namespace

TEST(RelocatablePayloadDeathTest, ShortStdStringEventIsRejectedWhereItIsUnsafe) {
    if (std::thread::hardware_concurrency() < 2u)
        GTEST_SKIP() << "requires-multicore: the guard sits on the cross-core relocation path";
    if (!is_self_referential<std::string>([] { return std::string(kShort); }))
        GTEST_SKIP() << "this stdlib's short std::string is not self-referential (libc++ recomputes "
                        "data() from this), so there is nothing for the guard to reject here. The guard "
                        "is still covered on this platform: SelfReferentialEventIsRejectedCrossCoreInDebug "
                        "proves it fires, and ShortStdStringEventCrossesCoresWithoutTrippingTheGuard "
                        "proves it does not false-positive on this very payload";

    ::testing::FLAGS_gtest_death_test_style = "threadsafe";
    qb::io::test::drain_log_writer_before_fork(); // a --gtest_repeat pass follows this binary's engines (Huly QB-1206)
    EXPECT_DEATH(push_short_std_string_cross_core(), kGuardDiagnostic)
        << "this stdlib's short std::string IS self-referential, so the guard must refuse to relocate "
           "it — otherwise the peer core frees a pointer that never came from the heap";
}

// The complement, for the platforms where the death test above has nothing to reject: on libc++ a
// short std::string really is trivially relocatable, so pushing one cross-core must complete
// normally. That makes this the guard's negative control for the real-world shape — it runs the
// exact event the death test would have used, and a guard that rejected it would abort this
// process. Deliberately NOT a death test: the expected outcome here is survival.
TEST(RelocatablePayload, ShortStdStringEventCrossesCoresWithoutTrippingTheGuard) {
    if (std::thread::hardware_concurrency() < 2u)
        GTEST_SKIP() << "requires-multicore: relocation only happens on the cross-core path";
    if (is_self_referential<std::string>([] { return std::string(kShort); }))
        GTEST_SKIP() << "this stdlib's short std::string is self-referential, so the guard is SUPPOSED "
                        "to reject it — see ShortStdStringEventIsRejectedWhereItIsUnsafe";

    EXPECT_TRUE(run_engine(&push_short_std_string_cross_core, std::chrono::seconds(30)))
        << "the engine never finished: a short std::string event did not complete its cross-core hop";
}

// --- The guard's OTHER precondition: deterministic bucket bytes ---------------------------------
//
// The guard scans the whole bucket range, because that is what gets memcpy'd. But a payload does
// not write that whole range: a heap-backed `std::string` on libstdc++ leaves the tail of its
// inline SSO buffer untouched, the last member leaves tail padding behind it, and an
// `allocated_push` tail is uninitialised by construction. Those bytes come out of an outbound pipe
// that is rewound and reused event after event, over heap memory the allocator recycles — so they
// hold stale values, and a stale value that happens to address the event's own 64 bytes makes the
// guard abort on a payload that is perfectly relocatable.
//
// That is not hypothetical: `qb-core-test-system-shutdown-saturation` aborted 2/30 on Linux
// (Debug, no sanitizer, libstdc++) with the offending word at offset 40 — the dead tail of a
// string's SSO buffer — and at offset 56 — tail padding after the last member — on a 64-byte event
// whose live members end at 52, while the payload's only pointer correctly addressed the heap.
// `qb::detail::prepare_event_storage` closes it by zeroing the range before the payload runs.
//
// This test pins that, deterministically and without relying on the race: poison a pipe slot with
// a fully-written event, let the flush rewind the pipe, then push a padded event into the SAME
// slot and require its dead bytes to read zero rather than the poison. The address equality is
// asserted, not assumed — without it the test could pass on a fresh, already-zero slot and prove
// nothing.
namespace {

/// One header followed by a reserved tail: the sender poisons the WHOLE allocated range.
/// Separate filler events would leave an unpoisoned routing header at each bucket boundary.
/// All-`0xAB` is not a mappable address; the event remains trivially destructible.
struct FillerEvent : public qb::Event {
    [[nodiscard]] bool
    has_poisoned_tail(std::size_t bytes_reserved) const {
        const auto *bytes = reinterpret_cast<const std::uint8_t *>(this);
        for (std::size_t i = qb::detail::event_wire::occupied_header_bytes; i < bytes_reserved; ++i)
            if (bytes[i] != 0xAB)
                return false;
        return true;
    }
};
static_assert(qb::detail::event_wire::occupied_header_bytes < QB_LOCKFREE_EVENT_BUCKET_BYTES);
static_assert(sizeof(FillerEvent) == QB_LOCKFREE_EVENT_BUCKET_BYTES, "FillerEvent must occupy exactly one poisoned bucket on every ABI");

/// The shape of a real payload: live members that stop short of the end of the bucket. The string
/// is long, so it is heap-backed on every stdlib (never self-referential) and, on libstdc++, leaves
/// the tail of its inline SSO buffer dead; `seq` then leaves tail padding behind it.
struct PaddedEvent : public qb::Event {
    std::string   text;
    std::uint32_t seq; ///< last member — everything after it is tail padding
    explicit PaddedEvent(std::uint32_t s)
        : text(48, 'p')
        , seq(s) {}
};
static_assert(sizeof(PaddedEvent) >= sizeof(FillerEvent));
static_assert(sizeof(PaddedEvent) % QB_LOCKFREE_EVENT_BUCKET_BYTES == 0,
              "the reserved poison must cover exactly PaddedEvent's whole bucket footprint");

std::atomic<const void *> g_poisoned_slot{nullptr};
std::atomic<std::size_t>  g_poisoned_bytes{0};
std::atomic<bool>         g_poison_written{false};
std::atomic<const void *> g_padded_slot{nullptr};
std::atomic<std::size_t>  g_tail_begin{0};
std::atomic<std::size_t>  g_tail_end{0};
std::atomic<int>          g_tail_nonzero{-1};

class SlotRecv final : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<FillerEvent>(*this);
        registerEvent<PaddedEvent>(*this);
        co_return true;
    }
    void
    on(FillerEvent const &) {}
    void
    on(PaddedEvent const &) {
        kill();
    }
};

class SlotSend final
    : public qb::Actor
    , public qb::ICallback {
    const qb::ActorId _to;
    int               _turn = 0;

public:
    explicit SlotSend(qb::ActorId to)
        : _to(to) {}

    qb::io::async::task<bool>
    onInit() override {
        registerCallback(*this);
        // Poison the slot. This core's outbound pipe to `_to`'s core carries nothing else, so the
        // next event queued after the flush lands on exactly these bytes.
        auto       pipe           = getPipe(_to);
        auto      &first          = pipe.allocated_push<FillerEvent>(sizeof(PaddedEvent) - sizeof(FillerEvent));
        const auto bytes_reserved = first.getSize();
        auto      *bytes          = reinterpret_cast<std::uint8_t *>(&first);
        std::memset(bytes + qb::detail::event_wire::occupied_header_bytes, 0xAB,
                    bytes_reserved - qb::detail::event_wire::occupied_header_bytes);
        g_poisoned_slot.store(&first, std::memory_order_relaxed);
        g_poisoned_bytes.store(bytes_reserved, std::memory_order_relaxed);
        g_poison_written.store(first.has_poisoned_tail(bytes_reserved), std::memory_order_relaxed);
        co_return true;
    }

    void
    on(qb::LoopEvent const &) final {
        // __flush_all__ consumes the published range; the emptied standard segment is rewound.
        // By the third callback the poison is on the wire and the pipe cursor is back at 0.
        if (_turn++ < 2)
            return;

        auto       &ev   = getPipe(_to).push<PaddedEvent>(7u);
        const auto *base = reinterpret_cast<const std::uint8_t *>(&ev);
        const auto  from = static_cast<std::size_t>(reinterpret_cast<const std::uint8_t *>(&ev.seq) - base) + sizeof(ev.seq);

        int nonzero = 0;
        for (std::size_t i = from; i < sizeof(PaddedEvent); ++i)
            nonzero += (base[i] != 0u);

        g_padded_slot.store(base, std::memory_order_relaxed);
        g_tail_begin.store(from, std::memory_order_relaxed);
        g_tail_end.store(sizeof(PaddedEvent), std::memory_order_relaxed);
        g_tail_nonzero.store(nonzero, std::memory_order_relaxed);

        unregisterCallback();
        kill();
    }
};

void
run_prepared_storage_probe() {
    g_poisoned_slot  = nullptr;
    g_poisoned_bytes = 0;
    g_poison_written = false;
    g_padded_slot    = nullptr;
    g_tail_begin = g_tail_end = 0;
    g_tail_nonzero            = -1;
    qb::Main main;
    auto     rcv = main.addActor<SlotRecv>(1);
    main.addActor<SlotSend>(0, rcv);
    main.start();
    main.join();
}

} // namespace

TEST(RelocatablePayload, EventStorageIsPreparedSoDeadBytesCannotTripTheGuard) {
    if (std::thread::hardware_concurrency() < 2u)
        GTEST_SKIP() << "requires-multicore: the outbound pipe only exists on the cross-core path";

    ASSERT_TRUE(run_engine(&run_prepared_storage_probe, std::chrono::seconds(30)))
        << "the engine never finished: the prepared-storage probe did not complete its hop";

    ASSERT_NE(g_padded_slot.load(), nullptr) << "the probe never queued its padded event";
    // Non-vacuity: these bytes must be the ones the filler wrote, otherwise finding them zero says
    // nothing about the prepare step.
    ASSERT_EQ(g_poisoned_slot.load(), g_padded_slot.load())
        << "the padded event did not land in the slot the filler poisoned, so this test would prove "
           "nothing — something else queued into this core's outbound pipe";
    ASSERT_TRUE(g_poison_written.load()) << "the filler did not actually write 0xAB into every dead byte";
    ASSERT_GT(g_tail_end.load(), g_tail_begin.load())
        << "PaddedEvent has no tail padding on this ABI, so there is no dead region left to check";
    const auto tail_begin = g_tail_begin.load();
    const auto tail_end   = g_tail_end.load();
    ASSERT_EQ(g_poisoned_bytes.load(), sizeof(PaddedEvent)) << "the filler did not reserve exactly the padded event's footprint";
    ASSERT_GE(tail_begin, qb::detail::event_wire::occupied_header_bytes) << "PaddedEvent's dead tail overlaps the protected routing header";
    ASSERT_EQ(tail_end, g_poisoned_bytes.load()) << "the checked tail must extend to the end of the wholly poisoned reservation";

    EXPECT_EQ(g_tail_nonzero.load(), 0) << g_tail_nonzero.load() << " of the " << (g_tail_end.load() - g_tail_begin.load())
                                        << " tail-padding bytes at [" << g_tail_begin.load() << ',' << g_tail_end.load()
                                        << ") still carry the previous event's contents. qb::detail::prepare_event_storage did not run "
                                           "on this path, so SharedCoreCommunication::send's guard is scanning stale bytes and will "
                                           "abort intermittently on payloads that are perfectly relocatable";
}
#endif // !NDEBUG

// A type-level backstop for the ONE sanctioned type that carries its text inline. Trivial
// copyability is strictly STRONGER than relocation needs — std::vector is safely relocatable and is
// not trivially copyable — so this says nothing about the other sanctioned payloads; it only pins
// that qb::string<N> never grows a member that would make a raw byte copy unsound.
TEST(RelocatablePayload, QbStringStaysTriviallyCopyable) {
    EXPECT_TRUE(std::is_trivially_copyable_v<qb::string<32>>)
        << "qb::string<N> must stay memcpy-safe; it is the sanctioned inline string for events";
}
