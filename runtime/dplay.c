/* dplay.c: network play. 1NSANE plays over the network through DirectPlay (IDirectPlay4A, made
   with CoCreateInstance at start-up, and IDirectPlayLobby3A for its addresses), which the
   AntiStatic core parks ("its creation fails as if not installed"), so MULTI PLAYER offered no
   connection type and could not host or join. This is a DirectPlay of our own for the parts the
   game uses, over UDP, so copies of this port play each other on a LAN or over the internet.
   (It does not talk to Microsoft's DirectPlay: the original game on Windows is not a peer.)

   What the game does with it (GOG build; the network layer is 0x482190-0x484dc0):
   - Start-up and MULTI PLAYER (0x4838c0): EnumConnections, kept in a table of 16 (0x1ca5f78,
     count 0x1ca6ba0). We offer one: "Internet TCP/IP Connection" (the game cuts " For DirectPlay").
   - Its address (0x4829a0): IDirectPlayLobby3A::CreateCompoundAddress of the service provider,
     DPAID_INet (MV_NET_ADDRESS, the host to join; empty when hosting or browsing) and DPAID_INetPort
     (2345 when hosting, 0x4ce05c), then InitializeConnection (0x482c40).
   - Hosting over TCP/IP (0x482e80) goes through the lobby: SetConnectionSettings with
     DPLCONNECTION_CREATESESSION and ConnectEx, which hands back an IDirectPlay4A with the session
     open; then CreatePlayer("OTR Server", DPPLAYER_SERVERPLAYER), whose id is DPID_SERVERPLAYER (1).
   - Joining with an address typed (MV_NET_ADDRESS) goes through ConnectEx with
     DPLCONNECTION_JOINSESSION; with none, the session browser (0x46c2f0) calls EnumSessions
     (asynchronous) every 2 s and Open(DPOPEN_JOIN) joins the one picked; then
     CreatePlayer("OTR User").
   - A thread of the game's (0x483a40) waits on the player's event and calls Receive until
     DPERR_NOMESSAGES (0x4849f0). System messages it reads: DPSYS_CREATEPLAYERORGROUP and
     DPSYS_DESTROYPLAYERORGROUP (the host counts its players by them, and drops a player's car on
     the second), DPSYS_SESSIONLOST, DPSYS_HOST and DPSYS_SENDCOMPLETE.
   - Clients send to DPID_SERVERPLAYER, the host to one player or DPID_ALLPLAYERS, with Send or
     SendEx (guaranteed or not, asynchronous); GetMessageQueue's send queue is its flow control.

   The network: the host's computer is the hub. It listens on UDP port 2345 (the game's; the
   environment variable INSANE_NET_PORT changes it), answers session enumeration broadcast on the
   LAN or sent to its address, and every client talks only to it; it passes on what one client
   sends another. Guaranteed messages are numbered, acknowledged, sent again until acknowledged and
   delivered in order; big ones go in pieces. A peer not heard from for 12 seconds is gone: its
   players are destroyed (on the host) or the session is lost (on a client).

   INSANE_NET_LOG=1 logs every packet's kind. Off in --test runs (nothing is created). */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "runtime.h"
#include "netsock.h"

/* ------------------------------------------------------------------ DirectPlay's numbers */
#define DP_OK                   0u
#define DPERR_ALREADYINITIALIZED 0x88770005u
#define DPERR_BUFFERTOOSMALL    0x8877001eu
#define DPERR_CANTCREATEPLAYER  0x88770046u
#define DPERR_CANTCREATESESSION 0x88770050u
#define DPERR_INVALIDPLAYER     0x88770096u
#define DPERR_NOCONNECTION      0x887700b4u
#define DPERR_NOMESSAGES        0x887700beu
#define DPERR_NOSESSIONS        0x887700dcu
#define DPERR_NONEWPLAYERS      0x887700e6u
#define DPERR_TIMEOUT           0x8877012cu
#define DPERR_UNKNOWNMESSAGE    0x88770172u
#define DPERR_CONNECTIONLOST    0x887701f4u
#define DPERR_NOTLOBBIED        0x887703f2u
#define DPERR_INVALIDPARAMS     0x80070057u
#define DPERR_UNSUPPORTED       0x80004001u
#define DPERR_PENDING           0x8000000au
#define DPERR_GENERIC           0x80004005u
#define E_NOINTERFACE_          0x80004002u
#define REGDB_E_CLASSNOTREG_    0x80040154u

#define DPID_SYSMSG             0u
#define DPID_ALLPLAYERS         0u
#define DPID_SERVERPLAYER       1u

#define DPOPEN_JOIN             1u
#define DPOPEN_CREATE           2u
#define DPSEND_GUARANTEED       1u
#define DPSEND_ASYNC            0x200u
#define DPSEND_NOSENDCOMPLETEMSG 0x400u
#define DPPLAYER_SERVERPLAYER   0x100u
#define DPPLAYER_LOCAL          0x8u
#define DPRECEIVE_TOPLAYER      2u
#define DPRECEIVE_FROMPLAYER    4u
#define DPRECEIVE_PEEK          8u
#define DPENUMSESSIONS_ASYNC    0x10u
#define DPENUMSESSIONS_STOPASYNC 0x20u
#define DPESC_TIMEDOUT          1u
#define DPMESSAGEQUEUE_SEND     1u
#define DPMESSAGEQUEUE_RECEIVE  2u
#define DPSESSION_NEWPLAYERSDISABLED 1u
#define DPSESSION_JOINDISABLED  0x20u
#define DPLCONNECTION_CREATESESSION 2u
#define DPLCONNECTION_JOINSESSION   1u

#define DPCAPS_ISHOST           0x2u
#define DPCAPS_GUARANTEEDOPTIMIZED 0x20u
#define DPCAPS_GUARANTEEDSUPPORTED 0x40u
#define DPCAPS_SENDPRIORITYSUPPORTED 0x8000u
#define DPCAPS_ASYNCSUPPORTED   0x10000u

#define DPSYS_CREATEPLAYERORGROUP  0x0003u
#define DPSYS_DESTROYPLAYERORGROUP 0x0005u
#define DPSYS_SESSIONLOST       0x0031u
#define DPSYS_SENDCOMPLETE      0x010du

static const uint8_t G_CLSID_DIRECTPLAY[16] = {0x20, 0x6d, 0xeb, 0xd1, 0x23, 0x89, 0xd0, 0x11, 0x9d, 0x97, 0x00, 0xa0, 0xc9, 0x0a, 0x43, 0xcb};
static const uint8_t G_CLSID_DIRECTPLAYLOBBY[16] = {0x10, 0xf8, 0xe8, 0x2f, 0xa5, 0xb2, 0xd0, 0x11, 0xa7, 0x87, 0x00, 0x00, 0xf8, 0x03, 0xab, 0xfc};
static const uint8_t G_IID_DP4A[16] = {0x31, 0xc5, 0xb1, 0x0a, 0x45, 0x47, 0xd1, 0x11, 0xa7, 0xa1, 0x00, 0x00, 0xf8, 0x03, 0xab, 0xfc};
static const uint8_t G_IID_DP4[16] = {0x30, 0xc5, 0xb1, 0x0a, 0x45, 0x47, 0xd1, 0x11, 0xa7, 0xa1, 0x00, 0x00, 0xf8, 0x03, 0xab, 0xfc};
static const uint8_t G_IID_LOBBY3A[16] = {0x91, 0x24, 0xb7, 0x2d, 0x2c, 0x65, 0xd1, 0x11, 0xa7, 0xa8, 0x00, 0x00, 0xf8, 0x03, 0xab, 0xfc};
static const uint8_t G_IID_LOBBY3[16] = {0x90, 0x24, 0xb7, 0x2d, 0x2c, 0x65, 0xd1, 0x11, 0xa7, 0xa8, 0x00, 0x00, 0xf8, 0x03, 0xab, 0xfc};
static const uint8_t G_IID_IUNKNOWN[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46};
static const uint8_t G_SP_TCPIP[16] = {0xe0, 0x5e, 0xe9, 0x36, 0x77, 0x85, 0xcf, 0x11, 0x96, 0x0c, 0x00, 0x80, 0xc7, 0x53, 0x4e, 0x82};
static const uint8_t G_AID_TOTALSIZE[16] = {0x60, 0xf5, 0x18, 0x13, 0x2c, 0x91, 0xd0, 0x11, 0x9d, 0xaa, 0x00, 0xa0, 0xc9, 0x0a, 0x43, 0xcb};
static const uint8_t G_AID_SP[16] = {0xc0, 0x16, 0xd9, 0x07, 0xaf, 0xe0, 0xcf, 0x11, 0x9c, 0x4e, 0x00, 0xa0, 0xc9, 0x05, 0x42, 0x5e};
static const uint8_t G_AID_INET[16] = {0xa0, 0x4d, 0xa5, 0xc4, 0xaf, 0xe0, 0xcf, 0x11, 0x9c, 0x4e, 0x00, 0xa0, 0xc9, 0x05, 0x42, 0x5e};
static const uint8_t G_AID_INETPORT[16] = {0x41, 0x45, 0x52, 0xe4, 0xa5, 0x8e, 0xd1, 0x11, 0x8a, 0x96, 0x00, 0x60, 0x97, 0xb0, 0x14, 0x11};
static const uint8_t G_NULL[16];

static int gguid(uint32_t a, const uint8_t *g) { return a && memcmp(gptr(a), g, 16) == 0; }

/* ------------------------------------------------------------------ our network's numbers */
#define DEFAULT_PORT    2345        /* the game's own (0x4ce05c) */
#define MAGIC           0x4e534e31u /* "1NSN" */
#define VERSION         1
#define HDR             12          /* magic, version, kind, 2 spare, connection */
#define CHUNK           1100        /* the most of a message in one datagram */
#define MAX_PEERS       15
#define MAX_PLAYERS     32
#define MAX_FOUND       16
#define WINDOW          512         /* guaranteed packets held for one out of order */
#define PEER_TIMEOUT_MS 12000.0
#define PING_MS         1000.0
#define RTO_MS          200.0
#define RTO_MAX_MS      1500.0

enum { P_ENUM = 1, P_ENUMR, P_JOIN, P_JOINOK, P_JOINNO, P_REL, P_UNREL, P_ACK, P_PING, P_BYE };
enum { I_APP = 1, I_FRAG, I_CREATE, I_CREATED, I_ADDED, I_REMOVED, I_DESTROY, I_EXISTS, I_EXT };

typedef struct Msg {
    struct Msg *next;
    uint32_t from, to, len;
    uint8_t data[];
} Msg;

typedef struct Pkt {               /* a guaranteed packet not yet acknowledged */
    struct Pkt *next;
    uint32_t seq;
    double first, sent, rto;
    int len;
    uint8_t data[];
} Pkt;

typedef struct Peer {
    int used;
    uint32_t ip, conn, nonce;      /* (nonce: the JOIN that made it) */
    uint16_t port;
    double heard, sent;
    uint32_t snd_next;             /* the next guaranteed packet's number */
    Pkt *unacked, *unacked_tail;
    int nunacked;
    uint32_t unacked_bytes;
    uint32_t rcv_next;             /* the next guaranteed packet to deliver */
    uint8_t *ooo[WINDOW];          /* those come early, by number % WINDOW */
    int ooo_len[WINDOW];
    uint32_t ooo_seq[WINDOW];
    uint8_t *frag;                 /* a message coming in pieces */
    uint32_t frag_total, frag_have;
} Peer;

typedef struct Player {
    int used;
    uint32_t id, flags, event;
    int local;                     /* on this computer */
    int peer;                      /* the peer it is reached through (-1: this computer) */
    char name[64];
} Player;

typedef struct Found {             /* a session an enumeration found */
    uint8_t instance[16], app[16];
    uint32_t flags, maxp, curp, user[4];
    char name[33];
    uint32_t ip;
    uint16_t port;
    double seen;
} Found;

typedef struct DP {
    uint32_t obj;
    int refs;
    int sock;
    char inet[256];                /* the address InitializeConnection gave (the host to reach) */
    uint16_t port;
    int host, in_session, lost;
    /* the session */
    uint32_t sflags, maxp, user[4];
    uint8_t instance[16], app[16];
    char sname[32];
    Peer peers[MAX_PEERS];         /* the host: its clients; a client: [0] the host */
    Player players[MAX_PLAYERS];
    uint32_t next_id;
    Msg *qhead, *qtail;
    uint32_t qcount, qbytes;
    Found found[MAX_FOUND];
    double enum_sent;
    /* a client's requests waiting for the host */
    uint32_t join_nonce;
    int join_state;                /* 0 none, 1 waiting, 2 joined, 3 refused */
    uint32_t join_hr;
    uint32_t create_req, create_id;
    int create_state;
    uint32_t msgid;
    uint32_t scratch;              /* program memory for callbacks' arguments */
} DP;

static pthread_mutex_t L = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t CV = PTHREAD_COND_INITIALIZER;
static DP *dps[16];
static int netlog;
static uint32_t local_ip;
static uint16_t base_port = DEFAULT_PORT;
static int port_forced;          /* INSANE_NET_PORT given: it wins over the game's */

static double now(void) { return (double)mono_ns() / 1e6; }

#define NLOG(...) do { if (netlog) logmsg(LOG_ALWAYS, "net: " __VA_ARGS__); } while (0)

/* INSANE_NET_LOG=2: a message's first bytes, in hex */
static const char *hexstr(const uint8_t *b, uint32_t len, char *out, size_t size)
{
    size_t o = 0;
    out[0] = 0;
    for (uint32_t i = 0; i < len && i < 24 && o + 4 < size; i++)
        o += (size_t)snprintf(out + o, size - o, "%s%02x", i ? " " : "", b[i]);
    if (len > 24 && o + 4 < size)
        snprintf(out + o, size - o, " ..");
    return out;
}
#define NSAY(...) logmsg(LOG_ALWAYS, "net: " __VA_ARGS__)
static void thread_start(void);

/* The game's side of a session starting and ending (netfocus.c: it keeps drawing in the
   background meanwhile; the network test has its own) */
void port_net_session(int on);
static void session_on(int on) { port_net_session(on); }

/* ------------------------------------------------------------------ events */
/* SetEvent for a handle of the program's, from any thread (ours included): the core's own
   SetEvent, called with its argument on a little stack of program memory */
void w_KERNEL32_SetEvent(CPU *c);
static CPU ev_cpu;
static uint32_t ev_stack;
static pthread_mutex_t ev_lock = PTHREAD_MUTEX_INITIALIZER;

static void signal_event(uint32_t h)
{
    if (!h || !ev_stack)
        return;
    pthread_mutex_lock(&ev_lock);
    W32(ev_stack + 4, h);
    ev_cpu.esp = ev_stack;
    w_KERNEL32_SetEvent(&ev_cpu);
    pthread_mutex_unlock(&ev_lock);
}

/* ------------------------------------------------------------------ byte packing */
static void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static uint32_t get32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static int put_desc(uint8_t *p, DP *d, uint32_t curp)
{
    put32(p, d->sflags);
    memcpy(p + 4, d->instance, 16);
    memcpy(p + 20, d->app, 16);
    put32(p + 36, d->maxp);
    put32(p + 40, curp);
    for (int i = 0; i < 4; i++)
        put32(p + 44 + 4 * i, d->user[i]);
    memset(p + 60, 0, 32);
    memcpy(p + 60, d->sname, strlen(d->sname));     /* (at most 31: the game's list holds 32 bytes) */
    return 92;
}
#define DESC_LEN 92

static void get_desc(const uint8_t *p, Found *f)
{
    f->flags = get32(p);
    memcpy(f->instance, p + 4, 16);
    memcpy(f->app, p + 20, 16);
    f->maxp = get32(p + 36);
    f->curp = get32(p + 40);
    for (int i = 0; i < 4; i++)
        f->user[i] = get32(p + 44 + 4 * i);
    memcpy(f->name, p + 60, 32);
    f->name[31] = 0;
}

/* ------------------------------------------------------------------ the message queue */
static int player_index(DP *d, uint32_t id)
{
    for (int i = 0; i < MAX_PLAYERS; i++)
        if (d->players[i].used && d->players[i].id == id)
            return i;
    return -1;
}

static int player_count(DP *d)
{
    int n = 0;
    for (int i = 0; i < MAX_PLAYERS; i++)
        n += d->players[i].used;
    return n;
}

/* a message for a player of this computer: queued, and its event set */
static void enqueue(DP *d, uint32_t from, uint32_t to, const void *data, uint32_t len)
{
    Msg *m = malloc(sizeof *m + len);
    if (!m)
        return;
    m->next = NULL;
    m->from = from;
    m->to = to;
    m->len = len;
    memcpy(m->data, data, len);
    if (d->qtail) d->qtail->next = m; else d->qhead = m;
    d->qtail = m;
    d->qcount++;
    d->qbytes += len;
    int i = player_index(d, to);
    if (i >= 0)
        signal_event(d->players[i].event);
}

/* a system message to every player of this computer */
static void sys_all(DP *d, const uint8_t *msg, uint32_t len, uint32_t except)
{
    for (int i = 0; i < MAX_PLAYERS; i++)
        if (d->players[i].used && d->players[i].local && d->players[i].id != except)
            enqueue(d, DPID_SYSMSG, d->players[i].id, msg, len);
}

static void sys_created(DP *d, uint32_t id, uint32_t flags)
{
    uint8_t m[0x30];
    memset(m, 0, sizeof m);
    put32(m, DPSYS_CREATEPLAYERORGROUP);
    put32(m + 4, 1);                   /* DPPLAYERTYPE_PLAYER */
    put32(m + 8, id);
    put32(m + 0xc, (uint32_t)player_count(d));
    put32(m + 0x18, 0x10);             /* its DPNAME: no names (the game reads none) */
    put32(m + 0x2c, flags & DPPLAYER_SERVERPLAYER);
    sys_all(d, m, sizeof m, id);
}

static void sys_destroyed(DP *d, uint32_t id)
{
    uint8_t m[0x34];
    memset(m, 0, sizeof m);
    put32(m, DPSYS_DESTROYPLAYERORGROUP);
    put32(m + 4, 1);
    put32(m + 8, id);
    put32(m + 0x1c, 0x10);
    sys_all(d, m, sizeof m, id);
}

static void queue_clear(DP *d)
{
    for (Msg *m = d->qhead, *n; m; m = n) {
        n = m->next;
        free(m);
    }
    d->qhead = d->qtail = NULL;
    d->qcount = d->qbytes = 0;
}

/* ------------------------------------------------------------------ packets */
static void send_raw(DP *d, uint32_t ip, uint16_t port, int kind, uint32_t conn, const void *body, int len)
{
    uint8_t b[HDR + CHUNK + 64];
    if (d->sock < 0 || len > CHUNK + 64)
        return;
    put32(b, MAGIC);
    b[4] = VERSION;
    b[5] = (uint8_t)kind;
    b[6] = b[7] = 0;
    put32(b + 8, conn);
    if (len)
        memcpy(b + HDR, body, (size_t)len);
    ns_sendto(d->sock, ip, port, b, HDR + len);
}

static void peer_send(DP *d, Peer *p, int kind, const void *body, int len)
{
    send_raw(d, p->ip, p->port, kind, p->conn, body, len);
    p->sent = now();
}

/* one guaranteed packet: numbered, kept until acknowledged */
static void rel_packet(DP *d, Peer *p, const uint8_t *inner, int len)
{
    Pkt *k = malloc(sizeof *k + 4 + (size_t)len);
    if (!k)
        return;
    k->next = NULL;
    k->seq = p->snd_next++;
    k->len = 4 + len;
    put32(k->data, k->seq);
    memcpy(k->data + 4, inner, (size_t)len);
    k->first = k->sent = now();
    k->rto = RTO_MS;
    if (p->unacked_tail) p->unacked_tail->next = k; else p->unacked = k;
    p->unacked_tail = k;
    p->nunacked++;
    p->unacked_bytes += (uint32_t)len;
    peer_send(d, p, P_REL, k->data, k->len);
}

/* an inner message, guaranteed or not; one too big for a datagram goes guaranteed in pieces */
static void peer_inner(DP *d, Peer *p, const uint8_t *inner, uint32_t len, int guaranteed)
{
    if (len <= CHUNK) {
        if (guaranteed)
            rel_packet(d, p, inner, (int)len);
        else
            peer_send(d, p, P_UNREL, inner, (int)len);
        return;
    }
    uint8_t piece[9 + CHUNK];
    for (uint32_t off = 0; off < len; off += CHUNK) {
        uint32_t n = len - off < CHUNK ? len - off : CHUNK;
        piece[0] = I_FRAG;
        put32(piece + 1, len);
        put32(piece + 5, off);
        memcpy(piece + 9, inner + off, n);
        rel_packet(d, p, piece, 9 + (int)n);
    }
}

static void peer_app(DP *d, Peer *p, uint32_t from, uint32_t to, const void *data, uint32_t len, int guaranteed)
{
    uint8_t *b = malloc(13 + (size_t)len);
    if (!b)
        return;
    b[0] = I_APP;
    put32(b + 1, from);
    put32(b + 5, to);
    put32(b + 9, len);
    memcpy(b + 13, data, len);
    peer_inner(d, p, b, 13 + len, guaranteed);
    free(b);
}

static void peer_free(Peer *p)
{
    for (Pkt *k = p->unacked, *n; k; k = n) {
        n = k->next;
        free(k);
    }
    for (int i = 0; i < WINDOW; i++)
        free(p->ooo[i]);
    free(p->frag);
    memset(p, 0, sizeof *p);
}

static Peer *peer_new(DP *d, uint32_t ip, uint16_t port, uint32_t conn)
{
    for (int i = 0; i < MAX_PEERS; i++)
        if (!d->peers[i].used) {
            Peer *p = &d->peers[i];
            memset(p, 0, sizeof *p);
            p->used = 1;
            p->ip = ip;
            p->port = port;
            p->conn = conn;
            p->heard = p->sent = now();
            return p;
        }
    return NULL;
}

static uint32_t random32(void)
{
    static uint32_t x;
    if (!x)
        x = (uint32_t)mono_ns() ^ (uint32_t)(uintptr_t)&x ^ 0x9e3779b9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x ^ (uint32_t)mono_ns();
}

/* ------------------------------------------------------------------ the session */
static void add_name(uint8_t *b, int *n, const char *s)
{
    size_t l = strlen(s);
    if (l > 63) l = 63;
    b[(*n)++] = (uint8_t)l;
    memcpy(b + *n, s, l);
    *n += (int)l;
}

/* the host: a player made for a client (or itself), the others told */
static uint32_t host_add_player(DP *d, int peer, uint32_t flags, const char *name, uint32_t event)
{
    int i;
    for (i = 0; i < MAX_PLAYERS && d->players[i].used; i++)
        ;
    if (i == MAX_PLAYERS)
        return 0;
    Player *pl = &d->players[i];
    memset(pl, 0, sizeof *pl);
    pl->used = 1;
    pl->id = flags & DPPLAYER_SERVERPLAYER ? DPID_SERVERPLAYER : (d->next_id += 0x11);
    pl->flags = flags;
    pl->local = peer < 0;
    pl->peer = peer;
    pl->event = event;
    snprintf(pl->name, sizeof pl->name, "%s", name ? name : "");
    sys_created(d, pl->id, flags);
    uint8_t b[80];
    int n = 0;
    b[n++] = I_ADDED;
    put32(b + n, pl->id), n += 4;
    put32(b + n, flags), n += 4;
    put32(b + n, (uint32_t)player_count(d)), n += 4;
    add_name(b, &n, pl->name);
    for (int k = 0; k < MAX_PEERS; k++)
        if (d->peers[k].used && k != peer)
            peer_inner(d, &d->peers[k], b, (uint32_t)n, 1);
    NSAY("player %x (%s) joined: %d in the session", pl->id, pl->name, player_count(d));
    return pl->id;
}

/* the host: a client just let in is told of the players already in the session (it gets no
   system messages for them, as with DirectPlay; it knows them to hear when they leave) */
static void host_tell_existing(DP *d, Peer *p)
{
    for (int i = 0; i < MAX_PLAYERS; i++)
        if (d->players[i].used) {
            uint8_t b[80];
            int n = 0;
            b[n++] = I_EXISTS;
            put32(b + n, d->players[i].id), n += 4;
            put32(b + n, d->players[i].flags), n += 4;
            put32(b + n, 0), n += 4;
            add_name(b, &n, d->players[i].name);
            peer_inner(d, p, b, (uint32_t)n, 1);
        }
}

/* the host: a player gone (its client left or destroyed it), the others told */
static void host_remove_player(DP *d, int i)
{
    uint32_t id = d->players[i].id;
    d->players[i].used = 0;
    sys_destroyed(d, id);
    uint8_t b[5] = {I_REMOVED};
    put32(b + 1, id);
    for (int k = 0; k < MAX_PEERS; k++)
        if (d->peers[k].used)
            peer_inner(d, &d->peers[k], b, 5, 1);
    NSAY("player %x left: %d in the session", id, player_count(d));
}

/* a peer gone: on the host, its players; on a client, the session */
static void drop_peer(DP *d, int k, const char *why)
{
    Peer *p = &d->peers[k];
    if (!p->used)
        return;
    char ip[32];
    ns_ip_str(p->ip, ip, sizeof ip);
    NSAY("%s %s:%u %s", d->host ? "client" : "host", ip, p->port, why);
    peer_free(p);
    if (d->host) {
        for (int i = 0; i < MAX_PLAYERS; i++)
            if (d->players[i].used && d->players[i].peer == k)
                host_remove_player(d, i);
    } else {
        for (int i = 0; i < MAX_PLAYERS; i++)
            if (d->players[i].used && !d->players[i].local)
                d->players[i].used = 0;
        uint8_t m[4];
        put32(m, DPSYS_SESSIONLOST);
        sys_all(d, m, 4, 0xffffffffu);
        d->lost = 1;
    }
    pthread_cond_broadcast(&CV);
}

static void session_close(DP *d)
{
    for (int k = 0; k < MAX_PEERS; k++)
        if (d->peers[k].used) {
            peer_send(d, &d->peers[k], P_BYE, NULL, 0);
            peer_send(d, &d->peers[k], P_BYE, NULL, 0);
            peer_free(&d->peers[k]);
        }
    if (d->in_session) {
        NSAY("%s closed", d->host ? "session" : "connection");
        session_on(0);
    }
    memset(d->players, 0, sizeof d->players);
    d->in_session = d->host = d->lost = 0;
    d->join_state = d->create_state = 0;
    queue_clear(d);
    if (d->sock >= 0)
        ns_close(d->sock);
    d->sock = -1;
}

/* the address InitializeConnection or ConnectEx gave: "host", "host:port" or nothing */
static int target(DP *d, uint32_t *ip, uint16_t *port)
{
    char h[256];
    snprintf(h, sizeof h, "%s", d->inet);
    *port = d->port ? d->port : base_port;
    char *colon = strrchr(h, ':');
    if (colon && strchr(h, ':') == colon) {
        int pn = atoi(colon + 1);
        if (pn > 0 && pn < 65536)
            *port = (uint16_t)pn;
        *colon = 0;
    }
    char *s = h;
    while (*s == ' ') s++;
    for (char *e = s + strlen(s); e > s && e[-1] == ' '; ) *--e = 0;
    return *s ? ns_resolve(s, ip) : -1;
}

static int ensure_socket(DP *d, uint16_t port)
{
    if (d->sock >= 0)
        return 0;
    thread_start();
    d->sock = ns_udp_open(port);
    return d->sock >= 0 ? 0 : -1;
}

/* ------------------------------------------------------------------ what comes in */
static void route_app(DP *d, int from_peer, uint32_t from, uint32_t to, const uint8_t *data, uint32_t len, int guaranteed);
void netai_ext_in(const uint8_t *data, uint32_t len) __attribute__((weak));   /* (absent in tests/net's build) */

static void inner_in(DP *d, int k, const uint8_t *b, uint32_t len, int guaranteed)
{
    Peer *p = &d->peers[k];
    if (len < 1)
        return;
    switch (b[0]) {
    case I_FRAG: {
        if (len < 9)
            return;
        uint32_t total = get32(b + 1), off = get32(b + 5), n = len - 9;
        if (total > 4u << 20 || off + n > total)
            return;
        if (off == 0) {
            free(p->frag);
            p->frag = malloc(total);
            p->frag_total = total;
            p->frag_have = 0;
        }
        if (!p->frag || off != p->frag_have || total != p->frag_total)
            return;
        memcpy(p->frag + off, b + 9, n);
        p->frag_have += n;
        if (p->frag_have == total) {
            uint8_t *whole = p->frag;
            p->frag = NULL;
            inner_in(d, k, whole, total, 1);
            free(whole);
        }
        return;
    }
    case I_EXT:                        /* this port's own: netai.c's car damage (dplay_ext_send) */
        if (netai_ext_in)
            netai_ext_in(b + 1, len - 1);
        if (d->host)                   /* (the host: on to the other clients) */
            for (int j = 0; j < MAX_PEERS; j++)
                if (d->peers[j].used && j != k)
                    peer_inner(d, &d->peers[j], b, len, 0);
        return;
    case I_APP:
        if (len >= 13 && get32(b + 9) <= len - 13)
            route_app(d, k, get32(b + 1), get32(b + 5), b + 13, get32(b + 9), guaranteed);
        return;
    case I_CREATE: {                   /* (host) a client's CreatePlayer */
        if (!d->host || len < 10)
            return;
        uint32_t req = get32(b + 1), flags = get32(b + 5) & ~DPPLAYER_SERVERPLAYER;
        char name[64] = "";
        uint32_t nl = b[9] < 63 ? b[9] : 63;
        if (10 + nl <= len)
            memcpy(name, b + 10, nl), name[nl] = 0;
        uint32_t id = host_add_player(d, k, flags, name, 0);
        uint8_t r[9] = {I_CREATED};
        put32(r + 1, req);
        put32(r + 5, id);
        peer_inner(d, p, r, 9, 1);
        return;
    }
    case I_CREATED:                    /* (client) the host's answer */
        if (len >= 9 && d->create_state == 1 && get32(b + 1) == d->create_req) {
            d->create_id = get32(b + 5);
            d->create_state = 2;
            pthread_cond_broadcast(&CV);
        }
        return;
    case I_ADDED:                      /* (client) another player joined */
    case I_EXISTS: {                   /* (client) one there before us */
        if (d->host || len < 14)
            return;
        uint32_t id = get32(b + 1), flags = get32(b + 5);
        if (player_index(d, id) >= 0)
            return;
        for (int i = 0; i < MAX_PLAYERS; i++)
            if (!d->players[i].used) {
                Player *pl = &d->players[i];
                memset(pl, 0, sizeof *pl);
                pl->used = 1;
                pl->id = id;
                pl->flags = flags;
                pl->peer = k;
                uint32_t nl = b[13] < 63 ? b[13] : 63;
                if (14 + nl <= len)
                    memcpy(pl->name, b + 14, nl);
                if (b[0] == I_ADDED)
                    sys_created(d, id, flags);
                break;
            }
        return;
    }
    case I_REMOVED: {                  /* (client) a player left */
        if (d->host || len < 5)
            return;
        int i = player_index(d, get32(b + 1));
        if (i >= 0 && !d->players[i].local) {
            d->players[i].used = 0;
            sys_destroyed(d, get32(b + 1));
        }
        return;
    }
    case I_DESTROY: {                  /* (host) a client destroyed its player */
        if (!d->host || len < 5)
            return;
        int i = player_index(d, get32(b + 1));
        if (i >= 0 && d->players[i].peer == k)
            host_remove_player(d, i);
        return;
    }
    }
}

/* an application message: to this computer's players, and (the host) on to the others' */
static void route_app(DP *d, int from_peer, uint32_t from, uint32_t to, const uint8_t *data, uint32_t len, int guaranteed)
{
    for (int i = 0; i < MAX_PLAYERS; i++) {
        Player *pl = &d->players[i];
        if (pl->used && pl->local && pl->id != from && (to == DPID_ALLPLAYERS || to == pl->id))
            enqueue(d, from, pl->id, data, len);
    }
    if (!d->host)
        return;
    if (to == DPID_ALLPLAYERS) {
        for (int k = 0; k < MAX_PEERS; k++)
            if (d->peers[k].used && k != from_peer)
                peer_app(d, &d->peers[k], from, to, data, len, guaranteed);
    } else {
        int i = player_index(d, to);
        if (i >= 0 && !d->players[i].local && d->players[i].peer != from_peer && d->players[i].peer >= 0)
            peer_app(d, &d->peers[d->players[i].peer], from, to, data, len, guaranteed);
    }
}

static int peer_by_addr(DP *d, uint32_t ip, uint16_t port)
{
    for (int k = 0; k < MAX_PEERS; k++)
        if (d->peers[k].used && d->peers[k].ip == ip && d->peers[k].port == port)
            return k;
    return -1;
}

static void packet_in(DP *d, uint32_t ip, uint16_t port, const uint8_t *b, int len)
{
    if (len < HDR || get32(b) != MAGIC || b[4] != VERSION)
        return;
    int kind = b[5];
    uint32_t conn = get32(b + 8);
    const uint8_t *body = b + HDR;
    int n = len - HDR;
    if (netlog && kind != P_PING && kind != P_ACK)
        NLOG("in %d (%d bytes) from %08x:%u", kind, n, ip, port);
    switch (kind) {
    case P_ENUM:
        if (d->host && d->in_session && n >= 16 &&
            (!memcmp(body, G_NULL, 16) || !memcmp(body, d->app, 16))) {
            uint8_t r[DESC_LEN];
            put_desc(r, d, (uint32_t)player_count(d));
            send_raw(d, ip, port, P_ENUMR, 0, r, DESC_LEN);
        }
        return;
    case P_ENUMR: {
        if (d->host || n < DESC_LEN)
            return;
        Found f;
        get_desc(body, &f);
        f.ip = ip;
        f.port = port;
        f.seen = now();
        int slot = -1, oldest = 0;
        for (int i = 0; i < MAX_FOUND; i++) {
            if (d->found[i].seen > 0 && !memcmp(d->found[i].instance, f.instance, 16) &&
                d->found[i].ip == ip && d->found[i].port == port) { slot = i; break; }
            if (d->found[i].seen < d->found[oldest].seen)
                oldest = i;
        }
        d->found[slot >= 0 ? slot : oldest] = f;
        return;
    }
    case P_JOIN: {                     /* (host) a client asks in */
        if (!d->host || !d->in_session || n < 20)
            return;
        uint32_t nonce = get32(body);
        int k = peer_by_addr(d, ip, port);
        if (k >= 0 && d->peers[k].nonce != nonce)      /* that client started again */
            drop_peer(d, k, "rejoined"), k = -1;
        uint8_t r[8 + DESC_LEN];
        put32(r, nonce);
        if (k < 0) {
            uint32_t why = 0;
            if (d->sflags & (DPSESSION_JOINDISABLED | DPSESSION_NEWPLAYERSDISABLED))
                why = DPERR_NONEWPLAYERS;
            else if (d->maxp && (uint32_t)player_count(d) >= d->maxp)
                why = DPERR_NONEWPLAYERS;
            Peer *p = why ? NULL : peer_new(d, ip, port, random32() | 1);
            if (!p) {
                put32(r + 4, why ? why : DPERR_NONEWPLAYERS);
                send_raw(d, ip, port, P_JOINNO, 0, r, 8);
                return;
            }
            k = (int)(p - d->peers);
            p->nonce = nonce;
            host_tell_existing(d, p);
            char s[32];
            ns_ip_str(ip, s, sizeof s);
            NSAY("client %s:%u connected", s, port);
        }
        put32(r + 4, d->peers[k].conn);
        put_desc(r + 8, d, (uint32_t)player_count(d));
        send_raw(d, ip, port, P_JOINOK, d->peers[k].conn, r, 8 + DESC_LEN);
        return;
    }
    case P_JOINOK:                     /* (client) let in */
        if (!d->host && d->join_state == 1 && n >= 8 + DESC_LEN && get32(body) == d->join_nonce) {
            Peer *p = peer_new(d, ip, port, get32(body + 4));
            if (!p)
                return;
            Found f;
            get_desc(body + 8, &f);
            memcpy(d->instance, f.instance, 16);
            memcpy(d->app, f.app, 16);
            d->sflags = f.flags;
            d->maxp = f.maxp;
            memcpy(d->user, f.user, sizeof d->user);
            memcpy(d->sname, f.name, sizeof d->sname);
            d->join_state = 2;
            pthread_cond_broadcast(&CV);
        }
        return;
    case P_JOINNO:
        if (!d->host && d->join_state == 1 && n >= 8 && get32(body) == d->join_nonce) {
            d->join_hr = get32(body + 4);
            d->join_state = 3;
            pthread_cond_broadcast(&CV);
        }
        return;
    }
    int k = peer_by_addr(d, ip, port);
    if (k < 0 || d->peers[k].conn != conn)
        return;
    Peer *p = &d->peers[k];
    p->heard = now();
    switch (kind) {
    case P_REL: {
        if (n < 4)
            return;
        uint32_t seq = get32(body);
        if (seq == p->rcv_next) {
            p->rcv_next++;
            inner_in(d, k, body + 4, (uint32_t)(n - 4), 1);
            /* (inner_in may have dropped the peer) */
            while (p->used) {
                int s = (int)(p->rcv_next % WINDOW);
                if (!p->ooo[s] || p->ooo_seq[s] != p->rcv_next)
                    break;
                uint8_t *m = p->ooo[s];
                int ml = p->ooo_len[s];
                p->ooo[s] = NULL;
                p->rcv_next++;
                inner_in(d, k, m, (uint32_t)ml, 1);
                free(m);
            }
        } else if (seq - p->rcv_next < WINDOW) {
            int s = (int)(seq % WINDOW);
            if (!p->ooo[s]) {
                p->ooo[s] = malloc((size_t)(n - 4) + 1);
                if (p->ooo[s]) {
                    memcpy(p->ooo[s], body + 4, (size_t)(n - 4));
                    p->ooo_len[s] = n - 4;
                    p->ooo_seq[s] = seq;
                }
            }
        }
        if (p->used) {
            uint8_t a[4];
            put32(a, p->rcv_next);
            peer_send(d, p, P_ACK, a, 4);
        }
        return;
    }
    case P_UNREL:
        inner_in(d, k, body, (uint32_t)n, 0);
        return;
    case P_ACK: {
        if (n < 4)
            return;
        uint32_t upto = get32(body);
        while (p->unacked && (int32_t)(p->unacked->seq - upto) < 0) {
            Pkt *x = p->unacked;
            p->unacked = x->next;
            p->nunacked--;
            p->unacked_bytes -= (uint32_t)(x->len - 4);
            free(x);
        }
        if (!p->unacked)
            p->unacked_tail = NULL;
        return;
    }
    case P_PING:
        return;
    case P_BYE:
        drop_peer(d, k, "left");
        return;
    }
}

/* every 20 ms or so: packets sent again, keep-alives, peers gone quiet */
static void watch(DP *d, double t);
static void tick(DP *d)
{
    double t = now();
    if (netlog > 1)
        watch(d, t);
    for (int k = 0; k < MAX_PEERS; k++) {
        Peer *p = &d->peers[k];
        if (!p->used)
            continue;
        if (t - p->heard > PEER_TIMEOUT_MS) {
            drop_peer(d, k, "timed out");
            continue;
        }
        int gone = 0;
        for (Pkt *x = p->unacked; x; x = x->next) {
            if (t - x->first > PEER_TIMEOUT_MS) { gone = 1; break; }
            if (t - x->sent >= x->rto) {
                peer_send(d, p, P_REL, x->data, x->len);
                x->sent = t;
                x->rto = x->rto * 2 < RTO_MAX_MS ? x->rto * 2 : RTO_MAX_MS;
            }
        }
        if (gone) {
            drop_peer(d, k, "stopped answering");
            continue;
        }
        if (t - p->sent > PING_MS)
            peer_send(d, p, P_PING, NULL, 0);
    }
}

/* INSANE_NET_LOG=2: every 2 seconds in a session, the game's network race state (GOG Game.exe) */
void netai_watch(char *out, size_t size);
static void watch(DP *d, double t)
{
    static double last;
    if (!d->in_session || t - last < 2000.0)
        return;
    last = t;
    NLOG("watch: running %u timing %u connected %u frame %d ccopies %d base %u seq %d/%d "
         "f3f0b0 %u f3f168 %u f454f8 %u f54d04 %u f55d438 %u f1554548 %u",
         R32(0x21c70a4), R32(0x1548da0), R32(0x1ca5f68), (int)R32(0x155d38c), (int)R32(0x155d3a8),
         R32(0x21c6b08), (int)R32(0x15548d8), (int)R32(0x154a9bc), R32(0x1c3f0b0), R32(0x1c3f168),
         R32(0x1c454f8), R32(0x1c54d04), R32(0x155d438), R32(0x1554548));
    char cars[8000];
    netai_watch(cars, sizeof cars);
    /* (a log line holds 4 KB: the cars in parts, cut where one's details start) */
    const char *at = cars;
    while (strlen(at) > 3500) {
        const char *cut = at + 3500;
        while (cut > at && strncmp(cut, " | ", 3))
            cut--;
        if (cut == at)
            break;
        NLOG("watch: cars %.*s ...", (int)(cut - at), at);
        at = cut;
    }
    NLOG("watch: cars %s (this computer's: slot %d)", at, (int)R32(0x4c502c));
}

static void *net_thread(void *arg)
{
    (void)arg;
    uint8_t buf[65536];
    for (;;) {
        int socks[16], ready[16], n = 0;
        DP *owner[16];
        pthread_mutex_lock(&L);
        for (int i = 0; i < 16; i++)
            if (dps[i] && dps[i]->sock >= 0) {
                owner[n] = dps[i];
                socks[n++] = dps[i]->sock;
            }
        pthread_mutex_unlock(&L);
        ns_wait(socks, n, 20, ready);
        pthread_mutex_lock(&L);
        for (int j = 0; j < n; j++) {
            DP *d = owner[j];
            int live = 0;
            for (int i = 0; i < 16; i++)
                live |= dps[i] == d;
            if (!live || d->sock != socks[j] || !ready[j])
                continue;
            for (int guard = 0; guard < 256 && d->sock == socks[j]; guard++) {
                uint32_t ip;
                uint16_t port;
                int len = ns_recvfrom(d->sock, buf, sizeof buf, &ip, &port);
                if (len <= 0)
                    break;
                packet_in(d, ip, port, buf, len);
            }
        }
        for (int i = 0; i < 16; i++)
            if (dps[i] && dps[i]->sock >= 0)
                tick(dps[i]);
        pthread_mutex_unlock(&L);
    }
    return NULL;
}

static void net_start(void)
{
    static int started;
    if (started)
        return;
    started = 1;
    netlog = getenv("INSANE_NET_LOG") ? atoi(getenv("INSANE_NET_LOG")) : 0;
    const char *p = getenv("INSANE_NET_PORT");
    if (p && atoi(p) > 0 && atoi(p) < 65536)
        base_port = (uint16_t)atoi(p), port_forced = 1;
    if (ns_init() != 0)
        NSAY("the network could not start");
    local_ip = ns_local_ip();
    char s[32];
    ns_ip_str(local_ip, s, sizeof s);
    NSAY("DirectPlay over UDP: this computer is %s, sessions on port %u", s, base_port);
    ev_stack = galloc(64);
}

/* the thread that reads the sockets, from the first one opened (a game that never plays over the
   network never starts it) */
static void thread_start(void)
{
    static int started;
    if (started)
        return;
    started = 1;
    pthread_t t;
    if (pthread_create(&t, NULL, net_thread, NULL) != 0)
        NSAY("the network thread could not start");
}

/* waits (the lock held) until cond is true or ms pass; 1 if it came true */
static int wait_for(int (*cond)(DP *), DP *d, double ms)
{
    double end = now() + ms;
    while (!cond(d)) {
        double left = end - now();
        if (left <= 0)
            return 0;
        uint64_t ns = mono_ns();
        (void)ns;
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        long add = (long)(left < 50 ? left : 50) * 1000000L;
        ts.tv_nsec += add;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
        pthread_cond_timedwait(&CV, &L, &ts);
    }
    return 1;
}

/* ------------------------------------------------------------------ addresses */
/* the address blob: DPAID_TotalSize, the service provider, the host, the port */
static uint32_t make_address(uint8_t *b, const char *inet, uint16_t port)
{
    uint32_t n = 0, sl = (uint32_t)strlen(inet) + 1;
    memcpy(b + n, G_AID_TOTALSIZE, 16), put32(b + n + 16, 4), n += 20;
    uint32_t total_at = n;
    n += 4;
    memcpy(b + n, G_AID_SP, 16), put32(b + n + 16, 16), memcpy(b + n + 20, G_SP_TCPIP, 16), n += 36;
    memcpy(b + n, G_AID_INET, 16), put32(b + n + 16, sl), memcpy(b + n + 20, inet, sl), n += 20 + sl;
    memcpy(b + n, G_AID_INETPORT, 16), put32(b + n + 16, 2), b[n + 20] = (uint8_t)port, b[n + 21] = (uint8_t)(port >> 8), n += 22;
    put32(b + total_at, n);
    return n;
}

/* InitializeConnection's (or the lobby's) address: the host and port in it */
static void read_address(DP *d, const uint8_t *a, uint32_t size)
{
    d->inet[0] = 0;
    d->port = 0;
    uint32_t i = 0;
    while (i + 20 <= size) {
        uint32_t n = get32(a + i + 16);
        if (i + 20 + n > size)
            break;
        const uint8_t *v = a + i + 20;
        if (!memcmp(a + i, G_AID_INET, 16) && n) {
            uint32_t l = n < sizeof d->inet ? n : (uint32_t)sizeof d->inet - 1;
            memcpy(d->inet, v, l);
            d->inet[l] = 0;
        } else if (!memcmp(a + i, G_AID_INETPORT, 16) && n >= 2 && !port_forced) {
            d->port = (uint16_t)(v[0] | v[1] << 8);
        }
        i += 20 + n;
    }
}

/* ------------------------------------------------------------------ opening a session */
static int joined(DP *d) { return d->join_state >= 2; }

static uint32_t open_create(DP *d, uint32_t desc)
{
    if (d->in_session)
        return DPERR_ALREADYINITIALIZED;
    uint16_t port = d->port ? d->port : base_port;
    if (d->sock >= 0) {
        ns_close(d->sock);
        d->sock = -1;
    }
    if (ensure_socket(d, port) != 0) {
        NSAY("cannot host: UDP port %u is in use (another session on this computer?)", port);
        return DPERR_CANTCREATESESSION;
    }
    d->host = 1;
    d->in_session = 1;
    session_on(1);
    d->lost = 0;
    d->sflags = R32(desc + 4);
    memcpy(d->instance, gptr(desc + 8), 16);
    if (!memcmp(d->instance, G_NULL, 16))
        for (int i = 0; i < 4; i++)
            put32(d->instance + 4 * i, random32());
    memcpy(gptr(desc + 8), d->instance, 16);
    memcpy(d->app, gptr(desc + 0x18), 16);
    d->maxp = R32(desc + 0x28);
    snprintf(d->sname, sizeof d->sname, "%s", R32(desc + 0x30) ? gstr(R32(desc + 0x30)) : "");
    for (int i = 0; i < 4; i++)
        d->user[i] = R32(desc + 0x40 + 4 * (uint32_t)i);
    d->next_id = 0x00a10000u + (random32() & 0xff00u);
    char s[32];
    ns_ip_str(local_ip, s, sizeof s);
    NSAY("hosting \"%s\" for up to %u players: others join %s (port %u)", d->sname, d->maxp, s, port);
    return DP_OK;
}

static uint32_t open_join(DP *d, uint32_t desc, int any)
{
    if (d->in_session)
        return DPERR_ALREADYINITIALIZED;
    if (ensure_socket(d, 0) != 0)
        return DPERR_NOCONNECTION;
    uint32_t ip = 0;
    uint16_t port = 0;
    int have = 0;
    if (!any && desc) {               /* the session picked from the enumeration */
        for (int i = 0; i < MAX_FOUND; i++)
            if (d->found[i].seen > 0 && !memcmp(d->found[i].instance, gptr(desc + 8), 16)) {
                ip = d->found[i].ip;
                port = d->found[i].port;
                have = 1;
                break;
            }
    }
    if (!have && target(d, &ip, &port) == 0)
        have = 1;
    if (!have) {
        NSAY("cannot join: no host address (\"%s\")", d->inet);
        return DPERR_NOSESSIONS;
    }
    char s[32];
    ns_ip_str(ip, s, sizeof s);
    NSAY("joining %s:%u", s, port);
    d->join_nonce = random32();
    d->join_state = 1;
    uint8_t b[20];
    put32(b, d->join_nonce);
    memcpy(b + 4, desc ? (const void *)gptr(desc + 8) : (const void *)G_NULL, 16);
    for (int tries = 0; tries < 12 && d->join_state == 1; tries++) {
        send_raw(d, ip, port, P_JOIN, 0, b, 20);
        wait_for(joined, d, 500);
    }
    if (d->join_state != 2) {
        uint32_t hr = d->join_state == 3 ? d->join_hr : DPERR_NOSESSIONS;
        NSAY("%s", d->join_state == 3 ? "the host refused (the session is full or closed)" : "no answer from the host");
        d->join_state = 0;
        return hr;
    }
    d->in_session = 1;
    session_on(1);
    d->host = 0;
    d->lost = 0;
    NSAY("joined \"%s\"", d->sname);
    return DP_OK;
}

/* ------------------------------------------------------------------ IDirectPlay4A */
static ComClass dp_class, lobby_class;
static DP *new_dp(void);

static DP *dp_of(CPU *c) { return com_host(ARG(0)); }

METHOD(dp_QueryInterface, 3)
{
    DP *d = dp_of(c);
    uint32_t iid = ARG(1), out = ARG(2);
    if (!out)
        return DPERR_INVALIDPARAMS;
    if (gguid(iid, G_IID_DP4A) || gguid(iid, G_IID_DP4) || gguid(iid, G_IID_IUNKNOWN)) {
        pthread_mutex_lock(&L);
        d->refs++;
        pthread_mutex_unlock(&L);
        W32(out, d->obj);
        return 0;
    }
    W32(out, 0);
    return E_NOINTERFACE_;
}

METHOD(dp_AddRef, 1)
{
    DP *d = dp_of(c);
    pthread_mutex_lock(&L);
    uint32_t r = (uint32_t)++d->refs;
    pthread_mutex_unlock(&L);
    return r;
}

METHOD(dp_Release, 1)
{
    DP *d = dp_of(c);
    pthread_mutex_lock(&L);
    int r = --d->refs;
    if (r == 0) {
        session_close(d);
        for (int i = 0; i < 16; i++)
            if (dps[i] == d)
                dps[i] = NULL;
    }
    pthread_mutex_unlock(&L);
    /* (the host record stays: the program's object still points at it, and a stray call after
       the last Release finds it closed rather than freed) */
    return (uint32_t)(r < 0 ? 0 : r);
}

METHOD(dp_Close, 1)
{
    DP *d = dp_of(c);
    pthread_mutex_lock(&L);
    session_close(d);
    pthread_mutex_unlock(&L);
    return DP_OK;
}

/* CreatePlayer(lpidPlayer, lpPlayerName, hEvent, lpData, dwDataSize, dwFlags) */
METHOD(dp_CreatePlayer, 7)
{
    DP *d = dp_of(c);
    uint32_t pid = ARG(1), pname = ARG(2), ev = ARG(3), flags = ARG(6);
    char name[64] = "";
    if (pname && R32(pname + 8))
        snprintf(name, sizeof name, "%s", gstr(R32(pname + 8)));
    if (!pid)
        return DPERR_INVALIDPARAMS;
    pthread_mutex_lock(&L);
    uint32_t hr = DP_OK, id = 0;
    if (!d->in_session || d->lost) {
        hr = DPERR_NOCONNECTION;
    } else if (d->host) {
        id = host_add_player(d, -1, flags, name, ev);
        if (!id) hr = DPERR_CANTCREATEPLAYER;
    } else {
        d->create_req = random32();
        d->create_state = 1;
        uint8_t b[80];
        int n = 0;
        b[n++] = I_CREATE;
        put32(b + n, d->create_req), n += 4;
        put32(b + n, flags), n += 4;
        add_name(b, &n, name);
        peer_inner(d, &d->peers[0], b, (uint32_t)n, 1);
        double end = now() + 8000;
        while (d->create_state == 1 && d->peers[0].used && now() < end) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 50000000L;
            if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
            pthread_cond_timedwait(&CV, &L, &ts);
        }
        if (d->create_state == 2 && d->create_id) {
            id = d->create_id;
            int i;
            for (i = 0; i < MAX_PLAYERS && d->players[i].used; i++)
                ;
            if (i < MAX_PLAYERS) {
                Player *pl = &d->players[i];
                memset(pl, 0, sizeof *pl);
                pl->used = 1;
                pl->id = id;
                pl->flags = flags;
                pl->local = 1;
                pl->peer = -1;
                pl->event = ev;
                snprintf(pl->name, sizeof pl->name, "%s", name);
            }
            NSAY("player %x (%s) created", id, name);
        } else {
            hr = d->create_state == 2 ? DPERR_CANTCREATEPLAYER : DPERR_TIMEOUT;
        }
        d->create_state = 0;
    }
    pthread_mutex_unlock(&L);
    if (hr == DP_OK)
        W32(pid, id);
    return hr;
}

METHOD(dp_DestroyPlayer, 2)
{
    DP *d = dp_of(c);
    uint32_t id = ARG(1);
    pthread_mutex_lock(&L);
    int i = player_index(d, id);
    uint32_t hr = DP_OK;
    if (i < 0 || !d->players[i].local) {
        hr = DPERR_INVALIDPLAYER;
    } else if (d->host) {
        host_remove_player(d, i);
    } else {
        d->players[i].used = 0;
        if (d->peers[0].used) {
            uint8_t b[5] = {I_DESTROY};
            put32(b + 1, id);
            peer_inner(d, &d->peers[0], b, 5, 1);
        }
    }
    pthread_mutex_unlock(&L);
    return hr;
}

/* EnumPlayers(lpguidInstance, lpEnumPlayersCallback2, lpContext, dwFlags):
   callback(dpId, dwPlayerType, lpName, dwFlags, lpContext) */
METHOD(dp_EnumPlayers, 5)
{
    DP *d = dp_of(c);
    uint32_t cb = ARG(2), ctx = ARG(3);
    uint32_t ids[MAX_PLAYERS], fl[MAX_PLAYERS];
    char names[MAX_PLAYERS][64];
    int n = 0;
    pthread_mutex_lock(&L);
    for (int i = 0; i < MAX_PLAYERS; i++)
        if (d->players[i].used) {
            ids[n] = d->players[i].id;
            fl[n] = (d->players[i].local ? DPPLAYER_LOCAL : 0) | (d->players[i].flags & DPPLAYER_SERVERPLAYER);
            memcpy(names[n], d->players[i].name, 64);
            n++;
        }
    pthread_mutex_unlock(&L);
    if (!cb)
        return DPERR_INVALIDPARAMS;
    for (int i = 0; i < n; i++) {
        uint32_t nm = d->scratch + 0x100, str = d->scratch + 0x120;
        gstrncpy(str, names[i], 64);
        W32(nm, 0x10), W32(nm + 4, 0), W32(nm + 8, str), W32(nm + 12, 0);
        if (!guest_call(c, cb, 5, ids[i], 1u, nm, fl[i], ctx))
            break;
    }
    return DP_OK;
}

/* EnumSessions(lpsd, dwTimeout, lpEnumSessionsCallback2, lpContext, dwFlags) */
static uint32_t enum_send(DP *d)
{
    if (ensure_socket(d, 0) != 0)
        return DPERR_NOCONNECTION;
    uint8_t b[16];
    memcpy(b, d->app, 16);
    uint16_t port = d->port ? d->port : base_port;
    uint32_t ip;
    uint16_t tport;
    if (d->inet[0] && target(d, &ip, &tport) == 0)
        send_raw(d, ip, tport, P_ENUM, 0, b, 16);
    send_raw(d, 0xffffffffu, port, P_ENUM, 0, b, 16);
    send_raw(d, 0x7f000001u, port, P_ENUM, 0, b, 16);
    if (local_ip)
        send_raw(d, local_ip | 0xffu, port, P_ENUM, 0, b, 16);
    d->enum_sent = now();
    return DP_OK;
}

static int never(DP *d) { (void)d; return 0; }

METHOD(dp_EnumSessions, 6)
{
    DP *d = dp_of(c);
    uint32_t sd = ARG(1), timeout = ARG(2), cb = ARG(3), ctx = ARG(4), flags = ARG(5);
    if (flags & DPENUMSESSIONS_STOPASYNC)
        return DP_OK;
    if (!cb)
        return DPERR_INVALIDPARAMS;
    Found list[MAX_FOUND];
    int n = 0;
    pthread_mutex_lock(&L);
    if (sd)
        memcpy(d->app, gptr(sd + 0x18), 16);
    uint32_t hr = DP_OK;
    if (!(flags & DPENUMSESSIONS_ASYNC) || now() - d->enum_sent > 400)
        hr = enum_send(d);
    if (hr == DP_OK && !(flags & DPENUMSESSIONS_ASYNC))
        wait_for(never, d, timeout ? (timeout < 5000 ? timeout : 5000) : 1500);
    double t = now();
    for (int i = 0; i < MAX_FOUND; i++)
        if (d->found[i].seen > 0 && t - d->found[i].seen < 6000 &&
            (!memcmp(d->app, G_NULL, 16) || !memcmp(d->found[i].app, d->app, 16)))
            list[n++] = d->found[i];
    pthread_mutex_unlock(&L);
    if (hr != DP_OK)
        return hr;
    uint32_t desc = d->scratch, name = d->scratch + 0x60, tmo = d->scratch + 0xf0;
    for (int i = 0; i < n; i++) {
        memset(gptr(desc), 0, 0x50);
        W32(desc, 0x50);
        W32(desc + 4, list[i].flags);
        memcpy(gptr(desc + 8), list[i].instance, 16);
        memcpy(gptr(desc + 0x18), list[i].app, 16);
        W32(desc + 0x28, list[i].maxp);
        W32(desc + 0x2c, list[i].curp);
        gstrncpy(name, list[i].name, 32);
        W32(desc + 0x30, name);
        for (int u = 0; u < 4; u++)
            W32(desc + 0x40 + 4 * (uint32_t)u, list[i].user[u]);
        W32(tmo, timeout);
        if (!guest_call(c, cb, 4, desc, tmo, 0u, ctx))
            return DP_OK;
    }
    W32(tmo, timeout);
    guest_call(c, cb, 4, 0u, tmo, DPESC_TIMEDOUT, ctx);
    return DP_OK;
}

static void fill_caps(DP *d, uint32_t caps)
{
    uint32_t size = R32(caps);
    if (size < 0x28)
        return;
    memset(gptr(caps + 4), 0, 0x24);
    W32(caps + 4, DPCAPS_GUARANTEEDOPTIMIZED | DPCAPS_GUARANTEEDSUPPORTED | DPCAPS_ASYNCSUPPORTED |
                  DPCAPS_SENDPRIORITYSUPPORTED | (d->host ? DPCAPS_ISHOST : 0));
    W32(caps + 8, 65000);       /* dwMaxBufferSize */
    W32(caps + 0x10, MAX_PLAYERS);
    W32(caps + 0x14, 1000);     /* dwHundredBaud: 100 kbit/s */
    W32(caps + 0x18, 50);       /* dwLatency */
    W32(caps + 0x1c, 4);        /* dwMaxLocalPlayers */
    W32(caps + 0x20, HDR + 17); /* dwHeaderLength */
    W32(caps + 0x24, (uint32_t)PEER_TIMEOUT_MS);
}

METHOD(dp_GetCaps, 3)
{
    DP *d = dp_of(c);
    if (!ARG(1))
        return DPERR_INVALIDPARAMS;
    fill_caps(d, ARG(1));
    return DP_OK;
}

METHOD(dp_GetPlayerCaps, 4)
{
    DP *d = dp_of(c);
    if (!ARG(2))
        return DPERR_INVALIDPARAMS;
    fill_caps(d, ARG(2));
    return DP_OK;
}

METHOD(dp_GetMessageCount, 3)
{
    DP *d = dp_of(c);
    if (!ARG(2))
        return DPERR_INVALIDPARAMS;
    pthread_mutex_lock(&L);
    uint32_t n = 0;
    for (Msg *m = d->qhead; m; m = m->next)
        n += !ARG(1) || m->to == ARG(1);
    pthread_mutex_unlock(&L);
    W32(ARG(2), n);
    return DP_OK;
}

/* GetPlayerAddress(idPlayer, lpData, lpdwDataSize): the computer it plays on */
METHOD(dp_GetPlayerAddress, 4)
{
    DP *d = dp_of(c);
    uint32_t id = ARG(1), data = ARG(2), psize = ARG(3);
    if (!psize)
        return DPERR_INVALIDPARAMS;
    pthread_mutex_lock(&L);
    int i = player_index(d, id);
    uint32_t ip = 0;
    uint16_t port = d->port ? d->port : base_port;
    if (i < 0) {
        pthread_mutex_unlock(&L);
        return DPERR_INVALIDPLAYER;
    }
    if (d->players[i].local)
        ip = local_ip;
    else if (d->players[i].peer >= 0 && d->peers[d->players[i].peer].used)
        ip = d->peers[d->players[i].peer].ip, port = d->host ? d->peers[d->players[i].peer].port : port;
    pthread_mutex_unlock(&L);
    char s[32];
    ns_ip_str(ip, s, sizeof s);
    uint8_t b[256];
    uint32_t n = make_address(b, s, port);
    uint32_t have = R32(psize);
    W32(psize, n);
    if (!data || have < n)
        return DPERR_BUFFERTOOSMALL;
    memcpy(gptr(data), b, n);
    return DP_OK;
}

/* GetSessionDesc(lpData, lpdwDataSize): the description, its name after it */
METHOD(dp_GetSessionDesc, 3)
{
    DP *d = dp_of(c);
    uint32_t data = ARG(1), psize = ARG(2);
    if (!psize)
        return DPERR_INVALIDPARAMS;
    pthread_mutex_lock(&L);
    if (!d->in_session) {
        pthread_mutex_unlock(&L);
        return DPERR_NOCONNECTION;
    }
    uint32_t need = 0x50 + (uint32_t)strlen(d->sname) + 1, have = R32(psize);
    W32(psize, need);
    if (!data || have < need) {
        pthread_mutex_unlock(&L);
        return DPERR_BUFFERTOOSMALL;
    }
    memset(gptr(data), 0, 0x50);
    W32(data, 0x50);
    W32(data + 4, d->sflags);
    memcpy(gptr(data + 8), d->instance, 16);
    memcpy(gptr(data + 0x18), d->app, 16);
    W32(data + 0x28, d->maxp);
    W32(data + 0x2c, (uint32_t)player_count(d));
    gstrncpy(data + 0x50, d->sname, (uint32_t)strlen(d->sname) + 1);
    W32(data + 0x30, data + 0x50);
    for (int i = 0; i < 4; i++)
        W32(data + 0x40 + 4 * (uint32_t)i, d->user[i]);
    pthread_mutex_unlock(&L);
    return DP_OK;
}

METHOD(dp_Initialize, 2) { return DPERR_ALREADYINITIALIZED; }

/* Open(lpsd, dwFlags) */
METHOD(dp_Open, 3)
{
    DP *d = dp_of(c);
    uint32_t sd = ARG(1), flags = ARG(2);
    if (!sd)
        return DPERR_INVALIDPARAMS;
    pthread_mutex_lock(&L);
    uint32_t hr = flags & DPOPEN_CREATE ? open_create(d, sd) : open_join(d, sd, 0);
    pthread_mutex_unlock(&L);
    return hr;
}

/* Receive(lpidFrom, lpidTo, dwFlags, lpData, lpdwDataSize) */
METHOD(dp_Receive, 6)
{
    DP *d = dp_of(c);
    uint32_t pfrom = ARG(1), pto = ARG(2), flags = ARG(3), data = ARG(4), psize = ARG(5);
    if (!psize)
        return DPERR_INVALIDPARAMS;
    pthread_mutex_lock(&L);
    Msg *m = d->qhead, *prev = NULL;
    for (; m; prev = m, m = m->next) {
        if ((flags & DPRECEIVE_TOPLAYER) && pto && m->to != R32(pto))
            continue;
        if ((flags & DPRECEIVE_FROMPLAYER) && pfrom && m->from != R32(pfrom))
            continue;
        break;
    }
    if (!m) {
        pthread_mutex_unlock(&L);
        return DPERR_NOMESSAGES;
    }
    uint32_t have = R32(psize);
    W32(psize, m->len);
    if (!data || have < m->len) {
        pthread_mutex_unlock(&L);
        return DPERR_BUFFERTOOSMALL;
    }
    memcpy(gptr(data), m->data, m->len);
    if (netlog > 1 && !(flags & DPRECEIVE_PEEK)) {
        char h[100];
        NLOG("recv %x -> %x, %u bytes: %s", m->from, m->to, m->len, hexstr(m->data, m->len, h, sizeof h));
    }
    if (pfrom) W32(pfrom, m->from);
    if (pto) W32(pto, m->to);
    if (!(flags & DPRECEIVE_PEEK)) {
        if (prev) prev->next = m->next; else d->qhead = m->next;
        if (d->qtail == m) d->qtail = prev;
        d->qcount--;
        d->qbytes -= m->len;
        free(m);
    }
    pthread_mutex_unlock(&L);
    return DP_OK;
}

static uint32_t do_send(DP *d, uint32_t from, uint32_t to, uint32_t flags, uint32_t data, uint32_t len,
                        uint32_t prio, uint32_t timeout, uint32_t ctx, uint32_t pmsgid)
{
    if (!data && len)
        return DPERR_INVALIDPARAMS;
    pthread_mutex_lock(&L);
    if (!d->in_session || d->lost) {
        pthread_mutex_unlock(&L);
        return d->lost ? DPERR_CONNECTIONLOST : DPERR_NOCONNECTION;
    }
    int g = (flags & DPSEND_GUARANTEED) != 0;
    const uint8_t *bytes = (const uint8_t *)gptr(data);
    int ti = player_index(d, to);
    if (to != DPID_ALLPLAYERS && ti < 0 && d->host) {
        pthread_mutex_unlock(&L);
        return DPERR_INVALIDPLAYER;
    }
    if (d->host) {
        route_app(d, -1, from, to, bytes, len, g);
    } else {
        for (int i = 0; i < MAX_PLAYERS; i++)        /* this computer's other players */
            if (d->players[i].used && d->players[i].local && d->players[i].id != from &&
                (to == DPID_ALLPLAYERS || to == d->players[i].id))
                enqueue(d, from, d->players[i].id, bytes, len);
        if ((to == DPID_ALLPLAYERS || ti < 0 || !d->players[ti].local) && d->peers[0].used)
            peer_app(d, &d->peers[0], from, to, bytes, len, g);
    }
    uint32_t id = ++d->msgid ? d->msgid : ++d->msgid;
    if (pmsgid)
        W32(pmsgid, id);
    if ((flags & DPSEND_ASYNC) && !(flags & DPSEND_NOSENDCOMPLETEMSG)) {
        uint8_t m[0x28];
        memset(m, 0, sizeof m);
        put32(m, DPSYS_SENDCOMPLETE);
        put32(m + 4, from);
        put32(m + 8, to);
        put32(m + 0xc, flags);
        put32(m + 0x10, prio);
        put32(m + 0x14, timeout);
        put32(m + 0x18, ctx);
        put32(m + 0x1c, id);
        put32(m + 0x20, DP_OK);
        put32(m + 0x24, 0);
        if (player_index(d, from) >= 0)
            enqueue(d, DPID_SYSMSG, from, m, sizeof m);
    }
    pthread_mutex_unlock(&L);
    if (netlog > 1) {
        char h[100];
        NLOG("send %x -> %x, %u bytes%s: %s", from, to, len, g ? ", guaranteed" : "", hexstr(bytes, len, h, sizeof h));
    } else if (netlog)
        NLOG("send %x -> %x, %u bytes%s", from, to, len, g ? ", guaranteed" : "");
    return flags & DPSEND_ASYNC ? DPERR_PENDING : DP_OK;
}

METHOD(dp_Send, 6)
{
    return do_send(dp_of(c), ARG(1), ARG(2), ARG(3), ARG(4), ARG(5), 0, 0, 0, 0);
}

/* SendEx(idFrom, idTo, dwFlags, lpData, dwDataSize, dwPriority, dwTimeout, lpContext, lpdwMsgID) */
METHOD(dp_SendEx, 10)
{
    return do_send(dp_of(c), ARG(1), ARG(2), ARG(3), ARG(4), ARG(5), ARG(6), ARG(7), ARG(8), ARG(9));
}

/* SetSessionDesc(lpsd, dwFlags): the host changes what others see of it */
METHOD(dp_SetSessionDesc, 3)
{
    DP *d = dp_of(c);
    uint32_t sd = ARG(1);
    if (!sd)
        return DPERR_INVALIDPARAMS;
    pthread_mutex_lock(&L);
    if (d->host && d->in_session) {
        d->sflags = R32(sd + 4);
        d->maxp = R32(sd + 0x28);
        if (R32(sd + 0x30))
            snprintf(d->sname, sizeof d->sname, "%s", gstr(R32(sd + 0x30)));
        for (int i = 0; i < 4; i++)
            d->user[i] = R32(sd + 0x40 + 4 * (uint32_t)i);
    }
    pthread_mutex_unlock(&L);
    return DP_OK;
}

/* EnumConnections(lpguidApplication, lpEnumCallback, lpContext, dwFlags):
   callback(lpguidSP, lpConnection, dwConnectionSize, lpName, dwFlags, lpContext) */
METHOD(dp_EnumConnections, 5)
{
    DP *d = dp_of(c);
    uint32_t cb = ARG(2), ctx = ARG(3);
    if (!cb)
        return DPERR_INVALIDPARAMS;
    uint32_t sp = d->scratch + 0x140, conn = d->scratch + 0x160, nm = d->scratch + 0x200,
             str = d->scratch + 0x210;
    memcpy(gptr(sp), G_SP_TCPIP, 16);
    uint8_t b[256];
    uint32_t n = make_address(b, "", 0);
    /* (just the provider, as Windows gives it: no host, no port) */
    n = 20 + 4 + 36;
    put32(b + 20, n);
    memcpy(gptr(conn), b, n);
    gstrncpy(str, "Internet TCP/IP Connection For DirectPlay", 64);
    W32(nm, 0x10), W32(nm + 4, 0), W32(nm + 8, str), W32(nm + 12, 0);
    guest_call(c, cb, 6, sp, conn, n, nm, 0u, ctx);
    return DP_OK;
}

/* InitializeConnection(lpConnection, dwFlags) */
METHOD(dp_InitializeConnection, 3)
{
    DP *d = dp_of(c);
    uint32_t a = ARG(1);
    if (!a)
        return DPERR_INVALIDPARAMS;
    pthread_mutex_lock(&L);
    uint32_t hr = DP_OK;
    if (d->in_session) {
        hr = DPERR_ALREADYINITIALIZED;
    } else {
        uint32_t size = 0;
        /* (its size: DPAID_TotalSize when it leads; else read up to a sane length) */
        if (!memcmp(gptr(a), G_AID_TOTALSIZE, 16))
            size = R32(a + 20);
        if (size < 20 || size > 1024)
            size = 512;
        uint8_t b[1024];
        memcpy(b, gptr(a), size);
        read_address(d, b, size);
        NLOG("InitializeConnection: \"%s\" port %u", d->inet, d->port);
    }
    pthread_mutex_unlock(&L);
    return hr;
}

/* GetMessageQueue(idFrom, idTo, dwFlags, lpdwNumMsgs, lpdwNumBytes) */
METHOD(dp_GetMessageQueue, 6)
{
    DP *d = dp_of(c);
    uint32_t flags = ARG(3), pn = ARG(4), pb = ARG(5);
    uint32_t n = 0, bytes = 0;
    pthread_mutex_lock(&L);
    if (flags & DPMESSAGEQUEUE_RECEIVE) {
        n = d->qcount;
        bytes = d->qbytes;
    } else {
        for (int k = 0; k < MAX_PEERS; k++)
            if (d->peers[k].used) {
                n += (uint32_t)d->peers[k].nunacked;
                bytes += d->peers[k].unacked_bytes;
            }
    }
    pthread_mutex_unlock(&L);
    if (pn) W32(pn, n);
    if (pb) W32(pb, bytes);
    return DP_OK;
}

/* (sent at once: nothing waits to be cancelled) */
METHOD(dp_CancelMessage, 3) { return DP_OK; }
METHOD(dp_CancelPriority, 4) { return DP_OK; }

METHOD(dp_GetPlayerFlags, 3)
{
    DP *d = dp_of(c);
    if (!ARG(2))
        return DPERR_INVALIDPARAMS;
    pthread_mutex_lock(&L);
    int i = player_index(d, ARG(1));
    uint32_t f = i < 0 ? 0 : (d->players[i].local ? DPPLAYER_LOCAL : 0) | (d->players[i].flags & DPPLAYER_SERVERPLAYER);
    pthread_mutex_unlock(&L);
    if (i < 0)
        return DPERR_INVALIDPLAYER;
    W32(ARG(2), f);
    return DP_OK;
}

/* the rest: groups, data, names, security, chat (1NSANE uses none) */
#define DP_STUB(name, n) METHOD(dp_##name, n) { LOG(LOG_ALWAYS, "IDirectPlay4A::" #name ": not available"); return DPERR_UNSUPPORTED; }
DP_STUB(AddPlayerToGroup, 3)
DP_STUB(CreateGroup, 6)
DP_STUB(DeletePlayerFromGroup, 3)
DP_STUB(DestroyGroup, 2)
DP_STUB(EnumGroupPlayers, 6)
DP_STUB(EnumGroups, 5)
DP_STUB(GetGroupData, 5)
DP_STUB(GetGroupName, 4)
DP_STUB(GetPlayerData, 5)
DP_STUB(GetPlayerName, 4)
DP_STUB(SetGroupData, 5)
DP_STUB(SetGroupName, 4)
DP_STUB(SetPlayerData, 5)
DP_STUB(SetPlayerName, 4)
DP_STUB(AddGroupToGroup, 3)
DP_STUB(CreateGroupInGroup, 7)
DP_STUB(DeleteGroupFromGroup, 3)
DP_STUB(EnumGroupsInGroup, 6)
DP_STUB(GetGroupConnectionSettings, 5)
DP_STUB(SecureOpen, 5)
DP_STUB(SendChatMessage, 5)
DP_STUB(SetGroupConnectionSettings, 4)
DP_STUB(StartSession, 3)
DP_STUB(GetGroupFlags, 3)
DP_STUB(GetGroupParent, 3)
DP_STUB(GetPlayerAccount, 5)
DP_STUB(GetGroupOwner, 3)
DP_STUB(SetGroupOwner, 3)

static void (*const dp_methods[])(CPU *) = {
    dp_QueryInterface, dp_AddRef, dp_Release, dp_AddPlayerToGroup, dp_Close, dp_CreateGroup,
    dp_CreatePlayer, dp_DeletePlayerFromGroup, dp_DestroyGroup, dp_DestroyPlayer,
    dp_EnumGroupPlayers, dp_EnumGroups, dp_EnumPlayers, dp_EnumSessions, dp_GetCaps,
    dp_GetGroupData, dp_GetGroupName, dp_GetMessageCount, dp_GetPlayerAddress, dp_GetPlayerCaps,
    dp_GetPlayerData, dp_GetPlayerName, dp_GetSessionDesc, dp_Initialize, dp_Open, dp_Receive,
    dp_Send, dp_SetGroupData, dp_SetGroupName, dp_SetPlayerData, dp_SetPlayerName,
    dp_SetSessionDesc, dp_AddGroupToGroup, dp_CreateGroupInGroup, dp_DeleteGroupFromGroup,
    dp_EnumConnections, dp_EnumGroupsInGroup, dp_GetGroupConnectionSettings,
    dp_InitializeConnection, dp_SecureOpen, dp_SendChatMessage, dp_SetGroupConnectionSettings,
    dp_StartSession, dp_GetGroupFlags, dp_GetGroupParent, dp_GetPlayerAccount, dp_GetPlayerFlags,
    dp_GetGroupOwner, dp_SetGroupOwner, dp_SendEx, dp_GetMessageQueue, dp_CancelMessage,
    dp_CancelPriority,
};
static const char *const dp_names[] = {
    "QueryInterface", "AddRef", "Release", "AddPlayerToGroup", "Close", "CreateGroup",
    "CreatePlayer", "DeletePlayerFromGroup", "DestroyGroup", "DestroyPlayer",
    "EnumGroupPlayers", "EnumGroups", "EnumPlayers", "EnumSessions", "GetCaps",
    "GetGroupData", "GetGroupName", "GetMessageCount", "GetPlayerAddress", "GetPlayerCaps",
    "GetPlayerData", "GetPlayerName", "GetSessionDesc", "Initialize", "Open", "Receive",
    "Send", "SetGroupData", "SetGroupName", "SetPlayerData", "SetPlayerName",
    "SetSessionDesc", "AddGroupToGroup", "CreateGroupInGroup", "DeleteGroupFromGroup",
    "EnumConnections", "EnumGroupsInGroup", "GetGroupConnectionSettings",
    "InitializeConnection", "SecureOpen", "SendChatMessage", "SetGroupConnectionSettings",
    "StartSession", "GetGroupFlags", "GetGroupParent", "GetPlayerAccount", "GetPlayerFlags",
    "GetGroupOwner", "SetGroupOwner", "SendEx", "GetMessageQueue", "CancelMessage",
    "CancelPriority",
};
_Static_assert(sizeof dp_methods / sizeof *dp_methods == 53, "IDirectPlay4A has 53 methods");
_Static_assert(sizeof dp_names / sizeof *dp_names == 53, "and 53 names");

static DP *new_dp(void)
{
    net_start();
    DP *d = calloc(1, sizeof *d);
    if (!d)
        return NULL;
    if (!dp_class.vtbl)
        com_class_init(&dp_class, "IDirectPlay4A", 53, dp_methods, dp_names);
    d->refs = 1;
    d->sock = -1;
    d->scratch = galloc(0x400);
    d->obj = com_new(&dp_class, d);
    pthread_mutex_lock(&L);
    int slot = -1;
    for (int i = 0; i < 16; i++)
        if (!dps[i]) { slot = i; break; }
    if (slot >= 0)
        dps[slot] = d;
    pthread_mutex_unlock(&L);
    if (slot < 0)
        NSAY("too many DirectPlay objects: this one has no network");
    return d;
}

/* ------------------------------------------------------------------ IDirectPlayLobby3A */
typedef struct Lobby {
    uint32_t obj;
    int refs;
    int have;                      /* SetConnectionSettings was called */
    uint32_t flags;                /* DPLCONNECTION_CREATESESSION / JOINSESSION */
    uint8_t address[1024];
    uint32_t address_size;
    uint32_t sflags, maxp, user[4];
    uint8_t instance[16], app[16];
    char sname[32];
} Lobby;

static Lobby *lobby_of(CPU *c) { return com_host(ARG(0)); }

METHOD(lb_QueryInterface, 3)
{
    Lobby *l = lobby_of(c);
    uint32_t iid = ARG(1), out = ARG(2);
    if (!out)
        return DPERR_INVALIDPARAMS;
    if (gguid(iid, G_IID_LOBBY3A) || gguid(iid, G_IID_LOBBY3) || gguid(iid, G_IID_IUNKNOWN)) {
        l->refs++;
        W32(out, l->obj);
        return 0;
    }
    W32(out, 0);
    return E_NOINTERFACE_;
}

METHOD(lb_AddRef, 1) { return (uint32_t)++lobby_of(c)->refs; }
METHOD(lb_Release, 1)
{
    Lobby *l = lobby_of(c);
    return (uint32_t)(l->refs > 0 ? --l->refs : 0);
}

/* not started by a lobby program */
METHOD(lb_GetConnectionSettings, 4) { return DPERR_NOTLOBBIED; }

/* SetConnectionSettings(dwFlags, dwAppID, lpConn): what ConnectEx will do */
METHOD(lb_SetConnectionSettings, 4)
{
    Lobby *l = lobby_of(c);
    uint32_t conn = ARG(3);
    if (!conn || R32(conn) < 0x28)
        return DPERR_INVALIDPARAMS;
    l->have = 1;
    l->flags = R32(conn + 4);
    uint32_t sd = R32(conn + 8);
    if (sd) {
        l->sflags = R32(sd + 4);
        memcpy(l->instance, gptr(sd + 8), 16);
        memcpy(l->app, gptr(sd + 0x18), 16);
        l->maxp = R32(sd + 0x28);
        snprintf(l->sname, sizeof l->sname, "%s", R32(sd + 0x30) ? gstr(R32(sd + 0x30)) : "");
        for (int i = 0; i < 4; i++)
            l->user[i] = R32(sd + 0x40 + 4 * (uint32_t)i);
    }
    uint32_t a = R32(conn + 0x20), n = R32(conn + 0x24);
    l->address_size = a && n <= sizeof l->address ? n : 0;
    if (l->address_size)
        memcpy(l->address, gptr(a), l->address_size);
    return DP_OK;
}

/* CreateCompoundAddress(lpElements, dwElementCount, lpAddress, lpdwAddressSize):
   elements of {guidDataType, dwDataSize, lpData}, after a DPAID_TotalSize */
METHOD(lb_CreateCompoundAddress, 5)
{
    uint32_t el = ARG(1), count = ARG(2), out = ARG(3), psize = ARG(4);
    if (!el || !psize || count > 32)
        return DPERR_INVALIDPARAMS;
    uint32_t need = 24;
    for (uint32_t i = 0; i < count; i++)
        need += 20 + R32(el + 24 * i + 16);
    uint32_t have = R32(psize);
    W32(psize, need);
    if (!out || have < need)
        return DPERR_BUFFERTOOSMALL;
    uint32_t n = 0;
    memcpy(gptr(out), G_AID_TOTALSIZE, 16);
    W32(out + 16, 4);
    W32(out + 20, need);
    n = 24;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t e = el + 24 * i, sz = R32(e + 16), src = R32(e + 20);
        memcpy(gptr(out + n), gptr(e), 16);
        W32(out + n + 16, sz);
        if (sz && src)
            memcpy(gptr(out + n + 20), gptr(src), sz);
        else if (sz)
            memset(gptr(out + n + 20), 0, sz);
        n += 20 + sz;
    }
    return DP_OK;
}

/* ConnectEx(dwFlags, riid, lplpDP, pUnk): a DirectPlay object with the session hosted or joined
   as SetConnectionSettings said */
METHOD(lb_ConnectEx, 5)
{
    Lobby *l = lobby_of(c);
    uint32_t pp = ARG(3);
    if (!pp)
        return DPERR_INVALIDPARAMS;
    W32(pp, 0);
    if (!l->have)
        return DPERR_NOTLOBBIED;
    DP *d = new_dp();
    if (!d)
        return DPERR_GENERIC;
    pthread_mutex_lock(&L);
    read_address(d, l->address, l->address_size);
    uint32_t hr;
    if (l->flags & DPLCONNECTION_CREATESESSION) {
        uint32_t sd = d->scratch + 0x300;
        memset(gptr(sd), 0, 0x50);
        W32(sd, 0x50);
        W32(sd + 4, l->sflags);
        memcpy(gptr(sd + 8), l->instance, 16);
        memcpy(gptr(sd + 0x18), l->app, 16);
        W32(sd + 0x28, l->maxp);
        gstrncpy(d->scratch + 0x3c0, l->sname, 32);
        W32(sd + 0x30, d->scratch + 0x3c0);
        for (int i = 0; i < 4; i++)
            W32(sd + 0x40 + 4 * (uint32_t)i, l->user[i]);
        hr = open_create(d, sd);
    } else {
        memcpy(d->app, l->app, 16);
        hr = open_join(d, 0, 1);
    }
    pthread_mutex_unlock(&L);
    if (hr != DP_OK) {
        pthread_mutex_lock(&L);
        d->refs = 0;
        session_close(d);
        for (int i = 0; i < 16; i++)
            if (dps[i] == d)
                dps[i] = NULL;
        pthread_mutex_unlock(&L);
        return hr;
    }
    W32(pp, d->obj);
    return DP_OK;
}

#define LB_STUB(name, n) METHOD(lb_##name, n) { LOG(LOG_ALWAYS, "IDirectPlayLobby3A::" #name ": not available"); return DPERR_UNSUPPORTED; }
LB_STUB(Connect, 4)
LB_STUB(CreateAddress, 7)
LB_STUB(EnumAddress, 5)
LB_STUB(EnumAddressTypes, 5)
LB_STUB(EnumLocalApplications, 4)
LB_STUB(ReceiveLobbyMessage, 6)
LB_STUB(RunApplication, 5)
LB_STUB(SendLobbyMessage, 5)
LB_STUB(SetLobbyMessageEvent, 4)
LB_STUB(RegisterApplication, 3)
LB_STUB(UnregisterApplication, 3)
LB_STUB(WaitForConnectionSettings, 2)

static void (*const lb_methods[])(CPU *) = {
    lb_QueryInterface, lb_AddRef, lb_Release, lb_Connect, lb_CreateAddress, lb_EnumAddress,
    lb_EnumAddressTypes, lb_EnumLocalApplications, lb_GetConnectionSettings,
    lb_ReceiveLobbyMessage, lb_RunApplication, lb_SendLobbyMessage, lb_SetConnectionSettings,
    lb_SetLobbyMessageEvent, lb_CreateCompoundAddress, lb_ConnectEx, lb_RegisterApplication,
    lb_UnregisterApplication, lb_WaitForConnectionSettings,
};
static const char *const lb_names[] = {
    "QueryInterface", "AddRef", "Release", "Connect", "CreateAddress", "EnumAddress",
    "EnumAddressTypes", "EnumLocalApplications", "GetConnectionSettings",
    "ReceiveLobbyMessage", "RunApplication", "SendLobbyMessage", "SetConnectionSettings",
    "SetLobbyMessageEvent", "CreateCompoundAddress", "ConnectEx", "RegisterApplication",
    "UnregisterApplication", "WaitForConnectionSettings",
};
_Static_assert(sizeof lb_methods / sizeof *lb_methods == 19, "IDirectPlayLobby3A has 19 methods");
_Static_assert(sizeof lb_names / sizeof *lb_names == 19, "and 19 names");

/* ------------------------------------------------------------------ creation (ole32's CoCreateInstance) */
uint32_t port_cocreate(uint32_t clsid, uint32_t iid, uint32_t ppv)
{
    int dp = gguid(clsid, G_CLSID_DIRECTPLAY), lobby = gguid(clsid, G_CLSID_DIRECTPLAYLOBBY);
    if (!dp && !lobby)
        return REGDB_E_CLASSNOTREG_;
    if (!ppv)
        return DPERR_INVALIDPARAMS;
    W32(ppv, 0);
    if (deterministic && !getenv("INSANE_NET"))
        return REGDB_E_CLASSNOTREG_;      /* --test runs play as before: no DirectPlay */
    if (dp) {
        if (!gguid(iid, G_IID_DP4A) && !gguid(iid, G_IID_DP4) && !gguid(iid, G_IID_IUNKNOWN))
            return E_NOINTERFACE_;
        DP *d = new_dp();
        if (!d)
            return DPERR_GENERIC;
        W32(ppv, d->obj);
        return 0;
    }
    if (!gguid(iid, G_IID_LOBBY3A) && !gguid(iid, G_IID_LOBBY3) && !gguid(iid, G_IID_IUNKNOWN))
        return E_NOINTERFACE_;
    if (!lobby_class.vtbl)
        com_class_init(&lobby_class, "IDirectPlayLobby3A", 19, lb_methods, lb_names);
    Lobby *l = calloc(1, sizeof *l);
    if (!l)
        return DPERR_GENERIC;
    l->refs = 1;
    l->obj = com_new(&lobby_class, l);
    W32(ppv, l->obj);
    return 0;
}

/* hangwatch.c: whether the network's lock is free (1), held (0) */
int dplay_lock_free(void)
{
    if (pthread_mutex_trylock(&L) != 0)
        return 0;
    pthread_mutex_unlock(&L);
    return 1;
}

/* netai.c: a message of this port's own (not the game's) to every other computer of the session,
   not guaranteed: a client sends it to the host, which passes it on (inner_in, I_EXT); the host to
   all its clients. A copy of the game without it ignores it. */
void dplay_ext_send(const uint8_t *data, uint32_t len)
{
    if (len > 1000)
        return;
    uint8_t b[1 + 1000];
    b[0] = I_EXT;
    memcpy(b + 1, data, len);
    pthread_mutex_lock(&L);
    for (int i = 0; i < 16; i++) {
        DP *d = dps[i];
        if (!d || !d->in_session || d->lost)
            continue;
        for (int k = 0; k < MAX_PEERS; k++)
            if (d->peers[k].used && (d->host || k == 0))
                peer_inner(d, &d->peers[k], b, 1 + len, 0);
    }
    pthread_mutex_unlock(&L);
}
