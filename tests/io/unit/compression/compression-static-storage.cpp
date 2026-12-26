/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/compression/compression-static-storage.cpp
 * @brief The algorithms of `qb::compression` are found, named and used at any moment of a program: before `main`, by the
 *        initialiser of an object at namespace scope, and after it, by a destructor of a static object (Huly QB-1284).
 *
 * The standard orders the initialisers of one file and no two files. The tables of the algorithms, and the names a
 * provider returns, were objects with a constructor: where the linker puts the program's files before the library, as it
 * does for a static library, `supported()` answered false before `main` -- an object made there, an HTTP server's
 * compression options for one, kept an empty list of encodings for its whole life -- and a destructor that compressed at
 * exit read a table already destroyed.
 *
 * Whether an algorithm is supported is a question: it asks for no memory, the first time as any other.
 *
 * This file is linked before the static library, so its objects come first and its destructors last. With a shared
 * library the library's initialisers run first, and the cases hold there without proving anything.
 */

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <qb/io/compression.h>
#include "qb_test_global_allocation.h"

namespace compression_static_storage_test {
std::size_t made = 0; ///< allocations of the process, for what is asked before main: one thread
} // namespace compression_static_storage_test

bool
qb::test::global_allocation::admit(std::size_t) noexcept {
    ++compression_static_storage_test::made;
    return true;
}

namespace compression_static_storage_test {

namespace builtin = qb::compression::builtin;

/// `text` through a compressor and a decompressor of `name`, each of which gives its name.
[[nodiscard]] bool
round_trips(std::string const &name, std::string const &text) {
    const auto out = builtin::make_compressor(name);
    const auto in  = builtin::make_decompressor(name);
    if (!out || !in || out->algorithm() != name || in->algorithm() != name)
        return false;
    std::vector<std::uint8_t> packed(1024), plain(1024);
    std::size_t               read        = 0;
    bool                      done        = false;
    const std::size_t         packed_size = out->compress(reinterpret_cast<std::uint8_t const *>(text.data()), text.size(), packed.data(),
                                                          packed.size(), qb::compression::is_last, read, done);
    if (!done || read != text.size())
        return false;
    const std::size_t plain_size = in->decompress(packed.data(), packed_size, plain.data(), plain.size(), qb::compression::is_last, read, done);
    return done && std::string(plain.begin(), plain.begin() + static_cast<std::ptrdiff_t>(plain_size)) == text;
}

/// Every algorithm of the build is found by each way to ask for one, named, and used.
[[nodiscard]] bool
all_serve() {
    std::vector<std::string> names{builtin::algorithm::GZIP, builtin::algorithm::DEFLATE};
#if defined(QB_HAS_ZSTD)
    names.emplace_back(builtin::algorithm::ZSTD);
#endif
#if defined(QB_HAS_BROTLI)
    names.emplace_back(builtin::algorithm::BROTLI);
#endif
    if (!builtin::supported() || builtin::get_compress_factories().size() != names.size()
        || builtin::get_decompress_factories().size() != names.size())
        return false;
    for (auto const &name : names) {
        const auto out = builtin::get_compress_factory(name);
        const auto in  = builtin::get_decompress_factory(name);
        if (!builtin::algorithm::supported(name) || !out || out->algorithm() != name || !in || in->algorithm() != name
            || !round_trips(name, "a text, a text, a text and a text"))
            return false;
    }
    return !builtin::algorithm::supported("no such algorithm");
}

/// What the first questions of the process ask of the allocator: nothing, the tables being built by the first to need them.
const std::size_t asked_by_the_first_questions = [] {
    const std::string gzip(builtin::algorithm::GZIP), other("no such algorithm");
    const auto        before = compression_static_storage_test::made;
    const bool        right  = builtin::supported() && builtin::algorithm::supported(gzip) && !builtin::algorithm::supported(other);
    return right ? compression_static_storage_test::made - before : std::size_t(-1);
}();

// Before main: the initialiser of this file.
const bool served_before_main = all_serve();

/// Set in the child of the case below: the destructor of this file's static object then gives its verdict.
bool judged = false;

struct after_main {
    ~after_main() {
        if (!judged)
            return;
        const bool ok = all_serve();
        std::fprintf(stderr, "after main: %s\n", ok ? "right" : "wrong");
        std::fflush(stderr);
    }
};
const after_main destroyed_after_main;

TEST(CompressionStaticStorage, WhetherAnAlgorithmIsSupportedAsksForNoMemory) {
    if (!qb::test::global_allocation::replaced)
        GTEST_SKIP() << "this sanitizer's runtime defines every global allocation form: none is counted";
    EXPECT_EQ(asked_by_the_first_questions, 0u);
}

TEST(CompressionStaticStorage, AnObjectMadeBeforeMainFindsEveryAlgorithm) {
    EXPECT_TRUE(served_before_main);
    EXPECT_TRUE(all_serve());
}

TEST(CompressionStaticStorage, ADestructorOfAStaticObjectCompressesAfterMain) {
    EXPECT_EXIT(
        {
            judged = true;
            std::exit(0);
        },
        ::testing::ExitedWithCode(0), "after main: right");
}

} // namespace compression_static_storage_test
