/**
 * @file qb/system/time.h
 * @brief Canonical time vocabulary for the QB framework (std::chrono based).
 *
 * Single source of truth for time across qb and its modules. The model is
 * deliberately minimal and built entirely on `std::chrono`:
 *
 *  - `qb::duration`  — a span. Signed, nanosecond resolution (`int64`). Accepts
 *                      any finer-or-equal `std::chrono::duration` implicitly
 *                      (`30s`, `100ms`, `5us`), and **rejects a raw integer** —
 *                      so unit-confusion (seconds vs milliseconds) cannot compile.
 *  - `qb::mono_time` — a monotonic instant (`steady_clock`). Use for deadlines,
 *                      timers, the event-loop "now", latency and RTT. Immune to
 *                      wall-clock adjustments (NTP / DST).
 *  - `qb::wall_time` — a wall-clock instant (`system_clock`). Use for dates,
 *                      expiry, JWT exp/nbf, TLS validity, logs and wire formats.
 *
 * The two instant types are distinct on purpose: subtracting a wall instant from
 * a monotonic one does not compile, which removes a whole class of "timeout
 * fired early because the clock stepped" bugs.
 *
 * Raw scalars (`double` seconds, `int`/`uint64` milliseconds) and the C date
 * library live ONLY behind the named seams in this header (`detail::to_ev_*`,
 * `format_utc`/`parse_utc`) and the per-protocol wire codecs — never in a public
 * signature elsewhere.
 *
 * Toolchain note: on this build (Apple clang / libc++) `std::format` supports
 * chrono but `std::chrono::from_stream`/`parse` and the time-zone database are
 * NOT available — hence formatting is written here, but for the names `strftime`
 * holds, and only caller-supplied formats use `std::get_time` to parse UTC.
 *
 * UTC calendar conversion (`safe_gmtime`/`safe_timegm`) is done with pure integer
 * arithmetic rather than the C library: `gmtime_s`/`_mkgmtime` reject a negative
 * `time_t` on Windows, so every instant before 1970-01-01 would diverge from
 * POSIX. The integer path is exact and identical on every platform, and the
 * caller-owned `std::tm` makes it thread-safe (unlike `std::gmtime`).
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
 * @ingroup Time
 */

#ifndef QB_SYSTEM_TIME_H
#define QB_SYSTEM_TIME_H

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <functional>
#include <iomanip>
#include <limits>
#include <optional>
#include <ratio>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <qb/system/parse.h> // qb::to_number_prefix (locale-free, non-throwing int scan)
#include <qb/utility/branch_hints.h>

#if defined(__APPLE__)
#include <mach/mach_time.h>
#endif
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86) || defined(_M_ARM64))
#include <intrin.h> // __rdtsc / _mm_lfence, __isb / _ReadStatusReg: the counter reads below
#endif

namespace qb {

/**
 * @defgroup Time Time
 * @brief Canonical std::chrono time vocabulary (durations, instants, helpers).
 */

// ---------------------------------------------------------------------------
// Canonical types
// ---------------------------------------------------------------------------

/// Canonical span: signed, nanosecond resolution. Public timeout / TTL /
/// interval parameters take this by value; it accepts any finer-or-equal
/// chrono literal implicitly and rejects bare integers.
using duration = std::chrono::nanoseconds;

/// Monotonic instant — deadlines, timers, event-loop "now", latency, RTT.
using mono_time = std::chrono::steady_clock::time_point;

/// Wall-clock instant — dates, expiry, JWT, TLS validity, logs, wire formats.
using wall_time = std::chrono::system_clock::time_point;

/// Current monotonic instant.
[[nodiscard]] inline mono_time
mono_now() noexcept {
    return std::chrono::steady_clock::now();
}

/// Current wall-clock instant.
[[nodiscard]] inline wall_time
wall_now() noexcept {
    return std::chrono::system_clock::now();
}

/// Bring the std::chrono literals (`30s`, `100ms`, `5us`, ...) into `qb` so
/// call sites can write them without an extra `using`.
inline namespace time_literals {
using namespace std::chrono_literals;
} // namespace time_literals

// ---------------------------------------------------------------------------
// What the wall clock holds
// ---------------------------------------------------------------------------
//
// `wall_time` is an int64 count of the C++ library's own tick, so the dates it holds depend on the library: 1677-09-21 to
// 2262-04-11 with libstdc++ (a nanosecond), the years -290308 to 294247 with libc++ (a microsecond), about -27258 to 31197
// with Microsoft's (100 ns). A date outside them is never read as another date. A conversion that can answer "no" does
// (parse_utc, from_iso8601: std::nullopt); one that cannot gives the end of the clock on that side, wall_time::min() or
// wall_time::max(): "9999-12-31" stays a date far ahead. The arithmetic operators of an instant are std::chrono's and
// check nothing.

namespace detail {

/// Whether the wall clock holds the instant @p count units of @p Unit (seconds, milliseconds, ...) from the Unix epoch.
template <typename Unit>
[[nodiscard]] constexpr bool
wall_holds(std::int64_t count) noexcept {
    using ticks = wall_time::duration;
    if constexpr (std::ratio_less_equal_v<typename Unit::period, ticks::period>)
        return true; // a unit no longer than the tick: every int64 of it fits
    else
        return count >= std::chrono::duration_cast<Unit>(ticks::min()).count()
               && count <= std::chrono::duration_cast<Unit>(ticks::max()).count();
}

/// That instant, or the end of the clock on its side when the clock does not hold it.
template <typename Unit>
[[nodiscard]] constexpr wall_time
wall_from_count(std::int64_t count) noexcept {
    if (!wall_holds<Unit>(count))
        return count < 0 ? wall_time::min() : wall_time::max();
    return wall_time{std::chrono::duration_cast<wall_time::duration>(Unit{count})};
}

/// @p tp moved by @p span, or the end of the clock on that side when the sum passes it: a lifetime counted from now.
[[nodiscard]] constexpr wall_time
wall_after(wall_time tp, duration span) noexcept {
    const auto step = std::chrono::duration_cast<wall_time::duration>(span);
    if (step > wall_time::duration::zero() ? tp > wall_time::max() - step : tp < wall_time::min() - step)
        return step > wall_time::duration::zero() ? wall_time::max() : wall_time::min();
    return tp + step;
}

} // namespace detail

// ---------------------------------------------------------------------------
// Unix-epoch scalar extraction (wire / logging boundaries)
// ---------------------------------------------------------------------------

/// Whole seconds since the Unix epoch, TRUNCATED toward zero like every scalar below (-500 ms -> 0): a
/// wire count of elapsed units. A calendar label is the second CONTAINING the instant -- a floor
/// (-500 ms is 1969-12-31T23:59:59Z) -- which is what format_utc and date::from_wall_time take.
[[nodiscard]] inline std::int64_t
unix_seconds(wall_time tp) noexcept {
    return std::chrono::duration_cast<std::chrono::seconds>(tp.time_since_epoch()).count();
}

/// Whole milliseconds since the Unix epoch.
[[nodiscard]] inline std::int64_t
unix_millis(wall_time tp) noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(tp.time_since_epoch()).count();
}

/// Whole microseconds since the Unix epoch.
[[nodiscard]] inline std::int64_t
unix_micros(wall_time tp) noexcept {
    return std::chrono::duration_cast<std::chrono::microseconds>(tp.time_since_epoch()).count();
}

/// Whole nanoseconds since the Unix epoch. An int64 of them ends in 1677 and in 2262: an instant past that, which a clock
/// with a longer tick holds, gives the nearer int64 limit.
[[nodiscard]] inline std::int64_t
unix_nanos(wall_time tp) noexcept {
    using ticks = wall_time::duration;
    if constexpr (std::ratio_greater_v<ticks::period, std::nano>) {
        if (tp.time_since_epoch() > std::chrono::duration_cast<ticks>(std::chrono::nanoseconds::max()))
            return std::numeric_limits<std::int64_t>::max();
        if (tp.time_since_epoch() < std::chrono::duration_cast<ticks>(std::chrono::nanoseconds::min()))
            return std::numeric_limits<std::int64_t>::min();
    }
    return std::chrono::duration_cast<std::chrono::nanoseconds>(tp.time_since_epoch()).count();
}

/// Build a wall instant from whole seconds since the Unix epoch. A date the clock does not hold gives its nearer end,
/// wall_time::min() or wall_time::max().
[[nodiscard]] inline wall_time
wall_from_unix_seconds(std::int64_t s) noexcept {
    return detail::wall_from_count<std::chrono::seconds>(s);
}

/// Build a wall instant from whole milliseconds since the Unix epoch. A date the clock does not hold gives its nearer end,
/// like wall_from_unix_seconds.
[[nodiscard]] inline wall_time
wall_from_unix_millis(std::int64_t ms) noexcept {
    return detail::wall_from_count<std::chrono::milliseconds>(ms);
}

/// Build a wall instant from whole nanoseconds since the Unix epoch. Every int64 is a date each of the clocks holds; one
/// with a longer tick drops what is finer than it.
[[nodiscard]] inline wall_time
wall_from_unix_nanos(std::int64_t ns) noexcept {
    return wall_time{std::chrono::duration_cast<std::chrono::system_clock::duration>(std::chrono::nanoseconds{ns})};
}

// ---------------------------------------------------------------------------
// Portable UTC calendar conversions (thread-safe, valid for all time_t)
// ---------------------------------------------------------------------------
//
// std::gmtime / std::localtime return a pointer into a process-wide static tm
// (a data race across threads), and the C library's gmtime_s / _mkgmtime reject
// a *negative* time_t on Windows — so every instant before 1970-01-01 fails
// there while POSIX gmtime_r / timegm accept it. The helpers below take a
// caller-owned tm (thread-safe) and, for UTC, compute the calendar date with
// pure integer arithmetic (Howard Hinnant's civil algorithms) so they are exact
// for ALL time_t and identical on every platform. safe_localtime keeps the C
// library because local time genuinely needs the platform time-zone database.

namespace detail {

/// Days since 1970-01-01 for a proleptic-Gregorian civil date (`y` may be <= 0).
[[nodiscard]] constexpr std::int64_t
days_from_civil(std::int64_t y, unsigned m, unsigned d) noexcept {
    y -= m <= 2;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned     yoe = static_cast<unsigned>(y - era * 400);             // [0, 399]
    const unsigned     doy = (153u * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1; // [0, 365]
    const unsigned     doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;            // [0, 146096]
    return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

/// Broken-down civil date.
struct civil_date {
    std::int64_t year;
    unsigned     month; // [1, 12]
    unsigned     day;   // [1, 31]
};

/// Civil date from days since 1970-01-01 (`z` may be negative). Inverse of
/// days_from_civil.
[[nodiscard]] constexpr civil_date
civil_from_days(std::int64_t z) noexcept {
    z += 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned     doe = static_cast<unsigned>(z - era * 146097);               // [0, 146096]
    const unsigned     yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365; // [0, 399]
    const std::int64_t y   = static_cast<std::int64_t>(yoe) + era * 400;
    const unsigned     doy = doe - (365 * yoe + yoe / 4 - yoe / 100); // [0, 365]
    const unsigned     mp  = (5 * doy + 2) / 153;                     // [0, 11]
    const unsigned     d   = doy - (153 * mp + 2) / 5 + 1;            // [1, 31]
    const unsigned     m   = mp < 10 ? mp + 3 : mp - 9;               // [1, 12]
    return civil_date{y + (m <= 2), m, d};
}

/// std::sscanf("%d")-style field scan: parse a signed decimal integer prefix at
/// @p sv[@p pos] (skipping leading whitespace, accepting a leading sign, like %d)
/// and advance @p pos past it. Returns false with @p pos unchanged when no integer
/// is present. Locale-independent and non-throwing (unlike sscanf, also overflow-safe).
[[nodiscard]] inline bool
scan_int_field(std::string_view sv, std::size_t &pos, int &out) noexcept {
    if (pos >= sv.size())
        return false;
    std::size_t used = 0;
    const auto  v    = qb::to_number_prefix<int>(sv.substr(pos), &used);
    if (!v)
        return false;
    out = *v;
    pos += used;
    return true;
}

/// Match a single literal character at @p sv[@p pos] (a literal in an sscanf format
/// string — NO whitespace skipping) and advance @p pos. False, @p pos unchanged, on
/// mismatch or end of input.
[[nodiscard]] inline bool
scan_literal(std::string_view sv, std::size_t &pos, char c) noexcept {
    if (pos >= sv.size() || sv[pos] != c)
        return false;
    ++pos;
    return true;
}

/// "HH:MM:SS", or "HH:MM:SS.ffffff" when @p micros is positive. The hours are as many as they are: 292 277 years of them
/// in microseconds, more than an int counts.
[[nodiscard]] inline std::string
format_hms(std::int64_t total_seconds, int micros) {
    const auto hour   = static_cast<long long>(total_seconds / 3600);
    const int  minute = static_cast<int>((total_seconds % 3600) / 60);
    const int  second = static_cast<int>(total_seconds % 60);
    char       buf[64];
    if (micros > 0)
        std::snprintf(buf, sizeof(buf), "%02lld:%02d:%02d.%06d", hour, minute, second, micros);
    else
        std::snprintf(buf, sizeof(buf), "%02lld:%02d:%02d", hour, minute, second);
    return std::string(buf);
}

} // namespace detail

/// Thread-safe, portable UTC breakdown of a `time_t` (replacement for gmtime_r /
/// gmtime_s). Pure integer math — valid for ALL time_t including negative
/// (pre-1970). Fills tm_year/mon/mday/hour/min/sec/wday/yday and tm_isdst=0.
/// Returns false only if the year would overflow the `int tm_year` field.
[[nodiscard]] inline bool
safe_gmtime(std::time_t t, std::tm &out) noexcept {
    const std::int64_t secs = static_cast<std::int64_t>(t);
    std::int64_t       days = secs / 86400;
    std::int64_t       rem  = secs % 86400;
    if (rem < 0) { // floor toward negative infinity
        rem += 86400;
        --days;
    }
    const int minutes = static_cast<int>(rem) / 60;
    out.tm_hour       = minutes / 60;
    out.tm_min        = minutes % 60;
    out.tm_sec        = static_cast<int>(rem) - minutes * 60;
    std::int64_t wday = (days + 4) % 7; // 1970-01-01 was a Thursday (tm_wday == 4)
    if (wday < 0)
        wday += 7;
    out.tm_wday = static_cast<int>(wday);

    const detail::civil_date c = detail::civil_from_days(days);

    static constexpr int cum[] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    const bool           leap  = c.year % 4 == 0 && (c.year % 100 != 0 || c.year % 400 == 0);
    out.tm_yday                = cum[c.month - 1] + static_cast<int>(c.day) - 1 + ((c.month > 2 && leap) ? 1 : 0);

    const std::int64_t tm_year = c.year - 1900;
    if (tm_year < std::numeric_limits<int>::min() || tm_year > std::numeric_limits<int>::max())
        return false;
    out.tm_year  = static_cast<int>(tm_year);
    out.tm_mon   = static_cast<int>(c.month - 1);
    out.tm_mday  = static_cast<int>(c.day);
    out.tm_isdst = 0;
    return true;
}

/// Thread-safe, portable UTC `std::tm` -> `time_t` (replacement for timegm /
/// _mkgmtime). Inverse of safe_gmtime; exact for all dates including pre-1970.
[[nodiscard]] inline std::time_t
safe_timegm(const std::tm &in) noexcept {
    const std::int64_t days = detail::days_from_civil(static_cast<std::int64_t>(in.tm_year) + 1900, static_cast<unsigned>(in.tm_mon) + 1u,
                                                      static_cast<unsigned>(in.tm_mday));
    return static_cast<std::time_t>(days * 86400 + static_cast<std::int64_t>(in.tm_hour) * 3600 + static_cast<std::int64_t>(in.tm_min) * 60
                                    + static_cast<std::int64_t>(in.tm_sec));
}

/// Thread-safe LOCAL-time breakdown (keeps the platform time-zone database).
[[nodiscard]] inline bool
safe_localtime(std::time_t t, std::tm &out) noexcept {
#if defined(_WIN32)
    return ::localtime_s(&out, &t) == 0;
#else
    return ::localtime_r(&t, &out) != nullptr;
#endif
}

// ---------------------------------------------------------------------------
// UTC formatting / parsing (no time-zone database dependency)
// ---------------------------------------------------------------------------

namespace detail {

/// The longest text format_utc returns, in characters.
inline constexpr std::size_t utc_text_max = 127;

/// Write @p v, below 100, as two digits at @p out; returns the end.
[[nodiscard]] inline char *
put_two(char *out, unsigned v) noexcept {
    out[0] = static_cast<char>('0' + v / 10);
    out[1] = static_cast<char>('0' + v % 10);
    return out + 2;
}

/// Write @p v, below 100, on two characters at @p out, a space before a single digit; returns the end.
[[nodiscard]] inline char *
put_spaced(char *out, unsigned v) noexcept {
    char *const end = put_two(out, v);
    if (v < 10)
        *out = ' ';
    return end;
}

/// Write @p v at @p out, zeros before it to @p width characters; returns the end. At most 20 characters.
[[nodiscard]] inline char *
put_padded(char *out, std::uint64_t v, int width) noexcept {
    char *first = out;
    do {
        *out++ = static_cast<char>('0' + v % 10);
        v /= 10;
    } while (v != 0 || out - first < width);
    for (char *last = out - 1; first < last; ++first, --last)
        std::swap(*first, *last);
    return out;
}

/// Write a year the way format_date does: four characters at least, the sign among them ("0044", "-043", "10000").
[[nodiscard]] inline char *
put_year(char *out, std::int64_t y) noexcept {
    if (y >= 0 && y <= 9999)
        return put_two(put_two(out, static_cast<unsigned>(y) / 100), static_cast<unsigned>(y) % 100);
    if (y < 0)
        *out++ = '-';
    return put_padded(out, static_cast<std::uint64_t>(y < 0 ? -y : y), y < 0 ? 3 : 4);
}

/// Write what the conversion @p c gives for the second @p t, broken down in @p tm, at @p out; returns the end, or nullptr
/// for a conversion whose text is not made of these numbers. At most 20 characters.
[[nodiscard]] inline char *
put_utc_field(char *out, char c, const std::tm &tm, std::int64_t t) noexcept {
    const auto hour_12h = [&tm]() noexcept { // of two conversions alone: the others do not divide for it
        return tm.tm_hour % 12 == 0 ? 12 : tm.tm_hour % 12;
    };
    const auto two = [](char *at, int v) noexcept {
        return put_two(at, static_cast<unsigned>(v));
    };
    const auto spaced = [](char *at, int v) noexcept {
        return put_spaced(at, static_cast<unsigned>(v));
    };
    const auto padded = [](char *at, std::int64_t v, int width) noexcept {
        return put_padded(at, static_cast<std::uint64_t>(v), width);
    };
    const std::int64_t year = static_cast<std::int64_t>(tm.tm_year) + 1900;
    switch (c) {
        case 'Y':
            return put_year(out, year);
        case 'm':
            return two(out, tm.tm_mon + 1);
        case 'd':
            return two(out, tm.tm_mday);
        case 'H':
            return two(out, tm.tm_hour);
        case 'M':
            return two(out, tm.tm_min);
        case 'S':
            return two(out, tm.tm_sec);
        case 'F':
            out    = put_year(out, year);
            *out++ = '-';
            out    = two(out, tm.tm_mon + 1);
            *out++ = '-';
            return two(out, tm.tm_mday);
        case 'T':
        case 'R':
            out    = two(out, tm.tm_hour);
            *out++ = ':';
            out    = two(out, tm.tm_min);
            if (c == 'R')
                return out;
            *out++ = ':';
            return two(out, tm.tm_sec);
        // Before the year 0, a century and a year of it are written differently by each C library: left to it.
        case 'C':
            return year < 0 ? nullptr : padded(out, year / 100, 2);
        case 'y':
            return year < 0 ? nullptr : two(out, static_cast<int>(year % 100));
        case 'D':
            if (year < 0)
                return nullptr;
            out    = two(out, tm.tm_mon + 1);
            *out++ = '/';
            out    = two(out, tm.tm_mday);
            *out++ = '/';
            return two(out, static_cast<int>(year % 100));
        case 'e':
            return spaced(out, tm.tm_mday);
        case 'j':
            return padded(out, tm.tm_yday + 1, 3);
        case 'I':
            return two(out, hour_12h());
        case 'k':
            return spaced(out, tm.tm_hour);
        case 'l':
            return spaced(out, hour_12h());
        case 'u':
            return padded(out, tm.tm_wday == 0 ? 7 : tm.tm_wday, 1);
        case 'w':
            return padded(out, tm.tm_wday, 1);
        case 's':
            if (t < 0)
                *out++ = '-';
            return padded(out, t < 0 ? -t : t, 1);
        case 'z':
            *out++ = '+';
            return padded(out, 0, 4);
        case 'Z':
            *out++ = 'U';
            *out++ = 'T';
            *out++ = 'C';
            return out;
        case 'n':
            *out++ = '\n';
            return out;
        case 't':
            *out++ = '\t';
            return out;
        default:
            return nullptr;
    }
}

/**
 * @brief Whether Microsoft's strftime returns when it is given @p fmt and @p year.
 * @details For a conversion it does not document, or a year outside 0 to 9999, it calls the process's invalid parameter
 *          handler, whose default ends the process. The handler belongs to the program, which qb does not change: the call is
 *          not made. Nor is it in the year 0, whose first days are of a week of the year before it (`%G`). The table is the
 *          one of its documentation, with the `#` flag any of them may carry and, after it, one `E` or `O`: C's modifiers,
 *          which it reads past. A pure function on every platform, so that its table is tested on each; only Windows asks it.
 */
[[nodiscard]] constexpr bool
windows_strftime_returns(std::string_view fmt, std::int64_t year) noexcept {
    if (year < 1 || year > 9999)
        return false;
    for (std::size_t i = 0; i < fmt.size(); ++i) {
        if (fmt[i] != '%')
            continue;
        if (++i < fmt.size() && fmt[i] == '#')
            ++i;
        if (i < fmt.size() && (fmt[i] == 'E' || fmt[i] == 'O'))
            ++i;
        if (i >= fmt.size() || std::string_view{"aAbBcCdDeFgGhHIjmMnprRStTuUVwWxXyYzZ%"}.find(fmt[i]) == std::string_view::npos)
            return false;
    }
    return true;
}

/// Name the zone of @p tm where the C library's `struct tm` has a member for it: `const char *tm_zone` with glibc and musl,
/// `char *tm_zone` on macOS and the BSDs, nothing in Microsoft's. strftime reads it for a `%Z` under a flag (`%^Z`), and for the
/// `%c` of a locale whose dates end with their zone; from a null one it writes the name of the machine's zone.
template <typename Tm>
void
name_utc(Tm &tm) noexcept {
    static char utc[] = "UTC";
    if constexpr (requires { tm.tm_zone = utc; })
        tm.tm_zone = utc;
}

/// The C library whose strftime writes the conversions format_utc does not write itself.
enum class strftime_reader { microsoft, glibc, apple, other };

#if defined(_WIN32)
inline constexpr strftime_reader this_strftime = strftime_reader::microsoft;
#elif defined(__APPLE__)
inline constexpr strftime_reader this_strftime = strftime_reader::apple;
#elif defined(__GLIBC__)
inline constexpr strftime_reader this_strftime = strftime_reader::glibc;
#else
inline constexpr strftime_reader this_strftime = strftime_reader::other;
#endif

/// What a strftime reads between the '%' of a conversion and its letter.
struct conversion_prefix {
    const char *letter = nullptr; ///< Where the letter is, or the end: where the reading began when nothing is read past.
    char        pad    = '\0';    ///< The padding flag that counts, `-`, `_` or `0`; none written, '\0'.
    std::size_t width  = 0;       ///< The width written; none, 0. Never above utc_text_max + 1.
};

/**
 * @brief Read what @p reader 's strftime reads between a '%' and the letter of a conversion, from @p in to @p end at most.
 * @details Each grammar is the one measured on that library before a `%z`, a `%Z` or a `%s`. Microsoft's: one `#`, then one
 *          `E` or `O`. glibc's: flags among `_ - 0 ^ #`, of which the last of `_ - 0` is the padding, then a width, then one
 *          `E` or `O`. Apple's: one padding flag among `- _ 0` and one `E` or `O`, in either order, and no width. Of any other
 *          library nothing is read. A pure function on every platform, so that each grammar is tested on each.
 */
[[nodiscard]] constexpr conversion_prefix
read_strftime_prefix(strftime_reader reader, const char *in, const char *end) noexcept {
    conversion_prefix prefix{in};
    // The character at the letter's place, '\0' at the end: no prefix holds one.
    const auto at = [&prefix, end]() noexcept {
        return prefix.letter != end ? *prefix.letter : '\0';
    };
    const auto pads = [](char c) noexcept {
        return c == '-' || c == '_' || c == '0';
    };
    const auto modifies = [](char c) noexcept {
        return c == 'E' || c == 'O';
    };
    switch (reader) {
        case strftime_reader::microsoft:
            if (at() == '#')
                ++prefix.letter;
            if (modifies(at()))
                ++prefix.letter;
            break;
        case strftime_reader::glibc:
            for (; pads(at()) || at() == '^' || at() == '#'; ++prefix.letter)
                if (pads(at()))
                    prefix.pad = at();
            for (; at() >= '0' && at() <= '9'; ++prefix.letter)
                prefix.width = std::min<std::size_t>(prefix.width * 10 + static_cast<std::size_t>(at() - '0'), utc_text_max + 1);
            if (modifies(at()))
                ++prefix.letter;
            break;
        case strftime_reader::apple:
            for (bool padded = false, modified = false;; ++prefix.letter) {
                if (!padded && pads(at())) {
                    prefix.pad = at();
                    padded     = true;
                } else if (!modified && modifies(at())) {
                    modified = true;
                } else {
                    break;
                }
            }
            break;
        case strftime_reader::other:
            break;
    }
    return prefix;
}

/// Whether @p reader 's strftime takes the conversion @p letter, written under a prefix, from the machine's time zone whatever
/// the `struct tm` says: Microsoft's the offset and the name; Apple's the offset (it reads the process's, not `tm_gmtoff`) and
/// the second (`mktime`); glibc's the second. format_utc writes those itself. A name is read from `tm_zone` by the last two.
[[nodiscard]] constexpr bool
zone_read_under_a_prefix(strftime_reader reader, char letter) noexcept {
    switch (reader) {
        case strftime_reader::microsoft:
            return letter == 'z' || letter == 'Z';
        case strftime_reader::apple:
            return letter == 'z' || letter == 's';
        case strftime_reader::glibc:
            return letter == 's';
        case strftime_reader::other:
            break;
    }
    return false;
}

/**
 * @brief Write, at @p out, what the strftime that read @p prefix writes on a machine set to UTC for the conversion at its
 *        letter (`z`, `Z` or `s`): a zero offset, the name, the second @p t.
 * @details The offset: `+0000`; under a `-`, `+0`, and under a `_`, `+   0`. The second: its digits after the sign; under a
 *          width, spaces before it up to that width, or zeros where the padding is `0`.
 * @return The end: at most 20 characters further, or the prefix's width.
 */
[[nodiscard]] inline char *
put_utc_under_a_prefix(char *out, const conversion_prefix &prefix, std::int64_t t) noexcept {
    switch (*prefix.letter) {
        case 'Z':
            *out++ = 'U';
            *out++ = 'T';
            *out++ = 'C';
            return out;
        case 'z':
            *out++ = '+';
            if (prefix.pad == '_')
                out = std::fill_n(out, 3, ' ');
            return put_padded(out, 0, prefix.pad == '-' || prefix.pad == '_' ? 1 : 4);
        default:
            break;
    }
    std::array<char, 20> number;
    char                *last = number.data();
    if (t < 0)
        *last++ = '-';
    last              = put_padded(last, t < 0 ? std::uint64_t{0} - static_cast<std::uint64_t>(t) : static_cast<std::uint64_t>(t), 1);
    const auto length = static_cast<std::size_t>(last - number.data());
    if (length < prefix.width)
        out = std::fill_n(out, prefix.width - length, prefix.pad == '0' ? '0' : ' ');
    return std::copy(number.data(), last, out);
}

/// Whether @p c may begin what a strftime reads before the letter of a conversion: any character that is no letter, and the
/// two modifiers. What the letters `a` to `z` and `A` to `Z` begin is a conversion with no prefix, the commonest by far.
[[nodiscard]] constexpr bool
begins_a_prefix(char c) noexcept {
    const char lower = static_cast<char>(c | 0x20);
    return lower < 'a' || lower > 'z' || c == 'E' || c == 'O';
}

/// Where format_utc goes on after a conversion that was not one of its numbers.
struct utc_step {
    const char *in;  ///< After the conversion written here; where it was, for one that is the library's; nullptr, no room.
    char       *out; ///< The end of what is written.
};

/**
 * @brief Write the conversion that begins at @p in, after its '%', where it is an offset, a name or a second standing under a
 *        flag, a width or a modifier that this platform's strftime reads, and which it would take from the machine's zone.
 * @details Out of line and cold: format_utc comes here for a '%' followed by a flag, a digit or a modifier, which the format
 *          of a timestamp does not hold, and its own loop keeps the registers and the frame it had.
 */
[[nodiscard]] QB_NOINLINE QB_COLD inline utc_step
put_utc_prefixed(char *out, const char *room, const char *in, const char *end, std::int64_t t) noexcept {
    const conversion_prefix prefix = read_strftime_prefix(this_strftime, in, end);
    if (prefix.letter == end || !zone_read_under_a_prefix(this_strftime, *prefix.letter))
        return {in, out};
    if (prefix.width > static_cast<std::size_t>(room - out))
        return {nullptr, out}; // a text of that width would not be returned either
    return {prefix.letter + 1, put_utc_under_a_prefix(out, prefix, t)};
}

} // namespace detail

/**
 * @brief Format a wall instant as UTC using a strftime-compatible format string.
 * @details The conversions that are numbers -- `%Y %C %y %m %d %e %j %H %I %k %l %M %S %s %u %w`, and `%F %D %T %R` made of
 *          them -- are written here, from the calendar arithmetic of this header, and read the same on every platform for every
 *          instant the clock holds. So are `%z` ("+0000") and `%Z` ("UTC"): the text is UTC's, whatever the time zone of the
 *          machine. Under a flag, a width or a modifier that the C library reads before them (`%-z`, `%EZ`, `%15s`), an offset,
 *          a name and a second are UTC's as well, written as that library writes them on a machine set to UTC -- Microsoft's,
 *          glibc's and Apple's; with another library such a conversion is its own. Any other conversion (the name of a day or
 *          of a month, a week's number) is the C library's `strftime`'s, in the program's locale.
 * @return The text, or an empty string on failure: a text of more than 127 characters, or a format of about 500, and what the C
 *         library refuses -- Microsoft's, a conversion it does not document and, in a format it has a part in, a year outside 1
 *         to 9999.
 */
[[nodiscard]] inline std::string
format_utc(wall_time tp, std::string_view fmt) {
    // The second CONTAINING the instant, a floor: unix_seconds truncates toward zero, which labelled every
    // pre-epoch sub-second instant with the NEXT second (-500 ms printed 1970-01-01T00:00:00Z; Huly QB-284).
    const auto t = static_cast<std::time_t>(std::chrono::floor<std::chrono::seconds>(tp.time_since_epoch()).count());
    std::tm    tm{};
    if (!safe_gmtime(t, tm))
        return {};
    // The text, written in one pass. A conversion that is the C library's to write -- a name in the program's locale, a week's
    // number -- is copied as it is, and strftime then reads the whole: it is not given `%z`, `%Z` and `%s`, which it takes from
    // the machine's time zone. A `%%` is copied too, so that it finds no '%' of the text; where it is not called, one is dropped.
    std::array<char, 512> buf;
    char                 *out      = buf.data();
    char *const           full     = buf.data() + buf.size() - 32; // room for the longest conversion after it
    bool                  library  = false;
    bool                  percents = false;
    const char           *in       = fmt.data();
    const char *const     end      = in + fmt.size();
    while (in != end && *in != '\0') { // where strftime stops reading
        if (out > full)
            return {};
        if (*in != '%') {
            *out++ = *in++;
            continue;
        }
        ++in;
        const char  c    = in != end ? *in : '\0';
        char *const next = detail::put_utc_field(out, c, tm, static_cast<std::int64_t>(t));
        if (next != nullptr) {
            out = next;
            ++in;
            continue;
        }
        // Under a flag, a width or a modifier the C library reads (`%-z`, `%Ez`, `%15s`), an offset, a name or a second it would
        // take from the machine's zone is written here too, as that library writes it on a machine set to UTC.
        if (detail::begins_a_prefix(c)) {
            const detail::utc_step step = detail::put_utc_prefixed(out, buf.data() + buf.size(), in, end, static_cast<std::int64_t>(t));
            if (step.in == nullptr)
                return {};
            if (step.in != in) {
                in  = step.in;
                out = step.out;
                continue;
            }
        }
        *out++ = '%';
        if (c != '\0')
            *out++ = *in++;
        if (c == '%')
            percents = true;
        else
            library = true;
    }
    if (library) {
        *out = '\0';
#if defined(_WIN32)
        if (!detail::windows_strftime_returns(std::string_view(buf.data(), static_cast<std::size_t>(out - buf.data())),
                                              static_cast<std::int64_t>(tm.tm_year) + 1900))
            return {};
#endif
        detail::name_utc(tm);
        std::array<char, detail::utc_text_max + 1> text;
        return std::string(text.data(), std::strftime(text.data(), text.size(), buf.data(), &tm));
    }
    if (percents) {
        const char *const written = std::exchange(out, buf.data());
        for (const char *from = buf.data(); from != written; ++from) {
            *out++ = *from;
            from += *from == '%';
        }
    }
    if (static_cast<std::size_t>(out - buf.data()) > detail::utc_text_max)
        return {};
    return std::string(buf.data(), out);
}

/// Format a wall instant as an ISO-8601 UTC string ("YYYY-MM-DDTHH:MM:SSZ"), whole for every instant the clock holds. A year
/// past 9999 is written with the digits it has.
[[nodiscard]] inline std::string
to_iso8601(wall_time tp) {
    return format_utc(tp, "%Y-%m-%dT%H:%M:%SZ");
}

/// Parse UTC with a caller's format. std::get_time may accept a prefix or stop at early EOF.
/// safe_timegm normalizes dates such as February 30. A reported parse error or a second outside
/// the wall clock gives std::nullopt. Use from_iso8601 for a complete, checked timestamp.
[[nodiscard]] inline std::optional<wall_time>
parse_utc(std::string_view str, std::string_view fmt) noexcept {
    try {
        std::tm            tm{};
        std::string        s(str);
        const std::string  f(fmt); // get_time needs a null-terminated format
        std::istringstream iss(std::move(s));
        iss >> std::get_time(&tm, f.c_str());
        if (iss.fail())
            return std::nullopt;
        // safe_timegm is exact for every date (no -1 sentinel) and handles
        // pre-1970 instants that _mkgmtime rejects on Windows.
        const auto secs = static_cast<std::int64_t>(safe_timegm(tm));
        if (!detail::wall_holds<std::chrono::seconds>(secs))
            return std::nullopt;
        return wall_from_unix_seconds(secs);
    } catch (...) {
        return std::nullopt;
    }
}

/// Read the whole UTC text of to_iso8601. Second 60 carries into the next minute.
[[nodiscard]] inline std::optional<wall_time>
from_iso8601(std::string_view iso8601) noexcept {
    // put_year writes at least four characters, including the sign of a negative year ("-043").
    if (iso8601.size() < 20)
        return std::nullopt;
    const auto text = iso8601.substr(0, iso8601.size() - 16);
    const auto year = qb::to_number<int>(text);
    if (!year || (*year == 0 && text.front() == '-') || (text.size() > 4 && text[*year < 0 ? 1 : 0] == '0'))
        return std::nullopt;

    const auto tail = iso8601.substr(text.size());
    if (tail[0] != '-' || tail[3] != '-' || tail[6] != 'T' || tail[9] != ':' || tail[12] != ':' || tail[15] != 'Z')
        return std::nullopt;
    const auto two = [tail](std::size_t pos) {
        return qb::to_number<unsigned>(tail.substr(pos, 2)).value_or(100);
    };
    const auto month = two(1), day = two(4), hour = two(7), minute = two(10), second = two(13);
    if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 60)
        return std::nullopt;

    const auto days = detail::days_from_civil(*year, month, day);
    if (detail::civil_from_days(days).day != day)
        return std::nullopt;
    const auto secs = days * 86400 + hour * 3600 + minute * 60 + second;
    if (!detail::wall_holds<std::chrono::seconds>(secs))
        return std::nullopt;
    return wall_from_unix_seconds(secs);
}

// ---------------------------------------------------------------------------
// Calendar-date / time-of-day component helpers (no instant, no time zone)
// ---------------------------------------------------------------------------
//
// These operate on the raw components used by date/time wire formats: a count of
// whole days since the Unix epoch (a calendar date), microseconds since midnight
// (a time of day), and a UTC offset in seconds. They use the same exact-integer
// civil algorithms as safe_gmtime, so they are valid for every date including
// pre-1970. Wire codecs (e.g. PostgreSQL DATE/TIME/TIMETZ) should build on these
// rather than re-deriving the arithmetic.

/// Format a proleptic-Gregorian calendar date ("YYYY-MM-DD") from a count of
/// whole days since the Unix epoch (1970-01-01). Negative = before the epoch.
[[nodiscard]] inline std::string
format_date(std::int64_t days_since_epoch) {
    // civil_from_days adds 719 468 days to the count. The last int64s have no room for them: there, 2000 years (five cycles of
    // 146 097 days) are taken off the days and put back on the year.
    constexpr std::int64_t days_2000y = 5 * 146097;
    const bool             late       = days_since_epoch > std::numeric_limits<std::int64_t>::max() - days_2000y;
    detail::civil_date     c          = detail::civil_from_days(late ? days_since_epoch - days_2000y : days_since_epoch);
    if (late)
        c.year += 2000;
    // Sized for the worst case the formatter can produce: a full 64-bit year
    // (up to 20 chars incl. sign) + two unsigned month/day fields + separators + NUL.
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%04lld-%02u-%02u", static_cast<long long>(c.year), c.month, c.day);
    return std::string(buf);
}

/// Parse a calendar date ("YYYY-MM-DD") to whole days since the Unix epoch.
/// Returns std::nullopt if the three integer fields cannot be read.
[[nodiscard]] inline std::optional<std::int64_t>
parse_date(std::string_view date) noexcept {
    // Faithful replacement for sscanf("%d-%d-%d") != 3: all three integer fields and
    // both literal '-' separators must be present (a wrong separator stops the scan
    // and fails); trailing characters after the day are ignored, as with sscanf.
    std::size_t pos = 0;
    int         y = 0, m = 0, d = 0;
    if (!detail::scan_int_field(date, pos, y) || !detail::scan_literal(date, pos, '-') || !detail::scan_int_field(date, pos, m)
        || !detail::scan_literal(date, pos, '-') || !detail::scan_int_field(date, pos, d))
        return std::nullopt;
    return detail::days_from_civil(y, static_cast<unsigned>(m), static_cast<unsigned>(d));
}

/// Format a time of day ("HH:MM:SS" or "HH:MM:SS.ffffff") from microseconds since
/// midnight. The fractional part is emitted only when non-zero.
[[nodiscard]] inline std::string
format_time_of_day(std::int64_t micros_since_midnight) {
    return detail::format_hms(micros_since_midnight / 1000000, static_cast<int>(micros_since_midnight % 1000000));
}

/// Parse a time of day ("HH:MM:SS" or "HH:MM:SS.ffffff") to microseconds since
/// midnight. Returns std::nullopt if at least HH:MM:SS cannot be read. The
/// fraction is a decimal one, to the microsecond: ".5" is half a second, and the
/// digits past the sixth are dropped.
[[nodiscard]] inline std::optional<std::int64_t>
parse_time_of_day(std::string_view tod) noexcept {
    // Faithful replacement for sscanf("%d:%d:%d.%d") < 3: HH:MM:SS are required
    // (a missing field or wrong separator fails); the ".ffffff" fraction is optional.
    // Trailing characters are ignored.
    std::size_t pos  = 0;
    int         hour = 0, minute = 0, second = 0, micros = 0;
    if (!detail::scan_int_field(tod, pos, hour) || !detail::scan_literal(tod, pos, ':') || !detail::scan_int_field(tod, pos, minute)
        || !detail::scan_literal(tod, pos, ':') || !detail::scan_int_field(tod, pos, second))
        return std::nullopt;
    if (detail::scan_literal(tod, pos, '.')) {
        int digits = 0;
        for (; digits < 6 && pos < tod.size() && tod[pos] >= '0' && tod[pos] <= '9'; ++digits)
            micros = micros * 10 + (tod[pos++] - '0');
        for (; digits < 6; ++digits)
            micros *= 10;
    }
    return ((static_cast<std::int64_t>(hour) * 3600) + (static_cast<std::int64_t>(minute) * 60) + second) * 1000000LL + micros;
}

/// Format a UTC offset ("+HH:MM" / "-HH:MM") from a signed seconds-east value
/// (e.g. +7200 -> "+02:00", -18000 -> "-05:00").
[[nodiscard]] inline std::string
format_utc_offset(std::int32_t seconds_east) {
    // The magnitude in 64 bits: negating INT32_MIN in 32 is signed overflow (Huly QB-285). |INT32_MIN| / 3600 =
    // 596523 hours still fits the int the format takes.
    const std::int64_t abs_secs = seconds_east < 0 ? -static_cast<std::int64_t>(seconds_east) : seconds_east;
    const int          hh       = static_cast<int>(abs_secs / 3600);
    const int          mm       = static_cast<int>((abs_secs % 3600) / 60);
    // Sign tracks the printed magnitude, not the raw value: a western offset smaller than
    // one minute rounds to 00:00, and "-00:00" is NOT a canonical UTC offset — in ISO 8601
    // / RFC 3339 it specifically means "offset unknown", semantically distinct from +00:00.
    const char sign = (seconds_east < 0 && (hh != 0 || mm != 0)) ? '-' : '+';
    // Sized for any int32 offset: sign + up to 6-digit hours + ':' + 2-digit min + NUL.
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%c%02d:%02d", sign, hh, mm);
    return std::string(buf);
}

/// Parse a UTC offset to signed seconds east of UTC. Accepts the forms
/// PostgreSQL emits for timetz/timestamptz — "+HH", "±HH:MM", "±HH:MM:SS" — and
/// "Z"/"z" (zero). Inverse of format_utc_offset. Returns std::nullopt if the
/// leading sign and hour cannot be read, or if the offset they spell does not fit
/// the int32 result. The fields themselves are not range-checked ("+99:99" is
/// 99 * 3600 + 99 * 60): the TOTAL is.
[[nodiscard]] inline std::optional<std::int32_t>
parse_utc_offset(std::string_view off) noexcept {
    if (off.size() == 1 && (off[0] == 'Z' || off[0] == 'z'))
        return 0;
    if (off.empty() || (off[0] != '+' && off[0] != '-'))
        return std::nullopt;
    const int              sign = (off[0] == '-') ? -1 : 1;
    const std::string_view s    = off.substr(1);
    // Faithful replacement for sscanf("%d:%d:%d") < 1: the hour is required; minute
    // and second are optional and the scan stops at the first absent field (so "07"
    // and "07:30" are valid, "07::15" yields just the hour like sscanf).
    std::size_t pos  = 0;
    int         hour = 0, minute = 0, second = 0;
    if (!detail::scan_int_field(s, pos, hour))
        return std::nullopt;
    if (detail::scan_literal(s, pos, ':') && detail::scan_int_field(s, pos, minute) && detail::scan_literal(s, pos, ':'))
        (void) detail::scan_int_field(s, pos, second);
    // Composed in 64 bits and checked against the int32 result: each field is a valid int, their sum in
    // int was not ("+999999" overflowed; Huly QB-285). |every field| <= 2^31, so the sum cannot wrap here.
    const std::int64_t total =
        sign * (static_cast<std::int64_t>(hour) * 3600 + static_cast<std::int64_t>(minute) * 60 + static_cast<std::int64_t>(second));
    if (total < std::numeric_limits<std::int32_t>::min() || total > std::numeric_limits<std::int32_t>::max())
        return std::nullopt;
    return static_cast<std::int32_t>(total);
}

// ---------------------------------------------------------------------------
// Civil calendar / time-of-day value types
// ---------------------------------------------------------------------------
//
// These complete the vocabulary alongside the instant types: a `wall_time` is a
// point on the UTC timeline, whereas a `date` / `time_of_day` is a *civil* label
// with no inherent instant (a DATE has no time or zone; a TIME has no date). They
// are built on std::chrono's C++20 calendar (`sys_days`, `year_month_day`,
// `hh_mm_ss`) and the exact-integer helpers above, so they are valid for every
// date including pre-1970 and carry no time-zone-database dependency. Wire codecs
// (e.g. PostgreSQL DATE/TIME/TIMETZ/INTERVAL) map onto these instead of inventing
// their own calendar arithmetic.

/// A calendar date (proleptic Gregorian; no time, no time zone). Stored as whole
/// days since the Unix epoch via `std::chrono::sys_days`. Distinct from
/// `qb::wall_time`: a date is a civil label, not an instant.
///
/// It holds the days an int32 counts from 1970-01-01 -- `-5877641-06-23` to `5881580-07-11` -- on every platform, far past
/// what a wall instant holds. A day outside them gives the nearer of the two; `parse`, which can, says no.
class date {
    // An int in libc++ and in Microsoft's library, an int64 in libstdc++: the range is the int32's in all three.
    std::chrono::sys_days days_{};

    static constexpr std::int64_t first_day = std::numeric_limits<std::int32_t>::min();
    static constexpr std::int64_t last_day  = std::numeric_limits<std::int32_t>::max();

    [[nodiscard]] static constexpr std::int64_t
    within(std::int64_t v, std::int64_t lo, std::int64_t hi) noexcept {
        return v < lo ? lo : v > hi ? hi : v;
    }

public:
    constexpr date() noexcept = default;
    constexpr explicit date(std::chrono::sys_days d) noexcept
        : date(from_days_since_epoch(d.time_since_epoch().count())) {}

    /// From whole days since the Unix epoch (1970-01-01). Negative = before.
    [[nodiscard]] static constexpr date
    from_days_since_epoch(std::int64_t d) noexcept {
        date r;
        r.days_ = std::chrono::sys_days{std::chrono::days{static_cast<std::chrono::days::rep>(within(d, first_day, last_day))}};
        return r;
    }
    /// From a civil year/month/day (proleptic Gregorian; `y` may be <= 0).
    [[nodiscard]] static constexpr date
    from_ymd(std::int64_t y, unsigned m, unsigned d) noexcept {
        // Six million years are past the last day on both sides, and days_from_civil counts them without overflow.
        return from_days_since_epoch(detail::days_from_civil(within(y, -6'000'000, 6'000'000), m, d));
    }
    /// The UTC calendar date containing a wall instant (floored).
    [[nodiscard]] static date
    from_wall_time(wall_time tp) noexcept {
        // Floored in ONE step, from the instant itself: flooring the day count of unix_seconds(tp), which had already
        // truncated the sub-second part toward zero, put -500 ms on 1970-01-01 (Huly QB-284).
        return date{std::chrono::floor<std::chrono::days>(tp)};
    }
    [[nodiscard]] static date
    today() noexcept {
        return from_wall_time(wall_now());
    }

    [[nodiscard]] constexpr std::chrono::sys_days
    to_sys_days() const noexcept {
        return days_;
    }
    [[nodiscard]] constexpr std::int64_t
    days_since_epoch() const noexcept {
        return days_.time_since_epoch().count();
    }
    /// The civil fields. std::chrono::year counts to 32767 and no further: a date outside its years gives a value whose
    /// ok() is false, never another year. to_string() writes every date.
    [[nodiscard]] std::chrono::year_month_day
    year_month_day() const noexcept {
        constexpr std::chrono::sys_days first = std::chrono::year::min() / std::chrono::January / 1;
        constexpr std::chrono::sys_days last  = std::chrono::year::max() / std::chrono::December / 31;
        if (days_ < first || days_ > last)
            return std::chrono::year_month_day{std::chrono::year{0}, std::chrono::month{0}, std::chrono::day{0}};
        return std::chrono::year_month_day{days_};
    }
    /// Midnight UTC of this date as a wall instant; for a date the clock does not hold, its nearer end, wall_time::min()
    /// or wall_time::max(). std::chrono's own conversion of to_sys_days() to an instant checks nothing.
    [[nodiscard]] wall_time
    to_wall_time() const noexcept {
        return wall_from_unix_seconds(days_since_epoch() * 86400);
    }

    /// "YYYY-MM-DD" (UTC).
    [[nodiscard]] std::string
    to_string() const {
        return format_date(days_since_epoch());
    }
    /// Parse "YYYY-MM-DD"; std::nullopt on malformed input and for a day this type does not hold.
    [[nodiscard]] static std::optional<date>
    parse(std::string_view s) noexcept {
        if (const auto d = parse_date(s); d && *d >= first_day && *d <= last_day)
            return from_days_since_epoch(*d);
        return std::nullopt;
    }

    constexpr date &
    operator+=(std::chrono::days n) noexcept {
        // A step longer than the whole range ends at its limit, so nothing is lost by cutting it there first.
        return *this = from_days_since_epoch(days_since_epoch() + within(n.count(), first_day - last_day, last_day - first_day));
    }
    constexpr date &
    operator-=(std::chrono::days n) noexcept {
        return *this = from_days_since_epoch(days_since_epoch() - within(n.count(), first_day - last_day, last_day - first_day));
    }
    [[nodiscard]] friend constexpr date
    operator+(date a, std::chrono::days n) noexcept {
        return a += n;
    }
    /// The days from @p b to @p a. Where std::chrono::days counts them in an int, more than it holds gives its limit.
    [[nodiscard]] friend constexpr std::chrono::days
    operator-(date a, date b) noexcept {
        using rep = std::chrono::days::rep;
        return std::chrono::days{static_cast<rep>(
            within(a.days_since_epoch() - b.days_since_epoch(), std::numeric_limits<rep>::min(), std::numeric_limits<rep>::max()))};
    }
    [[nodiscard]] constexpr auto operator<=>(const date &) const noexcept = default;
};

/// A wall time within a day (no date, no time zone): microseconds since midnight,
/// normally in [0, 24h). Distinct from `qb::duration` (a span) and `qb::wall_time`.
class time_of_day {
    std::chrono::microseconds us_{};

public:
    constexpr time_of_day() noexcept = default;
    constexpr explicit time_of_day(std::chrono::microseconds us) noexcept
        : us_(us) {}

    [[nodiscard]] static constexpr time_of_day
    from_micros(std::int64_t us) noexcept {
        return time_of_day{std::chrono::microseconds{us}};
    }
    [[nodiscard]] static constexpr time_of_day
    from_hms(int h, int m, int s, int us = 0) noexcept {
        return from_micros(((static_cast<std::int64_t>(h) * 3600) + (static_cast<std::int64_t>(m) * 60) + s) * 1000000 + us);
    }

    [[nodiscard]] constexpr std::chrono::microseconds
    since_midnight() const noexcept {
        return us_;
    }
    [[nodiscard]] std::chrono::hh_mm_ss<std::chrono::microseconds>
    hms() const noexcept {
        return std::chrono::hh_mm_ss<std::chrono::microseconds>{us_};
    }

    /// "HH:MM:SS" or "HH:MM:SS.ffffff".
    [[nodiscard]] std::string
    to_string() const {
        return format_time_of_day(us_.count());
    }
    [[nodiscard]] static std::optional<time_of_day>
    parse(std::string_view s) noexcept {
        if (auto m = parse_time_of_day(s))
            return from_micros(*m);
        return std::nullopt;
    }
    [[nodiscard]] constexpr auto operator<=>(const time_of_day &) const noexcept = default;
};

/// A wall time within a day plus a fixed UTC offset, east-positive (+02:00 =
/// +7200s, matching `format_utc_offset`).
struct time_of_day_tz {
    time_of_day          tod{};
    std::chrono::seconds offset{}; ///< seconds EAST of UTC

    constexpr time_of_day_tz() noexcept = default;
    constexpr time_of_day_tz(time_of_day t, std::chrono::seconds off) noexcept
        : tod(t)
        , offset(off) {}
    [[nodiscard]] static constexpr time_of_day_tz
    from_hms_offset(int h, int m, int s, int us, int offset_secs_east) noexcept {
        return {time_of_day::from_hms(h, m, s, us), std::chrono::seconds{offset_secs_east}};
    }

    /// "HH:MM:SS[.ffffff]±HH:MM". An offset an int32 of seconds does not hold is written as the nearest one it does.
    [[nodiscard]] std::string
    to_string() const {
        using limits   = std::numeric_limits<std::int32_t>;
        const auto off = offset.count() < limits::min() ? limits::min() : offset.count() > limits::max() ? limits::max() : offset.count();
        return tod.to_string() + format_utc_offset(static_cast<std::int32_t>(off));
    }
    [[nodiscard]] constexpr auto operator<=>(const time_of_day_tz &) const noexcept = default;
};

/// A PostgreSQL-style calendar interval: months + days + sub-day microseconds kept
/// SEPARATE (a month is not a fixed number of days, a day not a fixed number of
/// hours under DST). Lossless, unlike folding into a single `qb::duration`.
struct calendar_interval {
    std::int32_t              months{};
    std::int32_t              days{};
    std::chrono::microseconds micros{};

    constexpr calendar_interval() noexcept = default;
    constexpr calendar_interval(std::int32_t mo, std::int32_t d, std::chrono::microseconds us) noexcept
        : months(mo)
        , days(d)
        , micros(us) {}

    /// Total span under the conventional fold used by PostgreSQL EXTRACT(EPOCH):
    /// a day = 24h, a whole year (12 months) = 365.25 days, a residual month = 30
    /// days. Lossy by nature (calendar units collapsed to a fixed span). A span of more microseconds than an int64
    /// counts, about 292 277 years, gives the limit on its side.
    [[nodiscard]] constexpr std::chrono::microseconds
    to_micros() const noexcept {
        constexpr std::int64_t SECS_PER_DAY  = 86400;
        constexpr std::int64_t SECS_PER_YEAR = 31557600; // 365.25 days
        using limits                         = std::numeric_limits<std::int64_t>;
        // Whole seconds and a remainder in [0, 1 s): added in seconds, no two of the parts overflow.
        std::int64_t secs = static_cast<std::int64_t>(days) * SECS_PER_DAY + static_cast<std::int64_t>(months / 12) * SECS_PER_YEAR
                            + static_cast<std::int64_t>(months % 12) * 30 * SECS_PER_DAY + micros.count() / 1000000;
        std::int64_t rest = micros.count() % 1000000;
        if (rest < 0) {
            rest += 1000000;
            --secs;
        }
        constexpr std::int64_t last = limits::max() / 1000000, last_rest = limits::max() % 1000000;
        constexpr std::int64_t first = limits::min() / 1000000 - 1, first_rest = limits::min() % 1000000 + 1000000;
        if (secs > last || (secs == last && rest > last_rest))
            return std::chrono::microseconds::max();
        if (secs < first || (secs == first && rest < first_rest))
            return std::chrono::microseconds::min();
        // Below zero, counted from the next second up: the first second of all does not fit by itself.
        return std::chrono::microseconds{secs < 0 ? (secs + 1) * 1000000 + (rest - 1000000) : secs * 1000000 + rest};
    }

    /// A readable "[N mons] [N days] HH:MM:SS[.ffffff]" form (not bit-identical to
    /// PostgreSQL's interval_out, but unambiguous).
    [[nodiscard]] std::string
    to_string() const {
        std::string out;
        if (months)
            out += std::to_string(months) + (months == 1 || months == -1 ? " mon " : " mons ");
        if (days)
            out += std::to_string(days) + (days == 1 || days == -1 ? " day " : " days ");
        const std::int64_t us = micros.count();
        if (us < 0)
            out += '-';
        // Divided before it is negated: the lowest int64 has no positive of its own.
        const std::int64_t secs = us / 1000000;
        const int          rest = static_cast<int>(us % 1000000);
        out += detail::format_hms(us < 0 ? -secs : secs, us < 0 ? -rest : rest);
        return out;
    }
    [[nodiscard]] constexpr auto operator<=>(const calendar_interval &) const noexcept = default;
};

// ---------------------------------------------------------------------------
// Raw CPU timestamp counter (performance instrumentation only — NOT a clock)
// ---------------------------------------------------------------------------

/// Reads the platform CPU timestamp counter. Monotonic per-core, very high
/// resolution, but uncalibrated and not comparable to wall/monotonic clocks.
/// Use only for micro-benchmark deltas on a single thread.
[[nodiscard]] inline std::uint64_t
tsc_ticks() noexcept {
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
    return __rdtsc();
#elif defined(__i386__)
    std::uint64_t x;
    __asm__ volatile(".byte 0x0f, 0x31" : "=A"(x));
    return x;
#elif defined(__x86_64__)
    unsigned hi, lo;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return (static_cast<std::uint64_t>(lo)) | (static_cast<std::uint64_t>(hi) << 32ULL);
#elif defined(__aarch64__)
    std::uint64_t val;
    __asm__ __volatile__("mrs %0, cntvct_el0" : "=r"(val));
    return val;
#elif defined(__arm__) && defined(__ARM_ARCH_7A__)
    std::uint64_t val;
    __asm__ __volatile__("mrc p15, 0, %0, c9, c13, 0" : "=r"(val));
    return val;
#else
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::high_resolution_clock::now().time_since_epoch()).count());
#endif
}

namespace detail {

/// INTERNAL (Huly QB-251): the same counter as `tsc_ticks()`, read ORDERED -- after every earlier load of this thread
/// has completed, and before any later one issues. `lfence; rdtsc` on x86-64 (the instructions the Linux vDSO gives
/// `clock_gettime`, here on both compilers, where Windows' `QueryPerformanceCounter` is a call whose ordering is the
/// kernel's choice), `isb; mrs cntvct_el0` on arm64, `tsc_ticks()` itself elsewhere (a nanosecond clock). Same ticks
/// and rate as `tsc_ticks()`, so one calibration serves both. What a spinning `VirtualCore` paces its idle poll of the
/// peer rings with: the next poll's load cannot issue before this read, so polls are spaced by at least its cost and
/// never speculated into the gap; `tsc_ticks()` alone orders nothing and would not pace. Not part of the public API.
[[nodiscard]] inline std::uint64_t
tsc_ticks_ordered() noexcept {
#if defined(_MSC_VER) && defined(_M_X64)
    _mm_lfence();
    return __rdtsc();
#elif defined(__x86_64__)
    unsigned hi, lo;
    __asm__ __volatile__("lfence\n\trdtsc" : "=a"(lo), "=d"(hi) : : "memory");
    return (static_cast<std::uint64_t>(lo)) | (static_cast<std::uint64_t>(hi) << 32ULL);
#elif defined(__aarch64__)
    std::uint64_t val;
    __asm__ __volatile__("isb\n\tmrs %0, cntvct_el0" : "=r"(val) : : "memory");
    return val;
#elif defined(_MSC_VER) && defined(_M_ARM64)
    __isb(_ARM64_BARRIER_SY);
    return static_cast<std::uint64_t>(_ReadStatusReg(ARM64_SYSREG(3, 3, 14, 0, 2))); // CNTVCT_EL0
#else
    return tsc_ticks();
#endif
}

} // namespace detail

// ---------------------------------------------------------------------------
// Scoped measurement helpers
// ---------------------------------------------------------------------------

/**
 * @class ScopedTimer
 * @brief Measures elapsed monotonic time between construction and stop()/dtor,
 *        invoking an optional callback with the measured `qb::duration`.
 */
class ScopedTimer {
public:
    using TimerCallback = std::function<void(duration)>;

    explicit ScopedTimer(TimerCallback callback)
        : _start(mono_now())
        , _callback(std::move(callback))
        , _active(true) {}

    ~ScopedTimer() {
        stop();
    }

    duration
    stop() {
        if (!_active)
            return _elapsed;
        _active  = false;
        _elapsed = mono_now() - _start;
        if (_callback)
            _callback(_elapsed);
        return _elapsed;
    }

    void
    restart() {
        _start  = mono_now();
        _active = true;
    }

    [[nodiscard]] duration
    elapsed() const {
        return _active ? (mono_now() - _start) : _elapsed;
    }

    ScopedTimer(const ScopedTimer &)            = delete;
    ScopedTimer &operator=(const ScopedTimer &) = delete;
    ScopedTimer(ScopedTimer &&)                 = delete;
    ScopedTimer &operator=(ScopedTimer &&)      = delete;

private:
    mono_time     _start;
    TimerCallback _callback;
    duration      _elapsed{};
    bool          _active;
};

/**
 * @class LogTimer
 * @brief Logs the elapsed time (microseconds) of a scope on destruction.
 */
class LogTimer {
public:
    explicit LogTimer(std::string reason)
        : _reason(std::move(reason))
        , _timer([this](duration d) {
            std::fprintf(stdout, "%s: %lldus\n", _reason.c_str(),
                         static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(d).count()));
        }) {}

    [[nodiscard]] duration
    elapsed() const {
        return _timer.elapsed();
    }

private:
    // Declaration order matters: `_timer`'s callback captures `this` and reads
    // `_reason` when it fires on destruction. Members are destroyed in reverse
    // declaration order, so `_timer` (declared last) is destroyed first — while
    // `_reason` is still alive. Do NOT reorder these two (would be a UAF).
    std::string _reason;
    ScopedTimer _timer;
};

// ---------------------------------------------------------------------------
// External boundary seams (the ONLY place a raw double touches time)
// ---------------------------------------------------------------------------

namespace detail {

/// Convert a span to the event loop's `ev_tstamp` (double seconds). Used only by the
/// async/listener/timer glue around libev.
[[nodiscard]] inline double
to_ev_seconds(duration d) noexcept {
    return std::chrono::duration_cast<std::chrono::duration<double>>(d).count();
}

/// Convert the event loop's `ev_tstamp` (double seconds) back to a span; past what a span holds, its limit on that side.
[[nodiscard]] inline duration
from_ev_seconds(double seconds) noexcept {
    // Converting a double past the int64 of nanoseconds is undefined, and duration::max() itself comes back as such a one:
    // 2^63 ns, one above it. What is not a number is no span.
    constexpr double end = 9223372036.854775807;
    if (!(seconds < end))
        return seconds >= end ? duration::max() : duration::zero();
    if (seconds <= -end)
        return duration::min();
    return std::chrono::duration_cast<duration>(std::chrono::duration<double>(seconds));
}

} // namespace detail

// ---------------------------------------------------------------------------
// Timed spans: a core's passes, a listener's dispatches (Huly QB-165)
// ---------------------------------------------------------------------------

/*!
 * @brief What a sequence of timed spans took: how many, their sum, the last one, the longest since timing began
 *        and the longest of the last one to two seconds.
 * @details Filled for a core's passes (`qb::CoreStats::pass_time`, opted into with
 *          `qb::CoreInitializer::setPassTiming()`) and for a listener's watcher dispatches
 *          (`qb::io::async::listener::dispatch_timing()`). Every field is zero when nothing was timed.
 * @ingroup Time
 */
struct TimingStats {
    std::uint64_t count = 0; ///< spans timed
    duration      total{};   ///< their sum
    duration      last{};    ///< the most recent one
    duration      max{};     ///< the longest since timing began
    /// The longest span that ended in the current or the previous whole second of the monotonic clock: a sliding
    /// worst case over the last one to two seconds -- what a stall reads as for a second or two after it happened.
    duration recent_max{};
};

namespace detail {

/// Feeds a `qb::TimingStats`, the sliding worst case kept as two one-second buckets of the monotonic clock: the
/// bucket the last span ended in and the one before it. One thread, no allocation, a few instructions a span.
class TimingRecorder {
    TimingStats  _stats;
    std::int64_t _second = -2; ///< the bucket `_second_max` belongs to; -2: none yet (`+ 1` is no real second)
    duration     _second_max{};
    duration     _previous_max{}; ///< the bucket just before `_second`

    [[nodiscard]] static std::int64_t
    second_of(mono_time const t) noexcept {
        return static_cast<std::int64_t>(std::chrono::duration_cast<std::chrono::seconds>(t.time_since_epoch()).count());
    }

public:
    void
    record(mono_time const start, mono_time const end) noexcept {
        const duration span = end - start;
        ++_stats.count;
        _stats.total += span;
        _stats.last = span;
        if (span > _stats.max)
            _stats.max = span;
        if (const std::int64_t second = second_of(end); second != _second) {
            _previous_max = second == _second + 1 ? _second_max : duration::zero();
            _second_max   = duration::zero();
            _second       = second;
        }
        if (span > _second_max)
            _second_max = span;
    }

    /// The stats as of `now`: the sliding worst case keeps only the buckets of `now`'s second and the one before.
    [[nodiscard]] TimingStats
    snapshot(mono_time const now) const noexcept {
        TimingStats        s = _stats;
        const std::int64_t n = second_of(now);
        if (n == _second)
            s.recent_max = _second_max > _previous_max ? _second_max : _previous_max;
        else if (n == _second + 1)
            s.recent_max = _second_max;
        return s;
    }
};

// ---------------------------------------------------------------------------
// The CPU counter's rate (Huly QB-1013)
// ---------------------------------------------------------------------------

/**
 * @brief The CPU counter's rate against the monotonic clock -- `tsc_ticks()` ticks per nanosecond -- measured over
 *        `window`; 0 when the counter does not move (no usable counter).
 * @details Each end of the window reads the clock between two counter reads, `tries` times, and keeps the tightest
 *          such bracket, its clock reading paired with the middle of its two counter reads. A pair read one after the
 *          other takes whatever ran between its two reads -- an interrupt, a preemption, a VM exit -- for counter
 *          ticks or clock time, and the rate carries that delay multiplied by the window over it: a 1 ms delay
 *          between the closing pair's reads measured the counter six times too fast over a 200 µs window. A delay
 *          lands inside one bracket, which is then the wide one and is not kept; only a delay in every one of the
 *          `tries` brackets of an end gets through. `clock` returns a `qb::mono_time` and `counter` a
 *          `std::uint64_t`: qb passes `mono_now` and `tsc_ticks` (`calibrate_tsc_per_ns`), a test drives its own.
 */
template <typename Clock, typename Counter>
[[nodiscard]] double
measure_tsc_per_ns(Clock &&clock, Counter &&counter, duration const window, int const tries = 5) noexcept {
    struct end_reading {
        std::uint64_t ticks  = 0; ///< the middle of the bracket's two counter reads
        mono_time     at     = {};
        std::uint64_t spread = ~std::uint64_t{0}; ///< the bracket's width in ticks; all ones: no bracket kept
    };
    const auto read_end = [&clock, &counter, tries]() noexcept {
        end_reading best;
        for (int i = 0; i < tries; ++i) {
            const std::uint64_t before = counter();
            const mono_time     at     = clock();
            const std::uint64_t after  = counter();
            if (after >= before && after - before < best.spread)
                best = {before + (after - before) / 2, at, after - before};
        }
        return best;
    };
    const end_reading start = read_end();
    while (clock() - start.at < window) {
    }
    const end_reading end = read_end();
    const auto        ns  = std::chrono::duration_cast<std::chrono::nanoseconds>(end.at - start.at).count();
    if (start.spread == ~std::uint64_t{0} || end.spread == ~std::uint64_t{0} || ns <= 0 || end.ticks <= start.ticks)
        return 0.;
    return static_cast<double>(end.ticks - start.ticks) / static_cast<double>(ns);
}

/// The counter's rate as qb calibrates it, once per listener (its io cadence and its timer gate) and once per thread
/// that tracks its coroutines' suspensions: `measure_tsc_per_ns` over 200 µs of the monotonic clock.
[[nodiscard]] inline double
calibrate_tsc_per_ns() noexcept {
    return measure_tsc_per_ns([] { return mono_now(); }, [] { return tsc_ticks(); }, std::chrono::microseconds{200});
}

// ---------------------------------------------------------------------------
// The event loop's timer rule (Huly QB-1016)
// ---------------------------------------------------------------------------

/**
 * @brief Whether the event loop fires a timer due at `deadline` on a pass whose time is `now`, both on
 *        `ev_clock_now()`'s scale: when the deadline is STRICTLY before it, the way qev's `timers_reify` judges
 *        (`ANHE_at (timers [HEAP0]) < mn_now`).
 * @details A deadline exactly at the reading is not due: a pass that ran the loop on it ran `ev_run` for nothing and
 *          left the firing to the next pass -- and on a clock that moves in 100 ns steps (Windows') the first pass
 *          past a deadline reads it exactly, as a rule. The listener's timer gate judges with this, against the
 *          reading it then hands the loop (`ev_now_set`), so it runs the loop exactly when the loop will fire.
 */
[[nodiscard]] constexpr bool
ev_deadline_passed(double const deadline, double const now) noexcept {
    return deadline < now;
}

// ---------------------------------------------------------------------------
// A deadline from an event-loop span (Huly QB-1194)
// ---------------------------------------------------------------------------

/**
 * @brief The instant `seconds` -- a span in the event loop's `ev_tstamp` unit -- after `now` (a reading of the clock,
 *        never before its epoch), on the monotonic clock (`steady_clock`, the clock the loop's timers run on in every
 *        supported build), which no step of the time of day moves: the async TCP connector's deadline. The span is
 *        rounded to the nanosecond, so a `qb::duration` under about 26 days (2^51 ns) that went through `to_ev_seconds`
 *        comes back exact, where truncating can lose one (1001 ms). `mono_time::max()`, an instant never reached, stands
 *        for "none": for a span that is not positive (NaN included), and for one past what the clock can hold after
 *        `now` -- `qb::duration::max()`'s, for one: the sum would overflow.
 */
[[nodiscard]] inline mono_time
mono_deadline_after(double const seconds, mono_time const now) noexcept {
    if (!(seconds > 0.) || !(seconds < to_ev_seconds(duration::max())))
        return mono_time::max();
    const auto span = std::chrono::round<duration>(std::chrono::duration<double>(seconds)); // in range: the test above
    return span < mono_time::max() - now ? now + span : mono_time::max();
}

/// `mono_deadline_after(seconds, mono_now())`, reading the clock only for a span that may make a deadline.
[[nodiscard]] inline mono_time
mono_deadline_after(double const seconds) noexcept {
    return seconds > 0. ? mono_deadline_after(seconds, mono_now()) : mono_time::max();
}

// ---------------------------------------------------------------------------
// A monotonic reading in nanoseconds (Huly QB-1199)
// ---------------------------------------------------------------------------

/// `at` as the nanoseconds of its clock: the form in which a deadline, a breaker or a limiter counts (Huly QB-1420).
[[nodiscard]] inline std::uint64_t
mono_nanos(mono_time at) noexcept {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<duration>(at.time_since_epoch()).count());
}

/**
 * @brief `mono_now()` in nanoseconds since the monotonic clock's epoch: the unit qb-core keeps the delays it measures
 *        itself in -- an activation's deadline, a supervisor's restart window -- which no step of the time of day moves.
 *        `Actor::time()` stays a date, nanoseconds of the wall clock. Unlike a date, a reading means something only
 *        against another reading of the same boot: the clock's epoch is unspecified.
 */
[[nodiscard]] inline std::uint64_t
mono_nanos() noexcept {
    return mono_nanos(mono_now());
}

/**
 * @brief Whether `ns`, read as nanoseconds since the Unix epoch, falls within `within` -- ten years by default -- of the
 *        time of day: how a debug build tells a date from a `mono_nanos()` reading (Huly QB-1199). The monotonic clock
 *        counts from the boot on every supported system, decades away from the date: a deadline on it lands in the band
 *        only for a budget of about 47 to 67 years less the uptime, and `duration::max()` centuries past it. A time of day
 *        before 2001 is a clock never set (a board without its RTC, before NTP): it reads about the uptime, so it tells
 *        nothing apart, and nothing is near it.
 */
[[nodiscard]] inline bool
near_the_time_of_day(std::uint64_t const ns, duration const within = std::chrono::hours{24 * 3653}) noexcept {
    const auto day = static_cast<std::uint64_t>(unix_nanos(wall_now()));
    const auto w   = static_cast<std::uint64_t>(within.count());
    if (day < 978'307'200'000'000'000u) // 2001-01-01T00:00:00Z
        return false;
    return ns > day ? ns - day < w : day - ns < w;
}

} // namespace detail

} // namespace qb

#endif // QB_SYSTEM_TIME_H
