"""QB-1283 mutants (round 2): plant ONE defect in the WSL tree's copy of the qb sources.

    python3 mutants.py list            -> the ids
    python3 mutants.py check ROOT      -> every needle found exactly once in ROOT, nothing written (exit 3 otherwise)
    python3 mutants.py plant <id> ROOT -> edit ROOT/qb/... ; exit 3 when the plant did not land EXACTLY once

A mutant is (file, old, new): `old` must occur exactly once in the file. A REGION mutant is (file, anchor, old, new,
span): `anchor` must occur exactly once, and every `old` in the `span` characters from it becomes `new` (at least one).
A call `detail::run_session_handler...(IO, NAME, LAMBDA)` is made uncontained by putting, in its place, a lambda that
takes the same arguments and calls LAMBDA with no try (`UNCONTAINED`): one token, the rest of the call untouched.
"""
import pathlib
import sys

IO = "qb/src/qb/io/async/io.h"
BIO = "qb/src/qb/io/async/buffered_io.h"
TD = "qb/src/qb/io/async/teardown.h"
IOH = "qb/src/qb/io/async/io_handler.h"
PR = "qb/src/qb/io/async/protocol.h"
ACC = "qb/src/qb/io/protocol/accept.h"
JS = "qb/src/qb/io/protocol/json.h"
TX = "qb/src/qb/io/protocol/text.h"
NS = "qb/src/qb/io/protocol/netstring.h"
VI = "qb/src/qb/io/protocol/varint.h"
HS = "qb/src/qb/io/protocol/handshake.h"
QIO = "qb/src/qb/io/async/quic/io_handler.h"
QSV = "qb/src/qb/io/async/quic/server.h"
QCL = "qb/src/qb/io/async/quic/client.h"
QEP = "qb/src/qb/io/async/quic/endpoint.h"
QST = "qb/src/qb/io/async/quic/stream.h"
ACCT = "qb/src/qb/io/transport/accept.h"
H3C = "qbm/http/src/qbm/http/3/client.cpp"
H3S = "qbm/http/src/qbm/http/3/http3.h"
UNCONTAINED = "[](auto &, char const *, auto &&f) { f(); }("
RSH = "detail::run_session_handler("
RSH_AT = "detail::run_session_handler<detail::after_throw_of<_Derived>>("

JSON_NEW = '''        nlohmann::json json;
        try {
            json = nlohmann::json::parse(std::string_view(data, parsed), nullptr, false);
        } catch (...) {
            this->not_ok();
            return;
        }
        if (json.is_discarded()) {
            this->not_ok();
            return;
        }
        this->_io.on(message{parsed, data, std::move(json)});
'''
JSON_OLD = '''        try {
            auto json = nlohmann::json::parse(std::string_view(data, parsed), nullptr, false);
            if (json.is_discarded()) {
                this->not_ok();
                return;
            }
            this->_io.on(message{parsed, data, std::move(json)});
        } catch (...) {
            this->not_ok();
        }
'''
PACKED_NEW = JSON_NEW.replace("nlohmann::json::parse(std::string_view(data, parsed), nullptr, false)",
                              "nlohmann::json::from_msgpack(std::string_view(data, parsed), true, false)")
PACKED_OLD = JSON_OLD.replace("nlohmann::json::parse(std::string_view(data, parsed), nullptr, false)",
                              "nlohmann::json::from_msgpack(std::string_view(data, parsed), true, false)")

_INPUT_CATCH = '''                ++_messages_processed; // Update statistics: message successfully processed
            } catch (...) {
                if constexpr (detail::resets_input_per_read<_Derived>) {
                    // Unless the handler disconnect()ed it before it threw: that end stands, read just below.
                    if (!_reason) {
                        detail::drop_datagram_on_handler_exception(Derived, *this->_protocol);
                        break;
                    }
                    detail::log_handler_exception("on(message)", "the datagram object ends: its handler disconnected it first");
                } else
                    detail::end_on_handler_exception(*this, "on(message)");'''
_IO_CATCH = '''                ++_messages_processed;
            } catch (...) {
                if constexpr (detail::resets_input_per_read<_Derived>) {
                    // Unless the handler disconnect()ed it before it threw: that end stands, read just below.
                    if (!_reason) {
                        detail::drop_datagram_on_handler_exception(Derived, *this->_protocol);
                        break;
                    }
                    detail::log_handler_exception("on(message)", "the datagram object ends: its handler disconnected it first");
                } else
                    detail::end_on_handler_exception(*this, "on(message)");'''
_HPR_ANCHOR = '''    void
    handle_post_read() {'''
_INPUT_BEFORE = '''        // event that a silent peer never sends (Huly QB-293). One predicted branch per read event.
        if (unlikely(!this->_protocol->ok())) {
            _system_error = 0;
            _reason       = -1; // Protocol error
            return false;
        }
        return true;
    }
'''
_IO_BEFORE = '''                return true;
            }
            _system_error = 0;
            _reason       = -1; // Protocol error
            return false;
        }
        return true;
    }
'''
_HELPER_END = '''        } else {
            end_on_handler_exception(io, handler);
            return false;
        }'''
_HOOK_CATCH = '''                auto &session_io = static_cast<typename _Session::base_io_t &>(registered);
                if (session_io.disconnection_reason() == 0)
                    session_io.disconnect(static_cast<int>(qb::io::async::event::disconnect_reason::handler_error));
                return nullptr;'''
_ADMIT_TRY = '''            try {
                static_cast<Derived &>(*this).on(*session);
            } catch (...) {
                refuse_on_hook_exception(key);
                return nullptr;
            }'''
_HAND_OVER_RESET = '''        if (end == stream_end::ended)
            ep.reset_stream(connection_id, stream_id, 1);'''
_HAND_OVER_KEPT = '''        if (end == stream_end::ended)
            static_cast<void>(0);'''

QNL = "qb/src/qb/vendor/nanolog/nanolog.cpp"
QNH = "qb/src/qb/vendor/nanolog/nanolog.h"
MUTANTS = {
    # ---- the read loops: the exception contained, the connection NOT ended
    "E01-input-message-not-ended": (IO, _INPUT_CATCH, _INPUT_CATCH.replace('detail::end_on_handler_exception(*this, "on(message)");', "(void)0;")),
    "E02-io-message-not-ended": (IO, _IO_CATCH, _IO_CATCH.replace('detail::end_on_handler_exception(*this, "on(message)");', "(void)0;")),
    "E03-buffered-message-not-ended": (BIO, '''            } catch (...) {
                detail::end_on_handler_exception(*this, "on(message)");''', '''            } catch (...) {
                (void)0;'''),
    # ---- the helper
    "E04-helper-does-not-end": (TD, _HELPER_END, _HELPER_END.replace("            end_on_handler_exception(io, handler);\n", "")),
    "E05-helper-says-returned": (TD, _HELPER_END, _HELPER_END.replace("return false;", "return true;")),
    "E06-wrong-reason": (TD, "io.disconnect(static_cast<int>(event::disconnect_reason::handler_error));",
                         "io.disconnect(static_cast<int>(event::disconnect_reason::protocol_error));"),
    "E50-helper-datagram-ends": (TD, "if constexpr (Then == after_throw::goes_on) {", "if constexpr (false) {"),
    # ---- each call site uncontained
    "E07-input-notifications-uncontained": (IO, _INPUT_BEFORE + "\n    /**", RSH_AT, UNCONTAINED, 2600),
    "E08-io-notifications-uncontained": (IO, _IO_BEFORE + "\n    /**", RSH_AT, UNCONTAINED, 2600),
    "E09-output-eos-uncontained": (IO, '''                    // on (Huly QB-1283).
                    ''' + RSH_AT + '''*this, "on(event::eos)", [this] {''', '''                    // on (Huly QB-1283).
                    ''' + UNCONTAINED + '''*this, "on(event::eos)", [this] {'''),
    "E10-output-pending-write-uncontained": (IO, '''            } else if constexpr (qb::has_on<_Derived, event::pending_write>) {
                ''' + RSH_AT, '''            } else if constexpr (qb::has_on<_Derived, event::pending_write>) {
                ''' + UNCONTAINED),
    "E11-io-eos-after-linger-uncontained": (IO, '''                        // to the reason, as to a disconnect() the hook made.
                        ''' + RSH_AT, '''                        // to the reason, as to a disconnect() the hook made.
                        ''' + UNCONTAINED),
    "E12-io-eos-uncontained": (IO, '''                // A throw ends a connection, a datagram object goes on (Huly QB-1283).
                ''' + RSH_AT + '''*this, "on(event::eos)"''', '''                // A throw ends a connection, a datagram object goes on (Huly QB-1283).
                ''' + UNCONTAINED + '''*this, "on(event::eos)"'''),
    "E13-io-pending-write-uncontained": (IO, '''                // A throw ends a connection, a datagram object goes on (Huly QB-1283).
                ''' + RSH_AT + '''*this, "on(event::pending_write)"''', '''                // A throw ends a connection, a datagram object goes on (Huly QB-1283).
                ''' + UNCONTAINED + '''*this, "on(event::pending_write)"'''),
    "E32-tls-wait-read-for-write-uncontained": (IO, "    wait_read_for_write() noexcept {", RSH, UNCONTAINED, 500),
    "E33-tls-read-drives-uncontained": (IO, "        if (!read_made)\n            this->_async_event.feed_event(EV_READ);", RSH, UNCONTAINED, 400),
    "E34-tls-took-nothing-uncontained": (IO, '''            _tls_held = true; // the write that sends it makes a read follow: tls_held_flushed()
            return false;
        }''', RSH, UNCONTAINED, 500),
    "E14-buffered-raw-pending-read-not-answered": (BIO, '''                        }))
                        return derived().pendingWrite() > 0;''', '''                        }))
                        (void)0;'''),
    "E15-buffered-notification-not-answered": (BIO, "            if (unlikely(!returned))\n                return derived().pendingWrite() > 0;",
                                               "            if (false)\n                return derived().pendingWrite() > 0;"),
    "E16-buffered-eof-uncontained": (BIO, '''                    returned = detail::run_session_handler(*this, "on(event::eof)", [this] {''',
                                     '''                    returned = true; ''' + UNCONTAINED + '''*this, "on(event::eof)", [this] {'''),
    # ---- the datagram object
    "E35-datagram-ends-instead-of-dropping": (IO, _IO_CATCH, _IO_CATCH.replace(
        "detail::drop_datagram_on_handler_exception(Derived, *this->_protocol);\n                        break;",
        'detail::end_on_handler_exception(*this, "on(message)");')),
    "E54-datagram-prior-disconnect-ignored": (IO, _IO_CATCH, _IO_CATCH.replace("if (!_reason) {", "if (true) {")),
    "E36-datagram-rest-kept": (IO, "    component.in().reset();\n    protocol.reset();\n}", "    protocol.reset();\n}"),
    "E37-datagram-protocol-not-reset": (IO, "    component.in().reset();\n    protocol.reset();\n}", "    component.in().reset();\n}"),
    # ---- the file watcher
    "E17-read-all-message-ends-the-read": (IO, '''"the message is skipped, the read goes on");
                    this->_protocol->reset();''', '''"the message is skipped, the read goes on");
                    return -1;'''),
    "E38-read-all-protocol-not-reset": (IO, '''"the message is skipped, the read goes on");
                    this->_protocol->reset();''', '''"the message is skipped, the read goes on");
                    (void)0;'''),
    "E18-read-all-eof-ends-the-read": (IO, '''"a file watcher's on(pending_read) or on(eof)", "the read goes on");''',
                                       '''"a file watcher's on(pending_read) or on(eof)", "the read goes on");
                    return -1;'''),
    "E39-raw-file-handler-uncontained": (IO, '''            try {
                Derived.on(event);
            } catch (...) {
                detail::log_handler_exception("a file watcher's on(event::file)", "the read goes on");
            }''', "            Derived.on(event);"),
    # ---- the timeout of an io object
    "E40-timeout-of-a-session-not-contained": (IO, "if constexpr (detail::timeout_of_io_object<_Derived>) {", "if constexpr (false) {"),
    # ---- the acceptor and the hook
    "E19-accept-leaves-the-socket-open": (ACC, "        accepted.close();", "        (void)accepted;"),
    "E20-accept-closes-a-taken-socket": (ACC, "accepted.is_open()) [[unlikely]]", "true) [[unlikely]]"),
    "E21-hook-session-kept": (IOH, _HOOK_CATCH, "                return nullptr;"),
    "E22-hook-rethrows": (IOH, _HOOK_CATCH, _HOOK_CATCH.replace("return nullptr;", "throw;")),
    "E41-hook-calls-the-session-s-own-disconnect": (IOH, "                    session_io.disconnect(", "                    registered.disconnect("),
    # ---- QUIC
    'E42-quic-hook-uncontained': (QIO, '            try {\n                static_cast<Derived &>(*this).on(*session);\n            } catch (...) {\n                forget_taken_out(key, session.get()); // a hook that took it out: refused, no session taken out to keep\n                refuse_on_hook_exception(key);\n                return nullptr;\n            }', '            static_cast<Derived &>(*this).on(*session);'),
    "E43-quic-refused-not-disposed": (QIO, "        if constexpr (requires { held->dispose(); })\n            held->dispose();\n", ""),
    "E44-quic-refused-kept-registered": (QIO, '''        if (it = _sessions.find(key); it != _sessions.end() && it->second == held)
            _sessions.erase(it);''', "        (void)held;"),
    "E45-quic-drain-eos-uncontained": (QIO, '''qb::io::async::detail::end_on_handler_exception(session_io(session), "a QUIC stream session's on(event::eos)", before);''', "static_cast<void>(before); throw;"),
    "E46-quic-ended-before-not-disposed": (QIO, '''            if (!session.is_connected()) [[unlikely]] {
                if (session.is_disposed())''', '''            if (false) [[unlikely]] {
                if (session.is_disposed())'''),
    "E55-quic-disposed-not-left-alone": (QIO, '''                if (session.is_disposed())
                    return stream_end::gone;
''', ""),
    "E56-quic-ended-by-eos-not-disposed": (QIO, "if (!session.is_connected()) [[unlikely]] { // ended by its on(event::eos): an abort, reset",
                                           "if (false) [[unlikely]] { // ended by its on(event::eos): an abort, reset"),
    "E52-quic-endpoint-drain-stops-at-the-first-throw": (QEP, '                    try {\n                        dispatch_backend_event(_batch[_batch_at]);\n                    } catch (...) {\n                        hold("a QUIC endpoint\'s event handler");\n                    }\n', '                    dispatch_backend_event(_batch[_batch_at]);\n'),
    "E60-quic-endpoint-swallows-the-first-exception": (QEP, "                std::rethrow_exception(std::exchange(_owner._held, nullptr));",
                                                       "                _owner.drop_held(\"swallowed\");"),
    "E61-quic-endpoint-retries-a-failed-credit-drain-at-once": (QEP, "                    credit_failed = true;", "                    (void) 0;"),
    "E53-acceptor-timer-ends-it": (IO, "concept serves_every_peer = resets_input_per_read<T> || requires { requires T::accepts_connections; };",
                                   "concept serves_every_peer = resets_input_per_read<T>;"),
    "E58-timeout-calls-the-session-s-own-disconnect": (IO, "detail::run_session_handler(static_cast<typename _Derived::base_io_t &>(Derived), \"on(event::timer)\",",
                                                       "detail::run_session_handler(Derived, \"on(event::timer)\","),
    "E59-quic-eos-calls-the-session-s-own-disconnect": (QIO, "end_on_handler_exception(session_io(session), \"a QUIC stream session's on(event::eos)\"",
                                                        "end_on_handler_exception(session, \"a QUIC stream session's on(event::eos)\""),
    # the ids stay used (static_cast<void>): an unused variable is an error under -Werror, and the mutant then never ran
    'E47-quic-server-ended-stream-not-reset': (QIO, '            if (end == stream_end::ended)\n                ep.reset_stream(connection_id, stream_id, 1);', '            if (end == stream_end::ended)\n                static_cast<void>(0);'),
    # ---- round 4 (review 3)
    "E62-goes-on-timer-not-rearmed": (IO, '''                        if (_timeout > 0. && !this->_async_event.is_active())
                            this->_async_event.start(_timeout);''', "                        (void)0;"),
    "E63-quic-read-guard-not-disposed": (QIO, '                end_session(*session, ended_stream::reset, gather);\n                return fed::refused;', '                return fed::refused;'),
    'E64-quic-server-feeds-an-ended-stream': (QIO, '        if (!_ended_streams.empty()) [[unlikely]] {\n            if (const auto it = _ended_streams.find({ev.connection_id, ev.id}); it != _ended_streams.end()) {\n                drop_ended_stream_data(', '        if (false) [[unlikely]] {\n            if (const auto it = _ended_streams.find({ev.connection_id, ev.id}); it != _ended_streams.end()) {\n                drop_ended_stream_data('),
    "E65-quic-feed-takes-an-ended-stream": (QIO, "        if (is_ended_stream(ev.connection_id, ev.id)) [[unlikely]] {\n            // Its session ended: dropped",
                                            "        if (false) [[unlikely]] {\n            // Its session ended: dropped"),
    "E66-quic-admits-a-session-for-an-ended-stream": (QIO, '''        if (is_ended_stream(connection_id, stream_id)) [[unlikely]]
            return nullptr;''', ""),
    'E67-quic-ended-key-kept-after-its-stream-closed': (QIO, '                } else\n                    _ended_streams.erase(it);', '                }'),
    "E68-quic-nested-hand-over-ends-it-twice": (QIO, '''            if (session.is_disposed()) [[unlikely]]
                return stream_end::gone;
            if (ended_by_its_protocol(session)) [[unlikely]] {''', '''            if (ended_by_its_protocol(session)) [[unlikely]] {'''),
    "E69-quic-protocol-end-resets": (QIO, "                return stream_end::delivered;", "                return stream_end::ended;"),
    "E70-quic-feed-refuses-a-protocol-end": (QIO, '            if (!ok && goes_on && session->pendingWrite() == 0 && !ended_by_its_protocol(*session)) {', '            if (!ok && goes_on && session->pendingWrite() == 0) {'),
    "E71-quic-server-tells-the-endpoint-the-data-a-session-ended-on": (QIO, "        auto session = session_handle(ev.connection_id, ev.id);\n        // A hand-over that ended the transport -- its send's drain failed, the close's handler connected again --: the old\n        // connection's data is not told (review 13, m1).\n        if (later == 0) [[likely]]\n            return !session || (hand_over(ep, *session, server_role) == stream_end::open && same());\n        // It ended under the read: what the read consumed is given back after its hand-over's reset or FIN -- and given\n        // back when that hand-over throws (review 12, d2).\n        auto end = stream_end::open;\n        end_then_give(\n            [&] {\n                if (session)\n                    end = hand_over(ep, *session, server_role);\n            },\n            [&] { give(ev.connection_id, ev.id, later); });\n        return end == stream_end::open && same();", "        auto session = session_handle(ev.connection_id, ev.id);\n        // A hand-over that ended the transport -- its send's drain failed, the close's handler connected again --: the old\n        // connection's data is not told (review 13, m1).\n        if (later == 0) [[likely]]\n            return !session || ((hand_over(ep, *session, server_role) != stream_end::open || true) && same());\n        // It ended under the read: what the read consumed is given back after its hand-over's reset or FIN -- and given\n        // back when that hand-over throws (review 12, d2).\n        auto end = stream_end::open;\n        end_then_give(\n            [&] {\n                if (session)\n                    end = hand_over(ep, *session, server_role);\n            },\n            [&] { give(ev.connection_id, ev.id, later); });\n        return (end != stream_end::open || true) && same();"),
    "E72-quic-refused-open-left-open": (QIO, "            ep.reset_stream(connection_id, stream_id, 1);\n        }\n        call.finish();\n        return session;",
                                        "        }\n        call.finish();\n        return session;"),
    "E73-quic-ended-session-publishes": (QST, "if (!_open || _fin_sent || _stream_gone || !this->is_connected())", "if (!_open || _fin_sent || _stream_gone)"),
    "E74-handler-overwrites-the-reason-it-ended-with": (TD, "        if (const int reason = io.disconnection_reason(); reason != 0 && reason != reason_before) {",
                                                         "        if (false) {"),
    "E75-hook-overwrites-the-reason-it-ended-with": (IOH, "                if (session_io.disconnection_reason() == 0)", "                if (true)"),
    "E76-quic-hook-overwrites-the-reason-it-ended-with": (QIO, "            if (reason_of(*held) == 0)", "            if (true)"),
    "E77-quic-flush-says-found": (QSV, '''        auto session = handler_type::session_handle(connection_id, stream_id);
        return session && flush_stream_session(*session);''', '''        auto session = handler_type::session_handle(connection_id, stream_id);
        return static_cast<bool>(session);'''),
    "E78-acceptor-does-not-declare-it-serves-every-peer": (ACCT, "    static constexpr bool accepts_connections = true;", "    static constexpr bool accepts_connections = false;"),
    # ---- round 5 (review 4)
    "E79-quic-a-nested-call-lets-the-held-exception-go-on": (QEP, "            if (_outermost && _owner._held) [[unlikely]] {\n                if (std::uncaught_exceptions() != 0) {",
                                                             "            if (_owner._held) [[unlikely]] {\n                if (std::uncaught_exceptions() != 0) {"),
    "E80-quic-an-unfinished-scope-keeps-the-held-exception": (QEP, '''            if (_outermost && _owner._held) [[unlikely]]
                _owner.drop_held("logged: the call it was held for ended without it");''', "            (void) 0;"),
    "E81-hook-reads-the-session-s-own-reason": (IOH, "                if (session_io.disconnection_reason() == 0)", "                if (registered.disconnection_reason() == 0)"),
    "E82-goes-on-timer-rearmed-with-no-timeout": (IO, "                        if (_timeout > 0. && !this->_async_event.is_active())",
                                                  "                        if (!this->_async_event.is_active())"),
    "E83-goes-on-timer-rearmed-over-the-handler-s-arming": (IO, "                        if (_timeout > 0. && !this->_async_event.is_active())",
                                                            "                        if (_timeout > 0.)"),
    "E84-goes-on-timer-rearmed-for-an-ended-object": (IO, "                    if (static_cast<typename _Derived::base_io_t &>(Derived).is_connected()) {",
                                                      "                    if (true) {"),
    "E85-quic-refused-open-not-remembered": (QIO, "            mark_ended({connection_id, stream_id}, ended_stream::reset);\n            ep.reset_stream(connection_id, stream_id, 1);",
                                            "            ep.reset_stream(connection_id, stream_id, 1);"),
    "E86-eos-throw-keeps-the-reason-qb-io-set": (TD, "reason != 0 && reason != reason_before) {", "reason != 0) {"),
    "E87-quic-hook-reads-the-session-s-own-reason": (QIO, "            if (reason_of(*held) == 0)", "            if (held->disconnection_reason() == 0)"),
    "E88-quic-held-exception-rethrown-during-an-unwinding": (QEP, "                if (std::uncaught_exceptions() != 0) {", "                if (false) {"),
    "E89-quic-failed-transport-close-uncontained": (QEP, '''            hold("a QUIC endpoint's on(connection_closed) for its failed transport");''', "            throw;"),
    "E90-quic-event-drain-throw-unheld": (QEP, '''                hold("a QUIC endpoint backend's drain_events()");''', "                throw;"),
    "E91-quic-credit-drain-catch-rethrows": (QEP, '''                    hold("a QUIC endpoint's credit drain");''', "                    throw;"),
    "E92-quic-last-exception-wins": (QEP, "        if (!_held) {\n            _held    = std::current_exception();", "        if (true) {\n            _held    = std::current_exception();"),
    "E93-quic-reap-uncontained": (QEP, '                hold("a QUIC endpoint\'s reap (after_dispatch_events())");\n', '                throw;\n'),
    "E94-quic-close-tail-only-on-the-normal-path": (QEP, "                    owner.end_close();", "                    if (std::uncaught_exceptions() == 0)\n                        owner.end_close();"),
    "E95-quic-dropped-data-not-given-back": (QIO, '                if (epoch_of(ep) == epoch) // the stop failed no transport: this connection is still the one (review 11, d2)\n                    give_back(ep, ev.connection_id, ev.id, ev.payload.size(), server_role);', '                static_cast<void>(epoch);'),
    "E96-quic-finished-stream-not-stopped": (QIO, '        const bool stop  = it->second == ended_stream::finished && !ev.fin;', '        const bool stop  = false;'),
    "E97-quic-refused-data-not-given-back": (QIO, '                end_then_give(reset, [&] { give(ev.connection_id, ev.id, later + ev.payload.size()); });', '                end_then_give(reset, [&] {});'),
    'E98-quic-unread-input-not-given-back': (QIO, '            if (owed && unread > 0 && !fed)\n                credit(key.connection_id, key.stream_id, unread);', '            static_cast<void>(owed && fed && unread > 0);'),
    # ---- review 5 (pilot): the read of a session a hand-over its handler ran disposed of
    'E109-quic-fed-session-input-given-back-twice': (QIO, '            if (owed && unread > 0 && !fed)', '            if (owed && unread > 0 && (fed || true))'),
    "E110-quic-read-of-a-disposed-session-gives-back-nothing": (QIO, "                    credit(ev.connection_id, ev.id, available);\n                return fed::gone;", "                return fed::gone;"),
    "E111-quic-disposed-session-stream-reset-again": (QIO, '                return false; // a hand-over reset or finished it, or the stream is no longer its own', '                ep.reset_stream(ev.connection_id, ev.id, 1);\n                return false;'),
    "E99-quic-fin-on-a-stream-with-no-half-of-ours": (QIO, "end == stream_end::delivered && halves_of(stream_id, server_role).send && !fin_already_sent(session)", "end == stream_end::delivered && !fin_already_sent(session)"),
    "E100-quic-a-half-close-forgets-a-finished-stream": (QIO, 'if (it->second == ended_stream::finished && ev.reason == qb::io::quic::stream_close_reason::stop_sending && marked_before\n', 'if (false && marked_before\n'),
    "E101-quic-finish-says-no-fin-after-delivered": (QIO, "            send_fin(ep, session, connection_id, stream_id); // its output delivered: FIN",
                                                     "            ep.send_stream_data(connection_id, stream_id, std::span<const std::byte>{}, true); // its output delivered: FIN"),
    'E102-quic-eos-told-again-inside-itself': (QIO, '                if (!in_its_eos(session) && !disposed(session)) [[likely]]', '                if (!disposed(session)) [[likely]]'),
    "E103-quic-flush-holds-no-session": (QIO, "    flush_session(Endpoint &ep, StreamSession &session, bool server_role) {", "held(session)", "std::shared_ptr<StreamSession>{}", 400),
    "E104-quic-stopped-at-the-peer-s-fin": (QIO, '        const bool stop  = it->second == ended_stream::finished && !ev.fin;', '        const bool stop  = it->second == ended_stream::finished;'),
    "E106-quic-open-opens-no-call-scope": (QIO, '        typename Endpoint::call_scope call{ep};\n        const auto                    epoch   = epoch_of(ep);\n        auto *const                   session = registerSession(connection_id, stream_id);', '        const auto epoch = epoch_of(ep);\n        auto *const session = registerSession(connection_id, stream_id);\n        struct { void finish() {} } call;'),
    "E107-serves-every-peer-by-a-member-s-name": (IO, "concept serves_every_peer = resets_input_per_read<T> || requires { requires T::accepts_connections; };",
                                                  "concept serves_every_peer = resets_input_per_read<T> || requires(T &t) { t.getAccepted(); };"),
    "E108-tls-acceptor-does-not-declare-it-serves-every-peer": ("qb/src/qb/io/transport/saccept.h", "    static constexpr bool accepts_connections = true;\n", ""),
    "E105-http3-drain-opens-no-call-scope": ("qbm/http/src/qbm/http/3/protocol/connection.h", "        typename detail::owner_call_scope<Owner>::type call{_owner};", "        detail::no_owner_call_scope call{_owner};"),
    # ---- round 6 (review 5)
    "E112-quic-forget-gives-back-nothing": (QIO, "            _sessions.erase(at);\n            give_back(ep, ev.connection_id, ev.id, unread, server_role);",
                                            "            _sessions.erase(at);\n            static_cast<void>(unread);"),
    "E113-quic-forget-gives-back-a-disposed-session-s-input": (QIO, "                else if (!disposed(*at->second))\n                    unread", "                else if (true)\n                    unread"),
    "E114-quic-forget-gives-back-a-fed-session-s-input": (QIO, "                if (auto *const read = feeding(*at->second))", "                if (auto *const read = static_cast<feed_frame *>(nullptr))"),
    "E115-quic-read-of-a-forgotten-session-gives-back-only-what-it-consumed": (QIO, "            if (forgotten) [[unlikely]] {", "            if (static_cast<void>(forgotten), false) [[unlikely]] {"),
    "E116-quic-flush-says-a-forgotten-session-goes-on": (QIO, "hand_over(ep, session, server_role) == stream_end::open && stream_goes_on(session, keep_alive);", "hand_over(ep, session, server_role) == stream_end::open;"),
    "E150-quic-flush-ends-a-session-the-application-took-out": (QIO, "hand_over(ep, session, server_role) == stream_end::open && stream_goes_on(session, keep_alive);", "hand_over(ep, session, server_role) == stream_end::open && held(session) != nullptr;"),
    'E151-quic-finish-does-not-fin-a-session-the-application-took-out': (QIO, '            && stream_goes_on(session, keep_alive) && epoch_of(ep) == epoch) {\n            try {\n                send_fin(', '            && held(session) && epoch_of(ep) == epoch) {\n            try {\n                send_fin('),
    'E117-quic-finish-fins-a-forgotten-session': (QIO, '            && stream_goes_on(session, keep_alive) && epoch_of(ep) == epoch) {\n            try {\n                send_fin(', '            && true && epoch_of(ep) == epoch) {\n            try {\n                send_fin('),
    'E118-quic-feed-drops-an-ended-stream-uncredited': (QIO, '            // (review 5, d1: feed_stream_data() dropped it uncredited). The facades drop it before this.\n            if (!ev.payload.empty())\n                credit(ev.connection_id, ev.id, ev.payload.size());\n            return fed::dropped;', '            // (review 5, d1: feed_stream_data() dropped it uncredited). The facades drop it before this.\n            return fed::dropped;'),
    "E119-quic-registration-opens-no-call-scope": (QIO, "            typename Derived::call_scope call{static_cast<Derived &>(*this)};",
                                                   "            struct { void finish() {} } call;"),
    "E120-quic-outer-finish-sends-a-second-fin": (QIO, "ours && !frame.fin_sent && !fin_already_sent(session)", "ours && !fin_already_sent(session)"),
    "E121-quic-finish-not-told-of-its-own-fin": (QIO, "            send_fin(ep, session, connection_id, stream_id); // counted before it is sent",
                                                 "            ep.send_stream_data(connection_id, stream_id, std::span<const std::byte>{}, true); // counted before it is sent"),
    "E122-quic-end-marks-a-forgotten-session-s-stream": (QIO, "            if (tracks_stream() ? !stream_gone(session) : registered)\n                mark_ended(key, how);", "            mark_ended(key, how);"),
    'E123-quic-end-gives-back-a-forgotten-session-s-input': (QIO, '            if (owed && unread > 0 && !fed)', '            if ((owed || true) && unread > 0 && !fed)'),
    "E124-quic-give-back-reads-the-sending-half": (QIO, "        if (bytes > 0 && halves_of(stream_id, server_role).read)", "        if (bytes > 0 && halves_of(stream_id, server_role).send)"),
    "E125-quic-refused-open-remembered-as-finished": (QIO, "            mark_ended({connection_id, stream_id}, ended_stream::reset);\n            ep.reset_stream(connection_id, stream_id, 1);",
                                                      "            mark_ended({connection_id, stream_id}, ended_stream::finished);\n            ep.reset_stream(connection_id, stream_id, 1);"),
    "E126-quic-refused-admission-remembered-as-finished": (QIO, "            mark_ended({ev.connection_id, ev.id}, ended_stream::reset);\n            return fed::refused;",
                                                           "            mark_ended({ev.connection_id, ev.id}, ended_stream::finished);\n            return fed::refused;"),
    "E127-quic-read-bound-remembered-as-finished": (QIO, '                end_session(*session, ended_stream::reset, gather);\n                return fed::refused;', '                end_session(*session, ended_stream::finished, gather);\n                return fed::refused;'),
    "E128-quic-connector-role-forced-to-client": (QCL, "    as_endpoint() noexcept {", "this->server_role()", "false", 9000),
    "E129-quic-finish-opens-no-call-scope": (QIO, "    finish_session(Endpoint &ep, StreamSession &session, bool server_role) {\n        typename Endpoint::call_scope call{ep};",
                                             "    finish_session(Endpoint &ep, StreamSession &session, bool server_role) {\n        struct { void finish() {} } call;"),
    'E130-quic-finish-holds-no-session': (QIO, '    finish_session(Endpoint &ep, StreamSession &session, bool server_role) {', 'held(session);', 'std::shared_ptr<StreamSession>{};', 520),
    # the scope of each public call of the endpoint (m7): a struct stands for it, its finish() a no-op
    "E131-quic-poll-opens-no-scope": (QEP, "    poll() {\n        call_scope call{*this};", "    poll() {\n        struct { void finish() {} } call;"),
    "E132-quic-send-opens-no-scope": (QEP, '    send_stream_data(std::uint64_t connection_id, std::uint64_t stream_id, std::span<const std::byte> data, bool fin = false) {', 'call_scope call{*this};', 'struct { void finish() {} } call;', 400),
    "E133-quic-credit-opens-no-scope": (QEP, '    extend_stream_credit(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t bytes) {', 'call_scope call{*this};', 'struct { void finish() {} } call;', 900),
    "E134-quic-reset-opens-no-scope": (QEP, '    reset_stream(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t application_error_code) {', 'call_scope call{*this};', 'struct { void finish() {} } call;', 400),
    "E135-quic-stop-opens-no-scope": (QEP, '    stop_stream(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t application_error_code) {', 'call_scope call{*this};', 'struct { void finish() {} } call;', 400),
    "E136-quic-datagram-opens-no-scope": (QEP, '    send_datagram(std::uint64_t connection_id, std::span<const std::byte> data) {', 'call_scope call{*this};', 'struct { void finish() {} } call;', 400),
    "E137-quic-close-connection-opens-no-scope": (QEP, '    close_connection(std::uint64_t connection_id, std::uint64_t application_error_code = 0, std::string_view reason = {}) {', 'call_scope call{*this};', 'struct { void finish() {} } call;', 500),
    "E138-quic-close-opens-no-scope": (QEP, "    close(std::uint64_t application_error_code = 0, std::string_view reason = {}) {\n        call_scope call{*this};",
                                       "    close(std::uint64_t application_error_code = 0, std::string_view reason = {}) {\n        struct { void finish() {} } call;"),
    "E139-quic-io-opens-no-scope": (QEP, "        call_scope call{*this}; // the listener contains what goes on from here (listener::on)",
                                    "        struct { void finish() {} } call; // the listener contains what goes on from here (listener::on)"),
    "E140-quic-timer-opens-no-scope": (QEP, "    on(qb::io::async::event::timer &) {", "call_scope call{*this};", "call_scope call{*this}; call.finish();", 300),
    "E141-quic-listen-opens-no-scope": (QEP, '        call_scope call{*this};\n        bool       started = false;\n        try {\n            restart_after_close(); // a native backend whose creation throws: what the take-out kept is told all the same\n            started = start_listening(bind_uri, cert_file, key_file, alpn_protocols);\n', '        struct { void finish() {} } call;\n        bool       started = false;\n        try {\n            restart_after_close(); // a native backend whose creation throws: what the take-out kept is told all the same\n            started = start_listening(bind_uri, cert_file, key_file, alpn_protocols);\n'),
    "E142-quic-connect-opens-no-scope": (QEP, "        // The call's own scope, first (review 14, m-A): its first flush may fail the transport too.\n        call_scope call{*this};\n", "        // The call's own scope, first (review 14, m-A): its first flush may fail the transport too.\n        struct { void finish() {} } call;\n"),
    "E143-quic-derived-drain-opens-no-scope": (QEP, "        // endpoint is open under it (Huly QB-1283).\n        call_scope call{*this};",
                                               "        // endpoint is open under it (Huly QB-1283).\n        struct { void finish() {} } call;"),
    "E144-quic-derived-transport-failure-opens-no-scope": (QEP, '        call_scope call{*this};\n        if (closes_pending()) [[unlikely]] {\n', '        struct { void finish() {} } call;\n        if (closes_pending()) [[unlikely]] {\n'),
    # ---- the native backend (the system test): nothing given back
    "E145-quic-nothing-given-back": (QIO, "        if (bytes > 0 && halves_of(stream_id, server_role).read)\n            ep.extend_stream_credit(connection_id, stream_id, bytes);",
                                     "        static_cast<void>(ep);\n        static_cast<void>(connection_id);\n        static_cast<void>(stream_id);\n        static_cast<void>(bytes);\n        static_cast<void>(server_role);"),
    # ---- qbm-http (review 5, m5 / m6)
    "E152-http3-owner-scope-falls-back-to-none": ("qbm/http/src/qbm/http/3/protocol/connection.h", "requires requires { typename Owner::call_scope; }\nstruct owner_call_scope<Owner> {",
                                                  "requires requires { typename Owner::call_scope_that_is_not; }\nstruct owner_call_scope<Owner> {"),
    "E146-http3-client-closes-a-failed-transport-twice": (H3C, '''    qb::http::detail::contained("HTTP/3", [&] { qb::io::async::quic::endpoint::close(0, reason); }, "close of a failed transport");''',
                                                          '''    for (int tries = 0; tries < 2; ++tries) {
        try {
            qb::io::async::quic::endpoint::close(0, reason);
            return;
        } catch (...) {
        }
    }'''),
    "E147-http3-drain-deadline-close-uncontained": (H3S, '''            contained_step("drain deadline's close",
                           [this, connection_id] { close_http3_connection(connection_id, NGHTTP3_H3_NO_ERROR, "HTTP/3 drain deadline"); });''',
                                                    '''            close_http3_connection(connection_id, NGHTTP3_H3_NO_ERROR, "HTTP/3 drain deadline");'''),
    "E148-http3-final-goaway-uncontained": (H3S, '''            contained_step("final GOAWAY", [this, connection_id] { send_final_goaway(connection_id); });''',
                                            '''            send_final_goaway(connection_id);'''),
    "E149-http3-streamed-abort-uncontained": (H3S, '''            contained_step("streamed response's abort", [this] { _server->abandon_streamed_response(_connection_id, _stream_id); });''',
                                              '''            _server->abandon_streamed_response(_connection_id, _stream_id);'''),
    # ---- the JSON protocols back to the handler inside the try
    "E23-json-handler-in-the-try": (JS, JSON_NEW, JSON_OLD),
    "E24-msgpack-handler-in-the-try": (JS, PACKED_NEW, PACKED_OLD),
    # ---- noexcept back
    "E25-with-timeout-noexcept": (IO, "    on(event::timer &event) {\n        const ev_tstamp after", "    on(event::timer &event) noexcept {\n        const ev_tstamp after"),
    "E26-text-noexcept": (TX, "    onMessage(std::size_t size) final {\n        const auto &buffer = this->_io.in();",
                          "    onMessage(std::size_t size) noexcept final {\n        const auto &buffer = this->_io.in();"),
    "E27-binary-noexcept": (TX, "    onMessage(std::size_t size) final {\n        this->_io.on(message{size, this->_io.in().cbegin()});",
                            "    onMessage(std::size_t size) noexcept final {\n        this->_io.on(message{size, this->_io.in().cbegin()});"),
    "E28-netstring-noexcept": (NS, "    onMessage(std::size_t size) final {", "    onMessage(std::size_t size) noexcept final {"),
    "E29-varint-noexcept": (VI, "    onMessage(std::size_t size) final {", "    onMessage(std::size_t size) noexcept final {"),
    "E30-handshake-noexcept": (HS, "    onMessage(std::size_t /*size*/) final {", "    onMessage(std::size_t /*size*/) noexcept final {"),
    "E31-interface-noexcept": (PR, '''     *       in an inconsistent state if an error occurs.
     */
    virtual void onMessage(std::size_t size) = 0;''', '''     *       in an inconsistent state if an error occurs.
     */
    virtual void onMessage(std::size_t size) noexcept = 0;'''),
    'E281-quic-refused-listen-leaves-its-port-bound': (QEP, '            _socket.close(); // a start that threw leaves nothing bound: the next listen() binds again (Huly QB-1283)\n', ''),
    'E282-quic-server-listener-close-ends-the-batch': (QEP, '                if (!_server_role) {\n                    _connected_peers.clear();\n                    ++_transport_epoch;', '                ++_transport_epoch;\n                if (!_server_role) {\n                    _connected_peers.clear();\n                    (void)0;'),
    'E283-quic-server-listener-close-clears-connection-0-only': (QSV, '        if (ev.connection_id == 0)\n            handler_type::clearSessions();\n        else\n            handler_type::clearSessions(ev.connection_id);', '        handler_type::clearSessions(ev.connection_id);'),
    'E284-quic-data-after-the-listener-close-dispatched': (QEP, '        if (_state == state::closed && event.type != qb::io::quic::backend_event::kind::connection_closed) [[unlikely]]\n            return;\n', ''),
    'E285-quic-connection-close-reopens-the-closed-listener': (QEP, '                if (_state == state::closed) { // a server whose listener closed stays closed (review 12, M1)\n', '                if (false) { // a server whose listener closed stays closed (review 12, M1)\n'),
    'E286-quic-admission-marks-after-its-hook-ended-the-transport': (QIO, '            if (!same()) [[unlikely]]\n                return fed::gone; // its hook ended the transport the read began on (review 12, m1)\n            mark_ended({ev.connection_id, ev.id}, ended_stream::reset);', '            mark_ended({ev.connection_id, ev.id}, ended_stream::reset);'),
    'E287-quic-endpoint-told-the-data-of-an-ended-transport': (QIO, '        if (!same()) [[unlikely]]\n            return false;\n', ''),
    'E288-quic-open-refused-after-its-hook-ended-the-transport': (QIO, '        if (!session && epoch_of(ep) == epoch) [[unlikely]] {', '        if (!session && (epoch_of(ep) == epoch || true)) [[unlikely]] {'),
    'E289-quic-registration-credits-after-its-hook-ended-the-transport': (QIO, "            if (epoch_of(static_cast<Derived &>(*this)) == epoch) // its hook ended no transport: still this connection's (review 12, m2)", "            if (epoch_of(static_cast<Derived &>(*this)) == epoch || true) // its hook ended no transport: still this connection's (review 12, m2)"),
    'E290-quic-hand-over-credits-after-the-transport-ended': (QIO, '        const auto give  = [&ep, server_role, epoch](std::uint64_t cid, std::uint64_t sid, std::uint64_t bytes) {\n            if (epoch_of(ep) == epoch)\n                give_back(ep, cid, sid, bytes, server_role);\n        };\n        try {', '        const auto give  = [&ep, server_role, epoch](std::uint64_t cid, std::uint64_t sid, std::uint64_t bytes) {\n            if (true)\n                give_back(ep, cid, sid, bytes, server_role);\n        };\n        try {'),
    'E291-quic-refused-send-settles-after-its-dispose-ended-the-transport': (QIO, "            if (epoch_of(ep) != epoch) [[unlikely]]\n                return; // its dispose's handler ended the transport: the stream was the old connection's\n", ''),
    'E292-quic-facade-work-after-a-drain-never-called': (QSV, '        handler_type::settle_taken_out_streams(as_endpoint(), this->server_role());\n        settled();', '        handler_type::settle_taken_out_streams(as_endpoint(), this->server_role());'),
    'E293-quic-replaced-backend-clears-nothing': (QCL, '    backend_replaced() noexcept final {\n        handler_type::clearSessions();\n    }', '    backend_replaced() noexcept final {}'),
    'E294-quic-replaced-backend-keeps-the-epoch': ('qb/src/qb/io/async/quic/endpoint.h', "        ++_transport_epoch;\n        _packet_drain_failures = 0;     // a new backend's first failure is a first (review 19, 3)\n", "        _packet_drain_failures = 0;     // a new backend's first failure is a first (review 19, 3)\n"),
    'E296-quic-own-backend-kept-after-its-start-threw': (QEP, '                _backend.reset(); // nor a backend it may have started: the next connect() makes a fresh one (review 12, m3)', '                static_cast<void>(0);'),
    'E297-quic-refused-server-start-leaves-server-state': ('qb/src/qb/io/quic.cpp', '        auto wire_alpn = make_wire_alpn(alpn_protocols);\n        validate_server_tls_config(tls);', '        _server_parent = true;\n        auto wire_alpn = make_wire_alpn(alpn_protocols);\n        validate_server_tls_config(tls);'),
    'E298-quic-ended-read-consumed-given-before-the-reset': (QIO, '                later += consumed; // the facade resets the stream, then gives back what came with what it held', '                credit(ev.connection_id, ev.id, consumed);'),
    'E299-quic-handed-over-read-consumed-given-before-the-reset': (QIO, '            if (goes_on && (!ok || reason_of(*session) != 0))\n                later += consumed;', '            if (false)\n                later += consumed;'),
    'E300-quic-a-throwing-end-loses-what-the-stream-owed': (QIO, "            end();\n        } catch (...) {\n            try {\n                give();\n            } catch (...) {\n                // the end's exception goes on\n            }\n            throw;", '            end();\n        } catch (...) {\n            throw;'),
    'E301-quic-stream-started-told-after-its-hook-ended-the-transport': (QCL, "        if (this->transport_epoch() != epoch) [[unlikely]]\n            return; // its creation hook ended the transport: the event is the old connection's (Huly QB-1283, review 12, m1)\n", "        if (false && this->transport_epoch() != epoch) [[unlikely]]\n            return; // its creation hook ended the transport: the event is the old connection's (Huly QB-1283, review 12, m1)\n"),
    'E302-quic-server-stream-started-told-after-its-hook-ended-the-transport': (QSV, "        if (this->transport_epoch() != epoch) [[unlikely]]\n            return; // its creation hook ended the transport: the event is the old connection's (Huly QB-1283, review 12, m1)\n", "        if (false && this->transport_epoch() != epoch) [[unlikely]]\n            return; // its creation hook ended the transport: the event is the old connection's (Huly QB-1283, review 12, m1)\n"),
    'E303-quic-native-packet-built-before-the-write-is-recorded': ('qb/src/qb/io/quic.cpp', "            // What the write took, recorded first -- nothing here allocates --, then the packet: an allocation that fails\n            // building it loses the packet, whose frames ngtcp2's loss recovery sends again.\n            if (datagram && datagram_accepted) {\n                entry.ledger = nullptr; // in flight: its entry stays\n                ++_stats.datagrams_sent;\n                _pending_datagrams.pop_front();\n            } else if (datalen >= 0 && !_pending_streams.empty()) {\n                auto      &item      = _pending_streams.front();\n                const auto remaining = item.data.size() - item.sent_offset;\n                const auto consumed  = std::min<std::size_t>(remaining, static_cast<std::size_t>(datalen));\n                item.sent_offset += consumed;\n                if (item.sent_offset == item.data.size()) { // only a chunk that fits a packet ends: its place was made\n                    _inflight_streams.back() = std::move(item);\n                    place.streams            = nullptr;\n                    _pending_streams.pop_front();\n                }\n            }\n            ngtcp2_conn_update_pkt_tx_time(_conn, now);\n\n            packet pkt;\n            fill_packet_path(pkt, ps);\n            pkt.payload.assign(reinterpret_cast<std::byte *>(buf.data()), reinterpret_cast<std::byte *>(buf.data() + written));\n            _packets.push_back(std::move(pkt));\n            ++_stats.packets_sent;\n            _stats.bytes_sent += static_cast<std::uint64_t>(written);\n", "            packet pkt;\n            fill_packet_path(pkt, ps);\n            pkt.payload.assign(reinterpret_cast<std::byte *>(buf.data()), reinterpret_cast<std::byte *>(buf.data() + written));\n            _packets.push_back(std::move(pkt));\n            ++_stats.packets_sent;\n            _stats.bytes_sent += static_cast<std::uint64_t>(written);\n            // What the write took, recorded first -- nothing here allocates --, then the packet: an allocation that fails\n            // building it loses the packet, whose frames ngtcp2's loss recovery sends again.\n            if (datagram && datagram_accepted) {\n                entry.ledger = nullptr; // in flight: its entry stays\n                ++_stats.datagrams_sent;\n                _pending_datagrams.pop_front();\n            } else if (datalen >= 0 && !_pending_streams.empty()) {\n                auto      &item      = _pending_streams.front();\n                const auto remaining = item.data.size() - item.sent_offset;\n                const auto consumed  = std::min<std::size_t>(remaining, static_cast<std::size_t>(datalen));\n                item.sent_offset += consumed;\n                if (item.sent_offset == item.data.size()) { // only a chunk that fits a packet ends: its place was made\n                    _inflight_streams.back() = std::move(item);\n                    place.streams            = nullptr;\n                    _pending_streams.pop_front();\n                }\n            }\n            ngtcp2_conn_update_pkt_tx_time(_conn, now);\n"),
    'E304-quic-start-keeps-no-close-of-its-connections': (QEP, '            if (!server)\n                return;', '            if (true)\n                return;'),
    'E305-quic-server-replaced-backend-clears-nothing': (QSV, '    backend_replaced() noexcept final {\n        handler_type::clearSessions();\n    }', '    backend_replaced() noexcept final {}'),
    'E306-quic-restart-binds-over-the-closed-socket': (QEP, '        take_out_previous_generation();\n        release_closed_transport();\n        replaced_backend();\n', '        take_out_previous_generation();\n        replaced_backend();\n'),
    'E307-quic-connector-settled-never-called': (QCL, '        handler_type::settle_taken_out_streams(as_endpoint(), this->server_role());\n        settled();', '        handler_type::settle_taken_out_streams(as_endpoint(), this->server_role());'),
    'E308-quic-own-finish-fins-after-the-transport-moved': (QIO, '            && stream_goes_on(session, keep_alive) && epoch_of(ep) == epoch) {', '            && stream_goes_on(session, keep_alive)) {'),
    'E309-quic-hand-over-sends-after-the-transport-moved': (QIO, '                    if (epoch_of(ep) == epoch)\n                        ep.send_stream_data(cid, sid, data, fin);', '                    if (true)\n                        ep.send_stream_data(cid, sid, data, fin);'),
    'E310-quic-endpoint-told-the-data-a-hand-over-moved': (QIO, '(hand_over(ep, *session, server_role) == stream_end::open && same());', '(hand_over(ep, *session, server_role) == stream_end::open);'),
    'E311-quic-endpoint-told-a-stream-close-of-a-moved-transport': (QCL, "        if (this->transport_epoch() != epoch) [[unlikely]]\n            return; // a stop or a reset under it ended the transport: the event is the old connection's (review 13, m1)\n", "        if (false && this->transport_epoch() != epoch) [[unlikely]]\n            return; // a stop or a reset under it ended the transport: the event is the old connection's (review 13, m1)\n"),
    'E312-quic-start-taken-under-the-endpoints-close': (QEP, '        if (_closing_depth > 0) [[unlikely]]\n            return false; // from a handler its own close() tells: connect once that close returned (Huly QB-1283, review 13, m2)\n', ''),
    'E313-quic-close-of-a-never-connected-told': (QEP, '                    if (!told_connected) [[unlikely]]\n                        return; // nor told the close of a connection it was never told connected (review 13, d3)\n', '                    if (false && !told_connected) [[unlikely]]\n                        return; // nor told the close of a connection it was never told connected (review 13, d3)\n'),
    'E314-quic-start-tells-its-closes-under-the-handler': (QEP, '        if (_draining_events || _drain_depth > 0) {\n            _drain_events_again = true;', '        if (_draining_events || _drain_depth > 0) {\n            tell_pending_closes();'),
    'E315-quic-start-takes-nothing-from-the-batch': (QEP, '        if (_draining_events)\n            for (auto i = _batch_at + 1; i < _batch.size(); ++i)\n                take(_batch[i]);\n', '        if (false)\n            for (auto i = _batch_at + 1; i < _batch.size(); ++i)\n                take(_batch[i]);\n'),
    'E316-quic-start-leaves-what-the-backend-held': (QEP, '        if (_backend)\n            held = _backend->drain_events();', '        if (false)\n            held = _backend->drain_events();'),
    'E317-quic-start-moves-no-epoch': (QEP, '        take_out_previous_generation();\n        release_closed_transport();\n        replaced_backend();\n', '        take_out_previous_generation();\n        release_closed_transport();\n'),
    'E318-quic-close-forgets-the-connected-peers': ('qb/src/qb/io/async/quic/endpoint.h', '        _open              = false;\n        --_closing_depth;', '        _open              = false;\n        _connected_peers.clear();\n        --_closing_depth;'),
    'E319-quic-client-close-leaves-its-batch-told': (QEP, '        if (_state == state::closed && event.type != qb::io::quic::backend_event::kind::connection_closed) [[unlikely]]', '        if (_server_role && _state == state::closed && event.type != qb::io::quic::backend_event::kind::connection_closed) [[unlikely]]'),
    'E320-quic-drain-tells-no-kept-close': (QEP, '                    tell_pending_closes();\n', ''),
    'E321-quic-start-makes-no-close-for-an-unreported-connection': (QEP, '            if (kept[i])\n                continue;', '            if (true)\n                continue;'),
    'E322-quic-start-tells-nothing-at-the-top-level': (QEP, '        drain_backend_events();\n    }\n\n    /// The closes left to tell, told in order and in place', '    }\n\n    /// The closes left to tell, told in order and in place'),
    'E324-quic-native-datagram-drain-thrown-as-refusal': ('qb/src/qb/io/quic.cpp', '        try {\n            drain_transport();\n        } catch (...) {\n            // The DATAGRAM is taken: what its drain throws is not the send\'s refusal -- thrown on, the program read a\n            // DATAGRAM that went out as refused. The attempt stays due, as a stream send\'s (review 10).\n            _transport_pending = _started && !_closing;\n            log_send_drain_failure("DATAGRAM");\n        }\n', '        drain_transport();\n'),
    'E325-quic-endpoint-datagram-drain-thrown-as-refusal': (QEP, '        // refusal (Huly QB-1283, review 13, m4).\n        drain_backend();\n', '        // refusal (Huly QB-1283, review 13, m4).\n        drain_backend_packets();\n        drain_backend_events();\n'),
    'E326-quic-start-keeps-the-close-of-a-never-connected': (QEP, '            if (at == _connected_peers.end() || *at != event.connection_id)\n                return; // never told connected (review 13, d3)', '            if (at == _connected_peers.end() || *at != event.connection_id) {\n                _pending_closes.push_back(pending_close{std::move(event), false});\n                return;\n            }'),
    'E327-quic-reap-skipped-without-a-backend': (QEP, '            try { // also after a drain whose backend a start that threw dropped', '            if (_backend) try { // also after a drain whose backend a start that threw dropped'),
    'E328-quic-timeout-failure-skips-the-drains': (QEP, '        try {\n            _backend->on_timeout(std::chrono::steady_clock::now());\n        } catch (...) {\n            // Its own failure -- an allocation building a packet --: held, and the drains below still run and re-arm the\n            // timer; unwound from here, nothing was written until a datagram came (Huly QB-1283, review 13, d5).\n            hold("a QUIC endpoint backend\'s on_timeout()");\n        }\n', '        _backend->on_timeout(std::chrono::steady_clock::now());\n'),
    'E329-quic-datagram-failure-skips-the-drains': (QEP, '                try {\n                    _backend->on_udp_datagram(\n                        {remote, _local_endpoint, std::span<const std::byte>(buffer.data(), static_cast<std::size_t>(ret))});\n                } catch (...) {\n                    // Its own failure -- an allocation building the packet it answers with --: held, and the drains below\n                    // still run, the timer re-armed (Huly QB-1283, review 13, d5).\n                    hold("a QUIC endpoint backend\'s on_udp_datagram()");\n                    break;\n                }\n', '                _backend->on_udp_datagram(\n                    {remote, _local_endpoint, std::span<const std::byte>(buffer.data(), static_cast<std::size_t>(ret))});\n'),
    'E330-quic-start-tells-its-kept-closes-before-it-starts': (QEP, '        call_scope call{*this};\n        bool       started = false;\n        try {\n            restart_after_close(); // a native backend whose creation throws: what the take-out kept is told all the same\n            started = start_listening(bind_uri, cert_file, key_file, alpn_protocols);\n', '        restart_after_close();\n        if (closes_pending()) {\n            call_scope told{*this};\n            drain_backend_events();\n            told.finish();\n        }\n        call_scope call{*this};\n        bool       started = false;\n        try {\n            started = start_listening(bind_uri, cert_file, key_file, alpn_protocols);\n'),
    'E331-quic-own-close-dropped-by-a-start-that-did-not-start': (QEP, '                if (!std::exchange(own, true))\n                    _pending_closes.insert(', '                if (false && !std::exchange(own, true))\n                    _pending_closes.insert('),
    'E332-quic-take-out-keeps-a-close-reported-twice': (QEP, '            if (kept[peer])\n                return; // its close reported twice: told once\n', ''),
    'E333-quic-take-out-takes-the-held-before-the-batch': (QEP, '        if (_draining_events)\n            for (auto i = _batch_at + 1; i < _batch.size(); ++i)\n                take(_batch[i]);\n        for (auto &event : held)\n            take(event);\n', '        for (auto &event : held)\n            take(event);\n        if (_draining_events)\n            for (auto i = _batch_at + 1; i < _batch.size(); ++i)\n                take(_batch[i]);\n'),
    'E334-quic-native-datagram-counted-before-queued': ('qb/src/qb/io/quic.cpp', "        // Counted once queued, as a stream's chunk: a queue that cannot take it (an allocation) throws with nothing taken\n        // -- the send's refusal --, and counted before, its bytes and its frame were never given back (Huly QB-1283,\n        // review 13, m4: found by the DATAGRAM half of the allocation sweep).\n        _pending_datagrams.push_back(std::move(item));\n        ++_next_datagram_id;\n        _queued_datagram_bytes += size;\n        ++_queued_datagram_frames;\n", '        ++_next_datagram_id;\n        _queued_datagram_bytes += size;\n        ++_queued_datagram_frames;\n        _pending_datagrams.push_back(std::move(item));\n'),
    'E335-quic-drain-passes-not-again-after-its-hooks': (QEP, '            if (!closes_pending())\n                break;\n', '            break;\n'),
    'E336-quic-made-close-ignores-the-listeners': (QEP, '            made.connection_reason = reason;\n            made.error_code        = code;', '            made.connection_reason = qb::io::quic::disconnect_reason::application_close;\n            made.error_code        = 0;'),
    'E337-quic-release-drops-what-the-close-left-unsent': ('qb/src/qb/io/async/quic/endpoint.h', '            _timer_event->stop();\n        write_what_the_close_left();\n        if (_socket.is_open())\n            _socket.close();\n        _socket_close_told = false;\n    }\n', '            _timer_event->stop();\n        if (_socket.is_open())\n            _socket.close();\n        _socket_close_told = false;\n    }\n'),
    'E340-quic-close-drops-what-it-left-behind-the-budget': ('qb/src/qb/io/async/quic/endpoint.h', '        write_what_the_close_left();\n        if (_socket.is_open())\n            _socket.close();\n        _socket_close_told = false;\n        _state             = state::closed;', '        if (_socket.is_open())\n            _socket.close();\n        _socket_close_told = false;\n        _state             = state::closed;'),
    'E338-quic-failed-transport-tells-its-close-before-the-kept': (QEP, '        if (closes_pending()) [[unlikely]] {\n            // Closes of the generation before wait to be told', '        if (false) {\n            // Closes of the generation before wait to be told'),
    'E339-quic-replacement-after-a-close-takes-nothing-out': (QEP, '        if (_state == state::closed) {\n            try {\n                take_out_previous_generation();', '        if (false) {\n            try {\n                take_out_previous_generation();'),
    'E341-quic-connect-supersedes-no-own-close': (QEP, '        supersede_own_closes(); // the backend started (review 15, 1 and detail 6)\n        _state            = state::connecting;', '        _state            = state::connecting;'),
    'E342-quic-listen-supersedes-no-own-close': (QEP, '        supersede_own_closes(); // the backend started (review 15, 1 and detail 6)\n        _state            = state::listening;', '        _state            = state::listening;'),
    'E343-quic-final-write-stops-at-a-peers-refusal': (QEP, '                if (qb::io::socket::not_send_error(error) || (!_server_role && !a_datagrams_own_send_error(error)))\n', '                if (true)\n'),
    'E344-quic-drain-under-a-drains-hook-tells-the-kept': (QEP, '                    if (_drain_depth > 1) {\n                        left_to_outer = true;', '                    if (false) {\n                        left_to_outer = true;'),
    'E345-quic-take-out-tells-its-own-close-before-an-older-generations': (QEP, "        const auto first  = static_cast<std::ptrdiff_t>(_pending_closes.size()); // where this take-out's begin\n", "        const auto first  = untold; // where this take-out's begin\n"),
    'E346-quic-start-tell-refuses-a-start-from-its-handlers': (QEP, '        drain_backend_events();\n    }\n\n    /// The closes left to tell, told in order and in place', '        ++_closing_depth;\n        drain_backend_events();\n        --_closing_depth;\n    }\n\n    /// The closes left to tell, told in order and in place'),
    'E347-quic-throwing-packet-drain-arms-no-timer': (QEP, '                if (failed && owner._socket.is_open()) {', '                if (false && failed && owner._socket.is_open()) {'),
    'E348-quic-close-closes-a-backend-no-start-returned-on': (QEP, '            if (_backend && !_transport_failed && _backend_started) {', '            if (_backend && !_transport_failed) {'),
    'E349-quic-read-error-lost-when-the-packet-drain-throws': (QEP, "        drain_backend(); // what its packet drain throws is held: the read's own failure below still runs (review 16, 8)\n", '        drain_backend_packets();\n        drain_backend_events();\n'),
    'E350-quic-read-buffer-of-ipv4s-largest-payload': (QEP, '            std::array<std::byte, largest_udp_payload> buffer;\n', '            std::array<std::byte, qb::io::udp::socket::MaxDatagramSize> buffer;\n'),
    'E351-quic-client-read-error-fails-before-the-drains': (QEP, '                    read_error = qb::io::socket::get_last_errno();\n                    break;\n', '                    fail_transport(static_cast<std::uint64_t>(qb::io::socket::get_last_errno()), "QUIC UDP read failed");\n                    return;\n'),
    'E352-quic-packet-drain-failure-skips-the-event-drain': (QEP, '            hold("a QUIC endpoint\'s packet drain");\n            packets_drained = false;\n        }\n        drain_backend_events();\n', '            throw;\n        }\n        drain_backend_events();\n'),
    'E353-quic-close-connection-on-a-backend-no-start-returned-on': (QEP, '        if (!_backend || !_backend_started)\n            return;\n        call_scope call{*this};\n        try {\n', '        if (!_backend)\n            return;\n        call_scope call{*this};\n        try {\n'),
    'E354-quic-queued-datagrams-wait-after-a-packet-drain-failed': (QEP, '                        const bool write = datagrams || (first_failure && owed);\n', '                        const bool write = (false && datagrams) || (first_failure && owed);\n'),
    'E355-quic-failed-drain-leaves-what-the-backend-wants-to-write': (QEP, '                    const bool owed      = owner._credit_packets_pending || owner._backend->wants_write();\n', '                    const bool owed      = owner._credit_packets_pending || (false && owner._backend->wants_write());\n'),
    'E356-quic-lasting-drain-failure-spins-on-the-writable-event': (QEP, '                        else if (!write && !first_failure && (owner._io_event->events & EV_WRITE))\n', '                        else if (false && !write && !first_failure && (owner._io_event->events & EV_WRITE))\n'),
    'E357-quic-close-leaves-what-a-failed-drain-left-in-the-backend': (QEP, '                if (!drain_backend() && _backend && _backend_started) {\n', '                if (!drain_backend() && _backend && _backend_started && false) {\n'),
    'E358-quic-close-unwinds-past-its-drains-when-the-backend-close-throws': (QEP, '                    hold("a QUIC endpoint backend\'s close()");\n', '                    throw;\n'),
    'E359-quic-send-before-any-start-reaches-the-backend': (QEP, '    send_stream_data(std::uint64_t connection_id, std::uint64_t stream_id, std::span<const std::byte> data, bool fin = false) {\n        if (!_backend || !_backend_started) [[unlikely]]\n', '    send_stream_data(std::uint64_t connection_id, std::uint64_t stream_id, std::span<const std::byte> data, bool fin = false) {\n        if (!_backend) [[unlikely]]\n'),
    'E360-quic-datagram-before-any-start-reaches-the-backend': (QEP, '    send_datagram(std::uint64_t connection_id, std::span<const std::byte> data) {\n        if (!_backend || !_backend_started) [[unlikely]]\n', '    send_datagram(std::uint64_t connection_id, std::span<const std::byte> data) {\n        if (!_backend) [[unlikely]]\n'),
    'E361-quic-reset-before-any-start-reaches-the-backend': (QEP, '    reset_stream(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t application_error_code) {\n        if (!_backend || !_backend_started) [[unlikely]]\n', '    reset_stream(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t application_error_code) {\n        if (!_backend) [[unlikely]]\n'),
    'E362-quic-stop-before-any-start-reaches-the-backend': (QEP, '    stop_stream(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t application_error_code) {\n        if (!_backend || !_backend_started) [[unlikely]]\n', '    stop_stream(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t application_error_code) {\n        if (!_backend) [[unlikely]]\n'),
    'E363-quic-credit-before-any-start-reaches-the-backend': (QEP, '        if (!_backend || !_backend_started || bytes == 0)\n', '        if (!_backend || bytes == 0)\n'),
    'E364-quic-stream-opened-before-any-start': (QEP, '        if (!_backend || !_backend_started) [[unlikely]] // no start returned: no connection to open it on (review 18, 4)\n', '        if (!_backend) [[unlikely]] // no start returned: no connection to open it on (review 18, 4)\n'),
    'E365-quic-close-retry-flushes-what-the-failed-drain-left': ('qb/src/qb/io/async/quic/endpoint.h', '                        for (auto &pkt : _backend->drain_packets())\n                            _pending_udp_packets.push_back(std::move(pkt));\n', '                        drain_backend_packets();\n'),
    'E366-quic-failure-streak-outlives-its-backend': ('qb/src/qb/io/async/quic/endpoint.h', "        _packet_drain_failures = 0;     // a new backend's first failure is a first (review 19, 3)\n", ''),
    'E367-quic-lasting-failure-with-a-credit-spins': ('qb/src/qb/io/async/quic/endpoint.h', '                        else if (!write && !first_failure && (owner._io_event->events & EV_WRITE))\n', '                        else if (!write && !first_failure && !owner._credit_packets_pending && (owner._io_event->events & EV_WRITE))\n'),
    'E368-quic-event-drain-re-arms-a-failing-credit': (QEP, '                if (owner._credit_packets_pending && owner._packet_drain_failures == 0 && owner._io_event && owner._socket.is_open()\n', '                if (owner._credit_packets_pending && owner._io_event && owner._socket.is_open()\n'),
    'E369-quic-native-failed-drain-consumes-its-attempt': ('qb/src/qb/io/quic.cpp', '                if (std::uncaught_exceptions() > unwinding)\n                    self._transport_pending = self._started && !self._closing;\n', '                if (false && std::uncaught_exceptions() > unwinding)\n                    self._transport_pending = self._started && !self._closing;\n'),
    'E371-quic-native-client-close-unwinds-past-its-close': ('qb/src/qb/io/quic.cpp', '        } else if (_conn) {\n            try {\n                write_application_close(application_error_code, reason);\n            } catch (...) {\n                if (!failed)\n                    failed = std::current_exception();\n            }\n        }\n', '        } else if (_conn) {\n            write_application_close(application_error_code, reason);\n        }\n'),
    'E373-quic-failure-streak-never-ends': (QEP, '                if (!failed)\n                    owner._packet_drain_failures = 0;\n', '                if (false && !failed)\n                    owner._packet_drain_failures = 0;\n'),
    'E372-quic-native-server-close-stops-at-a-connection': ('qb/src/qb/io/quic.cpp', '                    entry.second->close(application_error_code, reason);\n                } catch (...) {\n                    if (!failed)\n                        failed = std::current_exception();\n                }\n', '                    entry.second->close(application_error_code, reason);\n                } catch (...) {\n                    throw;\n                }\n'),
    'E374-quic-native-close-event-without-room': ('qb/src/qb/io/quic.cpp', '        make_room(_events, 1);\n        return event;\n', '        return event;\n'),
    'E375-quic-native-failed-close-write-queues-nothing': ('qb/src/qb/io/quic.cpp', '        } catch (...) {\n            if (!failed)\n                failed = std::current_exception();\n        }\n        queue_close_after(std::move(told), why, code, reason, failed);\n', '        } catch (...) {\n            throw;\n        }\n        queue_close_after(std::move(told), why, code, reason, failed);\n'),
    'E376-quic-told-client-flush-fails-its-transport': ('qb/src/qb/io/async/quic/endpoint.h', '                if (_socket_close_told) [[unlikely]] {\n                    // A client whose close was told', '                if (false && _socket_close_told) [[unlikely]] {\n                    // A client whose close was told'),
    'E377-quic-told-client-flush-drops-all-at-its-size': ('qb/src/qb/io/async/quic/endpoint.h', '                    if (a_datagrams_own_send_error(error)) {\n                        _pending_udp_packets.pop_front();\n                        continue;\n                    }\n                    _pending_udp_packets.clear();\n', '                    if (false && a_datagrams_own_send_error(error)) {\n                        _pending_udp_packets.pop_front();\n                        continue;\n                    }\n                    _pending_udp_packets.clear();\n'),
    'E378-quic-final-write-stops-at-its-own-size-refusal': ('qb/src/qb/io/async/quic/endpoint.h', '(!_server_role && !a_datagrams_own_send_error(error)))', '(!_server_role))'),
    'E379-quic-lasting-failure-waits-for-the-backends-deadline': ('qb/src/qb/io/async/quic/endpoint.h', '                            owner.arm_timer(owner.packet_drain_retry());\n', '                            owner.arm_timer();\n'),
    'E380-quic-retry-never-backs-off': ('qb/src/qb/io/async/quic/endpoint.h', '        return std::chrono::milliseconds(std::int64_t{1} << std::min<std::uint32_t>(doublings, 10));\n', '        return std::chrono::milliseconds(std::int64_t{1} << (std::min<std::uint32_t>(doublings, 10) * 0));\n'),
    'E381-quic-told-client-serves-its-backends-deadline': ('qb/src/qb/io/async/quic/endpoint.h', '        auto deadline = _client_close_told ? std::chrono::steady_clock::time_point::max() : _backend->next_timeout();\n', '        auto deadline = _backend->next_timeout();\n'),
    'E382-quic-native-closed-connection-keeps-its-deadline': ('qb/src/qb/io/quic.cpp', '        if (_close_event_queued)\n            return _events.empty() ? std::chrono::steady_clock::time_point::max() : _base;\n        return to_time_point(conn_get_expiry(_conn), _base);\n', '        return to_time_point(conn_get_expiry(_conn), _base);\n'),
    'E383-quic-native-server-events-not-given-back': ('qb/src/qb/io/quic.cpp', '                } catch (...) {\n                    entry.second->_events = std::move(events);\n                    throw;\n', '                } catch (...) {\n                    throw;\n'),
    'E384-quic-native-server-events-pushed-without-room': ('qb/src/qb/io/quic.cpp', '                    make_room(_events, events.size());\n                    make_room(_server_closed_connections, closes);\n', '                    make_room(_server_closed_connections, closes);\n'),
    'E385-quic-native-park-leaves-an-empty-list': ('qb/src/qb/io/quic.cpp', '            if (made)\n                _credit_blocked_streams.erase(id);\n', '            static_cast<void>(made);\n'),
    'E386-quic-close-connection-unwinds-past-its-drains': ('qb/src/qb/io/async/quic/endpoint.h', '        try {\n            _backend->close_connection(connection_for(connection_id), application_error_code, reason);\n        } catch (...) {\n            // Its own failure -- an allocation building the CONNECTION_CLOSE --: held, and what it queued before it -- the\n            // native one queues the close past such a failure -- drained and told before the call goes on with it, as\n            // close() holds its backend\'s close (Huly QB-1283, review 20, 8; review 18, 2).\n            hold("a QUIC endpoint backend\'s close_connection()");\n        }\n', '        _backend->close_connection(connection_for(connection_id), application_error_code, reason);\n'),
    'E387-quic-close-retries-a-replaced-backend': ('qb/src/qb/io/async/quic/endpoint.h', '                if (!drain_backend() && _backend && _backend_started) {\n', '                if (!drain_backend() && _backend) {\n'),
    'E388-quic-native-close-stops-at-its-record': ('qb/src/qb/io/quic.cpp', '        auto               told = try_prepare_close_event(why, code, reason, failed);\n        try {\n            write();\n', '        auto               told = try_prepare_close_event(why, code, reason, failed);\n        if (failed)\n            std::rethrow_exception(failed);\n        try {\n            write();\n'),
    'E389-quic-native-endpoint-close-stops-at-its-record': ('qb/src/qb/io/quic.cpp', '        auto               told = try_prepare_close_event(disconnect_reason::application_close, application_error_code, reason, failed);\n', '        auto               told = try_prepare_close_event(disconnect_reason::application_close, application_error_code, reason, failed);\n        if (failed)\n            std::rethrow_exception(failed);\n'),
    'E390-quic-native-close-makes-no-event-again': ('qb/src/qb/io/quic.cpp', '            else\n                queue_close_event(why, code, reason);\n', ''),
    'E392-quic-native-queued-close-never-due': ('qb/src/qb/io/quic.cpp', '            return _events.empty() ? std::chrono::steady_clock::time_point::max() : _base;\n', '            return std::chrono::steady_clock::time_point::max();\n'),
    'E393-quic-told-client-failed-read-tells-again': ('qb/src/qb/io/async/quic/endpoint.h', '        if (std::exchange(_socket_close_told, false)) [[unlikely]]\n            return;\n', '        _socket_close_told = false;\n'),
    'E394-quic-told-flag-outlives-its-backend': ('qb/src/qb/io/async/quic/endpoint.h', '        _client_close_told     = false; // nor is it the backend whose close was told (review 21, F8)\n', ''),
    'E395-quic-told-flag-never-set': ('qb/src/qb/io/async/quic/endpoint.h', '                    _client_close_told = true;\n', ''),
    'E396-quic-failed-timer-pass-not-backed-off': ('qb/src/qb/io/async/quic/endpoint.h', '        retry_a_failed_pass(call);\n', ''),
    'E397-quic-timer-streak-never-ends': ('qb/src/qb/io/async/quic/endpoint.h', '        if (!spinning) {\n            _timer_failures = 0;\n            return;\n        }\n', '        if (!spinning)\n            return;\n'),
    'E398-quic-native-server-closes-recorded-without-room': ('qb/src/qb/io/quic.cpp', '                    make_room(_server_closed_connections, closes);\n', ''),
    'E399-quic-socket-told-flag-never-set': ('qb/src/qb/io/async/quic/endpoint.h', '                    _socket_close_told = true;\n', ''),
    'E401-quic-failing-call-skips-its-drains': ('qb/src/qb/io/async/quic/endpoint.h', '        } catch (...) {\n            drain_backend();\n            throw;\n        }\n', '        } catch (...) {\n            throw;\n        }\n'),
    'E402-quic-failed-event-drain-arms-no-retry': ('qb/src/qb/io/async/quic/endpoint.h', '                    try {\n                        arm_timer();\n                    } catch (...) {\n                        // its deadline could not be read: the next drain arms it\n                    }\n                    break;\n', '                    break;\n'),
    'E403-quic-given-back-events-not-capped': ('qb/src/qb/io/async/quic/endpoint.h', '        if (_event_drain_failures > 0) [[unlikely]] {', '        if (false && _event_drain_failures > 0) [[unlikely]] {'),
    'E404-quic-event-drain-streak-never-ends': ('qb/src/qb/io/async/quic/endpoint.h', '                    _event_drain_failures = 0;\n', ''),
    'E405-quic-failing-pass-floor-missing': ('qb/src/qb/io/async/quic/endpoint.h', '        if (_timer_failures > 0 && deadline <= now && deadline < _timer_retry_at) [[unlikely]]', '        if (false && _timer_failures > 0 && deadline <= now && deadline < _timer_retry_at) [[unlikely]]'),
    'E406-quic-timer-streak-outlives-its-backend': ('qb/src/qb/io/async/quic/endpoint.h', '        _timer_failures        = 0;\n        _event_drain_failures  = 0;\n', '        _event_drain_failures  = 0;\n'),
    'E407-quic-native-read-builds-its-reason-first': ('qb/src/qb/io/quic.cpp', '            write_connection_close(rv, "QUIC packet read failed");', '            write_connection_close(rv, std::string("QUIC packet read failed: ") + std::to_string(rv));'),
    'E409-quic-native-lost-close-not-first': ('qb/src/qb/io/quic.cpp', '        if (_lost_close.pending) [[unlikely]] { // the close that closed the connection first', '        if (false && _lost_close.pending) [[unlikely]] { // the close that closed the connection first'),
    'E410-quic-native-drain-tells-no-lost-close': ('qb/src/qb/io/quic.cpp', '        if (_lost_close.pending) [[unlikely]] // queued before the events go', '        if (false && _lost_close.pending) [[unlikely]] // queued before the events go'),
    'E411-quic-native-lost-close-not-due': ('qb/src/qb/io/quic.cpp', '        if (_lost_close.pending) [[unlikely]]\n            return _base;', '        if (false && _lost_close.pending) [[unlikely]]\n            return _base;'),
    'E412-quic-failing-pass-floor-counted-from-each-arm': ('qb/src/qb/io/async/quic/endpoint.h', '            deadline = _timer_retry_at;\n', '            deadline = now + std::chrono::duration_cast<std::chrono::steady_clock::duration>(backoff(_timer_failures - 1));\n'),
    'E413-quic-credit-runs-its-backend-before-its-scope': ('qb/src/qb/io/async/quic/endpoint.h', '        call_scope call{*this};\n        act_on_backend([&] { _backend->extend_stream_credit(connection_for(connection_id), stream_id, bytes); });\n', '        act_on_backend([&] { _backend->extend_stream_credit(connection_for(connection_id), stream_id, bytes); });\n        call_scope call{*this};\n'),
    'E414-quic-close-drains-no-event-again': ('qb/src/qb/io/async/quic/endpoint.h', '                if (_event_drain_failures > 0 && _backend)\n                    drain_backend_events();\n', '                if (false && _event_drain_failures > 0 && _backend)\n                    drain_backend_events();\n'),
    'E415-quic-set-backend-keeps-the-told-socket-rules': ('qb/src/qb/io/async/quic/endpoint.h', '            if (std::exchange(_socket_close_told, false)) [[unlikely]]\n                write_what_the_close_left();\n', '            if (false && std::exchange(_socket_close_told, false)) [[unlikely]]\n                write_what_the_close_left();\n'),
    'E416-quic-set-backend-hands-over-what-the-close-left': ('qb/src/qb/io/async/quic/endpoint.h', '            if (std::exchange(_socket_close_told, false)) [[unlikely]]\n                write_what_the_close_left();\n', '            if (std::exchange(_socket_close_told, false)) [[unlikely]]\n                static_cast<void>(0);\n'),
    'E417-quic-released-socket-keeps-the-told-rules': ('qb/src/qb/io/async/quic/endpoint.h', '        write_what_the_close_left();\n        if (_socket.is_open())\n            _socket.close();\n        _socket_close_told = false;\n    }\n', '        write_what_the_close_left();\n        if (_socket.is_open())\n            _socket.close();\n    }\n'),
    'E418-quic-credit-skips-its-drains': ('qb/src/qb/io/async/quic/endpoint.h', '        act_on_backend([&] { _backend->extend_stream_credit(connection_for(connection_id), stream_id, bytes); });\n', '        _backend->extend_stream_credit(connection_for(connection_id), stream_id, bytes);\n'),
    'E419-quic-datagram-skips-its-drains': ('qb/src/qb/io/async/quic/endpoint.h', '        act_on_backend([&] { _backend->send_datagram(connection_for(connection_id), data); });\n', '        _backend->send_datagram(connection_for(connection_id), data);\n'),
    'E420-quic-reset-skips-its-drains': ('qb/src/qb/io/async/quic/endpoint.h', '        act_on_backend([&] { _backend->reset_stream(connection_for(connection_id), stream_id, application_error_code); });\n', '        _backend->reset_stream(connection_for(connection_id), stream_id, application_error_code);\n'),
    'E421-quic-stop-skips-its-drains': ('qb/src/qb/io/async/quic/endpoint.h', '        act_on_backend([&] { _backend->stop_stream(connection_for(connection_id), stream_id, application_error_code); });\n', '        _backend->stop_stream(connection_for(connection_id), stream_id, application_error_code);\n'),
    'E422-quic-native-direct-close-keeps-nothing': ('qb/src/qb/io/quic.cpp', '            keep_lost_close(why, code, reason);\n            throw;\n', '            throw;\n'),
    'E423-quic-native-fatal-write-closes-nothing-on-the-wire': ('qb/src/qb/io/quic.cpp', '                write_connection_close(static_cast<int>(written), "QUIC packet write failed");\n', '                queue_close_event(disconnect_reason::transport_error, static_cast<std::uint64_t>(-written), "QUIC packet write failed");\n'),
    'E424-quic-native-listener-lost-close-not-due': ('qb/src/qb/io/quic.cpp', '        if (_lost_close.pending) [[unlikely]]\n            return _base;\n        if (_server_parent) {', '        if (_lost_close.pending && !_server_parent) [[unlikely]]\n            return _base;\n        if (_server_parent) {'),
    'E425-quic-native-lost-text-cut-anywhere': ('qb/src/qb/io/quic.cpp', "        if (length < reason.size()) // cut: at a UTF-8 sequence's first byte", "        if (false && length < reason.size()) // cut: at a UTF-8 sequence's first byte"),
    'E426-quic-native-datagram-refusal-closes-nothing-on-the-wire': ('qb/src/qb/io/quic.cpp', '            close_on_local_failure(disconnect_reason::buffer_overflow, "QUIC DATAGRAM payload exceeds configured maximum");\n', '            queue_close_event(disconnect_reason::buffer_overflow, 0, "QUIC DATAGRAM payload exceeds configured maximum");\n'),
    'E427-quic-native-one-way-credit-closes-the-connection': ('qb/src/qb/io/quic.cpp', '        if (rv == NGTCP2_ERR_INVALID_ARGUMENT) [[unlikely]]\n            return;\n', '        if (false && rv == NGTCP2_ERR_INVALID_ARGUMENT) [[unlikely]]\n            return;\n'),
    'E428-quic-native-listener-timeout-stops-at-a-connection': ('qb/src/qb/io/quic.cpp', '                try {\n                    entry.second->on_timeout(now);\n                } catch (...) {\n                    if (!failed)\n                        failed = std::current_exception();\n                }\n', '                entry.second->on_timeout(now);\n'),
    'E429-quic-native-lost-close-cleared-unqueued': ('qb/src/qb/io/quic.cpp', '        _lost_close.pending       = false; // told by this one, if it was kept\n', ''),
    # round 25 (review 24: m1, d2)
    'E430-quic-native-client-lost-close-not-due': ('qb/src/qb/io/quic.cpp', '        if (_lost_close.pending) [[unlikely]]\n            return _base;\n        if (_server_parent) {', '        if (_lost_close.pending && _server_parent) [[unlikely]]\n            return _base;\n        if (_server_parent) {'),
    'E431-quic-native-datagrams-off-close-nothing-on-the-wire': ('qb/src/qb/io/quic.cpp', '            close_on_local_failure(disconnect_reason::protocol_error, "QUIC DATAGRAM is not enabled");\n', '            queue_close_event(disconnect_reason::protocol_error, 0, "QUIC DATAGRAM is not enabled");\n'),
    'E432-quic-native-datagram-frame-limit-closes-nothing-on-the-wire': ('qb/src/qb/io/quic.cpp', '            close_on_local_failure(disconnect_reason::buffer_overflow, "QUIC DATAGRAM frame queue limit exceeded");\n', '            queue_close_event(disconnect_reason::buffer_overflow, 0, "QUIC DATAGRAM frame queue limit exceeded");\n'),
    'E433-quic-native-datagram-byte-limit-closes-nothing-on-the-wire': ('qb/src/qb/io/quic.cpp', '            close_on_local_failure(disconnect_reason::buffer_overflow, "QUIC DATAGRAM byte queue limit exceeded");\n', '            queue_close_event(disconnect_reason::buffer_overflow, 0, "QUIC DATAGRAM byte queue limit exceeded");\n'),
    'E434-quic-native-fatal-datagram-write-closes-nothing-on-the-wire': ('qb/src/qb/io/quic.cpp', '                    write_connection_close(static_cast<int>(written), "QUIC DATAGRAM packet write failed"); // fatal (review 23, m3)\n', '                    queue_close_event(disconnect_reason::transport_error, static_cast<std::uint64_t>(-written), "QUIC DATAGRAM packet write failed");\n'),
    'E435-quic-unreadable-deadline-arms-no-retry': ('qb/src/qb/io/async/quic/endpoint.h', '            _timer_event->start(qb::detail::to_ev_seconds(wait));\n', ''),
    'E436-quic-native-one-way-credit-makes-a-write-due': ('qb/src/qb/io/quic.cpp', '        if (rv == NGTCP2_ERR_INVALID_ARGUMENT) [[unlikely]]\n            return;\n', '        if (rv == NGTCP2_ERR_INVALID_ARGUMENT) [[unlikely]] {\n            _transport_pending = _started && !_closing;\n            return;\n        }\n'),
    # round 27 (review 26: d2, d5)
    'E437-quic-listen-under-close-taken': ('qb/src/qb/io/async/quic/endpoint.h', '        if (_closing_depth > 0) [[unlikely]]\n            return false; // from a handler its own close() tells: listen once that close returned (Huly QB-1283, review 13, m2)\n', ''),
    'E438-quic-native-local-failure-writes-another-code': ('qb/src/qb/io/quic.cpp', 'close_with(why, 0, reason, [&] { write_close(&ngtcp2_ccerr_set_transport_error, NGTCP2_INTERNAL_ERROR, reason); });', 'close_with(why, 0, reason, [&] { write_close(&ngtcp2_ccerr_set_transport_error, NGTCP2_PROTOCOL_VIOLATION, reason); });'),
}


# ---- round 7 (review 6, 2026-11-30): each guard the round adds, taken out alone
MUTANTS.update({
    "E153-quic-failed-transport-rearms": (QEP, "        if (!_socket.is_open()) {\n            // The flush failed the transport",
                                          "        if (false) {\n            // The flush failed the transport"),
    "E155-quic-hand-over-acts-on-a-gone-stream": (QIO, '            if (stream_gone(session) || epoch_of(ep) != epoch) [[unlikely]]', '            if (false || epoch_of(ep) != epoch) [[unlikely]]'),
    # retargeted 2026-11-30: the line also drops what was written after the FIN (E183 takes that half out)
    "E156-quic-hand-over-sends-into-a-gone-stream": (QIO, "                if (!stream_gone(session) && !fin_already_sent(session)) [[likely]] {",
                                                     "                if (!fin_already_sent(session)) [[likely]] {"),
    "E157-quic-end-marks-the-registered-alone": (QIO, "            if (tracks_stream() ? !stream_gone(session) : registered)",
                                                 "            if (registered)"),
    "E158-quic-fin-counted-after-its-send": (QIO, """        fin_sent_for(session);
        try {
            ep.send_stream_data(connection_id, stream_id, std::span<const std::byte>{}, true);""", """        try {
            ep.send_stream_data(connection_id, stream_id, std::span<const std::byte>{}, true);
            fin_sent_for(session);"""),
    "E159-quic-second-finish-sends-a-fin": (QIO, "ours && !frame.fin_sent && !fin_already_sent(session)", "ours && !frame.fin_sent"),
    "E160-quic-publish-after-its-fin": (QST, "if (!_open || _fin_sent || _stream_gone || !this->is_connected())",
                                        "if (!_open || _stream_gone || !this->is_connected())"),
    "E161-quic-publish-on-a-gone-stream": (QST, "if (!_open || _fin_sent || _stream_gone || !this->is_connected())",
                                           "if (!_open || _fin_sent || !this->is_connected())"),
    "E162-quic-close-leaves-the-stream-ours": (QIO, "            set_stream_gone(*at->second); // whoever still holds it",
                                               "            static_cast<void>(at); // whoever still holds it"),
    "E163-quic-connection-clear-leaves-the-streams-ours": (QIO, "                set_stream_gone(*it->second);",
                                                           "                static_cast<void>(it);"),
    "E163b-quic-clear-leaves-the-streams-ours": (QIO, "            set_stream_gone(*session); // one the application still holds",
                                                 "            static_cast<void>(session); // one the application still holds"),
    "E164-quic-feeds-the-innermost-alone": (QIO, "                if (auto *const read = feeding(*at->second))",
                                            "                if (auto *const read = (_feeding && _feeding->session == at->second.get()) ? _feeding : nullptr)"),
    "E165-quic-finish-left-on-the-stack": (QIO, "            owner._finishing = frame.prev;", "            static_cast<void>(owner);"),
    "E166-quic-connector-finishes-as-a-client": (QCL, "return handler_type::finish_session(as_endpoint(), session, this->server_role());",
                                                 "return handler_type::finish_session(as_endpoint(), session, false);"),
    "E167-quic-admit-opens-no-scope": (QIO, """        typename Endpoint::call_scope call{ep};
        const bool                    told = admit_in_call(ep, ev, server_role);""",
                                       """        struct { void finish() {} } call;
        const bool told = admit_in_call(ep, ev, server_role);"""),
    "E169-http3-drain-opens-no-call-scope": (H3S, """        call_scope call{*this};
        begin_shutdown_notices(deadline);""", """        struct { void finish() {} } call;
        begin_shutdown_notices(deadline);"""),
    "E170-http3-graceful-shutdown-opens-no-call-scope": (H3S, """        call_scope call{*this};
        begin_shutdown_notices(qb::duration::max());""", """        struct { void finish() {} } call;
        begin_shutdown_notices(qb::duration::max());"""),
})

# ---- round 7, the guards judged defensive or masked: planted too, so that every guard the round adds is either held by
# a test or named as one no test can tell apart (the count line of the qb CHANGELOG names each survivor and why)
RS = "qbm/http/src/qbm/http/routing/response_stream.h"
MUTANTS.update({
    "E154-quic-timer-serves-a-closed-transport": (QEP, "        if (!_backend || !_socket.is_open()) // closed, or its transport failed: no timeout of it is left to serve",
                                                  "        if (!_backend) // closed, or its transport failed: no timeout of it is left to serve"),
    "E168-quic-forget-opens-no-scope": (QIO, """        typename Endpoint::call_scope call{ep};
        forget_in_call(ep, ev, server_role);""", """        struct { void finish() {} } call;
        forget_in_call(ep, ev, server_role);"""),
    'E171-http3-head-opens-no-call-scope': (H3S, '            qb::io::async::quic::endpoint::call_scope call{*_server};\n            try {\n                const ending_flag ending{_stream_ending};', '            struct { void finish() {} } call;\n            try {\n                const ending_flag ending{_stream_ending};'),
    "E172-http3-stream-end-opens-no-call-scope": (H3S, """        qb::io::async::quic::endpoint::call_scope call{*_server};
        bool                                      ended = false;""", """        struct { void finish() {} } call;
        bool ended = false;"""),
    "E173-response-stream-end-completes-nothing-before-the-throw": (RS, """                        drop_waiters();
                        if (auto ctx = _ctx.lock())
                            ctx->stream_finished_internal(_written);
                        throw;""", """                        throw;"""),
    "E174-http3-ending-flag-left-raised-by-an-exception": (H3S, """        ~ending_flag() noexcept {
            flag = false;
        }""", """        ~ending_flag() noexcept {
            if (!std::uncaught_exceptions())
                flag = false;
        }"""),
})

# ---- round 7, the audit of 2026-11-30 (exc/r7b-mutants.txt): the round-7 decisions none of the above targets
MUTANTS.update({
    # review 6, Q6(1)(2): the drain deadline's GOAWAY step, and a throw that is no std::exception
    "E175-http3-drain-deadline-goaway-uncontained": (H3S, """            contained_step("drain deadline's GOAWAY", [this, connection_id] {""",
                                                     """            [](char const *, auto &&f) { f(); }("drain deadline's GOAWAY", [this, connection_id] {"""),
    "E176-http3-contained-step-contains-std-exceptions-alone": (H3S, """    } catch (...) {
        try {
            LOG_HTTP_WARN("exception escaped an HTTP/3 server's " << what << "; contained");
        } catch (...) {
            // the line could not be written: nothing more is said
        }
    }
}""", """    }
}"""),
    # review 6, d3: the hand-over's own FIN (E158 / E159 target the finish's)
    'E177-quic-hand-over-fins-a-stream-whose-fin-went-out': (QIO, '&& halves_of(stream_id, server_role).send && !fin_already_sent(session))\n                send_fin(', '&& halves_of(stream_id, server_role).send)\n                send_fin('),
    "E178-quic-hand-over-fin-counted-after-its-send": (QIO, "            send_fin(ep, session, connection_id, stream_id); // its output delivered: FIN",
                                                       "            ep.send_stream_data(connection_id, stream_id, std::span<const std::byte>{}, true), fin_sent_for(session); // its output delivered: FIN"),
    # a session of qb's own base read as one of a type of one's own
    "E179-quic-tracks-no-stream": (QIO, "        return std::is_base_of_v<detail::session_base<StreamSession>, StreamSession>;",
                                   "        return false;"),
    # REGION: the four stream-state resets of assign_stream_id() / assign_quic_ids() made no-ops; expected equivalent --
    # both are reached only on a session admit_session() has just constructed
    "E180-quic-assignment-keeps-the-old-stream-state": (QST, "    assign_stream_id(std::uint64_t stream_id) noexcept {",
                                                        "= false;", "|= false;", 580),
    # the registry's rule a session type of one's own goes by (the own-type cases of quic-adapter.cpp)
    "E181-quic-own-type-goes-on-whatever-the-registry": (QIO, "            return !held_before || held(session) != nullptr;",
                                                          "            return true;"),
    "E182-quic-own-type-marks-whatever-the-registry": (QIO, "            if (tracks_stream() ? !stream_gone(session) : registered)",
                                                        "            if (tracks_stream() ? !stream_gone(session) : true)"),
    # the round's audit (2026-11-30): what a session writes after its FIN through operator<< / the variadic publish()
    "E183-quic-hand-over-sends-what-was-written-after-the-fin": (QIO, "                if (!stream_gone(session) && !fin_already_sent(session)) [[likely]] {",
                                                                 "                if (!stream_gone(session)) [[likely]] {"),
})

# ---- round 8 (review 7, 2026-11-30): each decision the round adds, taken out alone
CTX = "qbm/http/src/qbm/http/routing/context.h"
MUTANTS.update({
    # M1: the chunk left in the output during its send, freed after it (the pre-round-8 loop)
    'E184-quic-drain-frees-the-chunk-after-its-send': (QIO, "                auto &out   = session.out();\n                auto  chunk = std::move(out);\n                out.reset();\n                const auto size = chunk.size();\n                // Nothing of a stream that is gone leaves, nor what was written after its FIN -- `operator<<` and the io\n                // base's variadic `publish()` of a type of one's own write past a refusal -- dropped here, for every\n                // facade, and not counted as written (reviews 6 and 7).\n                if (!stream_gone(session) && !fin_already_sent(session)) [[likely]] {\n                    try {\n                        send(session.connection_id(), session.id(),\n                             std::span<const std::byte>(reinterpret_cast<const std::byte *>(chunk.begin()), size), false);\n                    } catch (...) {\n                        // The backend refused the chunk -- its own failure: a handler's is held by the call around the\n                        // send. Going on, the stream had a hole where the chunk was, what follows read in its place: the\n                        // session ends (buffer_overflow), settled where it was refused -- disposed of, its stream reset\n                        // (refused_send_ends(); review 8, m3; review 9).\n                        end_on_refused_send(session);\n                        throw;\n                    }\n                    if constexpr (requires(StreamSession &s) { s.account_written(size); })\n                        session.account_written(size);\n                }\n                if (out.empty()) [[likely]] {\n                    chunk.reset();\n                    out = std::move(chunk);\n                }\n", '                auto      &out  = session.out();\n                const auto size = out.size();\n                if (!stream_gone(session) && !fin_already_sent(session)) [[likely]] {\n                    try {\n                        send(session.connection_id(), session.id(),\n                             std::span<const std::byte>(reinterpret_cast<const std::byte *>(out.begin()), size), false);\n                    } catch (...) {\n                        end_on_refused_send(session);\n                        throw;\n                    }\n                    if constexpr (requires(StreamSession &s) { s.account_written(size); })\n                        session.account_written(size);\n                }\n                out.free_front(size);\n                if (out.empty())\n                    out.reset();\n                else\n                    out.reorder();\n'),
    # m2: every close read as closing the stream whole
    'E185-quic-every-close-closes-the-stream-whole': (QIO, '        const bool whole  = !ev.one_half || !halves.send || !halves.read;', '        const bool whole  = true || !ev.one_half || !halves.send || !halves.read;'),
    # m2 / m3: a session held past a close of one half is not kept to be told of the whole close
    "E186-quic-half-close-keeps-no-session": (QIO, "                    remember_taken_out(key, at->second, false);",
                                             "                    static_cast<void>(key);"),
    # m3: a session the application takes out is not kept
    'E187-quic-take-out-keeps-no-session': (QIO, '                remember_taken_out(at->first, at->second, true, unread_of(*at->second));', '                static_cast<void>(at);'),
    # m3: data for a taken-out session's stream admits a second session
    'E188-quic-taken-out-stream-admits-a-second-session': (QIO, '                    if (taken_out_holding(at->first)) {', '                    if (false) {'),
    # a taken-out session's end gives back nothing
    "E189-quic-taken-out-end-gives-back-nothing": (QIO, "            const bool owed       = take_out_ends(key, session) || registered;",
                                                   "            const bool owed       = registered;"),
    # m3: the registry admits another session for a taken-out session's stream without telling it
    'E190-quic-replaced-taken-out-session-not-told': (QIO, '        if (const auto at = _taken_out.find(key); at != _taken_out.end())\n            taken_out_settled(at, credit);', '        static_cast<void>(key);\n        static_cast<void>(credit);'),
    # m3: a taken-out session's stream closes whole without telling it
    'E191-quic-settled-taken-out-session-not-told': (QIO, '        if (held) {\n            untrack_notice(*held);\n            set_stream_gone(*held);', '        if (held) {\n            untrack_notice(*held);'),
    # m4: the hand-back erases whatever the registry holds under the ids
    "E192-quic-hand-back-erases-another-session": (QIO, "at != _sessions.end() && at->second.get() == &session)\n            static_cast<Derived &>(*this).disconnected(",
                                                   "at != _sessions.end())\n            static_cast<Derived &>(*this).disconnected("),
    "E193-buffered-dispose-hands-back-by-ids": (BIO, "if constexpr (requires { derived().server().disconnected(derived()); })", "if constexpr (false)"),
    # m5: the read's frame left on the stack when process() throws
    "E194-quic-read-left-on-the-stack": (QIO, "            owner._feeding = frame.prev;", "            static_cast<void>(owner);"),
    # a FIN whose send throws stays counted
    'E195-quic-refused-fin-goes-on': (QIO, '        } catch (...) {\n            end_on_refused_send(session);\n            throw;', '        } catch (...) {\n            throw;'),
    # an own type's FIN read from the session alone (never)
    "E196-quic-own-type-fin-not-read-from-the-stack": (QIO, """                if (frame->session == &session && frame->fin_sent)
                    return true;""", """                static_cast<void>(frame);"""),
    # m1: a flush at a closed socket writes on it
    "E197-quic-flush-writes-on-a-closed-socket": (QEP, """        if (!_socket.is_open()) [[unlikely]] {
            // Its transport failed, or the endpoint closed: nothing can be sent.""", """        if (false) {
            // Its transport failed, or the endpoint closed: nothing can be sent."""),
    # m1: close() closes a failed transport's backend again
    "E198-quic-close-closes-a-failed-backend-again": (QEP, '            if (_backend && !_transport_failed && _backend_started) {', '            if (_backend && _backend_started) {'),
    # the variadic publish() and operator<< of the session base refuse nothing after the FIN
    'E199-quic-variadic-publish-after-the-fin': (QST, '        if (!_open || _fin_sent || _stream_gone) [[unlikely]]\n            return this->out();\n        return base_t::publish(', '        return base_t::publish('),
    "E200-quic-operator-shift-bypasses-the-refusal": (QST, """        publish(std::forward<T>(data));
        return static_cast<Derived &>(*this);""", """        base_t::publish(std::forward<T>(data));
        return static_cast<Derived &>(*this);"""),
    # qbm-http: the non-HEAD head opens no call; a HEAD's context not completed before the exception goes on (masked)
    'E201-http3-head-of-a-stream-opens-no-call-scope': (H3S, '        qb::io::async::quic::endpoint::call_scope call{*_server};\n        bool                                      begun = false;', '        struct { void finish() {} } call;\n        bool begun = false;'),
    'E202-http-head-left-whole-reported-cancelled': (CTX, '                    if (head_only) {\n                        stream->_written = preamble.size();\n                        complete(AsyncTaskResult::COMPLETE);\n                    } else\n                        cancel("the response head\'s send threw");', '                    cancel("the response head\'s send threw");'),
    # a session an outer read is feeding, read as fed by the innermost read alone
    "E203-quic-end-reads-the-innermost-read-alone": (QIO, "            const bool fed        = feeding(session) != nullptr;",
                                                     "            const bool fed        = _feeding && _feeding->session == &session;"),
    # ---- round 9 (review 8 and what running it found)
    'E204-http-head-throw-cancels-the-stream-before-the-context': (CTX, '                _stream_completes = false;\n                if (!is_cancelled()) {', '                stream->cancel();\n                _stream_completes = false;\n                if (!is_cancelled()) {'),
    'E205-quic-one-half-flag-ignored': (QIO, '        const bool whole  = !ev.one_half || !halves.send || !halves.read;', '        const bool whole  = !halves.send || !halves.read;'),
    'E206-quic-close-read-by-its-reason': (QIO, '        const bool whole  = !ev.one_half || !halves.send || !halves.read;', '        const bool whole  = (ev.reason != qb::io::quic::stream_close_reason::reset && ev.reason != qb::io::quic::stream_close_reason::stop_sending) || !halves.send || !halves.read;'),
    'E207-quic-close-of-a-stream-with-no-read-half-is-one-half': (QIO, '        const bool whole  = !ev.one_half || !halves.send || !halves.read;', '        const bool whole  = !ev.one_half || !halves.send;'),
    'E208-quic-native-peer-reset-told-whole': ("qb/src/qb/io/quic.cpp", '"stream reset by peer", true);', '"stream reset by peer");'),
    'E209-quic-native-peer-stop-told-whole': ("qb/src/qb/io/quic.cpp", '"stream stop sending", true);', '"stream stop sending");'),
    'E210-quic-native-own-stop-told-whole': ("qb/src/qb/io/quic.cpp", '"stream stopped",\n                                 true); // our read stopped: our sending half goes on', '"stream stopped");'),
    'E211-quic-endpoint-drops-the-one-half-flag': (QEP, '                event.error_code, event.one_half\n', '                event.error_code\n'),
    'E212-quic-refused-chunk-goes-on': (QIO, '                        end_on_refused_send(session);\n                        throw;', '                        throw;'),
    'E213-quic-events-after-a-failed-transport-dispatched': (QEP, '        if (_transport_failed) [[unlikely]]\n            return;\n        // A server whose listener closed', '        // A server whose listener closed'),
    'E214-quic-failed-transport-stats-count-its-connection': (QEP, '        if (_transport_failed) [[unlikely]] {\n            _stats.active_connections = 0;', '        if (false) {\n            _stats.active_connections = 0;'),
    'E215-quic-event-drain-samples-past-the-failure': (QEP, '            if (_backend)\n                sample_stats();\n', '            if (_backend)\n                _stats = _backend->current_stats();\n'),
    'E216-quic-taken-out-stream-read-never-stopped': (QIO, '                            if (stop)\n                                ep.stop_stream(ev.connection_id, ev.id, 0);', '                            static_cast<void>(stop);'),
    'E217-quic-taken-out-stream-stopped-at-every-data': (QIO, '!std::exchange(taken->read_stopped, true)', '!taken->read_stopped'),
    'E218-quic-hook-taken-out-session-kept': (QIO, '            if (held == _sessions.end() || held->second != session)\n                forget_taken_out(key, session.get());\n', ''),
    'E219-quic-eos-told-after-disposal': (QIO, '                if (!in_its_eos(session) && !disposed(session)) [[likely]]', '                if (!in_its_eos(session)) [[likely]]'),
    'E220-quic-closed-session-takes-output': (QST, '        if (!_open || _fin_sent || _stream_gone) [[unlikely]]\n            return this->out();', '        if (_fin_sent || _stream_gone) [[unlikely]]\n            return this->out();'),
    'E221-quic-drain-leaves-the-output-after-its-move': (QIO, '                auto  chunk = std::move(out);\n                out.reset();\n', '                auto  chunk = std::move(out);\n'),
    'E222-quic-session-form-reads-the-connection-id': (QIO, "        std::uint64_t connection_id = 0; // a type with no QUIC ids is the id forms' connection 0 (review 8, d5)\n        if constexpr (requires { session.connection_id(); })\n            connection_id = session.connection_id();", '        const std::uint64_t connection_id = session.connection_id();'),
    'E223-quic-admission-passes-a-taken-out-session': (QIO, '                if (auto *const taken = taken_out_holding({ev.connection_id, ev.id})) {', '                if (taken_out *const taken = nullptr) {'),
    'E224-quic-dead-taken-out-data-admits-a-session': (QIO, '                    if (left_unended(at->second)) {', '                    if (false) {'),
    'E225-quic-abandoned-stream-not-reset': (QIO, '                if (how == ended_stream::reset)\n                    reset(key);', '                static_cast<void>(reset);'),
    'E226-quic-dead-taken-out-owes-nothing': (QIO, 'const std::size_t  unread = at->second.input_owed ? at->second.unread : 0;', 'const std::size_t  unread = 0;'),
    'E227-quic-dead-taken-out-settled-with-nothing': (QIO, 'std::size_t      unread = left && owed ? at->second.unread : 0;', 'std::size_t      unread = 0;'),
    'E228-quic-take-out-records-nothing': (QIO, 'remember_taken_out(at->first, at->second, true, unread_of(*at->second));', 'remember_taken_out(at->first, at->second, true);'),
    'E229-quic-read-that-took-out-records-nothing': (QIO, '                    if (!_taken_out.empty()) [[unlikely]]\n                        taken_out_read({ev.connection_id, ev.id}, *session, after); // its own handlers took it out\n', ''),
    'E230-quic-registration-gives-back-through-no-facade': (QIO, '            if (bytes > 0)\n                static_cast<Derived &>(*this).extend_stream_credit(connection_id, stream_id, bytes);', '            static_cast<void>(connection_id + stream_id + bytes);'),
    'E231-quic-stream-opened-on-a-failed-transport': (QEP, '        if (_transport_failed) [[unlikely]] // its connection is gone: no stream of it to open (review 9, m-4)\n            throw std::runtime_error("Cannot open a QUIC stream: its transport failed");\n', ''),
    # ---- round 10 (review 9)
    'E232-quic-fin-that-left-not-recorded': (QIO, '        fin_went_for(session); // its send returned: the FIN left (the endpoint holds what fails after the backend took it)\n', ''),
    'E233-quic-taken-out-entry-misses-its-fin': (QIO, '                    at->second.fin_went = true;\n', ''),
    'E234-quic-take-out-ignores-a-fin-that-left': (QIO, 'taken_out{session, input_owed, unread, tracked(*session)._fin_went}', 'taken_out{session, input_owed, unread, false}'),
    'E235-quic-m4-stop-after-the-credit': (QIO, '                    const bool stop = !ev.fin && !std::exchange(taken->read_stopped, true);\n                    end_then_give(\n                        [&] {\n                            if (stop)\n                                ep.stop_stream(ev.connection_id, ev.id, 0);\n                        },\n                        [&] { give(ev.connection_id, ev.id, ev.payload.size()); });', '                    const bool stop = !ev.fin && !std::exchange(taken->read_stopped, true);\n                    give(ev.connection_id, ev.id, ev.payload.size());\n                    if (stop)\n                        ep.stop_stream(ev.connection_id, ev.id, 0);'),
    'E236-quic-replacement-credit-before-admission': (QIO, '            const auto collect_owed = [&owed](std::uint64_t, std::uint64_t, std::uint64_t bytes) noexcept {\n                owed += bytes;\n            };', '            static_cast<void>(owed);\n            const auto collect_owed = [this](std::uint64_t c, std::uint64_t i, std::uint64_t bytes) { give_back_through_facade(c, i, bytes); };'),
    'E237-quic-settlement-never-runs': (QIO, '        if (!_taken_out_deaths || _taken_out_deaths->load(std::memory_order_relaxed) == 0) [[likely]]\n            return;', '        if (true)\n            return;'),
    'E238-quic-death-not-counted': (QST, '            ++*notice;', '            static_cast<void>(notice);'),
    'E239-quic-take-out-kept-only-when-held': (QIO, '            if (!stream_gone(*at->second) && !disposed(*at->second))', '            if (at->second.use_count() > 1 && !stream_gone(*at->second) && !disposed(*at->second))'),
    'E240-quic-half-close-keeps-only-a-held-session': (QIO, '                if (!disposed(*at->second))\n                    remember_taken_out(key, at->second, false);', '                if (at->second.use_count() > 1 && !disposed(*at->second))\n                    remember_taken_out(key, at->second, false);'),
    'E241-quic-direct-dispose-forgotten': (QIO, '                disposed_unended(key, session);', '                forget_taken_out(key, &session);'),
    'E242-quic-refused-send-left-for-a-hand-over': (QIO, '            refused_send_ends(ep, session, connection_id, stream_id, give, epoch);\n            throw;', '            throw;'),
    'E243-quic-refused-fin-of-a-delivered-session-left-finished': (QIO, '            } else if (fin_left_unsent(session))', '            } else if (false)'),
    'E244-quic-finish-refused-fin-left-open': (QIO, '                refused_send_ends(ep, session, connection_id, stream_id, give, epoch); // its refusal settled here (review 9, m-6)', '                static_cast<void>(give);'),
    'E245-quic-failure-after-the-take-read-as-refusal': (QEP, '        // m-6: a FIN that had left was followed by a reset, and HTTP/3 handed out the same bytes again; review 18, 6).\n        drain_backend();\n', '        // m-6: a FIN that had left was followed by a reset, and HTTP/3 handed out the same bytes again; review 18, 6).\n        drain_backend_packets();\n        drain_backend_events();\n'),
    'E246-quic-native-send-throws-after-taking': ('qb/src/qb/io/quic.cpp', '            _transport_pending = _started && !_closing;\n            log_send_drain_failure("stream");\n        }\n    }\n\n    void\n    taken_stream_chunk(', '            throw;\n        }\n    }\n\n    void\n    taken_stream_chunk('),
    'E247-quic-replaced-stream-reset-by-its-old-session': (QIO, '            if (!goes_on && (!ok || reason_of(*session) != 0)) [[unlikely]] {', '            if (!goes_on && (!ok || reason_of(*session) != 0) && session->pendingWrite() == 0) [[unlikely]] {'),
    'E248-http3-failed-head-not-reset': (H3S, '                _server->cancel_http3_response(_connection_id, _stream_id);\n', '                static_cast<void>(0);\n'),
    'E249-http3-failed-head-request-left-open': (H3S, '        ctx.cancel("the response head could not be sent");', '        static_cast<void>(ctx);'),
    'E250-http2-failed-head-left': ("qbm/http/src/qbm/http/2/http2.h", '            ctx.cancel("the response head could not be sent");\n            throw;', '            throw;'),
    'E251-quic-abandoned-stream-left-unmarked': (QIO, '        _taken_out.erase(at);\n        mark_ended(key, how);', '        _taken_out.erase(at);'),
    'E252-quic-settled-from-a-dead-entry-under-a-live-check': (QIO, '        if (at == _taken_out.end() || !left_unended(at->second))\n            return;', '        if (at == _taken_out.end() || !at->second.session.expired())\n            return;'),
    'E253-quic-registration-returns-a-forgotten-session': (QIO, '            return admitted && held(*admitted) == admitted ? admitted.get() : nullptr;', '            return admitted.get();'),
    # ---- round 11 (review 10; F1, F2, F5)
    'E254-quic-settlement-before-keep-alive': (QIO, '        typename Endpoint::call_scope call{ep}; // the sends under it release their bytes before anything goes on\n        const auto                    keep_alive = held(session);', '        typename Endpoint::call_scope call{ep}; // the sends under it release their bytes before anything goes on\n        settle_taken_out(ep, server_role);\n        const auto                    keep_alive = held(session);'),
    'E255-quic-server-drained-settles-nothing': (QSV, '        handler_type::settle_taken_out_streams(as_endpoint(), this->server_role());', '        static_cast<void>(0);'),
    'E256-quic-connector-drained-settles-nothing': (QCL, '        handler_type::settle_taken_out_streams(as_endpoint(), this->server_role());', '        static_cast<void>(0);'),
    'E257-quic-refused-hook-session-not-told-gone': (QIO, '        set_stream_gone(*held);\n        if constexpr (requires { held->dispose(); })\n            held->dispose();\n        if (it = _sessions.find(key);', '        if constexpr (requires { held->dispose(); })\n            held->dispose();\n        if (it = _sessions.find(key);'),
    'E258-quic-failed-transport-batch-dispatched-past-a-reconnect': (QEP, '                    if (_transport_epoch != epoch) [[unlikely]]\n                        break; // the transport failed, or a start began another generation, under this batch: the\n                               // rest is of connections that are gone -- a start kept from it the closes it tells (review\n                               // 13, m2)\n', '                    static_cast<void>(epoch);\n'),
    'E259-quic-finished-stream-not-stopped-at-the-read': (QIO, '                    end_then_give([&] { stop(ev.connection_id, ev.id); },', '                    end_then_give([&] { static_cast<void>(stop); },'),
    'E260-quic-own-stop-stopped-again': (QIO, ' && marked_before\n                    && epoch_of(ep) == epoch) {', ' && (marked_before || true)\n                    && epoch_of(ep) == epoch) {'),
    'E261-quic-replaced-session-left-undisposed': (QIO, '            if (!goes_on && (!ok || reason_of(*session) != 0)) [[unlikely]] {', '            if (false) [[unlikely]] {'),
    'E262-quic-settlement-stops-at-a-failing-reset': (QIO, '            try {\n                abandon_taken_out(at, reset, give);\n            } catch (...) {\n                log_unsettled_take_out(); // its reset or its credit failed -- the backend refused, an allocation --: the others are settled\n            }', '            abandon_taken_out(at, reset, give);'),
    'E263-quic-refused-send-credit-before-reset': (QIO, "            end_then_give([&] { ep.reset_stream(connection_id, stream_id, 1); }, // first: then only the connection's window moves\n                          [&] {\n                              if (owed > 0 && epoch_of(ep) == epoch)\n                                  credit(connection_id, stream_id, owed);\n                          });", '            if (owed > 0 && epoch_of(ep) == epoch)\n                credit(connection_id, stream_id, owed);\n            ep.reset_stream(connection_id, stream_id, 1);'),
    'E264-http3-drain-refusal-leaves-bytes-uncounted': ("qbm/http/src/qbm/http/3/protocol/connection.h", '                if (*alive && accepted > 0)\n                    went(stream_id, accepted);\n                throw;', '                throw;'),
    'E265-http3-fin-sent-on-its-own': ("qbm/http/src/qbm/http/3/protocol/connection.h", '                                                  fin != 0 && i == last);\n                    if (!*alive)\n                        return; // this connection was destroyed mid-send\n                    accepted += vec[i].len;\n                }\n                if (fin && last < 0) {', '                                                  false);\n                    if (!*alive)\n                        return; // this connection was destroyed mid-send\n                    accepted += vec[i].len;\n                }\n                static_cast<void>(last);\n                if (fin) {'),
    'E266-http3-peer-half-reset-leaves-ours-open': (H3S, 'give_up_ours = !conn->output_finished(ev.id);', 'give_up_ours = !conn->output_finished(ev.id) && false;'),
    'E267-http3-peer-half-reset-resets-a-finished-half': (H3S, 'give_up_ours = !conn->output_finished(ev.id);', 'give_up_ours = !conn->output_finished(ev.id) || true;'),
    'E268-http3-failed-head-nghttp3-write-left': (H3S, '            conn->shutdown_stream_write(stream_id);', '            static_cast<void>(conn);'),
    'E269-http2-failed-head-not-reset': ("qbm/http/src/qbm/http/2/http2.h", '                (void) reset_stream(stream_id, qb::protocol::http2::ErrorCode::CANCEL);', '                static_cast<void>(0);'),
    'E270-context-pre-head-failure-leaves-the-request-open': (CTX, '                if (!is_cancelled())\n                    cancel("the response head could not be prepared");', '                static_cast<void>(0);'),
    # ---- round 12 (review 11)
    'E273-quic-unreplaced-gone-stream-reset': (QIO, "            if (!goes_on && (!ok || reason_of(*session) != 0)) [[unlikely]] {\n                // It ended, and its stream is no longer its own -- it closed whole under the read, a handler cleared its\n                // connection's sessions or registered another session for it, or (a type of one's own) the registry let go\n                // of it --: disposed of here, whatever it queued, its stream not reset -- no hand-over is its own any\n                // more (review 9; review 10; review 11, m-1: round 11 reset it again, its close told twice; review 12, m4:\n                // one with output queued was left, never told its end).\n                if (consumed > 0)\n                    credit(ev.connection_id, ev.id, consumed);\n                end_session(*session, ended_stream::reset, credit);\n                return fed::gone;\n            }\n            if (!ok && goes_on && session->pendingWrite() == 0 && !ended_by_its_protocol(*session)) {", "            if (!goes_on && (!ok || reason_of(*session) != 0) && session->pendingWrite() > 0) [[unlikely]] {\n                // It ended, and its stream is no longer its own -- it closed whole under the read, a handler cleared its\n                // connection's sessions or registered another session for it, or (a type of one's own) the registry let go\n                // of it --: disposed of here, whatever it queued, its stream not reset -- no hand-over is its own any\n                // more (review 9; review 10; review 11, m-1: round 11 reset it again, its close told twice; review 12, m4:\n                // one with output queued was left, never told its end).\n                if (consumed > 0)\n                    credit(ev.connection_id, ev.id, consumed);\n                end_session(*session, ended_stream::reset, credit);\n                return fed::gone;\n            }\n            if (!ok && session->pendingWrite() == 0 && !ended_by_its_protocol(*session)) {"),
    'E274-quic-settlement-opens-no-call': (QIO, '        typename Endpoint::call_scope call{ep};\n        const auto                    epoch = epoch_of(ep);', '        struct { void finish() {} } call;\n        const auto                    epoch = epoch_of(ep);'),
    'E275-quic-client-close-keeps-the-batch': (QEP, '                ++_transport_epoch; // the rest of the batch is of the connection that closed (review 11, d2)\n', ''),
    'E276-quic-credit-after-the-epoch-moved': (QIO, '            if (epoch_of(ep) == epoch)\n                give_back(ep, connection_id, stream_id, bytes, server_role);', '            if (epoch_of(ep) == epoch || true)\n                give_back(ep, connection_id, stream_id, bytes, server_role);'),
    'E277-quic-held-input-given-back-before-the-reset': (QIO, '                        const auto how = abandon_taken_out(at, [](stream_key const &) noexcept {}, gather);', '                        const auto how = abandon_taken_out(at, [](stream_key const &) noexcept {}, credit);'),
    'E278-quic-held-input-given-back-before-the-stop': (QIO, '            later += unread;', '            if (unread > 0)\n                credit(ev.connection_id, ev.id, unread);'),
    'E279-quic-native-second-start-taken': ("qb/src/qb/io/quic.cpp", '        if (_ever_started)', '        if (_ever_started && false)'),
    'E280-quic-refused-start-leaves-its-socket-bound': (QEP, '            _socket.close(); // a start that threw leaves nothing bound: the next connect() binds again (Huly QB-1283)\n', ''),
    'E271-quic-native-counts-before-queueing': ("qb/src/qb/io/quic.cpp", '        _pending_streams.push_back(std::move(item));\n        taken_stream_chunk(next_offset, size);', '        taken_stream_chunk(next_offset, size);\n        _pending_streams.push_back(std::move(item));'),
    # ---- rounds 28-29 (reviews 27 and 28), merged from mutants.r28-pending.py on 2026-12-01
    # review 27, d5: listen()'s refusal moved below the start's take-out -- the generation begun, the backend refreshed,
    # under the close, and still `false`
    'E439-quic-listen-refused-after-its-take-out': ('qb/src/qb/io/async/quic/endpoint.h',
        '        if (_closing_depth > 0) [[unlikely]]\n            return false; // from a handler its own close() tells: listen once that close returned (Huly QB-1283, review 13, m2)\n        // The call\'s own scope, first: what a handler told during the start throws goes on once the start is done, never\n        // from its middle -- the owned backend not replaced, the socket not bound (Huly QB-1283, review 14, m-A).\n        call_scope call{*this};\n        bool       started = false;\n        try {\n            restart_after_close(); // a native backend whose creation throws: what the take-out kept is told all the same\n',
        '        // The call\'s own scope, first: what a handler told during the start throws goes on once the start is done, never\n        // from its middle -- the owned backend not replaced, the socket not bound (Huly QB-1283, review 14, m-A).\n        call_scope call{*this};\n        bool       started = false;\n        try {\n            restart_after_close(); // a native backend whose creation throws: what the take-out kept is told all the same\n            if (_closing_depth > 0) [[unlikely]]\n                return false;\n'),
    # round 29 (review 28: m4's five log calls, m5's pipeline and saga)
    'E440-defer-drain-logs-nothing': ('qb/src/qb/io/async/listener.h', '                        log_contained_exception("a deferred callable");\n', ''),
    'E441-timeout-inline-logs-nothing': ('qb/src/qb/io/async/io.h', '                detail::log_handler_exception("a callback", "its caller goes on"); // run inline: said, never thrown (QB-1283)\n', ''),
    'E442-timeout-on-logs-nothing': ('qb/src/qb/io/async/io.h', '        if (!_delete_only) {\n            try {\n                _func();\n            } catch (...) {\n                detail::log_handler_exception("a callback", "the loop goes on");\n            }\n', '        if (!_delete_only) {\n            try {\n                _func();\n            } catch (...) {\n            }\n'),
    'E443-scoped-inline-logs-nothing': ('qb/src/qb/io/async/io.h', '                detail::log_handler_exception("a callback", "its caller goes on"); // run inline, in the caller\'s frame\n', ''),
    'E444-scoped-on-logs-nothing': ('qb/src/qb/io/async/io.h', '        _fired = true;\n        try {\n            _func();\n        } catch (...) {\n            detail::log_handler_exception("a callback", "the loop goes on");\n        }\n    }\n};', '        _fired = true;\n        try {\n            _func();\n        } catch (...) {\n        }\n    }\n};'),
    'E445-pipeline-leaves-its-input-open': ('qb/src/qb/io/async/coroutine/channel.h', '    in->close();\n    out->close();\n}', '    out->close();\n}'),
    'E446-pipeline-failure-logs-nothing': ('qb/src/qb/io/async/coroutine/channel.h', '        detail::log_pipeline_failure(); // a transform or a send that failed: the pipeline ends, and says so\n', ''),
    'E447-saga-compensation-logs-nothing': ('qb/src/qb/core/patterns/saga.h', '                log_failed_compensation();\n', ''),

    # ---- round 30 (review 29): the logger never throws nor waits (m4), the settlement's second failure said (m1),
    # the pipeline's ends (m3, d3), a drain's unreadable deadline (d5) -- each decision taken out alone
    'E448-nanolog-rotation-failure-escapes': (QNL, '        } catch (...) { // std::bad_alloc: the Buffer, or its records\n            return false;\n        }', '        } catch (...) { // std::bad_alloc: the Buffer, or its records\n            throw;\n        }'),
    'E449-nanolog-pending-rotation-never-taken': (QNL, '            if (m_rotation_pending.load(std::memory_order_relaxed) && m_rotation_pending.exchange(false, std::memory_order_acquire)) {', '            if (false && m_rotation_pending.load(std::memory_order_relaxed) && m_rotation_pending.exchange(false, std::memory_order_acquire)) {'),
    'E450-nanolog-filling-rotation-not-left-pending': (QNL, '                    m_rotation_pending.store(true, std::memory_order_release); // this record is in: the next one tries again\n', '                    static_cast<void>(0);\n'),
    'E451-nanolog-drop-not-counted': (QNL, '                m_dropped.fetch_add(1, std::memory_order_relaxed);\n                m_rotation_pending.store(true, std::memory_order_release);\n                return false;', '                m_rotation_pending.store(true, std::memory_order_release);\n                return false;'),
    'E452-nanolog-drop-count-not-written': (QNL, '            push(dropped_record(dropped));', '            static_cast<void>(dropped);'),
    'E453-nanolog-scalar-after-a-cut': (QNL, '    if (m_cut != cut_none)\n        return; // qb fork (Huly QB-1283): a cut record takes no field\n    if (!resize_buffer_if_needed(1 + size)) {', '    if (!resize_buffer_if_needed(1 + size)) {'),
    'E454-nanolog-text-after-a-cut': (QNL, '    if (m_cut != cut_none)\n        return; // qb fork (Huly QB-1283): a cut record takes no field\n    for (;;) {', '    for (;;) {'),
    'E455-nanolog-field-exception-escapes': (QNH, '        } catch (...) {\n            cut(cut_format);\n        }', '        }'),
    'E456-nanolog-cut-not-said': (QNL, '    if (m_cut == cut_memory)\n        os << " [cut: memory exhausted]";\n    else if (m_cut == cut_format)\n        os << " [cut: a field\'s operator<< threw]";\n', ''),
    'E457-nanolog-growth-failure-escapes': (QNL, '    } catch (...) { // std::bad_alloc\n        return false;\n    }', '    } catch (...) { // std::bad_alloc\n        throw;\n    }'),
    'E458-nanolog-roll-closes-the-file-first': (QNL, '        std::unique_ptr<std::ofstream> next;\n        try {\n            next = open_next();\n        } catch (...) { // std::bad_alloc\n            return;\n        }\n        m_os->flush();\n        m_os->close();\n', '        m_os->flush();\n        m_os->close();\n        std::unique_ptr<std::ofstream> next;\n        try {\n            next = open_next();\n        } catch (...) { // std::bad_alloc\n            return;\n        }\n'),
    'E459-nanolog-roll-failure-escapes': (QNL, '        } catch (...) { // std::bad_alloc\n            return;\n        }\n        m_os->flush();', '        } catch (...) { // std::bad_alloc\n            throw;\n        }\n        m_os->flush();'),
    'E460-quic-credit-after-a-failed-end-said-nothing': (QIO, '                qb::io::async::detail::log_handler_exception("a QUIC stream\'s credit after its end failed", "the end\'s failure goes on");\n', ''),
    'E461-quic-settlement-said-as-a-reset': (QIO, 'log_handler_exception("a QUIC stream\'s settlement after its refused send", ', 'log_handler_exception("a QUIC stream\'s reset after its refused send", '),
    'E462-pipeline-transform-channel-closed-silent': ('qb/src/qb/io/async/coroutine/channel.h', '            auto result = fn(*val); // the transform\'s own throw -- a `channel_closed` too -- is a failure (review 29, d3)\n            try {\n                co_await out->send(std::move(result));\n', '            try {\n                co_await out->send(fn(*val));\n'),
    'E463-pipeline-downstream-close-leaves-its-input-open': ('qb/src/qb/io/async/coroutine/channel.h', '                break; // `out` closed downstream: terminal state, not an error\n', '                co_return; // `out` closed downstream: terminal state, not an error\n'),
    'E464-pipeline-failure-said-as-the-transform-alone': ('qb/src/qb/io/async/listener.cpp', '"[qb-io] a pipeline\'s transform or its send threw: "', '"[qb-io] a pipeline\'s transform threw: "'),
    'E465-quic-unread-deadline-leaves-the-timer': (QEP, '        if (_timer_event)\n            _timer_event->start(qb::detail::to_ev_seconds(backoff(_timer_failures > 0 ? _timer_failures - 1 : 0)));\n', ''),
    'E466-quic-unread-deadline-said-nothing': (QEP, '        qb::io::async::detail::log_handler_exception("a QUIC backend\'s next_timeout()", "its timer armed to read it again");\n', ''),
    # re-anchored on round 30's code (the log guards gone, the credit's failure said, an unreadable deadline re-armed)
    'E176-http3-contained-step-contains-std-exceptions-alone': ('qbm/http/src/qbm/http/3/http3.h', '    } catch (...) {\n        LOG_HTTP_WARN("exception escaped an HTTP/3 server\'s " << what << "; contained");\n    }\n}', '    }\n}'),
    'E300-quic-a-throwing-end-loses-what-the-stream-owed': (QIO, '            end();\n        } catch (...) {\n            try {\n                give();\n            } catch (...) {\n                qb::io::async::detail::log_handler_exception("a QUIC stream\'s credit after its end failed", "the end\'s failure goes on");\n            }\n            throw;', '            end();\n        } catch (...) {\n            throw;'),
    'E402-quic-failed-event-drain-arms-no-retry': (QEP, '                    try {\n                        arm_timer();\n                    } catch (...) {\n                        rearm_after_unread_deadline(); // its deadline could not be read (review 29, d5)\n                    }\n                    break;\n', '                    break;\n'),
    # ---- round 31 (review 30): a dropped count line keeps its count (m1), a failed stream cuts (d2), an unreadable
    # deadline armed by arm_timer()'s rules (m3), the stdout fallback's try (d7); and five re-anchored on round 31's code
    'E381-quic-told-client-serves-its-backends-deadline': (QEP, '        arm_at(_client_close_told ? std::chrono::steady_clock::time_point::max() : _backend->next_timeout(), at_most);\n', '        arm_at(_backend->next_timeout(), at_most);\n'),
    'E451-nanolog-drop-not-counted': (QNL, '                m_dropped.fetch_add(lines, std::memory_order_relaxed);\n                m_rotation_pending.store(true, std::memory_order_release);\n                return false;', '                m_rotation_pending.store(true, std::memory_order_release);\n                return false;'),
    'E452-nanolog-drop-count-not-written': (QNL, '            push_standing_for(dropped_record(dropped), dropped);', '            static_cast<void>(dropped);'),
    'E456-nanolog-cut-not-said': (QNL, '    if (m_cut == cut_memory)\n        os << " [cut: memory exhausted]";\n    else if (m_cut == cut_format)\n        os << " [cut: a field could not be formatted]";\n', ''),
    'E465-quic-unread-deadline-leaves-the-timer': (QEP, '        if (_backend && _timer_event)\n            arm_at(std::chrono::steady_clock::now(), std::nullopt);\n', ''),
    'E467-nanolog-dropped-count-line-counts-one': (QNL, '                m_dropped.fetch_add(lines, std::memory_order_relaxed);', '                m_dropped.fetch_add(1, std::memory_order_relaxed);'),
    'E468-nanolog-failed-stream-recorded': (QNH, '            if (!os) { // a standard inserter catches what it meets -- an allocation that failed too -- and fails the stream\n                cut(cut_format);\n                return *this;\n            }\n', ''),
    'E469-quic-unread-deadline-armed-a-backoff-from-now': (QEP, '            arm_at(std::chrono::steady_clock::now(), std::nullopt);', '            _timer_event->start(qb::detail::to_ev_seconds(backoff(_timer_failures > 0 ? _timer_failures - 1 : 0)));'),
    'E470-stdout-fallback-statement-throws': ('qb/src/qb/io.h', '#define QB_LOG_WARN(X)                        \\\n    do {                                      \\\n        try {                                 \\\n            qb::io::cout() << X << std::endl; \\\n        } catch (...) {                       \\\n        }                                     \\\n    } while (false)', '#define QB_LOG_WARN(X)                        \\\n    do {                                      \\\n        qb::io::cout() << X << std::endl;     \\\n    } while (false)'),
    # ---- round 32 (review 31): the m3 case's two sides (m1), cout's line cut short (d2), badbit alone cuts (d9); and the
    # three NOT-BUILT of round 31 (`throw;` in a noexcept frame, which -Werror=terminate refuses) planted as a rethrow
    'E448-nanolog-rotation-failure-escapes': (QNL, '        } catch (...) { // std::bad_alloc: the Buffer, or its records\n            return false;\n        }', '        } catch (...) { // std::bad_alloc: the Buffer, or its records\n            std::rethrow_exception(std::current_exception());\n        }'),
    'E457-nanolog-growth-failure-escapes': (QNL, '    } catch (...) { // std::bad_alloc\n        return false;\n    }', '    } catch (...) { // std::bad_alloc\n        std::rethrow_exception(std::current_exception());\n    }'),
    'E459-nanolog-roll-failure-escapes': (QNL, '        } catch (...) { // std::bad_alloc\n            return;\n        }\n        m_os->flush();', '        } catch (...) { // std::bad_alloc\n            std::rethrow_exception(std::current_exception());\n        }\n        m_os->flush();'),
    'E471-quic-unread-deadline-armed-at-once-floor-ignored': (QEP, '            arm_at(std::chrono::steady_clock::now(), std::nullopt);', '            _timer_event->start(0.);'),
    'E468-nanolog-failed-stream-recorded': (QNH, '            if (os.bad()) { // a standard inserter catches what it meets -- an allocation that failed too --: badbit\n                cut(cut_format);\n                return *this;\n            }\n', ''),
    # (E473-nanolog-failbit-cuts-too of round 32 is withdrawn: round 33 cuts on a failed stream again)
    # ---- round 33 (review 32): the line writers write their complete lines alone when a line was cut short (m1, m2,
    # m4, m5); a failed stream -- failbit or badbit, the stream's verdict -- cuts a nanolog field (m3)
    'E468-nanolog-failed-stream-recorded': (QNH, '            if (!os) { // the stream\'s own verdict: an exception its inserter caught, or a value it could not insert\n                cut(cut_format);\n                return *this;\n            }\n', ''),
    'E473-nanolog-badbit-alone-cuts': (QNH, '            if (!os) { // the stream\'s own verdict', '            if (os.bad()) { // the stream\'s own verdict'),
    # ---- round 34 (review 33): one rule in text_to_write() for both writers, a line cut short ended and marked (m1, m2, d7)
    # ---- round 35 (review 34): every cut marked, the mark written after the text (m1, m2), cerr's unwinding legs (m3)
    'E481-cerr-counts-no-unwinding': ('qb/src/qb/io.h', 'class cerr {\n    static std::mutex io_lock;\n    std::stringstream ss;\n    int const         _unwinding = std::uncaught_exceptions();', 'class cerr {\n    static std::mutex io_lock;\n    std::stringstream ss;\n    int const         _unwinding = 0;'),
    # ---- round 36 (review 35): the line and its mark one string, one insertion (m4) -- every writer mutant re-anchored
    'E472-cout-writes-no-mark': ('qb/src/qb/io/logger.cpp', '        auto const                  line = line_to_write(ss, _unwinding);\n        std::lock_guard<std::mutex> lock(io_lock);\n        std::cout << line << std::flush;', '        auto const                  line = ss.str();\n        std::lock_guard<std::mutex> lock(io_lock);\n        std::cout << line << std::flush;'),
    'E474-cerr-writes-no-mark': ('qb/src/qb/io/logger.cpp', '        auto const                  line = line_to_write(ss, _unwinding);\n        std::lock_guard<std::mutex> lock(io_lock);\n        std::cerr << line << std::flush;', '        auto const                  line = ss.str();\n        std::lock_guard<std::mutex> lock(io_lock);\n        std::cerr << line << std::flush;'),
    'E477-a-cut-drops-what-it-held': ('qb/src/qb/io/logger.cpp', '    mark.copy(line.data() + size, mark.size());', '    if (!mark.empty())\n        return std::string(mark);\n    mark.copy(line.data() + size, mark.size());'),
    'E478-a-line-cut-short-left-unended': ('qb/src/qb/io/logger.cpp', ' ? marked.substr(1) : marked;', ' ? marked.substr(1) : marked.substr(0, 6);'),
    'E479-a-cut-at-a-line-boundary-unmarked': ('qb/src/qb/io/logger.cpp', ' ? marked.substr(1) : marked;', ' ? std::string_view() : marked;'),
    'E480-cerr-ignores-its-unwinding': ('qb/src/qb/io/logger.cpp', '        auto const                  line = line_to_write(ss, _unwinding);\n        std::lock_guard<std::mutex> lock(io_lock);\n        std::cerr', '        auto const                  line = line_to_write(ss, 0);\n        std::lock_guard<std::mutex> lock(io_lock);\n        std::cerr'),
    'E483-an-empty-cut-marked-as-a-tail': ('qb/src/qb/io/logger.cpp', '        mark = size == 0 || line[size - 1] == \'\\n\'', '        mark = size != 0 && line[size - 1] == \'\\n\''),
    'E484-cout-line-and-mark-two-writes': ('qb/src/qb/io/logger.cpp', '        std::cout << line << std::flush;', '        std::cout << line.substr(0, line.size() / 2) << line.substr(line.size() / 2) << std::flush;'),
    'E485-cerr-line-and-mark-two-writes': ('qb/src/qb/io/logger.cpp', '        std::cerr << line << std::flush;', '        std::cerr << line.substr(0, line.size() / 2) << line.substr(line.size() / 2) << std::flush;'),
    # ---- round 37 (review 36 m1, m2 + the io_uring red): the writer mutants re-anchored on `cut`, the high-water mark,
    #      the loop's reify kill (qev's test-linux-internals) and io_uring's wake on what changes nothing
    'E475-writers-any-unwinding-cuts': ('qb/src/qb/io/logger.cpp', '    bool const                 cut    = std::uncaught_exceptions() > unwinding || ss.fail();', '    bool const                 cut    = std::uncaught_exceptions() > 0 || ss.fail();'),
    'E476-writers-failed-stream-unmarked': ('qb/src/qb/io/logger.cpp', '    bool const                 cut    = std::uncaught_exceptions() > unwinding || ss.fail();', '    bool const                 cut    = std::uncaught_exceptions() > unwinding;'),
    'E482-a-second-throw-never-cuts': ('qb/src/qb/io/logger.cpp', '    bool const                 cut    = std::uncaught_exceptions() > unwinding || ss.fail();', '    bool const                 cut    = (unwinding == 0 && std::uncaught_exceptions() > unwinding) || ss.fail();'),
    'E486-writers-read-to-the-put-position': ('qb/src/qb/io/logger.cpp', 'buf->pubseekoff(0, std::ios_base::end, std::ios_base::out); // the high-water mark', 'buf->pubseekoff(0, std::ios_base::cur, std::ios_base::out); // the high-water mark'),
    'E488-a-reify-kill-waits': ('qev/ev.c', '            reify_told = !(flags & EVRUN_NOWAIT) && ev_pending_count(EV_A) != pending_before;', '            reify_told = 0 && ev_pending_count(EV_A) != pending_before;'),
    'E489-iouring-wakes-on-what-changes-nothing': ('qb/src/qb/ev/ev_iouring.c', '    if (blocking && told == 0) {', '    if (blocking && told == 0 && 0) {'),
    # ---- round 38 (review 37 m1, m3): what tells counted on io_uring and linux aio, linux aio's re-wait and its kill at
    #      submission -- io_uring on closed-descriptor-pass under QB_EV_BACKEND=iouring, linux aio on qev's test-loops
    'E490-iouring-a-told-event-uncounted': ('qb/src/qb/ev/ev_iouring.c', '                *tfd_fired = 1;\n            else\n                ++told;\n', '                *tfd_fired = 1;\n'),
    'E491-iouring-a-told-kill-uncounted': ('qb/src/qb/ev/ev_iouring.c', '            ++told;\n            if (res == -EBADF)', '            if (res == -EBADF)'),
    'E492-linuxaio-a-told-event-uncounted': ('qev/ev_linuxaio.c', '            linuxaio_fd_rearm(EV_A_ fd);\n            ++told;\n', '            linuxaio_fd_rearm(EV_A_ fd);\n'),
    'E493-linuxaio-kill-at-submission-waits': ('qev/ev_linuxaio.c', '        timeout = EV_TS_CONST(0.); /* a kill at submission: its EV_ERROR is pending */', '        (void) 0; /* a kill at submission: its EV_ERROR is pending */'),
    'E494-linuxaio-a-stale-wake-ends-the-wait': ('qev/ev_linuxaio.c', '        if (told || interrupted || !timed)', '        if (1)'),
    # ---- round 39 (review 38 m1): the ring-check half of linux aio's stale wake (an event in the ring before the pass)
    'E495-linuxaio-a-stale-ring-ends-the-pass': ('qev/ev_linuxaio.c', '    *(volatile unsigned *) &ring->head = tail;\n\n    return told;', '    *(volatile unsigned *) &ring->head = tail;\n\n    return 1;'),
    # ---- round 40 (review 39 m3, m4): fd_kill asks the backend again; the EINVAL fallback hands to epoll
    'E496-fd-kill-asks-nothing-again': ('qb/src/qb/ev/ev.c', '        ev_feed_event(EV_A_(W) w, EV_ERROR | EV_READ | EV_WRITE);\n    }\n\n    fd_change(EV_A_ fd, EV__IOFDSET | EV_ANFD_REIFY);\n}', '        ev_feed_event(EV_A_(W) w, EV_ERROR | EV_READ | EV_WRITE);\n    }\n}'),
    'E496q-fd-kill-asks-nothing-again': ('qev/ev.c', '        ev_feed_event(EV_A_(W) w, EV_ERROR | EV_READ | EV_WRITE);\n    }\n\n    fd_change(EV_A_ fd, EV__IOFDSET | EV_ANFD_REIFY);\n}', '        ev_feed_event(EV_A_(W) w, EV_ERROR | EV_READ | EV_WRITE);\n    }\n}'),
    'E497-linuxaio-einval-kills-instead': ('qev/ev_linuxaio.c', '                epoll_modify(EV_A_ iocb->aio_fildes, 0, anfds[iocb->aio_fildes].events);', '                fd_kill(EV_A_ iocb->aio_fildes);'),
})

# ---- round 41 (review 40 m3, m4): the reify cut in qb's copy (its kill case under epoll); the internals witnesses that
# must FAIL when they cannot be made, never skip (/proc unreadable, order A never in the ring, order B's write late);
# linux aio cutting every blocking pass (order B cannot be witnessed: it fails)
MUTANTS.update({
    'E488b-a-reify-kill-waits': ('qb/src/qb/ev/ev.c', '            reify_told = !(flags & EVRUN_NOWAIT) && ev_pending_count(EV_A) != pending_before;', '            reify_told = 0 && ev_pending_count(EV_A) != pending_before;'),
    'E498t-internals-proc-unreadable': ('qev/tests/test-linux-internals.c', "    return close_paren && close_paren[1] == ' ' ? close_paren[2] : 0;", '    return 0;'),
    'E499t-internals-order-a-never-in-the-ring': ('qev/tests/test-linux-internals.c', '    if (head == tail) {', '    if (1) {'),
    'E500t-internals-order-b-write-late': ('qev/tests/test-linux-internals.c', '        msleep(20); /* well inside the wait */', '        msleep(400); /* well inside the wait */'),
    'E501-linuxaio-every-pass-cut': ('qev/ev_linuxaio.c', '    if (timeout > 0. && ev_pending_count(EV_A) != pending_before)', '    if (timeout > 0.)'),
})

# ---- round 42 (review 41 d5): where linux aio is compiled in and the kernel offers it, a loop that does not come up
# FAILS (it skipped every aio check); where epoll is compiled in, an epoll check whose loop cannot be made FAILS
MUTANTS.update({
    'E502-linuxaio-init-refuses': ('qev/ev_linuxaio.c', '    if (ev_linux_version() < 0x041300)\n        return 0;\n\n    if (!epoll_init(EV_A_ 0))', '    if (1)\n        return 0;\n\n    if (!epoll_init(EV_A_ 0))'),
    'E503t-internals-epoll-loop-refused': ('qev/tests/test-linux-internals.c', 'static int reify_kill_wait(double *took) {\n    struct ev_loop *l = loop_on(EVBACKEND_EPOLL);', 'static int reify_kill_wait(double *took) {\n    struct ev_loop *l = 0;'),
})

# ---- round 43 (review 42 d3, d6): the host probes ask the kernel, never the loop -- a loop that runs without the
# timerfd or the inotify fd the host makes FAILS (they skipped as the host's); the loop's io_setup wrapper refusing is
# no longer agreed with by the linux aio probe (it skipped)
MUTANTS.update({
    'E504-timerfd-never-made': ('qev/ev.c', '        if (timerfd >= 0) {\n            fd_intern(timerfd); /* just to be sure */', '        if (timerfd >= 0 && 0) {\n            fd_intern(timerfd); /* just to be sure */'),
    'E505-infy-never-made': ('qev/ev.c', '    ev_check_2625(EV_A);\n\n    fs_fd = infy_newfd();', '    ev_check_2625(EV_A);\n\n    fs_fd = -1;'),
    'E506-evsys-io-setup-refuses': ('qev/ev_linuxaio.c', '    return ev_syscall2(SYS_io_setup, nr_events, ctx_idp);', '    return (void) nr_events, (void) ctx_idp, errno = EAGAIN, -1;'),
})

# ---- round 45 (review 44 m1): loop_init declining what its flags did not ask -- a defect, never "the user's choice"
MUTANTS.update({
    'E507-loopinit-declines-timerfd': ('qev/ev.c', '        timerfd = flags & EVFLAG_NOTIMERFD ? -1 : -2;', '        timerfd = -1;'),
    'E508-loopinit-declines-inotify': ('qev/ev.c', '        fs_fd = flags & EVFLAG_NOINOTIFY ? -1 : -2;', '        fs_fd = -1;'),
})

# ---- round 46: ev.c's raw syscall wrappers (the x86-64 asm path) -- ev_syscall4 declaring three arguments, the asm
# not naming r6 (r9) as an input
MUTANTS.update({
    'E509-syscall-r10-not-loaded': ('qev/ev.c', '    register unsigned long r10 __asm__("r10") = a4;', '    register unsigned long r10 __asm__("r10");'),
    'E510-syscall-r9-not-an-input': ('qev/ev.c', '"r"(r10), "r"(r8), "r"(r9) : "rcx"', '"r"(r10), "r"(r8) : "rcx"'),
})


# ---- round 47 (review 46 m3): an interrupted wait ends the pass -- linux aio's `interrupted` dropped, io_uring's EINTR
# retried; test-loops' signal-mid-wait legs must catch them
MUTANTS.update({
    'E511-linuxaio-interrupted-wait-waits-on': ('qev/ev_linuxaio.c', '        if (told || interrupted || !timed)', '        if (told || !timed)'),
    'E512-iouring-interrupted-wait-retried': ('qev/ev_iouring.c', 'if (ret < 0 && errno == EINTR) {\n                    return;', 'if (ret < 0 && errno == EINTR) {\n                    continue;'),
})

# ---- round 48 (review 47 m3): select and kqueue retry an interrupted wait for the time left -- dropped, the whole
# timeout re-armed at each interruption; test-loops' select leg (Linux) and kqueue leg (macOS, qev's CI) catch them
MUTANTS.update({
    'E513-select-interrupted-wait-rearms-the-whole-timeout': ('qev/ev_select.c', '            if (timed)\n                timeout = wait_left(&deadline, whole);', '            if (0)\n                timeout = wait_left(&deadline, whole);'),
    'E514-kqueue-interrupted-wait-rearms-the-whole-timeout': ('qev/ev_kqueue.c', '                if (timed && blocktime > 0.)\n', '                if (0 && blocktime > 0.)\n'),
})

# ---- round 49 (review 48 m1, m3, d2, d5): wait_left()'s floor and ceiling, select's deadline taken late, r8 -- caught by
# test-loops (select's legs: E515 at 0.66 s, E516 aborts on EINVAL), wallclock (E519) and linux-internals-size (E518)
MUTANTS.update({
    'E515-select-deadline-taken-at-the-first-interruption': ('qev/ev_select.c', '            if (timed)\n                timeout = wait_left(&deadline, whole);', '            if (timed) {\n                static ev_tstamp lazy;\n                if (eintr == 0)\n                    lazy = get_clock() + whole;\n                timeout = wait_left(&lazy, whole);\n            }'),
    'E516-wait-left-under-none': ('qev/ev.c', '    return left < 0. ? 0. : left;', '    return left;'),
    'E518-syscall-r8-not-an-input': ('qev/ev.c', '"r"(r10), "r"(r8), "r"(r9) : "rcx"', '"r"(r10), "r"(r9) : "rcx"'),
    'E519-wait-left-past-the-whole-wait': ('qev/ev.c', '    if (ecb_expect_false(left > whole)) { /* a wall clock stepped back: this step absorbed */', '    if (0) { /* a wall clock stepped back: this step absorbed */'),
})

# ---- round 50 (review 49 m1, d1): the deadline of a wait that follows an io collect interval's sleep, and a wall
# clock's step back absorbed once -- caught by test-loops' collect-interval legs (E521: the pass ends at the signal, its
# timer unfired) and by wallclock under a signal every 30 ms (E522: round 49e's form, the ceiling alone -- every retry
# the whole wait again, ~5.4 s). E516 and E519 above are re-anchored on wait_left()'s new form.
MUTANTS.update({
    'E521-wait-deadline-ignores-the-collect-interval': ('qev/ev.c', '    return (ecb_expect_false(io_blocktime) ? get_clock() : mn_now) + timeout;', '    return mn_now + timeout;'),
    'E522-wait-left-absorbs-no-step': ('qev/ev.c', '        *deadline = now + whole;\n        return whole;', '        return whole;'),
})

# ---- round 51 (review 50 m2, d1, d2, d10, M1): what follows an io collect interval's sleep -- io_uring's timerfd and
# linux aio's deadline armed for the loop's time (E523: test-loops' io_uring pass ends at 0.25 s; E524: internals'
# order B under an interval ends at the wake), ev_run subtracting the sleep it asked for (E525: test-loops' two legs
# whose signal is for the sleep, 0.30 s and 0.60 s) or leaving the wait after it without a ceiling (E528: wallclock, the
# clock stepped back in the sleep, ~5.4 s); "this wait has a deadline" read from the deadline's value (E526 select: on
# wallclock before the epoch, ~7.9 s; E527 kqueue: macOS, the CI's); the logger's timestamp (E529: nanolog-record).
# E494, E511, E513, E514, E515 and E519 above are re-anchored on the forms review 50's fixes gave their lines.
MUTANTS.update({
    'E523-iouring-timerfd-armed-for-the-loops-time': ('qev/ev_iouring.c', '        tfd_to = wait_deadline(EV_A_ timeout);', '        tfd_to = mn_now + timeout;'),
    'E524-linuxaio-deadline-from-the-loops-time': ('qev/ev_linuxaio.c', '        deadline = wait_deadline(EV_A_ timeout);', '        deadline = mn_now + timeout;'),
    'E525-collect-sleep-subtracted-as-asked': ('qev/ev.c', '                        waittime = wait_left(&end, planned);', '                        waittime = planned - sleeptime;'),
    'E526-select-deadline-under-zero-is-none': ('qev/ev_select.c', '            if (timed)\n                timeout = wait_left(&deadline, whole);', '            if (deadline > 0.)\n                timeout = wait_left(&deadline, whole);'),
    'E527-kqueue-deadline-under-zero-is-none': ('qev/ev_kqueue.c', '                if (timed && blocktime > 0.)\n', '                if (deadline > 0. && blocktime > 0.)\n'),
    'E528-collect-sleep-wait-has-no-ceiling': ('qev/ev.c', '                        waittime = wait_left(&end, planned);', '                        waittime = end - get_clock() < 0. ? 0. : end - get_clock();'),
    'E529-nanolog-timestamp-month-from-zero': ('qb/src/qb/vendor/nanolog/nanolog.cpp', 'gmtime.tm_year + 1900, gmtime.tm_mon + 1, gmtime.tm_mday,', 'gmtime.tm_year + 1900, gmtime.tm_mon, gmtime.tm_mday,'),
})

# ---- round 52 (review 51 m1, m4, d1, d2, d6): the descriptor census's judgment of a descriptor of the process closed
# under a case (E530: back to a note; E531: no settle window at the process's first census -- another thread's
# descriptor taken for the process's own; E532: the list made again at every start -- one opened after the first census
# judged), each caught by a case of TheDescriptorCensus in close-after-peer-posix; io_uring's standing timerfd (E533: its
# early expiry tells again; E534: the wait made again tested against the standing deadline -- test-loops' two
# standing-deadline legs, 0.10 s and at once; the plan's third, the poll's timeout read from the standing deadline, is
# equivalent once the wait made again arms the timerfd first: r52_plant.py m4-poll-from-standing, MISSED by a run);
# what ev_run hands time_update around an io collect interval's sleep (E535: the sleep as asked, not the planned block
# -- wallclock's overrun-sleep leg, the timer 2.0 s away again; E536: a sleep not taken left under 0 -- wallclock's
# sleep-not-taken leg, the timer unfired); the logger's signed count (E537: read as unsigned again; E538: truncated,
# not floored -- nanolog-record's clock before 1970). E523 above is re-anchored (tfd_to is declared before its block),
# and E490 (a told event is counted in the branch that tells the loop's timerfd apart).
MUTANTS.update({
    'E530-census-closed-under-the-case-is-a-note': ('qb/tests/io/shared/close_after_peer_support.h', '            if (_process->holds(before))', '            if (false && _process->holds(before))'),
    'E531-census-first-start-has-no-settle-window': ('qb/tests/io/shared/close_after_peer_support.h', '        for (int pause_ms = 1; pause_ms <= 128; pause_ms *= 2) {', '        for (int pause_ms = 1; pause_ms <= 0; pause_ms *= 2) {'),
    'E532-census-own-list-made-again-at-every-start': ('qb/tests/io/shared/close_after_peer_support.h', '        if (_process->taken) {', '        if (false && _process->taken) {'),
    'E533-iouring-early-timerfd-expiry-tells': ('qev/ev_iouring.c', '                *tfd_fired = 1;\n            else\n                ++told;', '                *tfd_fired = 1;\n            ++told;'),
    'E534-iouring-rewait-tested-on-the-standing-deadline': ('qev/ev_iouring.c', '        if (timeout < 0. || left > 0.) {', '        if (timeout < 0. || (iouring_tfd_to < EV_TSTAMP_HUGE && iouring_tfd_to > now)) {'),
    'E535-collect-sleep-block-is-the-sleep-asked': ('qev/ev.c', "                        sleeptime = planned - waittime; /* with waittime, the planned block: time_update's below */", '                        ;'),
    'E536-sleep-not-taken-left-under-zero': ('qev/ev.c', '                        sleeptime = EV_TS_CONST(0.);', '                        ;'),
    'E537-nanolog-count-read-as-unsigned': ('qb/src/qb/vendor/nanolog/nanolog.cpp', '    std::int64_t seconds     = count / 1000000;\n    std::int64_t microsecond = count % 1000000;', '    std::int64_t seconds     = static_cast<std::int64_t>(static_cast<std::uint64_t>(count) / 1000000);\n    std::int64_t microsecond = static_cast<std::int64_t>(static_cast<std::uint64_t>(count) % 1000000);'),
    'E538-nanolog-count-truncated-not-floored': ('qb/src/qb/vendor/nanolog/nanolog.cpp', '    if (microsecond < 0) {', '    if (false && microsecond < 0) {'),
})

# ---- round 53 (review 52 m2, m3, d1, d2, d3, d6; P4): epoll's blocking wait whose events fed nothing (E539: the wait not
# made again -- test-loops' two stopped-ready legs on epoll, 0.000 s; E540: the EPERM list's non-blocking pass not made
# again -- the regular-file leg alone; E541: an event fed and not counted -- the ready leg waits the 0.5 s); io_uring's
# wait made again without a monotonic clock (E542: no ceiling -- wallclock's io_uring leg, ~5.4 s; E543, review 51 m4's
# mutant (a), the poll's timeout from the standing deadline: equivalent with a monotonic clock (round 52, deviation 2),
# and in a build without one, where the timerfd is never armed, a poll of INT_MAX ms -- the same leg never ends); the
# census (E544: an anonymous inode's kind not compared -- the epoll set and the eventfd at its number; E545: a
# descriptor of the process gone between two censuses dropped unsaid; E546: end() keeping a closed one -- judged twice;
# E547: start() keeping what its scan no longer showed -- the note never made); P4 (E548: the fixture's wait for the
# session's handshake answering as soon as the session exists -- ASessionWhosePeerReset...; E549: a close "at once" that
# reads and drops what is readable first -- the two at-once cases with input unread). E534 is re-anchored (the wait
# made again is tested on what wait_left() leaves).
MUTANTS.update({
    'E539-epoll-a-wait-that-fed-nothing-ends-the-pass': ('qev/ev_epoll.c', '        timeout = wait_left(&deadline, whole);', '        break;'),
    'E540-epoll-the-eperm-lists-pass-ends-at-once': ('qev/ev_epoll.c', '    return !fed && (eventcnt || forced) && !postfork;', '    return !fed && eventcnt && !postfork;'),
    'E541-epoll-a-fed-event-uncounted': ('qev/ev_epoll.c', '        fed |= got & want;\n', ''),
    'E542-iouring-rewait-has-no-ceiling': ('qev/ev_iouring.c', '            left = wait_left(&tfd_to, timeout);', '            left = tfd_to - get_clock();'),
    'E543-iouring-poll-timeout-from-the-standing-deadline': ('qev/ev_iouring.c', '            else if (tfd_to > now) {', 'tfd_to', 'iouring_tfd_to', 360),
    'E544-census-anonymous-inode-kind-ignored': ('qb/tests/io/shared/close_after_peer_support.h', ' && type == other.type && kind == other.kind;', ' && type == other.type;'),
    'E545-census-gone-between-censuses-unsaid': ('qb/tests/io/shared/close_after_peer_support.h', '                _gone_before += "; " + own.text;\n', ''),
    'E546-census-judged-twice': ('qb/tests/io/shared/close_after_peer_support.h', '        _process->keep([&numbers](Descriptor const &own) {', '        if (false) _process->keep([&numbers](Descriptor const &own) {'),
    'E547-census-start-keeps-what-it-no-longer-saw': ('qb/tests/io/shared/close_after_peer_support.h', '                if (seen && seen->same_file_as(own))\n                    return true;', '                if (true || (seen && seen->same_file_as(own)))\n                    return true;'),
    'E548-tls-settle-session-answers-at-once': ('qb/tests/io/system/tls/tls-close-notify.cpp', '            return ssl != nullptr && SSL_is_init_finished(ssl) != 0;', '            return ssl != nullptr;'),
    'E549-at-once-close-drops-input-first': ('qb/src/qb/io/async/lingering_close.cpp', '    if (bound <= qb::duration::zero()) {\n        ::QB_CLOSESOCKET(socket);\n        return;\n    }\n', '    if (bound <= qb::duration::zero()) {\n        std::size_t gone = 0;\n        static_cast<void>(qb::io::socket::set_nonblocking(socket, true));\n        static_cast<void>(drop_input(socket, 8, gone));\n        ::QB_CLOSESOCKET(socket);\n        return;\n    }\n'),
})

# ---- round 54 (review 53 m2, m3, d1, d4; the pilot's P1, P2): epoll's verdict without its `!postfork` term (E550: a
# removal the kernel refuses -- a dup keeping the file, another file at its number -- has the wait made again on the
# same event, a spin to the deadline: test-loops' two refused-removal legs count thousands of waits, qb's
# closed-descriptor-pass its case under epoll); io_uring's poll(2) that slept its timeout out waiting again (E551:
# wallclock's io_uring leg, the clock stepped back by another thread, 0.8 s); the census ended twice (E552: a later end
# says again what an earlier end told -- the first census case's `again.note`; E553: the note of what went between two
# censuses said at every end -- the gone-between case's `again.note`); the fixtures' pump() back to a window that may
# run no pass (E554: close-after-peer's APumpOfNoTimeRunsOneLoopPass); linux aio's embedded epoll set (E555: its
# poll's completion found in the ring as the pass begins tells as before -- test-linux-internals' ES_AT_START, and
# ES_RESUBMIT; E556: its poll not submitted again after a drain that fed nobody -- ES_RESUBMIT, its 0.5 s timer; E557:
# its completion in the wait tells as before -- ES_MID_WAIT; E558: the reify flag the parse set left on the poll
# submitted again, so that fd_event() feeds its next completion to nobody -- ES_RESUBMIT). E551 follows the slept-out
# verdict's final form: `timeout` left 0, round 53's test kept (E489's anchor, as round 53 had it); a flag of its own,
# `blocking` cleared, and the test read from `timeout` each cost clang 19's NOWAIT pass (exc-r54x-1.log, exc-r54z-1/2,
# exc-r54a-1.log, exc-r54a2-1.log, exc-r54a3-1.log).
MUTANTS.update({
    'E550-epoll-a-refused-removal-waits-again': ('qev/ev_epoll.c', '    return !fed && (eventcnt || forced) && !postfork;', '    return !fed && (eventcnt || forced);'),
    'E551-iouring-a-poll-slept-out-waits-again': ('qev/ev_iouring.c', '            if (ret == 0 && pms >= 0 && pms < INT_MAX)\n                timeout = EV_TS_CONST(0.);\n', ''),
    'E552-census-an-end-says-again-what-an-earlier-end-told': ('qb/tests/io/shared/close_after_peer_support.h', '            if (std::find(_said.begin(), _said.end(), before.fd) != _said.end())\n                return;\n', ''),
    'E553-census-gone-between-said-at-every-end': ('qb/tests/io/shared/close_after_peer_support.h', '        if (!_gone_before.empty() && !_gone_before_said)', '        if (!_gone_before.empty())'),
    'E554-pump-runs-no-pass-past-its-window': ('qb/tests/io/shared/close_after_peer_support.h', '    do {\n        qb::io::async::run(EVRUN_NOWAIT);\n        std::this_thread::sleep_for(std::chrono::milliseconds(1));\n    } while (steady::now() < until);', '    while (steady::now() < until) {\n        qb::io::async::run(EVRUN_NOWAIT);\n        std::this_thread::sleep_for(std::chrono::milliseconds(1));\n    }'),
    'E555-linuxaio-epoll-set-completion-at-start-tells': ('qev/ev_linuxaio.c', '        if (ecb_expect_false(told == 1 && epoll_check && ev_is_pending(&linuxaio_epoll_w)))\n            told = linuxaio_epoll_tells(EV_A);\n', ''),
    'E556-linuxaio-epoll-set-poll-not-submitted-again': ('qev/ev_linuxaio.c', '    if (evsys_io_submit(linuxaio_ctx, 1, &iocb) != 1) {', '    if (0) {'),
    'E557-linuxaio-epoll-set-completion-in-the-wait-tells': ('qev/ev_linuxaio.c', '            if (ecb_expect_false(got == 1 && !told && epoll_check && ev_is_pending(&linuxaio_epoll_w)))\n                got = linuxaio_epoll_tells(EV_A); /* the embedded epoll set\'s poll alone: as its drain says */\n', ''),
    'E558-linuxaio-epoll-set-reify-left-pending': ('qev/ev_linuxaio.c', '    anfds[fd].reify  = 0; /* its entry in fdchanges stays: a reify of no flag and no change does nothing */\n', ''),
})

# ---- round 54, after the chain (review 53 d3): the TLS cases' settled start answering at once (E559: settle_started()
# waits for nothing -- the cases that relied on a 20 ms pump now assert what it stood for: AnAtOnceCloseWithInputUnread...
# counts the settling line as the one message read).
MUTANTS.update({
    'E559-tls-settle-started-answers-at-once': ('qb/tests/io/system/tls/tls-close-notify.cpp', '    ASSERT_TRUE(pump_while_not([&] { return client.messages == before + 1; }))', '    ASSERT_TRUE(pump_while_not([&] { return client.messages >= before; }))'),
})

# ---- round 55 (review 54 m1): the two terms linux aio's linuxaio_epoll_tells() rests on -- that the one completion
# that told is the embedded epoll set's poll. E560: the count at the ring as the pass begins loosened to "one or more"
# (test-linux-internals' EC_RING: a pipe's completion beside the set's, the set's drain feeding nobody -- the pass
# waits its 1 s out, the pipe's event pending); E561: the start guard dropped, the set's watcher pending before the
# parse taken for this parse's (EC_PENDING: a no-op invoke-pending callback leaves it pending into the pass, a pipe's
# completion alone in the ring -- the in-flight poll submitted a second time, the pass waits its 1 s out); E562: the
# count in the wait loosened likewise (EC_WAIT: both completions in the same wait). Two mutants for the two counts,
# each held by its own leg.
MUTANTS.update({
    'E560-linuxaio-epoll-tells-for-more-than-one-at-the-ring': ('qev/ev_linuxaio.c', '        if (ecb_expect_false(told == 1 && epoll_check && ev_is_pending(&linuxaio_epoll_w)))', '        if (ecb_expect_false(told >= 1 && epoll_check && ev_is_pending(&linuxaio_epoll_w)))'),
    'E561-linuxaio-epoll-check-ignores-a-set-left-pending': ('qev/ev_linuxaio.c', '    int const       epoll_check   = timed && !ev_is_pending(&linuxaio_epoll_w);', '    int const       epoll_check   = timed;'),
    'E562-linuxaio-epoll-tells-for-more-than-one-in-the-wait': ('qev/ev_linuxaio.c', '            if (ecb_expect_false(got == 1 && !told && epoll_check && ev_is_pending(&linuxaio_epoll_w)))', '            if (ecb_expect_false(got >= 1 && !told && epoll_check && ev_is_pending(&linuxaio_epoll_w)))'),
})

# ---- round 55 (review 54 m3, d6): the oneway-batch bench's source guard dropped (E564: its global allocation
# functions replaced under clang's ThreadSanitizer again -- a COMPILE witness: the root's sanitize-thread preset with
# QB_BUILD_BENCHMARKS, clang 19, its target linked: the duplicate definitions against libclang_rt.tsan_cxx are the
# catch); the census's look reading a failed readlink() as "closed" without fcntl()'s word (E565: caught by the planted
# case of r55_plant's look-unreadable -- no environment here makes a readlink of an open descriptor fail, so the
# mutant's witness runs with that plant).
MUTANTS.update({
    'E564-oneway-batch-replaces-the-allocator-under-tsan': ('qbm/redis/tests/benchmark/client/oneway-batch.bench.cpp', '#define QB_ONEWAY_BATCH_COUNTS_ALLOCATIONS 0\n', '#define QB_ONEWAY_BATCH_COUNTS_ALLOCATIONS 1\n'),
    'E565-census-readlink-failure-read-as-closed': ('qb/tests/io/shared/close_after_peer_support.h', '        if (n <= 0 && ::fcntl(fd, F_GETFD) == -1 && errno == EBADF) {', '        if (n <= 0) {'),
})

# ---- round 55 (L2): twelve needles the re-wrap of the lot's comment lines moved, re-anchored -- each paragraph it
# changed put in its new form in `old` and `new` alike (exc/r55/reanchor.py, from exc/r55/pre-l2/); E118 and E245, whose
# needles began inside a re-wrapped paragraph, by hand. The mutations themselves are as before; these entries replace
# the earlier ones of the same ids.
MUTANTS.update({
    'E184-quic-drain-frees-the-chunk-after-its-send': ('qb/src/qb/io/async/quic/io_handler.h', "                auto &out   = session.out();\n                auto  chunk = std::move(out);\n                out.reset();\n                const auto size = chunk.size();\n                // Nothing of a stream that is gone leaves, nor what was written after its FIN -- `operator<<` and the\n                // io base's variadic `publish()` of a type of one's own write past a refusal -- dropped here, for every\n                // facade, and not counted as written (reviews 6 and 7).\n                if (!stream_gone(session) && !fin_already_sent(session)) [[likely]] {\n                    try {\n                        send(session.connection_id(), session.id(),\n                             std::span<const std::byte>(reinterpret_cast<const std::byte *>(chunk.begin()), size), false);\n                    } catch (...) {\n                        // The backend refused the chunk -- its own failure: a handler's is held by the call around the\n                        // send. Going on, the stream had a hole where the chunk was, what follows read in its place:\n                        // the session ends (buffer_overflow), settled where it was refused -- disposed of, its stream\n                        // reset (refused_send_ends(); review 8, m3; review 9).\n                        end_on_refused_send(session);\n                        throw;\n                    }\n                    if constexpr (requires(StreamSession &s) { s.account_written(size); })\n                        session.account_written(size);\n                }\n                if (out.empty()) [[likely]] {\n                    chunk.reset();\n                    out = std::move(chunk);\n                }\n", '                auto      &out  = session.out();\n                const auto size = out.size();\n                if (!stream_gone(session) && !fin_already_sent(session)) [[likely]] {\n                    try {\n                        send(session.connection_id(), session.id(),\n                             std::span<const std::byte>(reinterpret_cast<const std::byte *>(out.begin()), size), false);\n                    } catch (...) {\n                        end_on_refused_send(session);\n                        throw;\n                    }\n                    if constexpr (requires(StreamSession &s) { s.account_written(size); })\n                        session.account_written(size);\n                }\n                out.free_front(size);\n                if (out.empty())\n                    out.reset();\n                else\n                    out.reorder();\n'),
    'E258-quic-failed-transport-batch-dispatched-past-a-reconnect': ('qb/src/qb/io/async/quic/endpoint.h', '                    if (_transport_epoch != epoch) [[unlikely]]\n                        break; // the transport failed, or a start began another generation, under this batch: the\n                               // rest is of connections that are gone -- a start kept from it the closes it tells\n                               // (review 13, m2)\n', '                    static_cast<void>(epoch);\n'),
    'E273-quic-unreplaced-gone-stream-reset': ('qb/src/qb/io/async/quic/io_handler.h', "            if (!goes_on && (!ok || reason_of(*session) != 0)) [[unlikely]] {\n                // It ended, and its stream is no longer its own -- it closed whole under the read, a handler cleared\n                // its connection's sessions or registered another session for it, or (a type of one's own) the registry\n                // let go of it --: disposed of here, whatever it queued, its stream not reset -- no hand-over is its\n                // own any more (review 9; review 10; review 11, m-1: round 11 reset it again, its close told twice;\n                // review 12, m4: one with output queued was left, never told its end).\n                if (consumed > 0)\n                    credit(ev.connection_id, ev.id, consumed);\n                end_session(*session, ended_stream::reset, credit);\n                return fed::gone;\n            }\n            if (!ok && goes_on && session->pendingWrite() == 0 && !ended_by_its_protocol(*session)) {", "            if (!goes_on && (!ok || reason_of(*session) != 0) && session->pendingWrite() > 0) [[unlikely]] {\n                // It ended, and its stream is no longer its own -- it closed whole under the read, a handler cleared\n                // its connection's sessions or registered another session for it, or (a type of one's own) the registry\n                // let go of it --: disposed of here, whatever it queued, its stream not reset -- no hand-over is its\n                // own any more (review 9; review 10; review 11, m-1: round 11 reset it again, its close told twice;\n                // review 12, m4: one with output queued was left, never told its end).\n                if (consumed > 0)\n                    credit(ev.connection_id, ev.id, consumed);\n                end_session(*session, ended_stream::reset, credit);\n                return fed::gone;\n            }\n            if (!ok && session->pendingWrite() == 0 && !ended_by_its_protocol(*session)) {"),
    'E303-quic-native-packet-built-before-the-write-is-recorded': ('qb/src/qb/io/quic.cpp', "            // What the write took, recorded first -- nothing here allocates --, then the packet: an allocation that\n            // fails building it loses the packet, whose frames ngtcp2's loss recovery sends again.\n            if (datagram && datagram_accepted) {\n                entry.ledger = nullptr; // in flight: its entry stays\n                ++_stats.datagrams_sent;\n                _pending_datagrams.pop_front();\n            } else if (datalen >= 0 && !_pending_streams.empty()) {\n                auto      &item      = _pending_streams.front();\n                const auto remaining = item.data.size() - item.sent_offset;\n                const auto consumed  = std::min<std::size_t>(remaining, static_cast<std::size_t>(datalen));\n                item.sent_offset += consumed;\n                if (item.sent_offset == item.data.size()) { // only a chunk that fits a packet ends: its place was made\n                    _inflight_streams.back() = std::move(item);\n                    place.streams            = nullptr;\n                    _pending_streams.pop_front();\n                }\n            }\n            ngtcp2_conn_update_pkt_tx_time(_conn, now);\n\n            packet pkt;\n            fill_packet_path(pkt, ps);\n            pkt.payload.assign(reinterpret_cast<std::byte *>(buf.data()), reinterpret_cast<std::byte *>(buf.data() + written));\n            _packets.push_back(std::move(pkt));\n            ++_stats.packets_sent;\n            _stats.bytes_sent += static_cast<std::uint64_t>(written);\n", "            packet pkt;\n            fill_packet_path(pkt, ps);\n            pkt.payload.assign(reinterpret_cast<std::byte *>(buf.data()), reinterpret_cast<std::byte *>(buf.data() + written));\n            _packets.push_back(std::move(pkt));\n            ++_stats.packets_sent;\n            _stats.bytes_sent += static_cast<std::uint64_t>(written);\n            // What the write took, recorded first -- nothing here allocates --, then the packet: an allocation that\n            // fails building it loses the packet, whose frames ngtcp2's loss recovery sends again.\n            if (datagram && datagram_accepted) {\n                entry.ledger = nullptr; // in flight: its entry stays\n                ++_stats.datagrams_sent;\n                _pending_datagrams.pop_front();\n            } else if (datalen >= 0 && !_pending_streams.empty()) {\n                auto      &item      = _pending_streams.front();\n                const auto remaining = item.data.size() - item.sent_offset;\n                const auto consumed  = std::min<std::size_t>(remaining, static_cast<std::size_t>(datalen));\n                item.sent_offset += consumed;\n                if (item.sent_offset == item.data.size()) { // only a chunk that fits a packet ends: its place was made\n                    _inflight_streams.back() = std::move(item);\n                    place.streams            = nullptr;\n                    _pending_streams.pop_front();\n                }\n            }\n            ngtcp2_conn_update_pkt_tx_time(_conn, now);\n"),
    'E328-quic-timeout-failure-skips-the-drains': ('qb/src/qb/io/async/quic/endpoint.h', '        try {\n            _backend->on_timeout(std::chrono::steady_clock::now());\n        } catch (...) {\n            // Its own failure -- an allocation building a packet --: held, and the drains below still run and re-arm\n            // the timer; unwound from here, nothing was written until a datagram came (Huly QB-1283, review 13, d5).\n            hold("a QUIC endpoint backend\'s on_timeout()");\n        }\n', '        _backend->on_timeout(std::chrono::steady_clock::now());\n'),
    'E329-quic-datagram-failure-skips-the-drains': ('qb/src/qb/io/async/quic/endpoint.h', '                try {\n                    _backend->on_udp_datagram(\n                        {remote, _local_endpoint, std::span<const std::byte>(buffer.data(), static_cast<std::size_t>(ret))});\n                } catch (...) {\n                    // Its own failure -- an allocation building the packet it answers with --: held, and the drains\n                    // below still run, the timer re-armed (Huly QB-1283, review 13, d5).\n                    hold("a QUIC endpoint backend\'s on_udp_datagram()");\n                    break;\n                }\n', '                _backend->on_udp_datagram(\n                    {remote, _local_endpoint, std::span<const std::byte>(buffer.data(), static_cast<std::size_t>(ret))});\n'),
    'E334-quic-native-datagram-counted-before-queued': ('qb/src/qb/io/quic.cpp', "        // Counted once queued, as a stream's chunk: a queue that cannot take it (an allocation) throws with nothing\n        // taken -- the send's refusal --, and counted before, its bytes and its frame were never given back (Huly\n        // QB-1283, review 13, m4: found by the DATAGRAM half of the allocation sweep).\n        _pending_datagrams.push_back(std::move(item));\n        ++_next_datagram_id;\n        _queued_datagram_bytes += size;\n        ++_queued_datagram_frames;\n", '        ++_next_datagram_id;\n        _queued_datagram_bytes += size;\n        ++_queued_datagram_frames;\n        _pending_datagrams.push_back(std::move(item));\n'),
    'E386-quic-close-connection-unwinds-past-its-drains': ('qb/src/qb/io/async/quic/endpoint.h', '        try {\n            _backend->close_connection(connection_for(connection_id), application_error_code, reason);\n        } catch (...) {\n            // Its own failure -- an allocation building the CONNECTION_CLOSE --: held, and what it queued before it --\n            // the native one queues the close past such a failure -- drained and told before the call goes on with it,\n            // as close() holds its backend\'s close (Huly QB-1283, review 20, 8; review 18, 2).\n            hold("a QUIC endpoint backend\'s close_connection()");\n        }\n', '        _backend->close_connection(connection_for(connection_id), application_error_code, reason);\n'),
    'E439-quic-listen-refused-after-its-take-out': ('qb/src/qb/io/async/quic/endpoint.h', "        if (_closing_depth > 0) [[unlikely]]\n            return false; // from a handler its own close() tells: listen once that close returned (Huly QB-1283, review 13, m2)\n        // The call's own scope, first: what a handler told during the start throws goes on once the start is done,\n        // never from its middle -- the owned backend not replaced, the socket not bound (Huly QB-1283, review 14, m-A).\n        call_scope call{*this};\n        bool       started = false;\n        try {\n            restart_after_close(); // a native backend whose creation throws: what the take-out kept is told all the same\n", "        // The call's own scope, first: what a handler told during the start throws goes on once the start is done,\n        // never from its middle -- the owned backend not replaced, the socket not bound (Huly QB-1283, review 14, m-A).\n        call_scope call{*this};\n        bool       started = false;\n        try {\n            restart_after_close(); // a native backend whose creation throws: what the take-out kept is told all the same\n            if (_closing_depth > 0) [[unlikely]]\n                return false;\n"),
    'E71-quic-server-tells-the-endpoint-the-data-a-session-ended-on': ('qb/src/qb/io/async/quic/io_handler.h', "        auto session = session_handle(ev.connection_id, ev.id);\n        // A hand-over that ended the transport -- its send's drain failed, the close's handler connected again --: the\n        // old connection's data is not told (review 13, m1).\n        if (later == 0) [[likely]]\n            return !session || (hand_over(ep, *session, server_role) == stream_end::open && same());\n        // It ended under the read: what the read consumed is given back after its hand-over's reset or FIN -- and given\n        // back when that hand-over throws (review 12, d2).\n        auto end = stream_end::open;\n        end_then_give(\n            [&] {\n                if (session)\n                    end = hand_over(ep, *session, server_role);\n            },\n            [&] { give(ev.connection_id, ev.id, later); });\n        return end == stream_end::open && same();", "        auto session = session_handle(ev.connection_id, ev.id);\n        // A hand-over that ended the transport -- its send's drain failed, the close's handler connected again --: the\n        // old connection's data is not told (review 13, m1).\n        if (later == 0) [[likely]]\n            return !session || ((hand_over(ep, *session, server_role) != stream_end::open || true) && same());\n        // It ended under the read: what the read consumed is given back after its hand-over's reset or FIN -- and given\n        // back when that hand-over throws (review 12, d2).\n        auto end = stream_end::open;\n        end_then_give(\n            [&] {\n                if (session)\n                    end = hand_over(ep, *session, server_role);\n            },\n            [&] { give(ev.connection_id, ev.id, later); });\n        return (end != stream_end::open || true) && same();"),
    'E118-quic-feed-drops-an-ended-stream-uncredited': ('qb/src/qb/io/async/quic/io_handler.h', '            // back (review 5, d1: feed_stream_data() dropped it uncredited). The facades drop it before this.\n            if (!ev.payload.empty())\n                credit(ev.connection_id, ev.id, ev.payload.size());\n            return fed::dropped;', '            // back (review 5, d1: feed_stream_data() dropped it uncredited). The facades drop it before this.\n            return fed::dropped;'),
    'E245-quic-failure-after-the-take-read-as-refusal': ('qb/src/qb/io/async/quic/endpoint.h', '        // bytes again; review 18, 6).\n        drain_backend();\n', '        // bytes again; review 18, 6).\n        drain_backend_packets();\n        drain_backend_events();\n'),
})

# ---- round 56 (review 55 m1, m2, d2, d3, d6; the pilot's A): E566, wepoll's wait taking GetQueuedCompletionStatusEx's
# own time-out for its deadline again (m2: the shim build of test-wepoll -- the call returns WAIT_TIMEOUT at half its
# time-out -- ends every pass of case 9 with its timer unfired); E567, the leak term dropped from uri-alloc's CMake gate
# and E568 from string.cpp's source guard (m1: COMPILE witnesses -- a clang 19 QB_SANITIZE=leak build links the
# replacement against libclang_rt.lsan's strong forms: duplicate definitions); E569, readlink's ENOENT sent to fcntl()
# again (d3: caught by the planted case of r56_plant's look-enoent); E565 re-anchored on the new condition (the fcntl()
# confirmation removed: look-unreadable's planted case); E570, the census case's identity compare loosened back to the
# number and the type (d2: r56_plant's census-churn-lowest, another thread's /dev/urandom at kept's number); E571, the
# EC_WAIT witness's time left in the pass (d6: r56_plant's ec-wait-slow); E572, the runner-image guard's check removed
# (A: its battery reads MISSED).
MUTANTS.update({
    'E566-wepoll-wait-ends-at-its-own-time-out': ('qev/wepoll.c', '        if (result < 0 && GetLastError() != WAIT_TIMEOUT)\n            break; /* Error. */\n', '        if (result < 0)\n            break; /* Error. */\n'),
    'E567-uri-alloc-gate-without-the-leak-term': ('qb/tests/io/unit/CMakeLists.txt', '(QB_SANITIZE MATCHES "thread|memory|dataflow" OR (QB_SANITIZE MATCHES "leak" AND NOT QB_SANITIZE MATCHES "address"))', 'QB_SANITIZE MATCHES "thread|memory|dataflow"'),
    'E568-string-guard-without-the-leak-term': ('qb/tests/core/unit/container/string.cpp', '(__has_feature(leak_sanitizer) && !__has_feature(address_sanitizer)', '(0 && !__has_feature(address_sanitizer)'),
    'E569-census-readlink-enoent-asked-of-fcntl': ('qb/tests/io/shared/close_after_peer_support.h', '        if ((n < 0 && why == ENOENT) || (n <= 0 && why != ENOENT && ::fcntl(fd, F_GETFD) == -1 && errno == EBADF)) {', '        if (n <= 0 && ::fcntl(fd, F_GETFD) == -1 && errno == EBADF) {'),
    'E565-census-readlink-failure-read-as-closed': ('qb/tests/io/shared/close_after_peer_support.h', '        if ((n < 0 && why == ENOENT) || (n <= 0 && why != ENOENT && ::fcntl(fd, F_GETFD) == -1 && errno == EBADF)) {', '        if ((n < 0 && why == ENOENT) || (n <= 0 && why != ENOENT)) {'),
    'E570-census-said-again-judged-by-the-number': ('qb/tests/io/system/tcp/close-after-peer-posix.cpp', '    EXPECT_EQ(again.note.find(kept_text), std::string::npos) << "a census ended twice said again what its first end told: "', '    EXPECT_EQ(again.note.find("fd " + std::to_string(kept) + " ("), std::string::npos) << "a census ended twice said again what its first end told: "'),
    'E571-ec-wait-witness-counted-in-the-pass': ('qev/tests/test-linux-internals.c', '        *took = ev_time() - began - (mode == EC_WAIT ? ec_wait_spent : 0.); /* the pass alone (review 55 d6) */', '        *took = ev_time() - began;'),
    'E572-runner-images-guard-checks-nothing': ('dev/agent/check-runner-images.py', '                for m in FLOATING.finditer(code):', '                for m in FLOATING.finditer(""):'),
})

# ---- round 56 (review 55 m3): QB_SANITIZE=address with clang-cl refused at configure, the refusal made a warning
# (E573: a CONFIGURE witness -- the root configured with clang-cl and QB_SANITIZE=address goes on, and uri-alloc's link
# fails on undefined __asan_* symbols, nothing linked, as at 55).
MUTANTS.update({
    'E573-clang-cl-asan-refusal-made-a-warning': ('qb/cmake/qbCompiler.cmake', '''    message(FATAL_ERROR "${_qb_asan_asked} is not supported with clang-cl''', '''    message(WARNING "${_qb_asan_asked} is not supported with clang-cl'''),
})

# ---- round 57 (review 56 m1, d6, d2; E573 above re-anchored on the refusal that names what was set, d3): E574, the
# installer's retry of an apt.llvm.org fetch removed (A2: r57/llvm_witness.sh, the repository refused twice, the step
# fails); E575, port__qpc_to_ms() truncating (d6 (a): the r57 shim leaves part of a millisecond to the wait made again,
# which then asks 0 -- the shim counts those and exits 97); E576, port_wait() waiting to twice its deadline (d6 (b): case
# 9's median bound); E577, the runner-image guard matching the labels' letter case (d2: the battery's Ubuntu-Latest
# plant reads MISSED).
MUTANTS.update({
    'E574-llvm-apt-fetch-not-retried': ('qb/scripts/ci-install-linux-dependencies.sh', '  for attempt in 1 2 3; do\n    rc=0\n    "$@" || rc=$?\n', '  for attempt in 1; do\n    rc=0\n    "$@" || rc=$?\n'),
    'E575-wepoll-qpc-to-ms-truncates': ('qev/wepoll.c', '    return (DWORD) (ticks / frequency * 1000 + ((ticks % frequency) * 1000 + frequency - 1) / frequency);', '    return (DWORD) (ticks / frequency * 1000 + (ticks % frequency) * 1000 / frequency);'),
    'E576-wepoll-waits-to-twice-its-deadline': ('qev/wepoll.c', '        due          = port__qpc_now() + port__ms_to_qpc((DWORD) timeout);', '        due          = port__qpc_now() + 2 * port__ms_to_qpc((DWORD) timeout);'),
    'E577-runner-images-guard-case-sensitive': ('dev/agent/check-runner-images.py', '(?![A-Za-z0-9_.-])",\n                      re.IGNORECASE)', '(?![A-Za-z0-9_.-])")'),
})

# Round 58 (R58-PLAN.md; E574 re-anchored on fetch_retry's new body, the retry still the only thing removed): E578, the
# installer's one-primary-key check removed (m1: a key file of the published key and another after it is dearmored
# whole -- scripts/test-ci-linux-dependencies.py's two-key case, r58/llvm_witness.sh's); E579, a refusal of the host
# asked again as an outage (d1: the 404 case reads three updates and "did not answer"); E580, the Windows gate
# accepting a self-skip of a tier it announced to execute (M1: verify-windows.ps1 -SelfTest); E581, the other sources
# not searched (d10: the same source without signed-by is not named -- apt 2.x's refusal is all that is said, and apt
# 3.0 says nothing); E582, the
# candidate not checked (d1: a higher version from the distribution's archive is installed). E575 needs no new id: the
# shipped test-win32-internals holds it (its conversion cases), and E574 scripts/test-ci-linux-dependencies.py (the
# index unanswered twice, then three times).
MUTANTS.update({
    'E578-llvm-key-file-of-two-keys-accepted': ('qb/scripts/ci-install-linux-dependencies.sh', '  if [[ "${pubs}" != 1 || "${fingerprint}" != "${LLVM_APT_KEY_FINGERPRINT}" ]]; then', '  if [[ "${fingerprint}" != "${LLVM_APT_KEY_FINGERPRINT}" ]]; then'),
    'E579-llvm-index-refusal-asked-again': ('qb/scripts/ci-install-linux-dependencies.sh', 'the host refused it, not asked again -- ${line}" >&2\n    return 2\n', 'the host refused it, not asked again -- ${line}" >&2\n    return 1\n'),
    'E580-gate-tier-self-skip-accepted': ('dev/agent/verify-windows.ps1', '        if (-not $Announced[$svc]) { continue }', '        if ($true) { continue }'),
    'E581-llvm-same-source-not-searched': ('qb/scripts/ci-install-linux-dependencies.sh', '  llvm_other_sources "${LLVM_URI}" "${LLVM_SUITE}" "${LLVM_WORK}"\n', '  : llvm_other_sources "${LLVM_URI}" "${LLVM_SUITE}" "${LLVM_WORK}"\n'),
    'E582-llvm-candidate-not-checked': ('qb/scripts/ci-install-linux-dependencies.sh', '"${LLVM_SUITE}" "${LLVM_APT_LIST}" || ! llvm_candidates_from "${LLVM_SUITE}" "$@"; then', '"${LLVM_SUITE}" "${LLVM_APT_LIST}" || false; then'),
})

# Round 59 (R59-PLAN.md; E579 re-anchored on the refusal's new text, a refusal still the only thing asked again): E583,
# an `E:` naming the host taken for a refusal again (m1: the publish race, "not valid yet", a 429 and a bodiless 503
# fail at once); E584, a key error taken for an outage (m1, d2: NO_PUBKEY, EXPKEYSIG and sqv's "Missing key" asked three
# times, the key never named); E585, the gate's partial scope not said (m2: "(full gate)" with every service absent);
# E586, -RequireServices not enforced (m2); E587, the TLS Need dropped (m3: connection-ssl back in PostgreSQL's plain
# tier, its skip against a server without TLS a FAIL); E588, the matrix's Measure-Preset call without -Announced/-After
# (m4); E589, the matrix's hand-off of the services dropped (m4); E590, the sentinel streamed back into list-commands'
# assertion (the found-on-the-way defect: a second client that cannot connect reads Skipped); E591 / E592, apt-cache /
# apt-get read in the caller's locale (d6: the stubs answer in French); E593, an entry under another keyring named as
# one with no signed-by (d4); E594, a time-out's status dropped (d3: "a failure nothing named").
MUTANTS.update({
    'E583-llvm-index-mismatch-taken-for-a-refusal': ('qb/scripts/ci-install-linux-dependencies.sh', '    LLVM_FETCH_STATUS="${line}"\n    return 1\n  fi\n  if ((rc != 0)); then', '    LLVM_FETCH_STATUS="${line}"\n    return 2\n  fi\n  if ((rc != 0)); then'),
    'E584-llvm-key-error-taken-for-an-outage': ('qb/scripts/ci-install-linux-dependencies.sh', '  if [[ -n "${line}" ]]; then\n    echo "::error::the ${LLVM_APT_HOST} index of $1: its signature does not verify', '  if false; then\n    echo "::error::the ${LLVM_APT_HOST} index of $1: its signature does not verify'),
    'E585-gate-partial-scope-not-said': ('dev/agent/verify-windows.ps1', '    if ($FullSwitches -and $gaps.Count -eq 0) { return "ALL GREEN (full gate)" }', '    if ($FullSwitches) { return "ALL GREEN (full gate)" }'),
    'E586-gate-require-services-ignored': ('dev/agent/verify-windows.ps1', '    if ($RequireServices -and $Absent.Count -gt 0) {', '    if ($false -and $Absent.Count -gt 0) {'),
    'E587-gate-tls-need-dropped': ('dev/agent/verify-windows.ps1', "Tests = '^qbm-pgsql-test-integration-(?!connection-ssl$)'", "Tests = '^qbm-pgsql-test-integration-'"),
    'E588-gate-matrix-announced-dropped': ('dev/agent/verify-windows.ps1', '                              -Announced $announced -After $after -Absent $absent -RequireServices $RequireServices', '                              -Absent $absent -RequireServices $RequireServices'),
    'E589-gate-matrix-hand-off-dropped': ('dev/agent/verify-windows.ps1', '            $Services = $after\n', '            $null = $after\n'),
    'E590-redis-list-sentinel-streamed-into-an-assertion': ('qbm/redis/tests/integration/list/list-commands.cpp', '''    // daemon-unreachable sentinel -- which marks the whole binary skipped, this failure with it.
    qb::redis::tcp::client pusher{redis_test_uri()};
    ASSERT_TRUE(redis_try_connect(pusher)) << "a second client did not connect to " << redis_test_uri()
                                           << ", which the fixture's client reached";''', '''    // daemon-unreachable sentinel -- which marks the whole binary skipped, this failure with it.
    qb::redis::tcp::client pusher{redis_test_uri()};
    ASSERT_TRUE(redis_try_connect(pusher)) << kDaemonUnreachableSentinel;'''),
    'E591-llvm-candidates-read-in-the-callers-locale': ('qb/scripts/ci-install-linux-dependencies.sh', '    policy="$(LC_ALL=C apt-cache policy "${pkg}" 2>&1)" || {', '    policy="$(apt-cache policy "${pkg}" 2>&1)" || {'),
    'E592-llvm-update-read-in-the-callers-locale': ('qb/scripts/ci-install-linux-dependencies.sh', '"${SUDO[@]}" env LC_ALL=C timeout 120 apt-get', '"${SUDO[@]}" env timeout 120 apt-get'),
    'E593-llvm-other-keyring-named-as-no-signed-by': ('qb/scripts/ci-install-linux-dependencies.sh', '    if [[ "${key}" == - ]]; then\n      echo "::warning::', '    if true; then\n      echo "::warning::'),
    'E594-llvm-timeout-status-dropped': ('qb/scripts/ci-install-linux-dependencies.sh', '      LLVM_FETCH_STATUS="timed out after 120 s"', '      LLVM_FETCH_STATUS=""'),
})

# Round 59, the pilot's directive after probe 58 (E581 re-anchored on llvm_other_sources' new call, the search still
# the only thing removed): E595, the host's entry of the source never reused -- the io runners' image (llvm-22.list
# signed-by a keyring of the pinned key alone) meets this script's own entry and apt refuses the two, as every root lane
# there did; E596, the host keyring's fingerprint test dropped -- an entry signed-by a keyring of ANOTHER key reused.
MUTANTS.update({
    'E595-llvm-host-entry-never-reused': ('qb/scripts/ci-install-linux-dependencies.sh', '  if [[ -n "${LLVM_REUSE_KEYRING}" ]]; then\n    if [[ "${LLVM_FETCHED}" != true ]]', '  if false; then\n    if [[ "${LLVM_FETCHED}" != true ]]'),
    'E596-llvm-host-keyring-not-checked': ('qb/scripts/ci-install-linux-dependencies.sh', '    if [[ "${found}" != "${LLVM_APT_KEY_FINGERPRINT}" ]]; then', '    if false; then'),
})

# QB-1283 round 60 (exc/R60-PLAN.md): review 59's m1 (E597 the keyrings read only after the general update, E598
# the suite fetched only by it), m2 (E599 the copy trusted=yes, E600 without signed-by, E601 / E602 a flag dropped),
# m3 (E603 the inline key's directory left 0700), m4 (E604 tree59's list name), m5 (E610 the gate's call), d5 (E605,
# E606), d6 (E607 a stale pin, E608 the W:-only key error), d7 (E609); the pilot's decisions: E611 the startup FATAL
# replaced by the link's loss, E612 / E613 the per-DSN record forgotten, E614 a FLUSHALL refusal read as absent.
MUTANTS.update({
    'E597-llvm-host-keyrings-read-after-the-general-update': ('qb/scripts/ci-install-linux-dependencies.sh', '  if command -v gpg > /dev/null 2>&1; then\n    llvm_host_keyrings || return 1', '  if false; then\n    llvm_host_keyrings || return 1'),
    'E598-llvm-index-fetched-after-the-general-update': ('qb/scripts/ci-install-linux-dependencies.sh', '  if ! fetch_retry "the ${LLVM_APT_HOST} index of ${LLVM_SUITE}, through the host\'s entries" \\', '  if false && ! fetch_retry "the ${LLVM_APT_HOST} index of ${LLVM_SUITE}, through the host\'s entries" \\'),
    'E599-llvm-copy-trusted-yes': ('qb/scripts/ci-install-linux-dependencies.sh', '      echo "${type} [signed-by=${key}] ${uri} ${LLVM_SUITE} main" >> "$1"', '      echo "${type} [trusted=yes] ${uri} ${LLVM_SUITE} main" >> "$1"'),
    'E600-llvm-copy-without-signed-by': ('qb/scripts/ci-install-linux-dependencies.sh', '      echo "${type} [signed-by=${key}] ${uri} ${LLVM_SUITE} main" >> "$1"', '      echo "${type} ${uri} ${LLVM_SUITE} main" >> "$1"'),
    'E601-llvm-update-reads-every-source': ('qb/scripts/ci-install-linux-dependencies.sh', '-o Dir::Etc::sourcelist="$2" -o Dir::Etc::sourceparts=- -o APT::Get::List-Cleanup=0 2>&1)"', '-o Dir::Etc::sourcelist="$2" -o APT::Get::List-Cleanup=0 2>&1)"'),
    'E602-llvm-update-cleans-other-lists': ('qb/scripts/ci-install-linux-dependencies.sh', '-o Dir::Etc::sourcelist="$2" -o Dir::Etc::sourceparts=- -o APT::Get::List-Cleanup=0 2>&1)"', '-o Dir::Etc::sourcelist="$2" -o Dir::Etc::sourceparts=- 2>&1)"'),
    'E603-llvm-inline-key-in-a-0700-directory': ('qb/scripts/ci-install-linux-dependencies.sh', '        "${SUDO[@]}" chmod 0755 "${LLVM_KEYDIR}"', '        true'),
    'E604-llvm-list-sorts-before-the-host': ('qb/scripts/ci-install-linux-dependencies.sh', 'LLVM_APT_LIST="${LLVM_APT_ETC}/sources.list.d/zz-apt.llvm.org.list"', 'LLVM_APT_LIST="${LLVM_APT_ETC}/sources.list.d/apt.llvm.org.list"'),
    'E605-apt-retry-pauses-after-the-third': ('qb/scripts/ci-install-linux-dependencies.sh', '    if ((attempt < 3)); then\n      echo "::warning::apt-get $1 failed', '    if true; then\n      echo "::warning::apt-get $1 failed'),
    'E606-apt-retry-error-without-apt-s-line': ('qb/scripts/ci-install-linux-dependencies.sh', '  echo "::error::apt-get $1 failed three times, the last -- ${last}" >&2', '  echo "::error::apt-get $1 failed three times" >&2'),
    'E607-llvm-stale-pin-accepted': ('qb/scripts/ci-install-linux-dependencies.sh', '      $1 == "fpr" && p { print $10 (why == "" ? "" : " (" why ")"); p = 0 }\' || true', '      $1 == "fpr" && p { print $10; p = 0 }\' || true'),
    'E608-llvm-kept-index-key-error-missed': ('qb/scripts/ci-install-linux-dependencies.sh', '    grep -m1 -E "GPG error|signature verification|NO_PUBKEY|EXPKEYSIG|BADSIG|Missing key" || true)"', '    grep -m1 -E "^W: (GPG error|OpenPGP signature verification failed): " || true)"'),
    'E609-llvm-deb-src-entry-reused': ('qb/scripts/ci-install-linux-dependencies.sh', '    if [[ "${type}" == deb ]]; then\n      echo "::notice::${where} lists', '    if true; then\n      echo "::notice::${where} lists'),
    'E610-gate-matrix-call-require-services-false': ('dev/agent/verify-windows.ps1', '-Incremental ([bool]$Quick) -RequireServices ([bool]$RequireServices) `', '-Incremental ([bool]$Quick) -RequireServices $false `'),
    'E611-pgsql-startup-error-replaced-by-the-link-loss': ('qbm/pgsql/src/qbm/pgsql/pgsql.h', '        if (was_live && !_server_failed) {', '        if (was_live) {'),
    'E612-pgsql-fixture-reached-dsn-forgotten': ('qbm/pgsql/tests/shared/pg_integration_fixture.hpp', '        if (::qb::pg::test::pg_reached_before(dsn))', '        if (false && ::qb::pg::test::pg_reached_before(dsn))'),
    'E613-redis-fixture-reached-uri-forgotten': ('qbm/redis/tests/shared/redis_integration_fixture.h', '        if (qb_redis_outcome_.connected || qb_redis_outcome_.reached_before)', '        if (qb_redis_outcome_.connected)'),
    'E614-redis-flushall-refusal-read-as-absent': ('qbm/redis/tests/shared/redis_integration_fixture.h', '        if (qb_redis_outcome_.connected || qb_redis_outcome_.reached_before)', '        if (qb_redis_outcome_.reached_before)'),
})

# QB-1283 round 61 (exc/R61-PLAN.md): E611 re-anchored on the member's condition; m1 (E615 the server_fields() proxy
# put back, E620 the member not cleared per attempt, E621 the startup's FATAL not marked), the pilot's decisions 1
# (E618 the old assignment, E619 the no-error-yet test dropped) and 2 (E616 the replay's error not kept, E617 the
# proxy without was_ready on a ready link); d1 (E622), d2 (E623); d9 (E624-E628 the gate's own call, E629 / E630
# its checker weakened); d3 (E631, E632, E635, E636), d4 (E633, E634, E641), d5 (E637-E639), d6 (E640), d10 (E642).
MUTANTS.update({
    'E615-pgsql-server-error-proxy-put-back': ('qbm/pgsql/src/qbm/pgsql/pgsql.h', '        if (was_live && !_server_failed) {', '        if (was_live && (was_ready || _error.server_fields() == nullptr)) {'),
    'E616-pgsql-replay-error-not-kept': ('qbm/pgsql/src/qbm/pgsql/pgsql.h', "                _server_failed = true; // the link's loss that finish_attempt_() causes keeps it (QB-1283)", "                (void) _server_failed; // E616: the replay's error not kept"),
    'E617-pgsql-ready-link-keeps-an-earlier-server-error': ('qbm/pgsql/src/qbm/pgsql/pgsql.h', '        if (was_live && !_server_failed) {', '        if (was_live && _error.server_fields() == nullptr) {'),
    'E618-pgsql-exhausted-without-the-last-attempt': ('qbm/pgsql/src/qbm/pgsql/pgsql.h', '            _error = exhausted_(_error, attempts);', '            _error = error::connection_error{"reconnection attempts exhausted"};'),
    'E619-pgsql-exhausted-appends-no-error-yet': ('qbm/pgsql/src/qbm/pgsql/pgsql.h', '        return err.server_fields() == nullptr && err.code.empty() && std::string_view{err.what()} == no_error_yet;', '        return false;'),
    'E620-pgsql-server-failed-not-cleared-per-attempt': ('qbm/pgsql/src/qbm/pgsql/pgsql.h', '        _cause_set             = false;\n        _server_failed         = false;\n', '        _cause_set             = false;\n'),
    'E621-pgsql-startup-fatal-not-kept': ('qbm/pgsql/src/qbm/pgsql/pgsql.h', '        _server_failed = true; // the server closes the link after it: its loss keeps this error (QB-1283)', "        (void) 0; // E621: the startup's FATAL not kept"),
    'E622-pgsql-derived-setup-goes-on-after-a-failed-base': ('qbm/pgsql/tests/integration/transaction/transaction-basic.cpp', '        if (IsSkipped() || HasFatalFailure())', '        if (IsSkipped())'),
    'E623-redis-lost-uri-not-latched': ('qbm/redis/tests/shared/redis_integration_fixture.h', '            else\n                redis_lost_uris().emplace(uri, out.why);', '            else if (false)\n                redis_lost_uris().emplace(uri, out.why);'),
    'E624-gate-call-require-services-inverted': ('dev/agent/verify-windows.ps1', '-Incremental ([bool]$Quick) -RequireServices ([bool]$RequireServices) `', '-Incremental ([bool]$Quick) -RequireServices (-not [bool]$RequireServices) `'),
    'E625-gate-call-probe-returns-another-table': ('dev/agent/verify-windows.ps1', '    -Probe { Get-Services } `', '    -Probe { $null = Get-Services; @{} } `'),
    'E626-gate-call-test-counts-no-tests-as-green': ('dev/agent/verify-windows.ps1', '        & ctest --preset $p --output-on-failure --no-tests=error *> "$env:TEMP\\vw_tst_$p.log"', '        & ctest --preset $p --output-on-failure *> "$env:TEMP\\vw_tst_$p.log"'),
    'E627-gate-call-floors-dropped': ('dev/agent/verify-windows.ps1', '    -MinReg $MinRegistered -MinExec $MinExecuted -LogHint', '    -MinReg @{} -MinExec $MinExecuted -LogHint'),
    'E628-gate-call-build-rc-not-the-builds': ('dev/agent/verify-windows.ps1', '        & cmake --build --preset $p *> "$env:TEMP\\vw_bld_$p.log"\n        $rc = $LASTEXITCODE', '        & cmake --build --preset $p *> "$env:TEMP\\vw_bld_$p.log"\n        $rc = 0'),
    'E629-gate-matrix-check-names-the-switch-only': ('dev/agent/verify-windows.ps1', "        RequireServices = { param($v) (& $variableOf $v $true) -eq 'RequireServices' }", "        RequireServices = { param($v) @($v.FindAll({ param($n) $n -is [System.Management.Automation.Language.VariableExpressionAst] -and $n.VariablePath.UserPath -eq 'RequireServices' }, $true)).Count -gt 0 }"),
    'E630-gate-matrix-check-probe-calls-only': ('dev/agent/verify-windows.ps1', '        Probe           = { param($v) $b = & $blockOf $v', "        Probe           = { param($v) return (@($v.FindAll({ param($n) $n -is [System.Management.Automation.Language.CommandAst] -and $n.GetCommandName() -eq 'Get-Services' }, $true)).Count -gt 0); $b = & $blockOf $v"),
    'E631-llvm-enabled-read-as-no-alone': ('qb/scripts/ci-install-linux-dependencies.sh', '          if (field == "enabled" && value != "" && bool_off(value)) on = 0', '          if (field == "enabled" && value != "" && tolower(value) == "no") on = 0'),
    'E632-llvm-source-file-names-not-filtered': ('qb/scripts/ci-install-linux-dependencies.sh', '    if [[ "${f##*/}" == *$\'\\n\'* ]] || ! LC_ALL=C grep -qxE \'[A-Za-z0-9_:.-]+\' <<< "${f##*/}"; then', '    if false; then'),
    'E633-llvm-trusted-option-not-read': ('qb/scripts/ci-install-linux-dependencies.sh', '              if (name == "trusted") trusted = (bool_off(value) ? "no" : (bool_on(value) ? "yes" : "?" value))', '              if (name == "trusted") trusted = "-"'),
    'E634-llvm-trusted-field-not-read': ('qb/scripts/ci-install-linux-dependencies.sh', '          if (field == "trusted") trusted = (bool_off(value) ? "no" : (bool_on(value) ? "yes" : "?" tv))', '          if (field == "trusted") trusted = "-"'),
    'E635-llvm-signed-by-form-not-refused': ('qb/scripts/ci-install-linux-dependencies.sh', '    if [[ "${key}" == \\?* ]]; then', '    if false; then'),
    'E636-llvm-continuation-path-read-as-a-key': ('qb/scripts/ci-install-linux-dependencies.sh', '          if (t ~ /^\\/[^ \\t\\n,]+$/) return t', '          if (0) return t'),
    'E641-llvm-trusted-unread-value-accepted': ('qb/scripts/ci-install-linux-dependencies.sh', '    if [[ "${trusted}" == \\?* ]]; then', '    if false; then'),
    'E637-llvm-kept-refusal-asked-again': ('qb/scripts/ci-install-linux-dependencies.sh', '(does not have|no longer has) a Release file" <<< "${out}" ||', 'does not have a Release file" <<< "${out}" ||'),
    'E638-llvm-unsigned-release-asked-again': ('qb/scripts/ci-install-linux-dependencies.sh', '${suite_re} (In)?Release" <<< "${out}" &&', '${suite_re} InRelease" <<< "${out}" &&'),
    'E639-llvm-no-longer-signed-asked-again': ('qb/scripts/ci-install-linux-dependencies.sh', 'is (not|no longer) signed" <<< "${out}" || true)"', 'is not signed" <<< "${out}" || true)"'),
    'E640-llvm-earlier-list-left-for-the-general-update': ('qb/scripts/ci-install-linux-dependencies.sh', '  [[ -e "${LLVM_APT_LIST}" ]] || return 0\n  [[ -n "${LLVM_WORK}" ]] || LLVM_WORK="$(mktemp -d)"\n  echo "::notice::', '  return 0\n  [[ -n "${LLVM_WORK}" ]] || LLVM_WORK="$(mktemp -d)"\n  echo "::notice::'),
    'E642-test-host-modes-left-to-the-umask': ('qb/scripts/test-ci-linux-dependencies.py', '                    p.chmod(0o755 if p.is_dir() else 0o644)', '                    pass'),
})

# QB-1283 round 61, found on the way: E643 a FATAL answering a query of the handshake not kept (tree60's proxy
# kept it; the member must too).
MUTANTS.update({
    'E643-pgsql-handshake-fatal-not-kept': ('qbm/pgsql/src/qbm/pgsql/pgsql.h', "            _server_failed = true; // the backend exits after it: it ends the session, its link's loss keeps it (QB-1283)", '            (void) 0; // E643: a FATAL of a live session not kept'),
})

# QB-1283 round 62 (exc/R62-PLAN.md): E599, E600, E618, E619, E623, E631, E633, E634, E640, E641, E643 re-anchored on
# the code round 62 moved, their meaning kept; m1 (E644-E646), m2 (E647, E648), d2 (E649-E653), d11 qbm-redis (E654,
# E655), d10 (E656, E657), m3 (E658-E661), d3 (E662, E663), d4 (E664-E667), d5 (E668, E669), d6 (E670, E671), d7
# (E672), d8 (E673), d9 (E674-E680).
MUTANTS.update({
    'E644-pgsql-hook-fatal-read-dropped': ('qbm/pgsql/src/qbm/pgsql/pgsql.h', '            if (!handshake_live_(id) || _server_failed) // the link went away under the hook, or a FATAL ended the session', '            if (!handshake_live_(id)) // E644'),
    'E645-pgsql-replay-fatal-read-dropped': ('qbm/pgsql/src/qbm/pgsql/pgsql.h', '            if (!handshake_live_(id) || _server_failed) // a FATAL answered the replay, or followed its answer', '            if (!handshake_live_(id)) // E645'),
    'E646-pgsql-hook-fatal-read-after-the-verdict': ('qbm/pgsql/src/qbm/pgsql/pgsql.h', '            if (!handshake_live_(id) || _server_failed) // the link went away under the hook, or a FATAL ended the session', "            if (!handshake_live_(id) || (verdict && _server_failed)) // E646: the hook's refusal decides first"),
    'E647-pgsql-ready-session-fatal-not-kept': ('qbm/pgsql/src/qbm/pgsql/pgsql.h', '        if (_session_live && is_fatal_(err)) [[unlikely]]', '        if (_session_live && !_session_ready && is_fatal_(err)) [[unlikely]]'),
    'E648-pgsql-fatal-the-peer-went-on-after-kept': ('qbm/pgsql/src/qbm/pgsql/pgsql.h', '        if (_server_failed && _session_ready) [[unlikely]]\n            _server_failed = false;', '        if (false)\n            _server_failed = false;'),
    'E649-pgsql-loss-before-live-not-written': ('qbm/pgsql/src/qbm/pgsql/pgsql.h', '        } else if (!was_live && no_error_of_its_own_(_error)) {', '        } else if (false) {'),
    'E650-pgsql-unsupported-auth-thrown': ('qbm/pgsql/src/qbm/pgsql/pgsql.h', '                QB_LOG_CRIT("[pgsql] Unsupported authentication scheme " << auth_state << " requested by server");', '                QB_LOG_CRIT("[pgsql] Unsupported authentication scheme " << auth_state << " requested by server");\n                throw std::runtime_error("[pgsql] fatal error: check logs");'),
    'E651-pgsql-sasl-mechanism-not-checked': ('qbm/pgsql/src/qbm/pgsql/pgsql.h', '                if (!offers && !offers_plus) {', '                if (false) {'),
    'E652-pgsql-auth-answer-throw-not-named': ('qbm/pgsql/src/qbm/pgsql/pgsql.h', '            _error = error::connection_error{std::string{"the client could not answer the server\'s authentication: "} + e.what()};', '            (void) e;'),
    'E653-pgsql-zero-attempts-names-an-older-error': ('qbm/pgsql/src/qbm/pgsql/pgsql.h', '        if (attempts > 0) {', '        if (true) {'),
    'E654-redis-spent-run-without-the-last-attempt': ('qbm/redis/src/qbm/redis/redis.h', '                return _attempt_error.empty() ? std::string{"reconnection attempts exhausted"}\n                                              : "reconnection attempts exhausted -- the last attempt: " + _attempt_error;', '                return "reconnection attempts exhausted";'),
    'E655-redis-transient-refusal-words-not-kept': ('qbm/redis/src/qbm/redis/redis.h', '                _attempt_error = error;\n                drop_link_(qb::io::down_reason::peer);', '                drop_link_(qb::io::down_reason::peer);'),
    'E656-redis-refusing-daemon-never-reached-not-latched': ('qbm/redis/tests/shared/redis_integration_fixture.h', '            else\n                redis_lost_uris().emplace(uri, out.why);', '            else if (out.reached_before)\n                redis_lost_uris().emplace(uri, out.why);'),
    'E657-redis-latched-refusal-read-as-absent': ('qbm/redis/tests/shared/redis_integration_fixture.h', '        out.connected = true; // a client of this process connected to it: a failure, never the sentinel', '        (void) 0; // E657'),
    'E658-llvm-candidate-any-source-of-the-suite': ('qb/scripts/ci-install-linux-dependencies.sh', 'ver == cand && $3 == suite && apt_key($2) == key', 'ver == cand && $3 == suite'),
    'E659-llvm-index-any-source-of-the-suite': ('qb/scripts/ci-install-linux-dependencies.sh', '/^ +-?[0-9]+ / && $3 == suite && apt_key($2) == key', '/^ +-?[0-9]+ / && $3 == suite'),
    'E660-llvm-other-source-not-judged': ('qb/scripts/ci-install-linux-dependencies.sh', '  done <<< "${LLVM_HOST_ENTRIES}${LLVM_HOST_SPELLINGS}"', '  done <<< "${LLVM_HOST_ENTRIES}"'),
    'E661-llvm-scheme-read-as-another-source': ('qb/scripts/ci-install-linux-dependencies.sh', '    if (apt_key(v) == apt_key(uri)) return "~" v', '    if (0) return "~" v'),
    'E662-llvm-trusted-no-not-carried': ('qb/scripts/ci-install-linux-dependencies.sh', '  echo "deb [$([[ "${LLVM_TRUSTED_NO}" != true ]] || echo \'trusted=no \')signed-by=${keyring}]', '  echo "deb [signed-by=${keyring}]'),
    'E663-llvm-trusted-mixed-not-refused': ('qb/scripts/ci-install-linux-dependencies.sh', '  if [[ "${explicit}" == true && "${absent}" == true ]]; then', '  if false; then'),
    'E664-llvm-empty-option-read-as-none': ('qb/scripts/ci-install-linux-dependencies.sh', '              if (e && value == "") {', '              if (0) {'),
    'E665-llvm-empty-value-not-false': ('qb/scripts/ci-install-linux-dependencies.sh', '    return v == "" || v == "no" ||', '    return v == "no" ||'),
    'E666-llvm-empty-enabled-read-as-false': ('qb/scripts/ci-install-linux-dependencies.sh', '          if (field == "enabled" && value != "" && bool_off(value)) on = 0', '          if (field == "enabled" && bool_off(value)) on = 0'),
    'E667-llvm-binary-numerals-not-read': ('qb/scripts/ci-install-linux-dependencies.sh', 'v ~ /^[-+]?(0x0+|0b0+|0+)$/', 'v ~ /^[-+]?(0x0+|0+)$/'),
    'E668-llvm-weakening-option-not-refused': ('qb/scripts/ci-install-linux-dependencies.sh', '              if (weakens(name) && !bool_off(value)) bad = bad (bad == "" ? "" : ",") name "=" value', '              if (0) bad = bad'),
    'E669-llvm-weakening-field-not-refused': ('qb/scripts/ci-install-linux-dependencies.sh', '          if (weakens(field) && !bool_off(value)) opts = opts (opts == "" ? "" : ",") field "=" tv', '          if (0) opts = opts'),
    'E670-llvm-earlier-list-not-put-back': ('qb/scripts/ci-install-linux-dependencies.sh', '  if [[ -n "${LLVM_EARLIER}" && "${LLVM_LIST_WRITTEN}" != true ]]; then', '  if false; then'),
    'E671-llvm-earlier-list-set-aside-for-llvm-steps-only': ('qb/scripts/ci-install-linux-dependencies.sh', '\nllvm_set_aside_earlier_list\n', '\n[[ "${install_llvm_clang}" != true && "${install_llvm_format}" != true ]] || llvm_set_aside_earlier_list\n'),
    'E672-llvm-unsigned-suite-not-asked-again': ('qb/scripts/ci-install-linux-dependencies.sh', '      LLVM_FETCH_STATUS="the suite was served unsigned: no InRelease, no Release.gpg -- ${line}"\n      return 1', '      LLVM_FETCH_STATUS="the suite was served unsigned: no InRelease, no Release.gpg -- ${line}"\n      return 2'),
    'E673-llvm-own-list-mode-left-to-the-umask': ('qb/scripts/ci-install-linux-dependencies.sh', '  "${SUDO[@]}" install -m 0644 "${LLVM_WORK}/own.list" "${LLVM_APT_LIST}"', '  "${SUDO[@]}" tee "${LLVM_APT_LIST}" < "${LLVM_WORK}/own.list" > /dev/null'),
    'E674-gate-matrix-check-block-held-by-its-tail': ('dev/agent/verify-windows.ps1', "        if (-not $b -or $b.Params -ne 'p' -or $b.Statements.Count -ne 3) { return $false }\n", "        if (-not $b -or $b.Params -ne 'p' -or $b.Statements.Count -lt 3) { return $false }\n        $b = [pscustomobject]@{ Params = $b.Params; Statements = @($b.Statements | Select-Object -Last 3) }\n"),
    'E675-gate-matrix-check-append-accepted': ('dev/agent/verify-windows.ps1', '            $c.Redirections[0].Append) { return $null }', '            $false) { return $null }'),
    'E676-gate-matrix-check-trap-ignored': ('dev/agent/verify-windows.ps1', '        if ($b.Find({ param($n) $n -is [System.Management.Automation.Language.TrapStatementAst] }, $true)) { return $null }', '        if ($false) { return $null }'),
    'E677-gate-matrix-check-assignments-not-held': ('dev/agent/verify-windows.ps1', "        if ($name -in @('RequireServices', 'Presets', 'Quick', 'MinRegistered', 'MinExecuted')) {", '        if ($false) {'),
    'E678-gate-matrix-check-definitions-not-held': ('dev/agent/verify-windows.ps1', '        if ($defs.Count -ne 1) {', '        if ($false) {'),
    'E679-gate-matrix-check-configure-held-by-its-tail': ('dev/agent/verify-windows.ps1', '                            [bool]$b -and $b.Params -eq \'p\' -and $b.Statements.Count -eq 4 -and\n                            ((& $flat $b.Statements[0].Extent.Text) -eq \'$dir = Join-Path $repo "build\\presets\\$p"\') -and\n                            ((& $flat $b.Statements[1].Extent.Text) -eq \'if (-not $Quick -and (Test-Path $dir)) { Remove-Item -Recurse -Force $dir }\') -and\n                            [bool](& $logOf $b.Statements 2 \'cmake --preset $p\') -and ((& $flat $b.Statements[3].Extent.Text) -eq \'$LASTEXITCODE\') }', "                            [bool]$b -and $b.Params -eq 'p' -and $b.Statements.Count -ge 2 -and\n                            [bool](& $logOf $b.Statements ($b.Statements.Count - 2) 'cmake --preset $p') -and ((& $flat $b.Statements[-1].Extent.Text) -eq '$LASTEXITCODE') }"),
    'E680-gate-matrix-check-null-member-read': ('dev/agent/verify-windows.ps1', "        Probe           = { param($v) $b = & $blockOf $v; [bool]$b -and $b.Params -eq '' -and (& $oneCommand $b) -eq 'Get-Services' }", "        Probe           = { param($v) $b = & $blockOf $v; [bool]$b -and $b.Params -eq '' -and $b.Statements.Count -eq 1 -and ((& $commandOf $b.Statements[0]).Text -eq 'Get-Services') }"),
})

# QB-1283 round 62, found on lab 2: E681 the host read case-sensitively, after no user (round 61's file filter).
MUTANTS.update({
    'E681-llvm-host-read-case-sensitively': ('qb/scripts/ci-install-linux-dependencies.sh', '    hits="$(grep -n -i -E "^[^#]*://([^/@[:space:]]*@)?${LLVM_APT_HOST//./[.]}" "${f}" || true)"', '    hits="$(grep -n -E "^[^#]*://${LLVM_APT_HOST//./[.]}" "${f}" || true)"'),
})

def apply(mid: str, root: pathlib.Path, write: bool) -> int:
    spec = MUTANTS[mid]
    path = root / spec[0]
    text = path.read_bytes().decode("utf-8")
    if len(spec) == 3:
        _, old, new = spec
        n = text.count(old)
        if n != 1:
            print(f"PLANT-FAILED {mid}: needle found {n} times in {spec[0]}")
            return 3
        out = text.replace(old, new, 1)
    else:
        _, anchor, old, new, span = spec
        n = text.count(anchor)
        if n != 1:
            print(f"PLANT-FAILED {mid}: anchor found {n} times in {spec[0]}")
            return 3
        at = text.index(anchor)
        region = text[at:at + span]
        k = region.count(old)
        if k < 1:
            print(f"PLANT-FAILED {mid}: no `{old}` within {span} characters of the anchor")
            return 3
        out = text[:at] + region.replace(old, new) + text[at + span:]
    if out == text:
        print(f"PLANT-FAILED {mid}: no change")
        return 3
    if write:
        path.write_bytes(out.encode("utf-8"))
        print(f"planted {mid} in {spec[0]}")
    return 0


def main() -> int:
    if len(sys.argv) >= 2 and sys.argv[1] == "list":
        print("\n".join(sorted(MUTANTS)))
        return 0
    if len(sys.argv) == 3 and sys.argv[1] == "check":
        bad = [m for m in sorted(MUTANTS) if apply(m, pathlib.Path(sys.argv[2]), False) != 0]
        print(f"{len(MUTANTS) - len(bad)} of {len(MUTANTS)} mutants plant exactly once")
        return 3 if bad else 0
    if len(sys.argv) != 4 or sys.argv[1] != "plant":
        print(__doc__)
        return 2
    return apply(sys.argv[2], pathlib.Path(sys.argv[3]), True)


if __name__ == "__main__":
    sys.exit(main())
