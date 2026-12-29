/* net_tcp.h: a host TCP connection with a time limit, and sending on it, the same on Windows, macOS and Linux (nnonline.c: the
 * game server of Online Ranked; net_upnp.c: the router). After winsock2.h (Windows' own or plat/winsock2.h).
 * On macOS and Linux a connect() that does not wait says EINPROGRESS (not EWOULDBLOCK, as Winsock); select() needs the highest
 * descriptor + 1 and breaks above FD_SETSIZE, so poll() here; and sending to a side that has closed would end the whole process
 * (SIGPIPE). Tried alone by tests/net_tcp_test.c. */
#ifndef NET_TCP_H
#define NET_TCP_H
#ifndef _WIN32
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <time.h>
#include <sys/socket.h>
#endif

/* 0 = connected (the socket waits again on its calls, as before), else the system's error; WSAETIMEDOUT / ETIMEDOUT = no answer in ms */
static inline int net_tcp_connect(SOCKET s, const struct sockaddr_in *to, int ms) {
#ifdef _WIN32
    u_long nb = 1; ioctlsocket(s, FIONBIO, &nb);
    int e = connect(s, (const struct sockaddr *)to, sizeof *to) == 0 ? 0 : WSAGetLastError();
    if (e == WSAEWOULDBLOCK) {
        fd_set w, x; FD_ZERO(&w); FD_ZERO(&x); FD_SET(s, &w); FD_SET(s, &x);
        struct timeval tv = { ms / 1000, (ms % 1000) * 1000 };
        int k = select(0, NULL, &w, &x, &tv), n = sizeof e;
        if (k == 0) e = WSAETIMEDOUT;
        else if (k < 0 || getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&e, &n)) e = WSAGetLastError();
        else if (!e && !FD_ISSET(s, &w)) e = WSAECONNREFUSED;
    }
    nb = 0; ioctlsocket(s, FIONBIO, &nb);
    return e;
#else
    struct timespec a, b;
    int fl = fcntl(s, F_GETFL, 0), e, left = ms;
#ifdef SO_NOSIGPIPE                                     /* macOS: once for the socket; Linux: MSG_NOSIGNAL at every send */
    { int one = 1; setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one); }
#endif
    if (fl < 0 || fcntl(s, F_SETFL, fl | O_NONBLOCK) < 0) return errno;
    e = connect(s, (const struct sockaddr *)to, sizeof *to) == 0 ? 0 : errno;
    if (e == EINPROGRESS || e == EINTR || e == EWOULDBLOCK) {       /* (EINTR: it goes on by itself too) */
        clock_gettime(CLOCK_MONOTONIC, &a);
        for (;;) {
            struct pollfd p = { s, POLLOUT, 0 };
            int k = poll(&p, 1, left);
            if (k > 0) { socklen_t n = sizeof e; if (getsockopt(s, SOL_SOCKET, SO_ERROR, &e, &n)) e = errno; break; }
            if (k < 0 && errno != EINTR) { e = errno; break; }
            clock_gettime(CLOCK_MONOTONIC, &b);
            left = ms - (int)((b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000);
            if (k == 0 || left <= 0) { e = ETIMEDOUT; break; }
        }
    }
    if (fcntl(s, F_SETFL, fl) < 0 && !e) e = errno;
    return e;
#endif
}
/* all of it, or -1 (the other side has closed) */
static inline long net_tcp_send(SOCKET s, const void *data, unsigned len) {
    const char *p = (const char *)data; unsigned left = len;
#if !defined(_WIN32) && !defined(SO_NOSIGPIPE)
    const int flags = MSG_NOSIGNAL;
#else
    const int flags = 0;
#endif
    while (left) {
        int n = (int)send(s, p, (int)left, flags);
#ifndef _WIN32
        if (n < 0 && errno == EINTR) continue;
#endif
        if (n <= 0) return -1;
        p += n; left -= (unsigned)n;
    }
    return (long)len;
}
#endif
