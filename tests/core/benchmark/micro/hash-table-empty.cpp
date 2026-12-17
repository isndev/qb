/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file benchmark/micro/hash-table-empty.cpp
 * @brief qb's two hash-table families on a table that once held many entries and holds none now, and full.
 *
 * Both families keep their slots after an erase (no shrink: an erase leaves `end()` and the other iterators
 * valid). A table grown to 2^20 entries then emptied by erase is what a registry keeps after a burst:
 *   - `BM_*_Emptied` -- `begin() == end()` and `clear()` on that table, each iteration; with no entry held, both are
 *     answered without a walk of the slots (Huly QB-1284).
 *   - `BM_*_IterateFull` -- a range-for over 2^16 entries, the walk a table that holds entries still makes: the
 *     same loop before and after, a regression watch for the empty-table test that `begin()` now makes first.
 * One-shot guards out of the timed region check what each cell measures (the table empty, the visit count).
 */

#include <benchmark/benchmark.h>
#include <cstddef>
#include <cstdint>
#include <qb/system/container/unordered_map.h>

namespace {

template <typename Map>
Map
emptied(std::size_t const peak) {
    Map m;
    for (std::size_t k = 0; k < peak; ++k)
        m.emplace(k, k);
    for (std::size_t k = 0; k < peak; ++k)
        m.erase(k);
    return m;
}

template <typename Map>
void
emptied_cell(benchmark::State &state) {
    Map m = emptied<Map>(std::size_t{1} << 20);
    if (!m.empty() || !(m.begin() == m.end()))
        state.SkipWithError("the table is not empty");
    for (auto _ : state) {
        benchmark::DoNotOptimize(m.begin() == m.end());
        m.clear();
        benchmark::ClobberMemory();
    }
    state.counters["slots"] = static_cast<double>(m.bucket_count());
}

template <typename Map>
void
iterate_full_cell(benchmark::State &state) {
    Map               m;
    std::size_t const n = std::size_t{1} << 16;
    for (std::size_t k = 0; k < n; ++k)
        m.emplace(k, k);
    std::size_t visited = 0;
    for (auto const &entry : m)
        visited += entry.second == entry.first ? 1 : 0;
    if (visited != n)
        state.SkipWithError("the walk did not visit every entry");
    for (auto _ : state) {
        std::uint64_t sum = 0;
        for (auto const &entry : m)
            sum += entry.second;
        benchmark::DoNotOptimize(sum);
    }
    state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations()) * static_cast<std::int64_t>(n));
}

void
BM_UnorderedMap_Emptied(benchmark::State &state) {
    emptied_cell<qb::unordered_map<std::size_t, std::size_t>>(state);
}
void
BM_FlatMap_Emptied(benchmark::State &state) {
    emptied_cell<qb::unordered_flat_map<std::size_t, std::size_t>>(state);
}
void
BM_UnorderedMap_IterateFull(benchmark::State &state) {
    iterate_full_cell<qb::unordered_map<std::size_t, std::size_t>>(state);
}
void
BM_FlatMap_IterateFull(benchmark::State &state) {
    iterate_full_cell<qb::unordered_flat_map<std::size_t, std::size_t>>(state);
}

} // namespace

BENCHMARK(BM_UnorderedMap_Emptied)->Unit(benchmark::kNanosecond);
BENCHMARK(BM_FlatMap_Emptied)->Unit(benchmark::kNanosecond);
BENCHMARK(BM_UnorderedMap_IterateFull)->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_FlatMap_IterateFull)->Unit(benchmark::kMicrosecond);

BENCHMARK_MAIN();
