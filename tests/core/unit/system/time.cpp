/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/system/time.cpp
 * @brief The qb canonical time vocabulary (`qb/system/time.h`) — pure value/calendar logic.
 *
 * Owns `qb::duration` / `qb::mono_time` / `qb::wall_time`, the unix-epoch helpers, UTC
 * format/parse, the portable integer calendar core (`days_from_civil` / `safe_gmtime` /
 * `safe_timegm`), the scoped timers, the TSC counter, the libev seam, and the civil value
 * types (`qb::date` / `time_of_day` / `time_of_day_tz` / `calendar_interval`). NO engine,
 * NO daemon: every assertion is against a ground-truth anchor (PG epoch 10957, Apollo-11
 * instant, 9999-12-31) or an exact inverse round-trip, never a self-echo.
 *
 * Timing-floor hardening: the three cases that observe wall-clock progress after a sleep
 * (`MonoTime`, `ScopedTimer`, `LogTimer`) keep their *deterministic* teeth unconditionally —
 * the monotonic clock strictly advances, the scope callback fires, elapsed() is positive — and
 * gate only the tight "≥ slept-minus-slack ms" lower bound behind QB_UNIT_UNDER_SANITIZER,
 * because a sanitized / heavily-loaded run can make `sleep_for` return measurably short or
 * stretch scheduling latency. The deadline-bounded assertions never hang: they assert a value
 * and return, with the ctest TIMEOUT as the only backstop.
 *
 * Added over the original: the `from_iso8601` fractional-seconds contract (the instant parser
 * rejects sub-second precision — that lives on the time-of-day path), the `:60` second
 * normalization vs the `:61` / minute-`:60` rejection boundary, and a `format/parse_time_of_day`
 * fractional round-trip.
 */

#include <chrono>
#include <thread>

#include <gtest/gtest.h>
#include <qb/system/time.h>

// True on an ASan/TSan/MSan build (clang __has_feature; GCC __SANITIZE_* fallbacks). Used to
// relax the wall-clock LOWER bounds — sanitizer instrumentation perturbs sleep/scheduling — while
// keeping the deterministic ordering/firing invariants live on every build.
#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
#define QB_UNIT_UNDER_SANITIZER 1
#endif
#endif
#if !defined(QB_UNIT_UNDER_SANITIZER) && (defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__))
#define QB_UNIT_UNDER_SANITIZER 1
#endif
#if !defined(QB_UNIT_UNDER_SANITIZER)
#define QB_UNIT_UNDER_SANITIZER 0
#endif

using namespace std::chrono_literals;

namespace {

// ---------------------------------------------------------------------------
// qb::duration (== std::chrono::nanoseconds)
// ---------------------------------------------------------------------------

TEST(Duration, DefaultAndExplicit) {
    qb::duration d{};
    EXPECT_EQ(d.count(), 0);

    qb::duration d1 = std::chrono::nanoseconds(1'000'000'000); // 1s
    EXPECT_EQ(std::chrono::duration_cast<std::chrono::seconds>(d1).count(), 1);
    EXPECT_EQ(std::chrono::duration_cast<std::chrono::milliseconds>(d1).count(), 1000);
    EXPECT_EQ(d1.count(), 1'000'000'000);
}

TEST(Duration, ImplicitFromCoarserLiterals) {
    // A coarser chrono literal converts to ns implicitly and losslessly.
    qb::duration d = 30s;
    EXPECT_EQ(std::chrono::duration_cast<std::chrono::seconds>(d).count(), 30);
    d = 100ms;
    EXPECT_EQ(d.count(), 100'000'000);
    d = 5us;
    EXPECT_EQ(d.count(), 5'000);
    d = 7ns;
    EXPECT_EQ(d.count(), 7);
}

TEST(Duration, Arithmetic) {
    qb::duration a = 1s, b = 500ms;
    EXPECT_EQ((a + b).count(), 1'500'000'000);
    EXPECT_EQ((a - b).count(), 500'000'000);
    EXPECT_EQ((b * 2).count(), 1'000'000'000);
    EXPECT_EQ((3 * b).count(), 1'500'000'000);
    EXPECT_EQ((a / 2).count(), 500'000'000);
    EXPECT_EQ((-a).count(), -1'000'000'000);

    qb::duration c = 1s;
    c += 500ms;
    EXPECT_EQ(c.count(), 1'500'000'000);
    c -= 500ms;
    EXPECT_EQ(c.count(), 1'000'000'000);
}

TEST(Duration, Comparison) {
    qb::duration a = 1s, b = 500ms, c = 1s;
    EXPECT_EQ(a, c);
    EXPECT_NE(a, b);
    EXPECT_LT(b, a);
    EXPECT_GT(a, b);
    EXPECT_LE(a, c);
    EXPECT_GE(a, c);
}

TEST(Duration, ChronoInterop) {
    qb::duration d = 2min;
    EXPECT_EQ(std::chrono::duration_cast<std::chrono::minutes>(d).count(), 2);
    EXPECT_EQ(std::chrono::duration_cast<std::chrono::seconds>(d).count(), 120);

    std::chrono::milliseconds ms = std::chrono::duration_cast<std::chrono::milliseconds>(d);
    EXPECT_EQ(ms.count(), 120'000);
}

// ---------------------------------------------------------------------------
// Instants: qb::mono_time / qb::wall_time
// ---------------------------------------------------------------------------

TEST(MonoTime, NowAdvancesMonotonically) {
    auto t0 = qb::mono_now();
    // Deterministic teeth: the monotonic clock must STRICTLY advance between two reads with a
    // sleep between them, on every build. (Two back-to-back reads could in theory be equal at
    // coarse resolution; the sleep makes strict advance guaranteed.)
    std::this_thread::sleep_for(10ms);
    auto t1 = qb::mono_now();
    EXPECT_GT(t1, t0) << "mono_now() must advance across a 10ms sleep";
    // It must never run backwards.
    EXPECT_GE(t1, t0);
    // The "≥ slept-minus-slack" floor is the only wall-clock-sensitive part; a sanitized run can
    // make sleep_for return short, so gate just this lower bound.
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
#if !QB_UNIT_UNDER_SANITIZER
    EXPECT_GE(elapsed_ms, 9) << "10ms sleep should advance the mono clock by ~10ms";
#endif
    // Generous upper sanity bound (an absurd value would signal a units/overflow bug, not a
    // scheduling hiccup) — wide enough never to flake under load.
    EXPECT_LT(elapsed_ms, 60'000) << "a 10ms sleep must not register as minutes";
}

TEST(WallTime, NowAndUnixHelpers) {
    auto w = qb::wall_now();
    EXPECT_GT(qb::unix_seconds(w), 1'600'000'000); // strictly after 2020-09
    EXPECT_EQ(qb::unix_millis(w) / 1000, qb::unix_seconds(w));
    EXPECT_EQ(qb::unix_micros(w) / 1'000'000, qb::unix_seconds(w));
    EXPECT_EQ(qb::unix_nanos(w) / 1'000'000'000, qb::unix_seconds(w));
}

TEST(WallTime, ArithmeticWithDuration) {
    // Note: wall_time's own resolution is implementation-defined (microseconds on
    // libc++), so adding a coarser-or-equal duration keeps it a wall_time, and the
    // difference of two wall_times is measured in that resolution. Assert in ms to
    // stay precision-independent.
    auto          base  = qb::wall_from_unix_seconds(1000);
    qb::wall_time later = base + std::chrono::milliseconds(500); // +0.5s
    EXPECT_EQ(qb::unix_seconds(later), 1000);
    EXPECT_EQ(std::chrono::duration_cast<std::chrono::milliseconds>(later - base).count(), 500);

    auto t = qb::wall_from_unix_seconds(60);
    EXPECT_EQ(qb::unix_seconds(t), 60);
}

TEST(WallTime, RoundTripUnixSeconds) {
    // 2023-01-15T12:30:45Z
    auto w = qb::wall_from_unix_seconds(1'673'785'845);
    EXPECT_EQ(qb::unix_seconds(w), 1'673'785'845);
}

// ---------------------------------------------------------------------------
// UTC formatting / parsing
// ---------------------------------------------------------------------------

TEST(Format, Iso8601AndCustom) {
    auto w = qb::wall_from_unix_seconds(1'673'785'845); // 2023-01-15T12:30:45Z
    EXPECT_EQ(qb::to_iso8601(w), "2023-01-15T12:30:45Z");
    EXPECT_EQ(qb::format_utc(w, "%Y-%m-%d"), "2023-01-15");
}

TEST(Parse, Iso8601AndCustom) {
    auto a = qb::from_iso8601("2023-01-15T12:30:45Z");
    ASSERT_TRUE(a.has_value());
    EXPECT_EQ(qb::unix_seconds(*a), 1'673'785'845);

    auto b = qb::parse_utc("2023/01/15 12:30:45", "%Y/%m/%d %H:%M:%S");
    ASSERT_TRUE(b.has_value());
    EXPECT_EQ(qb::unix_seconds(*b), 1'673'785'845);

    EXPECT_FALSE(qb::from_iso8601("invalid-date").has_value());
    EXPECT_FALSE(qb::parse_utc("invalid-date", "%Y-%m-%d").has_value());
}

TEST(Parse, Iso8601UtcRoundTrip) {
    // Regression: from_iso8601() must parse the trailing 'Z' as UTC (timegm),
    // not local time (mktime) — otherwise the value is off by the host timezone
    // offset on any non-UTC machine and this round-trip would print a shifted
    // hour. to_iso8601() emits UTC.
    auto tp = qb::from_iso8601("2023-01-15T12:30:45Z");
    ASSERT_TRUE(tp.has_value());
    EXPECT_EQ(qb::to_iso8601(*tp), "2023-01-15T12:30:45Z");
}

TEST(Parse, Iso8601RejectsFractionalSeconds) {
    // Contract: the *instant* parser uses the exact "%Y-%m-%dT%H:%M:%SZ" format. `%S` reads only
    // whole seconds, so a sub-second suffix leaves the literal 'Z' unmatched -> nullopt. Sub-second
    // precision is a property of the time-of-day path (parse_time_of_day), not the instant path;
    // this pins the boundary so a future "be lenient" change is a conscious decision, not a
    // silent truncation.
    EXPECT_FALSE(qb::from_iso8601("2023-01-15T12:30:45.123Z").has_value());
    // The whole-second form remains accepted.
    EXPECT_TRUE(qb::from_iso8601("2023-01-15T12:30:45Z").has_value());
}

TEST(Parse, Iso8601SecondSixtyNormalizesButSixtyOneRejects) {
    // Second 60 carries into the next minute, including at the end of a day.
    // The parser does not consult a table of leap seconds.
    // Here 12:30:60 becomes 12:31:00.
    auto sixty = qb::from_iso8601("2023-01-15T12:30:60Z");
    ASSERT_TRUE(sixty.has_value());
    EXPECT_EQ(qb::to_iso8601(*sixty), "2023-01-15T12:31:00Z");
    // ":61" is out of %S's range -> hard reject (no silent wrap).
    EXPECT_FALSE(qb::from_iso8601("2023-01-15T12:30:61Z").has_value());
    // A minute of ":60" is out of %M's 0..59 range -> reject (only seconds get the leap slot).
    EXPECT_FALSE(qb::from_iso8601("2023-01-15T12:60:30Z").has_value());
}

TEST(Parse, TimeOfDayFractionalRoundTrip) {
    // The time-of-day path DOES carry sub-second precision: a 6-digit fractional field is
    // so many microseconds, and format_time_of_day re-emits it (only when non-zero).
    auto us = qb::parse_time_of_day("14:30:45.123456");
    ASSERT_TRUE(us.has_value());
    EXPECT_EQ(*us, ((14 * 3600 + 30 * 60 + 45) * 1'000'000LL) + 123456);
    EXPECT_EQ(qb::format_time_of_day(*us), "14:30:45.123456");
    // No fractional part round-trips to the bare HH:MM:SS form (fraction emitted only when > 0).
    auto whole = qb::parse_time_of_day("08:09:10");
    ASSERT_TRUE(whole.has_value());
    EXPECT_EQ(qb::format_time_of_day(*whole), "08:09:10");
}

// ---------------------------------------------------------------------------
// Portable UTC calendar conversions (safe_gmtime / safe_timegm / civil math).
// Pure integer, thread-safe, valid for all time_t including negative (pre-1970)
// — the cases the Windows CRT gmtime_s / _mkgmtime reject.
// ---------------------------------------------------------------------------

TEST(Calendar, DaysFromCivilKnownAnchors) {
    using qb::detail::days_from_civil;
    EXPECT_EQ(days_from_civil(1970, 1, 1), 0);      // Unix epoch
    EXPECT_EQ(days_from_civil(1969, 12, 31), -1);   // day before the epoch
    EXPECT_EQ(days_from_civil(2000, 1, 1), 10957);  // PostgreSQL epoch offset
    EXPECT_EQ(days_from_civil(1900, 1, 1), -25567); // 70y before, with the 1900 non-leap
}

TEST(Calendar, CivilFromDaysRoundTrip) {
    // Round-trip every day across ~600 years straddling the epoch.
    for (std::int64_t day = -100000; day <= 120000; day += 7) {
        const auto c = qb::detail::civil_from_days(day);
        EXPECT_EQ(qb::detail::days_from_civil(c.year, c.month, c.day), day) << "day=" << day;
    }
    const auto epoch = qb::detail::civil_from_days(0);
    EXPECT_EQ(epoch.year, 1970);
    EXPECT_EQ(epoch.month, 1u);
    EXPECT_EQ(epoch.day, 1u);
    const auto before = qb::detail::civil_from_days(-1);
    EXPECT_EQ(before.year, 1969);
    EXPECT_EQ(before.month, 12u);
    EXPECT_EQ(before.day, 31u);
}

TEST(Calendar, SafeGmtimeKnownFields) {
    std::tm tm{};
    ASSERT_TRUE(qb::safe_gmtime(0, tm)); // 1970-01-01T00:00:00Z, a Thursday
    EXPECT_EQ(tm.tm_year, 70);
    EXPECT_EQ(tm.tm_mon, 0);
    EXPECT_EQ(tm.tm_mday, 1);
    EXPECT_EQ(tm.tm_hour, 0);
    EXPECT_EQ(tm.tm_wday, 4); // Thursday
    EXPECT_EQ(tm.tm_yday, 0);

    ASSERT_TRUE(qb::safe_gmtime(1'673'785'845, tm)); // 2023-01-15T12:30:45Z, a Sunday
    EXPECT_EQ(tm.tm_year, 123);
    EXPECT_EQ(tm.tm_mon, 0);
    EXPECT_EQ(tm.tm_mday, 15);
    EXPECT_EQ(tm.tm_hour, 12);
    EXPECT_EQ(tm.tm_min, 30);
    EXPECT_EQ(tm.tm_sec, 45);
    EXPECT_EQ(tm.tm_wday, 0);  // Sunday
    EXPECT_EQ(tm.tm_yday, 14); // 0-indexed from Jan 1
}

TEST(Calendar, SafeGmtimePreEpochFields) {
    std::tm tm{};
    ASSERT_TRUE(qb::safe_gmtime(-1, tm)); // 1969-12-31T23:59:59Z, a Wednesday
    EXPECT_EQ(tm.tm_year, 69);
    EXPECT_EQ(tm.tm_mon, 11);
    EXPECT_EQ(tm.tm_mday, 31);
    EXPECT_EQ(tm.tm_hour, 23);
    EXPECT_EQ(tm.tm_min, 59);
    EXPECT_EQ(tm.tm_sec, 59);
    EXPECT_EQ(tm.tm_wday, 3);   // Wednesday
    EXPECT_EQ(tm.tm_yday, 364); // 1969 is not a leap year
}

TEST(Calendar, SafeGmtimeTimegmRoundTrip) {
    // The whole point: exact round-trip across negative (pre-1970), zero, modern
    // and far-future instants — identical on every platform.
    const std::int64_t samples[] = {
        -62135596800LL, // 0001-01-01T00:00:00Z
        -2208988800LL,  // 1900-01-01T00:00:00Z
        -14182940LL,    // 1969-07-20T20:17:40Z (Apollo 11)
        -1LL,           // 1969-12-31T23:59:59Z
        0LL,            // 1970-01-01T00:00:00Z
        1LL,
        1'673'785'845LL,
        4'102'444'800LL,   // 2100-01-01T00:00:00Z
        253'402'300'799LL, // 9999-12-31T23:59:59Z
    };
    for (std::int64_t s : samples) {
        std::tm tm{};
        ASSERT_TRUE(qb::safe_gmtime(static_cast<std::time_t>(s), tm)) << "s=" << s;
        EXPECT_EQ(static_cast<std::int64_t>(qb::safe_timegm(tm)), s) << "s=" << s;
    }
}

TEST(Calendar, LeapYearBoundaries) {
    // 2000 is a leap year (divisible by 400), 1900 is not (divisible by 100).
    EXPECT_EQ(qb::detail::days_from_civil(2000, 2, 29) + 1, qb::detail::days_from_civil(2000, 3, 1));
    EXPECT_EQ(qb::detail::days_from_civil(1900, 2, 28) + 1, qb::detail::days_from_civil(1900, 3, 1));
    EXPECT_EQ(qb::detail::days_from_civil(2024, 2, 29) + 1, qb::detail::days_from_civil(2024, 3, 1));
    std::tm tm{};
    ASSERT_TRUE(qb::safe_gmtime(qb::safe_timegm([] {
                                    std::tm t{};
                                    t.tm_year = 100;
                                    t.tm_mon  = 1;
                                    t.tm_mday = 29;
                                    return t;
                                }()),
                                tm));
    EXPECT_EQ(tm.tm_mon, 1); // still February
    EXPECT_EQ(tm.tm_mday, 29);
}

TEST(Calendar, SafeLocaltimeFillsFields) {
    // Local time is TZ-dependent, so only assert it succeeds and fills a sane
    // calendar (the value depends on the host zone). Thread-safe (own tm).
    std::tm tm{};
    ASSERT_TRUE(qb::safe_localtime(1'673'785'845, tm));
    EXPECT_GE(tm.tm_mday, 1);
    EXPECT_LE(tm.tm_mday, 31);
    EXPECT_EQ(tm.tm_year, 123); // 2023 regardless of zone (a midday UTC instant)
}

TEST(Format, PreUnixEpoch) {
    // Regression for the latent Windows core bug: gmtime_s/_mkgmtime reject a
    // negative time_t, which used to make format_utc/parse_utc fail before 1970.
    auto moon = qb::wall_from_unix_seconds(-14'182'940); // 1969-07-20T20:17:40Z
    EXPECT_EQ(qb::to_iso8601(moon), "1969-07-20T20:17:40Z");
    EXPECT_EQ(qb::format_utc(moon, "%Y-%m-%d"), "1969-07-20");

    auto epoch_minus_1 = qb::wall_from_unix_seconds(-1);
    EXPECT_EQ(qb::to_iso8601(epoch_minus_1), "1969-12-31T23:59:59Z");
}

TEST(Parse, PreUnixEpochRoundTrip) {
    auto tp = qb::from_iso8601("1969-07-20T20:17:40Z");
    ASSERT_TRUE(tp.has_value());
    EXPECT_EQ(qb::unix_seconds(*tp), -14'182'940);
    EXPECT_EQ(qb::to_iso8601(*tp), "1969-07-20T20:17:40Z");

    auto far_past = qb::from_iso8601("1900-01-01T00:00:00Z");
    ASSERT_TRUE(far_past.has_value());
    EXPECT_EQ(qb::unix_seconds(*far_past), -2'208'988'800);
}

// ---------------------------------------------------------------------------
// Scoped timers
// ---------------------------------------------------------------------------

TEST(ScopedTimer, MeasuresAndCallsBack) {
    bool         invoked = false;
    qb::duration measured{};
    qb::duration in_scope{};
    {
        qb::ScopedTimer timer([&](qb::duration d) {
            invoked  = true;
            measured = d;
        });
        std::this_thread::sleep_for(50ms);
        in_scope = timer.elapsed();
        // Deterministic: elapsed() must be strictly positive after any sleep.
        EXPECT_GT(in_scope.count(), 0);
    } // scope end triggers the callback
    // Deterministic teeth: the callback fired exactly at scope exit and reported a positive,
    // monotonically-not-smaller span than what we read just before.
    EXPECT_TRUE(invoked) << "ScopedTimer must invoke its callback at scope exit";
    EXPECT_GT(measured.count(), 0);
    EXPECT_GE(measured, in_scope) << "the final measured span cannot be less than the in-scope read";
#if !QB_UNIT_UNDER_SANITIZER
    // Wall-clock-sensitive lower bound (50ms slept, 5ms slack) — gated off sanitizer builds.
    EXPECT_GE(std::chrono::duration_cast<std::chrono::milliseconds>(measured).count(), 45);
#endif
}

TEST(LogTimer, Elapsed) {
    qb::LogTimer timer("unit-test");
    std::this_thread::sleep_for(10ms);
    const auto e = timer.elapsed();
    // Deterministic: a sleep guarantees a strictly positive elapsed span.
    EXPECT_GT(e.count(), 0) << "LogTimer.elapsed() must be positive after a sleep";
#if !QB_UNIT_UNDER_SANITIZER
    EXPECT_GE(std::chrono::duration_cast<std::chrono::milliseconds>(e).count(), 9);
#endif
}

// ---------------------------------------------------------------------------
// TSC counter + libev boundary seam
// ---------------------------------------------------------------------------

TEST(Tsc, NonDecreasing) {
    auto a = qb::tsc_ticks();
    auto b = qb::tsc_ticks();
    EXPECT_GE(b, a);
}

TEST(EvSeam, RoundTrip) {
    qb::duration d = 1500ms;
    double       s = qb::detail::to_ev_seconds(d);
    EXPECT_NEAR(s, 1.5, 1e-9);
    auto d2 = qb::detail::from_ev_seconds(s);
    EXPECT_EQ(d2.count(), 1'500'000'000);
}

// ---------------------------------------------------------------------------
// Civil calendar / time-of-day value types
// ---------------------------------------------------------------------------

TEST(Date, ConstructionAndRoundTrip) {
    auto d = qb::date::from_ymd(2024, 3, 15);
    EXPECT_EQ(d.to_string(), "2024-03-15");
    EXPECT_EQ(d.days_since_epoch(), 19797);
    EXPECT_EQ(qb::date::parse("2024-03-15").value(), d);
    const auto ymd = d.year_month_day();
    EXPECT_EQ(int(ymd.year()), 2024);
    EXPECT_EQ(unsigned(ymd.month()), 3u);
    EXPECT_EQ(unsigned(ymd.day()), 15u);
    EXPECT_FALSE(qb::date::parse("not-a-date").has_value());
}

TEST(Date, PreEpochAndArithmetic) {
    auto d1900 = qb::date::from_ymd(1900, 1, 1);
    EXPECT_EQ(d1900.to_string(), "1900-01-01");
    EXPECT_EQ(d1900.days_since_epoch(), -25567);
    auto d = qb::date::from_ymd(2024, 3, 15);
    EXPECT_EQ((d + std::chrono::days{1}).to_string(), "2024-03-16");
    EXPECT_EQ((qb::date::from_ymd(2024, 3, 16) - d), std::chrono::days{1});
    EXPECT_LT(d1900, d);
    // Midnight UTC wall instant of the date.
    EXPECT_EQ(qb::unix_seconds(d.to_wall_time()), 19797LL * 86400);
    // from_wall_time floors (a pre-epoch sub-day instant stays on its calendar day).
    EXPECT_EQ(qb::date::from_wall_time(qb::wall_from_unix_seconds(-1)).to_string(), "1969-12-31");
}

TEST(TimeOfDay, ConstructionRoundTripAndHms) {
    auto t = qb::time_of_day::from_hms(14, 30, 45, 123456);
    EXPECT_EQ(t.to_string(), "14:30:45.123456");
    EXPECT_EQ(t.since_midnight().count(), 52245123456LL);
    EXPECT_EQ(qb::time_of_day::parse("14:30:45.123456").value(), t);
    const auto h = t.hms();
    EXPECT_EQ(h.hours().count(), 14);
    EXPECT_EQ(h.minutes().count(), 30);
    EXPECT_EQ(h.seconds().count(), 45);
    EXPECT_EQ(qb::time_of_day::from_hms(0, 0, 0).to_string(), "00:00:00");
    EXPECT_LT(qb::time_of_day::from_hms(8, 0, 0), t);
}

TEST(TimeOfDayTz, EastPositiveOffsetRendering) {
    EXPECT_EQ(qb::time_of_day_tz::from_hms_offset(14, 30, 45, 0, 7200).to_string(), "14:30:45+02:00");
    EXPECT_EQ(qb::time_of_day_tz::from_hms_offset(8, 0, 0, 0, -18000).to_string(), "08:00:00-05:00");
    EXPECT_EQ(qb::time_of_day_tz::from_hms_offset(0, 0, 0, 0, 0).to_string(), "00:00:00+00:00");
}

TEST(UtcOffset, ParseRoundTripAndForms) {
    // Inverse of format_utc_offset across the forms PostgreSQL emits.
    EXPECT_EQ(qb::parse_utc_offset("+02:00").value(), 7200);
    EXPECT_EQ(qb::parse_utc_offset("-05:00").value(), -18000);
    EXPECT_EQ(qb::parse_utc_offset("+05:30").value(), 19800); // half-hour zone
    EXPECT_EQ(qb::parse_utc_offset("-05").value(), -18000);   // hour-only form
    EXPECT_EQ(qb::parse_utc_offset("+00:00:30").value(), 30); // seconds form
    EXPECT_EQ(qb::parse_utc_offset("Z").value(), 0);
    // Round-trips with format_utc_offset for the canonical ±HH:MM form.
    for (std::int32_t s : {0, 7200, -18000, 19800, -34200})
        EXPECT_EQ(qb::parse_utc_offset(qb::format_utc_offset(s)).value(), s);
    // Malformed input -> nullopt, not a silent zero.
    EXPECT_FALSE(qb::parse_utc_offset("").has_value());
    EXPECT_FALSE(qb::parse_utc_offset("02:00").has_value());
}

TEST(CalendarInterval, LosslessAndExtractEpochFold) {
    using us = std::chrono::microseconds;
    // 1 mon 2 days 03:04:05 -> matches PG EXTRACT(EPOCH) = 2775845 s.
    EXPECT_EQ(qb::calendar_interval(1, 2, us{11045000000LL}).to_micros().count(), 2775845000000LL);
    EXPECT_EQ(qb::calendar_interval(12, 0, us{0}).to_micros().count(), 31557600000000LL); // 1 year, 365.25 d
    EXPECT_EQ(qb::calendar_interval(1, 0, us{0}).to_micros().count(), 2592000000000LL);   // 1 month, 30 d
    EXPECT_EQ(qb::calendar_interval(0, 1, us{0}).to_micros().count(), 86400000000LL);     // 1 day, 24 h
    // Components are kept separate (lossless): 1 month != 30 days as a value.
    EXPECT_NE(qb::calendar_interval(1, 0, us{0}), qb::calendar_interval(0, 30, us{0}));
    EXPECT_EQ(qb::calendar_interval(0, 0, us{-86400000000LL}).to_string(), "-24:00:00");
    EXPECT_EQ(qb::calendar_interval(1, 2, us{11045000000LL}).to_string(), "1 mon 2 days 03:04:05");
}

// --- qb::detail::TimingRecorder: the gauge of a core's passes and a listener's dispatches -------
// (Huly QB-165) Synthetic instants, so the one-second buckets of the sliding worst case are exact.

qb::mono_time
mono_at(std::chrono::milliseconds const since_epoch) {
    return qb::mono_time{} + since_epoch;
}

TEST(TimingRecorder, NothingRecordedIsAllZero) {
    const qb::detail::TimingRecorder r;
    const auto                       s = r.snapshot(mono_at(std::chrono::milliseconds{10'000}));
    EXPECT_EQ(s.count, 0u);
    EXPECT_EQ(s.total, qb::duration::zero());
    EXPECT_EQ(s.last, qb::duration::zero());
    EXPECT_EQ(s.max, qb::duration::zero());
    EXPECT_EQ(s.recent_max, qb::duration::zero());
}

TEST(TimingRecorder, CountsSumsAndKeepsTheLastAndTheLongest) {
    using ms = std::chrono::milliseconds;
    qb::detail::TimingRecorder r;
    r.record(mono_at(ms{10'000}), mono_at(ms{10'005}));
    r.record(mono_at(ms{10'100}), mono_at(ms{10'130}));
    r.record(mono_at(ms{10'200}), mono_at(ms{10'202}));
    const auto s = r.snapshot(mono_at(ms{10'300}));
    EXPECT_EQ(s.count, 3u);
    EXPECT_EQ(s.total, ms{37});
    EXPECT_EQ(s.last, ms{2});
    EXPECT_EQ(s.max, ms{30});
    EXPECT_EQ(s.recent_max, ms{30});
}

TEST(TimingRecorder, TheRecentWorstCaseCoversTheCurrentAndThePreviousSecondOnly) {
    using ms = std::chrono::milliseconds;
    qb::detail::TimingRecorder r;
    r.record(mono_at(ms{10'400}), mono_at(ms{10'430}));            // 30 ms, ends in second 10
    r.record(mono_at(ms{11'100}), mono_at(ms{11'102}));            //  2 ms, ends in second 11
    EXPECT_EQ(r.snapshot(mono_at(ms{11'500})).recent_max, ms{30}); // seconds 10 and 11
    EXPECT_EQ(r.snapshot(mono_at(ms{12'500})).recent_max, ms{2});  // seconds 11 and 12: the stall has aged out
    EXPECT_EQ(r.snapshot(mono_at(ms{13'500})).recent_max, ms{0});  // nothing ended in 12 or 13
    EXPECT_EQ(r.snapshot(mono_at(ms{13'500})).max, ms{30});        // the all-time worst stays
}

TEST(TimingRecorder, AGapOfSecondsDropsTheStaleBucket) {
    using ms = std::chrono::milliseconds;
    qb::detail::TimingRecorder r;
    r.record(mono_at(ms{10'000}), mono_at(ms{10'050}));           // 50 ms in second 10
    r.record(mono_at(ms{15'000}), mono_at(ms{15'003}));           // the next span ends five seconds later
    EXPECT_EQ(r.snapshot(mono_at(ms{15'010})).recent_max, ms{3}); // second 14 saw nothing; 10 is not "previous"
    EXPECT_EQ(r.snapshot(mono_at(ms{15'010})).max, ms{50});
}

// ---------------------------------------------------------------------------
// The counter's rate: a delay between two reads stays out of it (Huly QB-1013)
// ---------------------------------------------------------------------------

/// A clock and a counter on one virtual timeline, `kRate` ticks per nanosecond, each read taking its own few
/// nanoseconds -- and one delay, `delay`, landing right before the `delayed_call`-th read of either: an interrupt,
/// a preemption, a VM exit, wherever it happens to fall.
struct OneDelay {
    static constexpr double kRate = 3.;

    std::int64_t now_ns       = 1'000'000'000;
    std::int64_t delay_ns     = 0;
    int          delayed_call = 0; // 1-based; 0: none
    int          calls        = 0;

    void
    step(std::int64_t const cost_ns) {
        if (++calls == delayed_call)
            now_ns += delay_ns;
        now_ns += cost_ns;
    }
    qb::mono_time
    clock() {
        step(25);
        return qb::mono_time{std::chrono::nanoseconds{now_ns}};
    }
    std::uint64_t
    counter() {
        step(7);
        return static_cast<std::uint64_t>(static_cast<double>(now_ns) * kRate);
    }
};

double
measured_with(OneDelay &t, qb::duration const window) {
    return qb::detail::measure_tsc_per_ns([&t] { return t.clock(); }, [&t] { return t.counter(); }, window);
}

TEST(TscRate, ADelayBetweenAnyTwoReadsLeavesTheRateWhereItWas) {
    // A pair read one after the other -- the clock, then the counter -- took a delay between its two reads for
    // elapsed ticks or elapsed time: at the window's close, a 1 ms delay over a 200 µs window read the counter six
    // times too fast. The delay is swept over every read of the measurement, one run each: none may move the rate
    // by more than a part in a thousand.
    constexpr auto kWindow = 20us;
    OneDelay       clean;
    ASSERT_NEAR(measured_with(clean, kWindow), OneDelay::kRate, OneDelay::kRate * 1e-6) << "without a delay the fake reads exact";
    const int reads = clean.calls;
    ASSERT_GT(reads, 100) << "the window was spun through";
    int    moved = 0, first = 0, last = 0; // the reads a delay landed before and moved the rate
    double worst = 0.;                     // the farthest it moved it, as a fraction of the rate
    for (int at = 1; at <= reads; ++at) {
        OneDelay delayed;
        delayed.delay_ns     = 1'000'000; // 1 ms
        delayed.delayed_call = at;
        const double rate    = measured_with(delayed, kWindow);
        const double off     = (rate > OneDelay::kRate ? rate - OneDelay::kRate : OneDelay::kRate - rate) / OneDelay::kRate;
        if (off > 1e-3) {
            ++moved;
            first = first ? first : at;
            last  = at;
            worst = off > worst ? off : worst;
        }
    }
    EXPECT_EQ(moved, 0) << "a 1 ms delay moved the rate at " << moved << " of " << reads << " positions, the first before read " << first
                        << " and the last before read " << last << ", by up to " << worst * 100. << " %";
}

TEST(TscRate, ACounterThatDoesNotMoveHasNoRate) {
    OneDelay   t;
    const auto rate = qb::detail::measure_tsc_per_ns([&t] { return t.clock(); }, [] { return std::uint64_t{42}; }, 20us);
    EXPECT_EQ(rate, 0.) << "0 is the no-counter answer: the cadence then polls on every pass";
}

TEST(TscRate, TheCalibrationAgreesWithATenMillisecondMeasurement) {
    // The real clock and counter: the 200 µs calibration qb uses against the same measurement over fifty times the
    // window. Two per cent is far above the clocks' own resolution over 200 µs (100 ns on Windows' 10 MHz counter);
    // a counter that does not move (no hardware counter) reads 0 for both.
    const double calibrated = qb::detail::calibrate_tsc_per_ns();
    const double reference  = qb::detail::measure_tsc_per_ns([] { return qb::mono_now(); }, [] { return qb::tsc_ticks(); }, 10ms);
    ASSERT_GT(reference, 0.) << "the platform has a counter";
    EXPECT_NEAR(calibrated, reference, reference * 0.02);
}

// The async connector's deadline (Huly QB-1194): a span on the monotonic clock, `mono_time::max()` for none.
TEST(EvSeam, MonoDeadlineAfterIsTheSpanFromNowOnTheMonotonicClock) {
    const qb::mono_time now{std::chrono::hours{24}};
    EXPECT_EQ(qb::detail::mono_deadline_after(1.5, now), now + 1500ms);
    EXPECT_EQ(qb::detail::mono_deadline_after(1e-9, now), now + 1ns);
    EXPECT_EQ(qb::detail::mono_deadline_after(1e9, now), now + std::chrono::seconds{1'000'000'000});
    // A `qb::duration` (under 2^51 ns) through `to_ev_seconds` comes back exact: rounded, where truncating loses 1 ns of 1001 ms.
    for (const qb::duration d : {qb::duration{1001ms}, qb::duration{4999ms}, qb::duration{86'400'123'456'789ns}})
        EXPECT_EQ(qb::detail::mono_deadline_after(qb::detail::to_ev_seconds(d), now), now + d) << d.count() << " ns";
    const qb::mono_time before = qb::mono_now();
    const qb::mono_time read   = qb::detail::mono_deadline_after(2.); // reads the clock itself
    EXPECT_GE(read, before + 2s);
    EXPECT_LE(read, qb::mono_now() + 2s);
}

TEST(EvSeam, MonoDeadlineAfterANonPositiveSpanIsNone) {
    const qb::mono_time now{std::chrono::hours{24}};
    EXPECT_EQ(qb::detail::mono_deadline_after(0., now), qb::mono_time::max());
    EXPECT_EQ(qb::detail::mono_deadline_after(-1., now), qb::mono_time::max());
    EXPECT_EQ(qb::detail::mono_deadline_after(std::numeric_limits<double>::quiet_NaN(), now), qb::mono_time::max());
    EXPECT_EQ(qb::detail::mono_deadline_after(0.), qb::mono_time::max());
    EXPECT_EQ(qb::detail::mono_deadline_after(-1.), qb::mono_time::max());
}

TEST(EvSeam, MonoDeadlineAfterASpanPastTheClocksEndIsNone) {
    // Past the clock's end from `now` -- not only past `qb::duration`'s range -- is none: the sum would overflow.
    const qb::mono_time now{std::chrono::hours{24}};
    const double        to_end = qb::detail::to_ev_seconds(qb::mono_time::max() - now);
    EXPECT_EQ(qb::detail::mono_deadline_after(qb::detail::to_ev_seconds(qb::duration::max()), now), qb::mono_time::max());
    EXPECT_EQ(qb::detail::mono_deadline_after(std::numeric_limits<double>::infinity(), now), qb::mono_time::max());
    EXPECT_EQ(qb::detail::mono_deadline_after(to_end + 1., now), qb::mono_time::max()); // within `qb::duration`, past the end
    EXPECT_GT(qb::detail::mono_deadline_after(to_end - 3600., now), qb::mono_time::max() - std::chrono::hours{2}); // an hour short of the end
    EXPECT_LT(qb::detail::mono_deadline_after(to_end - 3600., now), qb::mono_time::max());
    // A clock near its end: a day is past it.
    const qb::mono_time late = qb::mono_time::max() - std::chrono::hours{1};
    EXPECT_EQ(qb::detail::mono_deadline_after(86400., late), qb::mono_time::max());
    EXPECT_EQ(qb::detail::mono_deadline_after(60., late), late + 60s);
}

TEST(EvSeam, MonoNanosIsTheMonotonicClockInNanoseconds) {
    // The unit qb-core keeps its own delays in (Huly QB-1199): `qb::mono_now()`, counted in nanoseconds.
    const auto before = qb::mono_now();
    const auto read   = qb::detail::mono_nanos();
    const auto after  = qb::mono_now();
    EXPECT_GE(read, static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(before.time_since_epoch()).count()));
    EXPECT_LE(read, static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(after.time_since_epoch()).count()));
}

TEST(EvSeam, OnlyADateIsNearTheTimeOfDay) {
    // How a debug build tells a date from a monotonic reading: the date is within ten years of the time of day, a monotonic
    // reading -- an instant counted from the boot, or a deadline on it as far as `duration::max()` -- is decades from it.
    const auto day = static_cast<std::uint64_t>(qb::unix_nanos(qb::wall_now()));
    EXPECT_TRUE(qb::detail::near_the_time_of_day(day));
    EXPECT_TRUE(qb::detail::near_the_time_of_day(day + 3'600'000'000'000u)); // an hour ahead
    EXPECT_TRUE(qb::detail::near_the_time_of_day(day - 3'600'000'000'000u)); // an hour behind
    constexpr std::uint64_t year = 365ull * 24 * 3600 * 1'000'000'000;
    EXPECT_TRUE(qb::detail::near_the_time_of_day(day + 2 * year)); // a token expiry two years ahead, built from the date
    EXPECT_TRUE(qb::detail::near_the_time_of_day(day + 9 * year)); // the band is ten years either side
    EXPECT_TRUE(qb::detail::near_the_time_of_day(day - 9 * year));
    EXPECT_FALSE(qb::detail::near_the_time_of_day(day + 11 * year));
    EXPECT_FALSE(qb::detail::near_the_time_of_day(0));
    EXPECT_FALSE(qb::detail::near_the_time_of_day(qb::detail::mono_nanos()));
    EXPECT_FALSE(qb::detail::near_the_time_of_day(qb::detail::mono_nanos() + 3'600'000'000'000u));
    EXPECT_FALSE(qb::detail::near_the_time_of_day(qb::detail::mono_nanos() + std::uint64_t{INT64_MAX})); // deadline_in(duration::max())
    EXPECT_FALSE(qb::detail::near_the_time_of_day(std::uint64_t{INT64_MAX}));                            // deadline_at(mono_time::max())
    EXPECT_FALSE(qb::detail::near_the_time_of_day(day, std::chrono::nanoseconds{0}));                    // nothing is within no span
}

TEST(Parse, Iso8601RequiresTheWholeDateAndTime) {
    EXPECT_TRUE(qb::from_iso8601("2000-02-29T23:59:59Z"));
    for (const auto text :
         {"2024-01-03",
          "2024-01-03T02:03:04",
          "2024-01-03T02:03:04Zjunk",
          "2024-01-03T02:03:04Z ",
          "2024-02-30T12:34:56Z",
          "1900-02-29T00:00:00Z",
          "2024-04-31T00:00:00Z",
          "2024-00-01T00:00:00Z",
          "2024-13-01T00:00:00Z",
          "2024-01-00T00:00:00Z",
          "2024-01-01T24:00:00Z",
          "2024-1-01T00:00:00Z",
          "2024-01-01t00:00:00Z",
          "2024-01-01T00:00:00z",
          "2024-01-01T00:+0:00Z",
          "2024-01-01T00:00:0 Z",
          "+2024-01-01T00:00:00Z",
          "024-01-01T00:00:00Z",
          "02024-01-01T00:00:00Z",
          "-000-01-01T00:00:00Z",
          "2147483647-01-01T00:00:00Z",
          "-99999999999999999999-01-01T00:00:00Z"})
        EXPECT_FALSE(qb::from_iso8601(text)) << text;
}

TEST(Parse, Iso8601RoundTripsAcrossTheWallClock) {
    const auto first = qb::unix_seconds(qb::wall_time::min());
    const auto last  = qb::unix_seconds(qb::wall_time::max());
    // The first and last whole seconds and a sample across the range, including the years around zero where held.
    for (const auto second : {first, last, std::int64_t{-62'167'219'201}, std::int64_t{-62'167'219'200}, std::int64_t{253'402'300'800}}) {
        if (second < first || second > last)
            continue;
        const auto at = qb::wall_from_unix_seconds(second);
        EXPECT_EQ(qb::from_iso8601(qb::to_iso8601(at)), at) << qb::to_iso8601(at);
    }
    for (auto second = first; second < last; second += (last - first) / 10000) {
        const auto at = qb::wall_from_unix_seconds(second);
        ASSERT_EQ(qb::from_iso8601(qb::to_iso8601(at)), at) << qb::to_iso8601(at);
    }
    // The second containing the first tick can start before the clock does.
    EXPECT_EQ(qb::from_iso8601(qb::to_iso8601(qb::wall_time::min())).has_value(), qb::wall_time::min() == qb::wall_from_unix_seconds(first));
    EXPECT_EQ(qb::from_iso8601(qb::to_iso8601(qb::wall_time::max())), qb::wall_from_unix_seconds(last));
}

} // namespace
