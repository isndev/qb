/**
 * @file qb/io/system/sys__socket.h
 * @brief Comprehensive cross-platform socket interface implementation
 *
 * This file provides a unified socket API that abstracts platform-specific
 * implementations (Windows/POSIX) behind a consistent interface with:
 * - Complete protocol header structures (IP, TCP, UDP, ICMP, ARP)
 * - Socket management for both connection-oriented and connectionless protocols
 * - Full IPv4/IPv6 dual-stack capabilities with transparent fallback
 * - Advanced non-blocking I/O support with timeout controls
 * - Platform-independent endpoint representation for all address families
 * - Comprehensive socket options management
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

#ifndef QB_IO_SOCKET_H
#define QB_IO_SOCKET_H

#include <algorithm> // std::min — used by endpoint::as_is_raw's length clamp
#include <chrono>
#include <errno.h>
#include <filesystem>
#include <functional>
#include <memory>
#include <sstream>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

#include <qb/io/config.h>
#include <qb/system/time.h>

#if !defined(_WS2IPDEF_)
/**
 * @brief Checks if an IPv4 address is a loopback address
 *
 * Tests whether the given IPv4 address falls within the loopback address range
 * (127.0.0.0/8) as defined in RFC 1122.
 *
 * @param a Pointer to the IPv4 address structure to check
 * @return true if the address is a loopback address (127.x.x.x), false otherwise
 */
inline bool
IN4_IS_ADDR_LOOPBACK(const in_addr *a) {
    return (ntohl(a->s_addr) >> 24) == 0x7fu; // 127/8: the FIRST octet, s_addr being in network order (Huly QB-1003)
}
/**
 * @brief Checks if an IPv4 address is a link-local address
 *
 * Link-local addresses are in the range 169.254.0.0/16 and are used
 * when DHCP is unavailable.
 *
 * @param a Pointer to the IPv4 address structure to check
 * @return true if the address is a link-local address, false otherwise
 */
inline bool
IN4_IS_ADDR_LINKLOCAL(const in_addr *a) {
    return (ntohl(a->s_addr) >> 16) == 0xa9feu; // 169.254/16: the first two octets, on any host byte order
}
/**
 * @brief Checks if an IPv6 address is a global unicast address
 *
 * @param a Pointer to the IPv6 address structure to check
 * @return true if the address is a global unicast address, false otherwise
 */
inline bool
IN6_IS_ADDR_GLOBAL(const in6_addr *a) {
    //
    // Check the format prefix and exclude addresses
    // whose high 4 bits are all zero or all one.
    // This is a cheap way of excluding v4-compatible,
    // v4-mapped, loopback, multicast, link-local, site-local.
    //
    unsigned int High = (a->s6_addr[0] & 0xf0);
    return ((High != 0) && (High != 0xf0));
}
#endif

#define QB_ADDR_ANY(af) (af == AF_INET ? "0.0.0.0" : "::")
#define QB_MAX_CHAR_UCHAR 4
#define QB_MAX_CHAR_USHORT 6

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif

#if !defined MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

namespace qb::io {
/// The error of every call given a Unix path that does not fit `sun_path` (`endpoint::as_un()`): ENAMETOOLONG, and on
/// Windows the Winsock value that says the same where a socket's error is read, WSAENAMETOOLONG (Huly QB-1284).
#ifdef _WIN32
inline constexpr int socket_error_name_too_long = WSAENAMETOOLONG;
#else
inline constexpr int socket_error_name_too_long = ENAMETOOLONG;
#endif

QB__NS_INLINE
namespace inet {

// #define _make_dotted_decimal(b1,b2,b3,b4) ( ( ((uint32_t)(b4) << 24) & 0xff000000 ) |
// (
// ((uint32_t)(b3) << 16) & 0x00ff0000 ) | ( ((uint32_t)(b2) << 8) & 0x0000ff00 ) | (
// (uint32_t)(b1) & 0x000000ff ) )
static const socket_type invalid_socket = static_cast<socket_type>(-1); // Modern C++: modern cast

QB__NS_INLINE
namespace ip {
#pragma pack(push, 1)
// ip packet
/**
 * @struct ip_header
 * @brief Internet Protocol (IPv4) header structure
 *
 * Complete representation of an IPv4 header according to RFC 791.
 * Contains all fields necessary for packet processing, including
 * version, header length, type of service, packet length, fragmentation
 * information, time-to-live, protocol identifier, checksum, and addresses.
 */
struct ip_header {
    // header size; 5+
    unsigned char header_length : 4;

    // IP version: 0100/0x04(IPv4), 0110/0x05(IPv6)
    unsigned char version : 4;

    // type of service:
    union {
        unsigned char value;
        struct {
            unsigned char priority : 3;
            unsigned char D : 1;        // delay: 0(normal), 1(as little as possible)
            unsigned char T : 1;        // throughput: 0(normal), 1(as big as possible)
            unsigned char R : 1;        // reliability: 0(normal), 1(as big as possible)
            unsigned char C : 1;        // transmission cost: 0(normal), 1(as little as possible)
            unsigned char reserved : 1; // always be zero
        } detail;
    } TOS;

    // total size, header + data; MAX length is: 65535
    unsigned short total_length;

    // identifier: all split small packet set as the same value.
    unsigned short identifier;

    // flags and frag
    unsigned short flags : 3;
    unsigned short frag : 13;

    // time of living, decreased by route, if zero, this packet will by dropped
    // avoid foward looply.
    unsigned char TTL;

    // protocol
    // 1: ICMP
    // 2: IGMP
    // 6: TCP
    // 0x11/17: UDP
    // 0x58/88: IGRP
    // 0x59/89: OSPF
    unsigned char protocol; // TCP / UDP / Other

    // check header of IP-PACKET 's correctness.
    unsigned short checksum;

    /**
     * @union dotted_decimal_t
     * @brief Utility for handling IPv4 addresses in dotted decimal notation
     */
    typedef union {
        unsigned int value;
        struct {
            unsigned int B1 : 8, B2 : 8, B3 : 8, B4 : 8;
        } detail;
    } dotted_decimal_t;

    // source ip address
    dotted_decimal_t src_ip;

    // destination ip address
    dotted_decimal_t dst_ip;
};

/**
 * @struct psd_header
 * @brief Pseudo header for TCP/UDP checksum calculation
 *
 * This structure is used when calculating checksums for TCP and UDP protocols.
 * It's not part of the actual packet header but is used in the checksum
 * calculation process to include IP-level information as specified in RFC 793.
 */
struct psd_header {
    unsigned long  src_addr;
    unsigned long  dst_addr;
    char           mbz;
    char           protocol;
    unsigned short tcp_length;
};

/**
 * @struct tcp_header
 * @brief Transmission Control Protocol (TCP) header structure
 *
 * Complete TCP header definition as specified in RFC 793, containing all
 * fields required for connection management, reliable data transfer,
 * flow control, and other TCP functionality.
 */
struct tcp_header {
    unsigned short src_port; // lgtm [cpp/class-many-fields]
    unsigned short dst_port;
    unsigned int   seqno;
    unsigned int   ackno;
    unsigned char  header_length : 4;
    unsigned char  reserved : 4;
    unsigned char  flg_fin : 1, flg_syn : 1, flg_rst : 1, flg_psh : 1, flg_ack : 1, flg_urg : 1, flg_reserved : 2;
    unsigned short win_length;
    unsigned short checksum;
    unsigned short urp;
};

/**
 * @struct udp_header
 * @brief User Datagram Protocol (UDP) header structure
 *
 * UDP header definition as specified in RFC 768, containing the minimal
 * fields required for connectionless datagram delivery.
 */
struct udp_header {
    unsigned short src_port;
    unsigned short dst_port;
    unsigned short length;
    unsigned short checksum;
};

/**
 * @struct icmp_header
 * @brief ICMP header structure
 *
 * Contains the fields for Internet Control Message Protocol headers.
 */
struct icmp_header {
    unsigned char  type;     // 8bit type
    unsigned char  code;     // 8bit code
    unsigned short checksum; // 16bit check sum
    unsigned short id;       // identifier: usually use process id
    unsigned short seqno;    // message sequence NO.
};

/**
 * @struct eth_header
 * @brief Ethernet frame header structure
 */
struct eth_header {
    unsigned dst_eth[6];
    unsigned src_eth[6];
    unsigned eth_type;
};

/**
 * @struct arp_header
 * @brief ARP packet header structure
 *
 * Address Resolution Protocol header used to map IP addresses to MAC addresses.
 */
struct arp_header {
    unsigned short arp_hw;     // format of hardware address
    unsigned short arp_pro;    // format of protocol address
    unsigned char  arp_hlen;   // length of hardware address
    unsigned char  arp_plen;   // length of protocol address
    unsigned short arp_op;     // arp operation
    unsigned char  arp_oha[6]; // sender hardware address
    unsigned long  arp_opa;    // sender protocol address
    unsigned char  arp_tha;    // target hardware address
    unsigned long  arp_tpa;    // target protocol address;
};

/**
 * @struct arp_packet
 * @brief Complete ARP packet with Ethernet header
 */
struct arp_packet {
    eth_header ethhdr;
    arp_header arphdr;
};
#pragma pack(pop)

// Every platform qb builds on provides inet_ntop/inet_pton natively, so `compat` is a
// pure re-export. It used to carry a `#if QB__HAS_NTOP / #else` pair whose else-branch
// declared the two functions for a bundled fallback implementation; that fallback was
// unbuildable three times over (its `#include` did not resolve from any include path, it
// opened `qb::inet::ip::compat` rather than the `qb::io::inet::ip::compat` declared here,
// and QB__HAS_NTOP is 0 only for a pre-Vista Windows target that cannot host C++20), so
// the declarations could only ever have produced a link error. Both are gone.
namespace compat {
using ::inet_ntop;
using ::inet_pton;
} // namespace compat

/**
 * @brief Checks if an IPv4 address is a global address
 *
 * Tests whether the given IPv4 address is usable for global routing,
 * excluding special-purpose addresses like loopback, link-local,
 * private networks, etc.
 *
 * @param addr Pointer to the IPv4 address structure to check
 * @return true if the address is globally routable, false otherwise
 */
inline bool
is_global_in4_addr(const in_addr *addr) {
    return !IN4_IS_ADDR_LOOPBACK(addr) && !IN4_IS_ADDR_LINKLOCAL(addr);
};
/**
 * @brief Checks if an IPv6 address is a global address
 *
 * Tests whether the given IPv6 address is usable for global routing,
 * excluding special-purpose addresses like loopback, link-local,
 * unique local addresses, etc.
 *
 * @param addr Pointer to the IPv6 address structure to check
 * @return true if the address is globally routable, false otherwise
 */
inline bool
is_global_in6_addr(const in6_addr *addr) {
    return !!IN6_IS_ADDR_GLOBAL(addr);
};

struct endpoint {
public:
    /**
     * @brief Default constructor
     *
     * Creates an endpoint with zeroed values.
     */
    endpoint() {
        this->zeroset();
    }
    /**
     * @brief Copy constructor
     *
     * @param rhs The endpoint to copy
     */
    endpoint(const endpoint &rhs) noexcept {
        this->as_is(rhs);
    }
    /**
     * @brief Construct endpoint from addrinfo
     *
     * @param info Pointer to addrinfo structure
     */
    explicit endpoint(const addrinfo *info) {
        as_is(info);
    }
    /**
     * @brief Construct endpoint from sockaddr
     *
     * @param info Pointer to sockaddr structure
     */
    explicit endpoint(const sockaddr *info) {
        as_is(info);
    }
    /**
     * @brief Construct endpoint from an IPv4 or IPv6 address text and a port
     *
     * @param addr Dotted-quad IPv4 or IPv6 text; one that does not parse leaves the endpoint invalid
     * @param port Port number in host byte order
     */
    explicit endpoint(const char *addr, unsigned short port = 0) {
        as_in(addr, port);
    }
    /**
     * @brief Construct endpoint from IPv4 address and port
     *
     * @param addr IPv4 address in host byte order (e.g. INADDR_LOOPBACK; it is stored with htonl)
     * @param port Port number in host byte order
     */
    explicit endpoint(uint32_t addr, unsigned short port = 0) {
        as_in(addr, port);
    }
    endpoint(int family, const void *addr, unsigned short port = 0) {
        as_in(family, addr, port);
    }

    /**
     * @brief Boolean operator to check if the endpoint is valid
     *
     * @return true if the endpoint has a valid address
     */
    explicit
    operator bool() const {
        return this->af() != AF_UNSPEC && !this->path_too_long();
    }
    /**
     * @brief Whether the path given to `as_un()` does not fit: the endpoint names no address, and every call it is
     *        given to refuses it with `socket_error_name_too_long`, the system not asked (since 3.4)
     */
    bool
    path_too_long() const noexcept {
#if defined(QB_ENABLE_UDS) && QB__HAS_UDS
        return this->len() == 0 && this->af() == AF_UNIX;
#else
        return false;
#endif
    }

    endpoint &
    operator=(const endpoint &rhs) noexcept {
        return this->as_is(rhs);
    }
    endpoint &
    as_is(const endpoint &rhs) noexcept {
        // The whole object is copied, so there is nothing to clear first -- and `e = e` must
        // not clear its own source (Huly QB-322: it left the endpoint AF_UNSPEC). A memcpy: noexcept,
        // so what holds endpoints moves without throwing -- a vector of QUIC packets moves them when it
        // grows instead of copying each payload (Huly QB-1283).
        if (this != &rhs)
            ::memcpy(reinterpret_cast<void *>(this), &rhs, sizeof(rhs));
        return *this;
    }
    endpoint &
    as_is(const addrinfo *info) {
        return this->as_is_raw(info->ai_addr, info->ai_addrlen);
    }
    /**
     * @brief Names the address in a sockaddr whose length is not given
     * @param addr An address whole: a `sockaddr_in`, a `sockaddr_in6`, or a `sockaddr_un` read to the NUL that ends its path
     *             and no further, or to the end of `sun_path` when the path fills it. On macOS and the BSDs, where an
     *             address says its own length, it is read no further than that; a length that reaches no path -- 0, in an
     *             address a program filled -- is taken for none. Elsewhere one cut before its NUL is
     *             `as_is_raw(addr, length)`'s.
     */
    endpoint &
    as_is(const sockaddr *addr) {
        // The family is read BEFORE anything is cleared, and every branch tolerates `addr`
        // being this endpoint's own storage, `ep.as_is(&ep.sa_)` (Huly QB-322).
        switch (addr->sa_family) {
            case AF_INET:
                return this->as_is_raw(addr, sizeof(sockaddr_in));
            case AF_INET6:
                return this->as_is_raw(addr, sizeof(sockaddr_in6));
#if defined(QB_ENABLE_UDS) && QB__HAS_UDS
            case AF_UNIX: {
                // A path that fills sun_path has no NUL there: an endpoint holds such an address whole, as recvfrom() and
                // local_endpoint() report it on Linux. Read as a string, it went on past the sockaddr (Huly QB-1284).
                const auto &path = reinterpret_cast<const sockaddr_un *>(addr)->sun_path;
#if QB__HAS_SA_LEN
                // Where the address says its length, that ends the path if no NUL did: one bound without its NUL has none
                // counted, and the system writes none after it. Longer than sun_path, it is too long a path.
                constexpr size_t head = offsetof(struct sockaddr_un, sun_path);
                if (addr->sa_len > head && addr->sa_len != sizeof(sockaddr_un)) {
                    const size_t n = std::min<size_t>(addr->sa_len - head, sizeof(path));
                    char         named[sizeof(path) + 1];
                    ::memcpy(named, path, n);
                    named[n] = 0;
                    return this->as_un(named);
                }
#endif
                if (::memchr(path, 0, sizeof(path)) == nullptr)
                    return this->as_is_raw(addr, sizeof(sockaddr_un));
                return this->as_un(path);
            }
#endif
        }
        this->zeroset();
        return *this;
    }
    endpoint &
    as_in(int family, const void *addr_in, u_short port) {
        this->zeroset();
        this->af(family);
        this->port(port);
        switch (family) {
            case AF_INET:
                ::memcpy(&in4_.sin_addr, addr_in, sizeof(in_addr));
                this->len(sizeof(sockaddr_in));
                break;
            case AF_INET6:
                ::memcpy(&in6_.sin6_addr, addr_in, sizeof(in6_addr));
                this->len(sizeof(sockaddr_in6));
                break;
        }
        return *this;
    }
    endpoint &
    as_in(const char *addr, unsigned short port) {
        this->zeroset();

        /*
         * Windows XP no inet_pton or inet_ntop
         */
        if (strchr(addr, ':') == nullptr) { // ipv4
            if (compat::inet_pton(AF_INET, addr, &this->in4_.sin_addr) == 1) {
                this->in4_.sin_family = AF_INET;
                this->in4_.sin_port   = htons(port);
                this->len(sizeof(sockaddr_in));
            }
        } else { // ipv6
            if (compat::inet_pton(AF_INET6, addr, &this->in6_.sin6_addr) == 1) {
                this->in6_.sin6_family = AF_INET6;
                this->in6_.sin6_port   = htons(port);
                this->len(sizeof(sockaddr_in6));
            }
        }

        return *this;
    }
    endpoint &
    as_in(uint32_t addr, u_short port) {
        this->zeroset();

        this->af(AF_INET);
        this->addr_v4(addr);
        this->port(port);
        this->len(sizeof(sockaddr_in));
        return *this;
    }

#if defined(QB_ENABLE_UDS) && QB__HAS_UDS
    /**
     * @brief Names the Unix socket at a path
     *
     * The path and its NUL have to fit `sun_path`: 107 octets at most on Linux and Windows, 103 on macOS and the BSDs.
     * A longer one names no address (since 3.4): `path_too_long()`. It was cut to what fits, which is the path of
     * another socket, bound, connected to and written to with success (Huly QB-1284). An empty name leaves the endpoint
     * empty, and so does a Linux abstract one, whose first octet is a NUL: `as_is_raw()` takes its address.
     */
    endpoint &
    as_un(const char *name) {
        // zeroset() like every other as_*() mutator: udp::identity's hasher
        // hashes the first len() bytes and relies on no stale bytes from a
        // previously stored (longer) address remaining in the union. The path
        // is copied into a local first: `name` may be this endpoint's own
        // sun_path, which zeroset() would erase before it is read (Huly QB-322).
        char         path[sizeof(un_.sun_path)];
        const size_t n = ::strnlen(name, sizeof(path)); // sizeof(path): no room is left for its NUL
        ::memcpy(path, name, n);
        this->zeroset();
        if (n > 0) {
            un_.sun_family = AF_UNIX;
            if (n == sizeof(path))
                return *this; // path_too_long(): a Unix address of length 0, which no system call reports
            ::memcpy(un_.sun_path, path, n);
            this->len(offsetof(struct sockaddr_un, sun_path) + n + 1);
        } else {
            un_.sun_family = AF_UNSPEC;
            this->len(0);
        }
        return *this;
    }
#endif

    endpoint &
    as_is_raw(const void *ai_addr, size_t ai_addrlen) {
        // Clamp to the storage union rather than trusting the caller's length. Today every production caller
        // feeds a system-supplied one — `as_is(const addrinfo *)`, run by `socket::resolve_i` on every
        // getaddrinfo answer (every resolve and hostname connect), and ngtcp2's path addresses, filled by
        // recvfrom — so it cannot currently be exceeded. But this is a public `(const void *, size_t)` entry
        // that memcpy's straight into `*this`, and an over-long length would run off the end of the object.
        const size_t n = std::min(ai_addrlen, sizeof(*this));
        // memmove, then clear the tail: `ai_addr` may be this endpoint's own storage, which a
        // zeroset() first would erase (Huly QB-322).
        ::memmove(reinterpret_cast<void *>(this), ai_addr, n);
        ::memset(reinterpret_cast<char *>(this) + n, 0x0, sizeof(*this) - n);
        this->len(n);
        return *this;
    }

    /**
     * @brief Resets the endpoint to zeroed values
     */
    void
    zeroset() {
        ::memset(reinterpret_cast<void *>(this), 0x0, sizeof(*this));
    }

    /**
     * @brief Sets the address family
     *
     * @param v Address family value (e.g., AF_INET, AF_INET6)
     */
    void
    af(int v) {
        sa_.sa_family = static_cast<uint16_t>(v);
    }
    /**
     * @brief Gets the address family
     *
     * @return The address family value
     */
    int
    af() const {
        return sa_.sa_family;
    }

    /**
     * @brief Sets the IP address from string representation
     *
     * Parses and sets the IP address from a string like "192.168.1.1" or "2001:db8::1".
     * Automatically detects and handles both IPv4 and IPv6 formats. The port is kept; a
     * family change also sets `len()` and clears the other family's fields (IPv6
     * `sin6_flowinfo` / `sin6_scope_id`). A text that does not parse leaves the endpoint
     * unchanged.
     *
     * @param addr String containing the IP address in standard notation
     */
    void
    ip(const char *addr) {
        // Parse first, then re-establish the whole sockaddr invariant -- family, length,
        // a cleared tail -- so a default endpoint, or a v4 turned v6, is a valid sockaddr
        // and not one whose len() is 0 or stale (Huly QB-323).
        // The port is kept from an inet endpoint, or a default one given a port first; a
        // UDS endpoint has none (those bytes are its path).
        const auto family    = this->af();
        const auto kept_port = (family == AF_INET || family == AF_INET6 || family == AF_UNSPEC) ? this->port() : u_short{0};
        if (strchr(addr, ':') == nullptr) { // ipv4
            in_addr parsed{};
            if (compat::inet_pton(AF_INET, addr, &parsed) != 1)
                return;
            if (family != AF_INET) {
                this->zeroset();
                this->af(AF_INET);
                this->port(kept_port);
            }
            this->in4_.sin_addr = parsed;
            this->len(sizeof(sockaddr_in));
        } else { // ipv6
            in6_addr parsed{};
            if (compat::inet_pton(AF_INET6, addr, &parsed) != 1)
                return;
            if (family != AF_INET6) {
                this->zeroset();
                this->af(AF_INET6);
                this->port(kept_port);
            }
            this->in6_.sin6_addr = parsed;
            this->len(sizeof(sockaddr_in6));
        }
    }
    /**
     * @brief Gets the IP address as a string
     *
     * @return String representation of the IP address
     */
    std::string
    ip() const {
        // Full IN_MAX_ADDRSTRLEN: inaddr_to_string hands inet_ntop a size of
        // INET6_ADDRSTRLEN, so the backing buffer must be at least that large
        // (the previous N-1 sizing allowed a one-byte overflow on the longest
        // IPv6 representations).
        std::string ipstring(IN_MAX_ADDRSTRLEN, '\0');

        auto str = inaddr_to_string(&ipstring.front(), [](const in_addr *) { return true; }, [](const in6_addr *) { return true; });

        ipstring.resize(str ? strlen(str) : 0);
        return ipstring;
    }
    /**
     * @brief Creates a string representation of the endpoint
     *
     * @return String in format "address:port" or "[address]:port" for IPv6
     */
    std::string
    to_string() const {
        std::string addr(IN_MAX_ADDRSTRLEN + sizeof("65535") + 2, '[');

        size_t n = 0;

        switch (sa_.sa_family) {
            case AF_INET:
                n = strlen(compat::inet_ntop(AF_INET, &in4_.sin_addr, &addr.front(), static_cast<socklen_t>(addr.length())));
                n += snprintf(&addr.front() + n, QB_MAX_CHAR_USHORT + 1, ":%u", this->port());
                break;
            case AF_INET6:
                n = strlen(compat::inet_ntop(AF_INET6, &in6_.sin6_addr, &addr.front() + 1, static_cast<socklen_t>(addr.length() - 1)));
                ++n; // account for the leading '[' — else the closing ']' overwrites the last address char
                n += snprintf(&addr.front() + n, QB_MAX_CHAR_USHORT + 2, "]:%u", this->port());
                break;
#if defined(QB_ENABLE_UDS) && QB__HAS_UDS
            case AF_UNIX: {
                // `len()` is the kernel-reported sockaddr size. For a pathname
                // socket it is `offsetof(sun_path) + strlen(path) + 1`; for an
                // unnamed / autobind socket it can be as small as the family
                // field alone (e.g. `len() == 2` for an unbound UDS peer). The
                // old `len() - offsetof - 1` underflowed `size_t` in that case
                // and `assign()` then read ~4 GiB past the union. Bound the path
                // length to what is actually present and stop at the first NUL.
                constexpr auto    off  = offsetof(struct sockaddr_un, sun_path);
                const std::size_t have = static_cast<std::size_t>(this->len()); // socklen_t is signed on Windows: compare unsigned
                std::size_t       span = have > off ? have - off : 0u;
                if (span > sizeof(un_.sun_path))
                    span = sizeof(un_.sun_path);
                n = 0;
                while (n < span && un_.sun_path[n] != '\0')
                    ++n;
                addr.assign(un_.sun_path, n);
                break;
            }
#endif
        }

        addr.resize(n);

        return addr;
    }

    /**
     * @brief Gets the port number
     *
     * @return The port number in host byte order
     */
    unsigned short
    port() const {
        return ntohs(in4_.sin_port);
    }
    /**
     * @brief Sets the port number
     *
     * @param value Port number in host byte order
     */
    void
    port(unsigned short value) {
        in4_.sin_port = htons(value);
    }

    /**
     * @brief Sets the IPv4 address
     *
     * @param addr IPv4 address in host byte order (stored with htonl)
     */
    void
    addr_v4(uint32_t addr) {
        in4_.sin_addr.s_addr = htonl(addr);
    }
    /**
     * @brief Gets the IPv4 address
     *
     * @return IPv4 address in host byte order (read back with ntohl)
     */
    uint32_t
    addr_v4() const {
        return ntohl(in4_.sin_addr.s_addr);
    }

    /*
     %N: s_net   127
     %H: s_host  0
     %L: s_lh    0
     %M: s_impno 1
     %l: low byte of port
     %h: high byte of port
    */
    std::string
    format_v4(const char *foramt) {
        static const char *const _SIN_FORMATS[] = {"%N", "%H", "%L", "%M", "%l", "%h"};

        unsigned char addr_bytes[sizeof(in4_.sin_addr.s_addr) + sizeof(u_short)];
        memcpy(addr_bytes, &in4_.sin_addr.s_addr, sizeof(in4_.sin_addr.s_addr));
        memcpy(addr_bytes + sizeof(in4_.sin_addr.s_addr), &in4_.sin_port, sizeof(in4_.sin_port));

        char         snum[sizeof("255")] = {0};
        const size_t _N0                 = sizeof("%N") - 1;
        std::string  s                   = foramt;
        for (size_t idx = 0; idx < QB_ARRAYSIZE(_SIN_FORMATS); ++idx) {
            auto fmt   = _SIN_FORMATS[idx];
            auto offst = s.find(fmt);
            if (offst != std::string::npos) {
                snprintf(snum, QB_MAX_CHAR_UCHAR, "%u", addr_bytes[idx]);
                s.replace(offst, _N0, snum);
            }
        }

        return s;
    }

    // in_addr(ip) to string with pred
    template <typename _Pred4, typename _Pred6>
    const char *
    inaddr_to_string(char *str /*[IN_MAX_ADDRSTRLEN]*/, _Pred4 &&pred4, _Pred6 &&pred6) const {
        switch (af()) {
            case AF_INET:
                if (pred4(&in4_.sin_addr))
                    return compat::inet_ntop(AF_INET, &in4_.sin_addr, str, INET_ADDRSTRLEN);
                break;
            case AF_INET6:
                if (pred6(&in6_.sin6_addr))
                    return compat::inet_ntop(AF_INET6, &in6_.sin6_addr, str, INET6_ADDRSTRLEN);
                break;
        }
        return nullptr;
    }

    // in_addr(ip) to csv without loopback or linklocal address
    void
    inaddr_to_csv_nl(std::string &csv) {
        char str[INET6_ADDRSTRLEN] = {0};
        if (inaddr_to_string(str, is_global_in4_addr, is_global_in6_addr)) {
            csv += str;
            csv += ',';
        }
    }

    // the in_addr(from sockaddr) to csv string helper function without loopback or
    // linklocal address
    static void
    inaddr_to_csv_nl(const sockaddr *addr, std::string &csv) {
        endpoint(addr).inaddr_to_csv_nl(csv);
    }

    // the in_addr/in6_addr to csv string helper function without loopback or linklocal
    // address the inaddr should be union of in_addr,in6_addr or ensure it's memory
    // enough when family=AF_INET6
    static void
    inaddr_to_csv_nl(int family, const void *inaddr, std::string &csv) {
        endpoint(family, inaddr).inaddr_to_csv_nl(csv);
    }

    void
    len(size_t n) {
#if !QB__HAS_SA_LEN
        len_ = static_cast<uint8_t>(n);
#else
        sa_.sa_len = static_cast<uint8_t>(n);
#endif
    }
    socklen_t
    len() const {
#if !QB__HAS_SA_LEN
        return len_;
#else
        return sa_.sa_len;
#endif
    }

    /**
     * @brief Storage union for different address types
     *
     * Contains the actual socket address storage in various formats.
     */
    union {
        sockaddr     sa_;
        sockaddr_in  in4_;
        sockaddr_in6 in6_;
#if defined(QB_ENABLE_UDS) && QB__HAS_UDS
        sockaddr_un un_;
#endif
    };
#if !QB__HAS_SA_LEN
    uint8_t len_;
#endif
};

/**
 * @enum IP Stack Version
 * @brief Supported IP protocol versions
 *
 * Enum defining the IP protocol capabilities that can be detected
 * or required by socket operations. Flags can be combined to indicate
 * support for multiple protocol versions.
 */
enum : u_short {
    ipsv_unavailable = 0,                    ///< No IP support available
    ipsv_ipv4        = 1,                    ///< IPv4 support only
    ipsv_ipv6        = 2,                    ///< IPv6 support only
    ipsv_dual_stack  = ipsv_ipv4 | ipsv_ipv6 ///< Both IPv4 and IPv6 supported
};
} // namespace ip

#if !QB__HAS_NS_INLINE
using namespace qb::io::inet::ip;
#endif

/*
** CLASS socket: a posix socket wrapper
*/
class QB_API socket {
public: /// portable connect APIs
    // connect by name, v4 or v6 per getipsv() (v4-mapped on an IPv6-only network); a
    // local-scope target (127/8, 169.254/16, ::1, ULA, fe80::/10) is always attempted.
    QB__DECL int xpconnect(const char *hostname, u_short port, u_short local_port = 0);
    QB__DECL int xpconnect_n(const char *hostname, u_short port, const qb::duration &wtimeout, u_short local_port = 0);

    // easy to connect a server ipv4 or ipv6.
    QB__DECL int pconnect(const char *hostname, u_short port, u_short local_port = 0);
    QB__DECL int pconnect_n(const char *hostname, u_short port, const qb::duration &wtimeout, u_short local_port = 0);
    QB__DECL int pconnect_n(const char *hostname, u_short port, u_short local_port = 0);

    // easy to connect a server ipv4 or ipv6.
    QB__DECL int pconnect(const endpoint &ep, u_short local_port = 0);
    QB__DECL int pconnect_n(const endpoint &ep, const qb::duration &wtimeout, u_short local_port = 0);
    QB__DECL int pconnect_n(const endpoint &ep, u_short local_port = 0);

    // easy to create a tcp ipv4 or ipv6 server socket; `share_port` sets SO_REUSEPORT before the bind and fails with
    // ENOPROTOOPT where the system has none (Windows) -- see reuse_port().
    QB__DECL int pserve(const char *addr, u_short port);
    QB__DECL int pserve(const endpoint &ep, bool share_port = false);

public:
    /**
     * @brief Default constructor
     *
     * Creates an uninitialized socket. The socket is not usable until
     * open() is called.
     */
    QB__DECL socket();

    /**
     * @brief Constructs with existing socket handle
     *
     * Takes ownership of the provided socket handle.
     *
     * @param handle Native socket handle to wrap
     */
    QB__DECL socket(socket_type handle);
    /**
     * @brief Copy constructor (deleted)
     *
     * Socket objects cannot be copied.
     */
    QB__DECL socket(const socket &) = delete;
    /**
     * @brief Move constructor
     *
     * Takes ownership of the socket from another instance.
     *
     * @param other Socket to move from
     */
    QB__DECL socket(socket &&);

    /**
     * @brief Assignment from socket handle
     *
     * @param handle Native socket handle to wrap
     * @return Reference to this socket
     */
    QB__DECL socket &operator=(socket_type handle);
    /**
     * @brief Copy assignment (deleted)
     *
     * Socket objects cannot be copied.
     */
    QB__DECL socket &operator=(const socket &) = delete;
    /**
     * @brief Move assignment operator
     *
     * @return Reference to this socket
     */
    QB__DECL socket &operator=(socket &&);
    /**
     * @brief Constructs and opens a socket with the specified parameters
     *
     * @param af Address family (AF_INET, AF_INET6)
     * @param type Socket type (SOCK_STREAM, SOCK_DGRAM)
     * @param protocol Protocol to use (typically 0)
     */
    QB__DECL socket(int af, int type, int protocol);

    /**
     * @brief Destructor
     *
     * Automatically closes the socket if still open.
     */
    QB__DECL ~socket();

    // swap with other when this fd is closed.
    QB__DECL socket &swap(socket &who);

    /**
     * @brief Opens a new socket
     *
     * Creates a new socket with the specified parameters.
     *
     * @param af Address family (AF_INET, AF_INET6)
     * @param type Socket type (SOCK_STREAM, SOCK_DGRAM)
     * @param protocol Protocol to use (typically 0)
     * @return true if socket was successfully opened
     * @details A program this process launches is not given it (Huly QB-1284). One that must be: say so before the launch,
     *          `fcntl(native_handle(), F_SETFD, 0)`, or on Windows `SetHandleInformation(reinterpret_cast<HANDLE>(
     *          native_handle()), HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)`.
     */
    QB__DECL bool open(int af = AF_INET, int type = SOCK_STREAM, int protocol = 0);
    /**
     * @brief Closes and reopens the socket
     *
     * Closes the socket if it's open, then creates a new one.
     *
     * @param af Address family (AF_INET, AF_INET6)
     * @param type Socket type (SOCK_STREAM, SOCK_DGRAM)
     * @param protocol Protocol to use (typically 0)
     * @return true if socket was successfully reopened
     */
    QB__DECL bool reopen(int af = AF_INET, int type = SOCK_STREAM, int protocol = 0);
#ifdef _WIN32
    /// `open()`, and Windows asked for the functions the three calls below use.
    QB__DECL bool open_ex(int af = AF_INET, int type = SOCK_STREAM, int protocol = 0);

    /// Windows' `AcceptEx()`, on sockets opened by `open()` as by `open_ex()` (3.4, Huly QB-1357).
    /// @return what it answers; false too when Windows does not give the function, and the last error says why
    QB__DECL static bool accept_ex(SOCKET sockfd_listened, SOCKET sockfd_prepared, PVOID lpOutputBuffer, DWORD dwReceiveDataLength,
                                   DWORD dwLocalAddressLength, DWORD dwRemoteAddressLength, LPDWORD lpdwBytesReceived,
                                   LPOVERLAPPED lpOverlapped);

    /// Windows' `ConnectEx()`; its socket and its answer as `accept_ex()`'s.
    QB__DECL static bool connect_ex(SOCKET s, const struct sockaddr *name, int namelen, PVOID lpSendBuffer, DWORD dwSendDataLength,
                                    LPDWORD lpdwBytesSent, LPOVERLAPPED lpOverlapped);

    /// Windows' `GetAcceptExSockaddrs()`: the two addresses an `accept_ex()` wrote. Null and 0 before any `accept_ex()` or
    /// `open_ex()` of the process.
    QB__DECL static void translate_sockaddrs(PVOID lpOutputBuffer, DWORD dwReceiveDataLength, DWORD dwLocalAddressLength,
                                             DWORD dwRemoteAddressLength, sockaddr **LocalSockaddr, LPINT LocalSockaddrLength,
                                             sockaddr **RemoteSockaddr, LPINT RemoteSockaddrLength);
#endif

    /**
     * @brief Tests if the socket is open
     *
     * @return true if the socket is valid and open
     */
    bool
    is_open() const {
        return this->fd != invalid_socket;
    }

    /**
     * @brief Gets the native socket handle
     *
     * @return The platform-specific socket handle
     */
    socket_type
    native_handle() const {
        return this->fd;
    }

    /**
     * @brief Releases ownership of the socket handle
     *
     * After calling this, the socket won't be closed when this object
     * is destroyed.
     *
     * @return The socket handle
     */
    QB__DECL socket_type release_handle();

    /**
     * @brief Sets the socket to blocking or non-blocking mode
     *
     * Controls whether socket operations block until completion: one `ioctl(FIONBIO)` on POSIX (3.4, Huly QB-1284).
     *
     * @param nonblocking true for non-blocking, false for blocking
     * @return 0 on success, SOCKET_ERROR on failure
     */
    QB__DECL int set_nonblocking(bool nonblocking) const;
    /**
     * @brief Static version of set_nonblocking
     *
     * @param s Socket handle to modify
     * @param nonblocking true for non-blocking, false for blocking
     * @return 0 on success, SOCKET_ERROR on failure
     */
    QB__DECL static int set_nonblocking(socket_type s, bool nonblocking);

    /**
     * @brief Whether the socket is in non-blocking mode
     *
     * @returns: [1] yes. [0] no. [-1] the mode cannot be read: an invalid descriptor, and on Windows any `socket_type`
     * @pitfall: Winsock cannot report the mode, so on Windows only the member answers -- the mode its own calls set
     */
    QB__DECL int        test_nonblocking() const;
    QB__DECL static int test_nonblocking(socket_type s);

    /**
     * @brief Associates a local address with this socket
     *
     * @param addr four point address, if set "0.0.0.0" ipv4, "::" ipv6, the socket
     *will listen at any.
     * @param port @$$#s
     * @returns:
     *         If no error occurs, bind returns [0]. Otherwise, it returns SOCKET_ERROR
     */
    QB__DECL int bind(const char *addr, unsigned short port) const;
    QB__DECL int bind(const endpoint &) const;
    QB__DECL int bind_any(bool ipv6 = false) const;

    /**
     * @brief Places this socket in a state in which it is listening for an incoming
     *connection
     * @params:
     *        Ommit
     *
     * @returns:
     *         If no error occurs, bind returns [0]. Otherwise, it returns SOCKET_ERROR
     */
    QB__DECL int listen(int backlog = SOMAXCONN) const;

    /**
     * @brief Permits an incoming connection attempt on this socket
     * @returns:
     *        If no error occurs, accept returns a new socket on which
     *        the actual connection is made.
     *        Otherwise, a value of [invalid_socket] is returned
     */
    QB__DECL socket accept() const;

    /**
     * @brief Permits an incoming connection attempt on this socket
     * @params:
     * @returns:
     *        If no error occurs, return 0, and the new_sock will be the actual
     *connection is made.
     *        Otherwise, a EWOULDBLOCK,EAGAIN or other value is returned
     */
    QB__DECL int accept_n(socket_type &new_sock) const;

    /**
     * @brief Establishes a connection to a specified this socket
     * @params:
     *        addr: Usually is a IPV4 address
     *        port: Server Listenning Port
     *
     * @details The forms of an object ask the system the socket's own name once more when the connect is made, to refuse a
     *          TCP connection to itself (`refuse_self_connection()`). They do not know the socket's type, so one opened as
     *          something else than a stream pays that getsockname() too, once a connect() and never a datagram: the static
     *          forms, given its handle, ask nothing.
     * @returns:
     *         If no error occurs, returns [0].
     *         Otherwise, it returns SOCKET_ERROR
     */
    QB__DECL int        connect(const char *addr, u_short port);
    QB__DECL int        connect(const endpoint &ep);
    QB__DECL static int connect(socket_type s, const char *addr, u_short port);
    QB__DECL static int connect(socket_type s, const endpoint &ep);

    /**
     * @brief Establishes a connection with a non-blocking start and a bounded wait for completion.
     * @param wtimeout Maximum wait as a qb::duration.
     * A nonpositive duration allows one poll without waiting.
     *
     * @returns: [0].succeed, [-1].failed
     * @remark: Because on win32, there is no way to test whether the socket is
     *non-blocking,
     * so, after this function called, the socket will be always set to blocking mode.
     */
    QB__DECL int        connect_n(const char *addr, u_short port, const qb::duration &wtimeout);
    QB__DECL int        connect_n(const endpoint &ep, const qb::duration &wtimeout);
    QB__DECL static int connect_n(socket_type s, const endpoint &ep, const qb::duration &wtimeout);

    /**
     * @brief Establishes a connection to a specified this socket with nonblocking
     * @params:
     *
     * @returns: [0].succeed, [-1].failed
     * @remark: this function will return immediately, for tcp, you should detect
     *whether the
     * handshake complete by handle_write_ready.
     */
    QB__DECL int        connect_n(const endpoint &ep);
    QB__DECL static int connect_n(socket_type s, const endpoint &ep);

    /**
     * @brief Disconnect a connectionless socket (such as SOCK_DGRAM)
     *
     */
    QB__DECL int        disconnect() const;
    QB__DECL static int disconnect(socket_type s);

    /**
     * @brief nonblock send
     * @params: omit
     * @details The bound limits the waits, not the work: once it has passed, what there is room for is written, with no more
     *          wait. In 3.3.0 a thread that was held past it answered a short count with room to write (Huly QB-1284).
     *
     * @returns:
     *         `len` octets, or fewer when the call ended first. get_last_errno() then says why:
     *         ETIMEDOUT, the bound has passed, and the call may be made again for the rest;
     *         any other error, close the socket.
     * @remark: `flags` defaults to MSG_NOSIGNAL exactly like send()/sendto(), which
     *          this forwards to. Defaulting it to 0 instead OVERRODE send()'s own
     *          default on the way through, so a write to a peer that had closed
     *          raised SIGPIPE and killed the process -- measured on both Linux and
     *          macOS. A wrapper must never weaken the default of the primitive it
     *          forwards to. (On an SDK with no MSG_NOSIGNAL the fallback above makes
     *          it 0; the socket-level SO_NOSIGPIPE applied at descriptor acquisition
     *          is the backstop there.)
     */
    QB__DECL int        send_n(const void *buf, int len, const qb::duration &wtimeout, int flags = MSG_NOSIGNAL);
    QB__DECL static int send_n(socket_type s, const void *buf, int len, qb::duration wtimeout, int flags = MSG_NOSIGNAL);

    /**
     * @brief nonblock recv
     * @param wtimeout Maximum wait as a qb::duration.
     * The call can finish early if the peer closes the stream.
     * @details The bound limits the waits, not the work: once it has passed, what is there is read, with no more wait. In
     *          3.3.0 a thread that was held past it answered a short count with octets there to read (Huly QB-1284).
     * @returns:
     *         `len` octets, or fewer when the call ended first. get_last_errno() then says why:
     *         ETIMEDOUT, the bound has passed, and the call may be made again for the rest;
     *         0, the peer has ended its stream; any other error, close the socket.
     * @remark: `flags` defaults to MSG_NOSIGNAL to match recv()/recvfrom(), which this
     *          forwards to. See send_n() for why the default has to agree.
     */
    QB__DECL int        recv_n(void *buf, int len, const qb::duration &wtimeout, int flags = MSG_NOSIGNAL) const;
    QB__DECL static int recv_n(socket_type s, void *buf, int len, qb::duration wtimeout, int flags = MSG_NOSIGNAL);

    /**
     * @brief Sends data on this connected socket
     * @params: omit
     *
     * @returns:
     *         If no error occurs, send returns the total number of bytes sent,
     *         which can be less than the number requested to be sent in the len
     *parameter.
     *         Otherwise, a value of SOCKET_ERROR is returned.
     */
    QB__DECL int        send(const void *buf, int len, int flags = MSG_NOSIGNAL) const;
    QB__DECL static int send(socket_type fd, const void *buf, int len, int flags = MSG_NOSIGNAL);

    /**
     * @brief Receives data from this connected socket or a bound connectionless socket.
     * @params: omit
     *
     * @returns:
     *         If no error occurs, recv returns the number of bytes received and
     *         the buffer pointed to by the buf parameter will contain this data
     *received.
     *         If the connection has been gracefully closed, the return value is [0].
     */
    QB__DECL int        recv(void *buf, int len, int flags = MSG_NOSIGNAL) const;
    QB__DECL static int recv(socket_type s, void *buf, int len, int flags = MSG_NOSIGNAL);

    /**
     * @brief Sends data on this connected socket
     * @params: omit
     *
     * @returns:
     *         If no error occurs, send returns the total number of bytes sent,
     *         which can be less than the number requested to be sent in the len
     *parameter.
     *         Otherwise, a value of SOCKET_ERROR is returned.
     * @details An empty `to` (`len() == 0`) names no address: the datagram goes to a connected socket's peer, and an
     *          unconnected socket refuses it (EDESTADDRREQ or ENOTCONN; on Windows WSAENOTCONN, WSAEDESTADDRREQ or WSAEFAULT).
     *          One whose path was too long (`endpoint::path_too_long()`) is not empty: refused, never sent to the peer.
     */
    QB__DECL int sendto(const void *buf, int len, const endpoint &to, int flags = MSG_NOSIGNAL) const;

    /**
     * @brief Receives a datagram and stores the source address
     * @params: omit
     *
     * @returns:
     *         If no error occurs, recv returns the number of bytes received and
     *         the buffer pointed to by the buf parameter will contain this data
     *received.
     *         If the connection has been gracefully closed, the return value is [0].
     *         `peer` takes the sender's address and length when the call reports one -- a datagram, or a failure that
     *         names its sender (Windows' WSAEMSGSIZE) --; a failure that names none, a read that would block among them,
     *         leaves it as it was (Huly QB-1284), and so does Winsock's read of a connection-oriented socket, whose
     *         sender it never reports.
     *         A length the system reports past what an endpoint holds is cut to it only when the octet cut is the NUL
     *         the system appended -- Linux, for an AF_UNIX sender bound with the whole of sun_path: the path is whole.
     *         Any other sender no endpoint holds -- XNU reports an AF_UNIX path past sun_path -- is never delivered
     *         under an address that is not its own: its datagram is taken off the socket (unless the call only peeked),
     *         `peer` is emptied, and the call answers -1 with the system error ENAMETOOLONG (Huly QB-1284).
     */
    QB__DECL int recvfrom(void *buf, int len, endpoint &peer, int flags = MSG_NOSIGNAL) const;

    QB__DECL int        handle_write_ready(const qb::duration &wtimeout) const;
    QB__DECL static int handle_write_ready(socket_type s, const qb::duration &wtimeout);

    QB__DECL int        handle_read_ready(const qb::duration &wtimeout) const;
    QB__DECL static int handle_read_ready(socket_type s, const qb::duration &wtimeout);

    /**
     * @brief Get local address info
     * @params : None
     *
     * @returns: this socket's local address as getsockname() reports it, or an empty endpoint when the call fails.
     *           A length reported one NUL past what an endpoint holds (Linux, an AF_UNIX path of the whole sun_path) is
     *           cut to it, the path whole; any other address no endpoint holds (XNU: an AF_UNIX path past sun_path)
     *           answers an empty endpoint too, with the system error ENAMETOOLONG -- never an address cut to a prefix
     *           of the real one (Huly QB-1284).
     */
    QB__DECL endpoint        local_endpoint() const;
    QB__DECL static endpoint local_endpoint(socket_type);

    /**
     * @brief Get peer address info
     * @params : None
     *
     * @returns: the address of the peer this socket is connected to as getpeername() reports it, or an empty endpoint
     *           when the call fails. A length reported past what an endpoint holds is treated as by local_endpoint():
     *           cut when the octet cut is the system's NUL, an empty endpoint with ENAMETOOLONG otherwise (Huly
     *           QB-1284).
     *  @remark: if this a listening socket fd, will return "0.0.0.0:0"
     */
    QB__DECL endpoint        peer_endpoint() const;
    QB__DECL static endpoint peer_endpoint(socket_type);

    /**
     * @brief Return the peer IP, cached after a successful lookup and formatting.
     * @note The cache follows socket ownership and is cleared by close, release or a
     *       member connection attempt. Failed lookups and non-IP peers are not cached.
     *       After changing a peer through native_handle() or a static/raw socket helper,
     *       call invalidate_peer_ip() before reading it again. Access is confined to the
     *       owning thread, like the asynchronous session using this accessor.
     */
    [[nodiscard]] QB__DECL std::string peer_ip() const;

    /** @brief Forget a cached peer IP after an external native-handle mutation. */
    QB__DECL void invalidate_peer_ip() const noexcept;

    /**
     * @brief Configure TCP keepalive
     * @params : flag:     1.on, 0.off
     *           idle:     time(secs) to send keepalive when no data interaction
     *           interval: keepalive send interval(secs)
     *           probes:   count to try when no response
     *
     * @returns: [0].successfully
     *          [<0].one or more errors occured
     */
    QB__DECL int        set_keepalive(int flag = 1, int idle = 7200, int interval = 75, int probes = 10);
    QB__DECL static int set_keepalive(socket_type s, int flag, int idle, int interval, int probes);

    /**
     * @brief Set `SO_REUSEADDR`: on POSIX, bind a port whose previous connections linger in TIME_WAIT.
     * @note Since 3.3 it sets `SO_REUSEADDR` only. It set `SO_REUSEPORT` too, which lets ANOTHER socket bind the
     *       same port: that is `reuse_port()`, asked for by name (Huly QB-78). On Windows `SO_REUSEADDR` binds over
     *       a socket already bound -- a listener must not use it, and `pserve` does not. It is about a port: a Unix
     *       socket given it on Windows, or `exclusive_address()`, is refused by its bind() and connect() (WSAEOPNOTSUPP).
     */
    QB__DECL void reuse_address(bool reuse);

    /**
     * @brief Set `SO_REUSEPORT` (before `bind`): sockets that all set it may bind the same address and port.
     * @return false where the system has no such option (Windows), or when `setsockopt` refused it.
     * @details On Linux the kernel then balances incoming connections across the listening sockets -- one
     *          listener per core shards the accept with no hand-off. macOS and the BSDs allow the shared bind
     *          without balancing (FreeBSD's balancing variant is `SO_REUSEPORT_LB`).
     */
    QB__DECL bool reuse_port(bool reuse);

    QB__DECL void exclusive_address(bool exclusive);

    /**
     * @brief Sets the socket option
     * @params :
     *        level: The level at which the option is defined (for example, SOL_SOCKET).
     *      optname: The socket option for which the value is to be set (for example,
     *SO_BROADCAST).
     *               The optname parameter must be a socket option defined within the
     *specified level,
     *               or behavior is undefined.
     *       optval: The option value.
     * @examples:
     *       set_optval(SOL_SOCKET, SO_SNDBUF, 4096);
     *       set_optval(SOL_SOCKET, SO_RCVBUF, 4096);
     *
     * @remark: for more detail, please see:
     *       windows:
     *https://docs.microsoft.com/en-us/windows/win32/api/winsock/nf-winsock-setsockopt
     *       linux: https://linux.die.net/man/3/setsockopt
     *
     * @returns: If no error occurs, set_optval returns zero. Otherwise, a value of
     *SOCKET_ERROR is
     *       returned
     */
    template <typename _Ty>
    inline int
    set_optval(int level, int optname, const _Ty &optval) const {
        return set_optval(this->fd, level, optname, optval);
    }
    template <typename _Ty>
    inline static int
    set_optval(socket_type sockfd, int level, int optname, const _Ty &optval) {
        return set_optval(sockfd, level, optname, std::addressof(optval), static_cast<socklen_t>(sizeof(_Ty)));
    }

    int
    set_optval(int level, int optname, const void *optval, socklen_t optlen) {
        return set_optval(this->fd, level, optname, optval, optlen);
    }
    static int
    set_optval(socket_type sockfd, int level, int optname, const void *optval, socklen_t optlen) {
        return ::setsockopt(sockfd, level, optname, static_cast<const char *>(optval), optlen);
    }

    /**
     * @brief Retrieves a socket option
     * @params :
     *     level: The level at which the option is defined. Example: SOL_SOCKET.
     *   optname: The socket option for which the value is to be retrieved.
     *            Example: SO_ACCEPTCONN. The optname value must be a socket option
     *defined within the
     *            specified level, or behavior is undefined.
     *    optval: A variable to the buffer in which the value for the requested option
     *is to be
     *            returned.
     *
     * @returns: If no error occurs, get_optval returns zero. Otherwise, a value of
     *SOCKET_ERROR is returned
     */
    template <typename _Ty>
    inline _Ty
    get_optval(int level, int optname) const {
        _Ty optval = {};
        get_optval(this->fd, level, optname, optval);
        return optval;
    }
    template <typename _Ty>
    inline int
    get_optval(int level, int optname, _Ty &optval) const {
        return get_optval(this->fd, level, optname, optval);
    }
    template <typename _Ty>
    inline static int
    get_optval(socket_type sockfd, int level, int optname, _Ty &optval) {
        socklen_t optlen = static_cast<socklen_t>(sizeof(_Ty));
        return get_optval(sockfd, level, optname, std::addressof(optval), &optlen);
    }
    static int
    get_optval(socket_type sockfd, int level, int optname, void *optval, socklen_t *optlen) {
        return ::getsockopt(sockfd, level, optname, static_cast<char *>(optval), optlen);
    }

    /**
     * @brief control the socket
     * @params :
     *          see MSDN or man page
     * @returns: If no error occurs, ioctl returns zero. Otherwise, a value of
     *SOCKET_ERROR is
     *           returned
     *
     *
     *
     */
    template <typename _Ty>
    inline int
    ioctl(long cmd, const _Ty &value) const {
        return socket::ioctl(this->fd, cmd, value);
    }
    template <typename _Ty>
    inline static int
    ioctl(socket_type s, long cmd, const _Ty &value) {
        u_long argp = static_cast<u_long>(value);
        return ::QB_IOCTLSOCKET(s, cmd, &argp);
    }

    /**
     * @brief wrapper system select, hide signal EINTR
     * @params:
     *          s: the socket fd, it's different with system; past FD_SETSIZE on POSIX no fd_set holds it: refused,
     *             EINVAL -- handle_read_ready(), handle_write_ready() and the other timed calls take any descriptor
     *          see MSDN or man page
     * @returns: If no error occurs, returns >= 0. Otherwise, a value of -1 is
     *          returned
     */
    int
    select(fd_set *readfds, fd_set *writefds, fd_set *exceptfds, const qb::duration &wtimeout) const {
        return socket::select(this->fd, readfds, writefds, exceptfds, wtimeout);
    }
    QB__DECL static int select(socket_type s, fd_set *readfds, fd_set *writefds, fd_set *exceptfds, qb::duration wtimeout);

    /**
     * @brief Disables sends or receives on this socket
     * @params:
     *        how: [QB_SD_SEND] or [QB_SD_RECEIVE] or [QB_SD_BOTH]
     *        QB_SD_BOTH sends this side's FIN on macOS too once the peer's has arrived (3.4, Huly QB-1270).
     * @returns: [0] succeed, otherwise, a value of SOCKET_ERROR is returned.
     */
    QB__DECL int shutdown(int how = QB_SD_BOTH) const;

    /**
     * @brief close, a shutdown (`shut_how`) first -- on Linux every holder of a shared descriptor meets it; QB_SD_NONE: none
     * @params:
     *        shut_how: [QB_SD_SEND] or [QB_SD_RECEIVE] or [QB_SD_BOTH] or [QB_SD_NONE]
     *
     * @returns: [0] succeed, otherwise, a value of SOCKET_ERROR is returned.
     */
    QB__DECL void close(int shut_how = QB_SD_BOTH);

    /**
     * @brief Retrive tcp socket rtt in microseconds
     * @params:
     *        non
     *
     * @returns: [0] succeed, otherwise, a value of SOCKET_ERROR is returned.
     */
    QB__DECL unsigned int        tcp_rtt() const;
    QB__DECL static unsigned int tcp_rtt(socket_type s);

    QB__DECL operator socket_type() const;

public:
    /**
     * @brief Starts Windows' socket library, Winsock, unless it is started; nothing to do on another system
     *
     * A call of qb's that needs Winsock starts it, at any moment of the process: the constructor of a global object opens a
     * socket and resolves a name as main() does (3.4, Huly QB-1331). It is for a program that calls Winsock itself from
     * such a constructor; from main() on, qb-io has started it.
     *
     * @return 0, or the error of WSAStartup(), then the thread's last error too; the next call asks again (void in 3.3)
     */
    QB__DECL static int init_ws32_lib();

    QB__DECL static int  get_last_errno();
    QB__DECL static void set_last_errno(int error);

    QB__DECL static bool not_send_error(int error);
    QB__DECL static bool not_recv_error(int error);

    /**
     * @brief Whether a connect() that answered -1 with @p error is under way: its end comes with the socket's
     *        writability. Any other error is that connect's refusal, told as the system gave it (since 3.4).
     * @details EINPROGRESS, or EINTR, on POSIX; WSAEWOULDBLOCK on Windows. On POSIX a would-block is none of them: it is
     *          what Linux answers a non-blocking connect() to a Unix socket whose server's backlog is full. Nothing is
     *          under way then, and the socket, never connected, polls writable with an SO_ERROR of 0: waited for, it was
     *          handed over as connected (Huly QB-1284). `socket_no_error()` is for reads and writes.
     */
    static bool
    connect_in_progress(int error) noexcept {
#if defined(_WIN32)
        return error == WSAEWOULDBLOCK || error == WSAEINPROGRESS;
#else
        return error == EINPROGRESS || error == EINTR;
#endif
    }

    /**
     * @brief Whether the TCP socket @p s, just connected to port @p port, is connected to ITSELF; the connection is then
     *        undone, and the last error ECONNREFUSED: nobody listens there (since 3.4). When it is not, the last error stays
     *        what it was.
     * @details TCP lets a socket connect to the address it is bound to. A client that keeps trying a server of its own
     *          machine that is down, at a port the system also gives out as a local one, is one day given that port: the
     *          connect succeeded, the client read what it wrote, and the server could not bind its port again (Huly
     *          QB-1284). The connects of this class and of the TCP and TLS sockets ask it and answer -1. A program that
     *          completes a non-blocking connect itself, or connects through a static call, asks it once the connect is
     *          made. One system call when it is not.
     *
     *          macOS refuses such a connect itself over IPv4, EINVAL, and makes it over IPv6. There as elsewhere what the
     *          system refuses is told as it came, and the socket stays open and bound.
     *
     *          On Linux the connection is dissolved: the socket is unconnected, as after a refusal, whatever descriptors hold
     *          it. Elsewhere it ends when @p s is closed, by a reset, and with it the hold on the port; were the descriptor
     *          duplicated, when the last one is. Close it with `close(QB_SD_NONE)`: on Windows a shutdown first keeps the port
     *          for a moment. The connects of this class do.
     */
    QB__DECL static bool refuse_self_connection(socket_type s, unsigned short port);

    QB__DECL static const char *strerror(int error);
    QB__DECL static const char *gai_strerror(int error);

    /**
     * @brief Resolve all as ipv4 or ipv6 endpoints
     *
     * @param endpoints Vector to store resolved endpoints
     * @param hostname Hostname to resolve
     * @param port Port to resolve
     * @param socktype Socket type (SOCK_STREAM, SOCK_DGRAM)
     * @return Number of resolved endpoints
     */
    QB__DECL static int resolve(std::vector<endpoint> &endpoints, const char *hostname, unsigned short port = 0, int socktype = SOCK_STREAM);

    /**
     * @brief Resolve as ipv4 address only.
     *
     * @param endpoints Vector to store resolved endpoints
     * @param hostname Hostname to resolve
     * @param port Port to resolve
     * @param socktype Socket type (SOCK_STREAM, SOCK_DGRAM)
     * @return Number of resolved endpoints
     */
    QB__DECL static int resolve_v4(std::vector<endpoint> &endpoints, const char *hostname, unsigned short port = 0, int socktype = SOCK_STREAM);

    /**
     * @brief Resolve as ipv6 address only.
     *
     * @param endpoints Vector to store resolved endpoints
     * @param hostname Hostname to resolve
     * @param port Port to resolve
     * @param socktype Socket type (SOCK_STREAM, SOCK_DGRAM)
     * @return Number of resolved endpoints
     */
    QB__DECL static int resolve_v6(std::vector<endpoint> &endpoints, const char *hostname, unsigned short port = 0, int socktype = SOCK_STREAM);

    /**
     * @brief Resolve as ipv4 address only and convert to V4MAPPED format.
     *
     * @param endpoints Vector to store resolved endpoints
     * @param hostname Hostname to resolve
     * @param port Port to resolve
     * @param socktype Socket type (SOCK_STREAM, SOCK_DGRAM)
     * @return Number of resolved endpoints
     */
    QB__DECL static int resolve_v4to6(std::vector<endpoint> &endpoints, const char *hostname, unsigned short port = 0,
                                      int socktype = SOCK_STREAM);

    /**
     * @brief Force resolve all addres to ipv6 endpoints, IP4 with AI_V4MAPPED
     *
     * @param endpoints Vector to store resolved endpoints
     * @param hostname Hostname to resolve
     * @param port Port to resolve
     * @param socktype Socket type (SOCK_STREAM, SOCK_DGRAM)
     * @return Number of resolved endpoints
     */
    QB__DECL static int resolve_tov6(std::vector<endpoint> &endpoints, const char *hostname, unsigned short port = 0,
                                     int socktype = SOCK_STREAM);

    /**
     * @brief Resolve as ipv4 or ipv6 endpoints with callback
     *
     * @param callback Callback function to call for each resolved endpoint
     * @param hostname Hostname to resolve; an empty one is refused, EAI_NONAME, never looked up: macOS answers "" loopback
     * @param port Port to resolve
     * @param af Address family (AF_INET, AF_INET6)
     * @param flags Flags for getaddrinfo
     * @param socktype Socket type (SOCK_STREAM, SOCK_DGRAM)
     * @return getaddrinfo()'s answer: 0, or an EAI_* code (EAI_NONAME for an empty name) -- not a count (3.4); on Windows
     *         init_ws32_lib()'s error when Winsock does not start
     */
    template <typename _Fty>
    inline static int
    resolve_i(const _Fty &callback, const char *hostname, unsigned short port = 0, int af = 0, int flags = 0, int socktype = SOCK_STREAM) {
        addrinfo hint;
        memset(&hint, 0x0, sizeof(hint));
        hint.ai_flags    = flags;
        hint.ai_family   = af;
        hint.ai_socktype = socktype;

        addrinfo   *answerlist             = nullptr;
        char        buffer[sizeof "65535"] = {'\0'};
        const char *service                = nullptr;
        if (port > 0) {
            snprintf(buffer, QB_MAX_CHAR_USHORT, "%u", port);
            service = buffer;
        }
#if defined(_WIN32)
        if (const int refused = socket::init_ws32_lib(); refused != 0) // it resolves nothing before its start (Huly QB-1331)
            return refused;
#endif
        int error = hostname && !*hostname ? EAI_NONAME : getaddrinfo(hostname, service, &hint, &answerlist); // 3.4, QB-1284
        if (nullptr == answerlist)
            return error;

        // The list is owned across the callback (Huly QB-324): a callback that throws
        // -- resolve_endpoints() allocates in it -- unwinds through this and must not
        // leak it.
        struct answer_list_owner {
            addrinfo *list;
            ~answer_list_owner() {
                // The callback (e.g. a non-blocking connect) leaves the meaningful error in
                // the per-thread socket error slot. On Windows freeaddrinfo() resets
                // WSAGetLastError() to 0, which would hide a legitimate WSAEWOULDBLOCK /
                // WSAEINPROGRESS from the caller; preserve it across the call so
                // get_last_errno() stays reliable right after a resolve+connect.
                const int last_error = socket::get_last_errno();
                freeaddrinfo(list);
                socket::set_last_errno(last_error);
            }
        } const owner{answerlist};

        for (auto ai = answerlist; ai != nullptr; ai = ai->ai_next) {
            if (ai->ai_family == AF_INET6 || ai->ai_family == AF_INET) {
                if (callback(endpoint(ai)))
                    break;
            }
        }

        return error;
    }

    /**
     * @brief Gets supported IP protocol versions
     *
     * Determines which IP protocol versions (IPv4, IPv6, or both) are
     * supported on the local machine.
     *
     * @return Bitfield of supported protocol versions
     */
    QB__DECL static int getipsv();

    /**
     * @brief Traverses all local network interfaces
     *
     * Calls the provided handler for each local address found.
     *
     * @param handler Function to call for each endpoint found
     */
    QB__DECL static void traverse_local_address(std::function<bool(const ip::endpoint &)> handler);

protected:
    // The exported send() and a TCP write share this leaf. A call through the exported symbol can cost
    // a second frame even when its definition is visible in the same translation unit.
    int
    send_native(const void *data, int length, int flags) const {
        return static_cast<int>(::send(fd, static_cast<const char *>(data), length, flags));
    }

    QB__DECL static void reregister_descriptor(socket_type s, fd_set *fds);

    /// accept_n(), the connection handed over in `accepted`, which holds none. Its descriptor has the SIGPIPE guard from
    /// there: the constructor that takes a descriptor would ask macOS for it again.
    int
    accept_into(socket &accepted) const {
        return accept_n(accepted.fd);
    }

private:
    socket_type fd;
#if defined(_WIN32)
    // Winsock has no FIONBIO getter: there is no portable way to *query* whether
    // a socket is in non-blocking mode. Probing it (e.g. a zero-length recv) is
    // unreliable on datagram sockets — it blocks when the socket is empty and
    // silently consumes a pending datagram otherwise. We therefore track the mode
    // ourselves: it is set to the OS default (blocking) at creation and updated by
    // set_nonblocking(). Mutable because set_nonblocking()/test_nonblocking() are const.
    mutable int _nonblocking = 0;
#endif
    struct peer_ip_cache;
    mutable std::unique_ptr<peer_ip_cache> _peer_ip;
}; // namespace inet

} // namespace inet
#if !QB__HAS_NS_INLINE
using namespace qb::io::inet;
#endif
} // namespace qb::io

namespace qb::detail {
/// The address of the Unix socket at `path`. False for a name the system cannot take, the last error saying so: EINVAL,
/// WSAEINVAL on Windows. A path too long makes an endpoint that says it (`path_too_long()`).
QB__DECL bool unix_address(const std::filesystem::path &path, qb::io::endpoint &at) noexcept;
/// -1, the last error ENOMEM (`qb::io::socket_error_no_memory`): what a socket's call answers when there is no memory for
/// the name it copies or for the addresses it resolves.
QB__DECL int no_memory_for_a_name() noexcept;
} // namespace qb::detail

namespace std { // VS2013 the operator must be at namespace std
inline bool
operator<(const qb::io::inet::ip::endpoint &lhs,
          const qb::io::inet::ip::endpoint &rhs) { // apply operator < to operands
    // Strict weak ordering over the meaningful bytes. The previous IPv4 path
    // compared `addr + port` as a sum, which collides (e.g. {addr+1, port}
    // vs {addr, port+256}) and made distinct endpoints compare "equal" via
    // the derived operator== — breaking any ordered container keyed on
    // endpoint. The non-INET path compared sizeof(*this) bytes including
    // storage past len(), which is unstable.
    if (lhs.af() != rhs.af())
        return lhs.af() < rhs.af();
    if (lhs.af() == AF_INET) {
        const auto la = lhs.in4_.sin_addr.s_addr;
        const auto ra = rhs.in4_.sin_addr.s_addr;
        if (la != ra)
            return la < ra;
        return lhs.in4_.sin_port < rhs.in4_.sin_port;
    }
    const auto   ll = static_cast<size_t>(lhs.len());
    const auto   rl = static_cast<size_t>(rhs.len());
    const size_t n  = ll < rl ? ll : rl;
    const int    c  = ::memcmp(&lhs, &rhs, n);
    if (c != 0)
        return c < 0;
    return ll < rl;
}
inline bool
operator==(const qb::io::inet::ip::endpoint &lhs,
           const qb::io::inet::ip::endpoint &rhs) { // apply operator == to operands
    return !(lhs < rhs) && !(rhs < lhs);
}
} // namespace std

#if defined(_MSC_VER)
#pragma warning(pop)
#endif

// Header-only mode pulls this header's own implementation in, the mirror image of
// sys__socket.cpp's `#if !defined(QB_HEADER_ONLY) #include <qb/io/system/sys__socket.h>`.
// The path was "qb/socket.cpp" from the day it was written (09b1d3c2) and resolved to
// nothing: the implementation has always been the sibling sys__socket.cpp, first at
// source/io/src/system/, since 28c52f14 at src/qb/io/system/. -DQB_HEADER_ONLY therefore
// failed with `'qb/socket.cpp' file not found` on every platform. Note this needs qb's
// SOURCE tree on the include path -- install(FILES_MATCHING) ships only *.h/*.hpp/*.tpp/
// *.inl, so .cpp files are absent from an installed prefix and header-only mode is a
// source-tree-only build mode.
#if defined(QB_HEADER_ONLY)
#include <qb/io/system/sys__socket.cpp> // lgtm [cpp/include-non-header]
#endif

namespace qb::io {
enum SocketStatus {
    Error = -1,      /**< General socket error */
    Done,            /**< Operation completed successfully */
    CertificateError /**< SSL/TLS certificate verification failed (possible MITM attack) */
};
constexpr static const int FD_INVALID = -1;

/**
 * @brief Checks if the error of a read or a write is non-fatal
 *
 * A connect()'s is asked of `socket::connect_in_progress()`: a would-block ends one on POSIX.
 *
 * @param error Error code to check
 * @return true if the error is non-fatal
 */
inline bool
socket_no_error(int error) {
    return error == EWOULDBLOCK || error == EAGAIN || error == EINTR || error == EINPROGRESS;
}
} // namespace qb::io

#endif
