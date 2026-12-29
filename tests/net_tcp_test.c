/* net_tcp_test [a.b.c.d:port]: runtime/net_tcp.h alone. On this computer: a port that answers, one that refuses, an address that does not
 * answer (192.0.2.1, kept for documents: nobody's), sending to a side that has closed, a descriptor above FD_SETSIZE. With an address:
 * that one over the network too. Compiled and run by tests/net_tcp_test.py. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
static double now(void) { return (double)GetTickCount64(); }
#define NAP(ms) Sleep(ms)
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <time.h>
typedef int SOCKET;
#define INVALID_SOCKET (-1)
#define closesocket close
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000.0 + t.tv_nsec / 1e6; }
#define NAP(ms) usleep((ms) * 1000)
#endif
#include "../runtime/net_tcp.h"
static int bad;
static void say(int ok, const char *what, int e, double ms) { printf("%s: %s (error %d, %.0f ms)\n", ok ? "ok" : "NOT OK", what, e, ms); fflush(stdout); bad += !ok; }
static struct sockaddr_in at(const char *ip, int port) { struct sockaddr_in a; memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_port = htons((unsigned short)port); inet_pton(AF_INET, ip, &a.sin_addr); return a; }
static SOCKET tcp(void) { return socket(AF_INET, SOCK_STREAM, IPPROTO_TCP); }
/* connected, and the socket waits again: a recv with nothing there comes back after its 300 ms, not at once */
static int waits(SOCKET s) {
    char c; double t = now();
#ifdef _WIN32
    DWORD to = 300;
#else
    struct timeval to = {0, 300000};
#endif
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&to, sizeof to);
    recv(s, &c, 1, 0); return now() - t > 200;
}
int main(int argc, char **argv) {
#ifdef _WIN32
    WSADATA w; WSAStartup(MAKEWORD(2, 2), &w);
#endif
    struct sockaddr_in a = at("127.0.0.1", 0), p; socklen_t n = sizeof a; SOCKET l = tcp(), s, c; double t; int e;
    bind(l, (struct sockaddr *)&a, sizeof a); listen(l, 5); getsockname(l, (struct sockaddr *)&a, &n);
    s = tcp(); t = now(); e = net_tcp_connect(s, &a, 5000); t = now() - t; say(e == 0 && t < 1000, "a port that answers", e, t);
    c = accept(l, NULL, NULL); say(waits(s), "the socket waits on its calls afterwards", 0, 0);
    say(net_tcp_send(s, "hello", 5) == 5, "sending", 0, 0);
    { struct linger g = {1, 0}; setsockopt(c, SOL_SOCKET, SO_LINGER, (const char *)&g, sizeof g); } closesocket(c); NAP(200);      /* (closed at once, with a reset) */
    { long k = 0; for (int i = 0; i < 20 && k >= 0; i++) { k = net_tcp_send(s, "hello", 5); NAP(10); } say(k == -1, "sending to a side that has closed: -1, and this program is still here", 0, 0); }
    closesocket(s);
#ifndef _WIN32
    { struct rlimit r; getrlimit(RLIMIT_NOFILE, &r); if (r.rlim_cur < 1400) { r.rlim_cur = r.rlim_max == RLIM_INFINITY || r.rlim_max > 1400 ? 1400 : r.rlim_max; setrlimit(RLIMIT_NOFILE, &r); }
      s = tcp(); int h = fcntl(s, F_DUPFD, 1200); closesocket(s);
      if (h < 0) say(0, "a descriptor above 1024 could not be made: not tried", errno, 0);
      else { t = now(); e = net_tcp_connect(h, &a, 5000); t = now() - t; say(e == 0 && t < 1000, "a port that answers, descriptor above 1024", e, t); closesocket(h); } }
#endif
    closesocket(l); NAP(50);
    s = tcp(); t = now(); e = net_tcp_connect(s, &a, 5000); t = now() - t; say(e != 0 && t < 4900, "a port that refuses", e, t); closesocket(s);
    p = at("192.0.2.1", 60000); s = tcp(); t = now(); e = net_tcp_connect(s, &p, 1500); t = now() - t;
    if (e && t < 1400) printf("not tried: an address that does not answer (this network says at once that it is not there: error %d, %.0f ms)\n", e, t);
    else say(e != 0 && t < 2200, "an address that does not answer, limit 1500 ms", e, t);
    closesocket(s);
    if (argc > 1) {
        char ip[64]; int port = 0; if (sscanf(argv[1], "%63[0-9.]:%d", ip, &port) != 2) { printf("a.b.c.d:port\n"); return 2; }
        p = at(ip, port); s = tcp(); t = now(); e = net_tcp_connect(s, &p, 5000); t = now() - t; say(e == 0, "the server over the network", e, t); closesocket(s);
    }
    printf("RESULT %s\n", bad ? "NOT OK" : "OK"); return bad != 0;
}
