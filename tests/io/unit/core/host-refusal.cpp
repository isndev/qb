/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 * Licensed under the Apache License, Version 2.0 (the "License").
 */

/**
 * @file unit/core/host-refusal.cpp
 * @brief What `qb/system/cpu.h` reads of the machine, and a line of `qb::io::cout` or `qb::io::cerr`, with each of their
 *        allocations refused in turn (Huly QB-1306).
 *
 * A topology or a limit read from a prefix of its file would be a wrong answer: the caller has `std::bad_alloc`, and the
 * same call answers right once memory is back. A line that could not be copied whole leaves `[cut]`, and the next one is whole.
 * A `qb::format_message()` is whole or throws (Huly QB-1415).
 */

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <new>
#include <string>
#include <thread>
#include <type_traits>
#include <gtest/gtest.h>
#include <qb/io.h>
#include <qb/system/cpu.h>
#include <qb/utility/compat.h>
#include "qb_test_global_allocation.h"

namespace host_refusal_test {

thread_local int countdown;
thread_local int denied;

struct arm {
    explicit arm(int nth) {
        countdown = nth;
        denied    = 0;
    }
    ~arm() {
        countdown = 0;
    }
};
} // namespace host_refusal_test

bool
qb::test::global_allocation::admit([[maybe_unused]] std::size_t size) noexcept {
    using namespace host_refusal_test;
#if defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL > 0
    if (size <= sizeof(std::_Container_proxy))
        return true;
#endif
    if (!countdown || (countdown > 0 && --countdown))
        return true;
    ++denied;
    return false;
}

namespace host_refusal_test {
using namespace std::chrono_literals;

class HostRefusal : public ::testing::Test {
    std::promise<void> finished;
    std::thread        watchdog{[this] {
        if (finished.get_future().wait_for(60s) != std::future_status::ready)
            std::_Exit(EXIT_FAILURE);
    }};

protected:
    ~HostRefusal() override {
        finished.set_value();
        watchdog.join();
    }
};

template <typename Run>
void
sweep(Run run) {
    for (int nth = 1; nth <= 256; ++nth) {
        SCOPED_TRACE(nth);
        if (!run(nth)) {
            EXPECT_GT(nth, 1) << "nothing was refused: nothing was tested";
            return;
        }
    }
    FAIL() << "no successful control";
}

template <typename Writer>
void
check_line() {
    const std::string text(4096, 'z');
    sweep([&](int nth) {
        if constexpr (std::is_same_v<Writer, qb::io::cout>)
            testing::internal::CaptureStdout();
        else
            testing::internal::CaptureStderr();
        {
            Writer line;
            line << "line " << text << '\n';
            denied    = 0;
            countdown = nth;
        }
        countdown      = 0;
        const bool hit = denied != 0;
        Writer() << "again " << text << '\n';
        const auto output =
            std::is_same_v<Writer, qb::io::cout> ? testing::internal::GetCapturedStdout() : testing::internal::GetCapturedStderr();
        EXPECT_EQ(output, (hit ? "[cut]\n" : "line " + text + "\n") + "again " + text + "\n");
        return hit;
    });
}

TEST_F(HostRefusal, FinalLineCopyLeavesAMarkerOnRefusal) {
    check_line<qb::io::cout>();
    check_line<qb::io::cerr>();
}

TEST_F(HostRefusal, AFormattedMessageIsWholeOrThrows) {
    const std::string prefix(600, 'p'), value(4096, 'v'), whole = prefix + value; // each grows the text
    sweep([&](int nth) {
        std::string text;
        bool        threw = false, hit = false;
        {
            const arm armed(nth);
            try {
                text = qb::format_message(prefix, value);
            } catch (std::bad_alloc const &) {
                threw = true;
            }
            hit = denied != 0;
        }
        EXPECT_TRUE(threw || text == whole) << "a text of " << text.size() << " octets for " << whole.size() << ", and nothing said";
        return hit;
    });
}

namespace fs = std::filesystem;
struct Tree {
    fs::path root = fs::temp_directory_path() / ("qb-refusal-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Tree() {
        fs::create_directory(root);
    }
    ~Tree() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

template <typename F>
void
read_complete(F read) {
    sweep([&](int nth) {
        int  answer = -1;
        bool threw  = false;
        try {
            arm fail(nth);
            answer = static_cast<int>(read());
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        bool hit = denied != 0;
        EXPECT_EQ(threw, hit);
        if (threw)
            answer = static_cast<int>(read());
        EXPECT_EQ(answer, 2);
        return hit;
    });
}

#ifdef _WIN32
TEST_F(HostRefusal, DirectoryEntryAllocationFailureReachesTheCaller) {
    Tree       tree;
    const auto root  = tree.root.string();
    auto       count = [&] {
        unsigned failures = 0;
        sweep([&](int nth) {
            bool threw = false;
            try {
                arm fail(nth);
                (void) qb::detail::linux_physical_cores(root);
            } catch (std::bad_alloc const &) {
                threw = true;
            }
            EXPECT_EQ(threw, denied != 0);
            failures += threw;
            return threw;
        });
        return failures;
    };
    const auto empty = count();
    // An entry that is no CPU: its name is read all the same.
    fs::create_directory(tree.root / std::string(120, 'x'));
    EXPECT_GT(count(), empty);
}
#endif

TEST_F(HostRefusal, TopologyAndMembershipNeverReadAPrefix) {
    Tree       tree;
    const auto root = tree.root.string();
    for (int cpu : {0, 1}) {
        auto dir = tree.root / ("cpu" + std::to_string(cpu)) / "topology";
        fs::create_directories(dir);
        std::ofstream(dir / "core_cpus_list") << std::string(200, '1') << cpu;
    }
    read_complete([&] { return qb::detail::linux_physical_cores(root); });
    std::ofstream(tree.root / "online") << std::string(180, ' ') << "0-1";
    read_complete([&] { return qb::detail::linux_physical_cores(root); });
    auto group = std::string(90, 'q');
    fs::create_directory(tree.root / group);
    std::ofstream(tree.root / group / "cpu.max") << "150000 100000" << std::string(150, ' ');
    std::ofstream(tree.root / "membership") << "0::/" << group;
    const auto membership = (tree.root / "membership").string();
    read_complete([&] { return qb::detail::cgroup_cpu_limit(membership, root); });
}

} // namespace host_refusal_test
