/**
 * @file qb/io/udp/socket.h
 * @brief Implementation of UDP sockets for datagram communication in the QB IO library.
 *
 * This file provides the implementation of UDP sockets supporting
 * both IPv4, IPv6, and Unix sockets (if enabled) for connectionless, datagram-based communication.
 * It builds upon the generic `qb::io::socket` wrapper.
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
 * @ingroup UDP
 */

#ifndef QB_IO_UDP_SOCKET_H_
#define QB_IO_UDP_SOCKET_H_
#include "../system/sys__socket.h"
#include "../uri.h"
#include <qb/system/time.h>
#include <chrono>
#include <filesystem>
#include <string>

namespace qb::io::transport {
class udp; // the datagram transport: what it asks of its socket about a refused send is at the end of the class below
} // namespace qb::io::transport

namespace qb::io::udp {

/*!
 * @class socket
 * @ingroup UDP
 * @brief Class implementing UDP socket functionality for datagram-based communication.
 *
 * This class provides UDP socket functionality, inheriting protectedly from `qb::io::socket`.
 * It supports sending and receiving datagrams over UDP/IPv4, UDP/IPv6, and Unix Domain Sockets (datagram type).
 * It also includes methods for managing multicast group memberships.
 * Used as the underlying I/O primitive for `qb::io::transport::udp`.
 */
class QB_API socket : private qb::io::socket {
public:
    /**
     * @brief A conservative datagram size, 512 bytes, for an application that sizes its own datagrams: one this small
     *        crosses any path unfragmented. qb itself reads up to `MaxReceivedDatagramSize` and sends up to
     *        `MaxDatagramSize`; `set_buffer_size()` sizes the socket's buffers -- which on macOS bound a datagram too
     *        (`MaxDatagramSize`).
     */
    constexpr static const std::size_t DefaultDatagramSize = 512;

    /**
     * @brief The largest datagram `transport::udp` sends: 65507 bytes, the largest an IPv4 datagram carries
     *        (65535 less its 20-byte IP header and its 8-byte UDP header), so that every family takes it.
     * @details That is what `transport::udp` QUEUES: `publish()`, `publish_to()` and `out() << x` refuse past it, and
     *          take anything up to it. What a SOCKET sends may be less, and the system says so at the send. On macOS
     *          a datagram longer than the socket's SEND BUFFER is refused (`EMSGSIZE`), and that buffer is small as
     *          the system gives it: 9216 octets for UDP over IPv4 and IPv6 (`net.inet.udp.maxdgram`), 2048 for an
     *          AF_UNIX datagram socket (`net.local.dgram.maxdgram`) -- measured, macOS 27: a datagram of n octets
     *          leaves exactly when `SO_SNDBUF` is n or more, up to 65507 over IPv4 and 65527 over IPv6. So a datagram
     *          of 9217 octets is taken by `publish()` and refused by the send: `transport::udp::write()` retires it,
     *          answers `qb::io::ErrDatagramDropped`, counts it in `transport::udp::dropped_writes()`, and the object
     *          goes on (3.3.0 ended the object there). `set_buffer_size(n)` raises that bound to n: call it with the
     *          largest datagram the application sends. The receiver's buffer bounds what it keeps the same way there
     *          (`SO_RCVBUF`: of 4096, a datagram of 4000 is read and one of 4096 is dropped, the send answering its
     *          octets). On Linux (measured, 7.0) the buffers as the system gives them bound no datagram this transport
     *          queues: over IP none at all, over AF_UNIX one longer than the send buffer less 32 octets -- 212960, past
     *          `MaxDatagramSize` unless `set_buffer_size()` made that buffer smaller.
     */
    constexpr static const std::size_t MaxDatagramSize = 65507;

    /**
     * @brief The largest datagram a read takes: 65527 bytes, the largest UDP payload -- an IPv6 datagram's, whose
     *        payload length excludes its IP header (65535 less the 8-byte UDP header).
     * @details `transport::udp::read()` reads one octet past it, so that a longer datagram -- one only an AF_UNIX socket
     *          or an IPv6 jumbogram carries, truncated to the buffer by POSIX and refused by Windows -- is told apart and
     *          dropped, never delivered truncated (Huly QB-1284: reads took 65507 bytes, so an IPv6 datagram past them
     *          was truncated on Linux and macOS and ended the UDP object on Windows).
     */
    constexpr static const std::size_t MaxReceivedDatagramSize = 65527;

    // Methods inherited from the base socket (made public via using-declarations)
    using qb::io::socket::close;
    using qb::io::socket::get_optval;
    using qb::io::socket::is_open;
    using qb::io::socket::local_endpoint;
    using qb::io::socket::native_handle;
    using qb::io::socket::peer_endpoint;
    using qb::io::socket::release_handle;
    using qb::io::socket::set_nonblocking;
    using qb::io::socket::set_optval;
    using qb::io::socket::test_nonblocking;

    /**
     * @brief Default constructor. Creates an uninitialized UDP socket.
     *        Call `init()` before use.
     */
    socket() = default;

    /**
     * @brief Deleted copy constructor. Sockets are not copyable.
     */
    socket(socket const &) = delete;

    /**
     * @brief Default move constructor.
     */
    socket(socket &&) = default;

    /**
     * @brief Default move assignment operator.
     * @return Reference to this socket.
     */
    socket &operator=(socket &&) = default;

    /**
     * @brief Constructor from a generic `qb::io::socket` (move semantics).
     * @param sock A generic `qb::io::socket` instance, typically already opened with `SOCK_DGRAM`.
     *             The state of `sock` is moved into this `udp::socket`.
     * @details An open socket gets what `init()` gives one: on Windows, the ICMP reports turned off (Huly QB-1284).
     */
    socket(io::socket &&sock) noexcept;

    /**
     * @brief Move assignment operator from a generic `qb::io::socket`.
     * @param sock A generic `qb::io::socket` to move from.
     * @return Reference to this `udp::socket`.
     * @details An open socket gets what `init()` gives one: on Windows, the ICMP reports turned off (Huly QB-1284).
     */
    socket &operator=(io::socket &&sock) noexcept;

    /**
     * @brief Initialize (open) the UDP socket.
     * @param af Address family (e.g., `AF_INET`, `AF_INET6`, `AF_UNIX`). Defaults to `AF_INET`.
     * @return `true` on success, `false` on failure to open the socket.
     * @details This method calls the base `qb::io::socket::open()` with `SOCK_DGRAM` type, and asks for broadcast. On
     *          Windows it turns off the two ICMP reports a UDP socket delivers in place of a datagram, both on by
     *          default: a port unreachable (`SIO_UDP_CONNRESET`, the next read fails with `WSAECONNRESET`) and a time to
     *          live expired (`SIO_UDP_NETRESET`, `WSAENETRESET`). POSIX reports neither on an unconnected socket.
     *          Called on a socket that is already open it opens nothing: that descriptor is kept as it is, whatever
     *          `af` says, and on Linux the AF_UNIX peer it was adopted connected to is kept with it (Huly QB-1284: the
     *          peer was forgotten, the descriptor still connected to it). `close()` first for another socket.
     */
    bool init(int af = AF_INET) noexcept;

    /**
     * @brief Bind the socket to a specific local endpoint.
     * @param ep The `qb::io::endpoint` to bind to. For UDP, this sets the local address and port
     *           from which packets will be sent and received.
     * @return 0 on success, or a non-zero error code on failure.
     * @see qb::io::socket::bind(const endpoint &)
     */
    int bind(qb::io::endpoint const &ep) noexcept;

    /**
     * @brief Bind the socket to an endpoint specified by a URI.
     * @param u The `qb::io::uri` specifying the local address and port to bind to.
     *          Scheme should typically be "udp".
     * @return 0 on success, or a non-zero error code on failure.
     */
    int bind(qb::io::uri const &u) noexcept;

    /**
     * @brief Bind the socket to a specific IPv4 address and port.
     * @param port The port number to bind to.
     * @param host The IPv4 host address string (e.g., "0.0.0.0" for all interfaces).
     *             Defaults to "0.0.0.0".
     * @return 0 on success, or a non-zero error code on failure.
     */
    int bind_v4(uint16_t port, std::string const &host = "0.0.0.0") noexcept;

    /**
     * @brief Bind the socket to a specific IPv6 address and port.
     * @param port The port number to bind to.
     * @param host The IPv6 host address string (e.g., "::" for all interfaces).
     *             Defaults to "::".
     * @return 0 on success, or a non-zero error code on failure.
     */
    int bind_v6(uint16_t port, std::string const &host = "::") noexcept;

    /**
     * @brief Bind the socket to a Unix domain socket path (for datagrams).
     * @param path The file system path for the Unix domain socket.
     * @return 0 on success, or a non-zero error code on failure.
     * @note This is only effective if `QB_ENABLE_UDS` is active and the system supports AF_UNIX with SOCK_DGRAM.
     */
    int bind_un(const std::filesystem::path &path) noexcept;

    /**
     * @brief Read a datagram from the socket and get the sender's endpoint.
     * @param dest Pointer to the buffer where the received datagram will be stored.
     * @param len Maximum number of bytes to read (size of the `dest` buffer).
     * @param peer Output parameter: A `qb::io::endpoint` reference that will be populated
     *             with the source address of the received datagram; a failure that names no sender leaves it as it was.
     * @return Number of bytes actually read. Returns a negative value on error
     *         (e.g., `WSAEWOULDBLOCK` or `EAGAIN` if non-blocking and no data available).
     * @note A datagram longer than `len` is truncated to it on POSIX, the rest lost, and refused on Windows
     *       (`WSAEMSGSIZE`, the datagram gone): a buffer of `MaxReceivedDatagramSize` takes any UDP datagram whole.
     * @see qb::io::socket::recvfrom(void*, int, endpoint&, int)
     */
    int read(void *dest, std::size_t len, qb::io::endpoint &peer) const noexcept;

    /**
     * @brief Read a datagram from the socket with a specified timeout.
     * @param dest Pointer to the buffer for received data.
     * @param len Maximum number of bytes to read.
     * @param peer Output parameter for the sender's endpoint.
     * @param timeout Maximum time to wait for data. If the timeout expires before data arrives,
     *                an error (typically `ETIMEDOUT` or equivalent) is returned.
     * @return Number of bytes read, or a negative value on error or timeout.
     * @details Uses `qb::io::socket::recv_n` which internally uses `select` for timeout handling.
     */
    int read_timeout(void *dest, std::size_t len, qb::io::endpoint &peer, const qb::duration &timeout) const noexcept;

    /**
     * @brief Try to read a datagram from the socket (non-blocking attempt).
     * @param dest Pointer to the buffer for received data.
     * @param len Maximum number of bytes to read.
     * @param peer Output parameter for the sender's endpoint if data is successfully read.
     * @return Number of bytes read if data was available immediately.
     *         Returns 0 if no data was available (and socket is non-blocking, would otherwise block).
     *         Returns a negative value on error.
     * @details Sets the socket to non-blocking, attempts a read, then restores its original blocking state.
     */
    int try_read(void *dest, std::size_t len, qb::io::endpoint &peer) const noexcept;

    /**
     * @brief Write (send) a datagram to a specific remote endpoint.
     * @param data Pointer to the data to be sent.
     * @param len Number of bytes to send from the `data` buffer.
     * @param to The destination `qb::io::endpoint`.
     * @return Number of bytes actually sent. For UDP, this is usually `len` on success.
     *         Returns a negative value on error.
     * @details A socket connected to a peer -- one made from a connected `io::socket` -- sends a datagram named to that
     *          peer, an answer to what it read, on every system: macOS and the BSDs refuse a destination named to a
     *          connected socket (`EISCONN`), so it goes there unnamed -- three system calls there (the refused send, the
     *          peer read back, the send). An AF_UNIX destination that names no path -- what those systems report for
     *          an unbound sender, a socket pair's other end among them -- names the peer only when neither the peer
     *          nor this socket is bound to a path (this socket's own name is read too, a fourth call): a bound socket
     *          may hear an unbound third one, whose answer never goes to the peer. An AF_UNIX path names the peer as
     *          the system resolves it, whatever length it is passed with -- a C string that ends at its first NUL or
     *          at the address's length: padded to a whole `sockaddr_un`, `SUN_LEN()` with no NUL counted, or its
     *          octets and one NUL are one name (Huly QB-1284: compared as addresses, a server bound with a whole
     *          `sockaddr_un` was not the peer of a socket that named it through `endpoint::as_un()`, and every
     *          datagram to it was dropped) --; a Linux abstract name, by every octet to its length. A name all the
     *          same, never the socket: another spelling of the same path -- relative, through a symbolic link -- is
     *          another name. A datagram named to another destination stays refused. An empty `to` names no address
     *          (Huly QB-1284).
     *          Linux takes a name, and sends to whatever socket it designates now: a socket made from an `io::socket`
     *          connected to a named AF_UNIX peer sends a datagram named to that peer unnamed too, through the
     *          association -- the peer read once when it was made, compared in memory, no system call more: a server
     *          gone answers there, never one bound at its path since (Huly QB-1284).
     * @see qb::io::socket::sendto(const void*, int, const endpoint&, int)
     */
    int write(const void *data, std::size_t len, qb::io::endpoint const &to) const noexcept;

    /**
     * @brief Set the socket's send and receive buffer sizes (SO_SNDBUF, SO_RCVBUF).
     * @param size The desired buffer size in bytes for both send and receive buffers.
     * @return 0 on success for both options, or a non-zero error code if setting either option fails.
     * @details On macOS the send buffer is also the largest datagram the socket sends -- 9216 octets as the system
     *          gives it over IP, 2048 over AF_UNIX: one longer is refused at the send, dropped and counted
     *          (`MaxDatagramSize`). A size of at least the largest datagram the application sends lifts that.
     */
    int set_buffer_size(std::size_t size) noexcept;

    /**
     * @brief Enable or disable the SO_BROADCAST socket option.
     * @param enable `true` to enable broadcasting, `false` to disable.
     * @return 0 on success, or a non-zero error code on failure.
     * @details Enabling this allows the socket to send packets to a broadcast address.
     */
    int set_broadcast(bool enable) noexcept;

    /**
     * @brief Join an IPv4 or IPv6 multicast group.
     * @param group Multicast group address string (e.g., "224.0.0.1" or "ff02::1").
     * @param iface Optional local interface address string or interface name to join the group on.
     *              If empty or null, the system chooses a default interface.
     * @return 0 on success, or a non-zero error code on failure.
     * @details Uses `IP_ADD_MEMBERSHIP` or `IPV6_JOIN_GROUP` socket options.
     */
    int join_multicast_group(const std::string &group, const std::string &iface = "") noexcept;

    /**
     * @brief Leave an IPv4 or IPv6 multicast group.
     * @param group Multicast group address string.
     * @param iface Optional local interface address string or interface name used when joining.
     * @return 0 on success, or a non-zero error code on failure.
     * @details Uses `IP_DROP_MEMBERSHIP` or `IPV6_LEAVE_GROUP` socket options.
     */
    int leave_multicast_group(const std::string &group, const std::string &iface = "") noexcept;

    /**
     * @brief Set the multicast Time-To-Live (TTL) for outgoing IPv4 packets or hop limit for IPv6.
     * @param ttl The TTL (for IPv4) or hop limit (for IPv6) value, clamped to [0, 255].
     *            A TTL of 0 restricts packets to the local host.
     *            A TTL of 1 restricts packets to the local subnet.
     * @return 0 on success, or a non-zero error code on failure.
     * @details Uses `IP_MULTICAST_TTL` or `IPV6_MULTICAST_HOPS` socket options.
     */
    int set_multicast_ttl(int ttl) noexcept;

    /**
     * @brief Set whether multicast packets sent from this socket are looped back to the local host.
     * @param enable `true` to enable multicast loopback (sender receives its own packets),
     *               `false` to disable (default is usually enabled).
     * @return 0 on success, or a non-zero error code on failure.
     * @details Uses `IP_MULTICAST_LOOP` or `IPV6_MULTICAST_LOOP` socket options.
     */
    int set_multicast_loopback(bool enable) noexcept;

    /**
     * @brief Get the address family of this UDP socket (e.g., AF_INET, AF_INET6, AF_UNIX).
     * @return The family, `AF_UNSPEC` where the system tells none, -1 for a socket not open.
     * @details Read from the system (`getsockname()`) whole, even where the address it reports passes what an endpoint
     *          holds -- an AF_UNIX path past `sun_path` --, and the last error left as it was: the family of the peer a
     *          datagram with no destination goes to is asked on the path of a refused send -- on macOS and the BSDs,
     *          when that send answered `ENOBUFS` (Huly QB-1284: on no other refusal).
     */
    int address_family() const noexcept;

    /**
     * @brief Check if the UDP socket is currently bound to a local address and port.
     * @return `true` if the socket is bound, `false` otherwise.
     * @details A UDP socket must be bound to receive unicast messages or to send packets
     *          from a specific local port.
     */
    bool is_bound() const noexcept;

    /**
     * @brief Shut the socket down both ways (`shutdown()`, QB_SD_BOTH): what qb's teardown and the transport's
     *        `close()` call before closing it.
     * @return 0 on success, or a non-zero error code on failure (the system's, as `shutdown()` answers it).
     * @details What it does, as in 3.3.0 -- whose text said it removed the association and closed the socket, which it
     *          never did: it neither removes the association a `connect()` made (the base class's
     *          `qb::io::socket::disconnect()` does, `connect()` to AF_UNSPEC) nor closes the socket. On Linux a
     *          shutdown is taken on any socket -- an unconnected one's too, which answers ENOTCONN while taking it --
     *          and reaches every holder of a shared descriptor (`dup()`, `fork()`, SCM_RIGHTS, a socket-activation
     *          manager), whose sends it then refuses: close with `close(QB_SD_NONE)` to leave them the socket as it is
     *          (Huly QB-1284). macOS and the BSDs take the shutdown of a connected socket alone: an unconnected one's
     *          is refused (ENOTCONN, measured), and its holders send on.
     */
    int disconnect() const noexcept;

#if !defined(_WIN32)

private: // the transport's questions: no member a program's own name can meet
    friend class qb::io::transport::udp;

    /// Whether `to` names the peer this socket is connected to (getpeername()): the same address -- an AF_UNIX path
    /// as the system resolves it, a nameless one only between two nameless sockets --, never compared as a whole
    /// sockaddr. Asked by the transport of a send refused for good or for one destination (Huly QB-1284).
    [[nodiscard]] bool names_its_peer(qb::io::endpoint const &to) const noexcept;
#endif

#if defined(__linux__)

private:
    friend class qb::io::transport::udp;
    friend struct socket_test_peer; ///< The tests' own: defined by them alone.

    /**
     * @brief Sends once more a datagram, to an AF_UNIX destination, that this socket was just refused with a
     *        would-block (`EAGAIN`): what the system answers that second send tells whose the refusal was. Linux only,
     *        and no application's call: `transport::udp` asks it of its socket.
     * @param data Pointer to the datagram.
     * @param len Its length in bytes.
     * @param to The destination the refused send named; an empty one is the peer this socket is connected to.
     * @param its_destination Set to true when the refusal is the destination's queue alone -- a peer that does not
     *        read, which is not the peer this socket is connected to: a datagram to drop, never to wait for. False
     *        otherwise.
     * @return The bytes sent when the second send was taken: the datagram has left. -1 otherwise, with the system error
     *         of the send that refused it: a would-block with `its_destination` false is a datagram to keep and wait
     *         for -- this socket's own buffer, or the peer it is connected to --; any other error is that send's own
     *         refusal, as `write()` would have answered it.
     * @pre Nothing else sends on this socket between the refused send and this call: another descriptor of it --
     *      duplicated, or inherited through a `fork()` -- that sends in between charges the buffer again, and the
     *      second send's refusal, the buffer's own, reads as its destination's: a datagram dropped that was to be
     *      waited for. `transport::udp` is driven from one thread and hands its descriptor to nobody.
     * @details Linux answers three refusals alike. This socket's OWN BUFFER: what it has sent that no receiver has
     *          read yet stays charged to it, and a send is refused once that fills the buffer -- read first here
     *          (`SIOCOUTQ` against `SO_SNDBUF`, the kernel's own test), and answered with no second send: waited for.
     *          Its CONNECTED PEER, whose queue is full: the kernel registers the sender's wake on that very send, and
     *          wakes it as the peer reads -- so a datagram for that peer is sent again UNNAMED, to the socket this one
     *          is connected to and never to whatever its name designates now, and waited for when refused again.
     *          ANOTHER DESTINATION, whose queue is full -- `net.unix.max_dgram_qlen` + 1 datagrams at a socket not
     *          connected to the sender --: no wake ever comes for it, and the socket stays writable; sent again named,
     *          and refused again, it is that destination's alone (`its_destination`). The second send is what makes
     *          the answer exact: what is charged to a socket only falls between two of its own sends, so once it reads
     *          under the whole, that send cannot be refused for the socket's own buffer -- one reading alone took a
     *          buffer that a receiver had just read from for a destination's queue (Huly QB-1284). The
     *          socket's writability tells none of them apart: Linux reports an AF_UNIX datagram socket writable only
     *          under a quarter of its buffer charged, while its sends succeed up to the whole. Two system calls when
     *          the buffer is this socket's own; otherwise four for a destination named -- the two readings, the name
     *          of the peer, the send -- and three with none: on the path of a refused send alone.
     *
     *          The second send never waits (`MSG_DONTWAIT`), whatever the socket's mode: on a blocking socket with a
     *          send timeout it waited that timeout a second time. And "the peer" is the SOCKET this
     *          one is connected to, which its name may no longer designate: a peer still alive whose path another
     *          socket has bound since is named like that other one -- a datagram named so lands at the name's new
     *          holder when the first send takes it, and at the connected socket when that send is refused and this
     *          one, unnamed, is taken.
     */
    [[nodiscard]] int write_again(const void *data, std::size_t len, qb::io::endpoint const &to, bool &its_destination) const noexcept;

private:
    /**
     * @brief Whether this socket's send buffer has room for one more datagram (Linux only): what it has sent that no
     *        receiver has read yet (`SIOCOUTQ`) is under `SO_SNDBUF` -- the kernel's own test, made before it looks at
     *        any destination. True when a reading fails: the send itself then tells.
     * @details What `transport::udp` asks before a datagram kept for a would-block is tried again later: Linux reports
     *          an AF_UNIX datagram socket writable, and wakes it, only under a QUARTER of that buffer charged, so a
     *          kept datagram is tried at a bounded rate where no writability comes (Huly QB-1284). Two
     *          system calls.
     */
    [[nodiscard]] bool send_buffer_has_room() const noexcept;
#endif

#if defined(__linux__)

private:
    friend class qb::io::transport::udp;

    /// Whether `to` names the AF_UNIX peer this socket was adopted connected to (`_peer`), compared in memory -- no
    /// system call; never for a peer that has no name: every datagram named to it goes through the association,
    /// unnamed (`write()`).
    [[nodiscard]] bool is_its_peer(qb::io::endpoint const &to) const noexcept;

    /// `write()` for a socket that keeps a peer's name and a datagram that names a destination: unnamed to that peer,
    /// by name to any other. Out of `write()`, whose every other datagram then pays one test for it and no more.
    [[nodiscard]] int write_keeping_a_peer(const void *data, int len, qb::io::endpoint const &to) const noexcept;

    /// Whether this socket was adopted connected to an AF_UNIX peer that had no name then -- a socket pair's other end
    /// -- and has learned none since (`learn_peer_name()`): its length alone, Linux's nameless address, in memory.
    [[nodiscard]] bool
    connected_to_an_unnamed_peer() const noexcept {
#if defined(QB_ENABLE_UDS) && QB__HAS_UDS
        return _peer.len() != 0 && _peer.len() <= offsetof(sockaddr_un, sun_path);
#else
        return false;
#endif
    }

    /// The name the peer of `connected_to_an_unnamed_peer()` took since -- a bind, a SO_PASSCRED autobind -- asked of
    /// the peer itself (getpeername()), and kept as the peer's when there is one: a datagram named to it then goes
    /// through the association. The last error left as it was. Called by `transport::udp`
    /// before it sends a datagram named to an AF_UNIX destination, on the object's thread: `write()`, const, reads
    /// `_peer` and writes nothing, so two threads sending through one socket are as in 3.3.0 between const calls
    /// (a thread that sends while the object's transport learns still meets that one write).
    /// Its price: one getpeername() per datagram named to an AF_UNIX destination, on a socket adopted connected to an
    /// unnamed peer, for as long as that peer has no name -- for ever if it never takes one.
    void learn_peer_name() noexcept;

private:
    /// The AF_UNIX peer this socket was connected to when it was adopted (`socket(io::socket &&)`, `operator=`), with
    /// its name or with none: getpeername() read once there; empty for any other socket, and from an `init()` that
    /// opens a descriptor on -- a socket closed or handed away (`close()`, `release_handle()`) is live again only
    /// through one of those three, and an `init()` on a socket still open keeps its descriptor and this peer. A
    /// datagram named to it is sent UNNAMED, through the association (`write()`): a peer gone answers there --
    /// ECONNREFUSED --, where a send by name reached whatever socket its path designates now, a server bound there
    /// again whose answers the kernel refused (EPERM), the client told nothing (Huly QB-1284).
    /// A socket the application connects or disconnects itself, behind the object, is not seen: connected to another
    /// peer, a datagram named to the first goes to the new one, unnamed; disconnected, it answers ENOTCONN and is
    /// dropped, for ever, where its name would have reached the first. A peer with no name at
    /// the adoption is kept nameless, and its name learned by the object's transport before it sends a datagram named
    /// to an AF_UNIX destination (`learn_peer_name()`) -- one getpeername() per such datagram, on a socket adopted
    /// connected to an unnamed peer, for as long as that peer has no name (for ever if it never takes one).
    qb::io::endpoint _peer;
#endif
};

} // namespace qb::io::udp

#endif // QB_IO_UDP_SOCKET_H_
