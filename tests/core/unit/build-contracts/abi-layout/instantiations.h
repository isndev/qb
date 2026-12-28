/**
 * @file instantiations.h
 * @brief qb-core-test-unit-abi-layout-modes's instantiation header (Huly QB-1284).
 *
 * A template's body has no layout until a record made from it is laid out, and qb's own headers make few of theirs:
 * included after every header of the tree, this header makes the others, with stub arguments declared here at
 * namespace scope (a probe names them) -- a class template and a member template by a sizeof of one specialization, a
 * partial specialization by arguments that select it, a member class by an explicit instantiation of its own (which
 * names a private one too), a local class of a templated function by a call of that function in an inline function
 * here, or an explicit instantiation of the member that holds it; a body no record can be made
 * from is listed, with its reason, in not-laid-out.txt. The oracle's census reads the compiler's AST of the same
 * compile: a body of the tree that declares a data member, a base, a virtual function or an alignment in some mode and of which no record is
 * made in every mode it is defined in fails the entry, by its place, saying what to add here; the bodies laid out are held to its floors
 * (`FLOORS`, floors.txt). Every specialization keyed by a stub of this header that has a virtual function is instantiated whole at the end, and
 * the census checks that too. Never compiled into a program: the oracle's translation unit alone includes it.
 */
#ifndef QB_TEST_ABI_LAYOUT_INSTANTIATIONS_H_
#define QB_TEST_ABI_LAYOUT_INSTANTIATIONS_H_

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <qb/io.h>
#include <qb/io/async.h>
#include <qb/io/async/coroutine/channel.h>
#include <qb/io/async/coroutine/generator.h>
#include <qb/io/async/coroutine/offload.h>
#include <qb/io/async/coroutine/shared_task.h>
#include <qb/io/async/coroutine/stream.h>
#include <qb/io/crypto.h>
#include <qb/io/protocol/netstring.h>
#include <qb/io/protocol/accept.h>
#include <qb/io/protocol/handshake.h>
#include <qb/io/protocol/json.h>
#include <qb/io/protocol/text.h>
#include <qb/io/protocol/varint.h>
#include <qb/io/stream.h>
#include <qb/string.h>
#include <qb/main.h>
#include <qb/patterns.h>
#include <qb/system/allocator/pipe.h>
#include <qb/system/allocator/segmented_pipe.h>
#include <qb/system/container/ring_buffer.h>
#include <qb/system/lockfree/mpsc.h>
#include <qb/system/lockfree/mpsc_unbounded_queue.h>
#include <qb/system/lockfree/spsc.h>
#include <qb/testkit.h>
#include <qb/utility/owned_callable.h>
#include <qb/utility/type_traits.h>
#include <tuple>
#include <utility>
#include <valarray>
#include <vector>

namespace qb_abi_reach {

// ---- stub arguments
struct event_stub : qb::Event {
    int value = 0;
};
struct ask_stub : qb::AskEvent {
    int value = 0;
};
struct stream_stub : qb::AskEvent {
    using chunk_type = int;
    int  chunk       = 0;
    bool stream_done = false;
};
class actor_stub : public qb::Actor {};
using callable_stub = void (*)();
// A connect's completion, as tcp::connector states it: invocable with (Socket &&), or (Socket &&, std::error_code
// const &) -- the shape the connector's own static_assert names (since the typed connect completion).
using connect_completion_stub = void (*)(qb::io::tcp::socket &&);
using scenario_stub           = qb::io::async::task<void> (*)(qb::ScopedCoroContext);
struct crlf_stub {
    static constexpr char _EndBytes[] = "\r\n";
};
struct icase_trait_stub : qb::string_to_lower {};

// ---- the components of qb-io, each through qb::io::use<> as an application writes it
class tcp_server_stub;
class tcp_session_stub : public qb::io::use<tcp_session_stub>::tcp::client<tcp_server_stub> {
public:
    using Protocol = qb::protocol::text::command<tcp_session_stub>;
    explicit tcp_session_stub(IOServer &server)
        : client(server) {}
    void
    on(Protocol::message &&) {}
};
class tcp_server_stub : public qb::io::use<tcp_server_stub>::tcp::server<tcp_session_stub> {};
class tcp_client_stub : public qb::io::use<tcp_client_stub>::tcp::client<> {
public:
    using Protocol = qb::protocol::text::command<tcp_client_stub>;
    void
    on(Protocol::message &&) {}
};
class udp_client_stub : public qb::io::use<udp_client_stub>::udp::client {};
class udp_server_stub : public qb::io::use<udp_server_stub>::udp::server {};
class quic_server_stub;
class quic_session_stub : public qb::io::use<quic_session_stub>::quic::client<quic_server_stub> {
public:
    using Base = qb::io::use<quic_session_stub>::quic::client<quic_server_stub>;
    quic_session_stub(quic_server_stub &server, std::uint64_t stream_id)
        : Base(server, stream_id) {}
};
class quic_server_stub : public qb::io::use<quic_server_stub>::quic::server<quic_session_stub> {};
// QUIC's client and connector with no server and no session type: their partial specializations for void; the
// connector's stream sessions are such clients.
class quic_void_client_stub : public qb::io::use<quic_void_client_stub>::quic::client<> {};
class quic_void_connector_stub : public qb::io::use<quic_void_connector_stub>::quic::connector<> {};
class quic_connector_stub : public qb::io::use<quic_connector_stub>::quic::connector<quic_void_client_stub> {};
class file_stub : public qb::io::use<file_stub>::file {};
class file_watcher_stub : public qb::io::async::file_watcher<file_watcher_stub> {};
class directory_watcher_stub : public qb::io::async::directory_watcher<directory_watcher_stub> {};
class timeout_stub : public qb::io::use<timeout_stub>::timeout {};
class input_stub : public qb::io::use<input_stub>::input<> {};
class output_stub : public qb::io::use<output_stub>::output<> {};
class io_stub : public qb::io::use<io_stub>::io<> {};
struct two_bases_stub
    : input_stub
    , output_stub {};
class final_client_stub final : public qb::io::use<final_client_stub>::udp::client {};
// The component a protocol is laid out over: a complete one, a TCP client handling every message. A compiler may
// instantiate a protocol specialization's virtual members with it -- clang 19 does, where 22 does not --, and those
// call the component's in(), out(), transport() and on(message); over io_stub, which has none of them, the TU did not
// compile there.
class protocol_io_stub : public qb::io::use<protocol_io_stub>::tcp::client<> {
public:
    template <typename Message>
    void
    on(Message &&) {}
};
// handshake<> calls its component's transport().do_handshake(), a secure transport's, and on(event::handshake); its
// base befriends the component's base_io_t.
struct handshake_io_stub {
    using base_io_t = handshake_io_stub;
    struct transport_stub {
        int
        do_handshake() {
            return 0;
        }
    };
    transport_stub _transport;
    transport_stub &
    transport() {
        return _transport;
    }
    void
    on(qb::io::async::event::handshake &&) {}
};
struct uncapped_transport_stub : handshake_io_stub {
    using transport_io_type = transport_stub;
    void in();
    void out();
};

// A raw event and a handler for the routers' typed handler (sesh, semh, mesh, memh with a handler type): the
// identifiers, the destination and the handler's id() and on() they read.
struct router_event_stub {
    using id_type         = int;
    using id_handler_type = int;
    int id                = 0;
    int dest              = 0;
    [[nodiscard]] int
    getID() const noexcept {
        return id;
    }
};
struct router_handler_stub {
    [[nodiscard]] int
    id() const noexcept {
        return 0;
    }
    template <typename Event>
    void
    on(Event &) {}
};
// The request write_pass<> derives from: what a transport's ask_write_pass() hands it, four virtual members.
struct write_request_stub {
    virtual ~write_request_stub()                                                         = default;
    virtual void ask() noexcept                                                           = 0;
    virtual void ask_later() noexcept                                                     = 0;
    virtual void ask_holding(bool (*reads_again)(void *) noexcept, void *reader) noexcept = 0;
    virtual void withdraw() noexcept                                                      = 0;
};

// ---- the bodies of the tree's templates, laid out by sizeof
inline constexpr std::size_t laid_out[] = {
    // qb-io's components and what they are built of
    sizeof(tcp_server_stub),
    sizeof(tcp_session_stub),
    sizeof(tcp_client_stub),
    sizeof(udp_client_stub),
    sizeof(udp_server_stub),
    sizeof(quic_server_stub),
    sizeof(qb::io::async::quic::detail::disposal<qb::io::async::quic::io_handler<quic_server_stub, quic_session_stub>>),
    sizeof(quic_session_stub),
    sizeof(quic_connector_stub),
    sizeof(file_stub),
    sizeof(file_watcher_stub),
    sizeof(directory_watcher_stub),
    sizeof(timeout_stub),
    sizeof(input_stub),
    sizeof(output_stub),
    sizeof(io_stub),
    sizeof(qb::io::use<io_stub>),
    sizeof(qb::io::async::Timeout<callable_stub>),
    sizeof(qb::io::async::ScopedTimeout<callable_stub>),
    sizeof(qb::io::async::buffered_io<io_stub>),
    sizeof(qb::io::async::destructible_in_handlers<tcp_client_stub>),
    // A transport without the names a session reaches, and one with those names but no buffer caps.
    sizeof(qb::io::async::detail::qb_client_transport<handshake_io_stub, qb::io::async::io<tcp_client_stub>>),
    sizeof(qb::io::async::detail::qb_client_transport<uncapped_transport_stub, qb::io::async::io<tcp_client_stub>>),
#ifdef QB_HAS_SSL
    sizeof(qb::detail::openssl_error_drain),
#endif
    // protocols
    sizeof(qb::protocol::base::byte_terminated<protocol_io_stub, '\n'>),
    sizeof(qb::protocol::base::size_as_header<protocol_io_stub>),
    sizeof(qb::protocol::base::bytes_terminated<protocol_io_stub, crlf_stub>),
    sizeof(qb::protocol::json<protocol_io_stub>),
    sizeof(qb::protocol::json_packed<protocol_io_stub>),
    sizeof(qb::protocol::text::basic_binary<protocol_io_stub>),
    sizeof(qb::protocol::varint_binary<protocol_io_stub>),
    sizeof(qb::protocol::varint_prefixed<protocol_io_stub>),
    sizeof(qb::io::protocol::handshake<handshake_io_stub>),
    sizeof(qb::io::ostream<io_stub>),
    // coroutines
    // a task's last awaiter in the form cl takes, which no other compiler makes by itself
    sizeof(qb::io::async::task<int>::promise_type::final_awaiter<true, qb::io::async::task<int>::promise_type>),
    sizeof(qb::io::async::task<void>::promise_type::final_awaiter<true, qb::io::async::task<void>::promise_type>),
    sizeof(qb::io::async::generator<int>),
    sizeof(qb::io::async::async_generator<int>),
    sizeof(qb::io::async::channel<int>),
    sizeof(qb::io::async::channel_range<int>),
    sizeof(qb::io::async::async_awaiter<int>),
    sizeof(qb::io::async::offload_awaiter<int>),
    sizeof(qb::io::async::detail::offload_task<int, int (*)()>),
    sizeof(qb::io::async::channel_select_awaiter<int, int>),
    sizeof(qb::io::async::channel_select_vector_awaiter<int>),
    sizeof(qb::io::async::when_all_awaiter<qb::io::async::task<int>>),
    sizeof(qb::io::async::when_any_awaiter<qb::io::async::task<int>>),
    sizeof(qb::io::async::when_any_vector_awaiter<int>),
    sizeof(qb::io::async::tcp::connector<qb::io::tcp::socket, connect_completion_stub>),
    sizeof(qb::io::async::tcp::connect_awaiter<qb::io::tcp::socket>),
    sizeof(qb::io::async::tcp::connect_with_socket_awaiter<qb::io::tcp::socket>),
    sizeof(qb::io::async::tcp::starttls_connect_awaiter<qb::io::tcp::socket, qb::io::async::tcp::no_negotiation>),
    sizeof(qb::io::async::detail::datagram_builder<qb::io::async::io<udp_client_stub>, udp_client_stub>),
    sizeof(qb::io::async::inactivity_name_::names_a_timer_t<tcp_session_stub>),
    sizeof(qb::io::async::inactivity_name_::usable_t<tcp_session_stub>),
    // qb-core
    sizeof(qb::ActorHandle<actor_stub>),
    sizeof(qb::TActorFactory<actor_stub>),
    sizeof(qb::WithData<int>),
    sizeof(qb::WithoutData<int>),
    sizeof(qb::AskData<int>),
    sizeof(qb::FillEvent<int>),
    sizeof(qb::type<int>),
    sizeof(qb::StreamRequest<int>),
    sizeof(qb::stream<stream_stub>),
    sizeof(qb::detail::stream_state<stream_stub>),
    sizeof(qb::detail::stream_next_awaiter<stream_stub>),
    sizeof(qb::detail::quorum_state<ask_stub>),
    sizeof(qb::detail::quorum_awaiter<ask_stub>),
    sizeof(qb::detail::spawn_factory<actor_stub>),
    sizeof(qb::detail::watch_peers<int, int>),
    sizeof(qb::PubSub<event_stub>),
    sizeof(qb::batcher<int>),
    sizeof(qb::dedup_map<int, int>),
    sizeof(qb::test::TestProbe<event_stub>),
    sizeof(qb::test::detail::ScenarioRunnerOf<scenario_stub>),
    sizeof(qb::test::detail::ScenarioDriver<scenario_stub>),
    sizeof(qb::ask_emplace_operation<ask_stub>),
    sizeof(qb::router::sesh<qb::Event, actor_stub>),
    sizeof(qb::router::mesh<qb::Event, actor_stub>),
    // containers, lock-free structures, utilities
    sizeof(qb::ring_buffer<int, 4, false>),
    sizeof(qb::detail::ring_buffer_iterator<int, 4, false, false>),
    // A trait that keeps its base's converters, reached by both paths.
    sizeof(qb::detail::icase_second_path<qb::string_to_lower>),
    sizeof(qb::detail::icase_two_paths<icase_trait_stub, qb::string_to_lower>),
    sizeof(qb::detail::icase_both_converters<icase_trait_stub, qb::string_to_lower>),
    sizeof(qb::lockfree::mpsc::ringbuffer<int, 4>),
    sizeof(qb::lockfree::mpsc_unbounded_queue<int>),
    sizeof(qb::scope_guard<callable_stub>),
    sizeof(qb::detail::callable_copy<int>),
    sizeof(qb::detail::called_as_const<callable_stub>),
    // traits: empty records, laid out all the same
    sizeof(qb::crtp<int>),
    sizeof(qb::actor_factory_param<int>),
    sizeof(qb::has_insert<int>),
    sizeof(qb::has_push_back<int>),
    sizeof(qb::indexes_tuple<0, 1>),
    sizeof(qb::is_associative_container<int>),
    sizeof(qb::is_container<int>),
    sizeof(qb::is_inserter<int>),
    sizeof(qb::is_map_iterator<int *>),
    sizeof(qb::is_mappish<int>),
    sizeof(qb::is_pair<int>),
    sizeof(qb::is_sequence_container<int>),
    sizeof(qb::is_terator<int *>),
    sizeof(qb::iterator_type<int *>),
    sizeof(qb::remove_reference_if<int, true>),
    sizeof(qb::io::async::detail::is_task<int>),
    sizeof(qb::io::async::detail::stream_element<int>),
    sizeof(qb::detail::owns_callable<callable_stub>),
    // the bodies no specialization named above makes: a partial specialization by arguments that select it, a primary
    // template by arguments its partial specializations do not take
    sizeof(qb::is_specialization_of<std::vector, std::vector<int>>),
    sizeof(qb::is_container<int[4]>),
    sizeof(qb::is_container<char[4]>),
    sizeof(qb::is_container<std::valarray<int>>),
    sizeof(qb::is_container<std::pair<int, int>>),
    sizeof(qb::is_container<std::tuple<int>>),
    sizeof(qb::is_pair<std::pair<int, int>>),
    sizeof(qb::is_inserter<std::back_insert_iterator<std::vector<int>>>),
    sizeof(qb::is_terator<int>),
    sizeof(qb::is_terator<std::back_insert_iterator<std::vector<int>>>),
    sizeof(qb::has_push_back<std::vector<int>>),
    sizeof(qb::has_insert<std::vector<int>>),
    sizeof(qb::nth_type<1, int, char>),
    sizeof(qb::index_builder<1, qb::indexes_tuple<>>),
    sizeof(qb::io::async::detail::is_task<qb::io::async::task<int>>),
    sizeof(qb::io::async::detail::made_by_call<int>),
    // A refused deduction asks the hidden friends, or a final class's own component by name.
    sizeof(qb::detail::hidden_place<final_client_stub>),
    sizeof(qb::detail::found_hidden<input_stub, qb::io::async::output>),
    sizeof(qb::detail::found_hidden<input_stub, qb::io::async::input>),
    sizeof(qb::detail::most_derived<qb::detail::part_list<input_stub>, input_stub>),
    sizeof(qb::detail::own_component<final_client_stub, qb::detail::own_components<final_client_stub>>),
    sizeof(qb::detail::own_component<final_client_stub, qb::detail::component_list<qb::io::async::udp::client<final_client_stub>>>),
    sizeof(qb::detail::answered_part<qb::detail::refused_part, input_stub, qb::io::async::input>),
    sizeof(qb::detail::answered_part<qb::detail::refused_part, final_client_stub, qb::io::async::udp::client>),
    sizeof(qb::io::async::detail::asked_part<two_bases_stub, qb::io::async::input, qb::io::async::output>),
    sizeof(qb::lockfree::spsc::ringbuffer<int, 0>),
    sizeof(qb::lockfree::mpsc::ringbuffer<int, 4, 2>),
    sizeof(qb::string<>),
    sizeof(qb::allocator::pipe<int>),
    sizeof(qb::router::semh<router_event_stub, router_handler_stub>),
    sizeof(qb::router::memh<router_event_stub, true, router_handler_stub>),
    sizeof(qb::io::async::event::signal<15>),
    sizeof(qb::io::async::shared_task<int>),
    sizeof(qb::io::async::timeout_awaiter<int>),
    sizeof(qb::io::async::cancellable_operation<int>),
    sizeof(qb::io::async::detail::write_pass<udp_client_stub, write_request_stub>),
    sizeof(qb::protocol::netstring<protocol_io_stub>),
    sizeof(quic_void_client_stub),
    sizeof(quic_void_connector_stub),
#if !QB_COMPAT_HAS_STD_EXPECTED
    // qb's own std::expected, where the standard library has none (an alias of std::expected otherwise)
    sizeof(qb::expected<int, int>),
    sizeof(qb::unexpected<int>),
    sizeof(qb::expected_value<int>),
    sizeof(qb::expected_error<int>),
#endif
};

// ---- local classes of templated functions: one entity across a program's units, as their inline function is, and a
// coroutine's frame holds its awaiters -- each function instantiated here (a call in an inline function, or an explicit
// instantiation of the member below), so that its local class is laid out
// A raw event of semh<_RawEvent, _Handler>: not trivially destructible (route()'s dispose_on_exit), a destination that
// can be a broadcast (dispatch_event()'s snapshot of the subscribed handlers).
struct owning_router_event_stub {
    using id_type         = int;
    using id_handler_type = qb::ActorId;
    int         id        = 0;
    qb::ActorId dest;
    std::string text;
    [[nodiscard]] int
    getID() const noexcept {
        return id;
    }
    [[nodiscard]] qb::ActorId
    getDestination() const noexcept {
        return dest;
    }
};
struct route_error_stub {
    void
    operator()(qb::Event &) const noexcept {}
};
inline auto
kit_run(qb::test::TestKit &kit) {
    return kit.run([](qb::ScopedCoroContext) -> qb::io::async::task<void> { co_return; });
}
inline auto
gated(qb::ScopedCoroContext ctx, std::shared_ptr<qb::io::async::semaphore> sem) {
    return qb::detail::gated_ask(ctx, qb::ActorId{}, ask_stub{}, qb::duration{}, std::move(sem));
}
inline auto
recv_for(qb::io::async::channel<int> &c) {
    return c.recv_for(qb::duration{});
}
inline auto
send_for(qb::io::async::channel<int> &c) {
    return c.send_for(0, qb::duration{});
}
inline auto
pipeline() {
    return qb::io::async::make_pipeline<int, int>([](int v) { return v; });
}
inline auto
retry_until() {
    return qb::io::async::with_retry_until([]() -> qb::io::async::task<int> { co_return 1; }, [](int v) { return v > 0; });
}
inline auto
with_semaphore(qb::io::async::semaphore &sem) {
    return qb::io::async::with_semaphore(sem, [] { return 1; });
}
inline int
resolve(const char *host) {
    return qb::io::inet::socket::resolve_i([](qb::io::endpoint const &) { return true; }, host);
}

// ---- outside qb's namespace, read in the release mode's whole dump: the class templates
// qb/utility/type_traits.h's public macros write in the global namespace -- QB_DEFINE_PROPERTY_TRAIT,
// QB_DEFINE_MEMBER_TRAIT and QB_DEFINE_TYPE_TRAIT, each a std::bool_constant base. QB_DEFINE_METHOD_TRAIT's four hold no
// storage, and the census says so.
inline constexpr std::size_t traits_laid[] = {sizeof(::has_member_is_alive<int>),         sizeof(::has_member_func_is_alive<int>),
                                              sizeof(::has_member_is_broadcast<int>),     sizeof(::has_member_func_is_broadcast<int>),
                                              sizeof(::has_member_is_valid<int>),         sizeof(::has_member_func_is_valid<int>),
                                              sizeof(::has_member_disconnect<int>),       sizeof(::has_member_func_disconnect<int>),
                                              sizeof(::has_member_shared_from_this<int>), sizeof(::has_member_func_shared_from_this<int>),
                                              sizeof(::has_member_Protocol<int>)};

} // namespace qb_abi_reach

// Every specialization keyed by a stub of this header that has a virtual function, instantiated whole -- the census
// names one that is not: a compiler may instantiate a virtual member with its class (clang 19 does, 22 does not), so a
// stub that cannot serve such a member's body fails here, under every compiler, and not on one CI row (a protocol laid
// out over io_stub). The bases and the members' own (a protocol's AProtocol<>, a session's
// RegisteredKernelEvent<>) are such specializations too.
template class qb::protocol::base::byte_terminated<qb_abi_reach::protocol_io_stub, '\n'>;
template class qb::protocol::base::size_as_header<qb_abi_reach::protocol_io_stub>;
template class qb::protocol::base::bytes_terminated<qb_abi_reach::protocol_io_stub, qb_abi_reach::crlf_stub>;
template class qb::protocol::json<qb_abi_reach::protocol_io_stub>;
template class qb::protocol::json_packed<qb_abi_reach::protocol_io_stub>;
template class qb::protocol::text::basic_binary<qb_abi_reach::protocol_io_stub>;
template class qb::protocol::varint_binary<qb_abi_reach::protocol_io_stub>;
template class qb::protocol::varint_prefixed<qb_abi_reach::protocol_io_stub>;
template class qb::io::protocol::handshake<qb_abi_reach::handshake_io_stub>;
template struct qb::io::async::async_awaiter<int>;
template class qb::io::async::offload_awaiter<int>;
template struct qb::io::async::detail::offload_task<int, int (*)()>;
template class qb::TActorFactory<qb_abi_reach::actor_stub>;
template class qb::detail::spawn_factory<qb_abi_reach::actor_stub>;
template class qb::PubSub<qb_abi_reach::event_stub>;
template class qb::test::TestProbe<qb_abi_reach::event_stub>;
template struct qb::test::detail::ScenarioRunnerOf<qb_abi_reach::scenario_stub>;
template class qb::test::detail::ScenarioDriver<qb_abi_reach::scenario_stub>;
template class qb::protocol::netstring<qb_abi_reach::protocol_io_stub>;
template class qb::protocol::base::byte_terminated<qb_abi_reach::protocol_io_stub, '\0'>;
// two specializations the uses of default-arguments.txt lay out: netstring_view<>, basic_text<> with its default char
template class qb::protocol::netstring<qb_abi_reach::protocol_io_stub, const std::string_view>;
template class qb::protocol::text::basic_text<qb_abi_reach::protocol_io_stub, std::string>;
template class qb::protocol::base::byte_terminated<qb_abi_reach::tcp_session_stub, '\n'>;
template class qb::protocol::base::byte_terminated<qb_abi_reach::tcp_client_stub, '\n'>;
template class qb::protocol::text::basic_text<qb_abi_reach::tcp_session_stub, std::string, '\n'>;
template class qb::protocol::text::basic_text<qb_abi_reach::tcp_client_stub, std::string, '\n'>;
template class qb::io::async::AProtocol<qb_abi_reach::protocol_io_stub>;
template class qb::io::async::AProtocol<qb_abi_reach::handshake_io_stub>;
template class qb::io::async::AProtocol<qb_abi_reach::tcp_session_stub>;
template class qb::io::async::AProtocol<qb_abi_reach::tcp_client_stub>;
template class qb::io::async::AProtocol<qb::io::async::tcp::acceptor<
    qb::io::async::tcp::server<qb_abi_reach::tcp_server_stub, qb_abi_reach::tcp_session_stub, qb::io::transport::accept>,
    qb::io::transport::accept>>;
template class qb::io::protocol::accept<
    qb::io::async::tcp::acceptor<
        qb::io::async::tcp::server<qb_abi_reach::tcp_server_stub, qb_abi_reach::tcp_session_stub, qb::io::transport::accept>,
        qb::io::transport::accept>,
    qb::io::tcp::socket>;
template class qb::io::async::detail::accept_rest<qb::io::async::tcp::acceptor<
    qb::io::async::tcp::server<qb_abi_reach::tcp_server_stub, qb_abi_reach::tcp_session_stub, qb::io::transport::accept>,
    qb::io::transport::accept>>;
template class qb::io::async::listener::RegisteredKernelEvent<
    qb::io::async::event::timer,
    qb::io::async::detail::accept_rest<qb::io::async::tcp::acceptor<
        qb::io::async::tcp::server<qb_abi_reach::tcp_server_stub, qb_abi_reach::tcp_session_stub, qb::io::transport::accept>,
        qb::io::transport::accept>>>;
template class qb::io::async::listener::RegisteredKernelEvent<qb::io::async::event::io, qb::io::async::io<qb_abi_reach::tcp_session_stub>>;
template class qb::io::async::listener::RegisteredKernelEvent<
    qb::io::async::event::timer, qb::io::async::with_timeout<qb::io::async::io<qb_abi_reach::tcp_session_stub>::linger_timer>>;
template class qb::io::async::detail::write_pass<qb_abi_reach::udp_client_stub, qb_abi_reach::write_request_stub>;
template class qb::io::async::listener::RegisteredKernelEvent<
    qb::io::async::event::timer,
    qb::io::async::with_timeout<qb::io::async::detail::write_pass<qb_abi_reach::udp_client_stub, qb_abi_reach::write_request_stub>>>;
template class qb::io::async::quic::server<qb_abi_reach::quic_server_stub, qb_abi_reach::quic_session_stub>;
template class qb::io::async::quic::connector<qb_abi_reach::quic_connector_stub, qb_abi_reach::quic_void_client_stub>;
template class qb::io::async::quic::connector<qb_abi_reach::quic_void_connector_stub, void>;
template class qb::io::async::quic::endpoint_with_sessions<qb::io::async::quic::endpoint, qb_abi_reach::quic_server_stub,
                                                           qb_abi_reach::quic_session_stub>;
template class qb::io::async::quic::endpoint_with_sessions<qb::io::async::quic::endpoint, qb_abi_reach::quic_connector_stub,
                                                           qb_abi_reach::quic_void_client_stub>;
template class qb::ServiceActor<qb::PubSub<qb_abi_reach::event_stub>>;
template class qb::router::memh<qb::Event>::Disposer<qb_abi_reach::event_stub>;
template class qb::router::memh<qb::Event>::EventResolver<qb_abi_reach::event_stub>;

// The member classes and member templates no sizeof above reaches, each through an explicit instantiation of the
// member itself: it instantiates that class's definition alone, a private one too (an explicit instantiation is not
// access-checked).
template struct qb::batcher<int>::state;
template struct qb::dedup_map<int, int>::unnamed;
template struct qb::detail::watch_peers<int, int>::entry;
template struct qb::detail::watcher_table<int, int, qb::unordered_map>::batch;
template struct qb::detail::hidden_place<qb_abi_reach::input_stub>::type;
template struct qb::io::async::cancellable_operation<int>::shared_state;
template struct qb::io::async::cancellable_operation<int>::awaiter;
template struct qb::io::async::channel<int>::send_waiter_entry;
template struct qb::io::async::channel<int>::send_awaiter;
template struct qb::io::async::channel<int>::recv_awaiter;
template class qb::io::async::channel_range<int>::iterator;
template struct qb::io::async::channel_select_vector_awaiter<int>::slot;
template struct qb::io::async::when_all_awaiter<qb::io::async::task<int>>::state_t;
template struct qb::io::async::when_any_awaiter<qb::io::async::task<int>>::state_t;
template struct qb::io::async::when_any_vector_awaiter<int>::state_t;
template struct qb::io::async::timeout_awaiter<int>::state_t;
template struct qb::io::async::generator<int>::promise_type;
template class qb::io::async::generator<int>::iterator;
template struct qb::io::async::async_generator<int>::promise_type;
template struct qb::io::async::async_generator<int>::next_awaiter;
template struct qb::io::async::shared_task<int>::state;
template struct qb::io::async::shared_task<int>::awaiter;
template struct qb::io::async::async_stream<int>::permit_in_flight;
template struct qb::io::async::async_stream<int>::producer_lease;
template struct qb::io::async::detail::datagram_builder<qb::io::async::io<qb_abi_reach::udp_client_stub>,
                                                        qb_abi_reach::udp_client_stub>::began_at;
template struct qb::io::async::detail::datagram_builder<qb::io::async::io<qb_abi_reach::udp_client_stub>,
                                                        qb_abi_reach::udp_client_stub>::passes_t;
template struct qb::io::async::detail::datagram_builder<qb::io::async::io<qb_abi_reach::udp_client_stub>,
                                                        qb_abi_reach::udp_client_stub>::until_put;
template struct qb::io::transport::udp::ProxyOut::cut_unless_taken<true>;
template struct qb::io::transport::udp::ProxyOut::cut_unless_taken<false>;
template struct qb::io::async::Timeout<qb_abi_reach::callable_stub>::FreeList;
template struct qb::io::async::detail::session_registry<qb_abi_reach::tcp_session_stub>::broadcast_mark;
template struct qb::io::async::detail::session_registry<qb_abi_reach::tcp_session_stub>::broadcast_pass;
template struct qb::io::async::detail::session_registry<qb_abi_reach::tcp_session_stub>::nested_pass;
template struct qb::io::async::quic::io_handler<qb_abi_reach::quic_server_stub, qb_abi_reach::quic_session_stub>::qb_registry_::eos_frame;
template struct qb::io::async::quic::io_handler<qb_abi_reach::quic_server_stub, qb_abi_reach::quic_session_stub>::qb_registry_::feed_frame;
template struct qb::io::async::quic::io_handler<qb_abi_reach::quic_server_stub, qb_abi_reach::quic_session_stub>::qb_registry_::taken_out;
template struct qb::io::async::quic::io_handler<qb_abi_reach::quic_server_stub, qb_abi_reach::quic_session_stub>::qb_registry_::finish_frame;
template struct qb::io::async::quic::io_handler<qb_abi_reach::quic_server_stub, qb_abi_reach::quic_session_stub>::qb_registry_::stream_halves;
template struct qb::io::async::quic::io_handler<qb_abi_reach::quic_server_stub, qb_abi_reach::quic_session_stub>::qb_registry_::feeding_scope;
template struct qb::io::async::quic::io_handler<qb_abi_reach::quic_server_stub, qb_abi_reach::quic_session_stub>::qb_registry_::finishing_scope;
template struct qb::io::async::quic::io_handler<qb_abi_reach::quic_server_stub, qb_abi_reach::quic_session_stub>::qb_registry_::send_frame;
template struct qb::io::async::quic::io_handler<qb_abi_reach::quic_server_stub, qb_abi_reach::quic_session_stub>::qb_registry_::opened_stream;
template struct qb::io::async::quic::io_handler<qb_abi_reach::quic_server_stub, qb_abi_reach::quic_session_stub>::qb_registry_::sending_scope;
template struct qb::io::async::quic::io_handler<qb_abi_reach::quic_server_stub, qb_abi_reach::quic_session_stub>::qb_registry_::opened;
template class qb::io::async::quic::io_handler<qb_abi_reach::quic_server_stub, qb_abi_reach::quic_session_stub>::qb_registry_::handing_over;
template struct qb::io::async::quic::io_handler<qb_abi_reach::quic_server_stub,
                                                qb_abi_reach::quic_session_stub>::qb_registry_::framed_callable<qb_abi_reach::callable_stub>;
template struct qb::io::async::quic::io_handler<qb_abi_reach::quic_server_stub,
                                                qb_abi_reach::quic_session_stub>::qb_registry_::sends_itself<int>;
template struct qb::io::async::quic::io_handler<qb_abi_reach::quic_server_stub, qb_abi_reach::quic_session_stub>::qb_registry_::sends_itself<
    qb::io::async::quic::io_handler<qb_abi_reach::quic_server_stub,
                                    qb_abi_reach::quic_session_stub>::qb_registry_::endpoints_send<qb::io::async::quic::endpoint>>;
template struct qb::io::async::quic::io_handler<qb_abi_reach::quic_server_stub,
                                                qb_abi_reach::quic_session_stub>::qb_registry_::asks_its_backend<int>;
template struct qb::io::async::quic::io_handler<qb_abi_reach::quic_server_stub, qb_abi_reach::quic_session_stub>::qb_registry_::
    asks_its_backend<qb::io::async::quic::io_handler<
        qb_abi_reach::quic_server_stub, qb_abi_reach::quic_session_stub>::qb_registry_::endpoints_send<qb::io::async::quic::endpoint>>;
template struct qb::io::async::tcp::connect_awaiter<qb::io::tcp::socket>::state_t;
template struct qb::io::async::tcp::connect_with_socket_awaiter<qb::io::tcp::socket>::state_t;
template struct qb::io::async::tcp::starttls_connect_awaiter<qb::io::tcp::socket, qb::io::async::tcp::no_negotiation>::state_t;
template struct qb::allocator::base_pipe<char>::copy_places;
// What has_part<T, takes_operands> is asked through: clang 22 lays both out to answer it, clang 19 does not.
template struct qb::detail::part_of<qb::io::async::detail::takes_operands>;
template struct qb::detail::part_among<qb::io::async::detail::takes_operands>;
template struct qb::allocator::segmented_pipe<int>::fence;
template class qb::router::mesh<qb_abi_reach::router_event_stub, qb_abi_reach::router_handler_stub>::IEventResolver;
template class qb::router::mesh<qb_abi_reach::router_event_stub,
                                qb_abi_reach::router_handler_stub>::EventResolver<qb_abi_reach::router_event_stub>;
template class qb::router::memh<qb_abi_reach::router_event_stub, true, qb_abi_reach::router_handler_stub>::IEventResolver;
template class qb::router::memh<qb_abi_reach::router_event_stub, true,
                                qb_abi_reach::router_handler_stub>::EventResolver<qb_abi_reach::router_event_stub>;
template struct qb::lockfree::mpsc::ringbuffer<int, 4, 2>::Producer;
template struct qb::lockfree::mpsc_unbounded_queue<int>::Node;
template class qb::VirtualCore::DefaultEventResolver<qb::KillEvent>;
template class qb::VirtualCore::WatchControlResolver<qb::detail::WatchRequest>;
template class qb::io::async::detail::protocol_list::pass<&qb::io::async::io<qb_abi_reach::io_stub>::_protocol_list,
                                                          &qb::io::async::io<qb_abi_reach::io_stub>::_on_message,
                                                          qb::io::async::io<qb_abi_reach::io_stub>>;
template class qb::io::async::detail::protocol_list::framed_pass<
    &qb::io::async::io<qb_abi_reach::io_stub>::_protocol_list, &qb::io::async::io<qb_abi_reach::io_stub>::_on_message,
    qb::io::async::io<qb_abi_reach::io_stub>, qb::io::async::detail::handler_destructible::frame>;

template void qb::router::semh<qb_abi_reach::owning_router_event_stub, qb_abi_reach::router_handler_stub>::route<true>(
    qb_abi_reach::owning_router_event_stub &);
template void qb::router::memh<qb::Event, true>::route<qb_abi_reach::route_error_stub>(qb::Event &,
                                                                                       qb_abi_reach::route_error_stub const &) const;

#endif // QB_TEST_ABI_LAYOUT_INSTANTIATIONS_H_
