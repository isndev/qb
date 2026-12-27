// What a non-blocking socket of this host takes while its peer reads nothing: raw Winsock, no qb.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <cstdio>
#include <vector>
#pragma comment(lib, "ws2_32")
static long long held(SOCKET s) { u_long n = 0; ioctlsocket(s, FIONREAD, &n); return n; }
static int opt(SOCKET s, int o) { int v = -1; int l = sizeof v; getsockopt(s, SOL_SOCKET, o, (char *)&v, &l); return v; }
static bool writable(SOCKET s, int ms) { WSAPOLLFD p{s, POLLWRNORM, 0}; return WSAPoll(&p, 1, ms) == 1 && (p.revents & POLLWRNORM); }
int main() {
    WSADATA d; WSAStartup(0x202, &d);
    for (int asked : {0, 4096, 65536}) for (int chunk : {65536, 262144}) {
        SOCKET l = socket(AF_INET, SOCK_STREAM, 0); sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (asked) setsockopt(l, SOL_SOCKET, SO_RCVBUF, (char *)&asked, sizeof asked);
        bind(l, (sockaddr *)&a, sizeof a); int n = sizeof a; getsockname(l, (sockaddr *)&a, &n); listen(l, 5);
        SOCKET c = socket(AF_INET, SOCK_STREAM, 0); connect(c, (sockaddr *)&a, sizeof a); SOCKET p = accept(l, nullptr, nullptr);
        u_long on = 1; ioctlsocket(c, FIONBIO, &on);
        std::vector<char> b(chunk, 'x'); long long taken = 0;
        std::printf("receive buffer asked %d, chunk %d: SO_SNDBUF %d, peer's SO_RCVBUF %d\n", asked, chunk, opt(c, SO_SNDBUF), opt(p, SO_RCVBUF));
        for (int round = 0; round < 4; ++round) {
            int sends = 0, err = 0;
            for (;;) { int r = send(c, b.data(), chunk, 0); if (r <= 0) { err = WSAGetLastError(); break; } taken += r; if (++sends > 1000) break; }
            const bool now = writable(c, 0); Sleep(50); const long long got = held(p); const bool later = writable(c, 50);
            std::printf("  round %d: %d sends, error %d, taken %lld, the peer holds %lld, writable at once %d, later %d\n", round, sends, err, taken, got, now, later);
        }
        closesocket(c); closesocket(p); closesocket(l);
    }
}
