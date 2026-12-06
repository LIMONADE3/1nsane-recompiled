/* netsock.c: UDP sockets for the network play (dplay.c), on Linux (BSD sockets) and Windows
   (Winsock 2). See netsock.h. */
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include "netsock.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
#define BAD_SOCK INVALID_SOCKET
#define closesock closesocket
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int sock_t;
#define BAD_SOCK (-1)
#define closesock close
#endif

/* the sockets by a small number of ours (a Windows SOCKET doesn't fit an int everywhere) */
#define MAX_SOCKS 32
static sock_t socks[MAX_SOCKS];
static int used[MAX_SOCKS];
static pthread_mutex_t slots = PTHREAD_MUTEX_INITIALIZER;   /* (ns_wait reads them on another thread) */

int ns_init(void)
{
#ifdef _WIN32
    static int done;
    if (!done) {
        WSADATA w;
        if (WSAStartup(MAKEWORD(2, 2), &w) != 0)
            return -1;
        done = 1;
    }
#endif
    return 0;
}

int ns_udp_open(uint16_t port)
{
    if (ns_init() != 0)
        return -1;
    sock_t s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == BAD_SOCK)
        return -1;
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char *)&on, sizeof on);
#ifdef _WIN32
    /* a datagram sent to a peer that has gone makes Windows fail the next receive (WSAECONNRESET);
       turned off, a gone peer is only silent, as on Linux */
    {
        DWORD off = 0, ret = 0;
        WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12), &off, sizeof off, NULL, 0, &ret, NULL, NULL);
    }
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
#endif
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(port);
    if (bind(s, (struct sockaddr *)&a, sizeof a) != 0) {
        closesock(s);
        return -1;
    }
    pthread_mutex_lock(&slots);
    int slot = -1;
    for (int i = 0; i < MAX_SOCKS && slot < 0; i++)
        if (!used[i])
            slot = i, socks[i] = s, used[i] = 1;
    pthread_mutex_unlock(&slots);
    if (slot < 0)
        closesock(s);
    return slot;
}

void ns_close(int s)
{
    pthread_mutex_lock(&slots);
    if (s >= 0 && s < MAX_SOCKS && used[s]) {
        closesock(socks[s]);
        used[s] = 0;
    }
    pthread_mutex_unlock(&slots);
}

/* the system's socket in slot s, or BAD_SOCK */
static sock_t sock_of(int s)
{
    pthread_mutex_lock(&slots);
    sock_t r = s >= 0 && s < MAX_SOCKS && used[s] ? socks[s] : BAD_SOCK;
    pthread_mutex_unlock(&slots);
    return r;
}

int ns_sendto(int s, uint32_t ip, uint16_t port, const void *data, int len)
{
    sock_t k = sock_of(s);
    if (k == BAD_SOCK)
        return -1;
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(ip);
    a.sin_port = htons(port);
    int r = (int)sendto(k, (const char *)data, len, 0, (struct sockaddr *)&a, sizeof a);
    return r < 0 ? -1 : r;
}

int ns_wait(const int *ss, int n, int timeout_ms, int *ready)
{
    int any = 0;
    sock_t sys[MAX_SOCKS];
    if (n > MAX_SOCKS)
        n = MAX_SOCKS;
    for (int i = 0; i < n; i++) {
        ready[i] = 0;
        sys[i] = sock_of(ss[i]);
        any |= sys[i] != BAD_SOCK;
    }
    if (!any) {
#ifdef _WIN32
        Sleep((DWORD)timeout_ms);
#else
        usleep((useconds_t)timeout_ms * 1000);
#endif
        return 0;
    }
#ifdef _WIN32
    fd_set rd;
    FD_ZERO(&rd);
    for (int i = 0; i < n; i++)
        if (sys[i] != BAD_SOCK)
            FD_SET(sys[i], &rd);
    struct timeval tv = {timeout_ms / 1000, (timeout_ms % 1000) * 1000};
    int r = select(0, &rd, NULL, NULL, &tv);
    if (r <= 0)
        return r < 0 ? -1 : 0;
    int k = 0;
    for (int i = 0; i < n; i++)
        if (sys[i] != BAD_SOCK && FD_ISSET(sys[i], &rd))
            ready[i] = 1, k++;
    return k;
#else
    struct pollfd p[MAX_SOCKS];
    int map[MAX_SOCKS], m = 0;
    for (int i = 0; i < n && m < MAX_SOCKS; i++)
        if (sys[i] != BAD_SOCK) {
            p[m].fd = sys[i];
            p[m].events = POLLIN;
            p[m].revents = 0;
            map[m++] = i;
        }
    int r = poll(p, (nfds_t)m, timeout_ms);
    if (r <= 0)
        return r < 0 && errno != EINTR ? -1 : 0;
    int k = 0;
    for (int j = 0; j < m; j++)
        if (p[j].revents & (POLLIN | POLLERR))
            ready[map[j]] = 1, k++;
    return k;
#endif
}

int ns_recvfrom(int s, void *buf, int cap, uint32_t *ip, uint16_t *port)
{
    sock_t k = sock_of(s);
    if (k == BAD_SOCK)
        return -1;
    struct sockaddr_in a;
#ifdef _WIN32
    int al = sizeof a;
#else
    socklen_t al = sizeof a;
#endif
    int r = (int)recvfrom(k, (char *)buf, cap, 0, (struct sockaddr *)&a, &al);
    if (r < 0) {
#ifdef _WIN32
        int e = WSAGetLastError();
        return e == WSAEWOULDBLOCK || e == WSAECONNRESET || e == WSAEMSGSIZE ? 0 : -1;
#else
        return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR || errno == ECONNREFUSED ? 0 : -1;
#endif
    }
    if (ip) *ip = ntohl(a.sin_addr.s_addr);
    if (port) *port = ntohs(a.sin_port);
    return r;
}

int ns_resolve(const char *host, uint32_t *ip)
{
    if (!host || !*host || ns_init() != 0)
        return -1;
    struct in_addr in;
    if (inet_pton(AF_INET, host, &in) == 1) {
        *ip = ntohl(in.s_addr);
        return 0;
    }
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res)
        return -1;
    *ip = ntohl(((struct sockaddr_in *)res->ai_addr)->sin_addr.s_addr);
    freeaddrinfo(res);
    return 0;
}

/* the address the system would send from to the internet (a UDP "connect" sends nothing) */
uint32_t ns_local_ip(void)
{
    if (ns_init() != 0)
        return 0;
    sock_t s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == BAD_SOCK)
        return 0;
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(0x08080808u);
    a.sin_port = htons(53);
    uint32_t ip = 0;
    if (connect(s, (struct sockaddr *)&a, sizeof a) == 0) {
        struct sockaddr_in me;
#ifdef _WIN32
        int ml = sizeof me;
#else
        socklen_t ml = sizeof me;
#endif
        if (getsockname(s, (struct sockaddr *)&me, &ml) == 0)
            ip = ntohl(me.sin_addr.s_addr);
    }
    closesock(s);
    return ip;
}

void ns_ip_str(uint32_t ip, char *out, int cap)
{
    snprintf(out, (size_t)cap, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
}
