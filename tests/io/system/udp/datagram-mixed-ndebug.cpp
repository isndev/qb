/**
 * @file qb/tests/io/system/udp/datagram-mixed-ndebug.cpp
 * @brief A datagram builder is checked against its OWN pass or not at all, in a program whose translation units
 *        disagree on NDEBUG (Huly QB-1284, round 16, m2; registered as a test by round 17).
 *
 * The builder's debug check keeps, outside the builder, the loop pass each builder began in, and asserts at each
 * operand that no pass ran since. Its constructor, its `operator<<` and its destructor are weak symbols: in a program
 * that mixes NDEBUG -- a Release library and a Debug application, which qb supports -- the linker keeps ONE copy of
 * each, and a builder may be made by a Release constructor (which keeps nothing), fed by a Debug `operator<<` (which
 * checks) and ended by a Release destructor (which forgets nothing). Round 15 read such a builder against the entry a
 * Debug-made builder had left at its address: a correct program stopped. Since round 16 a builder carries a MARK that
 * only a checking constructor sets, and the check reads the table for a marked builder alone.
 *
 * This binary IS such a program: `mixed-ndebug/debug-unit.cpp` is compiled without NDEBUG and
 * `mixed-ndebug/release-unit.cpp` with it, whatever the build tree's mode -- each says it in its own source, before
 * its first header. The witness is review 14's sequence, each step made by the unit named:
 *   the Debug unit makes a builder at an address; the Release unit ends it -- its entry stays, stale;
 *   a pass of the loop;
 *   the Release unit makes a builder at the SAME address; the Debug unit feeds it -- and must not stop the program.
 *
 * Whether a toolchain GIVES that program is not a given: the Release unit's constructor and destructor must be its
 * own -- inlined, since an out-of-line call goes to the first definition the linker met --, and the Debug unit's
 * members must be the checking ones. Three probes read it, each in a child process, before the witness is trusted:
 *   (1) a builder the Debug unit makes and feeds across a pass STOPS the program: its members check;
 *   (2) a builder the Release unit makes at a fresh address, fed by the Debug unit across a pass, does NOT: the
 *       Release unit's constructor marked nothing;
 *   (3) after sixteen builders the Debug unit made and the Release unit ended, a seventeenth the Debug unit makes and
 *       feeds across a pass is NOT stopped: the sixteen entries are still there -- the Release unit's destructor
 *       forgot nothing --, the table is full, and a builder it cannot keep is not checked.
 * When a probe reads otherwise the test SKIPS and says which: it never passes for a program that is not the one it
 * names -- nor for CTest, which counts a binary that skipped (exit code 0) as passed: the first words of each skip
 * below are this test's SKIP_REGULAR_EXPRESSION (tests/io/system/CMakeLists.txt), and the suite's log says Skipped.
 * (Mutant U195, the mark ignored: the witness stops, where the probes still read the shape.)
 *
 * A probe READS only two things (round 18; review 16, d2): its child was stopped BY THE BUILDER'S CHECK -- it wrote the
 * check's own words, which the death matcher keeps --, or it ran to the end. A child that ends any other way -- a
 * crash, another assert, an exception, a setup that failed -- is a FAILURE of this test, never a reading of the
 * toolchain: CTest's SKIP_REGULAR_EXPRESSION outranks the exit code, so no skip is said once anything failed (round 17
 * took any death for the check's, and said its skip behind a probe that had failed: a failure read as Skipped). And a
 * skip says what was read, nothing of why the toolchain gave it: the three shapes above say that.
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

#include <cstdio>
#include <cstdlib>
#include <ostream>
#include <string>
#include <string_view>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/system/sys__socket.h>
#include <qb/io/transport/udp.h>

#include "../../shared/log_writer_drain.h"
#include "mixed-ndebug/mixed-ndebug.h"

namespace datagram_mixed_ndebug_test {

/// A write-only object started on the IPv4 loopback, its destination a receiver of its own, handed to `body(writer)`;
/// the thread's loop cleared after. False when the sockets could not be set up.
template <typename Body>
[[nodiscard]] bool
with_a_writer(Body &&body) {
    bool ran = false;
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        Writer                 writer;
        if (peer.transport().init() && peer.transport().bind_v4(0, "127.0.0.1") == 0 && writer.transport().init()) {
            writer.start();
            writer.setDestination(qb::io::endpoint().as_in("127.0.0.1", peer.transport().local_endpoint().port()));
            body(writer);
            ran = true;
        }
    }
    qb::io::async::listener::current.clear();
    return ran;
}

/// One pass of the loop, and that it WAS one: the check is keyed on the loop's iteration count.
[[nodiscard]] bool
a_pass_ran() {
    const unsigned int before = qb::io::async::listener::current.loop().iteration();
    qb::io::async::run(EVRUN_NOWAIT);
    return qb::io::async::listener::current.loop().iteration() != before;
}

/// The exit code of a child that ran its sequence to the end: told from a stop by the check (an abort) and from a
/// setup that failed.
constexpr int kRanToTheEnd = 0, kSetupFailed = 2;

/// Ends the child process as `code`, nothing else run: no static destructor, no atexit.
[[noreturn]] void
leave(int code) {
    std::fflush(nullptr);
    std::_Exit(code);
}

/// Probe 1: a builder the Debug unit makes, held across a pass, and fed by the Debug unit -- what the check stops.
[[noreturn]] void
a_debug_made_builder_fed_across_a_pass() {
    static slot_t slot;
    bool          passed = false;
    const bool    ran    = with_a_writer([&](Writer &writer) {
        auto *builder = debug_unit_makes(writer, slot);
        passed        = a_pass_ran();
        if (passed)
            debug_unit_feeds(*builder, "x"); // stops here, when its members check
        release_unit_ends(*builder);
    });
    leave(ran && passed ? kRanToTheEnd : kSetupFailed);
}

/// Probe 2: a builder the RELEASE unit makes at a fresh address, held across a pass, and fed by the Debug unit -- not
/// stopped when the Release unit's constructor is its own: it kept nothing and marked nothing.
[[noreturn]] void
a_release_made_builder_fed_across_a_pass() {
    static slot_t slot;
    bool          passed = false;
    const bool    ran    = with_a_writer([&](Writer &writer) {
        auto *builder = release_unit_makes(writer, slot);
        passed        = a_pass_ran();
        if (passed)
            debug_unit_feeds(*builder, "x");
        release_unit_ends(*builder);
    });
    leave(ran && passed ? kRanToTheEnd : kSetupFailed);
}

/// Probe 3: sixteen builders the Debug unit makes, each at an address of its own, and the Release unit ends; then a
/// seventeenth the Debug unit makes, holds across a pass and feeds. Not stopped when the Release unit's destructor is
/// its own: the sixteen entries are still in the table, which is full, and the seventeenth is not kept.
[[noreturn]] void
a_debug_made_builder_after_sixteen_the_release_unit_ended() {
    static slot_t slots[17];
    bool          passed = false;
    const bool    ran    = with_a_writer([&](Writer &writer) {
        for (int i = 0; i < 16; ++i)
            release_unit_ends(*debug_unit_makes(writer, slots[i]));
        auto *builder = debug_unit_makes(writer, slots[16]);
        passed        = a_pass_ran();
        if (passed)
            debug_unit_feeds(*builder, "x");
        release_unit_ends(*builder);
    });
    leave(ran && passed ? kRanToTheEnd : kSetupFailed);
}

/// The witness: a CORRECT program -- every builder is fed in the pass it began in.
[[noreturn]] void
a_release_made_builder_where_a_debug_made_one_was_ended_by_the_release_unit() {
    static slot_t slot;
    bool          passed = false;
    const bool    ran    = with_a_writer([&](Writer &writer) {
        release_unit_ends(*debug_unit_makes(writer, slot)); // its entry stays: the Release destructor forgets nothing
        passed = a_pass_ran();                              // a pass BETWEEN the two builders
        if (!passed)
            return;
        auto *builder = release_unit_makes(writer, slot); // the same address: nothing kept, nothing dropped
        debug_unit_feeds(*builder, "c");                  // checked against ITS pass or not at all: never the stale entry's
        release_unit_ends(*builder);
    });
    leave(ran && passed ? kRanToTheEnd : kSetupFailed);
}

/// What the builder's check prints when it stops a program: words of its assert (qb/io/async/io.h, `ran_no_pass()`),
/// which glibc, Apple's libc and the MSVC runtime all print with the expression.
constexpr std::string_view kTheChecksWords = "held across a pass of its loop";

/// What a probe's child did: how it ended -- 'r' it ran to the end, 'f' its setup failed, 's' something stopped it --
/// and what it wrote on its standard error.
struct probe {
    char        ended = '?';
    std::string said;
};

/// What a child's exit status was. A predicate for EXPECT_EXIT that accepts every status and keeps what it read.
struct outcome {
    probe *into;
    bool
    operator()(int status) const {
        into->ended = ::testing::ExitedWithCode(kRanToTheEnd)(status) ? 'r' : ::testing::ExitedWithCode(kSetupFailed)(status) ? 'f' : 's';
        return true;
    }
};

/// What a child wrote on its standard error, KEPT: a matcher for EXPECT_EXIT that accepts every text, so that the test
/// reads the words itself (round 18; review 16, d2: the matcher was "", and any death read as the check's).
class keeps_what_the_child_said : public ::testing::MatcherInterface<const std::string &> {
    probe *_into;

public:
    explicit keeps_what_the_child_said(probe *into) noexcept
        : _into(into) {}
    bool
    MatchAndExplain(const std::string &said, ::testing::MatchResultListener *) const override {
        _into->said = said;
        return true;
    }
    void
    DescribeTo(std::ostream *os) const override {
        *os << "is whatever the child wrote (kept for the test to read)";
    }
};

[[nodiscard]] ::testing::Matcher<const std::string &>
what_it_said(probe *into) {
    return ::testing::MakeMatcher(new keeps_what_the_child_said(into));
}

/// How a probe is judged: 's' its child was stopped BY THE BUILDER'S CHECK -- stopped, and the check's words are in
/// what it wrote --, 'r' it ran to the end, '!' anything else: its setup failed, or something that is not the check
/// stopped it (a crash, another assert, an exception gtest caught): no reading of the toolchain, a failure of the test.
[[nodiscard]] char
judged(probe const &read) {
    if (read.ended == 'r')
        return 'r';
    return read.ended == 's' && read.said.find(kTheChecksWords) != std::string::npos ? 's' : '!';
}

} // namespace datagram_mixed_ndebug_test

using namespace datagram_mixed_ndebug_test;

// m2 (round 16), held by a lane since round 17: in a program whose units disagree on NDEBUG, a builder a Release
// constructor made where a Debug-made one left its entry is not read against that entry -- a correct program is not
// stopped (red on round 15, wherever the probes read the shape; mutant U195, the mark ignored).
TEST(UdpDatagramMixedNdebugDeathTest, ABuilderIsCheckedAgainstItsOwnPassOrNotAtAllWhateverUnitMadeIt) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    qb::io::test::drain_log_writer_before_fork();
    ASSERT_FALSE(debug_unit_has_ndebug());
    ASSERT_TRUE(release_unit_has_ndebug());
    // The judgement first, on what a child may have written: only the check's own words make a stop the check's
    // (mutant U214, a stop that is the check's whatever was written: these lines, in every lane).
    ASSERT_EQ(judged(
                  {'s', "io.h:724: Assertion `loop_iteration() == kept.at[i].pass && \"a datagram publish expression was held across "
                        "a pass of its loop: a co_await, or a nested run(), in it\"' failed."}),
              's');
    ASSERT_EQ(judged({'s', "Segmentation fault"}), '!');
    ASSERT_EQ(judged({'s', ""}), '!');
    ASSERT_EQ(judged({'f', ""}), '!');
    ASSERT_EQ(judged({'r', ""}), 'r');
    // The probes: what this toolchain made of the two units. Each child ends by itself, whatever it read.
    probe first, second, third;
    EXPECT_EXIT(a_debug_made_builder_fed_across_a_pass(), outcome{&first}, what_it_said(&first));
    EXPECT_EXIT(a_release_made_builder_fed_across_a_pass(), outcome{&second}, what_it_said(&second));
    EXPECT_EXIT(a_debug_made_builder_after_sixteen_the_release_unit_ended(), outcome{&third}, what_it_said(&third));
    // A child of a death test runs this body again up to its own statement, the others skipped: it reads nothing above.
    if (!::testing::internal::InDeathTestChild()) {
        const char checks = judged(first), release_made = judged(second), release_ended = judged(third);
        EXPECT_NE(checks, '!') << "the first probe's child read nothing: it ended as '" << first.ended << "' and wrote: " << first.said;
        EXPECT_NE(release_made, '!') << "the second probe's child read nothing: it ended as '" << second.ended
                                     << "' and wrote: " << second.said;
        EXPECT_NE(release_ended, '!') << "the third probe's child read nothing: it ended as '" << third.ended << "' and wrote: " << third.said;
        // A probe that failed, however it failed, is a FAILURE of this test: no skip is said behind it -- CTest reads a
        // skip's words before the exit code, and would report the failure as Skipped (review 16, d2; mutant U213).
        if (::testing::Test::HasFailure())
            return;
        ::testing::Test::RecordProperty("debug_unit_checks", std::string(1, checks));
        ::testing::Test::RecordProperty("release_unit_constructor_is_its_own", std::string(1, release_made));
        ::testing::Test::RecordProperty("release_unit_destructor_is_its_own", std::string(1, release_ended));
        if (checks != 's') {
            GTEST_SKIP() << "NOT THE PROGRAM THIS TEST NAMES: a builder the unit compiled without NDEBUG made, held across a pass and "
                            "fed by that unit, was not stopped by the builder's check";
        }
        if (release_made != 'r') {
            GTEST_SKIP() << "NOT THE PROGRAM THIS TEST NAMES: a builder the unit compiled with NDEBUG made, held across a pass and fed "
                            "by the other unit, was stopped by the builder's check";
        }
        if (release_ended != 'r') {
            GTEST_SKIP() << "NOT THE PROGRAM THIS TEST NAMES: after sixteen builders the unit compiled with NDEBUG ended, a "
                            "seventeenth the other unit made, held across a pass and fed, was stopped by the builder's check";
        }
    }
    EXPECT_EXIT(a_release_made_builder_where_a_debug_made_one_was_ended_by_the_release_unit(), ::testing::ExitedWithCode(kRanToTheEnd), "")
        << "a correct program whose units disagree on NDEBUG was stopped: a builder a Release constructor made was read against "
           "the pass of the builder a Debug constructor had made at its address";
}
