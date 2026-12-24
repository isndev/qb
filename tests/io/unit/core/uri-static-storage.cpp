/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/core/uri-static-storage.cpp
 * @brief A `qb::io::uri` is built, copied, moved, read and destroyed at any moment of a program: before `main`, by the
 *        initialiser of a uri at namespace scope, and after it, by a destructor of a static object (Huly QB-1284).
 *
 * The standard orders the initialisers of one file and no two files: a uri of this file may be parsed before any
 * initialiser of qb's ran. `uri::parse()` reads the default port of the scheme in a table, which had a constructor: a
 * program with a uri at namespace scope -- or a client made from one -- crashed before `main` when the linker put its
 * file before the library, as it does for a static library, and a destructor that made a uri at exit read a table
 * already destroyed. The table is one the compiler builds.
 *
 * This file is linked before the static library, so its uris come first and its destructors last. With a shared library
 * the library's initialisers run first whatever its tables are, and the cases hold there without proving anything.
 */

#include <cctype>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>

#include <gtest/gtest.h>

#include <qb/io/uri.h>

namespace uri_static_storage_test {

using qb::io::uri;

/// Builds, copies, moves, assigns, reads and destroys uris of `text`; true when each of them has `port` and `host`.
[[nodiscard]] bool
lives(std::string const &text, std::string_view const port, std::string_view const host) {
    uri       built{text};
    const uri copied{built};
    uri       moved{std::move(built)};
    uri       assigned;
    assigned        = copied;
    const auto same = [&](uri const &u) {
        return u.is_valid() && u.port() == port && u.host() == host && u.path() == "/p" && u.query("k") == "a b";
    };
    if (!same(copied) || !same(moved) || !same(assigned))
        return false;
    assigned = std::move(moved);
    return same(assigned) && uri::decode("a%20b") == "a b" && uri::encode("a b") == "a+b";
}

/// lives() for a scheme of the table, the same in upper case, one the table does not hold, and a text with a port.
[[nodiscard]] bool
all_live() {
    return lives("https://h/p?k=a+b", "443", "h") && lives("REDIS://r/p?k=a%20b", "6379", "r") && lives("x-own://o/p?k=a+b", "", "o")
           && lives("http://h:8080/p?k=a+b", "8080", "h");
}

// Before main: the initialisers of this file.
const uri  at_namespace_scope{"https://first.example/p?k=v"};
const uri  copied_before_main{at_namespace_scope};
const uri  moved_before_main{uri{"PostgreSQL://second.example/db"}};
const uri  target_before_main = uri::absolute_form("http://third.example/p");
const bool lived_before_main  = all_live();

/// Set in the child of the case below: the destructors of this file's static objects then give its verdict.
bool judged = false;

struct after_main {
    ~after_main() {
        if (!judged)
            return;
        const bool ok = all_live();
        std::fprintf(stderr, "after main: %s\n", ok ? "right" : "wrong");
        std::fflush(stderr);
    }
};
const after_main destroyed_after_main;

TEST(UriStaticStorage, AUriAtNamespaceScopeIsParsedBeforeMain) {
    EXPECT_EQ(at_namespace_scope.port(), "443");
    EXPECT_EQ(at_namespace_scope.host(), "first.example");
    EXPECT_EQ(at_namespace_scope.query("k"), "v");
    EXPECT_EQ(copied_before_main.port(), "443");
    EXPECT_EQ(copied_before_main.source(), at_namespace_scope.source());
    EXPECT_EQ(moved_before_main.u_port(), 5432u);
    EXPECT_EQ(moved_before_main.scheme(), "PostgreSQL");
    EXPECT_EQ(target_before_main.port(), "80");
    EXPECT_TRUE(lived_before_main);
}

TEST(UriStaticStorage, ADestructorOfAStaticObjectMakesAUriAfterMain) {
    EXPECT_EXIT(
        {
            judged = true;
            std::exit(0);
        },
        ::testing::ExitedWithCode(0), "after main: right");
}

// The table and its index are the compiler's: a scheme of each length the table holds has its port as written, in upper
// case and with one upper case letter anywhere; the same text with one octet changed, removed or added is another scheme,
// which has none.
TEST(UriStaticStorage, ASchemeHasItsPortInAnyCaseAndNoOtherSchemeHasIt) {
    constexpr std::pair<std::string_view, std::string_view> schemes[] = {
        {"h2", "443"},
        {"wss", "443"},
        {"smtp", "25"},
        {"https", "443"},
        {"aurora", "3306"},
        {"amqp-ws", "5673"},
        {"mongodbx", ""},
        {"mqtt-tls", "8883"},
        {"s3-global", "443"},
        {"modbus-udp", "502"},
        {"home-bridge", "8581"},
        {"ethereum-rpc", "8545"},
        {"hdfs-namenode", "8020"},
        {"quic-transport", "443"},
        {"bitcoin-testnet", "18333"},
        {"jaeger-collector", "14250"},
        {"x-jaeger-collector", ""},
        {"rabbitmq-management", "15672"},
        {"prometheus-pushgateway", "9091"},
        {"prometheus-alertmanager", "9093"},
        {"z39.50", "210"},
        {"swarm", "2377"},
        {"ss", ""}, // the search for this one, and for the next, meets a longer scheme that begins with it
        {"zmq-s", ""},
    };
    const auto port_of = [](std::string const &scheme) {
        return std::string{uri{scheme + "://h/"}.port()};
    };
    const auto upper = [](char c) {
        return static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    };
    for (auto const &[name, port] : schemes) {
        const std::string scheme{name};
        EXPECT_EQ(port_of(scheme), port) << scheme;
        if (const uri read{scheme + "://h/"}; !port.empty()) {
            EXPECT_STREQ(read.port().data(), port.data()) << scheme; // a NUL ends a default port, as in 3.3.0
        }
        std::string all = scheme;
        for (char &c : all)
            c = upper(c);
        EXPECT_EQ(port_of(all), port) << all;
        for (std::size_t at = 0; at < scheme.size(); ++at) {
            std::string one = scheme;
            one[at]         = upper(one[at]);
            EXPECT_EQ(port_of(one), port) << one;
            one[at] = scheme[at] == 'q' ? 'x' : 'q'; // the table holds none of these
            EXPECT_EQ(port_of(one), "") << one;
        }
        EXPECT_EQ(port_of(scheme + "q"), "") << scheme << 'q';
        EXPECT_EQ(port_of("q" + scheme), "") << 'q' << scheme;
        if (scheme.size() > 2) {
            EXPECT_EQ(port_of(scheme.substr(0, scheme.size() - 1) + "+"), "") << scheme;
        }
    }
    EXPECT_EQ(port_of("q"), "");
}

} // namespace uri_static_storage_test
