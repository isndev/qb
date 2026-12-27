/**
 * @file qb/utility/compat.h
 * @brief Small C++20/C++23 compatibility layer for qb and qbm modules.
 */
#pragma once

#include <bit>
#include <climits>
#include <atomic>
#include <cstdlib>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>

// <version> first: it is the standard, near-free way to populate the LIBRARY feature-test macros
// the conditional includes below key off.
//
// Pulling in <expected> on the strength of __has_include alone is wrong on MSVC: its <expected>
// EXISTS in C++20 mode but is inert, and it emits `warning STL4038: The contents of <expected> are
// available only with C++23 or later` in every translation unit that reaches it -- hundreds across
// a qbm build, which drowns the real diagnostics. Gate on the macro the standard library itself
// advertises instead. This changes no behaviour anywhere: QB_COMPAT_HAS_STD_EXPECTED below already
// required exactly this macro, so a library that does not advertise the feature was already taking
// the fallback path -- it now simply stops including a header it cannot use.
#include <version>

#if defined(__has_include)
#if defined(__cpp_lib_expected) && __cpp_lib_expected >= 202202L && __has_include(<expected>)
#include <expected>
#endif
#if __has_include(<stop_token>)
#include <stop_token>
#endif
#endif

#ifndef __has_builtin
#define __has_builtin(x) 0
#endif

#if defined(__cpp_lib_expected) && __cpp_lib_expected >= 202202L
#define QB_COMPAT_HAS_STD_EXPECTED 1
#else
#define QB_COMPAT_HAS_STD_EXPECTED 0
#endif

// Aliased, not re-derived. Switching between std::jthread and qb's fallback changes
// sizeof(qb::jthread) 16 -> 24 and therefore the layout of qb::Main (88 -> 96) and
// qb::VirtualCore (8648 -> 8656) -- a silent, unsound disagreement if the archive and a consumer
// resolve it differently, whether through the QB_COMPAT_FORCE_THREAD_FALLBACK knob or through a
// standard library that does not advertise __cpp_lib_jthread. qb/utility/abi.h owns the single
// derivation and fingerprints it into a link-time symbol; this alias keeps the name every caller
// already uses while guaranteeing the guard and the guarded value cannot diverge.
#include <qb/utility/abi.h>
#define QB_COMPAT_HAS_STD_JTHREAD QB_ABI_STD_JTHREAD

namespace qb {

#if QB_COMPAT_HAS_STD_JTHREAD

using std::jthread;
using std::stop_source;
using std::stop_token;

#else

namespace detail {
struct stop_state {
    std::atomic<bool> requested{false};
};
} // namespace detail

class stop_token {
    std::shared_ptr<detail::stop_state const> _state;

    explicit stop_token(std::shared_ptr<detail::stop_state const> state) noexcept
        : _state(std::move(state)) {}

    friend class stop_source;

public:
    stop_token() noexcept = default;

    [[nodiscard]] bool
    stop_possible() const noexcept {
        return static_cast<bool>(_state);
    }

    [[nodiscard]] bool
    stop_requested() const noexcept {
        return _state && _state->requested.load(std::memory_order_acquire);
    }
};

class stop_source {
    std::shared_ptr<detail::stop_state> _state = std::make_shared<detail::stop_state>();

public:
    stop_source() = default;

    [[nodiscard]] stop_token
    get_token() const noexcept {
        return stop_token{_state};
    }

    [[nodiscard]] bool
    stop_possible() const noexcept {
        return static_cast<bool>(_state);
    }

    [[nodiscard]] bool
    stop_requested() const noexcept {
        return _state && _state->requested.load(std::memory_order_acquire);
    }

    bool
    request_stop() noexcept {
        return _state && !_state->requested.exchange(true, std::memory_order_acq_rel);
    }
};

class jthread {
    stop_source _stop_source;
    std::thread _thread;

public:
    jthread() noexcept                  = default;
    jthread(jthread const &)            = delete;
    jthread &operator=(jthread const &) = delete;

    template <typename F, typename... Args>
    explicit jthread(F &&f, Args &&...args)
        : _thread(make_thread(std::forward<F>(f), std::forward<Args>(args)...)) {}

    jthread(jthread &&) noexcept = default;
    jthread &
    operator=(jthread &&rhs) noexcept {
        if (this != &rhs) {
            if (joinable()) {
                request_stop();
                join();
            }
            _thread      = std::move(rhs._thread);
            _stop_source = std::move(rhs._stop_source);
        }
        return *this;
    }

    ~jthread() {
        if (joinable()) {
            request_stop();
            join();
        }
    }

    [[nodiscard]] bool
    joinable() const noexcept {
        return _thread.joinable();
    }

    void
    join() {
        _thread.join();
    }

    void
    detach() {
        _thread.detach();
    }

    [[nodiscard]] std::thread::id
    get_id() const noexcept {
        return _thread.get_id();
    }

    [[nodiscard]] stop_source
    get_stop_source() noexcept {
        return _stop_source;
    }

    [[nodiscard]] stop_token
    get_stop_token() const noexcept {
        return _stop_source.get_token();
    }

    bool
    request_stop() noexcept {
        return _stop_source.request_stop();
    }

private:
    template <typename F, typename... Args>
    std::thread
    make_thread(F &&f, Args &&...args) {
        using Fn = std::decay_t<F>;
        if constexpr (std::is_invocable_v<Fn, stop_token, std::decay_t<Args>...>) {
            return std::thread(std::forward<F>(f), _stop_source.get_token(), std::forward<Args>(args)...);
        } else {
            return std::thread(std::forward<F>(f), std::forward<Args>(args)...);
        }
    }
};

#endif

template <typename E>
[[nodiscard]] constexpr std::underlying_type_t<E>
to_underlying(E value) noexcept {
    return static_cast<std::underlying_type_t<E>>(value);
}

template <typename T>
[[nodiscard]] constexpr T
byteswap(T value) noexcept {
    static_assert(std::is_integral_v<T> || std::is_enum_v<T>, "qb::byteswap only supports integral and enum types");

    if constexpr (std::is_enum_v<T>) {
        using U = std::underlying_type_t<T>;
        return static_cast<T>(qb::byteswap(static_cast<U>(value)));
    } else {
#if defined(__cpp_lib_byteswap) && __cpp_lib_byteswap >= 202110L
        return std::byteswap(value);
#else
        if constexpr (sizeof(T) == 1) {
            // One byte has one order: the identity, as std::byteswap. Taken before make_unsigned_t, which is
            // ill-formed for bool -- the contract admits bool (it is integral), and this C++20 fallback did not
            // compile for it while the C++23 path did (Huly QB-358).
            return value;
        } else {
            using U  = std::make_unsigned_t<T>;
            U input  = static_cast<U>(value);
            U output = 0;
            for (std::size_t i = 0; i < sizeof(T); ++i) {
                output = static_cast<U>((output << CHAR_BIT) | (input & static_cast<U>(0xffu)));
                input  = static_cast<U>(input >> CHAR_BIT);
            }
            return static_cast<T>(output);
        }
#endif
    }
}

#if QB_COMPAT_HAS_STD_EXPECTED

using std::expected;
using std::unexpected;

#else

template <typename E>
class unexpected {
public:
    template <typename G = E>
    constexpr explicit unexpected(G &&error)
        : _error(std::forward<G>(error)) {}

    [[nodiscard]] constexpr E &
    error() & noexcept {
        return _error;
    }
    [[nodiscard]] constexpr E const &
    error() const & noexcept {
        return _error;
    }
    [[nodiscard]] constexpr E &&
    error() && noexcept {
        return std::move(_error);
    }

private:
    E _error;
};

template <typename E>
unexpected(E) -> unexpected<E>;

template <typename T>
struct expected_value {
    T value;
};

template <typename E>
struct expected_error {
    E error;
};

template <typename T, typename E>
class expected {
public:
    constexpr expected()
    requires std::is_default_constructible_v<T>
        : _storage(expected_value<T>{}) {}

    constexpr expected(T const &value)
        : _storage(expected_value<T>{value}) {}

    constexpr expected(T &&value)
        : _storage(expected_value<T>{std::move(value)}) {}

    template <typename G>
    constexpr expected(unexpected<G> const &error)
        : _storage(expected_error<E>{E(error.error())}) {}

    template <typename G>
    constexpr expected(unexpected<G> &&error)
        : _storage(expected_error<E>{E(std::move(error).error())}) {}

    [[nodiscard]] constexpr bool
    has_value() const noexcept {
        return std::holds_alternative<expected_value<T>>(_storage);
    }

    [[nodiscard]] constexpr explicit
    operator bool() const noexcept {
        return has_value();
    }

    [[nodiscard]] constexpr T &
    value() & {
        if (!has_value()) {
            throw std::logic_error("bad expected access");
        }
        return std::get<expected_value<T>>(_storage).value;
    }

    [[nodiscard]] constexpr T const &
    value() const & {
        if (!has_value()) {
            throw std::logic_error("bad expected access");
        }
        return std::get<expected_value<T>>(_storage).value;
    }

    [[nodiscard]] constexpr T &&
    value() && {
        if (!has_value()) {
            throw std::logic_error("bad expected access");
        }
        return std::move(std::get<expected_value<T>>(_storage).value);
    }

    [[nodiscard]] constexpr E &
    error() & {
        return std::get<expected_error<E>>(_storage).error;
    }

    [[nodiscard]] constexpr E const &
    error() const & {
        return std::get<expected_error<E>>(_storage).error;
    }

    [[nodiscard]] constexpr E &&
    error() && {
        return std::move(std::get<expected_error<E>>(_storage).error);
    }

    [[nodiscard]] constexpr T &
    operator*() & {
        return value();
    }
    [[nodiscard]] constexpr T const &
    operator*() const & {
        return value();
    }
    [[nodiscard]] constexpr T &&
    operator*() && {
        return std::move(*this).value();
    }

    [[nodiscard]] constexpr T *
    operator->() {
        return std::addressof(value());
    }
    [[nodiscard]] constexpr T const *
    operator->() const {
        return std::addressof(value());
    }

private:
    std::variant<expected_value<T>, expected_error<E>> _storage;
};

#endif

/// `prefix`, then `value` as `<<` writes it: the text of a message, an error's most often. It ends early where the system
/// refuses the memory it grows into: the stream it is written to keeps that failure and throws nothing, and the text comes
/// back cut, with no other sign. The string returned is a copy of it, and throws `std::bad_alloc` as any (Huly QB-1400).
template <typename T>
[[nodiscard]] inline std::string
format_message(std::string_view prefix, T const &value) {
    std::ostringstream out;
    out << prefix << value;
    return out.str();
}

[[noreturn]] inline void
unreachable() noexcept {
#if __has_builtin(__builtin_unreachable)
    __builtin_unreachable();
#elif defined(_MSC_VER)
    __assume(false);
#endif
    std::abort();
}

} // namespace qb
