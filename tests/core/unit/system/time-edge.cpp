/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/system/time-edge.cpp
 * @brief Adversarial edge-case + bug-hunting coverage for the qb canonical time
 *        vocabulary (`qb/system/time.h`).
 *
 * Companion to unit/system/time.cpp. Where that file pins the happy path and a
 * handful of known anchors, this file deliberately hunts the under-covered seams
 * and the off-by-one / overflow / sign-handling corners with an INDEPENDENT
 * oracle (std::chrono::year_month_day, hand calculation, ISO/RFC format facts) —
 * it never echoes back whatever the code currently prints. Every expectation is
 * the value the oracle says is correct.
 *
 * Coverage targets (previously unhit lines in time.h):
 *   - unix_seconds/millis/micros/nanos and wall_from_unix_* on NEGATIVE instants
 *     (truncation toward zero), against the FLOOR of the calendar labels
 *     (format_utc, date::from_wall_time; Huly QB-284).
 *   - the wall_from_unix_millis / wall_from_unix_nanos builders (only seconds was hit).
 *   - safe_gmtime / safe_timegm at the proleptic min/max and far-negative years,
 *     leap-day-vs-non-leap (1900/2000/2400), end-of-year tm_yday.
 *   - format_date for year 0, negative years (BCE), and 5-digit years.
 *   - parse_date with a negative / BCE year field.
 *   - format_time_of_day for the 24:00:00 boundary and sub-second (1-digit) fraction.
 *   - parse_time_of_day decimal fraction + the <3-field reject branch.
 *   - format_utc_offset for the +HH (>=10h), the sub-minute-dropped, and the
 *     negative-magnitude paths and the int32 extremes; parse_utc_offset for "z",
 *     malformed, +HH:MM:SS, the range-unvalidated forms and a total outside int32
 *     (Huly QB-285).
 *   - calendar_interval folding with NEGATIVE months/days/micros and the
 *     12-month-year vs residual-month split (truncation toward zero on % and /).
 *   - the date / time_of_day / time_of_day_tz value types at their boundaries.
 *   - a date past what the wall clock holds (WallClockEnds; Huly QB-1284): never another date, at each end, in each unit.
 *
 * BUG-HUNTING MANDATE: cases marked `BUG-EXPOSING` below assert the
 * oracle-correct value even when the current implementation is believed wrong, so
 * a failure flags the defect rather than masking it.
 */

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <initializer_list>
#include <limits>
#include <optional>
#include <ratio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <qb/system/time.h>

using namespace std::chrono_literals;

namespace {

// ---------------------------------------------------------------------------
// Unix-epoch scalar extraction on NEGATIVE instants (truncation toward zero; the
// calendar labels floor instead -- FormatUtcEdge, DateEdge). The happy-path test
// only exercises a positive wall_now(); the truncation direction on a sub-second
// negative instant is the interesting corner.
// ---------------------------------------------------------------------------

TEST(UnixScalarsEdge, NegativeInstantTruncationDirection) {
    // -1 whole second is exactly representable: every scalar is the same -1 * unit.
    auto w = qb::wall_from_unix_seconds(-1);
    EXPECT_EQ(qb::unix_seconds(w), -1);
    EXPECT_EQ(qb::unix_millis(w), -1000);
    EXPECT_EQ(qb::unix_micros(w), -1'000'000);
    EXPECT_EQ(qb::unix_nanos(w), -1'000'000'000);

    // A sub-second NEGATIVE instant: -500ms. duration_cast TRUNCATES TOWARD ZERO
    // (it is not a floor), so whole-second extraction of -500ms is 0, not -1.
    // This pins the documented chrono semantics so a future "floor" refactor is a
    // conscious choice, not a silent shift.
    auto half = qb::wall_from_unix_millis(-500);
    EXPECT_EQ(qb::unix_millis(half), -500);
    EXPECT_EQ(qb::unix_seconds(half), 0) << "duration_cast truncates toward zero, not floor";
    EXPECT_EQ(qb::unix_micros(half), -500'000);

    // -1500ms -> -1s when cast to whole seconds (trunc toward zero of -1.5).
    auto onehalf = qb::wall_from_unix_millis(-1500);
    EXPECT_EQ(qb::unix_seconds(onehalf), -1);
    EXPECT_EQ(qb::unix_millis(onehalf), -1500);
}

TEST(UnixScalarsEdge, MillisAndNanosBuildersRoundTrip) {
    // wall_from_unix_millis / wall_from_unix_nanos were never exercised by the
    // happy-path file. Round-trip a known positive and a known negative.
    auto a = qb::wall_from_unix_millis(1'673'785'845'123LL);
    EXPECT_EQ(qb::unix_millis(a), 1'673'785'845'123LL);
    EXPECT_EQ(qb::unix_seconds(a), 1'673'785'845LL);

    // wall_from_unix_nanos truncates to the system_clock tick (microseconds on
    // libc++) via duration_cast, so a sub-microsecond nanos count does NOT survive
    // a nanos round-trip. Assert at microsecond granularity to stay
    // precision-independent: -987'654'321ns -> -987'654us exactly (trunc toward zero).
    auto b = qb::wall_from_unix_nanos(-987'654'321LL);
    EXPECT_EQ(qb::unix_micros(b), -987'654LL);
    // A whole-microsecond nanos count DOES round-trip losslessly through nanos.
    auto bw = qb::wall_from_unix_nanos(-987'654'000LL);
    EXPECT_EQ(qb::unix_nanos(bw), -987'654'000LL);

    // 1ns past a whole second floors to the whole second at microsecond resolution.
    auto c = qb::wall_from_unix_nanos(1'000'000'001LL); // 1.000000001 s
    EXPECT_EQ(qb::unix_micros(c), 1'000'000LL);
}

// ---------------------------------------------------------------------------
// The ends of the wall clock (Huly QB-1284). Its tick is the C++ library's -- a nanosecond, a microsecond, 100 ns -- so where
// they lie depends on the platform: every limit below is computed from the clock, and no case names one.
// ---------------------------------------------------------------------------

constexpr std::int64_t int64_min = std::numeric_limits<std::int64_t>::min();
constexpr std::int64_t int64_max = std::numeric_limits<std::int64_t>::max();

/// The last count of `Unit` the clock holds, on each side.
template <typename Unit>
constexpr std::int64_t last_of = std::chrono::duration_cast<Unit>(qb::wall_time::max().time_since_epoch()).count();
template <typename Unit>
constexpr std::int64_t first_of = std::chrono::duration_cast<Unit>(qb::wall_time::min().time_since_epoch()).count();

template <typename Unit, typename Build, typename Read>
void
each_end_of(Build &&build, Read &&read) {
    constexpr std::int64_t last = last_of<Unit>, first = first_of<Unit>;
    for (const std::int64_t held : {last, last - 1, first, first + 1, std::int64_t{0}, std::int64_t{-1}})
        EXPECT_EQ(build(held).time_since_epoch(), Unit{held}); // the instant itself, not the end next to it
    EXPECT_EQ(read(build(last)), last);
    EXPECT_EQ(read(build(first)), first);
    for (const std::int64_t past : {last + 1, last + 2, int64_max - 1, int64_max})
        EXPECT_EQ(build(past), qb::wall_time::max()) << past;
    for (const std::int64_t past : {first - 1, first - 2, int64_min + 1, int64_min})
        EXPECT_EQ(build(past), qb::wall_time::min()) << past;
}

TEST(WallClockEnds, ACountPastTheClockGivesTheEndOnItsSide) {
    each_end_of<std::chrono::seconds>([](std::int64_t v) { return qb::wall_from_unix_seconds(v); },
                                      [](qb::wall_time t) { return qb::unix_seconds(t); });
    each_end_of<std::chrono::milliseconds>([](std::int64_t v) { return qb::wall_from_unix_millis(v); },
                                           [](qb::wall_time t) { return qb::unix_millis(t); });
    // Every int64 of nanoseconds is a date each clock holds; a longer tick drops what is finer than it.
    for (const std::int64_t ns : {int64_min, int64_min + 1, std::int64_t{0}, int64_max - 1, int64_max})
        EXPECT_EQ(qb::unix_micros(qb::wall_from_unix_nanos(ns)), ns / 1000) << ns;
}

TEST(WallClockEnds, NanosecondsOfAnInstantStopAtTheInt64) {
    EXPECT_EQ(qb::unix_nanos(qb::wall_from_unix_nanos(1'710'513'045'123'456'000)), 1'710'513'045'123'456'000);
    if constexpr (std::ratio_greater_v<qb::wall_time::period, std::nano>) {
        // The clock goes past 1677 and 2262, where an int64 of nanoseconds ends.
        EXPECT_EQ(qb::unix_nanos(qb::wall_time::max()), int64_max);
        EXPECT_EQ(qb::unix_nanos(qb::wall_time::min()), int64_min);
        EXPECT_EQ(qb::unix_nanos(qb::wall_from_unix_seconds(253'402'300'799)), int64_max);      // 9999-12-31T23:59:59Z
        constexpr std::int64_t tick = std::ratio_divide<qb::wall_time::period, std::nano>::num; // the clock's own, in nanoseconds
        const auto             edge = qb::wall_from_unix_nanos(int64_max);
        EXPECT_EQ(qb::unix_nanos(edge), int64_max / tick * tick);
        EXPECT_EQ(qb::unix_nanos(edge + qb::wall_time::duration{1}), int64_max);
        const auto low = qb::wall_from_unix_nanos(int64_min);
        EXPECT_EQ(qb::unix_nanos(low), int64_min / tick * tick);
        EXPECT_EQ(qb::unix_nanos(low - qb::wall_time::duration{1}), int64_min);
    } else {
        EXPECT_EQ(qb::unix_nanos(qb::wall_time::max()), int64_max);
        EXPECT_EQ(qb::unix_nanos(qb::wall_time::min()), int64_min);
    }
}

TEST(WallClockEnds, ADateOfEveryDayIsItselfOrAnEnd) {
    // Dates programs do write: "no end" as 9999-12-31, a birth before 1677, the ends of PostgreSQL's timestamps.
    for (const auto &[text, seconds] : std::initializer_list<std::pair<const char *, std::int64_t>>{
             {"9999-12-31T23:59:59Z", 253'402'300'799},
             {"2300-01-01T00:00:00Z", 10'413'792'000},
             {"2262-04-11T23:47:16Z", 9'223'372'036},
             {"1600-01-01T00:00:00Z", -11'676'096'000},
             {"1000-01-01T00:00:00Z", -30'610'224'000}
         }) {
        const bool held = seconds >= first_of<std::chrono::seconds> && seconds <= last_of<std::chrono::seconds>;
        const auto made = qb::wall_from_unix_seconds(seconds);
        EXPECT_EQ(made, held ? qb::wall_time{std::chrono::duration_cast<qb::wall_time::duration>(std::chrono::seconds{held ? seconds : 0})}
                             : (seconds < 0 ? qb::wall_time::min() : qb::wall_time::max()))
            << text;
        // The parsers can say no, and do.
        const auto read = qb::from_iso8601(text);
        ASSERT_EQ(read.has_value(), held) << text;
        EXPECT_EQ(qb::parse_utc(text, "%Y-%m-%dT%H:%M:%SZ").has_value(), held) << text;
        if (held) {
            EXPECT_EQ(qb::unix_seconds(*read), seconds) << text;
            EXPECT_EQ(qb::to_iso8601(*read), text);
        }
        // A civil date is no instant: it holds the day on every platform, and its midnight is one or an end.
        const auto day = qb::date::parse(text);
        ASSERT_TRUE(day.has_value()) << text;
        EXPECT_EQ(day->to_string(), std::string{text}.substr(0, 10));
        const std::int64_t midnight = day->days_since_epoch() * 86400;
        EXPECT_EQ(day->to_wall_time(), qb::wall_from_unix_seconds(midnight)) << text;
    }
}

TEST(WallClockEnds, ALifetimeFromAnInstantStopsAtTheEnd) {
    using qb::detail::wall_after;
    const auto now = qb::wall_from_unix_seconds(1'780'000'000);
    EXPECT_EQ(wall_after(now, 60s), qb::wall_from_unix_seconds(1'780'000'060));
    EXPECT_EQ(wall_after(now, -60s), qb::wall_from_unix_seconds(1'779'999'940));
    EXPECT_EQ(wall_after(now, 0s), now);
    EXPECT_EQ(wall_after(qb::wall_time::max(), 1s), qb::wall_time::max());
    EXPECT_EQ(wall_after(qb::wall_time::max() - 1s, 1s), qb::wall_time::max());
    EXPECT_EQ(wall_after(qb::wall_time::max(), qb::duration::max()), qb::wall_time::max());
    EXPECT_EQ(wall_after(qb::wall_time::min(), -1s), qb::wall_time::min());
    EXPECT_EQ(wall_after(qb::wall_time::min() + 1s, -1s), qb::wall_time::min());
    EXPECT_EQ(wall_after(qb::wall_time::min(), qb::duration::min()), qb::wall_time::min());
    // 292 years from today: within a clock that counts microseconds, past one that counts nanoseconds. Later in both.
    EXPECT_GT(wall_after(now, qb::duration::max()), wall_after(now, std::chrono::hours{24 * 365}));
    EXPECT_LT(wall_after(now, qb::duration::min()), wall_after(now, -std::chrono::hours{24 * 365}));
}

TEST(WallClockEnds, AnEventLoopSpanPastADurationIsItsLimit) {
    using qb::detail::from_ev_seconds;
    using qb::detail::to_ev_seconds;
    // duration::max() is one below 2^63 ns, which is what a double keeps of it.
    EXPECT_EQ(from_ev_seconds(to_ev_seconds(qb::duration::max())), qb::duration::max());
    EXPECT_EQ(from_ev_seconds(to_ev_seconds(qb::duration::min())), qb::duration::min());
    EXPECT_EQ(from_ev_seconds(1e300), qb::duration::max());
    EXPECT_EQ(from_ev_seconds(-1e300), qb::duration::min());
    EXPECT_EQ(from_ev_seconds(std::numeric_limits<double>::infinity()), qb::duration::max());
    EXPECT_EQ(from_ev_seconds(-std::numeric_limits<double>::infinity()), qb::duration::min());
    EXPECT_EQ(from_ev_seconds(std::numeric_limits<double>::quiet_NaN()), qb::duration::zero());
    EXPECT_EQ(from_ev_seconds(1.5), 1500ms);
    EXPECT_EQ(from_ev_seconds(-1.5), -1500ms);
}

// ---------------------------------------------------------------------------
// days_from_civil / civil_from_days at the proleptic extremes + leap rules.
// Oracle: std::chrono::year_month_day (independent calendar) + hand facts.
// ---------------------------------------------------------------------------

TEST(CalendarEdge, ProlepticExtremesMatchChronoOracle) {
    using qb::detail::days_from_civil;
    // Independent oracle: sys_days{year_month_day{...}} computes the same epoch-day
    // count through libc++'s calendar, a different code path than Hinnant's here.
    auto oracle = [](int y, unsigned m, unsigned d) -> std::int64_t {
        return std::chrono::sys_days{std::chrono::year{y} / std::chrono::month{m} / std::chrono::day{d}}.time_since_epoch().count();
    };
    for (auto [y, m, d] :
         {std::tuple{1, 1, 1}, std::tuple{9999, 12, 31}, std::tuple{1582, 10, 15}, std::tuple{1600, 2, 29}, std::tuple{2400, 2, 29},
          std::tuple{4000, 12, 31}}) {
        EXPECT_EQ(days_from_civil(y, static_cast<unsigned>(m), static_cast<unsigned>(d)),
                  oracle(y, static_cast<unsigned>(m), static_cast<unsigned>(d)))
            << "y=" << y << " m=" << m << " d=" << d;
    }
    // Hand anchors: 0001-01-01 is 719162 days BEFORE the epoch; 9999-12-31 is 2932896 after.
    EXPECT_EQ(days_from_civil(1, 1, 1), -719162);
    EXPECT_EQ(days_from_civil(9999, 12, 31), 2932896);
}

TEST(CalendarEdge, LeapCenturyRulesAcrossCenturies) {
    using qb::detail::days_from_civil;
    // 1900 is NOT a leap year (div by 100 but not 400): Feb has 28 days.
    EXPECT_EQ(days_from_civil(1900, 3, 1) - days_from_civil(1900, 2, 1), 28);
    // 2000 IS a leap year (div by 400): Feb has 29 days.
    EXPECT_EQ(days_from_civil(2000, 3, 1) - days_from_civil(2000, 2, 1), 29);
    // 2400 IS a leap year (div by 400).
    EXPECT_EQ(days_from_civil(2400, 3, 1) - days_from_civil(2400, 2, 1), 29);
    // 2100 is NOT (div by 100, not 400).
    EXPECT_EQ(days_from_civil(2100, 3, 1) - days_from_civil(2100, 2, 1), 28);
    // 2024 ordinary leap.
    EXPECT_EQ(days_from_civil(2024, 3, 1) - days_from_civil(2024, 2, 1), 29);
}

TEST(CalendarEdge, CivilFromDaysFarNegativeAndYearZero) {
    // Year 0 exists in the proleptic Gregorian calendar used here (NOT skipped).
    // 0000-01-01 oracle:
    const std::int64_t y0 = std::chrono::sys_days{std::chrono::year{0} / std::chrono::January / 1}.time_since_epoch().count();
    auto               c0 = qb::detail::civil_from_days(y0);
    EXPECT_EQ(c0.year, 0);
    EXPECT_EQ(c0.month, 1u);
    EXPECT_EQ(c0.day, 1u);

    // A BCE date: 1 BCE == proleptic year 0; 2 BCE == year -1. Round-trip -1.
    auto bce  = qb::detail::days_from_civil(-1, 6, 15);
    auto cbce = qb::detail::civil_from_days(bce);
    EXPECT_EQ(cbce.year, -1);
    EXPECT_EQ(cbce.month, 6u);
    EXPECT_EQ(cbce.day, 15u);
}

// ---------------------------------------------------------------------------
// safe_gmtime: tm_yday end-of-year, far-future, and the int tm_year overflow
// guard (the documented `return false` path — never exercised before).
// ---------------------------------------------------------------------------

TEST(SafeGmtimeEdge, EndOfYearYdayLeapAndNonLeap) {
    std::tm tm{};
    // 2024-12-31T00:00:00Z — 2024 is a leap year so yday of Dec 31 is 365 (0-indexed).
    const std::time_t leap_dec31 = qb::safe_timegm([] {
        std::tm t{};
        t.tm_year = 124; // 2024
        t.tm_mon  = 11;  // December
        t.tm_mday = 31;
        return t;
    }());
    ASSERT_TRUE(qb::safe_gmtime(leap_dec31, tm));
    EXPECT_EQ(tm.tm_yday, 365) << "Dec 31 of a leap year is day index 365";

    // 2023-12-31 — non-leap, yday 364.
    const std::time_t nonleap_dec31 = qb::safe_timegm([] {
        std::tm t{};
        t.tm_year = 123;
        t.tm_mon  = 11;
        t.tm_mday = 31;
        return t;
    }());
    ASSERT_TRUE(qb::safe_gmtime(nonleap_dec31, tm));
    EXPECT_EQ(tm.tm_yday, 364);

    // Leap-year March 1 yday must include the Feb-29 bump: Jan(31)+Feb(29)=60 -> index 60.
    const std::time_t leap_mar1 = qb::safe_timegm([] {
        std::tm t{};
        t.tm_year = 124;
        t.tm_mon  = 2; // March
        t.tm_mday = 1;
        return t;
    }());
    ASSERT_TRUE(qb::safe_gmtime(leap_mar1, tm));
    EXPECT_EQ(tm.tm_yday, 60);
}

TEST(SafeGmtimeEdge, WeekdayBeforeEpochFloorsCorrectly) {
    // wday for a NEGATIVE day count must floor, not truncate. 1970-01-01 = Thu(4).
    // 1969-12-29 is the Monday of that week; days = -3. (-3 % 7 + 4) % 7 must be 1.
    std::tm           tm{};
    const std::time_t mon = qb::safe_timegm([] {
        std::tm t{};
        t.tm_year = 69;
        t.tm_mon  = 11;
        t.tm_mday = 29; // 1969-12-29, a Monday
        return t;
    }());
    ASSERT_TRUE(qb::safe_gmtime(mon, tm));
    EXPECT_EQ(tm.tm_wday, 1) << "1969-12-29 is a Monday";

    // The Apollo-11 instant 1969-07-20 is a Sunday (wday 0) — exercises the
    // negative-days weekday branch with a mid-day time component.
    ASSERT_TRUE(qb::safe_gmtime(static_cast<std::time_t>(-14'182'940), tm));
    EXPECT_EQ(tm.tm_wday, 0);
    EXPECT_EQ(tm.tm_hour, 20);
    EXPECT_EQ(tm.tm_min, 17);
    EXPECT_EQ(tm.tm_sec, 40);
}

TEST(SafeGmtimeEdge, EveryDayIsTheOneOfTheStandardCalendar) {
    // <chrono> is the oracle, for the years around the epoch and around those of the leap rule: 0, 1900, 2000 and 2100.
    using namespace std::chrono;
    for (const int year_day : {0, -719'528, -25'567, 10'957, 47'482}) {
        for (int day = year_day - 800; day <= year_day + 800; ++day) {
            SCOPED_TRACE(day);
            const sys_days       date{days{day}};
            const year_month_day ymd{date};
            std::tm              tm{};
            ASSERT_TRUE(qb::safe_gmtime(static_cast<std::time_t>(day) * 86400 + 86399, tm));
            ASSERT_EQ(tm.tm_year + 1900, static_cast<int>(ymd.year()));
            ASSERT_EQ(tm.tm_mon + 1, static_cast<int>(static_cast<unsigned>(ymd.month())));
            ASSERT_EQ(tm.tm_mday, static_cast<int>(static_cast<unsigned>(ymd.day())));
            ASSERT_EQ(tm.tm_wday, static_cast<int>(weekday{date}.c_encoding()));
            ASSERT_EQ(tm.tm_yday, (date - sys_days{ymd.year() / January / 1}).count());
            ASSERT_EQ(tm.tm_hour * 10000 + tm.tm_min * 100 + tm.tm_sec, 235959);
        }
    }
}

TEST(SafeGmtimeEdge, YearOverflowGuardReturnsFalse) {
    // The ONLY documented `return false` path: a year so far out that
    // (year - 1900) overflows the int tm_year field. With time_t == int64 seconds,
    // pick a seconds value whose civil year is astronomically large.
    // year ~ 2.9e11 / 365.25 days ... need (year-1900) > INT_MAX (~2.147e9).
    // Use seconds for ~ year 3e9: days = year*365.25 ~ (3e9-1970)*365.25, secs = days*86400.
    // Build straight from a giant positive time_t near the int64 ceiling.
    const std::int64_t huge = std::numeric_limits<std::int64_t>::max(); // ~292 billion years
    std::tm            tm{};
    EXPECT_FALSE(qb::safe_gmtime(static_cast<std::time_t>(huge), tm)) << "a year past INT_MAX+1900 must fail the tm_year guard";

    // Symmetric far-negative also overflows the guard.
    const std::int64_t huge_neg = std::numeric_limits<std::int64_t>::min();
    EXPECT_FALSE(qb::safe_gmtime(static_cast<std::time_t>(huge_neg), tm));
}

// ---------------------------------------------------------------------------
// format_date: year 0, negative (BCE) years, 5-digit years. The %04lld padding
// behaviour on a negative/zero/large year was never covered.
// ---------------------------------------------------------------------------

TEST(FormatDateEdge, YearZeroNegativeAndFiveDigit) {
    // Oracle: %04lld zero-pads the magnitude and keeps the sign GLUED to the
    // digits, so -1 prints "-001" (sign counts toward the field width).
    // Year 0 -> "0000-01-01".
    EXPECT_EQ(qb::format_date(qb::detail::days_from_civil(0, 1, 1)), "0000-01-01");

    // Year -1 (2 BCE) -> "-001-12-31" style. Use -1-12-31.
    EXPECT_EQ(qb::format_date(qb::detail::days_from_civil(-1, 12, 31)), "-001-12-31");

    // Year -44 (Ides of March, 44 BCE proleptic) -> "-044-03-15".
    EXPECT_EQ(qb::format_date(qb::detail::days_from_civil(-44, 3, 15)), "-044-03-15");

    // 5-digit future year overflows the 4-wide pad to its natural width.
    EXPECT_EQ(qb::format_date(qb::detail::days_from_civil(10000, 1, 1)), "10000-01-01");

    // Max representable proleptic anchor used elsewhere: 9999-12-31.
    EXPECT_EQ(qb::format_date(2932896), "9999-12-31");
}

TEST(FormatDateEdge, EveryInt64OfDaysHasItsYear) {
    // The arithmetic counts from 719 468 days before 1970 (Huly QB-1284): the last days had no room for them. A cycle of
    // 146 097 days is 400 years, to the day: the oracle of a count far out is the same day in the first cycle.
    for (const std::int64_t days :
         {int64_max, int64_max - 719'468, int64_max - 719'469, int64_max - 730'485, int64_max - 730'486, int64_min, int64_min + 1}) {
        const std::int64_t cycles = days / 146'097, rest = days % 146'097;
        const std::string  near = qb::format_date(rest);
        const std::int64_t year = std::stoll(near.substr(0, near.size() - 6)) + cycles * 400;
        EXPECT_EQ(qb::format_date(days), std::to_string(year) + near.substr(near.size() - 6)) << days;
    }
}

TEST(ParseDateEdge, NegativeYearAndPartialFields) {
    // parse_date uses sscanf("%d-%d-%d"); a negative year field is accepted as a
    // signed int and feeds days_from_civil directly.
    auto neg = qb::parse_date("-044-03-15");
    ASSERT_TRUE(neg.has_value());
    EXPECT_EQ(*neg, qb::detail::days_from_civil(-44, 3, 15));

    // Round-trip: format then parse a BCE date.
    EXPECT_EQ(qb::parse_date(qb::format_date(qb::detail::days_from_civil(-1, 12, 31))).value(), qb::detail::days_from_civil(-1, 12, 31));

    // Fewer than 3 fields -> nullopt (sscanf returns <3).
    EXPECT_FALSE(qb::parse_date("2024-03").has_value());
    EXPECT_FALSE(qb::parse_date("2024").has_value());
    EXPECT_FALSE(qb::parse_date("").has_value());
    EXPECT_FALSE(qb::parse_date("garbage").has_value());
}

// ---------------------------------------------------------------------------
// format_time_of_day / parse_time_of_day boundaries.
// ---------------------------------------------------------------------------

TEST(TimeOfDayFormatEdge, MidnightFullDayAndSingleDigitFraction) {
    // Exactly midnight: bare HH:MM:SS, no fraction (fraction emitted only when > 0).
    EXPECT_EQ(qb::format_time_of_day(0), "00:00:00");

    // The 24:00:00 boundary (one full day of micros). hh_mm_ss does NOT normalize:
    // the formatter prints the literal 24. This documents that the type carries
    // an out-of-[0,24h) value verbatim (PostgreSQL TIME '24:00:00' is legal).
    EXPECT_EQ(qb::format_time_of_day(86400LL * 1'000'000), "24:00:00");

    // A 1-microsecond fraction must keep all six pad digits.
    EXPECT_EQ(qb::format_time_of_day(1), "00:00:00.000001");

    // Last microsecond of the second: .999999.
    EXPECT_EQ(qb::format_time_of_day(23 * 3600LL * 1'000'000 + 999'999), "23:00:00.999999");
}

TEST(TimeOfDayParseEdge, DecimalFractionAndShortRejects) {
    // The fraction is a decimal one: ".5" is half a second. Read as so many microseconds (Huly QB-1284), it was 5 of them, and
    // PostgreSQL, which writes no trailing zero, sent a time that read otherwise in text than in binary.
    EXPECT_EQ(qb::parse_time_of_day("00:00:00.5"), 500'000);
    EXPECT_EQ(qb::parse_time_of_day("00:00:00.05"), 50'000);
    EXPECT_EQ(qb::parse_time_of_day("00:00:00.123"), 123'000);
    EXPECT_EQ(qb::format_time_of_day(*qb::parse_time_of_day("00:00:00.5")), "00:00:00.500000");
    // To the microsecond: the digits past the sixth are dropped. A point with none after it adds nothing.
    EXPECT_EQ(qb::parse_time_of_day("00:00:00.1234569"), 123'456);
    EXPECT_EQ(qb::parse_time_of_day("00:00:00.99999999999999999999"), 999'999);
    EXPECT_EQ(qb::parse_time_of_day("00:00:01."), 1'000'000);
    EXPECT_EQ(qb::parse_time_of_day("00:00:01.-5"), 1'000'000);

    // A full 6-digit fraction round-trips exactly.
    auto six = qb::parse_time_of_day("01:02:03.000004");
    ASSERT_TRUE(six.has_value());
    EXPECT_EQ(*six, (1 * 3600LL + 2 * 60 + 3) * 1'000'000 + 4);

    // Missing the seconds field (< 3 scanned) -> nullopt.
    EXPECT_FALSE(qb::parse_time_of_day("12:30").has_value());
    EXPECT_FALSE(qb::parse_time_of_day("12").has_value());
    EXPECT_FALSE(qb::parse_time_of_day("").has_value());
    EXPECT_FALSE(qb::parse_time_of_day("noon").has_value());

    // No-fraction form leaves micros at the %d default (0), so it round-trips bare.
    auto whole = qb::parse_time_of_day("23:59:59");
    ASSERT_TRUE(whole.has_value());
    EXPECT_EQ(*whole, (23 * 3600LL + 59 * 60 + 59) * 1'000'000);
}

// ---------------------------------------------------------------------------
// format_utc_offset / parse_utc_offset — the sign, padding, sub-minute-drop and
// range-validation corners.
// ---------------------------------------------------------------------------

TEST(UtcOffsetFormatEdge, LargeNegativeAndWholeHours) {
    // +14:00 is the largest real-world zone (Kiribati). Sign + 2-digit hour.
    EXPECT_EQ(qb::format_utc_offset(14 * 3600), "+14:00");
    // -12:00 (Baker Island historically).
    EXPECT_EQ(qb::format_utc_offset(-12 * 3600), "-12:00");
    // A 45-minute zone (Nepal +05:45).
    EXPECT_EQ(qb::format_utc_offset(5 * 3600 + 45 * 60), "+05:45");
    // Negative half-hour (Newfoundland -03:30).
    EXPECT_EQ(qb::format_utc_offset(-(3 * 3600 + 30 * 60)), "-03:30");
}

TEST(UtcOffsetFormatEdge, SubMinuteSecondsAreDroppedFromFormat) {
    // format_utc_offset emits only ±HH:MM — a sub-minute seconds component is
    // intentionally dropped (the ±HH:MM wire form has no seconds field). +30s
    // therefore renders as the zero offset.
    EXPECT_EQ(qb::format_utc_offset(30), "+00:00");
    // +90s keeps the whole minute, drops the residual 30s.
    EXPECT_EQ(qb::format_utc_offset(90), "+00:01");

    // BUG-EXPOSING: a NEGATIVE sub-minute offset renders the sign of a value whose
    // printed magnitude is zero, producing "-00:00" (negative zero). A UTC offset
    // of -00:00 is not a canonical wire token; the oracle-correct render of any
    // offset that rounds to zero minutes is "+00:00". If this fails, the formatter
    // is emitting a negative-zero offset string.
    EXPECT_EQ(qb::format_utc_offset(-30), "+00:00") << "BUG: negative sub-minute offset prints negative-zero '-00:00'";
}

TEST(UtcOffsetFormatEdge, Int32ExtremesAreWellFormed) {
    // Huly QB-285: |INT32_MIN| does not fit int32, and negating it in 32 bits was signed overflow -- in practice the
    // magnitude stayed negative and the result read "--596523:-14". |INT32_MIN| = 596523 h 14 min 8 s.
    EXPECT_EQ(qb::format_utc_offset(std::numeric_limits<std::int32_t>::min()), "-596523:14");
    EXPECT_EQ(qb::format_utc_offset(std::numeric_limits<std::int32_t>::max()), "+596523:14");
}

TEST(UtcOffsetParseEdge, AllFormsLowercaseZAndMalformed) {
    // Lowercase 'z' (the existing file only covers uppercase 'Z').
    EXPECT_EQ(qb::parse_utc_offset("z").value(), 0);
    EXPECT_EQ(qb::parse_utc_offset("Z").value(), 0);

    // +HH only (no minutes) — minute/second default to 0.
    EXPECT_EQ(qb::parse_utc_offset("+14").value(), 14 * 3600);
    EXPECT_EQ(qb::parse_utc_offset("-12").value(), -12 * 3600);

    // ±HH:MM:SS full form, both signs.
    EXPECT_EQ(qb::parse_utc_offset("+01:02:03").value(), 1 * 3600 + 2 * 60 + 3);
    EXPECT_EQ(qb::parse_utc_offset("-01:02:03").value(), -(1 * 3600 + 2 * 60 + 3));

    // Malformed: a leading char that is neither sign nor Z/z -> nullopt.
    EXPECT_FALSE(qb::parse_utc_offset("02:00").has_value());
    EXPECT_FALSE(qb::parse_utc_offset("").has_value());
    EXPECT_FALSE(qb::parse_utc_offset("X").has_value());
    // A lone sign with no digits -> sscanf reads 0 fields (<1) -> nullopt.
    EXPECT_FALSE(qb::parse_utc_offset("+").has_value());
    EXPECT_FALSE(qb::parse_utc_offset("-").has_value());
    // "ZZ" is not the single-char Z token and has no sign -> nullopt.
    EXPECT_FALSE(qb::parse_utc_offset("ZZ").has_value());
}

TEST(UtcOffsetParseEdge, OutOfRangeIsNotValidated) {
    // DOCUMENTED LIMITATION (pinned, not a hidden bug): parse_utc_offset does NOT
    // range-check the fields — it returns the raw arithmetic. A future caller that
    // assumes |offset| <= 18h must validate itself. These pin the current contract.
    // Only the TOTAL is bounded, by the int32 result (ATotalOutsideInt32IsRejected).
    EXPECT_EQ(qb::parse_utc_offset("+15:00").value(), 15 * 3600);
    EXPECT_EQ(qb::parse_utc_offset("+99:99").value(), 99 * 3600 + 99 * 60);
}

TEST(UtcOffsetParseEdge, ATotalOutsideInt32IsRejected) {
    // Huly QB-285: each field is a valid int, their sum in int was not -- "+999999" is 3 599 996 400 s, signed
    // overflow (UBSan: "signed integer overflow"), and a wrapped value came back as an offset.
    EXPECT_FALSE(qb::parse_utc_offset("+999999").has_value());
    EXPECT_FALSE(qb::parse_utc_offset("-999999").has_value());
    // The int32 limits themselves parse, one second past them does not.
    EXPECT_EQ(qb::parse_utc_offset("+596523:14:07").value(), std::numeric_limits<std::int32_t>::max());
    EXPECT_EQ(qb::parse_utc_offset("-596523:14:08").value(), std::numeric_limits<std::int32_t>::min());
    EXPECT_FALSE(qb::parse_utc_offset("+596523:14:08").has_value());
    EXPECT_FALSE(qb::parse_utc_offset("-596523:14:09").has_value());
}

TEST(UtcOffsetRoundTrip, MinuteGranularSpanRoundTrips) {
    // Any minute-granular offset survives format -> parse exactly (seconds dropped,
    // but minute-granular inputs have none). Sweep a wide signed range.
    for (std::int32_t mins = -18 * 60; mins <= 18 * 60; mins += 15) {
        const std::int32_t secs = mins * 60;
        EXPECT_EQ(qb::parse_utc_offset(qb::format_utc_offset(secs)).value(), secs) << "mins=" << mins;
    }
}

// ---------------------------------------------------------------------------
// calendar_interval folding: negative components and the 12-month-year /
// residual-month split, including the truncation-toward-zero of `/` and `%`.
// ---------------------------------------------------------------------------

TEST(CalendarIntervalEdge, NegativeComponentsFold) {
    using us                              = std::chrono::microseconds;
    constexpr std::int64_t USECS_PER_DAY  = 86400LL * 1'000'000;
    constexpr std::int64_t USECS_PER_YEAR = 31557600LL * 1'000'000; // 365.25 days

    // -1 month folds to -30 days (residual-month path, months%12 == -1).
    EXPECT_EQ(qb::calendar_interval(-1, 0, us{0}).to_micros().count(), -30 * USECS_PER_DAY);

    // -13 months == -(1 year + 1 month) under trunc-toward-zero: -1*YEAR + -1*30d.
    EXPECT_EQ(qb::calendar_interval(-13, 0, us{0}).to_micros().count(), -USECS_PER_YEAR - 30 * USECS_PER_DAY);

    // +13 months mirror.
    EXPECT_EQ(qb::calendar_interval(13, 0, us{0}).to_micros().count(), USECS_PER_YEAR + 30 * USECS_PER_DAY);

    // Mixed signs: +1 month, -2 days, +500000us.
    EXPECT_EQ(qb::calendar_interval(1, -2, us{500'000}).to_micros().count(), 500'000 + (-2) * USECS_PER_DAY + 30 * USECS_PER_DAY);

    // -24 months == exactly -2 years, no residual month.
    EXPECT_EQ(qb::calendar_interval(-24, 0, us{0}).to_micros().count(), -2 * USECS_PER_YEAR);
}

TEST(CalendarIntervalEdge, ToStringSignsAndPluralAndZero) {
    using us = std::chrono::microseconds;
    // Singular vs plural unit labels.
    EXPECT_EQ(qb::calendar_interval(1, 0, us{0}).to_string(), "1 mon 00:00:00");
    EXPECT_EQ(qb::calendar_interval(2, 0, us{0}).to_string(), "2 mons 00:00:00");
    EXPECT_EQ(qb::calendar_interval(0, 1, us{0}).to_string(), "1 day 00:00:00");
    EXPECT_EQ(qb::calendar_interval(0, 3, us{0}).to_string(), "3 days 00:00:00");
    // Negative singular keeps the "mon"/"day" singular form (==-1).
    EXPECT_EQ(qb::calendar_interval(-1, -1, us{0}).to_string(), "-1 mon -1 day 00:00:00");
    // Negative micros prints a leading '-' and the abs time-of-day.
    EXPECT_EQ(qb::calendar_interval(0, 0, us{-3'661'000'000LL}).to_string(), "-01:01:01");
    // A fully zero interval prints just the zero time-of-day (no mon/day labels).
    EXPECT_EQ(qb::calendar_interval(0, 0, us{0}).to_string(), "00:00:00");
    // Fractional negative micros: -1.5s -> "-00:00:01.500000".
    EXPECT_EQ(qb::calendar_interval(0, 0, us{-1'500'000LL}).to_string(), "-00:00:01.500000");
}

TEST(CalendarIntervalEdge, AFoldPastTheMicrosecondsIsTheLimitOnItsSide) {
    using us                     = std::chrono::microseconds;
    using ci                     = qb::calendar_interval;
    constexpr std::int32_t imax  = std::numeric_limits<std::int32_t>::max();
    constexpr std::int32_t imin  = std::numeric_limits<std::int32_t>::min();
    constexpr std::int64_t a_day = 86'400'000'000;
    static_assert(ci(imax, imax, us::max()).to_micros() == us::max()); // still a constant expression, so it overflows nowhere
    static_assert(ci(imin, imin, us::min()).to_micros() == us::min());
    EXPECT_EQ(ci(0, imax, us{0}).to_micros(), us::max()); // 1.8e20 us
    EXPECT_EQ(ci(0, imin, us{0}).to_micros(), us::min());
    EXPECT_EQ(ci(0, 0, us::max()).to_micros(), us::max());
    EXPECT_EQ(ci(0, 0, us::min()).to_micros(), us::min());
    EXPECT_EQ(ci(0, 1, us::max()).to_micros(), us::max());
    EXPECT_EQ(ci(0, -1, us::min()).to_micros(), us::min());
    // The edge itself, from both sides: what fits is exact.
    EXPECT_EQ(ci(0, 1, us{int64_max - a_day}).to_micros().count(), int64_max);
    EXPECT_EQ(ci(0, 1, us{int64_max - a_day + 1}).to_micros().count(), int64_max);
    EXPECT_EQ(ci(0, 1, us{int64_max - a_day - 1}).to_micros().count(), int64_max - 1);
    EXPECT_EQ(ci(0, -1, us{int64_min + a_day}).to_micros().count(), int64_min);
    EXPECT_EQ(ci(0, -1, us{int64_min + a_day - 1}).to_micros().count(), int64_min);
    EXPECT_EQ(ci(0, -1, us{int64_min + a_day + 1}).to_micros().count(), int64_min + 1);
    // Parts that pass it one way and come back the other.
    EXPECT_EQ(ci(0, 106'751'992, us{-2 * a_day}).to_micros().count(), 106'751'990 * a_day);
    EXPECT_EQ(ci(0, -106'751'992, us{2 * a_day}).to_micros().count(), -106'751'990 * a_day);
    EXPECT_EQ(ci(0, 0, us{-1}).to_micros().count(), -1);
    EXPECT_EQ(ci(0, 1, us{-1}).to_micros().count(), a_day - 1);

    // Its hours are more than an int counts, and the lowest int64 has no positive of its own.
    EXPECT_EQ(ci(0, 0, us::max()).to_string(), "2562047788:00:54.775807");
    EXPECT_EQ(ci(0, 0, us::min()).to_string(), "-2562047788:00:54.775808");
}

TEST(CalendarIntervalEdge, ComponentsStaySeparateAndComparable) {
    using us = std::chrono::microseconds;
    // 1 month and 30 days fold to the SAME micros but are DISTINCT values (lossless).
    EXPECT_EQ(qb::calendar_interval(1, 0, us{0}).to_micros(), qb::calendar_interval(0, 30, us{0}).to_micros());
    EXPECT_NE(qb::calendar_interval(1, 0, us{0}), qb::calendar_interval(0, 30, us{0}));
    // The defaulted spaceship orders lexicographically by (months, days, micros).
    EXPECT_LT(qb::calendar_interval(0, 5, us{0}), qb::calendar_interval(1, 0, us{0}));
    EXPECT_GT(qb::calendar_interval(0, 0, us{1}), qb::calendar_interval(0, 0, us{0}));
}

// ---------------------------------------------------------------------------
// date value type at its boundaries.
// ---------------------------------------------------------------------------

TEST(DateEdge, MaxMinAndFromWallTimeFlooring) {
    // Far-future and far-past round-trip through every accessor.
    auto dmax = qb::date::from_ymd(9999, 12, 31);
    EXPECT_EQ(dmax.to_string(), "9999-12-31");
    EXPECT_EQ(dmax.days_since_epoch(), 2932896);
    auto ymd = dmax.year_month_day();
    EXPECT_EQ(int(ymd.year()), 9999);
    EXPECT_EQ(unsigned(ymd.month()), 12u);
    EXPECT_EQ(unsigned(ymd.day()), 31u);

    auto dmin = qb::date::from_ymd(1, 1, 1);
    EXPECT_EQ(dmin.to_string(), "0001-01-01");
    EXPECT_EQ(dmin.days_since_epoch(), -719162);

    // from_days_since_epoch / to_wall_time midnight invariant for a pre-epoch date.
    auto d1969 = qb::date::from_ymd(1969, 12, 31);
    EXPECT_EQ(qb::unix_seconds(d1969.to_wall_time()), -1LL * 86400);

    // from_wall_time floors a NEGATIVE sub-day instant onto its calendar day:
    // -1s is 1969-12-31T23:59:59Z, whose date is 1969-12-31, not 1970-01-01.
    EXPECT_EQ(qb::date::from_wall_time(qb::wall_from_unix_seconds(-1)).to_string(), "1969-12-31");
    // Exactly midnight of the epoch maps to 1970-01-01.
    EXPECT_EQ(qb::date::from_wall_time(qb::wall_from_unix_seconds(0)).to_string(), "1970-01-01");
    // One second before two days back: -86401s -> 1969-12-30.
    EXPECT_EQ(qb::date::from_wall_time(qb::wall_from_unix_seconds(-86401)).to_string(), "1969-12-30");

    // A pre-epoch SUB-SECOND instant (Huly QB-284): -500 ms is 1969-12-31T23:59:59.5Z. Flooring the day count of
    // unix_seconds(), which truncates -0.5 s to 0, put it on 1970-01-01; -86 400.5 s on 1969-12-31.
    EXPECT_EQ(qb::date::from_wall_time(qb::wall_from_unix_millis(-500)).to_string(), "1969-12-31");
    EXPECT_EQ(qb::date::from_wall_time(qb::wall_from_unix_millis(-86'400'500)).to_string(), "1969-12-30");
    // Control: a positive sub-second instant.
    EXPECT_EQ(qb::date::from_wall_time(qb::wall_from_unix_millis(500)).to_string(), "1970-01-01");
}

TEST(DateEdge, ArithmeticAcrossLeapDayAndYearBoundary) {
    // Adding days must cross the Feb-29 leap day correctly.
    auto feb28_2024 = qb::date::from_ymd(2024, 2, 28);
    EXPECT_EQ((feb28_2024 + std::chrono::days{1}).to_string(), "2024-02-29"); // leap day exists
    EXPECT_EQ((feb28_2024 + std::chrono::days{2}).to_string(), "2024-03-01");

    // 1900 is NOT leap: Feb 28 + 1 day -> Mar 1.
    auto feb28_1900 = qb::date::from_ymd(1900, 2, 28);
    EXPECT_EQ((feb28_1900 + std::chrono::days{1}).to_string(), "1900-03-01");

    // Year boundary and operator-=.
    auto jan1 = qb::date::from_ymd(2025, 1, 1);
    jan1 -= std::chrono::days{1};
    EXPECT_EQ(jan1.to_string(), "2024-12-31");

    // Difference spans the leap year: 2024-01-01 .. 2025-01-01 == 366 days.
    EXPECT_EQ((qb::date::from_ymd(2025, 1, 1) - qb::date::from_ymd(2024, 1, 1)), std::chrono::days{366});
    // 2023 is not leap: 365 days.
    EXPECT_EQ((qb::date::from_ymd(2024, 1, 1) - qb::date::from_ymd(2023, 1, 1)), std::chrono::days{365});
}

TEST(DateEdge, TheRangeIsTheInt32sOnEveryPlatform) {
    // The days an int32 counts, whatever std::chrono::days counts them in (Huly QB-1284): PostgreSQL's last date fits.
    const auto first = qb::date::from_days_since_epoch(std::numeric_limits<std::int32_t>::min());
    const auto last  = qb::date::from_days_since_epoch(std::numeric_limits<std::int32_t>::max());
    EXPECT_EQ(first.to_string(), "-5877641-06-23");
    EXPECT_EQ(last.to_string(), "5881580-07-11");
    EXPECT_EQ(qb::date::from_ymd(5874897, 12, 31).to_string(), "5874897-12-31");

    // Past it, the nearer end, never a day an int wrapped onto: 2^32 days ahead read 1970-01-01.
    for (const std::int64_t past : {std::int64_t{2'147'483'648}, std::int64_t{4'294'967'296}, int64_max})
        EXPECT_EQ(qb::date::from_days_since_epoch(past), last) << past;
    for (const std::int64_t past : {std::int64_t{-2'147'483'649}, std::int64_t{-4'294'967'296}, int64_min})
        EXPECT_EQ(qb::date::from_days_since_epoch(past), first) << past;
    for (const std::int64_t year : {std::int64_t{5'881'581}, std::int64_t{100'000'000}, int64_max})
        EXPECT_EQ(qb::date::from_ymd(year, 1, 1), last) << year;
    for (const std::int64_t year : {std::int64_t{-5'877'642}, std::int64_t{-100'000'000}, int64_min})
        EXPECT_EQ(qb::date::from_ymd(year, 1, 1), first) << year;

    // The parser says no.
    EXPECT_EQ(qb::date::parse("5881580-07-11"), last);
    EXPECT_EQ(qb::date::parse("-5877641-06-23"), first);
    EXPECT_EQ(qb::date::parse("5881580-07-12"), std::nullopt);
    EXPECT_EQ(qb::date::parse("-5877641-06-22"), std::nullopt);
    EXPECT_EQ(qb::date::parse("99999999-01-01"), std::nullopt);

    // Its midnight is past every clock.
    EXPECT_EQ(last.to_wall_time(), qb::wall_time::max());
    EXPECT_EQ(first.to_wall_time(), qb::wall_time::min());
}

TEST(DateEdge, ArithmeticStopsAtTheRange) {
    using days       = std::chrono::days;
    const auto first = qb::date::from_days_since_epoch(std::numeric_limits<std::int32_t>::min());
    const auto last  = qb::date::from_days_since_epoch(std::numeric_limits<std::int32_t>::max());
    const auto today = qb::date::from_ymd(2026, 12, 24);
    EXPECT_EQ(last + days{1}, last);
    EXPECT_EQ(last + days{0}, last);
    EXPECT_EQ((last + days{-1}).to_string(), "5881580-07-10");
    EXPECT_EQ(today + days::max(), last);
    EXPECT_LT(today + days::min(), qb::date::from_ymd(-5'000'000, 1, 1)); // to the day where days is an int, past it elsewhere
    EXPECT_EQ(first + days{-1}, first);
    auto moved = today;
    moved -= days::max();
    EXPECT_GE(moved, first);
    EXPECT_LT(moved, qb::date::from_ymd(-5'000'000, 1, 1));
    moved = today;
    moved -= days::min();
    EXPECT_EQ(moved, last);
    // 2^32 - 1 days apart: std::chrono::days holds that many, or its last.
    EXPECT_EQ((last - first).count(), std::min<std::int64_t>(4'294'967'295, days::max().count()));
    EXPECT_EQ((first - last).count(), std::max<std::int64_t>(-4'294'967'295, days::min().count()));
}

TEST(DateEdge, CivilFieldsPastTheYearsOfChronoAreNotOk) {
    const auto held = qb::date::from_ymd(32767, 12, 31).year_month_day();
    EXPECT_TRUE(held.ok());
    EXPECT_EQ(int(held.year()), 32767);
    EXPECT_EQ(int(qb::date::from_ymd(-32767, 1, 1).year_month_day().year()), -32767);
    // std::chrono::year is a short: the year 32768 read -32768, the year 65536 + 2026 read 2026.
    EXPECT_FALSE(qb::date::from_ymd(32768, 1, 1).year_month_day().ok());
    EXPECT_FALSE(qb::date::from_ymd(67562, 6, 1).year_month_day().ok());
    EXPECT_FALSE(qb::date::from_ymd(-32768, 12, 31).year_month_day().ok());
    EXPECT_FALSE(qb::date::from_ymd(5'881'580, 1, 1).year_month_day().ok());
}

TEST(DateEdge, ParseMalformedAndDefaultCtor) {
    EXPECT_FALSE(qb::date::parse("").has_value());
    EXPECT_FALSE(qb::date::parse("2024/03/15").has_value()); // wrong separator: parser reads year then stops
    EXPECT_FALSE(qb::date::parse("hello").has_value());
    // Default-constructed date is the epoch (sys_days{}).
    EXPECT_EQ(qb::date{}.days_since_epoch(), 0);
    EXPECT_EQ(qb::date{}.to_string(), "1970-01-01");
}

// ---------------------------------------------------------------------------
// time_of_day / time_of_day_tz boundaries.
// ---------------------------------------------------------------------------

TEST(TimeOfDayEdge, BoundaryValuesAndHms) {
    // Last microsecond before midnight.
    auto last = qb::time_of_day::from_micros(86400LL * 1'000'000 - 1);
    EXPECT_EQ(last.to_string(), "23:59:59.999999");
    EXPECT_EQ(last.since_midnight().count(), 86400LL * 1'000'000 - 1);
    auto h = last.hms();
    EXPECT_EQ(h.hours().count(), 23);
    EXPECT_EQ(h.minutes().count(), 59);
    EXPECT_EQ(h.seconds().count(), 59);
    EXPECT_EQ(h.subseconds().count(), 999'999);

    // from_hms with an explicit microsecond field.
    EXPECT_EQ(qb::time_of_day::from_hms(1, 2, 3, 4).since_midnight().count(), (1 * 3600LL + 2 * 60 + 3) * 1'000'000 + 4);

    // Default-constructed is midnight.
    EXPECT_EQ(qb::time_of_day{}.since_midnight().count(), 0);
    EXPECT_EQ(qb::time_of_day{}.to_string(), "00:00:00");

    // Ordering via the defaulted spaceship.
    EXPECT_LT(qb::time_of_day::from_hms(0, 0, 0), qb::time_of_day::from_hms(0, 0, 0, 1));
}

TEST(TimeOfDayTzEdge, NegativeOffsetAndFractionRendering) {
    // Negative whole-hour offset with a fractional time-of-day.
    EXPECT_EQ(qb::time_of_day_tz::from_hms_offset(23, 59, 59, 999'999, -5 * 3600).to_string(), "23:59:59.999999-05:00");
    // 45-minute eastern offset.
    EXPECT_EQ(qb::time_of_day_tz::from_hms_offset(12, 0, 0, 0, 5 * 3600 + 45 * 60).to_string(), "12:00:00+05:45");
    // Default-constructed: midnight at +00:00.
    EXPECT_EQ(qb::time_of_day_tz{}.to_string(), "00:00:00+00:00");
    // An offset past an int32 of seconds is written as the last one it holds, not as the one its low 32 bits are.
    const qb::time_of_day noon = qb::time_of_day::from_hms(12, 0, 0);
    const auto            at   = [&](std::int64_t east) {
        return qb::time_of_day_tz(noon, std::chrono::seconds{east}).to_string();
    };
    constexpr std::int64_t limit = std::numeric_limits<std::int32_t>::max();
    EXPECT_EQ(at(limit + 1), at(limit));
    EXPECT_EQ(at(-limit - 2), at(-limit - 1));
    EXPECT_NE(at(limit), at(-limit - 1));
    // Equality of the aggregate via the defaulted spaceship.
    EXPECT_EQ(qb::time_of_day_tz::from_hms_offset(1, 2, 3, 0, 60),
              qb::time_of_day_tz(qb::time_of_day::from_hms(1, 2, 3), std::chrono::seconds{60}));
}

// ---------------------------------------------------------------------------
// format_utc buffer / parse_utc adversarial inputs.
// ---------------------------------------------------------------------------

TEST(FormatUtcEdge, EmptyFormatAndTrailingLiteral) {
    auto w = qb::wall_from_unix_seconds(1'673'785'845); // 2023-01-15T12:30:45Z
    // Empty format yields an empty string (strftime writes nothing).
    EXPECT_EQ(qb::format_utc(w, ""), "");
    // A format with only literal text (no conversion) passes through.
    EXPECT_EQ(qb::format_utc(w, "UTC"), "UTC");
    // %Y%m%d compact form.
    EXPECT_EQ(qb::format_utc(w, "%Y%m%d"), "20230115");
}

TEST(FormatUtcEdge, EveryInstantOfTheClockHasItsText) {
    // Past the year 9999, and before the year 0, where the clock goes there (Huly QB-1284): Microsoft's strftime ends the
    // process on such a year. The calendar arithmetic is the oracle, format_date its text.
    for (const auto at :
         {qb::wall_time::max(), qb::wall_time::min(), qb::wall_from_unix_seconds(253'402'300'799), qb::wall_from_unix_seconds(253'402'300'800),
          qb::wall_from_unix_seconds(-62'167'219'200), qb::wall_from_unix_seconds(-62'167'219'201),
          qb::wall_from_unix_seconds(-30'610'224'000)}) {
        const std::int64_t second = std::chrono::floor<std::chrono::seconds>(at.time_since_epoch()).count();
        const std::string  day    = qb::date::from_wall_time(at).to_string();
        const std::string  time   = qb::format_time_of_day((second - qb::date::from_wall_time(at).days_since_epoch() * 86400) * 1'000'000);
        EXPECT_EQ(qb::to_iso8601(at), day + 'T' + time + 'Z');
        EXPECT_EQ(qb::format_utc(at, "%F %T"), day + ' ' + time);
        EXPECT_EQ(qb::format_utc(at, "%s"), std::to_string(second));
    }
}

TEST(FormatUtcEdge, TheNumericConversionsAreTheSameOnEveryPlatform) {
    const auto afternoon = qb::wall_from_unix_seconds(1'709'500'000); // 2024-03-03T21:06:40Z, a Sunday, day 63 of a leap year
    const auto midnight  = qb::wall_from_unix_seconds(1'709'596'800); // 2024-03-05T00:00:00Z, a Tuesday
    EXPECT_EQ(qb::format_utc(afternoon, "%Y|%C|%y|%m|%d|%e|%j|%H|%I|%k|%l|%M|%S|%u|%w"), "2024|20|24|03|03| 3|063|21|09|21| 9|06|40|7|0");
    EXPECT_EQ(qb::format_utc(midnight, "%Y|%C|%y|%m|%d|%e|%j|%H|%I|%k|%l|%M|%S|%u|%w"), "2024|20|24|03|05| 5|065|00|12| 0|12|00|00|2|2");
    EXPECT_EQ(qb::format_utc(afternoon, "%F|%D|%T|%R|%%|%n|%t|"), "2024-03-03|03/03/24|21:06:40|21:06|%|\n|\t|");
    // Names are the C library's, in the program's locale: "C", which is set nowhere here.
    EXPECT_EQ(qb::format_utc(afternoon, "%a, %d %b %Y %T GMT"), "Sun, 03 Mar 2024 21:06:40 GMT");
    EXPECT_EQ(qb::format_utc(afternoon, "%A %B %p 100%% %V"), "Sunday March PM 100% 09");
}

/// The process's time zone, set for a scope and put back.
class machine_zone {
    std::optional<std::string> _before;

    static void
    set(const char *zone) {
#if defined(_WIN32)
        ::_putenv_s("TZ", zone == nullptr ? "" : zone);
        ::_tzset();
#else
        zone == nullptr ? ::unsetenv("TZ") : ::setenv("TZ", zone, 1);
        ::tzset();
#endif
    }

public:
    explicit machine_zone(const char *zone) {
        if (const char *now = std::getenv("TZ"))
            _before = now;
        set(zone);
    }
    ~machine_zone() {
        set(_before ? _before->c_str() : nullptr);
    }
    machine_zone(const machine_zone &)            = delete;
    machine_zone &operator=(const machine_zone &) = delete;
};

TEST(FormatUtcEdge, AUtcTextIsUtcWhateverTheZoneOfTheMachine) {
    // strftime takes the second of %s and the zone of %z and %Z from the machine's time zone (Huly QB-1284): five hours west of
    // UTC, the text named another instant.
    const machine_zone five_hours_west("EST5");
    const auto         afternoon = qb::wall_from_unix_seconds(1'709'500'000); // 2024-03-03T21:06:40Z
    EXPECT_EQ(qb::format_utc(afternoon, "%s"), "1709500000");
    EXPECT_EQ(qb::format_utc(qb::wall_from_unix_seconds(-1), "%s"), "-1");
    EXPECT_EQ(qb::format_utc(afternoon, "%z|%Z"), "+0000|UTC");
    // Beside a conversion that is strftime's as well.
    EXPECT_EQ(qb::format_utc(afternoon, "%a, %d %b %Y %H:%M:%S %z"), "Sun, 03 Mar 2024 21:06:40 +0000");
    EXPECT_EQ(qb::format_utc(afternoon, "%b %s %Z"), "Mar 1709500000 UTC");
    // Under C's modifiers and under a flag, which strftime reads: the zone is not the machine's either.
#if defined(_WIN32)
    for (const char *name : {"%#Z", "%EZ", "%OZ", "%#EZ", "%#OZ"})
        EXPECT_EQ(qb::format_utc(afternoon, name), "UTC") << name;
    for (const char *offset : {"%#z", "%Ez", "%Oz", "%#Ez", "%#Oz"})
        EXPECT_EQ(qb::format_utc(afternoon, offset), "+0000") << offset;
#elif defined(__GLIBC__)
    for (const char *name : {"%^Z", "%-Z", "%_Z", "%0Z", "%EZ", "%OZ"})
        EXPECT_EQ(qb::format_utc(afternoon, name), "UTC") << name;
    EXPECT_EQ(qb::format_utc(afternoon, "%#Z"), "utc");
    EXPECT_EQ(qb::format_utc(afternoon, "%5Z"), "  UTC");
    // The second under a flag or a width, which glibc counts from the machine's time.
    EXPECT_EQ(qb::format_utc(afternoon, "%-s|%_s|%^s|%Es"), "1709500000|1709500000|1709500000|1709500000");
    EXPECT_EQ(qb::format_utc(afternoon, "%15s|%015s|%0_15s"), "     1709500000|000001709500000|     1709500000");
    EXPECT_EQ(qb::format_utc(qb::wall_from_unix_seconds(-1), "%5s|%015s|%-s"), "   -1|0000000000000-1|-1");
#elif defined(__APPLE__)
    for (const char *name : {"%-Z", "%_Z", "%0Z", "%EZ", "%OZ"})
        EXPECT_EQ(qb::format_utc(afternoon, name), "UTC") << name;
    EXPECT_EQ(qb::format_utc(afternoon, "%+"), "Sun Mar  3 21:06:40 UTC 2024");
    // The offset under a flag or a modifier, which Apple's strftime reads from the process's zone, and the second, which it
    // counts from the machine's time.
    EXPECT_EQ(qb::format_utc(afternoon, "%Ez|%Oz|%0z|%-z|%_z|%E-z"), "+0000|+0000|+0000|+0|+   0|+0");
    EXPECT_EQ(qb::format_utc(afternoon, "%-s|%_s|%0s|%Es|%O_s"), "1709500000|1709500000|1709500000|1709500000|1709500000");
    EXPECT_EQ(qb::format_utc(qb::wall_from_unix_seconds(-1), "%-s"), "-1");
#endif
    EXPECT_EQ(qb::to_iso8601(afternoon), "2024-03-03T21:06:40Z");
}

TEST(FormatUtcEdge, AZoneOrASecondUnderAPrefixIsWhatTheLibraryWritesOnAMachineSetToUtc) {
    // What the C library writes for them on a machine set to UTC is asked of it here, then expected of format_utc whatever
    // the machine's zone: so the text of a program that ran in UTC is the one it had, and it has it everywhere.
    std::vector<const char *> formats{"%s", "%z", "%s %z"};
#if defined(__GLIBC__)
    // A width that the text has no room for, late in a long format: no text, and nothing written past the room there is.
    static const std::string no_room = std::string(400, 'x') + "%127s";
    formats.push_back(no_room.c_str());
    formats.insert(formats.end(), {"%-s",   "%_s",   "%0s",  "%^s",   "%#s",   "%Es",    "%Os",    "%5s",    "%15s",      "%_15s",
                                   "%-15s", "%015s", "%_5s", "%-_s",  "%_-s",  "%0_15s", "%_015s", "%-015s", "%0-15s",    "%^15s",
                                   "%#15s", "%15Es", "%-Es", "%E15s", "%127s", "%128s",  "%-z",    "%_z",    "%0z",       "%^z",
                                   "%#z",   "%Ez",   "%Oz",  "%8z",   "%_8z",  "%-8z",   "%08z",   "%-Ez",   "%a %-s %-z"});
#elif defined(__APPLE__)
    formats.insert(formats.end(), {"%-s",  "%_s",  "%0s",  "%Es",  "%Os",  "%-Es", "%E_s", "%O0s", "%-z", "%_z", "%0z", "%Ez",       "%Oz",
                                   "%-Ez", "%E-z", "%O_z", "%_Oz", "%-_z", "%EOz", "%--z", "%0-z", "%5s", "%^s", "%#z", "%a %-s %-z"});
#endif
#if !defined(_WIN32)
    for (const std::int64_t second :
         {std::int64_t{1'709'500'000}, std::int64_t{-1}, std::int64_t{0}, std::int64_t{42}, std::int64_t{-86'400'123},
          std::int64_t{1'720'000'000}}) {
        const auto               at = qb::wall_from_unix_seconds(second);
        std::vector<std::string> at_utc;
        {
            const machine_zone utc("UTC0");
            const auto         t = static_cast<std::time_t>(second);
            std::tm            tm{};
            ASSERT_NE(::gmtime_r(&t, &tm), nullptr);
            for (const char *format : formats) {
                std::array<char, qb::detail::utc_text_max + 1> text;
                at_utc.emplace_back(text.data(), std::strftime(text.data(), text.size(), format, &tm));
                EXPECT_EQ(qb::format_utc(at, format), at_utc.back()) << format << " of " << second << ", the machine in UTC";
            }
        }
        for (const char *zone : {"EST5", "XYZ-3:30", "AEST-10AEDT,M10.1.0,M4.1.0/3"}) {
            const machine_zone elsewhere(zone);
            for (std::size_t i = 0; i < formats.size(); ++i)
                EXPECT_EQ(qb::format_utc(at, formats[i]), at_utc[i]) << formats[i] << " of " << second << ", the machine in " << zone;
        }
    }
#endif
}

TEST(FormatUtcEdge, APrefixIsReadAsEachCLibraryReadsIt) {
    using reader = qb::detail::strftime_reader;
    struct row {
        reader           library;
        std::string_view text;
        std::size_t      past; // characters read before the letter
        char             pad;
        std::size_t      width;
    };
    for (const row &expected : {
             row{reader::microsoft, "z", 0, '\0', 0},   row{reader::microsoft, "#z", 1, '\0', 0},
             row{reader::microsoft, "Ez", 1, '\0', 0},  row{reader::microsoft, "#OZ", 2, '\0', 0},
             row{reader::microsoft, "E#z", 1, '\0', 0}, row{reader::microsoft, "##z", 1, '\0', 0},
             row{reader::microsoft, "EOz", 1, '\0', 0}, row{reader::microsoft, "-z", 0, '\0', 0},
             row{reader::microsoft, "5z", 0, '\0', 0},  row{reader::microsoft, "#", 1, '\0', 0},
             row{reader::microsoft, "", 0, '\0', 0},    row{reader::glibc, "s", 0, '\0', 0},
             row{reader::glibc, "-s", 1, '-', 0},       row{reader::glibc, "_s", 1, '_', 0},
             row{reader::glibc, "0s", 1, '0', 0},       row{reader::glibc, "^s", 1, '\0', 0},
             row{reader::glibc, "#s", 1, '\0', 0},      row{reader::glibc, "-_s", 2, '_', 0},
             row{reader::glibc, "_-s", 2, '-', 0},      row{reader::glibc, "^_#s", 3, '_', 0},
             row{reader::glibc, "0_15s", 4, '_', 15},   row{reader::glibc, "_015s", 4, '0', 15},
             row{reader::glibc, "015s", 3, '0', 15},    row{reader::glibc, "105s", 3, '\0', 105},
             row{reader::glibc, "15Es", 3, '\0', 15},   row{reader::glibc, "E15s", 1, '\0', 0},
             row{reader::glibc, "EOs", 1, '\0', 0},     row{reader::glibc, "+s", 0, '\0', 0},
             row{reader::glibc, "127s", 3, '\0', 127},  row{reader::glibc, "99999999999999999999999s", 23, '\0', 128},
             row{reader::glibc, "-", 1, '-', 0},        row{reader::apple, "s", 0, '\0', 0},
             row{reader::apple, "-s", 1, '-', 0},       row{reader::apple, "E_s", 2, '_', 0},
             row{reader::apple, "-Ez", 2, '-', 0},      row{reader::apple, "O0z", 2, '0', 0},
             row{reader::apple, "-_z", 1, '-', 0},      row{reader::apple, "EOz", 1, '\0', 0},
             row{reader::apple, "--z", 1, '-', 0},      row{reader::apple, "0-z", 1, '0', 0},
             row{reader::apple, "-E_z", 2, '-', 0},     row{reader::apple, "5s", 0, '\0', 0},
             row{reader::apple, "^s", 0, '\0', 0},      row{reader::apple, "#z", 0, '\0', 0},
             row{reader::other, "-s", 0, '\0', 0},      row{reader::other, "Ez", 0, '\0', 0},
             row{reader::other, "#z", 0, '\0', 0},
         }) {
        const auto read = qb::detail::read_strftime_prefix(expected.library, expected.text.data(), expected.text.data() + expected.text.size());
        const auto who  = static_cast<int>(expected.library);
        EXPECT_EQ(static_cast<std::size_t>(read.letter - expected.text.data()), expected.past) << who << ' ' << expected.text;
        EXPECT_EQ(read.pad, expected.pad) << who << ' ' << expected.text;
        EXPECT_EQ(read.width, expected.width) << who << ' ' << expected.text;
    }
    // Every character a grammar above reads first begins a prefix, and no letter but the two modifiers does: format_utc looks
    // for a prefix after those only.
    for (const char letter : std::string_view{"abcdefghijklmnopqrstuvwxyzABCDFGHIJKLMNPQRSTUVWXYZ"})
        EXPECT_FALSE(qb::detail::begins_a_prefix(letter)) << letter;
    for (const char other : std::string_view{"#-_^0123456789EO"})
        EXPECT_TRUE(qb::detail::begins_a_prefix(other)) << other;
    for (const reader library : {reader::microsoft, reader::glibc, reader::apple, reader::other})
        for (int c = 1; c < 128; ++c) {
            const char one[2]   = {static_cast<char>(c), 'z'};
            const bool prefixed = qb::detail::read_strftime_prefix(library, one, one + 2).letter != one;
            EXPECT_TRUE(!prefixed || qb::detail::begins_a_prefix(one[0])) << static_cast<int>(library) << ' ' << c;
        }
    // Which conversions a library takes from the machine's zone under a prefix, whatever the broken-down time says.
    using qb::detail::zone_read_under_a_prefix;
    for (const char letter : std::string_view{"zZsaYdc%"}) {
        EXPECT_EQ(zone_read_under_a_prefix(reader::microsoft, letter), letter == 'z' || letter == 'Z') << letter;
        EXPECT_EQ(zone_read_under_a_prefix(reader::apple, letter), letter == 'z' || letter == 's') << letter;
        EXPECT_EQ(zone_read_under_a_prefix(reader::glibc, letter), letter == 's') << letter;
        EXPECT_FALSE(zone_read_under_a_prefix(reader::other, letter)) << letter;
    }
    // What is written under one, library by library, for an instant after the epoch and one before.
    const auto written = [](reader library, std::string_view text, std::int64_t second) {
        std::array<char, 160> to;
        const auto            prefix = qb::detail::read_strftime_prefix(library, text.data(), text.data() + text.size());
        return std::string(to.data(), qb::detail::put_utc_under_a_prefix(to.data(), prefix, second));
    };
    EXPECT_EQ(written(reader::microsoft, "#Ez", 42), "+0000");
    EXPECT_EQ(written(reader::microsoft, "#Z", 42), "UTC");
    EXPECT_EQ(written(reader::apple, "Ez", 42), "+0000");
    EXPECT_EQ(written(reader::apple, "0z", 42), "+0000");
    EXPECT_EQ(written(reader::apple, "-z", 42), "+0");
    EXPECT_EQ(written(reader::apple, "E_z", 42), "+   0");
    EXPECT_EQ(written(reader::apple, "-Es", -42), "-42");
    EXPECT_EQ(written(reader::glibc, "-s", 42), "42");
    EXPECT_EQ(written(reader::glibc, "5s", 42), "   42");
    EXPECT_EQ(written(reader::glibc, "-5s", 42), "   42");
    EXPECT_EQ(written(reader::glibc, "05s", -42), "00-42");
    EXPECT_EQ(written(reader::glibc, "0_5s", -42), "  -42");
    EXPECT_EQ(written(reader::glibc, "2s", 1'709'500'000), "1709500000");
    EXPECT_EQ(written(reader::glibc, "127s", 7), std::string(126, ' ') + '7');
    EXPECT_EQ(written(reader::glibc, "s", std::numeric_limits<std::int64_t>::min()), "-9223372036854775808");
    // A width of more than the text may hold is no text, as strftime's would not fit.
    static constexpr std::string_view too_wide = "128s";
    static_assert(qb::detail::read_strftime_prefix(reader::glibc, too_wide.data(), too_wide.data() + too_wide.size()).width
                  == qb::detail::utc_text_max + 1);
    static constexpr std::string_view padded = "_015Es";
    static_assert(qb::detail::read_strftime_prefix(reader::glibc, padded.data(), padded.data() + padded.size()).width == 15);
    static_assert(qb::detail::read_strftime_prefix(reader::glibc, padded.data(), padded.data() + padded.size()).pad == '0');
    static_assert(*qb::detail::read_strftime_prefix(reader::apple, padded.data(), padded.data() + padded.size()).letter == '0');
}

TEST(FormatUtcEdge, TooLongATextIsEmpty) {
    const auto        at = qb::wall_from_unix_seconds(1'673'785'845);
    const std::string literal(127, 'x');
    EXPECT_EQ(qb::format_utc(at, literal), literal);
    EXPECT_EQ(qb::format_utc(at, literal + 'x'), "");
    EXPECT_EQ(qb::format_utc(at, literal.substr(4) + "%Y"), literal.substr(4) + "2023");
    EXPECT_EQ(qb::format_utc(at, literal.substr(3) + "%Y"), "");
    EXPECT_EQ(qb::format_utc(at, literal.substr(3) + "%a"), literal.substr(3) + "Sun"); // through the C library
    EXPECT_EQ(qb::format_utc(at, literal.substr(2) + "%a"), "");
    EXPECT_EQ(qb::format_utc(at, std::string(100'000, 'x')), "");
    EXPECT_EQ(qb::format_utc(at, "%a" + std::string(100'000, 'x')), "");
    std::string percents;
    for (int i = 0; i < 127; ++i)
        percents += "%%";
    EXPECT_EQ(qb::format_utc(at, percents), std::string(127, '%')); // the text is what is measured, not the format
    EXPECT_EQ(qb::format_utc(at, percents + '%' + '%'), "");
    EXPECT_EQ(qb::format_utc(at, percents.substr(6) + "%a"), std::string(124, '%') + "Sun");
    // The text of a format is read up to its first null, as strftime reads it.
    EXPECT_EQ(qb::format_utc(at, std::string_view("%Y\0%m", 5)), "2023");
    // And up to the end of its view: the letter that follows a prefix cut there is not read.
    for (const std::string_view whole : {"%-s", "%Es", "%-z", "%Ez", "%#z", "%#Z", "%05s", "%15s"}) {
        const std::string_view cut = whole.substr(0, whole.size() - 1);
        EXPECT_EQ(qb::format_utc(at, cut), qb::format_utc(at, std::string(cut))) << whole;
    }
}

TEST(FormatUtcEdge, WhatMicrosoftsStrftimeRefusesIsNotGivenToIt) {
    using qb::detail::windows_strftime_returns;
    for (const char c : std::string_view{"aAbBcCdDeFgGhHIjmMnprRStTuUVwWxXyYzZ%"}) {
        EXPECT_TRUE(windows_strftime_returns(std::string{'x', '%', c, 'y'}, 2024)) << c;
        EXPECT_TRUE(windows_strftime_returns(std::string{'%', '#', c}, 2024)) << c;
        for (const char modifier : {'E', 'O'}) {
            EXPECT_TRUE(windows_strftime_returns(std::string{'%', modifier, c}, 2024)) << modifier << c;
            EXPECT_TRUE(windows_strftime_returns(std::string{'%', '#', modifier, c}, 2024)) << '#' << modifier << c;
        }
    }
    // Known to glibc and to macOS, or to nobody.
    for (const char *refused : {"%s",  "%k",  "%l",  "%P",  "%E", "%O", "%#E", "%EE",  "%EO", "%OE",  "%E#x",
                                "%Ek", "%-d", "%_d", "%5Y", "%N", "%f", "%",   "ok %", "%#",  "%##d", "%Y %k"})
        EXPECT_FALSE(windows_strftime_returns(refused, 2024)) << refused;
    EXPECT_FALSE(windows_strftime_returns("%G", 0)); // its first of January is of the year -1's last week
    EXPECT_TRUE(windows_strftime_returns("%c", 1));
    EXPECT_TRUE(windows_strftime_returns("%c", 9999));
    EXPECT_FALSE(windows_strftime_returns("%c", -1));
    EXPECT_FALSE(windows_strftime_returns("%c", 10000));
    EXPECT_TRUE(windows_strftime_returns("", 2024));
#if defined(_WIN32)
    // The process is still here to say so.
    const auto year_10000 = qb::wall_from_unix_seconds(253'402'300'800);
    EXPECT_EQ(qb::format_utc(year_10000, "%A %Y"), "");
    EXPECT_EQ(qb::format_utc(qb::wall_from_unix_seconds(0), "%P"), "");
    EXPECT_EQ(qb::format_utc(qb::wall_from_unix_seconds(0), "%A %Ek"), "");
    EXPECT_EQ(qb::format_utc(qb::wall_from_unix_seconds(0), "%Q"), "");
    EXPECT_EQ(qb::format_utc(qb::wall_from_unix_seconds(0), "%"), "");
#endif
}

TEST(FormatUtcEdge, CsModifiersChangeNothingInTheCLocale) {
    // C lets an E or an O stand before the letter, for a locale's other calendar or digits; the C locale has none. Every library
    // reads them, Microsoft's too, and each conversion C allows them on reads as it does without.
    const auto at = qb::wall_from_unix_seconds(1'735'048'800); // 2024-12-24T14:00:00Z
    EXPECT_EQ(qb::format_utc(at, "%EY-%Om-%Od %OH:%OM:%OS"), "2024-12-24 14:00:00");
    for (const char c : std::string_view{"cCxXyY"})
        EXPECT_EQ(qb::format_utc(at, std::string{'%', 'E', c}), qb::format_utc(at, std::string{'%', c})) << c;
    for (const char c : std::string_view{"deHImMSuUVwWy"})
        EXPECT_EQ(qb::format_utc(at, std::string{'%', 'O', c}), qb::format_utc(at, std::string{'%', c})) << c;
}

TEST(FormatUtcEdge, PreEpochSubSecondInstantIsLabelledWithTheSecondContainingIt) {
    // Huly QB-284: a calendar label is the second CONTAINING the instant -- a floor. format_utc took
    // unix_seconds(), which truncates toward zero, so every pre-epoch sub-second instant printed the NEXT second.
    EXPECT_EQ(qb::to_iso8601(qb::wall_from_unix_millis(-500)), "1969-12-31T23:59:59Z");
    EXPECT_EQ(qb::to_iso8601(qb::wall_from_unix_millis(-1500)), "1969-12-31T23:59:58Z");
    // Controls: a positive sub-second instant and an exact pre-epoch second.
    EXPECT_EQ(qb::to_iso8601(qb::wall_from_unix_millis(500)), "1970-01-01T00:00:00Z");
    EXPECT_EQ(qb::to_iso8601(qb::wall_from_unix_seconds(-1)), "1969-12-31T23:59:59Z");
    // The scalar keeps its truncation (pinned in UnixScalarsEdge): only the calendar label floors.
    EXPECT_EQ(qb::unix_seconds(qb::wall_from_unix_millis(-500)), 0);
}

TEST(ParseUtcEdge, PartialAndTrailingGarbage) {
    // get_time fills what it can; a format that matches a prefix succeeds and the
    // unmatched tail is ignored by the stream (no fail bit on leftover input).
    auto only_date = qb::parse_utc("2023-01-15", "%Y-%m-%d");
    ASSERT_TRUE(only_date.has_value());
    // Time fields default to 0 -> midnight UTC.
    EXPECT_EQ(qb::to_iso8601(*only_date), "2023-01-15T00:00:00Z");

    // A format that cannot match at all -> nullopt.
    EXPECT_FALSE(qb::parse_utc("", "%Y-%m-%dT%H:%M:%SZ").has_value());
    EXPECT_FALSE(qb::parse_utc("not-a-date", "%Y-%m-%d").has_value());

    // Pre-epoch parse round-trips through the integer timegm (no -1 sentinel
    // collision: 1969-12-31T23:59:59Z is exactly unix -1).
    auto preneg = qb::parse_utc("1969-12-31T23:59:59Z", "%Y-%m-%dT%H:%M:%SZ");
    ASSERT_TRUE(preneg.has_value());
    EXPECT_EQ(qb::unix_seconds(*preneg), -1);
}

// ---------------------------------------------------------------------------
// ScopedTimer::restart() + the inactive-stop() early return — the two lines the
// happy-path ScopedTimer test (time.cpp) never reaches. Deterministic: no sleep,
// so the measured spans may be ~0 but the control flow (fire-once, inert
// second stop, re-arm) is exact.
// ---------------------------------------------------------------------------

TEST(ScopedTimerEdge, RestartRearmsAndSecondStopIsInertReturningStoredSpan) {
    int          calls    = 0;
    qb::duration cb_value = qb::duration::min();
    // Declaration order matters: `timer` is declared last, so it is destroyed FIRST at scope exit
    // (reverse order) while `calls`/`cb_value` are still alive for the dtor's callback.
    qb::ScopedTimer timer([&](qb::duration d) {
        ++calls;
        cb_value = d;
    });

    // First explicit stop(): fires the callback exactly once and returns a non-negative span.
    const auto first = timer.stop();
    EXPECT_EQ(calls, 1) << "stop() fires the callback once";
    EXPECT_GE(first.count(), 0);
    EXPECT_EQ(cb_value.count(), first.count()) << "the callback receives the measured span";

    // A second stop() while inactive takes the `if (!_active) return _elapsed;` early return: it
    // returns the STORED span unchanged and does NOT fire the callback again.
    const auto second = timer.stop();
    EXPECT_EQ(second.count(), first.count()) << "an inactive stop() returns the stored elapsed span";
    EXPECT_EQ(calls, 1) << "the callback must not fire again on an already-stopped timer";

    // restart() re-arms the timer: elapsed() reads the live monotonic delta again (non-negative).
    timer.restart();
    EXPECT_GE(timer.elapsed().count(), 0) << "restart() makes elapsed() a live measure again";
    const auto rearmed = timer.stop();
    EXPECT_EQ(calls, 2) << "restart() must re-arm callback delivery";
    EXPECT_EQ(cb_value, rearmed);
    EXPECT_EQ(timer.stop(), rearmed);
    EXPECT_EQ(calls, 2);
}

// ---------------------------------------------------------------------------
// qb::date::today() + to_sys_days() — the two date accessors the happy-path
// file never calls. today() is from_wall_time(wall_now()); to_sys_days()
// exposes the underlying std::chrono::sys_days.
// ---------------------------------------------------------------------------

TEST(DateEdge, TodayAndToSysDaysAccessors) {
    const auto today = qb::date::today();
    // A plausible modern date: strictly after 2020-01-01 (day 18262), consistent with the
    // wall-clock assumptions the companion file already makes.
    EXPECT_GT(today.days_since_epoch(), 18262) << "today must be after 2020-01-01 (epoch day 18262)";

    // to_sys_days() epoch-day count equals days_since_epoch(); reconstructing a date from it
    // round-trips to an equal value.
    EXPECT_EQ(today.to_sys_days().time_since_epoch().count(), today.days_since_epoch());
    EXPECT_EQ(qb::date{today.to_sys_days()}, today);

    // today() and a fresh from_wall_time(wall_now()) computed here must be the same UTC calendar
    // day, or exactly one day apart if UTC midnight ticks between the two clock reads (via_wall is
    // read second, so the gap is 0 or +1).
    const auto via_wall = qb::date::from_wall_time(qb::wall_now());
    const auto gap      = via_wall - today; // std::chrono::days
    EXPECT_GE(gap.count(), 0);
    EXPECT_LE(gap.count(), 1) << "today() and a fresh from_wall_time(now) differ by at most a midnight tick";
}

} // namespace
