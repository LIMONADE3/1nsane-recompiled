/* netsock.h: the few UDP socket calls the network play (dplay.c) needs, the same on Linux and
   Windows. Kept apart from runtime.h so the system's socket headers (winsock2.h on Windows)
   never meet the runtime's own names. Addresses are IPv4, in host byte order. */
#pragma once
#include <stdint.h>

int ns_init(void);                                   /* 0 on success (WSAStartup on Windows) */
int ns_udp_open(uint16_t port);                      /* bound to port (0: any), broadcast allowed; -1 on failure */
void ns_close(int s);
int ns_sendto(int s, uint32_t ip, uint16_t port, const void *data, int len);   /* bytes sent or -1 */
/* waits up to timeout_ms for any of the n sockets to have a datagram; ready[i] set for each
   that does. Returns how many are ready, 0 on timeout, -1 on error. */
int ns_wait(const int *socks, int n, int timeout_ms, int *ready);
/* one datagram, without waiting: its length, 0 if none waits, -1 on error */
int ns_recvfrom(int s, void *buf, int cap, uint32_t *ip, uint16_t *port);
int ns_resolve(const char *host, uint32_t *ip);      /* a name or dotted address; 0 on success */
uint32_t ns_local_ip(void);                          /* this computer's address on its network (0 if unknown) */
void ns_ip_str(uint32_t ip, char *out, int cap);     /* "192.168.1.20" */
