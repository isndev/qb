/**
 * @file qb/tests/io/unit/protocol/protocol-list-storage.cpp
 * @brief Where `detail::protocol_list` keeps the protocols an io component owns: the size it adds to every io object, the
 *        order across its growth, its growth while it ends them, a refused allocation. Its clears, passes and dispatches
 *        are buffered-io-session's.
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
