/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/quic/quic-facade-surface.cpp
 * @brief What a program written for 3.3.0 does with the members of `quic::server` and `quic::connector` still compiles
 *
 * Every member the two facade templates declared in 3.3.0, used in each of these ways: called on an object, from a
 * member of the class without qualification, through `this->`, through the facade's name, through a using-declaration,
 * from a class template that derives from the facade, and taken as a pointer to a member of the facade or of the
 * program's class. The return types and `noexcept` are those of 3.3.0, but for the two forms that take the session,
 * which returned nothing there. Nothing runs: the file is its own assertions.
 *
 * The same text compiles against the sources of 3.3.0 with `QB_FACADE_SURFACE_OF_3_3_0` defined, which is how each
 * use below is known to be one that release accepts.
 *
 * @ingroup IO
 */

#include <concepts>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <qb/io/async.h>
#include <qb/io/async/quic.h>

namespace quic_facade_surface_test {

namespace quic = qb::io::async::quic;

#ifdef QB_FACADE_SURFACE_OF_3_3_0
using handed_over = void; // what the forms that take the session returned in 3.3.0
#else
using handed_over = bool;
#endif

template <typename Facade>
class Session : public quic::client<Session<Facade>, Facade> {
public:
    Session(Facade &facade, std::uint64_t stream_id)
        : quic::client<Session<Facade>, Facade>(facade, stream_id) {}

    void
    on(qb::io::async::event::eos &&) {}
    void
    on(qb::io::async::event::disconnected &&) {}
};

/// The uses that are the same on both facades, made from a member of the program's class.
#define QB_FACADE_SURFACE_USES_FROM_A_MEMBER(Self, Base)              \
    void uses_its_members(Session<Self> &session, std::uint64_t id) { \
        (void) stream_session(id);                                    \
        (void) stream_session(id, id);                                \
        (void) this->open_bidirectional_stream_session();             \
        (void) this->open_unidirectional_stream_session(id);          \
        (void) flush_stream_session(id);                              \
        (void) this->flush_stream_session(id, id);                    \
        flush_stream_session(session);                                \
        (void) Base::finish_stream_session(id);                       \
        (void) Base::finish_stream_session(id, id);                   \
        Base::finish_stream_session(session);                         \
        Base::dispatch(quic::event::connected{});                     \
        Base::dispatch(quic::event::connection_closed{});             \
        Base::dispatch(quic::event::stream_started{});                \
        Base::dispatch(quic::event::stream_data{});                   \
        Base::dispatch(quic::event::stream_data_acked{});             \
        Base::dispatch(quic::event::stream_closed{});                 \
        this->dispatch(quic::event::datagram{});                      \
    }

class Server : public quic::server<Server, Session<Server>> {
public:
    using Base = quic::server<Server, Session<Server>>;
    using Base::Base;
    QB_FACADE_SURFACE_USES_FROM_A_MEMBER(Server, Base)

    bool
    starts() {
        return listen(qb::io::uri{"quic://127.0.0.1:0"}, "cert.pem", "key.pem")
               && this->listen(qb::io::uri{"quic://127.0.0.1:0"}, std::filesystem::path{"cert.pem"}, std::filesystem::path{"key.pem"},
                               std::vector<std::string>{"h3"});
    }
};

class Client : public quic::connector<Client, Session<Client>> {
public:
    using Base = quic::connector<Client, Session<Client>>;
    using Base::Base;
    QB_FACADE_SURFACE_USES_FROM_A_MEMBER(Client, Base)

    bool
    starts() {
        return connect(qb::io::uri{"quic://127.0.0.1:4433"}) && connect(qb::io::uri{"quic://127.0.0.1:4433"}, {"h3"})
               && this->connect(qb::io::uri{"quic://127.0.0.1:4433"}, std::vector<std::string>{"h3"})
               && Base::connect(qb::io::uri{"quic://127.0.0.1:4433"}, qb::io::quic::tls_config{});
    }
};

/// A class of the program that names the facade's members beside its own of the same name.
class Renaming : public quic::server<Renaming, Session<Renaming>> {
public:
    using Base = quic::server<Renaming, Session<Renaming>>;
    using Base::Base;
    using Base::finish_stream_session;
    using Base::flush_stream_session;
    using Base::open_bidirectional_stream_session;
    using Base::open_unidirectional_stream_session;
    using Base::stream_session;

    Session<Renaming> *
    stream_session(std::string_view) {
        return nullptr;
    }
    bool
    flush_stream_session(std::string_view) {
        return false;
    }
};

/// A layer of the program between the facade and its last class.
template <typename Last, template <typename, typename> class Of>
class Layer : public Of<Last, Session<Last>> {
public:
    using Of<Last, Session<Last>>::Of;

    Session<Last> *
    first() {
        return this->stream_session(0) ? this->stream_session(0, 0) : this->open_bidirectional_stream_session();
    }
    bool
    ends(Session<Last> &session) {
        this->flush_stream_session(session);
        return this->finish_stream_session(session.connection_id(), session.id());
    }
};

class OnALayer : public Layer<OnALayer, quic::server> {
public:
    using Layer<OnALayer, quic::server>::Layer;
};
class OnAClientLayer : public Layer<OnAClientLayer, quic::connector> {
public:
    using Layer<OnAClientLayer, quic::connector>::Layer;
};
// The layer's own members are compiled for both facades, not only named.
template class Layer<OnALayer, quic::server>;
template class Layer<OnAClientLayer, quic::connector>;

template <typename F, typename S = Session<F>, typename Base = typename F::Base>
concept has_the_session_members_of_3_3_0 = requires(F &facade, S &session, std::uint64_t id) {
    // called on an object, with the return types and noexcept of 3.3.0
    { facade.stream_session(id) } noexcept -> std::same_as<S *>;
    { facade.stream_session(id, id) } noexcept -> std::same_as<S *>;
    { facade.open_bidirectional_stream_session() } -> std::same_as<S *>;
    { facade.open_bidirectional_stream_session(id) } -> std::same_as<S *>;
    { facade.open_unidirectional_stream_session() } -> std::same_as<S *>;
    { facade.open_unidirectional_stream_session(id) } -> std::same_as<S *>;
    { facade.flush_stream_session(id) } -> std::same_as<bool>;
    { facade.flush_stream_session(id, id) } -> std::same_as<bool>;
    { facade.flush_stream_session(session) } -> std::same_as<handed_over>;
    { facade.finish_stream_session(id) } -> std::same_as<bool>;
    { facade.finish_stream_session(id, id) } -> std::same_as<bool>;
    { facade.finish_stream_session(session) } -> std::same_as<handed_over>;
    requires !noexcept(facade.open_bidirectional_stream_session());
    requires !noexcept(facade.open_unidirectional_stream_session());
    requires !noexcept(facade.flush_stream_session(id));
    requires !noexcept(facade.flush_stream_session(id, id));
    requires !noexcept(facade.flush_stream_session(session));
    requires !noexcept(facade.finish_stream_session(id));
    requires !noexcept(facade.finish_stream_session(id, id));
    requires !noexcept(facade.finish_stream_session(session));
    // through the facade's name
    { facade.Base::stream_session(id) } noexcept -> std::same_as<S *>;
    { facade.Base::stream_session(id, id) } noexcept -> std::same_as<S *>;
    { facade.Base::open_bidirectional_stream_session(id) } -> std::same_as<S *>;
    { facade.Base::open_unidirectional_stream_session(id) } -> std::same_as<S *>;
    { facade.Base::flush_stream_session(id) } -> std::same_as<bool>;
    { facade.Base::flush_stream_session(id, id) } -> std::same_as<bool>;
    { facade.Base::flush_stream_session(session) } -> std::same_as<handed_over>;
    { facade.Base::finish_stream_session(id) } -> std::same_as<bool>;
    { facade.Base::finish_stream_session(id, id) } -> std::same_as<bool>;
    { facade.Base::finish_stream_session(session) } -> std::same_as<handed_over>;
    // as a pointer to a member of the facade, and of the program's class
    static_cast<S * (Base::*) (std::uint64_t) noexcept>(&F::stream_session);
    static_cast<S * (Base::*) (std::uint64_t, std::uint64_t) noexcept>(&F::stream_session);
    static_cast<S * (Base::*) (std::uint64_t)>(&F::open_bidirectional_stream_session);
    static_cast<S * (Base::*) (std::uint64_t)>(&Base::open_unidirectional_stream_session);
    static_cast<bool (Base::*)(std::uint64_t)>(&F::flush_stream_session);
    static_cast<bool (Base::*)(std::uint64_t, std::uint64_t)>(&Base::flush_stream_session);
    static_cast<handed_over (Base::*)(S &)>(&F::flush_stream_session);
    static_cast<bool (F::*)(std::uint64_t)>(&F::finish_stream_session);
    static_cast<bool (F::*)(std::uint64_t, std::uint64_t)>(&F::finish_stream_session);
    static_cast<handed_over (F::*)(S &)>(&Base::finish_stream_session);
    requires std::is_convertible_v<decltype(&F::open_bidirectional_stream_session), S *(Base::*) (std::uint64_t)>;
    requires std::is_convertible_v<decltype(&F::open_unidirectional_stream_session), S *(F::*) (std::uint64_t)>;
    // its member type, its bases, and the registry's members through it
    requires std::same_as<typename F::stream_session_type, S>;
    requires std::same_as<typename Base::stream_session_type, S>;
    requires std::is_base_of_v<quic::endpoint, Base> && std::is_base_of_v<quic::io_handler<F, S>, Base>;
    requires std::is_convertible_v<F &, quic::endpoint &> && std::is_convertible_v<F &, quic::io_handler<F, S> &>;
    requires std::is_convertible_v<F *, quic::endpoint *> && std::is_convertible_v<Base *, quic::io_handler<F, S> *>;
    static_cast<F &>(static_cast<quic::endpoint &>(facade));
    static_cast<F &>(static_cast<quic::io_handler<F, S> &>(facade));
    { facade.session(id) } -> std::same_as<S *>;
    { facade.session(id, id) } -> std::same_as<S *>;
    { facade.session_handle(id, id) } -> std::same_as<std::shared_ptr<S>>;
    { facade.registerSession(id, id) } -> std::same_as<S *>;
    { facade.register_stream_session(id, id) } -> std::same_as<S *>;
    { facade.unregisterSession(id, id) } -> std::same_as<void>;
    { facade.disconnected(id, id) } -> std::same_as<void>;
    { facade.clearSessions() } -> std::same_as<void>;
    { facade.clearSessions(id) } -> std::same_as<void>;
    { facade.sessions() } -> std::same_as<typename quic::io_handler<F, S>::session_map_t &>;
    // the endpoint's members a session calls on its server
    facade.reset_stream(id, id, id);
    facade.send_stream_data(id, id, std::string_view{});
    facade.extend_stream_credit(id, id, id);
    facade.close();
    // its constructors are the endpoint's
    requires std::is_default_constructible_v<F>;
    requires std::is_constructible_v<F, qb::io::quic::settings>;
    requires std::is_constructible_v<F, std::unique_ptr<qb::io::quic::backend>>;
    requires std::is_constructible_v<F, std::unique_ptr<qb::io::quic::backend>, qb::io::quic::settings>;
    requires !std::is_copy_constructible_v<F> && !std::is_move_constructible_v<F>;
    requires std::has_virtual_destructor_v<F>;
};

static_assert(has_the_session_members_of_3_3_0<Server>);
static_assert(has_the_session_members_of_3_3_0<Client>);
static_assert(has_the_session_members_of_3_3_0<OnALayer, Session<OnALayer>, quic::server<OnALayer, Session<OnALayer>>>);
static_assert(
    has_the_session_members_of_3_3_0<OnAClientLayer, Session<OnAClientLayer>, quic::connector<OnAClientLayer, Session<OnAClientLayer>>>);

// What starts each facade, as 3.3.0 declares it: a server's listen() is the facade's one form, a connector's connect()
// its three; a server connects and a connector listens by the endpoint's own.
static_assert(requires(Server &server, qb::io::uri const &uri, std::filesystem::path const &file, std::vector<std::string> const &alpn) {
    { server.listen(uri, file, file) } -> std::same_as<bool>;
    { server.listen(uri, file, file, alpn) } -> std::same_as<bool>;
    { server.connect(uri) } -> std::same_as<bool>;
    static_cast<bool (Server::Base::*)(qb::io::uri const &, std::filesystem::path const &, std::filesystem::path const &,
                                       std::vector<std::string> const &)>(&Server::listen);
});
static_assert(requires(Client &client, qb::io::uri const &uri, std::filesystem::path const &file, std::vector<std::string> const &alpn) {
    { client.connect(uri) } -> std::same_as<bool>;
    { client.connect(uri, alpn) } -> std::same_as<bool>;
    { client.connect(uri, {"h3", "h3-29"}) } -> std::same_as<bool>;
    { client.connect(uri, qb::io::quic::tls_config{}) } -> std::same_as<bool>;
    { client.connect(uri, qb::io::quic::tls_config{}, alpn) } -> std::same_as<bool>;
    { client.listen(uri, file, file) } -> std::same_as<bool>;
    static_cast<bool (Client::Base::*)(qb::io::uri const &, std::vector<std::string> const &)>(&Client::connect);
    static_cast<bool (Client::Base::*)(qb::io::uri const &, std::initializer_list<std::string>)>(&Client::connect);
});

// A using-declaration of the facade's members beside the class's own forms keeps both.
static_assert(requires(Renaming &facade, Session<Renaming> &session, std::uint64_t id) {
    { facade.stream_session(id) } noexcept -> std::same_as<Session<Renaming> *>;
    { facade.stream_session(std::string_view{}) } -> std::same_as<Session<Renaming> *>;
    { facade.flush_stream_session(session) } -> std::same_as<handed_over>;
    { facade.flush_stream_session(std::string_view{}) } -> std::same_as<bool>;
    { facade.finish_stream_session(id, id) } -> std::same_as<bool>;
    { facade.open_bidirectional_stream_session() } -> std::same_as<Session<Renaming> *>;
    { facade.open_unidirectional_stream_session() } -> std::same_as<Session<Renaming> *>;
});

// What 3.3.0 does not have stays absent: no form of these members on a const facade, none on the facade with no session.
template <typename F>
concept finds_a_stream_session = requires(F &facade) { facade.stream_session(0); };
template <typename F>
concept opens_a_stream_session = requires(F &facade) { facade.open_bidirectional_stream_session(); };
template <typename F, typename S>
concept flushes_a_stream_session = requires(F &facade, S &session) { facade.flush_stream_session(session); };
class Raw : public quic::connector<Raw> {};
static_assert(finds_a_stream_session<Server> && !finds_a_stream_session<Server const> && !finds_a_stream_session<Client const>);
static_assert(flushes_a_stream_session<Client, Session<Client>> && !flushes_a_stream_session<Client const, Session<Client>>);
static_assert(opens_a_stream_session<Client> && !opens_a_stream_session<Raw> && !finds_a_stream_session<Raw>);
static_assert(requires(Raw &raw, qb::io::uri const &uri) {
    { raw.connect(uri, {"h3"}) } -> std::same_as<bool>;
});

#undef QB_FACADE_SURFACE_USES_FROM_A_MEMBER

} // namespace quic_facade_surface_test
