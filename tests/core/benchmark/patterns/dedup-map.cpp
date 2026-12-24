/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file benchmark/patterns/dedup-map.cpp
 * @brief Cost of `qb::dedup_map`: a reply replaced, a small map filled then cleared, for two replies of one shape.
 *
 * `qb::dedup_map` (<qb/core/patterns/idempotency.h>) is the store behind `answer_idempotent`. A reply dies with the map
 * whole, so that its destructor may look the map up; one that says it dies quietly (`qb::dedup_reply_dies_quietly`) dies
 * where it stands, for less. The two replies here are the same aggregate, an amount and a text: `Said` says it, `Unsaid`
 * does not. The first is the cost of the map, the second that cost and the promise's.
 *
 * No engine: the map is one thread's. The replies are built in the timed region, as a responder builds them; the map is
 * asked for a reply at the end of each run, out of it.
 */

#include <benchmark/benchmark.h>
#include <cstddef>
#include <cstdint>
#include <string>

#include <qb/core/patterns/idempotency.h>

namespace dedup_map_bench {

struct Said {
    double      amount;
    std::string note;
};
struct Unsaid {
    double      amount;
    std::string note;
};

} // namespace dedup_map_bench

template <>
inline constexpr bool qb::dedup_reply_dies_quietly<dedup_map_bench::Said> = true;

namespace dedup_map_bench {

static_assert(!qb::dedup_reply_dies_quietly<Unsaid>);

template <typename Reply>
void
BM_DedupMap_Replace(benchmark::State &state) {
    constexpr std::uint64_t             kHeld = 1024;
    qb::dedup_map<std::uint64_t, Reply> replies(kHeld);
    std::string                         note = "charged";
    benchmark::DoNotOptimize(note); // its length is not the compiler's to know
    for (std::uint64_t key = 0; key < kHeld; ++key)
        replies.put(key, Reply{0.0, note});
    std::uint64_t n = 0;
    for (auto _ : state) {
        replies.put(n & (kHeld - 1), Reply{static_cast<double>(n), note});
        ++n;
    }
    auto const *const last = n == 0 ? nullptr : replies.find((n - 1) & (kHeld - 1));
    if (last == nullptr || last->amount != static_cast<double>(n - 1) || replies.size() != kHeld)
        state.SkipWithError("the map does not hold the last reply put");
    state.SetItemsProcessed(state.iterations());
}

template <typename Reply>
void
BM_DedupMap_FillThenClear(benchmark::State &state) {
    constexpr std::uint64_t             kPut = 16;
    qb::dedup_map<std::uint64_t, Reply> replies(1024);
    std::string                         note = "charged";
    benchmark::DoNotOptimize(note);
    std::size_t held = kPut;
    for (auto _ : state) {
        for (std::uint64_t key = 0; key < kPut; ++key)
            replies.put(key, Reply{1.0, note});
        held = replies.size();
        replies.clear();
    }
    if (held != kPut || replies.size() != 0)
        state.SkipWithError("the map was not filled, or not cleared");
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(kPut));
}

} // namespace dedup_map_bench

BENCHMARK_TEMPLATE(dedup_map_bench::BM_DedupMap_Replace, dedup_map_bench::Said)->Unit(benchmark::kNanosecond);
BENCHMARK_TEMPLATE(dedup_map_bench::BM_DedupMap_Replace, dedup_map_bench::Unsaid)->Unit(benchmark::kNanosecond);
BENCHMARK_TEMPLATE(dedup_map_bench::BM_DedupMap_FillThenClear, dedup_map_bench::Said)->Unit(benchmark::kNanosecond);
BENCHMARK_TEMPLATE(dedup_map_bench::BM_DedupMap_FillThenClear, dedup_map_bench::Unsaid)->Unit(benchmark::kNanosecond);

BENCHMARK_MAIN();
