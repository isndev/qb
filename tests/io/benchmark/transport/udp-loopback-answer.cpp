/**
 * @file qb/io/tests/benchmark/transport/udp-loopback-answer.cpp
 * @brief UDP loopback: a datagram read by an `async::udp::server` and answered from its handler (daemon-free).
 *
 * The datagram hot path: a plain `qb::io::udp::socket` asks one line over 127.0.0.1, an `async::udp::server` frames it
 * (`qb::protocol::text::command`) and answers from `on(Protocol::message &&)`, and the asker reads the answer back.
 * This prices what every UDP actor pays for a request: the kernel's loopback, the read, the frame, the answer's
 * datagram and the loop's dispatch. A case a way of answering:
 *
 * - `OneStatement`: `*this << x;` -- one publish expression, one operand, one datagram.
 * - `OneChain`: `*this << a << b;` -- one publish expression, two operands, one datagram.
 * - `TwoStatements`: `*this << a; *this << b;` -- two publish expressions, two datagrams (one before 3.4).
 * - `PublishTo`: `publish_to(getSource(), data, size); ready_to_write();` -- the transport's own queue, no publish
 *   expression: the answer costs no reading of the exceptions in flight.
 *
 * Single-loop model: the server lives on the benchmark thread's `listener::current`, the asker is a non-blocking
 * socket the same thread writes and reads between the loop's passes -- no second thread.
 *
 * Methodology (perf harness, never a ctest gate): bind + one warm-up request happen before the timed region; each
 * timed iteration asks `batch` lines and pumps the loop until every datagram of their answers is read back, bounded
 * by a pass cap so a stall fails via `SkipWithError` instead of hanging. `batch` stays far below what the loopback's
 * receive buffers hold, so no datagram is dropped; a final out-of-loop assert requires the datagrams and the octets
 * read back to be those the requests ask for -- a lost or merged datagram can't report throughput. Teardown `clear()`s
 * the loop before leaving.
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
 * @ingroup IO
 */

#include <benchmark/benchmark.h>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include <qb/io/async.h>
#include <qb/io/protocol/text.h>
#include <qb/io/udp/socket.h>

namespace {

constexpr std::string_view kRequest = "ask\n";
constexpr std::string_view kWhole   = "0123456789abcdef"; // the answer of one operand
constexpr std::string_view kHalf    = "01234567";         // one of the two operands of an answer

enum class answer { one_statement, one_chain, two_statements, publish_to };

/// How many datagrams an answer made `How` is.
template <answer How>
constexpr std::size_t kDatagrams = How == answer::two_statements ? 2u : 1u;

// The server: every line is answered 16 octets, the way `How` says.
template <answer How>
class AnswerServer : public qb::io::async::udp::server<AnswerServer<How>> {
public:
    using Protocol = qb::protocol::text::command<AnswerServer>;

    std::size_t handled = 0;

    void
    on(typename Protocol::message &&) {
        ++handled;
        if constexpr (How == answer::one_statement) {
            *this << kWhole;
        } else if constexpr (How == answer::one_chain) {
            *this << kHalf << kHalf;
        } else if constexpr (How == answer::two_statements) {
            *this << kHalf;
            *this << kHalf;
        } else {
            static_cast<void>(this->publish_to(this->getSource(), kWhole.data(), kWhole.size()));
            this->ready_to_write();
        }
    }
};

// What the asker read back.
struct Read {
    std::size_t datagrams = 0;
    std::size_t octets    = 0;
};

// Read every datagram the asker's socket holds now.
void
read_answers(qb::io::udp::socket const &asker, Read &read) {
    char             chunk[64];
    qb::io::endpoint from;
    for (int got = asker.read(chunk, sizeof(chunk), from); got >= 0; got = asker.read(chunk, sizeof(chunk), from)) {
        ++read.datagrams;
        read.octets += static_cast<std::size_t>(got);
    }
}

// Pump the thread's loop until `datagrams` answers are read back or the pass cap is hit.
bool
pump_until_read(qb::io::udp::socket const &asker, Read &read, std::size_t const datagrams, std::size_t const max_passes = 5'000'000u) {
    auto &loop = qb::io::async::listener::current;
    for (std::size_t i = 0; i < max_passes && read.datagrams < datagrams; ++i) {
        loop.run(EVRUN_NOWAIT);
        read_answers(asker, read);
    }
    return read.datagrams >= datagrams;
}

template <answer How>
void
BM_Udp_LoopbackAnswer(benchmark::State &state) {
    const auto batch = static_cast<std::size_t>(state.range(0));
    qb::io::async::init(); // this thread owns the loop

    AnswerServer<How>   server;
    qb::io::udp::socket asker;
    if (server.transport().bind_v4(0, "127.0.0.1") != 0 || !asker.init() || asker.bind_v4(0, "127.0.0.1") != 0
        || asker.set_nonblocking(true) != 0) {
        state.SkipWithError("binding the loopback sockets failed");
        return;
    }
    server.start();
    const auto to = qb::io::endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port());

    // Warm up: one request answered before timing.
    Read warmup;
    if (asker.write(kRequest.data(), kRequest.size(), to) != static_cast<int>(kRequest.size())
        || !pump_until_read(asker, warmup, kDatagrams<How>)) {
        qb::io::async::listener::current.clear();
        state.SkipWithError("warmup request stalled");
        return;
    }

    Read        read;
    std::size_t asked = 0;
    for (auto _ : state) {
        for (std::size_t i = 0; i < batch; ++i) {
            if (asker.write(kRequest.data(), kRequest.size(), to) != static_cast<int>(kRequest.size())) {
                state.SkipWithError("a request did not leave");
                break;
            }
            ++asked;
        }
        if (!pump_until_read(asker, read, asked * kDatagrams<How>)) {
            state.SkipWithError("an answer never came back");
            break;
        }
    }

    const std::size_t handled = server.handled;
    qb::io::async::listener::current.clear(); // dispose the watcher before leaving

    if (handled != asked + 1u || read.datagrams != asked * kDatagrams<How> || read.octets != asked * kWhole.size()) {
        state.SkipWithError("answer mismatch: the datagrams or the octets read back are not those asked for");
        return;
    }
    state.SetItemsProcessed(static_cast<std::int64_t>(asked));
    state.SetBytesProcessed(static_cast<std::int64_t>(asked * (kRequest.size() + kWhole.size()))); // request + answer
    state.counters["datagrams_per_answer"] = static_cast<double>(kDatagrams<How>);
}

void
BM_Udp_LoopbackAnswer_OneStatement(benchmark::State &state) {
    BM_Udp_LoopbackAnswer<answer::one_statement>(state);
}
void
BM_Udp_LoopbackAnswer_OneChain(benchmark::State &state) {
    BM_Udp_LoopbackAnswer<answer::one_chain>(state);
}
void
BM_Udp_LoopbackAnswer_TwoStatements(benchmark::State &state) {
    BM_Udp_LoopbackAnswer<answer::two_statements>(state);
}
void
BM_Udp_LoopbackAnswer_PublishTo(benchmark::State &state) {
    BM_Udp_LoopbackAnswer<answer::publish_to>(state);
}

} // namespace

BENCHMARK(BM_Udp_LoopbackAnswer_OneStatement)->Arg(1)->Arg(16)->Arg(64)->ArgNames({"batch"})->Unit(benchmark::kMicrosecond)->UseRealTime();
BENCHMARK(BM_Udp_LoopbackAnswer_OneChain)->Arg(1)->Arg(16)->Arg(64)->ArgNames({"batch"})->Unit(benchmark::kMicrosecond)->UseRealTime();
BENCHMARK(BM_Udp_LoopbackAnswer_TwoStatements)->Arg(1)->Arg(16)->Arg(64)->ArgNames({"batch"})->Unit(benchmark::kMicrosecond)->UseRealTime();
BENCHMARK(BM_Udp_LoopbackAnswer_PublishTo)->Arg(1)->Arg(16)->Arg(64)->ArgNames({"batch"})->Unit(benchmark::kMicrosecond)->UseRealTime();

BENCHMARK_MAIN();
