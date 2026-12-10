/**
 * @file instantiations.h
 * @brief qb-core-test-unit-abi-layout-modes's instantiation header (Huly QB-1284, review A4-E MINOR 1).
 *
 * A class template has no layout until a specialization of it is laid out, and qb's own headers name few of theirs:
 * without this header the layout oracle compared 38 of the 145 class templates qb's headers define, and a width a
 * derived constant selected inside one of the others -- `quic::io_handler`, `io<>`, the TCP and UDP facades -- passed
 * it and the reader of the text both. Included after every header of the tree, it names one specialization of each
 * class template it can, with stub arguments declared here at namespace scope (a probe names them), and lays each out
 * through `sizeof`. The templates it does not lay out are listed, each with its reason, in not-laid-out.txt beside it;
 * the oracle refuses a template neither laid out nor listed, a listed one that is laid out, and a listed one the tree
 * no longer defines (`--not-laid-out`), and counts the class templates laid out against its floor (`TEMPLATE_FLOOR`).
 * The specializations with virtual members are instantiated whole at the end (below). Never compiled into a program:
 * the oracle's translation unit alone includes it.
 */
#ifndef QB_TEST_ABI_LAYOUT_INSTANTIATIONS_H_
#define QB_TEST_ABI_LAYOUT_INSTANTIATIONS_H_

#include <cstddef>
#include <qb/io.h>
#include <qb/io/async.h>
#include <qb/io/async/coroutine/channel.h>
#include <qb/io/async/coroutine/generator.h>
#include <qb/io/async/coroutine/offload.h>
#include <qb/io/protocol/accept.h>
#include <qb/io/protocol/handshake.h>
#include <qb/io/protocol/json.h>
#include <qb/io/protocol/text.h>
#include <qb/io/protocol/varint.h>
#include <qb/io/stream.h>
#include <qb/main.h>
#include <qb/patterns.h>
#include <qb/system/container/ring_buffer.h>
#include <qb/system/lockfree/mpsc.h>
#include <qb/system/lockfree/mpsc_unbounded_queue.h>
#include <qb/testkit.h>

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
using scenario_stub = qb::io::async::task<void> (*)(qb::ScopedCoroContext);
struct crlf_stub {
    static constexpr char _EndBytes[] = "\r\n";
};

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
class quic_session_stub : public qb::io::use<quic_session_stub>::quic::client<quic_server_stub> {};
class quic_server_stub : public qb::io::use<quic_server_stub>::quic::server<quic_session_stub> {};
class quic_connector_stub : public qb::io::use<quic_connector_stub>::quic::connector<quic_session_stub> {};
class file_stub : public qb::io::use<file_stub>::file {};
class file_watcher_stub : public qb::io::async::file_watcher<file_watcher_stub> {};
class directory_watcher_stub : public qb::io::async::directory_watcher<directory_watcher_stub> {};
class timeout_stub : public qb::io::use<timeout_stub>::timeout {};
class input_stub : public qb::io::use<input_stub>::input<> {};
class output_stub : public qb::io::use<output_stub>::output<> {};
class io_stub : public qb::io::use<io_stub>::io<> {};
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

// ---- one specialization of each class template, laid out by sizeof
inline constexpr std::size_t laid_out[] = {
    // qb-io's components and what they are built of
    sizeof(tcp_server_stub),
    sizeof(tcp_session_stub),
    sizeof(tcp_client_stub),
    sizeof(udp_client_stub),
    sizeof(udp_server_stub),
    sizeof(quic_server_stub),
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
    sizeof(qb::io::async::tcp::connector<qb::io::tcp::socket, callable_stub>),
    sizeof(qb::io::async::tcp::connect_awaiter<qb::io::tcp::socket>),
    sizeof(qb::io::async::tcp::connect_with_socket_awaiter<qb::io::tcp::socket>),
    sizeof(qb::io::async::tcp::starttls_connect_awaiter<qb::io::tcp::socket, qb::io::async::tcp::no_negotiation>),
    sizeof(qb::io::async::detail::datagram_builder<qb::io::async::io<udp_client_stub>, udp_client_stub>),
    sizeof(qb::io::async::inactivity_name_::probe<tcp_session_stub>),
    sizeof(qb::io::async::inactivity_name_::declared<tcp_session_stub>),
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
    sizeof(qb::lockfree::mpsc::ringbuffer<int, 4>),
    sizeof(qb::lockfree::mpsc_unbounded_queue<int>),
    sizeof(qb::scope_guard<callable_stub>),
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
#if !QB_COMPAT_HAS_STD_EXPECTED
    // qb's own std::expected, where the standard library has none (an alias of std::expected otherwise)
    sizeof(qb::expected<int, int>),
    sizeof(qb::unexpected<int>),
    sizeof(qb::expected_value<int>),
    sizeof(qb::expected_error<int>),
#endif
};

} // namespace qb_abi_reach

// Every class template specialization above with virtual members, instantiated whole: a compiler may instantiate a
// virtual member with its class -- clang 19 does, 22 does not --, so a stub that cannot serve such a member's body fails
// here, under every compiler, and not on one CI row (a protocol laid out over io_stub, Huly QB-1284 pass 9).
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

#endif // QB_TEST_ABI_LAYOUT_INSTANTIATIONS_H_
