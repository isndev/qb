/**
 * @file qb/tests/io/unit/protocol/protocol-list-storage.cpp
 * @brief Where `detail::protocol_list` keeps the protocols an io component owns: the size it adds to every io object, the
 *        order across its growth, its growth while it ends them, a refused allocation, its end under destructors that
 *        call back into the component. Its clears, passes and dispatches are buffered-io-session's.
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
 */

#include <cstddef>
#include <cstdlib>
#include <functional>
#include <memory>
#include <new>
#include <vector>
#include <gtest/gtest.h>
#include <qb/io/async.h>

namespace {
// The list's own memory is the one array these cases make.
bool refuse_arrays = false;
int  arrays_made   = 0;
int  arrays_held   = 0;
} // namespace

void *
operator new[](std::size_t size) {
    if (refuse_arrays)
        throw std::bad_alloc{};
    void *memory = std::malloc(size == 0 ? 1 : size);
    if (!memory)
        throw std::bad_alloc{};
    ++arrays_made;
    ++arrays_held;
    return memory;
}
void
operator delete[](void *memory) noexcept {
    if (memory)
        --arrays_held;
    std::free(memory);
}
void
operator delete[](void *memory, std::size_t) noexcept {
    ::operator delete[](memory);
}

namespace protocol_list_storage_test {

using qb::io::async::IProtocol;
using qb::io::async::detail::protocol_list;

// Three pointers, what a vector of the protocols alone takes in Release: every io object holds a list (Huly QB-1284).
static_assert(sizeof(protocol_list) <= 24);

using ended_t = std::vector<int>;

class Numbered : public IProtocol {
    int                   _number;
    ended_t              &_ended;
    std::function<void()> _at_end;

public:
    Numbered(int number, ended_t &ended, std::function<void()> at_end = {})
        : _number(number)
        , _ended(ended)
        , _at_end(std::move(at_end)) {}
    ~Numbered() override {
        _ended.push_back(_number);
        if (_at_end)
            _at_end();
    }
    std::size_t
    getMessageSize() noexcept override {
        return kNoMessage;
    }
    void
    onMessage(std::size_t) noexcept override {}
    void
    reset() noexcept override {}
};

} // namespace protocol_list_storage_test

using namespace protocol_list_storage_test;

TEST(ProtocolListStorage, EndsTheProtocolsInTheOrderTheyWereSwitchedIn) {
    ended_t   ended;
    const int held = arrays_held;
    {
        protocol_list list;
        for (int i = 0; i < 9; ++i)
            list.push_back(std::make_unique<Numbered>(i, ended));
        EXPECT_TRUE(ended.empty()); // none ended by the list's growth
        list.clear(false);
        EXPECT_EQ(ended, (ended_t{0, 1, 2, 3, 4, 5, 6, 7, 8}));
        EXPECT_EQ(arrays_held, held) << "an empty list holds no memory";
        for (int i = 9; i < 12; ++i)
            list.push_back(std::make_unique<Numbered>(i, ended));
    }
    EXPECT_EQ(ended, (ended_t{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11})); // the last three with the list
    EXPECT_EQ(arrays_held, held);
}

TEST(ProtocolListStorage, KeepsWhatAnEndingProtocolSwitchesIn) {
    ended_t       ended;
    protocol_list list;
    for (int i = 0; i < 3; ++i)
        list.push_back(std::make_unique<Numbered>(i, ended, [&list, &ended, i] {
            list.push_back(std::make_unique<Numbered>(10 + i, ended)); // the list grows while it ends
            list.push_back(std::make_unique<Numbered>(20 + i, ended));
        }));
    list.clear(false);
    EXPECT_EQ(ended, (ended_t{0, 1, 2}));
    list.clear(false);
    EXPECT_EQ(ended, (ended_t{0, 1, 2, 10, 20, 11, 21, 12, 22}));
}

TEST(ProtocolListStorage, IsAsItWasWhereItsMemoryIsRefused) {
    ended_t       ended;
    protocol_list list;
    list.push_back(std::make_unique<Numbered>(0, ended));
    list.push_back(std::make_unique<Numbered>(1, ended));
    std::unique_ptr<IProtocol> third = std::make_unique<Numbered>(2, ended);
    refuse_arrays                    = true;
    EXPECT_THROW(list.push_back(std::move(third)), std::bad_alloc);
    refuse_arrays = false;
    EXPECT_NE(third, nullptr); // still its caller's
    EXPECT_TRUE(ended.empty());
    const int made = arrays_made;
    list.push_back(std::move(third));
    EXPECT_EQ(arrays_made, made + 1) << "the room refused was taken for had";
    list.clear(false);
    EXPECT_EQ(ended, (ended_t{0, 1, 2}));
}

// =============================================================================
// The component's end
// =============================================================================
//
// Its protocols end with it, and a protocol's destructor may call the component back: `clear_protocols()` there deleted
// the protocol that was ending a second time, `switch_protocol()` wrote into a list on its way out.

namespace protocol_list_storage_test {

enum class act { nothing, clears, switches, clears_then_switches, switches_then_clears };

/// A protocol that says when it ends, and calls its component back there.
template <typename Io>
class Ending : public qb::io::async::AProtocol<Io> {
    int      _number;
    act      _act;
    ended_t &_ended;

    void
    clear() {
        if constexpr (requires { this->_io.clear_protocols(); })
            this->_io.clear_protocols();
    }

public:
    using message = int;
    Ending(Io &io, int number, act does, ended_t &ended)
        : qb::io::async::AProtocol<Io>(io)
        , _number(number)
        , _act(does)
        , _ended(ended) {}
    ~Ending() override {
        _ended.push_back(_number);
        if (_act == act::clears || _act == act::clears_then_switches)
            clear();
        if (_act != act::nothing && _act != act::clears)
            static_cast<void>(this->_io.template switch_protocol<Ending>(this->_io, 10 + _number, act::nothing, _ended));
        if (_act == act::switches_then_clears)
            clear();
    }
    std::size_t
    getMessageSize() noexcept override {
        return this->kNoMessage;
    }
    void
    onMessage(std::size_t) override {}
    void
    reset() noexcept override {}
};

struct Client : qb::io::async::tcp::client<Client, qb::io::transport::tcp, void> {};
struct ClientDestructibleInItsHandlers
    : qb::io::async::tcp::client<ClientDestructibleInItsHandlers, qb::io::transport::tcp, void>
    , qb::io::async::destructible_in_handlers<ClientDestructibleInItsHandlers> {};
struct Reader
    : qb::io::async::input<Reader>
    , qb::io::transport::tcp {};
struct Buffered : qb::io::async::buffered_io<Buffered> {};
struct Watcher
    : qb::io::async::file_watcher<Watcher>
    , qb::io::transport::file {};

template <typename Component>
class ProtocolsOfAnEndingComponent : public ::testing::Test {
protected:
    void
    SetUp() override {
        qb::io::async::init();
    }

    /// The protocols of a component that ends owning `count` of them, each one's destructor doing `does`.
    ended_t
    ended_with(int count, act does) {
        ended_t   ended;
        const int held = arrays_held;
        {
            Component component;
            for (int i = 0; i < count; ++i)
                EXPECT_NE((component.template switch_protocol<Ending<Component>>(component, i, does, ended)), nullptr);
            EXPECT_TRUE(ended.empty());
        }
        EXPECT_EQ(arrays_held, held);
        return ended;
    }
};
using Components = ::testing::Types<Client, ClientDestructibleInItsHandlers, Reader, Buffered, Watcher>;

} // namespace protocol_list_storage_test

TYPED_TEST_SUITE(ProtocolsOfAnEndingComponent, Components);

TYPED_TEST(ProtocolsOfAnEndingComponent, EndOnceInTheOrderTheyWereSwitchedIn) {
    EXPECT_EQ(this->ended_with(1, act::nothing), (ended_t{0}));
    EXPECT_EQ(this->ended_with(3, act::nothing), (ended_t{0, 1, 2}));
}

TYPED_TEST(ProtocolsOfAnEndingComponent, EndOnceWhereADestructorClears) {
    EXPECT_EQ(this->ended_with(1, act::clears), (ended_t{0}));
    EXPECT_EQ(this->ended_with(3, act::clears), (ended_t{0, 1, 2}));
}

TYPED_TEST(ProtocolsOfAnEndingComponent, EndWithWhatADestructorSwitchesIn) {
    EXPECT_EQ(this->ended_with(1, act::switches), (ended_t{0, 10}));
    EXPECT_EQ(this->ended_with(3, act::switches), (ended_t{0, 1, 2, 10, 11, 12}));
}

TYPED_TEST(ProtocolsOfAnEndingComponent, EndOnceWhereADestructorDoesBoth) {
    for (act does : {act::clears_then_switches, act::switches_then_clears}) {
        EXPECT_EQ(this->ended_with(1, does), (ended_t{0, 10}));
        EXPECT_EQ(this->ended_with(3, does), (ended_t{0, 1, 2, 10, 11, 12}));
    }
}

// Under the read loop's dispatch a clear retires: an object destroyed in its own handler ends what a destructor of its
// protocols retires there, the one that needs a wider list included.
TEST(ProtocolListStorage, EndsWhatADestructorRetiresAtItsEnd) {
    const auto ended_with = [](int count) {
        ended_t ended;
        {
            protocol_list list;
            for (int i = 0; i < count; ++i)
                list.push_back(std::make_unique<Numbered>(i, ended, [&list, &ended, i] {
                    list.push_back(std::make_unique<Numbered>(10 + i, ended));
                    list.push_back(std::make_unique<Numbered>(20 + i, ended));
                    list.clear(true);
                }));
            list.clear(true);
            EXPECT_TRUE(ended.empty());
        }
        return ended;
    };
    EXPECT_EQ(ended_with(1), (ended_t{0, 10, 20}));
    EXPECT_EQ(ended_with(3), (ended_t{0, 1, 2, 10, 20, 11, 21, 12, 22}));
}

// A destructor may run the loop: a dispatch of its object, or a pass it opened, ends there and finds nothing to end.
TEST(ProtocolListStorage, EndsWhatADispatchOrAPassWouldInADestructorAtItsEnd) {
    struct Owner {
        bool          in_dispatch = false;
        protocol_list list;
    };
    using pass            = protocol_list::pass<&Owner::list, &Owner::in_dispatch, Owner>;
    const auto ended_with = [](int count, auto const &does) {
        ended_t ended;
        {
            Owner owner;
            for (int i = 0; i < count; ++i)
                owner.list.push_back(std::make_unique<Numbered>(i, ended, [&owner, &does] { does(owner); }));
            owner.list.clear(true); // as in its own handler: they are retired
            EXPECT_TRUE(ended.empty());
        }
        return ended;
    };
    const auto dispatch = [](Owner &owner) {
        EXPECT_TRUE((owner.list.end_dispatch<&Owner::list, &Owner::in_dispatch>(true, owner)));
        EXPECT_FALSE(owner.in_dispatch);
    };
    const auto passes = [](Owner &owner) {
        const pass opened(owner);
        owner.list.clear(false);
    };
    EXPECT_EQ(ended_with(1, dispatch), (ended_t{0}));
    EXPECT_EQ(ended_with(3, dispatch), (ended_t{0, 1, 2}));
    EXPECT_EQ(ended_with(1, passes), (ended_t{0}));
    EXPECT_EQ(ended_with(3, passes), (ended_t{0, 1, 2}));
}
