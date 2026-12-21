// TCP loopback read/write, ordinary clients only.
#include <chrono>
#include <cstdlib>
#include <string>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/protocol/text.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>

namespace p31_hot_test {
namespace async = qb::io::async;

int messages = 0, notified = 0;

class OnePlain : public async::tcp::client<OnePlain, qb::io::transport::tcp> {
public:
    using Protocol = qb::protocol::text::command<OnePlain>;
    void
    on(Protocol::message &&) {
        ++messages;
    }
};

class AllPlain : public async::tcp::client<AllPlain, qb::io::transport::tcp> {
public:
    using Protocol = qb::protocol::text::command<AllPlain>;
    void
    on(Protocol::message &&) {
        ++messages;
    }
    void
    on(async::event::pending_read &&) {
        ++notified;
    }
    void
    on(async::event::eof &&) {
        ++notified;
    }
    void
    on(async::event::eos &&) {
        ++notified;
    }
    void
    on(async::event::pending_write &&) {
        ++notified;
    }
    void
    on(async::event::disconnected &&) {
        ++notified;
    }
};

template <typename Pred>
bool
run_until(Pred &&done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!done()) {
        if (std::chrono::steady_clock::now() >= deadline)
            return false;
        async::run(EVRUN_NOWAIT);
    }
    return true;
}

template <typename C>
void
phase(std::string const &what, int n) {
    async::init();
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    listener.set_nonblocking(true);
    auto c = std::make_unique<C>();
    ASSERT_EQ(c->transport().connect_v4("127.0.0.1", listener.local_endpoint().port()), qb::io::SocketStatus::Done);
    c->start();
    qb::io::tcp::socket peer;
    ASSERT_TRUE(run_until([&] { return listener.accept(peer) == qb::io::SocketStatus::Done; }));
    peer.set_nonblocking(true);
    char sink[4096];
    for (int i = 0; i < n; ++i) {
        if (what == "read1") {
            const int before = messages;
            ASSERT_EQ(peer.write("x\n", 2), 2);
            ASSERT_TRUE(run_until([&] { return messages == before + 1; }));
        } else if (what == "read4") {
            const int before = messages;
            ASSERT_EQ(peer.write("a\nb\nc\nd\n", 8), 8);
            ASSERT_TRUE(run_until([&] { return messages == before + 4; }));
        } else {
            *c << "y\n";
            int got = 0;
            ASSERT_TRUE(run_until([&] {
                const int r = peer.read(sink, sizeof(sink));
                if (r > 0)
                    got += r;
                return got == 2; // written: the write pass drained it
            }));
        }
    }
    c.reset();
    async::listener::current.clear();
}

TEST(P31Hot, Phase) {
    const char *p = std::getenv("P31_PHASE");
    const char *k = std::getenv("P31_CLASS");
    const int   n = std::getenv("P31_N") ? std::atoi(std::getenv("P31_N")) : 1000;
    ASSERT_TRUE(p && k);
    ASSERT_GT(n, 0);
    ASSERT_TRUE(std::string(p) == "read1" || std::string(p) == "read4" || std::string(p) == "write");
    ASSERT_TRUE(std::string(k) == "oneplain" || std::string(k) == "allplain");
    if (std::string(k) == "oneplain")
        phase<OnePlain>(p, n);
    else
        phase<AllPlain>(p, n);
}
} // namespace p31_hot_test
