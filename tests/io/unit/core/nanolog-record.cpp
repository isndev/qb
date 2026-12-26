/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/core/nanolog-record.cpp
 * @brief nanolog's record (`nanolog::NanoLogLine`, which `qb::io::log::stream` names) and its NonGuaranteedLogger ring.
 *
 * A record is encoded on the logging thread and decoded on nanolog's writer thread, later. Four contracts follow, each
 * of which the encoding broke, and a fifth the writer thread's own formatting did:
 *
 *  - A record owns its text (Huly QB-366). Every `const char (&)[N]` was stored as a POINTER -- the form meant for
 *    string literals -- so a char buffer, a const local array or an array member was read by the writer thread after
 *    the logging code had changed it or freed it. Arrays are now copied, up to their first NUL and never past their
 *    end; borrowing static text is explicit (`NanoLogLine::string_literal_t`).
 *  - A text field is its whole length (Huly QB-367). It was written with a NUL terminator and read up to the first
 *    NUL, so a std::string with an inner NUL cut the record and the bytes after it were decoded as type tags.
 *  - A NonGuaranteedLogger ring is never empty (Huly QB-368). Its capacity, `MB * 4096` items, was computed in 32 bits
 *    and wrapped to 0 at 1 048 576 MB; the writer thread then computed `index % 0`. A capacity of 2^32 items or more
 *    is refused before its slots are allocated or its writer thread started. Nor does an overrun leave its newest lines
 *    in the ring (Huly QB-1284): the reader, passed by a lap, waited at a slot no line had come back to.
 *  - A record throws nothing of its own (Huly QB-1283). A field it cannot hold -- its growth on the heap fails -- or
 *    format -- its operator<< threw a std::exception, or left its stream failed -- cuts the line there and says why; the
 *    growth is made to fail through nanolog's allocation hook, as guaranteed-logger-buffer does. What else leaves a
 *    field's operator<< -- an object of another type, the end of its thread -- leaves the statement (Huly QB-1284).
 *  - A line's timestamp is printed by nanolog itself (Huly QB-1283). It went through `strftime()`, the C
 *    library's door to the time zone: on macOS the writer thread's first `strftime()` opened `/etc/localtime` and
 *    `/var/db/timezone/zoneinfo/posixrules` and closed them (an `open()` interposer saw both, once a process, on a
 *    thread other than the main one, in each of the 18 processes of 20 whose lines qb's macOS CI printed;
 *    none in 20 with this printing; Apple's `strftime()` calls `tzset()`, read in its source), for a
 *    timestamp that is UTC. Those descriptors, open for an instant on another thread, were read as a leak by a test
 *    that counts the process's descriptors (three reds of the macOS CI), and every line paid the call. The fields of
 *    qb's own UTC breakdown are printed instead: the same bytes wherever every C library's `strftime()` writes the same
 *    -- the years 1970 to 9999 --, and nanolog.cpp goes through no door of the C library to the time zone at all: here
 *    it is compiled with each of them a name nothing declares. The count is signed: a clock before 1970
 *    prints its date -- read as unsigned it printed a year near 586 524, the one the Microsoft `strftime()` had ended
 *    the process on.
 *
 * The record is driven directly (stringify() is what the writer thread calls), the logger through a private copy of
 * nanolog.cpp like guaranteed-logger-buffer's: no global logger, no qb-io archive.
 */

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip> // read before the fence below: its put_time() is a name the fence holds
#include <ios>
#include <iterator>
#include <limits>
#include <locale> // and its time_put
#include <memory>
#include <mutex>
#include <new>
#include <ostream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>
#include <fcntl.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <io.h>
#include <share.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif
#ifndef _MSC_VER
#include <cxxabi.h>
#include <unwind.h>
#endif

#include <gtest/gtest.h>

// Every header nanolog.cpp includes is included here, before it: below, `strftime` and its kin are made names nothing
// declares for nanolog.cpp's own text, and a header may declare or call them -- qb/system/time.h's format_utc() does.
#include <qb/system/time.h>
#include <qb/utility/branch_hints.h>
#include <qb/utility/build_macros.h>
#define NANOLOG_TEST_TEXT_FIELD 1000 // a field's longest text, 4 GiB elsewhere
#include <qb/vendor/nanolog/nanolog.h>

namespace nanolog_record_test {
// The phases nanolog.cpp announces to a test that defines NANOLOG_TEST_HOOK (see guaranteed-logger-buffer); two act here:
// `allocating`, armed, makes the next growth of a record (kind 2) throw std::bad_alloc, as the allocation would; and
// `ring_passed` runs what a case set for its own thread, each time a reader that was passed has chosen its next record.
enum Phase { before_publish, after_publish, destroyed, writer_draining, writer_wrote, stopping, allocating, rotated, ring_passed };
std::atomic<bool>                         fail_next_growth{false};
thread_local std::function<void()> const *when_passed = nullptr;

inline void
hook(int phase, unsigned int index) {
    if (phase == allocating && index == 2 && fail_next_growth.exchange(false))
        throw std::bad_alloc();
    if (phase == ring_passed && when_passed != nullptr)
        (*when_passed)();
}
} // namespace nanolog_record_test

#define NANOLOG_TEST_HOOK(phase, index) ::nanolog_record_test::hook(::nanolog_record_test::phase, index)
// nanolog.cpp reaches the time zone through no name (Huly QB-1283): in the file included below, each name below
// is a name nothing declares -- a
// call of it, its address, any spelling of it does not compile: object-like macros. The C library's formatters (glibc's
// wcsftime_l() among them, strftime_l()'s wide twin), its local-time conversions (glibc's and Apple's timelocal() among
// them) and its UTC ones too, which glibc runs through its time-zone setup the first time; its parsers that convert
// through local time (glibc's strptime() and strptime_l() -- "%s" --, getdate() and getdate_r()) and Apple's own doors
// (tzsetwall(), time2posix(), posix2time()); the Microsoft CRT's own (the 32- and 64-bit localtime, mktime, ctime and
// _wctime, _tzset, _strftime_l, _wcsftime_l, ctime_s); the C++ library's (std::chrono's time zones -- current_zone(),
// locate_zone(), get_tzdb(), get_tzdb_list(), reload_tzdb() and remote_version(), zoned_time and its alias
// zoned_seconds, and zoned_traits, whose default_zone() calls locate_zone() in its inline body, as zoned_time's
// constructors call it --, its clocks that count leap seconds -- utc_clock, tai_clock, gps_clock, their time_point and
// seconds names, clock_cast() and get_leap_second_info(): libstdc++ reads the time-zone database for them once the leap
// table built into it has expired, MSVC's STL on their first use --, file_clock, whose to_utc() reaches MSVC's through
// utc_clock for a time before June 2018, and std::time_put, std::put_time, whose headers are read above for it); and
// qb's three that call one (`qb::safe_localtime()`, `qb::format_utc()` and `qb::to_iso8601()`, which calls it: inline,
// their bodies read above, before the fence). All but `gmtime`, nanolog.cpp's own variable of that name: there a call
// alone is refused (a function-like macro). What it cannot see: a function of another translation unit, or a body in a
// header read above, that reaches the time zone under a name the list does not hold -- the list holds the names
// nanolog.cpp would write, not what they call. A header nanolog.cpp comes to include belongs in the list above: read
// after the fence, its names would be renamed with nanolog.cpp's own, and a call of one would compile.
#define strftime nanolog_cpp_reaches_no_time_zone_strftime
#define strftime_l nanolog_cpp_reaches_no_time_zone_strftime_l
#define wcsftime nanolog_cpp_reaches_no_time_zone_wcsftime
#define put_time nanolog_cpp_reaches_no_time_zone_put_time
#define localtime nanolog_cpp_reaches_no_time_zone_localtime
#define localtime_r nanolog_cpp_reaches_no_time_zone_localtime_r
#define localtime_s nanolog_cpp_reaches_no_time_zone_localtime_s
#define gmtime(...) nanolog_cpp_reaches_no_time_zone_gmtime(__VA_ARGS__)
#define gmtime_r nanolog_cpp_reaches_no_time_zone_gmtime_r
#define gmtime_s nanolog_cpp_reaches_no_time_zone_gmtime_s
#define mktime nanolog_cpp_reaches_no_time_zone_mktime
#define timegm nanolog_cpp_reaches_no_time_zone_timegm
#define tzset nanolog_cpp_reaches_no_time_zone_tzset
#define ctime nanolog_cpp_reaches_no_time_zone_ctime
#define ctime_r nanolog_cpp_reaches_no_time_zone_ctime_r
#define asctime nanolog_cpp_reaches_no_time_zone_asctime
#define asctime_r nanolog_cpp_reaches_no_time_zone_asctime_r
#define timelocal nanolog_cpp_reaches_no_time_zone_timelocal
#define _localtime64_s nanolog_cpp_reaches_no_time_zone__localtime64_s
#define _localtime32_s nanolog_cpp_reaches_no_time_zone__localtime32_s
#define _localtime64 nanolog_cpp_reaches_no_time_zone__localtime64
#define _localtime32 nanolog_cpp_reaches_no_time_zone__localtime32
#define _mktime64 nanolog_cpp_reaches_no_time_zone__mktime64
#define _mktime32 nanolog_cpp_reaches_no_time_zone__mktime32
#define _tzset nanolog_cpp_reaches_no_time_zone__tzset
#define _strftime_l nanolog_cpp_reaches_no_time_zone__strftime_l
#define _wcsftime_l nanolog_cpp_reaches_no_time_zone__wcsftime_l
#define ctime_s nanolog_cpp_reaches_no_time_zone_ctime_s
#define _ctime64 nanolog_cpp_reaches_no_time_zone__ctime64
#define _ctime32 nanolog_cpp_reaches_no_time_zone__ctime32
#define _ctime64_s nanolog_cpp_reaches_no_time_zone__ctime64_s
#define _ctime32_s nanolog_cpp_reaches_no_time_zone__ctime32_s
#define _wctime nanolog_cpp_reaches_no_time_zone__wctime
#define _wctime32 nanolog_cpp_reaches_no_time_zone__wctime32
#define _wctime64 nanolog_cpp_reaches_no_time_zone__wctime64
#define _wctime_s nanolog_cpp_reaches_no_time_zone__wctime_s
#define _wctime32_s nanolog_cpp_reaches_no_time_zone__wctime32_s
#define _wctime64_s nanolog_cpp_reaches_no_time_zone__wctime64_s
#define current_zone nanolog_cpp_reaches_no_time_zone_current_zone
#define locate_zone nanolog_cpp_reaches_no_time_zone_locate_zone
#define get_tzdb nanolog_cpp_reaches_no_time_zone_get_tzdb
#define get_tzdb_list nanolog_cpp_reaches_no_time_zone_get_tzdb_list
#define reload_tzdb nanolog_cpp_reaches_no_time_zone_reload_tzdb
#define zoned_time nanolog_cpp_reaches_no_time_zone_zoned_time
#define time_put nanolog_cpp_reaches_no_time_zone_time_put
#define zoned_traits nanolog_cpp_reaches_no_time_zone_zoned_traits
#define utc_clock nanolog_cpp_reaches_no_time_zone_utc_clock
#define utc_time nanolog_cpp_reaches_no_time_zone_utc_time
#define utc_seconds nanolog_cpp_reaches_no_time_zone_utc_seconds
#define tai_clock nanolog_cpp_reaches_no_time_zone_tai_clock
#define tai_time nanolog_cpp_reaches_no_time_zone_tai_time
#define tai_seconds nanolog_cpp_reaches_no_time_zone_tai_seconds
#define gps_clock nanolog_cpp_reaches_no_time_zone_gps_clock
#define gps_time nanolog_cpp_reaches_no_time_zone_gps_time
#define gps_seconds nanolog_cpp_reaches_no_time_zone_gps_seconds
#define clock_cast nanolog_cpp_reaches_no_time_zone_clock_cast
#define get_leap_second_info nanolog_cpp_reaches_no_time_zone_get_leap_second_info
#define strptime nanolog_cpp_reaches_no_time_zone_strptime
#define strptime_l nanolog_cpp_reaches_no_time_zone_strptime_l
#define getdate nanolog_cpp_reaches_no_time_zone_getdate
#define getdate_r nanolog_cpp_reaches_no_time_zone_getdate_r
#define tzsetwall nanolog_cpp_reaches_no_time_zone_tzsetwall
#define time2posix nanolog_cpp_reaches_no_time_zone_time2posix
#define posix2time nanolog_cpp_reaches_no_time_zone_posix2time
#define zoned_seconds nanolog_cpp_reaches_no_time_zone_zoned_seconds
#define remote_version nanolog_cpp_reaches_no_time_zone_remote_version
#define file_clock nanolog_cpp_reaches_no_time_zone_file_clock
#define wcsftime_l nanolog_cpp_reaches_no_time_zone_wcsftime_l
#define safe_localtime nanolog_cpp_reaches_no_time_zone_safe_localtime
#define format_utc nanolog_cpp_reaches_no_time_zone_format_utc
#define to_iso8601 nanolog_cpp_reaches_no_time_zone_to_iso8601
#include <qb/vendor/nanolog/nanolog.cpp>
#undef strftime
#undef strftime_l
#undef wcsftime
#undef put_time
#undef localtime
#undef localtime_r
#undef localtime_s
#undef gmtime
#undef gmtime_r
#undef gmtime_s
#undef mktime
#undef timegm
#undef tzset
#undef ctime
#undef ctime_r
#undef asctime
#undef asctime_r
#undef timelocal
#undef _localtime64_s
#undef _localtime32_s
#undef _localtime64
#undef _localtime32
#undef _mktime64
#undef _mktime32
#undef _tzset
#undef _strftime_l
#undef _wcsftime_l
#undef ctime_s
#undef _ctime64
#undef _ctime32
#undef _ctime64_s
#undef _ctime32_s
#undef _wctime
#undef _wctime32
#undef _wctime64
#undef _wctime_s
#undef _wctime32_s
#undef _wctime64_s
#undef current_zone
#undef locate_zone
#undef get_tzdb
#undef get_tzdb_list
#undef reload_tzdb
#undef zoned_time
#undef zoned_traits
#undef utc_clock
#undef utc_time
#undef utc_seconds
#undef tai_clock
#undef tai_time
#undef tai_seconds
#undef gps_clock
#undef gps_time
#undef gps_seconds
#undef clock_cast
#undef get_leap_second_info
#undef strptime
#undef strptime_l
#undef getdate
#undef getdate_r
#undef tzsetwall
#undef time2posix
#undef posix2time
#undef zoned_seconds
#undef remote_version
#undef file_clock
#undef wcsftime_l
#undef time_put
#undef safe_localtime
#undef format_utc
#undef to_iso8601

namespace nanolog_record_test {

nanolog::NanoLogLine
record() {
    return nanolog::NanoLogLine{nanolog::LogLevel::INFO, "nanolog-record.cpp", "fn", 1};
}

// What a record writes after its header `[time][level][thread][fn:line] `, without the line's '\n'.
std::string
payload_of(nanolog::NanoLogLine &line) {
    std::ostringstream out;
    line.stringify(out);
    const std::string text  = out.str();
    const auto        start = text.find("[fn:1] ");
    if (start == std::string::npos || text.empty() || text.back() != '\n')
        return "<malformed record: " + text + ">";
    return text.substr(start + 7, text.size() - (start + 7) - 1);
}

// A unique, empty directory per test and per run (two runs of the binary at once must not share one), removed
// afterwards.
class ScratchDir {
public:
    ScratchDir() {
        const auto *info = ::testing::UnitTest::GetInstance()->current_test_info();
        _path            = std::filesystem::temp_directory_path()
                           / (std::string("qb-nanolog-record-") + info->name() + "-" + std::to_string(std::random_device{}()));
        std::error_code ec;
        std::filesystem::remove_all(_path, ec);
        std::filesystem::create_directories(_path);
    }
    ~ScratchDir() {
        std::error_code ec;
        std::filesystem::remove_all(_path, ec);
    }
    std::filesystem::path const &
    path() const noexcept {
        return _path;
    }

private:
    std::filesystem::path _path;
};

// The working directory of a case that logs through the logger; and no logger once it ends: the case that opens the default
// log needs that none is published, whatever ran before it.
class InDirectory {
public:
    explicit InDirectory(std::filesystem::path const &directory)
        : _before(std::filesystem::current_path()) {
        std::filesystem::current_path(directory);
    }
    ~InDirectory() {
        if (nanolog::NanoLogger *const logger = nanolog::atomic_nanologger.exchange(nullptr))
            logger->stop();
        std::filesystem::current_path(_before);
    }

private:
    std::filesystem::path const _before;
};

} // namespace nanolog_record_test

// =============================================================================
// THE RECORD OWNS ITS TEXT (Huly QB-366)
// =============================================================================

/**
 * @test A char array is copied into the record: what the writer thread prints is what was logged.
 * @brief A buffer modified after the log statement is the deterministic witness (a pointer reads the new text), an
 *        array member freed before stringify() the lifetime one (a pointer reads freed memory: ASan reports it), an
 *        unterminated array the bound (a pointer reads past it).
 */
TEST(NanoLogRecord, ACharArrayIsCopiedNotBorrowed) {
    using nanolog_record_test::payload_of;

    auto line       = nanolog_record_test::record();
    char buffer[16] = "first";
    line << buffer;
    std::strcpy(buffer, "SECOND");
    EXPECT_EQ(payload_of(line), "first") << "the record read the buffer when it was written out, not when it was logged";

    struct Holder {
        const char text[8];
    };
    auto held       = std::make_unique<Holder>(Holder{"held"});
    auto from_freed = nanolog_record_test::record();
    from_freed << held->text << '|';
    held.reset();
    EXPECT_EQ(payload_of(from_freed), "held|") << "the record pointed into an array that is gone";

    // An array is a C string bounded by its size: up to its first NUL, never past its end.
    auto       bounded         = nanolog_record_test::record();
    const char unterminated[3] = {'a', 'b', 'c'};
    const char inner_nul[6]    = {'x', '\0', 'y', 'y', 'y', '\0'};
    bounded << unterminated << '|' << inner_nul << '|';
    EXPECT_EQ(payload_of(bounded), "abc|x|");

    // Controls: a literal, a std::string, a std::string_view and a C string read the same before and after.
    auto        controls = nanolog_record_test::record();
    std::string owned("owned");
    const char *pointer = "pointer";
    controls << "literal " << owned << ' ' << std::string_view("view") << ' ' << pointer << ' ' << 7 << ' ' << 2.5;
    EXPECT_EQ(payload_of(controls), "literal owned view pointer 7 2.5");
}

/**
 * @test Static text can still be borrowed, by saying so: `string_literal_t` stores the pointer, not the characters.
 */
TEST(NanoLogRecord, StaticTextIsBorrowedOnlyWhenTheCallerSaysSo) {
    static const char banner[] = "static banner";
    auto              line     = nanolog_record_test::record();
    line << nanolog::NanoLogLine::string_literal_t(banner) << " / " << 1u;
    EXPECT_EQ(nanolog_record_test::payload_of(line), "static banner / 1");
}

// =============================================================================
// A TEXT FIELD IS ITS WHOLE LENGTH (Huly QB-367)
// =============================================================================

/**
 * @test A string or string_view with NUL bytes is written whole, and the fields after it are intact.
 * @brief The text field was NUL-terminated and decoded up to its first NUL: the rest of the text was then read as
 *        type tags -- the record was cut, or decoded as other values.
 */
TEST(NanoLogRecord, ATextFieldKeepsItsInnerNulAndTheFieldsAfterIt) {
    using namespace std::string_literals;
    for (const std::string &text : {"ab\0cd"s, "\0ab"s, "ab\0"s, "\0"s, "a\0\x03\0b"s, "plain"s}) {
        auto line = nanolog_record_test::record();
        line << text << 42 << ' ' << std::string("tail");
        EXPECT_EQ(nanolog_record_test::payload_of(line), text + "42 tail") << "std::string of " << text.size() << " bytes";

        auto viewed = nanolog_record_test::record();
        viewed << std::string_view(text) << 4.5;
        EXPECT_EQ(nanolog_record_test::payload_of(viewed), text + "4.5") << "std::string_view of " << text.size() << " bytes";
    }

    // A record that spills to the heap buffer carries long text fields whole too.
    const std::string long_text = std::string(300, 'L') + '\0' + std::string(300, 'R');
    auto              spilled   = nanolog_record_test::record();
    spilled << long_text << '|' << long_text;
    EXPECT_EQ(nanolog_record_test::payload_of(spilled), long_text + "|" + long_text);
}

// =============================================================================
// WHAT A FIELD THROWS, AND WHAT THE RECORD CANNOT HOLD (Huly QB-1283)
// =============================================================================

namespace nanolog_record_test {
// A field whose operator<< fails its stream, as a standard inserter does with what it catches.
struct FailsItsStream {};

// A streambuf whose every read throws: the streambuf inserter catches it, and fails its stream.
struct Unreadable : std::streambuf {
    int_type
    underflow() override {
        throw std::runtime_error("this streambuf cannot be read");
    }
};

std::ostream &
operator<<(std::ostream &os, FailsItsStream const &) {
    os << "half";
    os.setstate(std::ios::badbit);
    return os;
}

// A program's own error, a std::exception by its base only.
struct Unprintable : std::exception {};

// A field whose operator<< throws a std::exception -- which one chosen per case --, counting its calls.
struct Throws {
    enum What { runtime_error, derived, own, out_of_memory, bad_length };
    What        what  = runtime_error;
    mutable int calls = 0;
};

std::ostream &
operator<<([[maybe_unused]] std::ostream &os, Throws const &field) {
    ++field.calls;
    switch (field.what) {
        case Throws::derived:
            throw std::ios_base::failure("this field cannot be written");
        case Throws::own:
            throw Unprintable();
        case Throws::out_of_memory:
            throw std::bad_alloc();
        case Throws::bad_length:
            throw std::bad_array_new_length();
        default:
            throw std::runtime_error("this field cannot be formatted");
    }
}
} // namespace nanolog_record_test

/**
 * @test A field the record cannot hold cuts the line there, and the line says why; a record moved keeps its cut.
 * @brief A record grows past its own buffer on the heap; that allocation threw std::bad_alloc out of the log statement
 *        -- from a noexcept frame, the end of the process. Now the field is not recorded, nor any after
 *        it -- the literal and the integer would fit the buffer, and a line with a hole would read as whole --, and the
 *        line ends with the cause. The record had also set its new capacity before the allocation that threw.
 */
TEST(NanoLogRecord, AFieldTheRecordCannotHoldCutsTheLineAndSaysWhy) {
    auto line = nanolog_record_test::record();
    nanolog_record_test::fail_next_growth.store(true);
    line << "kept " << std::string(600, 'x') << " after " << 42;
    EXPECT_FALSE(nanolog_record_test::fail_next_growth.load()) << "the record never grew: nothing was made to fail";
    auto moved = std::move(line);
    EXPECT_EQ(nanolog_record_test::payload_of(moved), "kept  [cut: memory exhausted]");

    // Cut on the heap: a record that grew once, then cannot grow again.
    auto spilled = nanolog_record_test::record();
    spilled << std::string(300, 'a');
    nanolog_record_test::fail_next_growth.store(true);
    spilled << std::string(600, 'b') << 'c';
    EXPECT_EQ(nanolog_record_test::payload_of(spilled), std::string(300, 'a') + " [cut: memory exhausted]");
}

/**
 * @test A field whose operator<< throws a std::exception cuts the line there, and the line says why -- a std::bad_alloc as
 *       memory exhausted --; no later field is formatted, and the next line is whole.
 * @brief The field's exception went out of the log statement (a noexcept frame ended the process).
 */
TEST(NanoLogRecord, AFieldWhoseFormattingThrowsCutsTheLineAndSaysWhy) {
    using nanolog_record_test::Throws;
    for (auto const what : {Throws::runtime_error, Throws::derived, Throws::own, Throws::out_of_memory, Throws::bad_length}) {
        SCOPED_TRACE(static_cast<int>(what));
        bool const   memory = what == Throws::out_of_memory || what == Throws::bad_length;
        Throws const field{what};
        auto         line = nanolog_record_test::record();
        line << "kept " << field << " after " << 42 << field;
        EXPECT_EQ(nanolog_record_test::payload_of(line),
                  memory ? "kept  [cut: memory exhausted]" : "kept  [cut: a field could not be formatted]");
        EXPECT_EQ(field.calls, 1) << "a field after the cut was formatted";
        auto next = nanolog_record_test::record();
        next << "whole " << 42;
        EXPECT_EQ(nanolog_record_test::payload_of(next), "whole 42");
    }

    // An inserter that fails its stream -- a standard one does, on an exception it catches -- cuts the line as a
    // throw does: the text it wrote before failing is not recorded (it was recorded, and the line went on).
    auto failed = nanolog_record_test::record();
    failed << "kept " << nanolog_record_test::FailsItsStream{} << " after";
    EXPECT_EQ(nanolog_record_test::payload_of(failed), "kept  [cut: a field could not be formatted]");

    // A failbit is the stream's verdict too: a streambuf whose read throws is caught by the inserter, which sets
    // failbit -- not badbit -- for it, as for one with nothing to insert (the standard's rule). Both cut (with a
    // cut on badbit alone the first was recorded, empty, and the line went on).
    nanolog_record_test::Unreadable unreadable;
    auto                            read_failed = nanolog_record_test::record();
    read_failed << "kept " << &unreadable << " after";
    EXPECT_EQ(nanolog_record_test::payload_of(read_failed), "kept  [cut: a field could not be formatted]");
    std::stringbuf empty;
    auto           nothing_inserted = nanolog_record_test::record();
    nothing_inserted << "kept " << &empty << " after";
    EXPECT_EQ(nanolog_record_test::payload_of(nothing_inserted), "kept  [cut: a field could not be formatted]");
}

/**
 * @test A scalar field the record cannot hold cuts the line there too
 * @brief The scalar's own path out of line, `encode_scalar()`, cuts the record when its growth fails --
 *        no case made it fail. Single characters fill the record until one needs it to grow, which is made to fail.
 */
TEST(NanoLogRecord, AScalarTheRecordCannotHoldCutsTheLineToo) {
    auto        line = nanolog_record_test::record();
    std::size_t sent = 0;
    nanolog_record_test::fail_next_growth.store(true);
    while (sent < 1000 && nanolog_record_test::fail_next_growth.load()) {
        line << 'x';
        ++sent;
    }
    ASSERT_FALSE(nanolog_record_test::fail_next_growth.load()) << "the record never grew";
    line << 'y' << 7 << "tail";
    EXPECT_EQ(nanolog_record_test::payload_of(line), std::string(sent - 1, 'x') + " [cut: memory exhausted]");
}

/**
 * @test A text longer than a field may be -- 4 GiB; 1000 bytes in this unit -- is consecutive fields, and reads back whole;
 *       cut when a later one finds no memory, the line keeps the fields before it, and says so.
 */
TEST(NanoLogRecord, ATextLongerThanAFieldIsWrittenWhole) {
    std::string text(3500, ' ');
    for (std::size_t i = 0; i < text.size(); ++i)
        text[i] = static_cast<char>('a' + i * 7 % 26);
    for (std::size_t const before : {0u, 100u, 1000u})
        for (std::size_t const length : {999u, 1000u, 1001u, 1999u, 2000u, 2001u, 3500u}) {
            auto line = nanolog_record_test::record();
            line << std::string_view(text).substr(0, before) << std::string_view(text).substr(0, length) << 'z' << 7;
            EXPECT_EQ(nanolog_record_test::payload_of(line), text.substr(0, before) + text.substr(0, length) + "z7")
                << length << " bytes after " << before;
        }

    auto line = nanolog_record_test::record();
    line << std::string_view(text).substr(0, 1000) << 'x'; // which doubles its buffer: 1000 bytes more fit, not 1500
    nanolog_record_test::fail_next_growth.store(true);
    line << std::string_view(text).substr(0, 1500) << 'z' << 7;
    EXPECT_FALSE(nanolog_record_test::fail_next_growth.load()) << "the record never grew";
    EXPECT_EQ(nanolog_record_test::payload_of(line), text.substr(0, 1000) + 'x' + text.substr(0, 1000) + " [cut: memory exhausted]");
}

namespace nanolog_record_test {
// A type the program encodes itself, as nanolog encodes its own: by a specialization, which has the template's noexcept,
// none, or does not compile.
struct Money {
    std::int64_t cents;
};
} // namespace nanolog_record_test

template <>
inline nanolog::NanoLogLine &nanolog::NanoLogLine::operator<< <nanolog_record_test::Money>(nanolog_record_test::Money const &money) {
    return *this << money.cents << " cents";
}

/**
 * @test Every line names the thread that logged it, the first one and those after it, which read the name back (Huly
 *       QB-1284).
 */
TEST(NanoLogRecord, EveryLineNamesItsThread) {
    auto const named = [] {
        std::ostringstream id;
        id << '[' << std::this_thread::get_id() << "][fn:1] ";
        for (int n = 0; n < 3; ++n) {
            std::ostringstream out;
            nanolog_record_test::record().stringify(out);
            EXPECT_NE(out.str().find(id.str()), std::string::npos) << "line " << n << ": " << out.str();
        }
    };
    named();
    std::thread(named).join();
    named();
}

/**
 * @test The program may specialize the record's operator<< for a type of its own, as nanolog does for the types it
 *       encodes (Huly QB-1284): it did not compile once the template was noexcept for every type.
 */
TEST(NanoLogRecord, AProgramEncodesATypeOfItsOwn) {
    auto line = nanolog_record_test::record();
    line << "total " << nanolog_record_test::Money{5};
    EXPECT_EQ(nanolog_record_test::payload_of(line), "total 5 cents");
}

namespace nanolog_record_test {
// A type of the program's: its operator<< writes a text, and may go back in the stream to write over a part of it.
struct Printed {
    std::string    text;
    std::streamoff back_to = -1;

    friend std::ostream &
    operator<<(std::ostream &os, Printed const &field) {
        os << field.text;
        if (field.back_to >= 0)
            os.seekp(field.back_to) << '*';
        return os;
    }
};
} // namespace nanolog_record_test

/**
 * @test The text a program's type gives its stream is recorded whole -- whatever its length, a NUL inside it, the stream left
 *       in the middle of it --, or cuts the line where the record finds no memory for it (Huly QB-1284).
 */
TEST(NanoLogRecord, AProgramsTypeIsRecordedAsItsStreamHoldsIt) {
    using nanolog_record_test::payload_of;
    using nanolog_record_test::Printed;
    std::string text(3500, ' ');
    for (std::size_t i = 0; i < text.size(); ++i)
        text[i] = static_cast<char>('a' + i * 7 % 26);
    text[7] = '\0';
    for (std::size_t const length : {0u, 1u, 15u, 16u, 200u, 300u, 1000u, 1001u, 3500u}) {
        auto line = nanolog_record_test::record();
        line << "a " << Printed{text.substr(0, length)} << 'z' << 7;
        EXPECT_EQ(payload_of(line), "a " + text.substr(0, length) + "z7") << length << " bytes";
    }

    auto over = nanolog_record_test::record();
    over << "a " << Printed{"0123456789", 3} << 'z';
    EXPECT_EQ(payload_of(over), "a 012*456789z");

    auto cut = nanolog_record_test::record();
    nanolog_record_test::fail_next_growth.store(true);
    cut << "a " << Printed{text.substr(0, 900)} << 'z';
    EXPECT_FALSE(nanolog_record_test::fail_next_growth.load()) << "the record never grew";
    EXPECT_EQ(payload_of(cut), "a  [cut: memory exhausted]");
}

namespace nanolog_record_test {
// A field whose operator<< prints the exception its thread is handling, as a program that logs its errors through one
// function does.
struct WhatIsHandled {
    friend std::ostream &
    operator<<(std::ostream &os, WhatIsHandled const &) {
        try {
            throw;
        } catch (std::exception const &e) {
            os << e.what();
        }
        return os;
    }
};

// The text of an exception kept, "none" for none: two are compared by it, since a C++ runtime may give a copy of the one
// handled each time it is asked for it.
std::string
text_of(std::exception_ptr const &kept) {
    if (kept == nullptr)
        return "none";
    try {
        std::rethrow_exception(kept);
    } catch (std::exception const &e) {
        return e.what();
    }
}

// A program's class that is no std::exception, by the address it was thrown at.
struct Refusal {
    int            code;
    Refusal const *thrown;
    explicit Refusal(int const with)
        : code(with)
        , thrown(this) {}
    Refusal(Refusal const &) = default;
    virtual ~Refusal()       = default;
};

// A field whose operator<< throws what is no std::exception: itself, again from where it was kept, or with the exception
// handled there nested in it.
struct ThrowsAnother {
    enum How { number, object, kept_number, kept_object, nesting };
    How                how;
    std::exception_ptr kept{};

    friend std::ostream &
    operator<<(std::ostream &os, ThrowsAnother const &field) {
        os << "never recorded";
        switch (field.how) {
            case number:
                throw 42;
            case object:
                throw Refusal(43);
            case nesting:
                std::throw_with_nested(Refusal(44));
            default:
                std::rethrow_exception(field.kept);
        }
    }
};

// A field whose operator<< logs a line of its own, one field of which throws.
struct LogsAField {
    std::string               &line;
    ThrowsAnother const *const other = nullptr;

    friend std::ostream &
    operator<<(std::ostream &os, LogsAField const &field) {
        auto own = record();
        own << "inner ";
        if (field.other == nullptr)
            own << Throws{} << " after";
        else
            own << *field.other << " after";
        field.line = payload_of(own);
        return os << "a field that logs";
    }
};
} // namespace nanolog_record_test

/**
 * @test A statement in a catch block is the statement it is anywhere else (Huly QB-1284): a field that throws a
 *       std::exception cuts the line and leaves nothing of it; the thread still handles what it handled, and its fields see
 *       it.
 */
TEST(NanoLogRecord, AStatementInACatchBlockKeepsItsFieldsExceptionsAndTheOneHandled) {
    using nanolog_record_test::payload_of;
    nanolog_record_test::Throws const throws, exhausted{nanolog_record_test::Throws::out_of_memory};
    int                               rethrown = 0;
    try {
        throw std::logic_error("outer");
    } catch (std::logic_error const &) {
        try {
            throw std::range_error("inner");
        } catch (std::range_error const &) {
            auto seen = nanolog_record_test::record(), cut = nanolog_record_test::record(), short_of_memory = nanolog_record_test::record();
            seen << "handling " << nanolog_record_test::WhatIsHandled{} << '.';
            cut << "kept " << throws << " after";
            short_of_memory << "kept " << exhausted << " after";
            EXPECT_EQ(payload_of(seen), "handling inner.");
            EXPECT_EQ(payload_of(cut), "kept  [cut: a field could not be formatted]");
            EXPECT_EQ(payload_of(short_of_memory), "kept  [cut: memory exhausted]");
            EXPECT_EQ(nanolog_record_test::text_of(std::current_exception()), "inner");
            EXPECT_EQ(std::uncaught_exceptions(), 0);
            try {
                throw;
            } catch (std::range_error const &again) {
                rethrown += std::string_view(again.what()) == "inner";
            }
        }
        try {
            throw;
        } catch (std::logic_error const &again) {
            rethrown += std::string_view(again.what()) == "outer";
        }
    }
    EXPECT_EQ(rethrown, 2) << "the statements did not leave the handled exceptions as they were";
    EXPECT_EQ(std::current_exception(), nullptr);
}

namespace nanolog_record_test {
// A line whose field throws what is no std::exception: the program's handler gets it, its thread handling what it handled.
void
expect_to_leave(ThrowsAnother const &field, int const code) {
    SCOPED_TRACE("how " + std::to_string(static_cast<int>(field.how)));
    auto const handled  = text_of(std::current_exception());
    int const  uncaught = std::uncaught_exceptions();
    bool       returned = false;
    int        got      = 0;
    try {
        auto line = record();
        line << "kept " << field << " after";
        returned = true;
    } catch (int const number) {
        got = number;
    } catch (Refusal const &refusal) {
        got = refusal.code;
        if (field.how == ThrowsAnother::object) {
            EXPECT_EQ(&refusal, refusal.thrown) << "the program's handler got a copy";
        }
        auto const *const nested = dynamic_cast<std::nested_exception const *>(&refusal);
        EXPECT_EQ(nested != nullptr, field.how == ThrowsAnother::nesting);
        if (nested != nullptr) {
            EXPECT_EQ(text_of(nested->nested_ptr()), handled);
        }
    }
    EXPECT_FALSE(returned) << "the statement kept what is no std::exception";
    EXPECT_EQ(got, code);
    EXPECT_EQ(text_of(std::current_exception()), handled);
    EXPECT_EQ(std::uncaught_exceptions(), uncaught);
}
} // namespace nanolog_record_test

/**
 * @test What a field throws that is no std::exception leaves the statement as it was thrown, for the program's own handler,
 *       in a catch block too (Huly QB-1284).
 */
TEST(NanoLogRecord, WhatIsNoStdExceptionLeavesTheStatementAsItWasThrown) {
    using namespace nanolog_record_test;
    std::vector<std::pair<ThrowsAnother, int>> const fields{
        {{ThrowsAnother::number}, 42},
        {{ThrowsAnother::object}, 43},
        {{ThrowsAnother::nesting}, 44},
        {{ThrowsAnother::kept_number, std::make_exception_ptr(45)}, 45},
        {{ThrowsAnother::kept_object, std::make_exception_ptr(Refusal(46))}, 46}
    };
    for (auto const &[field, code] : fields)
        expect_to_leave(field, code);
    try {
        throw std::logic_error("outer");
    } catch (std::logic_error const &) {
        try {
            throw std::range_error("inner");
        } catch (std::range_error const &) {
            for (auto const &[field, code] : fields)
                expect_to_leave(field, code);
        }
    }
}

/**
 * @test A field whose operator<< logs: the line inside is cut by its own field, or left by what that one throws, and the line
 *       outside is what its own field gives it.
 */
TEST(NanoLogRecord, AFieldThatLogsCutsItsOwnLineOnly) {
    using namespace nanolog_record_test;
    std::string inner;
    auto        outer = record();
    outer << "outer " << LogsAField{inner} << " after";
    EXPECT_EQ(inner, "inner  [cut: a field could not be formatted]");
    EXPECT_EQ(payload_of(outer), "outer a field that logs after");

    inner.clear();
    ThrowsAnother const number{ThrowsAnother::number};
    auto                left = record();
    EXPECT_THROW((left << "outer " << LogsAField{inner, &number} << " after"), int);
    EXPECT_EQ(inner, "");
}

#ifndef _WIN32
namespace nanolog_record_test {
// How a thread ends inside a field's operator<<: cancelled while it waits there; by its own pthread_exit(); or by an
// unwinding of its stack made here, which is how glibc ends it in the first two ways and no other C library does.
enum class End { cancelled, exits, unwound };

// Where the statement of that field runs. The last, a destructor that an unwinding runs, is one only where the C library ends a
// thread with its stack as it is: C++ lets no other unwinding out of it -- std::terminate(), whatever the statement does.
enum class Place { plain, handler, nested_handlers, unwinding };

// Counts the exceptions of a thread that live.
struct Counted : std::runtime_error {
    explicit Counted(std::atomic<int> &count)
        : std::runtime_error("handled")
        , alive(count) {
        ++alive;
    }
    Counted(Counted const &other)
        : std::runtime_error(other)
        , alive(other.alive) {
        ++alive;
    }
    ~Counted() override {
        --alive;
    }
    std::atomic<int> &alive;
};

struct EndingThread {
    Place const       place;
    End const         end;
    std::atomic<bool> entered{false};  // the field's operator<< runs
    std::atomic<bool> returned{false}; // the statement came back
    std::atomic<int>  exceptions{0};
    std::string       last_words{}; // logged by an object of the thread its unwinding destroys

    struct Field {
        EndingThread &thread;

        friend std::ostream &
        operator<<(std::ostream &os, Field const &field) {
            field.thread.entered.store(true, std::memory_order_release);
            if (field.thread.end == End::exits)
                ::pthread_exit(PTHREAD_CANCELED);
            if (field.thread.end == End::unwound) {
                static thread_local _Unwind_Exception unwinding;
                std::memset(&unwinding, 0, sizeof unwinding);
                ::_Unwind_ForcedUnwind(&unwinding, &Field::go_on, nullptr);
            }
            // Short waits, and the question between two: macOS loses a cancellation that comes as its thread enters a wait.
            for (;;) {
                ::pthread_testcancel();
                ::usleep(1000);
            }
            return os;
        }

        // Asked at each frame of the stack: to its end.
        static _Unwind_Reason_Code
        go_on(int, _Unwind_Action const actions, _Unwind_Exception_Class, _Unwind_Exception *, _Unwind_Context *, void *) {
            if ((actions & _UA_END_OF_STACK) != 0)
                ::pthread_exit(PTHREAD_CANCELED);
            return _URC_NO_REASON;
        }
    };

    void
    log() {
        auto line = record();
        line << "slow " << Field{*this} << " never";
        returned.store(true);
    }

    static void *
    run(void *const argument) {
        auto &thread = *static_cast<EndingThread *>(argument);
        struct Logs {
            std::string &text;
            ~Logs() {
                auto line = record();
                line << "the thread " << 'e' << "nds" << Throws{};
                text = payload_of(line);
            }
        } const logs{thread.last_words};
        struct LogsLast {
            EndingThread &thread;
            ~LogsLast() {
                if (thread.place == Place::unwinding)
                    thread.log();
            }
        };
        try {
            LogsLast const last{thread};
            if (thread.place == Place::plain)
                thread.log();
            else
                throw Counted(thread.exceptions);
        } catch (Counted const &) {
            try {
                if (thread.place == Place::handler)
                    thread.log();
                else
                    throw Counted(thread.exceptions);
            } catch (Counted const &) {
                thread.log();
            }
        }
        return nullptr;
    }
};
} // namespace nanolog_record_test

/**
 * @test A thread ended inside a field's operator<< ends there and its process goes on, wherever the statement runs: in no
 *       handler, in a catch block, in a catch block inside another, in a destructor where C++ allows it (Huly QB-1284).
 *       Where its stack is unwound to end it, its objects are destroyed -- one of them logs --, and so are the exceptions it
 *       was handling, once each.
 * @brief No handler of the statement is entered by that unwinding: a catch of everything would be, and a C++ runtime ends
 *        the process at that very entry when the thread is handling an exception.
 */
TEST(NanoLogRecord, AThreadEndsInsideAFieldWhereverItsStatementRuns) {
    using namespace nanolog_record_test;
#ifdef __GLIBC__
    constexpr bool ends_by_unwinding = true;
#else
    constexpr bool ends_by_unwinding = false;
#endif
    for (Place const place : {Place::plain, Place::handler, Place::nested_handlers, Place::unwinding})
        for (End const end : {End::cancelled, End::exits, End::unwound}) {
            bool const unwound = ends_by_unwinding || end == End::unwound;
            if (unwound && place == Place::unwinding)
                continue;
            SCOPED_TRACE("place " + std::to_string(static_cast<int>(place)) + ", end " + std::to_string(static_cast<int>(end)));
            EndingThread state{place, end};
            pthread_t    thread;
            ASSERT_EQ(::pthread_create(&thread, nullptr, &EndingThread::run, &state), 0);
            while (!state.entered.load(std::memory_order_acquire))
                std::this_thread::yield();
            if (end == End::cancelled) {
                ASSERT_EQ(::pthread_cancel(thread), 0);
            }
            void *result = nullptr;
            ASSERT_EQ(::pthread_join(thread, &result), 0);
            EXPECT_EQ(result, PTHREAD_CANCELED);
            EXPECT_FALSE(state.returned.load()) << "the statement kept the thread's end";
            if (!unwound)
                continue; // ended with its stack as it was
            EXPECT_EQ(state.last_words, "the thread ends [cut: a field could not be formatted]");
            EXPECT_EQ(state.exceptions.load(), 0) << "an exception the thread was handling was not destroyed";
        }
}
namespace nanolog_record_test {
// Reads `file`, a pipe opened not to wait, until it gave `end`.
std::string
read_until(int const file, std::string_view const end) {
    std::string text;
    while (text.find(end) == std::string::npos) {
        char some[512];
        if (auto const size = ::read(file, some, sizeof some); size > 0)
            text.append(some, static_cast<std::size_t>(size));
        else
            std::this_thread::yield();
    }
    return text;
}

// Two threads: each says it is about to open a log on a pipe, opens it, says it came back, and waits where it can be ended.
// `left`: the stack of the one in initialize() was unwound.
struct Opening {
    std::atomic<bool> about{false}, back{false}, left{false};
};

void *
logs_the_first_line(void *const argument) {
    auto &opening = *static_cast<Opening *>(argument);
    opening.about.store(true);
    NANO_LOG(nanolog::LogLevel::CRIT) << "the first line";
    opening.back.store(true);
    for (;;)
        ::pause();
}

void *
initializes(void *const argument) {
    auto &opening = *static_cast<Opening *>(argument);
    struct Leaving {
        Opening &opening;
        ~Leaving() {
            opening.left.store(true);
        }
    } const leaving{opening};
    opening.about.store(true);
    nanolog::initialize(nanolog::GuaranteedLogger(), "named", 1);
    opening.back.store(true);
    for (;;)
        ::pause();
}

// Runs `opens` on a thread cancelled before the open of `name` -- a pipe nobody reads yet -- can return, then reads that
// pipe: its descriptor, or -1. `ends_there`: the cancellation ends the thread in that open, so the pipe is read once it did
// -- an open the reader lets succeed while the cancellation is on its way keeps its result (glibc 2.41 and later), and the
// thread goes on to its next cancellation point. Waited for 30 s at most: a thread that does not end there comes back.
int
cancel_inside_the_open(char const *const name, void *(*const opens)(void *), Opening &opening, bool const ends_there) {
    if (::mkfifo(name, 0600) != 0)
        return -1;
    pthread_t thread;
    if (::pthread_create(&thread, nullptr, opens, &opening) != 0)
        return -1;
    while (!opening.about.load())
        std::this_thread::yield();
    if (::pthread_cancel(thread) != 0)
        return -1;
    for (auto const until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
         ends_there && !opening.left.load() && std::chrono::steady_clock::now() < until;)
        std::this_thread::yield();
    int const file   = ::open(name, O_RDONLY | O_NONBLOCK);
    void     *result = nullptr;
    EXPECT_EQ(::pthread_join(thread, &result), 0);
    EXPECT_EQ(result, PTHREAD_CANCELED);
    return file;
}
} // namespace nanolog_record_test

/**
 * @test The first line of a process opens the default log. A thread cancelled inside that open finishes it, then ends: on
 *       glibc at its next cancellation point, its line logged; before its line where a C library unwinds no stack. The
 *       process goes on, and logs (Huly QB-1284).
 * @brief The cancellation took effect in the open, under the statement's noexcept: it ended the process on glibc; on macOS
 *        the thread ended with nanolog's lock held, and the next line waited for it for ever.
 */
TEST(NanoLogDefaultLog, AThreadCancelledInsideItsOpenEndsAndTheProcessLogsOn) {
    nanolog_record_test::ScratchDir const  dir;
    nanolog_record_test::InDirectory const in(dir.path());
    ASSERT_EQ(nanolog::atomic_nanologger.load(), nullptr) << "a logger is published already";
    nanolog_record_test::Opening opening;
    int const file = nanolog_record_test::cancel_inside_the_open("qb.1.log", &nanolog_record_test::logs_the_first_line, opening, false);
    ASSERT_GE(file, 0);
    NANO_LOG(nanolog::LogLevel::CRIT) << "a second line";
    std::string const text = nanolog_record_test::read_until(file, "a second line\n");
#ifdef __GLIBC__
    EXPECT_TRUE(opening.back.load()) << "the thread ended inside its statement";
    EXPECT_NE(text.find("the first line\n"), std::string::npos) << text;
#endif
    nanolog::initialize(nanolog::GuaranteedLogger(), "another", 1); // the pipe is written no more
    ::close(file);
}

/**
 * @test A thread cancelled inside initialize(), in the open of its log, ends there -- on glibc in the open itself, by the
 *       unwinding of its stack --, and leaves the next initialize() and the next line free to go on (Huly QB-1284).
 * @brief Where a C library ends a thread without unwinding its stack, it ended with nanolog's lock held.
 */
TEST(NanoLogDefaultLog, AThreadCancelledInsideInitializeHoldsNoOneBack) {
    nanolog_record_test::ScratchDir const  dir;
    nanolog_record_test::InDirectory const in(dir.path());
    nanolog_record_test::Opening           opening;
#ifdef __GLIBC__
    constexpr bool ends_there = true;
#else
    constexpr bool ends_there = false; // held until the open returned, which needs a reader
#endif
    int const file = nanolog_record_test::cancel_inside_the_open("named.1.log", &nanolog_record_test::initializes, opening, ends_there);
    ASSERT_GE(file, 0);
    EXPECT_FALSE(opening.back.load()) << "the thread came back from initialize()";
    nanolog::initialize(nanolog::GuaranteedLogger(), "another", 1);
    EXPECT_TRUE(nanolog::log_file_opened());
    ::close(file);
}
#endif

namespace nanolog_record_test {
template <typename Field>
void
log_line(char const *const text, Field const &field) {
    NANO_LOG(nanolog::LogLevel::INFO) << text << field;
}
} // namespace nanolog_record_test

/**
 * @test A line whose field throws what is no std::exception is not logged, and the next one is (Huly QB-1284).
 */
TEST(NanoLogStatement, ALineItsFieldLeftIsNotLogged) {
    using namespace nanolog_record_test;
    ScratchDir const  dir;
    InDirectory const in(dir.path());
    nanolog::initialize(nanolog::GuaranteedLogger(), "log", 1);
    EXPECT_THROW(log_line("left ", ThrowsAnother{ThrowsAnother::number}), int);
    log_line("the next ", "one");
    nanolog::initialize(nanolog::GuaranteedLogger(), "after", 1); // stops the first
    std::ifstream     file("log.1.log");
    std::string const text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    EXPECT_EQ(text.find("left"), std::string::npos) << text;
    EXPECT_NE(text.find("the next one"), std::string::npos) << text;
}

// =============================================================================
// A NONGUARANTEEDLOGGER RING IS NEVER EMPTY (Huly QB-368)
// =============================================================================

/**
 * @test A ring of 1 048 576 MB or more -- 2^32 items or more -- is refused before the file is opened or the thread
 *       started; the writer thread used to compute `index % 0` on a ring the 32-bit size had wrapped to empty.
 */
TEST(NonGuaranteedLoggerRing, ACapacityItsIndicesCannotCountIsRefusedBeforeTheWriterStarts) {
    const nanolog_record_test::ScratchDir dir;
    const auto                            base = dir.path() / "ring";
    for (const std::uint32_t mb : {std::uint32_t{1} << 20, std::numeric_limits<std::uint32_t>::max()}) {
        EXPECT_THROW(nanolog::NanoLogger(nanolog::NonGuaranteedLogger(mb), base, 1), std::length_error) << mb << " MB";
        EXPECT_FALSE(std::filesystem::exists(dir.path() / "ring.1.log")) << mb << " MB: the logger got as far as its file";
    }
}

/**
 * @test The capacity arithmetic at its bounds, without allocating them: 4096 items of 256 bytes per MB, at least one MB,
 *       at most the 1 048 575 MB of 4 294 963 200 items, the last size under 2^32.
 */
TEST(NonGuaranteedLoggerRing, CapacityIsComputedWithoutWrapping) {
    EXPECT_EQ(nanolog::ring_buffer_items(0), 4096u) << "a 0 MB ring is the 1 MB minimum";
    EXPECT_EQ(nanolog::ring_buffer_items(1), 4096u);
    EXPECT_EQ(nanolog::ring_buffer_items(3), 12288u);
    EXPECT_EQ(nanolog::ring_buffer_items(1048575), std::size_t{4294963200u}) << "the declared maximum";
    EXPECT_THROW((void) nanolog::ring_buffer_items(1048576), std::length_error) << "2^32 items wrapped to 0";
    EXPECT_THROW((void) nanolog::ring_buffer_items(std::numeric_limits<std::uint32_t>::max()), std::length_error);
}

/**
 * @test A NonGuaranteedLogger of ordinary size writes what it is given: the control of the refusal above.
 */
TEST(NonGuaranteedLoggerRing, AnOrdinaryRingWritesItsRecords) {
    const nanolog_record_test::ScratchDir dir;
    {
        nanolog::NanoLogger logger(nanolog::NonGuaranteedLogger(1), dir.path() / "ring", 1);
        auto                line = nanolog_record_test::record();
        line << "through the ring " << 3u;
        logger.add(std::move(line));
    } // the destructor drains the ring into the file
    std::ifstream     in(dir.path() / "ring.1.log");
    std::stringstream content;
    content << in.rdbuf();
    EXPECT_NE(content.str().find("[fn:1] through the ring 3"), std::string::npos) << content.str();
}

/**
 * @test What a ring gives back is, in order, every record not read yet, or -- after an overrun -- the newest ones it
 *       holds (Huly QB-1284): against a model, over every ring of 1 to 5 slots and random runs of pushes and pops.
 * @brief The reader kept its place when the producers passed it: it took the newest records first, as if they were the
 *        oldest, then waited at a slot whose next record came a lap later. The lines behind it were not written, not
 *        even at the exit.
 */
TEST(NonGuaranteedLoggerRing, AfterAnOverrunItGivesTheNewestRecordsInOrder) {
    std::mt19937 random(20261224);
    for (std::size_t slots = 1; slots <= 5; ++slots) {
        nanolog::RingBuffer ring(slots);
        std::uint32_t       written = 0, read = 0; // the model: the next record's number, the next one to give back
        std::size_t         overruns = 0;
        for (int step = 0; step < 1000; ++step) {
            for (std::uint32_t pushes = random() % (3 * static_cast<std::uint32_t>(slots)); pushes != 0; --pushes) {
                auto line = nanolog_record_test::record();
                line << written++;
                ring.push(std::move(line));
            }
            if (written - read > slots) {
                read = written - static_cast<std::uint32_t>(slots);
                ++overruns;
            }
            for (std::uint32_t pops = random() % (2 * static_cast<std::uint32_t>(slots)); pops != 0; --pops) {
                auto       line = nanolog_record_test::record();
                bool const got  = ring.try_pop(line);
                ASSERT_EQ(got, read < written) << slots << " slots, step " << step << ": record " << read << " of " << written;
                if (got) {
                    ASSERT_EQ(nanolog_record_test::payload_of(line), std::to_string(read)) << slots << " slots, step " << step;
                    ++read;
                }
            }
        }
        EXPECT_GT(overruns, 100u) << slots << " slots: the ring was not overrun";
    }
}

/**
 * @test A reader passed again before it reads the record it went to looks further each time, up to half the ring (Huly
 *       QB-1284): threads that log as fast as it looks do not keep it from every record, and threads that log faster do
 *       not send it past the newest one.
 */
TEST(NonGuaranteedLoggerRing, AReaderPassedAgainLooksFurtherButNeverPastTheNewestRecord) {
    constexpr int slots = 8, times = 10;
    for (int const burst : {1, 2, 3, 4, 100}) { // records logged each time the reader is about to look, ten times
        nanolog::RingBuffer ring(static_cast<std::size_t>(slots));
        int                 written = 0, passed = 0;
        auto const          log = [&](int count) {
            for (; count != 0; --count) {
                auto line = nanolog_record_test::record();
                line << written++;
                ring.push(std::move(line));
            }
        };
        log(3 * slots);
        std::function<void()> const again = [&] {
            if (++passed <= times)
                log(burst);
        };
        auto line                        = nanolog_record_test::record();
        nanolog_record_test::when_passed = &again;
        bool const got                   = ring.try_pop(line);
        nanolog_record_test::when_passed = nullptr;
        ASSERT_TRUE(got) << burst << " at a time: the ring is full, and the reader found nothing";
        int const n = std::stoi(nanolog_record_test::payload_of(line));
        EXPECT_GE(n, written - slots) << burst << " at a time";
        EXPECT_LE(n, written - slots / 2) << burst << " at a time: older records were still there";
        EXPECT_LE(passed, burst <= slots / 2 ? 4 : times + 1) << burst << " at a time";
    }
}

/**
 * @test Several threads that overrun a ring together leave its newest records in it (Huly QB-1284): a thread passed by a
 *       lap between the number its record took and its slot leaves the newer record there.
 */
TEST(NonGuaranteedLoggerRing, ThreadsThatOverrunItLeaveItsNewestRecords) {
    constexpr int            threads = 4, rounds = 1000, records = 5;
    constexpr std::size_t    slots = 2;
    nanolog::RingBuffer      ring(slots);
    std::atomic<int>         round{0}, done{0};
    std::vector<std::thread> producers;
    for (int t = 0; t < threads; ++t)
        producers.emplace_back([&] {
            for (int r = 1; r <= rounds; ++r) {
                while (round.load(std::memory_order_acquire) < r)
                    std::this_thread::yield();
                for (int i = 0; i < records; ++i) {
                    auto line = nanolog_record_test::record();
                    line << r;
                    ring.push(std::move(line));
                }
                done.fetch_add(1, std::memory_order_release);
            }
        });
    int missing = 0;
    for (int r = 1; r <= rounds; ++r) {
        round.store(r, std::memory_order_release);
        while (done.load(std::memory_order_acquire) < r * threads)
            std::this_thread::yield();
        for (std::size_t i = 0; i < slots; ++i) {
            auto line = nanolog_record_test::record();
            if (!ring.try_pop(line) || nanolog_record_test::payload_of(line) != std::to_string(r))
                ++missing;
        }
        auto line = nanolog_record_test::record();
        if (ring.try_pop(line))
            ++missing; // more than the ring holds
    }
    for (auto &producer : producers)
        producer.join();
    EXPECT_EQ(missing, 0) << "records missing or given twice, over " << rounds << " overruns";
}

/**
 * @test Through the logger: whatever a burst longer than its ring lost, the lines logged at leisure afterwards are all
 *       written when it stops, in order, the last one last (Huly QB-1284).
 */
TEST(NonGuaranteedLoggerRing, LinesLoggedAfterAnOverrunAreWrittenBeforeTheLoggerStops) {
    const nanolog_record_test::ScratchDir dir;
    constexpr int                         burst = 6000, after = 100; // 4096 slots
    {
        nanolog::NanoLogger logger(nanolog::NonGuaranteedLogger(1), dir.path() / "ring", 16);
        for (int n = 0; n < burst + after; ++n) {
            auto line = nanolog_record_test::record();
            line << "line=" << n;
            logger.add(std::move(line));
        }
    }
    std::ifstream in(dir.path() / "ring.1.log");
    int           last = -1, written = 0;
    for (std::string text; std::getline(in, text);) {
        auto const at = text.find("line=");
        ASSERT_NE(at, std::string::npos) << text;
        int const n = std::stoi(text.substr(at + 5));
        ASSERT_GT(n, last) << "a line written out of its order";
        written += n >= burst;
        last = n;
    }
    EXPECT_EQ(written, after);
    EXPECT_EQ(last, burst + after - 1);
}

// =============================================================================
// A LINE'S TIMESTAMP IS PRINTED BY NANOLOG ITSELF (Huly QB-1283)
// =============================================================================

namespace nanolog_record_test {

// What nanolog writes for `count`, a SIGNED count of microseconds since 1970 -- under 0 before it --, as the record
// carries it: in an unsigned field, its two's complement. `[2016-10-13 00:01:23.528514]`.
std::string
stamp_of(std::int64_t count) {
    static std::ostringstream out; // kept from call to call: g++'s AddressSanitizer takes 30 us of a new one, 400 000 times
    out.str(std::string());
    format_timestamp(out, static_cast<std::uint64_t>(count));
    return out.str();
}

// What nanolog wrote before, for a count from 1970 on: strftime()'s "%Y-%m-%d %T." of qb's UTC breakdown, then the
// microseconds.
std::string
strftime_stamp_of(std::int64_t count) {
    std::tm breakdown{};
    if (!qb::safe_gmtime(static_cast<std::time_t>(count / 1000000), breakdown))
        return "<no breakdown>";
    char date[64];
    if (std::strftime(date, sizeof date, "%Y-%m-%d %T.", &breakdown) == 0)
        return "<strftime wrote nothing>";
    char text[96]; // printed at once: g++'s AddressSanitizer takes 70 us of a chain of std::string's `+`
    std::snprintf(text, sizeof text, "[%s%06lld]", date, static_cast<long long>(count % 1000000));
    return text;
}

// 9999-12-31 23:59:59.999999, the last instant of a four-digit year -- and the last the sweep compares with strftime():
// the years 1970 to 9999 are where the C libraries this ran on write the same text (glibc, Apple's and the Microsoft
// one). Past 9999 the Microsoft one refuses the year as an invalid parameter, which ends the process,
// and another may write it its own way (a sign before a year of more than four digits is said of musl's: not
// verified, and nothing here depends on it); before 1970 none was compared. Outside those years the text is pinned as
// written, in the cases below.
constexpr std::int64_t kEndOf9999 = 253402300799999999ll;

// A build under g++'s AddressSanitizer takes 90 us an instant and 33 s of the sweep below: what it looks for is in any few
// of them, and the bytes are every other build's to compare.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
constexpr bool kSanitized = true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
constexpr bool kSanitized = true;
#else
constexpr bool kSanitized = false;
#endif
#else
constexpr bool kSanitized = false;
#endif

} // namespace nanolog_record_test

/**
 * @test The timestamp nanolog prints is, byte for byte, the one strftime() gave -- for every instant of the years 1970
 *       to 9999, where every C library's strftime() writes the same.
 * @brief Swept: every second of the first day and of a 29th of February, each with other microseconds; every day from
 *        1970 to 2105 (2000, a leap year by the 400 rule, and 2100, none by the 100 rule, among them); a hundred
 *        thousand instants evenly spread to the end of 9999, and fifty thousand drawn at random there. One in 17 of them
 *        under a sanitizer.
 */
TEST(NanoLogTimestamp, ItsBytesAreTheOnesStrftimeGave) {
    using nanolog_record_test::kEndOf9999;
    using nanolog_record_test::stamp_of;
    using nanolog_record_test::strftime_stamp_of;
    constexpr std::int64_t kSecond = 1000000, kDay = 86400 * kSecond;
    constexpr std::size_t  kStep = nanolog_record_test::kSanitized ? 17 : 1;

    std::size_t met = 0, compared = 0, different = 0;
    const auto  compare = [&](std::int64_t count) {
        if (met++ % kStep != 0)
            return;
        ++compared;
        const std::string ours = stamp_of(count), theirs = strftime_stamp_of(count);
        if (ours != theirs && ++different <= 5)
            ADD_FAILURE() << "timestamp " << count << ": nanolog writes " << ours << ", strftime() gave " << theirs;
    };
    for (const std::int64_t day : {std::int64_t{0}, std::int64_t{951782400} * kSecond}) // 1970-01-01, 2000-02-29
        for (std::int64_t second = 0; second < 86400; ++second)
            compare(day + second * kSecond + (second * 7919) % kSecond);
    for (std::int64_t day = 0; day < 136 * 366; ++day)  // to 2105 and past it
        compare(day * kDay + 45296 * kSecond + 789012); // 12:34:56.789012
    for (std::int64_t i = 0; i <= 100000; ++i)
        compare(kEndOf9999 / 100000 * i + (kEndOf9999 % 100000) * i / 100000);
    std::mt19937_64 random(20261203);
    for (int i = 0; i < 50000; ++i)
        compare(std::uniform_int_distribution<std::int64_t>(0, kEndOf9999)(random));
    for (const std::int64_t edge : {std::int64_t{0}, kSecond - 1, kSecond, kEndOf9999 - 1, kEndOf9999}) {
        met = 0;
        compare(edge);
    }
    EXPECT_EQ(different, 0u) << different << " of " << compared << " instants differ (the first five are above)";
    EXPECT_GT(compared, std::size_t{370000} / kStep) << "the sweep compared less than it says";
}

/**
 * @test Five instants of the years 1970 to 9999 against the text itself -- no strftime(), no other formatter: the
 *       epoch, the instant of nanolog's own comment, the last microsecond of a 29th of February, the first one of a 1st
 *       of March the 100 rule makes follow a 28th of February, and the end of 9999.
 */
TEST(NanoLogTimestamp, FiveInstantsReadAsWritten) {
    using nanolog_record_test::stamp_of;
    EXPECT_EQ(stamp_of(0), "[1970-01-01 00:00:00.000000]");
    EXPECT_EQ(stamp_of(1476316883528514ll), "[2016-10-13 00:01:23.528514]");
    EXPECT_EQ(stamp_of(951868799999999ll), "[2000-02-29 23:59:59.999999]");
    EXPECT_EQ(stamp_of(4107542400000001ll), "[2100-03-01 00:00:00.000001]");
    EXPECT_EQ(stamp_of(253402300799999999ll), "[9999-12-31 23:59:59.999999]");
}

/**
 * @test A clock before 1970 prints its date: the microsecond and the second before the epoch, the first instant of
 *       1969, and the first instant a signed count of microseconds names.
 * @brief The count is signed, and the record carries its two's complement in an unsigned field. Read as unsigned, a
 *        clock one microsecond before 1970 printed the last instant an unsigned count names, in the year 586 524 --
 *        and, formatted by strftime() before that, ended the process where the C library takes no such year (the
 *        Microsoft one). The second is the one that CONTAINS the instant, a floor, and the microseconds are what is
 *        left of it: half a second before the epoch is 23:59:59.500000, not a second "-0" and a half.
 */
TEST(NanoLogTimestamp, AClockBefore1970PrintsItsDate) {
    using nanolog_record_test::stamp_of;
    EXPECT_EQ(stamp_of(-1), "[1969-12-31 23:59:59.999999]");
    EXPECT_EQ(stamp_of(-500000), "[1969-12-31 23:59:59.500000]");
    EXPECT_EQ(stamp_of(-1000000), "[1969-12-31 23:59:59.000000]");
    EXPECT_EQ(stamp_of(-1000001), "[1969-12-31 23:59:58.999999]");
    EXPECT_EQ(stamp_of(std::int64_t{-31536000} * 1000000), "[1969-01-01 00:00:00.000000]");
    EXPECT_EQ(stamp_of(std::numeric_limits<std::int64_t>::min()), "[-290308-12-21 19:59:05.224192]");
}

/**
 * @test Past 9999 the year is written with as many digits as it has, nothing before it: the first instants of the years
 *       10000 and 100000, and the last instant a signed count of microseconds names.
 * @brief Pinned as written, on every platform: strftime() is no oracle there (see `kEndOf9999`).
 */
TEST(NanoLogTimestamp, AYearPast9999IsWrittenWithAllItsDigits) {
    using nanolog_record_test::stamp_of;
    EXPECT_EQ(stamp_of(253402300800000000ll), "[10000-01-01 00:00:00.000000]");
    EXPECT_EQ(stamp_of(std::int64_t{3093527980800} * 1000000 - 1), "[99999-12-31 23:59:59.999999]");
    EXPECT_EQ(stamp_of(std::int64_t{3093527980800} * 1000000), "[100000-01-01 00:00:00.000000]");
    EXPECT_EQ(stamp_of(std::numeric_limits<std::int64_t>::max()), "[294247-01-10 04:00:54.775807]");
}
