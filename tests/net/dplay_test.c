/* tests/net/dplay_test.c: runtime/dplay.c's DirectPlay played through on this computer, without
   the game: a host and two clients in one process over UDP on 127.0.0.1, the way 1NSANE calls it
   (the lobby's ConnectEx to host and to join by address, EnumSessions and Open to join from the
   list), with a share of the datagrams thrown away to try the guaranteed delivery.

   The runtime's pieces dplay.c uses are stood in for here: program memory is a block mapped low
   (the runtime's guest addresses are host addresses under 4 GB), COM objects and callbacks are
   tables, SetEvent counts. Built and run by tests/net/run.sh. */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include "runtime.h"

/* ------------------------------------------------------------------ the runtime, stood in for */
unsigned log_mask = LOG_ALWAYS;
int deterministic;
unsigned long api_calls;
int api_trace_on;
void api_trace(CPU *c, int nargs) { (void)c; (void)nargs; }
void **com_hosts[1024];
uint32_t com_nhosts;
static int quiet;

void logmsg(unsigned cat, const char *fmt, ...)
{
    (void)cat;
    if (quiet)
        return;
    va_list ap;
    va_start(ap, fmt);
    printf("    | ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

uint64_t mono_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

static uint8_t *arena;
static uint32_t arena_used;
static pthread_mutex_t alock = PTHREAD_MUTEX_INITIALIZER;
uint32_t galloc(uint32_t size)
{
    pthread_mutex_lock(&alock);
    uint32_t a = (uint32_t)(uintptr_t)arena + arena_used;
    arena_used += (size + 15) & ~15u;
    pthread_mutex_unlock(&alock);
    memset(gptr(a), 0, size);
    return a;
}
void gstrncpy(uint32_t dst, const char *src, uint32_t n)
{
    if (!n) return;
    strncpy(gptr(dst), src, n - 1);
    gptr(dst)[n - 1] = 0;
}

/* thunks: a vtable entry is an index into this table */
static void (*thunks[256])(CPU *);
static int nthunks;
void com_class_init(ComClass *cls, const char *iface, int n, void (*const *methods)(CPU *), const char *const *names)
{
    (void)names;
    cls->iface = iface;
    cls->nmethods = n;
    cls->vtbl = galloc(4 * (uint32_t)n);
    for (int i = 0; i < n; i++) {
        thunks[nthunks] = methods[i];
        W32(cls->vtbl + 4 * (uint32_t)i, (uint32_t)nthunks++);
    }
}
uint32_t com_new(ComClass *cls, void *host)
{
    uint32_t id = com_nhosts++;
    if (!com_hosts[0])
        com_hosts[0] = calloc(COM_HOST_CHUNK, sizeof(void *));
    com_hosts[0][id] = host;
    uint32_t o = galloc(16);
    W32(o, cls->vtbl);
    W32(o + 4, COM_MAGIC);
    W32(o + 8, id);
    return o;
}
void com_host_bad(uint32_t obj) { fprintf(stderr, "bad COM object %08x\n", obj); abort(); }

/* events: counted */
static int events[64];
void w_KERNEL32_SetEvent(CPU *c)
{
    uint32_t h = R32(c->esp + 4);
    if (h < 64)
        __atomic_add_fetch(&events[h], 1, __ATOMIC_SEQ_CST);
    c->eax = 1;
}

/* callbacks: a "program address" is an index into this table */
typedef uint32_t (*Callback)(const uint32_t *args);
static Callback callbacks[16];
static int ncallbacks;
static uint32_t cb_addr(Callback f) { callbacks[ncallbacks] = f; return 0x1000u + (uint32_t)ncallbacks++; }
uint32_t guest_call(CPU *c, uint32_t fn, int nargs, ...)
{
    (void)c;
    uint32_t a[16];
    va_list ap;
    va_start(ap, nargs);
    for (int i = 0; i < nargs; i++)
        a[i] = va_arg(ap, uint32_t);
    va_end(ap);
    return callbacks[fn - 0x1000u](a);
}

/* ------------------------------------------------------------------ calling the objects as the game does */
uint32_t port_cocreate(uint32_t clsid, uint32_t iid, uint32_t ppv);

static uint32_t call(uint32_t obj, int method, int nargs, ...)
{
    static __thread uint32_t stack;
    if (!stack)
        stack = galloc(256);
    CPU c;
    memset(&c, 0, sizeof c);
    c.esp = stack;
    W32(stack, 0xdeadbeef);
    W32(stack + 4, obj);
    va_list ap;
    va_start(ap, nargs);
    for (int i = 0; i < nargs; i++)
        W32(stack + 8 + 4 * (uint32_t)i, va_arg(ap, uint32_t));
    va_end(ap);
    uint32_t idx = R32(R32(obj) + 4 * (uint32_t)method);
    thunks[idx](&c);
    if (c.esp != stack + 8 + 4 * (uint32_t)nargs) {
        fprintf(stderr, "method %d popped %u bytes, not %d\n", method, c.esp - stack - 4, 4 * (nargs + 1));
        exit(1);
    }
    return c.eax;
}

enum { QI, ADDREF, RELEASE, CLOSE = 4, CREATEPLAYER = 6, DESTROYPLAYER = 9, ENUMSESSIONS = 13,
       GETCAPS = 14, GETPLAYERADDRESS = 18, GETSESSIONDESC = 22, OPEN = 24, RECEIVE = 25, SEND = 26,
       SETSESSIONDESC = 31, ENUMCONNECTIONS = 35, INITIALIZECONNECTION = 38, SENDEX = 49,
       GETMESSAGEQUEUE = 50 };
enum { L_SETCONNECTIONSETTINGS = 12, L_CREATECOMPOUNDADDRESS = 14, L_CONNECTEX = 15 };

static uint32_t guid(const char *bytes16)
{
    uint32_t g = galloc(16);
    memcpy(gptr(g), bytes16, 16);
    return g;
}
static const char CLSID_DP[16] = {0x20, 0x6d, 0xeb, (char)0xd1, 0x23, (char)0x89, (char)0xd0, 0x11, (char)0x9d, (char)0x97, 0x00, (char)0xa0, (char)0xc9, 0x0a, 0x43, (char)0xcb};
static const char CLSID_LOBBY[16] = {0x10, (char)0xf8, (char)0xe8, 0x2f, (char)0xa5, (char)0xb2, (char)0xd0, 0x11, (char)0xa7, (char)0x87, 0x00, 0x00, (char)0xf8, 0x03, (char)0xab, (char)0xfc};
static const char IID_DP4A[16] = {0x31, (char)0xc5, (char)0xb1, 0x0a, 0x45, 0x47, (char)0xd1, 0x11, (char)0xa7, (char)0xa1, 0x00, 0x00, (char)0xf8, 0x03, (char)0xab, (char)0xfc};
static const char IID_LOBBY3A[16] = {(char)0x91, 0x24, (char)0xb7, 0x2d, 0x2c, 0x65, (char)0xd1, 0x11, (char)0xa7, (char)0xa8, 0x00, 0x00, (char)0xf8, 0x03, (char)0xab, (char)0xfc};
static const char SP_TCPIP[16] = {(char)0xe0, 0x5e, (char)0xe9, 0x36, 0x77, (char)0x85, (char)0xcf, 0x11, (char)0x96, 0x0c, 0x00, (char)0x80, (char)0xc7, 0x53, 0x4e, (char)0x82};
static const char AID_SP[16] = {(char)0xc0, 0x16, (char)0xd9, 0x07, (char)0xaf, (char)0xe0, (char)0xcf, 0x11, (char)0x9c, 0x4e, 0x00, (char)0xa0, (char)0xc9, 0x05, 0x42, 0x5e};
static const char AID_INET[16] = {(char)0xa0, 0x4d, (char)0xa5, (char)0xc4, (char)0xaf, (char)0xe0, (char)0xcf, 0x11, (char)0x9c, 0x4e, 0x00, (char)0xa0, (char)0xc9, 0x05, 0x42, 0x5e};
static const char AID_INETPORT[16] = {0x41, 0x45, 0x52, (char)0xe4, (char)0xa5, (char)0x8e, (char)0xd1, 0x11, (char)0x8a, (char)0x96, 0x00, 0x60, (char)0x97, (char)0xb0, 0x14, 0x11};
static const char APP[16] = {0x60, (char)0xb0, (char)0xfd, 0x5b, (char)0xa4, 0x06, (char)0xd0, 0x11, (char)0x9c, 0x4f, 0x00, (char)0xa0, (char)0xc9, 0x05, 0x42, 0x5e};
static const char TCP_INSTANCE[16] = {0x00, (char)0xfc, 0x59, (char)0xd5, 0x12, (char)0xdc, (char)0xcf, 0x11, (char)0x9c, 0x4e, 0x00, (char)0xa0, (char)0xc9, 0x05, 0x42, 0x5e};

static int failures;
#define CHECK(cond, ...) do { if (cond) printf("  ok   " __VA_ARGS__), printf("\n"); \
                              else { printf("  FAIL " __VA_ARGS__), printf("  (%s:%d)\n", __FILE__, __LINE__); failures++; } } while (0)

static uint32_t new_object(const char *clsid, const char *iid)
{
    uint32_t pp = galloc(4);
    uint32_t hr = port_cocreate(guid(clsid), guid(iid), pp);
    return hr ? 0 : R32(pp);
}

/* the game's 0x4829a0: CreateCompoundAddress(SP, INet, [INetPort]) */
static uint32_t address(uint32_t lobby, const char *inet, uint16_t port, uint32_t *size)
{
    uint32_t el = galloc(24 * 3), s = galloc(64), pw = galloc(4), psize = galloc(4);
    gstrncpy(s, inet, 64);
    W16(pw, port);
    memcpy(gptr(el), AID_SP, 16), W32(el + 16, 16), W32(el + 20, guid(SP_TCPIP));
    memcpy(gptr(el + 24), AID_INET, 16), W32(el + 40, (uint32_t)strlen(inet) + 1), W32(el + 44, s);
    memcpy(gptr(el + 48), AID_INETPORT, 16), W32(el + 64, 2), W32(el + 68, pw);
    uint32_t n = port ? 3 : 2;
    W32(psize, 0);
    uint32_t hr = call(lobby, L_CREATECOMPOUNDADDRESS, 4, el, n, 0u, psize);
    CHECK(hr == 0x8877001eu, "CreateCompoundAddress asks for a buffer (%u bytes)", R32(psize));
    uint32_t buf = galloc(R32(psize));
    hr = call(lobby, L_CREATECOMPOUNDADDRESS, 4, el, n, buf, psize);
    CHECK(hr == 0, "CreateCompoundAddress");
    *size = R32(psize);
    return buf;
}

static uint32_t sessiondesc(const char *name, uint32_t maxp, const char *instance)
{
    uint32_t sd = galloc(0x50), nm = galloc(64);
    gstrncpy(nm, name, 64);
    W32(sd, 0x50);
    W32(sd + 4, 0x4840);
    if (instance) memcpy(gptr(sd + 8), instance, 16);
    memcpy(gptr(sd + 0x18), APP, 16);
    W32(sd + 0x28, maxp);
    W32(sd + 0x30, nm);
    return sd;
}

/* the lobby's ConnectEx (the game's host path, 0x482e80, and join by address, 0x4835a0) */
static uint32_t connect_ex(const char *inet, uint16_t port, int create, uint32_t *hr_out)
{
    uint32_t lobby = new_object(CLSID_LOBBY, IID_LOBBY3A), size;
    uint32_t addr = address(lobby, inet, port, &size);
    uint32_t conn = galloc(0x28), pname = galloc(16);
    W32(conn, 0x28);
    W32(conn + 4, create ? 2 : 1);
    W32(conn + 8, sessiondesc("OFF ROAD FUN", 8, TCP_INSTANCE));
    W32(conn + 0xc, pname);
    memcpy(gptr(conn + 0x10), SP_TCPIP, 16);
    W32(conn + 0x20, addr);
    W32(conn + 0x24, size);
    uint32_t hr = call(lobby, L_SETCONNECTIONSETTINGS, 3, 0u, 0u, conn);
    CHECK(hr == 0, "SetConnectionSettings");
    uint32_t pp = galloc(4);
    hr = call(lobby, L_CONNECTEX, 4, 0u, guid(IID_DP4A), pp, 0u);
    *hr_out = hr;
    call(lobby, RELEASE, 0);
    return hr ? 0 : R32(pp);
}

static uint32_t create_player(uint32_t dp, const char *name, uint32_t event, uint32_t flags, uint32_t *hr_out)
{
    uint32_t pid = galloc(4), nm = galloc(16), s = galloc(32);
    gstrncpy(s, name, 32);
    W32(nm, 16), W32(nm + 8, s);
    *hr_out = call(dp, CREATEPLAYER, 6, pid, nm, event, 0u, 0u, flags);
    return R32(pid);
}

typedef struct { uint32_t from, to, len; uint8_t data[70000]; } Got;
/* Receive as the game's thread does: with a small buffer first, then one of the size asked */
static int receive(uint32_t dp, Got *g)
{
    uint32_t pf = galloc(4), pt = galloc(4), ps = galloc(4);
    static uint32_t buf;
    if (!buf) buf = galloc(70000);
    W32(ps, 16);
    uint32_t hr = call(dp, RECEIVE, 5, pf, pt, 1u, buf, ps);
    if (hr == 0x8877001eu)
        hr = call(dp, RECEIVE, 5, pf, pt, 1u, buf, ps);
    if (hr)
        return 0;
    g->from = R32(pf), g->to = R32(pt), g->len = R32(ps);
    memcpy(g->data, gptr(buf), g->len);
    return 1;
}

/* waits up to ms for a message that pred accepts; the others go by */
static int wait_msg(uint32_t dp, Got *g, int (*pred)(Got *, uint32_t), uint32_t arg, int ms)
{
    for (int t = 0; t < ms; t += 5) {
        while (receive(dp, g))
            if (pred(g, arg))
                return 1;
        usleep(5000);
    }
    return 0;
}
static int is_sys(Got *g, uint32_t type) { return g->from == 0 && g->len >= 4 && *(uint32_t *)g->data == type; }
static int is_app(Got *g, uint32_t from) { return g->from == from; }

static uint32_t sessions_found, found_players;
static char found_name[64];
static uint32_t on_session(const uint32_t *a)
{
    if (a[2] & 1)       /* DPESC_TIMEDOUT */
        return 0;
    sessions_found++;
    found_players = R32(a[0] + 0x2c);
    snprintf(found_name, sizeof found_name, "%s", gstr(R32(a[0] + 0x30)));
    memcpy(gptr(a[3]), gptr(a[0] + 8), 16);   /* the instance, for Open */
    return 1;
}
static uint32_t conn_blob, conn_size;
static char conn_name[64];
static uint32_t on_connection(const uint32_t *a)
{
    conn_size = a[2];
    conn_blob = galloc(conn_size);
    memcpy(gptr(conn_blob), gptr(a[1]), conn_size);
    snprintf(conn_name, sizeof conn_name, "%s", gstr(R32(a[3] + 8)));
    return 1;
}

/* ------------------------------------------------------------------ throwing datagrams away */
int __real_ns_sendto(int s, uint32_t ip, uint16_t port, const void *data, int len);
static int drop_percent;
int __wrap_ns_sendto(int s, uint32_t ip, uint16_t port, const void *data, int len)
{
    if (drop_percent && rand() % 100 < drop_percent)
        return len;
    return __real_ns_sendto(s, ip, port, data, len);
}

/* netfocus.c's hook (the game's background drawing): counted here */
static int sessions_on;
void port_net_session(int on) { sessions_on += on ? 1 : -1; }
void netai_watch(char *out, size_t size) { if (size) out[0] = 0; }

int main(void)
{
    arena = mmap((void *)0x20000000, 64u << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (arena == MAP_FAILED) { perror("mmap"); return 1; }
    srand(12345);
    char port[16];
    snprintf(port, sizeof port, "%d", 20000 + getpid() % 20000);
    setenv("INSANE_NET_PORT", port, 1);
    uint32_t hr;

    printf("hosting (the lobby's ConnectEx with DPLCONNECTION_CREATESESSION)\n");
    uint32_t host = connect_ex("", 2345, 1, &hr);
    CHECK(host && hr == 0, "ConnectEx hosts a session (hr %08x)", hr);
    uint32_t host_id = create_player(host, "OTR Server", 1, 0x100, &hr);
    CHECK(hr == 0 && host_id == 1, "the server player is DPID_SERVERPLAYER (%x)", host_id);
    uint32_t caps = galloc(0x28);
    W32(caps, 0x28);
    call(host, GETCAPS, 2, caps, 0u);
    CHECK(R32(caps + 4) & 2, "GetCaps: the host is the host (flags %x)", R32(caps + 4));
    uint32_t ps = galloc(4), ab = galloc(256);
    W32(ps, 256);
    hr = call(host, GETPLAYERADDRESS, 3, host_id, ab, ps);
    CHECK(hr == 0 && R32(ps) > 60, "GetPlayerAddress of the host (%u bytes)", R32(ps));

    printf("client 1: the connection list, EnumSessions, Open(DPOPEN_JOIN)\n");
    uint32_t c1 = new_object(CLSID_DP, IID_DP4A);
    call(c1, ENUMCONNECTIONS, 4, guid(APP), cb_addr(on_connection), 0u, 0u);
    CHECK(conn_size > 16 && strstr(conn_name, " For "), "one connection: \"%s\" (%u bytes)", conn_name, conn_size);
    uint32_t lobby = new_object(CLSID_LOBBY, IID_LOBBY3A), asize;
    uint32_t addr = address(lobby, "", 0, &asize);
    hr = call(c1, INITIALIZECONNECTION, 2, addr, 0u);
    CHECK(hr == 0, "InitializeConnection");
    uint32_t inst = galloc(16), sd = sessiondesc("", 0, NULL);
    uint32_t on_s = cb_addr(on_session);
    for (int i = 0; i < 20 && !sessions_found; i++) {   /* asynchronous, as the browser calls it */
        call(c1, ENUMSESSIONS, 5, sd, 0u, on_s, inst, 0x11u);
        usleep(100000);
    }
    CHECK(sessions_found && !strcmp(found_name, "OFF ROAD FUN") && found_players == 1,
          "EnumSessions finds \"%s\" with %u player", found_name, found_players);
    memcpy(gptr(sd + 8), gptr(inst), 16);
    hr = call(c1, OPEN, 2, sd, 1u);
    CHECK(hr == 0, "Open joins (hr %08x)", hr);
    uint32_t c1_id = create_player(c1, "OTR User", 2, 0, &hr);
    CHECK(hr == 0 && c1_id > 1, "CreatePlayer on the client: %x", c1_id);
    Got *g = malloc(sizeof *g);
    CHECK(wait_msg(host, g, is_sys, 3, 2000) && *(uint32_t *)(g->data + 8) == c1_id,
          "the host gets DPSYS_CREATEPLAYERORGROUP for it");
    CHECK(events[1] > 0, "and its player's event was set");

    printf("messages\n");
    uint32_t big = galloc(5000);
    for (int i = 0; i < 5000; i++) W8(big + (uint32_t)i, (uint32_t)(i * 7));
    hr = call(c1, SEND, 5, c1_id, 1u, 1u, big, 5000u);
    CHECK(hr == 0, "a guaranteed 5000-byte Send to the server");
    CHECK(wait_msg(host, g, is_app, c1_id, 2000) && g->len == 5000 && !memcmp(g->data, gptr(big), 5000) && g->to == 1,
          "arrives whole (%u bytes)", g->len);
    uint32_t small = galloc(8), msgid = galloc(4);
    memcpy(gptr(small), "HELLO!!", 8);
    hr = call(host, SENDEX, 9, host_id, 0u, 0x200u, small, 8u, 0xffffu, 0u, 0x77u, msgid);
    CHECK(hr == 0x8000000au, "SendEx asynchronous to DPID_ALLPLAYERS: DPERR_PENDING");
    CHECK(wait_msg(host, g, is_sys, 0x10d, 1000) && *(uint32_t *)(g->data + 0x18) == 0x77 &&
          *(uint32_t *)(g->data + 0x1c) == R32(msgid), "the host gets DPSYS_SENDCOMPLETE with its context and id");
    CHECK(wait_msg(c1, g, is_app, host_id, 2000) && !memcmp(g->data, "HELLO!!", 8), "the client gets it");

    printf("client 2: joined by address (the lobby's ConnectEx with DPLCONNECTION_JOINSESSION)\n");
    uint32_t c2 = connect_ex("127.0.0.1", 0, 0, &hr);
    CHECK(c2 && hr == 0, "ConnectEx joins 127.0.0.1 (hr %08x)", hr);
    uint32_t c2_id = create_player(c2, "OTR User", 3, 0, &hr);
    CHECK(hr == 0 && c2_id > 1 && c2_id != c1_id, "CreatePlayer: %x", c2_id);
    CHECK(wait_msg(host, g, is_sys, 3, 2000), "the host is told");
    CHECK(wait_msg(c1, g, is_sys, 3, 2000) && *(uint32_t *)(g->data + 8) == c2_id, "client 1 is told");
    W32(small, 0x12345678);
    call(c2, SEND, 5, c2_id, c1_id, 1u, small, 4u);
    CHECK(wait_msg(c1, g, is_app, c2_id, 2000) && *(uint32_t *)g->data == 0x12345678,
          "client 2 to client 1 goes through the host");

    printf("with 30%% of datagrams lost\n");
    drop_percent = 30;
    for (uint32_t i = 0; i < 300; i++) {
        W32(small, i);
        call(c1, SEND, 5, c1_id, 1u, 1u, small, 4u);
    }
    uint32_t next = 0;
    int in_order = 1;
    for (int t = 0; t < 15000 && next < 300; t += 10) {
        while (receive(host, g))
            if (g->from == c1_id) {
                if (*(uint32_t *)g->data != next) in_order = 0;
                next++;
            }
        usleep(10000);
    }
    CHECK(next == 300 && in_order, "300 guaranteed messages arrive, in order (%u)", next);
    uint32_t huge = galloc(40000);
    for (int i = 0; i < 40000; i++) W8(huge + (uint32_t)i, (uint32_t)(i * 13 + 1));
    call(host, SEND, 5, host_id, c2_id, 1u, huge, 40000u);
    CHECK(wait_msg(c2, g, is_app, host_id, 15000) && g->len == 40000 && !memcmp(g->data, gptr(huge), 40000),
          "a 40000-byte guaranteed message arrives whole (%u bytes)", g->len);
    uint32_t qn = galloc(4), qb = galloc(4);
    for (int t = 0; t < 100; t++) {
        call(c1, GETMESSAGEQUEUE, 5, 0u, 0u, 1u, qn, qb);
        if (!R32(qn)) break;
        usleep(50000);
    }
    CHECK(R32(qn) == 0, "the send queue empties (GetMessageQueue)");
    drop_percent = 0;

    printf("leaving\n");
    call(c1, DESTROYPLAYER, 1, c1_id);
    call(c1, CLOSE, 0);
    CHECK(wait_msg(host, g, is_sys, 5, 2000) && *(uint32_t *)(g->data + 8) == c1_id,
          "client 1 closes: the host gets DPSYS_DESTROYPLAYERORGROUP");
    CHECK(wait_msg(c2, g, is_sys, 5, 2000) && *(uint32_t *)(g->data + 8) == c1_id, "and client 2");
    call(host, CLOSE, 0);
    CHECK(wait_msg(c2, g, is_sys, 0x31, 2000), "the host closes: client 2 gets DPSYS_SESSIONLOST");
    hr = call(c2, SEND, 5, c2_id, 1u, 1u, small, 4u);
    CHECK(hr == 0x887701f4u, "and its Send says DPERR_CONNECTIONLOST");

    printf("a session full\n");
    host = connect_ex("", 0, 1, &hr);
    create_player(host, "OTR Server", 4, 0x100, &hr);
    uint32_t sd1 = sessiondesc("FULL", 1, NULL);
    call(host, SETSESSIONDESC, 2, sd1, 0u);
    uint32_t c3 = connect_ex("127.0.0.1", 0, 0, &hr);
    CHECK(!c3 && hr == 0x887700e6u, "a join is refused: DPERR_NONEWPLAYERS (%08x)", hr);
    call(host, CLOSE, 0);

    printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
