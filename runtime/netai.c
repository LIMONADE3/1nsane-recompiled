/* AI opponents in network races (option "net_ai = 0..7", or INSANE_NET_AI): the host's game adds
   that many computer-driven cars to each network race it starts. 1NSANE's network game has no AI
   cars of its own; this builds them out of the pieces it has.

   How a network race is played (GOG Game.exe): every computer runs the whole race. The host runs a
   server (0x48xxxx-0x49xxxx) beside its own client; each client drives its own car (type 1 in the
   participant table 0x1c4d8d0, records of 0x4d8) and sends its state about 7 times a second
   (0x440530: message 0x12, the car's slot in byte 1); the server passes that on to the others as
   0x52 (0x48f420), where the car is a type 4 participant moved by those messages. Who is in which
   slot comes from the server's command 0x41 ("player <id> is in slot <n>", with the player's name,
   driver, car and colour: 0x46ae72 on the clients), sent through the server's own ordered, acknowledged
   stream (0x48db30).

   The AI cars are server players of the host's own client, so the server's tables, its relay and
   its race bookkeeping take them in as they do a player:
   - when the server starts a race (0x48d6c0), before it runs: for each AI car, a player record
     made as a join makes one (0x48e660 from the host player's record with another name, driver and
     car; 0x48e890; 0x48de50 for the host's client), and command 0x41 sent to everyone for it, with
     an id no computer has (0x7a1000xx), so every client, the host's own too, takes it as someone
     else's car (type 4);
   - when the host's race scene is set up (0x484dd0, as single player's opponents are already
     known there), those cars become AI cars on the host (type 2: driven by 0x4447d0/0x446420);
   - each time the host's client sends its own car's state (0x440530), it sends each AI car's too,
     as if that car were the host's (0x4c502c the car sent); the server passes it on to the others
     but not back to the host (its client's slot, +0x14, is the AI car's for the call), each AI
     car's in a queue place of its own (0x48f340);
   - a network race's step gives the AI's controls to the cars' physics only for this computer's
     player's car: the host's AI cars get theirs too (after it, 0x4425f0);
   - when the race ends (0x48d810), the server's player count goes back to the people.

   INSANE_NET_LOG=1 logs what is done (lines "netai: ..."). */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "runtime.h"
#include "options.h"
#include "funcs.h"
#include "opponents.h"

/* the server's tables (the host only) */
#define SRV_RUNNING     0x1ca5e78u      /* nonzero on the host: the server is up */
#define SRV_MY_ID       0x1ca6bacu      /* this computer's DirectPlay id (the host's client's) */
#define SRV_PLAYERS     0x21d6968u      /* players in the session */
#define SRV_PLAYER      0x21c7ad0u      /* their records, 0x1d0 each */
#define SRV_PLAYER_SIZE 0x1d0u
#define SRVP_NAME       0x20u
#define SRVP_STATUS     0xa0u           /* 7: ready (the lobby's statuses) */
#define SRV_CLIENTS     0x21d6964u      /* computers in the session */
#define SRV_CLIENT      0x21d5750u      /* their records, 0x44 each: +0 id, +0x14 their player's slot */
#define SRV_CLIENT_SIZE 0x44u
#define SRVC_SLOT       0x14u

#define F_PLAYER_BLOB   0x48e7b0u       /* (player, dst) -> length: a player's name, driver, car */
#define F_PLAYER_SET    0x48e660u       /* (player, blob): the record from such a blob */
#define F_NAME_UNIQUE   0x48e890u       /* (player): "(1)" added to a name already taken */
#define F_PLAYER_ADD    0x48de50u       /* (client, local number) -> the new player's slot */
#define F_SEND_ALL      0x48db30u       /* (length, message): ordered and acknowledged, to all */

/* every computer's race */
#define PART_TABLE      0x1c4d8d0u
#define PART_SIZE       0x4d8u
#define PART_COUNT      0x1c4248cu
#define PART_TYPE       0x24u           /* 1 this computer's player, 2 AI, 4 another computer's */
#define PART_ID         0x30u
#define PART_OBJECT     0xb8u           /* its physics object */
#define LOCAL_CAR       0x4c502cu       /* the slot of this computer's car */
#define STATE_SENT_AT   0x154a9d8u      /* 0x440530's last send (timeGetTime) */

/* the game's lists */
#define VEHICLE_COUNT   0x1bf7dacu
#define DRIVERS         0x1bd95f0u      /* 0x344 each: +0 name */
#define DRIVER_COUNT    0x1c54bb4u

#define F_AI_ENABLE     0x4444f0u       /* (slot): a type 2 car's AI switched on */
#define AI_ID           0x7a100000u     /* + the AI car's number: no DirectPlay id is like it */
#define MAX_CARS        16              /* people and AI cars in a race */

static int want;                        /* AI cars asked for */
static int netlog;
static int stop_fix = -1;               /* the player count to put back after the stop that follows the AI leaving */
static int humans = -1;                 /* the server's player count before the AI cars (-1: none added) */
static int ai_slot[MAX_CARS], ai_count;  /* the slots they got */
static uint32_t buf;                    /* program memory: a message being built */
static int (*prev_link_pool)(CPU *c);
static int (*prev_game_start)(CPU *c);
static int sending_ai;                  /* state_send_hook's own calls of 0x440530 */
static uint32_t phys_steps[16];           /* 0x4a21a0 calls per car */

#define ALOG(...) do { if (netlog) LOG(LOG_ALWAYS, "netai: " __VA_ARGS__); } while (0)

static uint32_t part(int s) { return PART_TABLE + (uint32_t)s * PART_SIZE; }
static int is_ai_id(uint32_t id) { return (id & 0xffffff00u) == AI_ID; }

/* the car list (relocated when fan content has made it longer): 0x40 bytes a car, +0x20 its file
   name, +0x30 its class letter, +0x38 its paint jobs, +0x3c locked, +0x3d not available */
#define CAR_SIZE        0x40u
#define CAR_FILE        0x20u
#define CAR_LETTER      0x30u
#define CAR_PAINTS      0x38u
#define CAR_LOCKED      0x3cu
#define CAR_UNAVAILABLE 0x3du
#define SKILL_VALUES    0x4c5fe0u       /* the five difficulties' skill, 0 to 99 */
#define SKILL           0x1c3f27cu      /* the AI's skill */
#define SKILL_DEFAULT   1               /* INTERMEDIATE, the game's own default */

enum { AI_FREE, AI_CLASS, AI_SAME };
static uint8_t used_car[4096];          /* cars an AI already has in this race */

static int ai_class_mode(void)
{
    const char *v = option_str("net_ai_class", "free");
    return !strcasecmp(v, "same") ? AI_SAME : !strcasecmp(v, "class") ? AI_CLASS : AI_FREE;
}

static int ai_skill_level(void)
{
    const char *v = option_str("net_ai_difficulty", "intermediate");
    static const char *const names[] = {"novice", "intermediate", "advanced", "expert", "insane"};
    for (int k = 0; k < 5; k++)
        if (!strcasecmp(v, names[k]))
            return k;
    return SKILL_DEFAULT;
}

/* the AI's skill for the race (the game sets it from the single-player difficulty) */
static void apply_skill(void)
{
    W32(SKILL, R32(SKILL_VALUES + 4u * (uint32_t)ai_skill_level()));
}

/* an AI car's car, by the host's own: "same" the host's car, "class" another of its class, "free"
   any (not the stock cars and the like, which no class holds). A car no other AI has while there
   are such. -1: none */
static int pick_vehicle(const char *host_car)
{
    int n = (int)R32(VEHICLE_COUNT), mine = -1;
    if (n > 4096)
        n = 4096;
    for (int v = 0; v < n && host_car; v++)
        if (!strcmp((const char *)gptr(reloc_cars + CAR_SIZE * (uint32_t)v + CAR_FILE), host_car)) {
            mine = v;
            break;
        }
    int mode = ai_class_mode();
    uint8_t letter = mine >= 0 ? (uint8_t)R8(reloc_cars + CAR_SIZE * (uint32_t)mine + CAR_LETTER) : 0;
    if (mode == AI_CLASS && (letter == 'o' || !letter))
        mode = AI_SAME;                 /* a stock car has no class to draw from */
    if (mode == AI_SAME && mine >= 0)
        return mine;
    int ok[4096], fresh[4096], k = 0, f = 0;
    for (int v = 0; v < n; v++) {
        uint32_t e = reloc_cars + CAR_SIZE * (uint32_t)v;
        uint8_t l = (uint8_t)R8(e + CAR_LETTER);
        if (R8(e + CAR_LOCKED) || R8(e + CAR_UNAVAILABLE) || (int32_t)R32(e + CAR_PAINTS) <= 0 || !R8(e + CAR_FILE))
            continue;
        if (mode == AI_CLASS ? l != letter : (l == 'o' || l == 'z' || !l))
            continue;
        ok[k++] = v;
        if (!used_car[v])
            fresh[f++] = v;
    }
    int v = f ? fresh[rand() % f] : k ? ok[rand() % k] : mine;
    if (v >= 0 && v < 4096)
        used_car[v] = 1;
    return v;
}

/* a blob as 0x48e7b0 writes them: name, driver, flags, car, colour, 32 bytes of set-up */
static uint32_t ai_blob(CPU *c, int k, uint32_t dst)
{
    uint32_t len = guest_call(c, F_PLAYER_BLOB, 2, 0u, dst + 512);    /* the host's player */
    const uint8_t *host = (const uint8_t *)gptr(dst + 512);
    if (len < 4 || len > 400)
        return 0;
    size_t name_len = strnlen((const char *)host, 64);
    const uint8_t *p = host + name_len + 1;                     /* driver, flags, car */
    uint8_t flags = p[1];
    const char *car = (const char *)p + 2;
    size_t car_len = strnlen(car, 64);
    const uint8_t *rest = (const uint8_t *)car + car_len + 1;   /* colour, set-up */

    int drivers = (int)R32(DRIVER_COUNT), d = drivers > 0 ? (k + 1) % drivers : 0;
    char name[32];
    const char *dn = drivers > 0 ? (const char *)gptr(DRIVERS + 0x344u * (uint32_t)d) : "";
    snprintf(name, sizeof name, "%.31s", dn);
    for (size_t l = strlen(name); l && (unsigned char)name[l - 1] <= ' '; )  /* (drivers.cfg's end their lines) */
        name[--l] = 0;
    if (!name[0] || strlen(name) >= 24)
        snprintf(name, sizeof name, "CPU %d", k + 1);
    int v = pick_vehicle(car);
    const char *vname = car;
    uint8_t colour = rest[0];
    if (v >= 0) {
        uint32_t e = reloc_cars + CAR_SIZE * (uint32_t)v;
        vname = (const char *)gptr(e + CAR_FILE);
        colour = (uint8_t)(rand() % (int)R32(e + CAR_PAINTS));
    }
    uint8_t *o = (uint8_t *)gptr(dst);
    size_t n = 0;
    memcpy(o + n, name, strlen(name) + 1), n += strlen(name) + 1;
    o[n++] = (uint8_t)d;
    o[n++] = flags;
    memcpy(o + n, vname, strlen(vname) + 1), n += strlen(vname) + 1;
    o[n++] = colour;
    memcpy(o + n, rest + 1, 32), n += 32;
    ALOG("AI car %d: \"%s\" (driver %d) in a %s, colour %u", k + 1, name, d, vname, colour);
    return (uint32_t)n;
}

static int host_client(void)
{
    uint32_t me = R32(SRV_MY_ID);
    for (int i = 0; i < (int)R32(SRV_CLIENTS) && i < 16; i++)
        if (R32(SRV_CLIENT + SRV_CLIENT_SIZE * (uint32_t)i) == me)
            return i;
    return -1;
}

/* the options: the number of AI cars (the lobby's AI CARS line, or INSANE_NET_AI), read when a race
   starts; with so many cars the bigger tables of opponents.c must be ready before it does (they move
   while the model and texture caches are empty, as the race loads) */
void netai_refresh(void)
{
    /* the lobby's AI CARS line sets the option and wins; the environment is the default without one */
    const char *e = getenv("INSANE_NET_AI"), *o = option_str("net_ai", NULL);
    want = atoi(o ? o : e ? e : "0");
    if (want < 0)
        want = 0;
    if (want > MAX_CARS - 1)
        want = MAX_CARS - 1;
    opponents_net_more(want >= 7);
}

/* the lobby's AI CARS line: the most the host can ask for with the people who are in */
int netai_max_ai(void)
{
    int m = MAX_CARS - (int)R32(SRV_PLAYERS);
    return m < 0 ? 0 : m > MAX_CARS - 1 ? MAX_CARS - 1 : m;
}

/* this computer hosts a session: the lobby shows the AI lines */
int netai_lobby_host(void)
{
    return R32(SRV_RUNNING) != 0;
}

/* 0x48d6c0: the server starts a race */
static int game_start_hook(CPU *c)
{
    stop_fix = -1;
    netai_refresh();
    if (humans >= 0 && ai_count > 0 && (int)R32(SRV_PLAYERS) == humans + ai_count) {
        ALOG("restart: %d AI car%s already in the session", ai_count, ai_count == 1 ? "" : "s");
        return 0;
    }
    ai_count = 0;
    memset(used_car, 0, sizeof used_car);
    int people = (int)R32(SRV_PLAYERS), hc = host_client();
    int n = want < MAX_CARS - people ? want : MAX_CARS - people;
    if (n <= 0 || hc < 0 || !R32(SRV_RUNNING)) {
        if (want > 0)
            ALOG("no AI cars (%d people, host client %d)", people, hc);
        return 0;
    }
    if (!buf)
        buf = galloc(1024);
    uint32_t cl = SRV_CLIENT + SRV_CLIENT_SIZE * (uint32_t)hc, own = R32(cl + SRVC_SLOT);
    uint32_t status = R32(SRV_PLAYER + SRVP_STATUS);
    humans = people;
    for (int k = 0; k < n; k++) {
        int slot = (int)R32(SRV_PLAYERS);
        uint32_t blob = buf + 0x20, len = ai_blob(c, k, blob);
        if (!len)
            break;
        guest_call(c, F_PLAYER_SET, 2, (uint32_t)slot, blob);
        guest_call(c, F_NAME_UNIQUE, 1, (uint32_t)slot);
        /* command 0x41 for it, as the server sends one for a player who joins */
        uint8_t *m = (uint8_t *)gptr(buf);
        memset(m, 0, 0x15);
        m[0] = 0x41;
        uint32_t id = AI_ID + (uint32_t)k;
        memcpy(m + 0xd, &id, 4);
        m[0x11] = 0;
        m[0x12] = 2;
        m[0x13] = (uint8_t)slot;
        m[0x14] = 0;
        uint32_t bl = guest_call(c, F_PLAYER_BLOB, 2, (uint32_t)slot, buf + 0x15);
        guest_call(c, F_SEND_ALL, 2, bl + 0x15, buf);
        guest_call(c, F_PLAYER_ADD, 2, (uint32_t)hc, (uint32_t)(k + 1));
        W32(cl + SRVC_SLOT, own);                       /* still the host's own */
        W32(SRV_PLAYER + SRV_PLAYER_SIZE * (uint32_t)slot + SRVP_STATUS, status);
        ai_slot[ai_count++] = slot;
        ALOG("slot %d: AI car %d (id %x, \"%s\")", slot, k + 1, id,
             (const char *)gptr(SRV_PLAYER + SRV_PLAYER_SIZE * (uint32_t)slot + SRVP_NAME));
    }
    LOG(LOG_ALWAYS, "netai: %d AI car%s in this race with %d %s", ai_count, ai_count == 1 ? "" : "s",
        people, people == 1 ? "person" : "people");
    return 0;
}

/* 0x48d810: the server's race ends and everyone is back in the lobby. The AI cars were added as
   players, so the others' lobbies would still list them (and the next race would count them): each
   leaves as a player does, the last first since the ones after it move up: 0x48dd60(slot, 0, 0)
   tells everyone with a 0x42, 0x48dfd0(slot) takes it out of the server's list. */
#define F_RAW_SEND 0x4846d0u
#define F_QUEUE_PUMP 0x48eca0u
#define F_PLAYER_LEAVES 0x48dd60u
#define F_PLAYER_REMOVE 0x48dfd0u
/* the server's message queues, for the log: free / waiting entries, the incoming ring */
static int srv_list_len(uint32_t head)
{
    int n = 0;
    while (head && n < 1000) { n++; head = R32(head + 0x24); }
    return n;
}

static void srv_state(char *out, size_t size)
{
    snprintf(out, size, "srv ring %u up %u tick %u clients %u players %u free %d queued %d | ", R32(0x21c7190u),
             R32(0x21d693cu), R8(0x21c79bcu), R32(SRV_CLIENTS), R32(SRV_PLAYERS), srv_list_len(R32(0x21cbc64u)),
             srv_list_len(R32(0x21c985cu)));
}

static int game_stop_hook(CPU *c)
{
    /* the game's own end-of-race code goes on to drop the players it knew of, one by one, after the
       first stop: with the AI cars already gone that takes the count below the real people
       (-1 with two) and the server then ignores the joiner's ready-up. Put the count right. */
    if (humans < 0 && stop_fix >= 0) {
        ALOG("players %d after the race, back to %d", (int)R32(SRV_PLAYERS), stop_fix);
        W32(SRV_PLAYERS, (uint32_t)stop_fix);
        stop_fix = -1;
    }
    /* a restart (the server's own stop-then-start, called from 0x48eaf4) goes on with the same people
       and the same cars: keep the AI cars in the session, the game does not set a race up again
       with different ones */
    if (R32(c->esp) == 0x48eaf9u && humans >= 0 && ai_count > 0) {
        ALOG("restart: the %d AI car%s stay", ai_count, ai_count == 1 ? "" : "s");
        return 0;
    }
    if (humans >= 0 && (int)R32(SRV_PLAYERS) == humans + ai_count) {
        /* removing the cars can stop the server inside this call, which comes back here: take what
           is needed now and leave nothing for that call to find */
        int h = humans, n = ai_count;
        humans = -1;
        ai_count = 0;
        /* the 0x42 carries the DirectPlay id of the player's computer, which for an AI car is the
           host's own: its own game took that for itself being sent away and closed the session.
           The message goes out with an id that is nobody's. */
        int hc = host_client();
        uint32_t cl = hc < 0 ? 0 : SRV_CLIENT + SRV_CLIENT_SIZE * (uint32_t)hc, dpid = cl ? R32(cl) : 0;
        for (int k = n - 1; k >= 0; k--) {
            if (cl)
                W32(cl, AI_ID + 0xffu);
            uint32_t rec = SRV_PLAYER + SRV_PLAYER_SIZE * (uint32_t)ai_slot[k];
            uint32_t flag = rec + 0x9c, kind = rec + 0x98, cidx = rec + 0x94;
            ALOG("AI leaving: slot %d notified %u client %d players %u", ai_slot[k], R32(flag), (int)R32(cidx),
                 R32(SRV_PLAYERS));
            uint32_t kb = R8(kind);
            W32(flag, 0);
            guest_call(c, F_PLAYER_LEAVES, 3, (uint32_t)ai_slot[k], 0u, 0u);
            if (R32(flag) != 1) {
                /* the game's queue turned it down: send the 0x42 by hand */
                if (!buf)
                    buf = galloc(1024);
                for (int i = 0; i < 0x19; i++)
                    W8(buf + (uint32_t)i, 0);
                W8(buf, 0x42);
                W32(buf + 0xe, AI_ID + 0xffu);
                W8(buf + 0x12, (uint8_t)kb);
                W8(buf + 0x13, (uint8_t)ai_slot[k]);
                for (int j = 0; j < (int)R32(SRV_CLIENTS); j++)
                    if (j != hc)
                        guest_call(c, F_RAW_SEND, 4, R32(SRV_CLIENT + SRV_CLIENT_SIZE * (uint32_t)j), 0x19u, buf, 0u);
                ALOG("AI leaving: slot %d sent by hand", ai_slot[k]);
            }
            if (cl)
                W32(cl, dpid);
            guest_call(c, F_PLAYER_REMOVE, 1, (uint32_t)ai_slot[k]);
        }
        /* the messages wait in the server's queue and go out a few at a time: the server shuts down
           right after this and the last would be lost. 0x48eca0(now) sends all that are waiting. */
        /* the pump also runs the server's own messages that are due (a restart waits there), which
           would stop and start the game inside this call: with the time they wait for at 0 none is due */
        uint32_t due = R32(0x21cbc60u);
        W32(0x21cbc60u, 0);
        guest_call(c, F_QUEUE_PUMP, 1, 0x7ffffff0u);
        W32(0x21cbc60u, due);
        ALOG("the race is over: the AI cars left, %u players", R32(SRV_PLAYERS));
        if ((int)R32(SRV_PLAYERS) != h)
            W32(SRV_PLAYERS, (uint32_t)h);
        stop_fix = h;
    }
    {
        char st[200];
        srv_state(st, sizeof st);
        ALOG("server after the race: %s", st);
    }
    humans = -1;
    ai_count = 0;
    return 0;
}

/* 0x48dfd0(slot): a player is taken out of the server's list (a person leaving, mid-race too) and
   the ones after it move up. With AI cars in the race their slots move with them and the people
   are one fewer, or after the race the count didn't match and the AI cars stayed in the lobby.
   Moving a record also sets its client's slot to the new place, and the AI cars' client is the
   host's: the host's own slot is put back. (The AI cars' own removal after the race comes with
   humans at -1 and is left alone.) */
static int player_remove_hook(CPU *c)
{
    int s = (int)R32(c->esp + 4);
    int track = humans >= 0 && ai_count > 0;
    int hc = track ? host_client() : -1;
    uint32_t cl = hc < 0 ? 0 : SRV_CLIENT + SRV_CLIENT_SIZE * (uint32_t)hc, own = cl ? R32(cl + SRVC_SLOT) : 0;
    F_0048dfd0_orig(c);
    if (!track)
        return 1;
    int hit = -1;
    for (int k = 0; k < ai_count; k++) {
        if (ai_slot[k] == s) hit = k;
        else if (ai_slot[k] > s) ai_slot[k]--;
    }
    if (hit >= 0) {
        for (int k = hit; k + 1 < ai_count; k++)
            ai_slot[k] = ai_slot[k + 1];
        ai_count--;
    } else if (humans > 0) {
        humans--;
    }
    if (cl)
        W32(cl + SRVC_SLOT, (int)own > s ? own - 1 : own);
    ALOG("slot %d left mid-race (%s): %d people, %d AI car%s, %u players", s, hit >= 0 ? "an AI car" : "a person",
         humans, ai_count, ai_count == 1 ? "" : "s", R32(SRV_PLAYERS));
    return 1;
}

/* 0x46ad30(message, ...): a client takes in the server's message. On 0x42 (a player left) in a race,
   0x46b2c3 moves the cars after the one leaving up a place (the participants, 0x1c4d8d0, and the
   remote cars' records, 0x1bf40a0) but not the AI's own data: each car's AI (0x155d490, 0x2100 bytes
   a car) and controls (0x155d308, 8 a car) stayed where they were, so on the host every AI car
   after the leaver was driven by the AI of the car before it, and they all stopped. They move up
   with their cars here. */
#define AI_DATA         0x155d490u
#define AI_DATA_SIZE    0x2100u
#define CONTROLS_SIZE   8u
static int net_message_hook(CPU *c)
{
    uint32_t m = ARG(0);
    if (!m || R8(m) != 0x42 || !R32(SRV_RUNNING) || !R32(0x21c70a4u)) {
        F_0046ad30_orig(c);
        return 1;
    }
    int n0 = (int)R32(PART_COUNT), s = R8(m + 0x13);
    F_0046ad30_orig(c);
    int n1 = (int)R32(PART_COUNT);
    if (n1 != n0 - 1 || s < 0 || s >= n0 || n0 > 16)
        return 1;
    for (int k = s; k + 1 < n0; k++) {
        memmove(gptr(AI_DATA + AI_DATA_SIZE * (uint32_t)k), gptr(AI_DATA + AI_DATA_SIZE * (uint32_t)(k + 1)), AI_DATA_SIZE);
        memmove(gptr(0x155d308u + CONTROLS_SIZE * (uint32_t)k), gptr(0x155d308u + CONTROLS_SIZE * (uint32_t)(k + 1)),
                CONTROLS_SIZE);
    }
    memset(gptr(AI_DATA + AI_DATA_SIZE * (uint32_t)(n0 - 1)), 0, AI_DATA_SIZE);
    memset(gptr(0x155d308u + CONTROLS_SIZE * (uint32_t)(n0 - 1)), 0, CONTROLS_SIZE);
    /* the AI routine (0x4447d0) finds a car's AI by its record's +0x2c (its slot when it was added,
       0x45c180), which moved with the record; other AI code goes by the slot: they agree again */
    for (int k = 0; k < n1; k++)
        W32(part(k) + 0x2c, (uint32_t)k);
    /* the slots an AI keeps: +0x88c the car it goes after (0x444380 picks it), +0x8dc the flag carrier
       (the flag modes): after the leaver one less, the leaver itself none (-1) */
    static const uint32_t refs[] = {0x88c, 0x8dc};
    for (int k = 0; k < n1; k++)
        for (unsigned r = 0; r < sizeof refs / sizeof *refs; r++) {
            uint32_t a = AI_DATA + AI_DATA_SIZE * (uint32_t)k + refs[r];
            int32_t v = (int32_t)R32(a);
            if (v == s)
                W32(a, 0xffffffffu);
            else if (v > s && v < n0)
                W32(a, (uint32_t)(v - 1));
        }
    /* Pointers into the records that moved (a car's target, +0x144, can be another car's record; the
       AI's own data points into them too): one into a record after the leaver now points a record
       down. The game does this only for the physics objects' own pointer back (0x46b46d). Looked for
       in the cars' records, the AI's data and the AI's current-car pointer (0x157e498). */
    static const struct { uint32_t base, stride; } moved[] = {
        {PART_TABLE, PART_SIZE}, {AI_DATA, AI_DATA_SIZE}, {0x1bf40a0u, 0x3b0u}};
    unsigned fixed = 0;
    /* (and the AI's path searches, 0x43c510: four jobs of 0x204fc bytes at 0x14bc0b0, +0 the car's
       slot, +0xd0 nonzero while in use, pointers into its AI data: a car's search under way when the
       leaver went would have been finished for the car after it, and the car left without a path) */
#define PATH_JOBS       0x14bc0b0u
#define PATH_JOB_SIZE   0x204fcu
    for (int j = 0; j < 4; j++) {
        uint32_t job = PATH_JOBS + PATH_JOB_SIZE * (uint32_t)j;
        int32_t v = (int32_t)R32(job);
        if (R32(job + 0xd0) && v > s && v < n0)
            W32(job, (uint32_t)(v - 1));
    }
    struct { uint32_t from, size; } scan[] = {
        {PART_TABLE, PART_SIZE * (uint32_t)n1}, {AI_DATA, AI_DATA_SIZE * (uint32_t)n1}, {0x157e498u, 4},
        {PATH_JOBS, PATH_JOB_SIZE * 4}};
    for (unsigned a = 0; a < sizeof scan / sizeof *scan; a++)
        for (uint32_t at = scan[a].from; at < scan[a].from + scan[a].size; at += 4) {
            uint32_t v = R32(at);
            for (unsigned m = 0; m < sizeof moved / sizeof *moved; m++) {
                uint32_t b0 = moved[m].base + moved[m].stride * (uint32_t)(s + 1), b1 = moved[m].base + moved[m].stride * (uint32_t)n0;
                if (v >= b0 && v < b1) {
                    W32(at, v - moved[m].stride);
                    fixed++;
                    break;
                }
            }
        }
    ALOG("slot %d left mid-race: %u pointers into the moved records set to their new places", s, fixed);
    ALOG("slot %d left mid-race: the AI of the %d car%s after it moved up with them", s, n0 - 1 - s,
         n0 - 1 - s == 1 ? "" : "s");
    return 1;
}

/* The host's two message handlers each take a lock: the server's (0x490c10, its lock 0x21c79a0) and
   its own client's (0x441540, 0x154a9c0), and each can call the other while holding its own: the
   server answering the host's client hands the answer straight to the client (0x4846d0 ->
   0x441540), and the client answering a message (from the server's queue pump, on the server's
   thread) sends straight to the server (0x483ad0 -> 0x490c10). Two threads doing that at once each
   held one lock and waited for the other: the host froze for good (hang watch, 2026-12-07: the
   game's thread in the server's handler waiting for the client's lock, the server's thread in the
   client's handler waiting for the server's). With 30 states a second and AI cars it came within
   minutes. Both handlers now run under one lock of ours, taken first (recursive: each calls the
   other on the same thread), so the two can't be held the other way round. */
static pthread_mutex_t handlers_lock;
static pthread_once_t handlers_once = PTHREAD_ONCE_INIT;

static void handlers_lock_init(void)
{
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&handlers_lock, &a);
    pthread_mutexattr_destroy(&a);
}

static int client_in_hook(CPU *c)
{
    pthread_once(&handlers_once, handlers_lock_init);
    pthread_mutex_lock(&handlers_lock);
    F_00441540_orig(c);
    pthread_mutex_unlock(&handlers_lock);
    return 1;
}

static int server_in_hook(CPU *c)
{
    pthread_once(&handlers_once, handlers_lock_init);
    pthread_mutex_lock(&handlers_lock);
    F_00490c10_orig(c);
    pthread_mutex_unlock(&handlers_lock);
    return 1;
}

/* Brake and reverse lights of the cars other computers drive. The game sets a car's lit lamps
   (+0x199c: a bit for each lamp of the .vht, +0x86c the brake lamps', +0x870 the reverse lamps') in its
   physics step, which this computer only runs for its own and the AI's cars. A car moved by messages
   gets its brake (+0x1b18) and gear (+0x19a0) from each state (0x48a84c) and then a lamp update
   (0x4a4cd0) that does nothing for a car within 2048 units of the camera (0x4a4fd0 draws those, and
   leaves the lamps alone). So here the near cars get the update too: the same lamp bits and the lamp
   models' flags (bit 0: hidden), from the brake and the gear. */
static int lamps_hook(CPU *c)
{
    uint32_t obj = ARG(0), ph = obj ? R32(obj + 0x98) : 0;
    if (!ph || (int32_t)ARG(2) >= 0x8000000)
        return 0;                       /* far cars: the game's own */
    uint32_t n = R32(ph + 0x874), lit = R32(ph + 0x199c), brake = R32(ph + 0x86c), rev = R32(ph + 0x870);
    if (n > 32)
        return 0;
    lit = R32(ph + 0x1b18) ? lit | brake : lit & ~brake;
    lit = R32(ph + 0x19a0) == 7 ? lit | rev : lit & ~rev;
    W32(ph + 0x199c, lit);
    uint32_t night = R32(ph + 0x860);
    for (uint32_t k = 0; k < n; k++) {
        uint32_t lamp = R32(ph + 0x880 + 4 * k);
        if (!lamp)
            continue;
        uint32_t f = R32(lamp + 0x54);
        W32(lamp + 0x54, (lit & (1u << k) & ~night) ? f & ~1u : f | 1u);
    }
    uint32_t src = rev & ~night, cnt = R32(ph + 0x904);
    if (cnt > 8)
        cnt = 8;
    for (uint32_t k = 0; k < cnt; k++) {    /* the reverse lamps' light sources */
        uint32_t o = R32(ph + 0x948 + 4 * k);
        if (o)
            W32(o + 0x54, (lit & src) ? R32(o + 0x54) | 0x100u : R32(o + 0x54) & ~0x100u);
    }
    return 0;
}

/* 0x4403a0(from, to, message, length): a client's car state, left in its table of senders (0x1546dc0,
   0x24 bytes each: +0 from, +4 to, ...) for the server's player (1). The entry is made when the client
   takes in the 0x41 putting the server's car in its slot (0x43fb10); a player who joined during a race
   watched it (0x73s instead) and after it got its own 0x41 but not the server's car's again: with no
   entry its states went nowhere, the server never heard from its car and the next race never counted
   down. The entry is made here when it is missing. */
#define SENDERS         0x1546dc0u
#define SENDERS_END     0x1547000u
static int state_post_hook(CPU *c)
{
    uint32_t from = ARG(0), to = ARG(1), free_e = 0;
    if (to != 1 || !from)
        return 0;
    for (uint32_t e = SENDERS; e < SENDERS_END; e += 0x24) {
        if (R32(e) == from && R32(e + 4) == to)
            return 0;
        if (!free_e && !R32(e + 4))
            free_e = e;
    }
    if (!free_e)
        return 0;
    for (uint32_t i = 0; i < 0x24; i += 4)
        W32(free_e + i, 0);
    W32(free_e, from);
    W32(free_e + 4, to);
    LOG(LOG_ALWAYS, "netai: car states had nowhere to go (joined during a race): sent to the server now");
    return 0;
}

/* host: the AI cars become AI cars; returns how many were changed */
/* A car that is another computer's gets its physics object flagged 2 ("not stepped here": the game
   counts it down in +0x5c instead and moves the car only by messages). The AI cars are driven here, so
   they must be stepped like the player's. */
static void unfreeze(void)
{
    for (int s = 0; s < (int)R32(PART_COUNT) && s < 16; s++) {
        if (!is_ai_id(R32(part(s) + PART_ID)) || R32(part(s) + PART_TYPE) != 2)
            continue;
        uint32_t ph = R32(part(s) + PART_OBJECT);
        if (ph && (R32(ph + 0x54) & 2)) {
            W32(ph + 0x54, R32(ph + 0x54) & ~2u);
            W32(ph + 0x5c, 0);
            ALOG("AI car in slot %d is stepped here now", s);
        }
    }
}

static int make_ai(CPU *c)
{
    int n = 0;
    for (int s = 0; s < (int)R32(PART_COUNT) && s < 16; s++)
        if (is_ai_id(R32(part(s) + PART_ID)) && R32(part(s) + PART_TYPE) == 4) {
            W32(part(s) + PART_TYPE, 2);
            /* the race's AI set-up (0x444540) did this for the cars that were AI then: it switches
               the car's AI on (0x155d494 + slot * 0x2100 = 1); without it the AI gives no controls */
            guest_call(c, F_AI_ENABLE, 1, (uint32_t)s);
            n++;
        }
    unfreeze();
    if (n)
        apply_skill();
    return n;
}

/* 0x484dd0: a race's scene is set up (all its cars known) */
static int link_pool_hook(CPU *c)
{
    if (R32(SRV_RUNNING)) {
        int n = make_ai(c);
        if (n)
            ALOG("%d car%s driven by the AI here", n, n == 1 ? "" : "s");
    }
    return prev_link_pool ? prev_link_pool(c) : 0;
}

/* 0x46cd00: this computer's race begins (all its cars known, nothing of the race set up yet) */
static void damage_reset(void);

static int client_game_start_hook(CPU *c)
{
    damage_reset();
    opponents_net_more((int)R32(PART_COUNT) > 9 || want >= 7);
    if (R32(SRV_RUNNING)) {
        int n = make_ai(c);
        if (n)
            ALOG("race start: %d car%s driven by the AI here", n, n == 1 ? "" : "s");
    }
    return prev_game_start ? prev_game_start(c) : 0;
}

/* Car damage in network races. Each computer runs every car's physics, so a lamp that breaks (its
   point under the ground: 0x4a3fd2, a bit in the physics record's +0x860, never lit again) broke
   on one screen and not another, and a repair (participant +0x118 counting down in the controls,
   which run only for the cars a computer drives, then 0x49df70) mended the car only on its owner's
   screen. Now each computer tells the others, about 5 times a second, for each car it drives (its
   own; the host's AI cars too), its broken lamps and how many repairs it has had, by a message of
   this port's own (dplay_ext_send: the game never sees it). The others copy the lamps onto their
   copy of the car and, when the count goes up, repair it there too (0x49df70). The dents themselves
   are each computer's own until a repair. */
#define F_REPAIR        0x49df70u
#define EXT_DAMAGE      1
#define MAX_EXT         32
static uint16_t repairs[MAX_CARS];      /* (owner) the repairs of the cars driven here, by slot */
static pthread_mutex_t ext_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { uint32_t id, lamps; uint16_t repairs; int fresh; } ext[MAX_EXT];   /* (others) what came */
static struct { uint32_t id; uint16_t repairs; int known; } applied[MAX_EXT];

static int driven_here(int s)
{
    if (s == (int)R32(LOCAL_CAR))
        return 1;
    return R32(part(s) + PART_TYPE) == 2 && is_ai_id(R32(part(s) + PART_ID));
}

static int repair_hook(CPU *c)
{
    uint32_t obj = ARG(0);
    for (int s = 0; s < (int)R32(PART_COUNT) && s < MAX_CARS; s++)
        if (R32(part(s) + PART_OBJECT) == obj && driven_here(s)) {
            repairs[s]++;
            ALOG("slot %d repaired here (%u): the others are told", s, repairs[s]);
            break;
        }
    return 0;
}

/* (the network thread) */
void netai_ext_in(const uint8_t *b, uint32_t len)
{
    if (len < 2 || b[0] != EXT_DAMAGE)
        return;
    uint32_t n = b[1];
    if (len < 2 + n * 10)
        return;
    pthread_mutex_lock(&ext_lock);
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *e = b + 2 + 10 * i;
        uint32_t id = e[0] | e[1] << 8 | e[2] << 16 | (uint32_t)e[3] << 24;
        uint32_t lamps = e[4] | e[5] << 8 | e[6] << 16 | (uint32_t)e[7] << 24;
        uint16_t rep = (uint16_t)(e[8] | e[9] << 8);
        int at = -1;
        for (int k = 0; k < MAX_EXT; k++)
            if (ext[k].id == id) {
                at = k;
                break;
            } else if (at < 0 && !ext[k].id)
                at = k;
        if (at < 0 || !id)
            continue;
        ext[at].id = id;
        ext[at].lamps = lamps;
        ext[at].repairs = rep;
        ext[at].fresh = 1;
    }
    pthread_mutex_unlock(&ext_lock);
}

void dplay_ext_send(const uint8_t *data, uint32_t len);

/* (the game's thread, each frame of a network race) */
static void damage_sync(CPU *c)
{
    static double last;
    double t = now_ms();
    if (t - last >= 200) {              /* what is driven here, to the others */
        last = t;
        uint8_t b[2 + 10 * MAX_CARS];
        uint32_t n = 0;
        for (int s = 0; s < (int)R32(PART_COUNT) && s < MAX_CARS; s++) {
            uint32_t ph = R32(part(s) + PART_OBJECT), id = R32(part(s) + PART_ID);
            if (!ph || !driven_here(s) || !id)
                continue;
            uint32_t lamps = R32(R32(ph + 0x98) + 0x860);
            uint8_t *e = b + 2 + 10 * n++;
            for (int k = 0; k < 4; k++)
                e[k] = (uint8_t)(id >> (8 * k)), e[4 + k] = (uint8_t)(lamps >> (8 * k));
            e[8] = (uint8_t)repairs[s], e[9] = (uint8_t)(repairs[s] >> 8);
        }
        b[0] = EXT_DAMAGE;
        b[1] = (uint8_t)n;
        if (n)
            dplay_ext_send(b, 2 + 10 * n);
    }
    pthread_mutex_lock(&ext_lock);      /* what came, onto the cars of the others */
    for (int k = 0; k < MAX_EXT; k++) {
        if (!ext[k].id || !ext[k].fresh)
            continue;
        ext[k].fresh = 0;
        uint32_t id = ext[k].id, lamps = ext[k].lamps;
        uint16_t rep = ext[k].repairs;
        for (int s = 0; s < (int)R32(PART_COUNT) && s < MAX_CARS; s++) {
            uint32_t obj = R32(part(s) + PART_OBJECT);
            if (R32(part(s) + PART_ID) != id || driven_here(s) || !obj || !R32(obj + 0x98))
                continue;
            int a = -1;
            for (int j = 0; j < MAX_EXT; j++)
                if (applied[j].id == id) {
                    a = j;
                    break;
                } else if (a < 0 && !applied[j].id)
                    a = j;
            if (a < 0)
                break;
            if (!applied[a].known || applied[a].id != id) {      /* (first news of it: as it is) */
                applied[a].id = id;
                applied[a].repairs = rep;
                applied[a].known = 1;
            } else if (rep != applied[a].repairs) {
                applied[a].repairs = rep;
                pthread_mutex_unlock(&ext_lock);
                guest_call(c, F_REPAIR, 1, obj);
                pthread_mutex_lock(&ext_lock);
                ALOG("slot %d (%x) repaired by its owner: repaired here too", s, id);
            }
            uint32_t ph = R32(obj + 0x98);
            if (R32(ph + 0x860) != lamps) {
                ALOG("slot %d (%x): broken lamps %x -> %x, as its owner has them", s, id, R32(ph + 0x860), lamps);
                W32(ph + 0x860, lamps);
            }
            break;
        }
    }
    pthread_mutex_unlock(&ext_lock);
}

/* a new race: the counts start again (slots are the race's) */
static void damage_reset(void)
{
    memset(repairs, 0, sizeof repairs);
    pthread_mutex_lock(&ext_lock);
    memset(ext, 0, sizeof ext);
    memset(applied, 0, sizeof applied);
    pthread_mutex_unlock(&ext_lock);
}

/* 0x440530: this computer's car's state to the server; on the host the AI cars' too */

/* How often each computer sends its cars' states (net_rate = states a second; 0: the game's own).
   The game sends every 125 ms (62 on its fastest connection setting: 0x46c9b0 sets the sending
   interval 0x4c4d6c and the receiving one 0x4c4d70), and every computer runs its own physics for the
   other computers' cars between those, snapping each back to where its owner has it when a state
   comes in (0x48a4b0: placed, then run on to now). A car snapped into this computer's car pushes it:
   the AI cars, which the host drives, shoved the joiner's car, and his car's own pushes on them were
   undone by the next state. Sent more often, each snap is smaller and the two computers agree more
   on where the cars touch. Both computers need it (each sets its own two intervals). */
static int net_rate_ms(void)
{
    static int ms = -1;
    if (ms < 0) {
        int r = atoi(option_str("net_rate", "30"));
        ms = r <= 0 ? 0 : 1000 / (r < 8 ? 8 : r > 60 ? 60 : r);
        if (ms)
            LOG(LOG_ALWAYS, "netai: car states sent and taken every %d ms (net_rate)", ms);
    }
    return ms;
}

static int state_send_hook(CPU *c)
{
    if (!sending_ai)
        damage_sync(c);
    int ms = net_rate_ms();
    if (ms && !sending_ai) {
        W32(0x4c4d6cu, (uint32_t)ms);
        W32(0x4c4d70u, (uint32_t)ms);
    }
    if (sending_ai)
        return 0;                       /* one of the calls below: the function as it is */
    uint32_t before = R32(STATE_SENT_AT);
    F_00440530_orig(c);
    if (!R32(SRV_RUNNING) || !ai_count || R32(STATE_SENT_AT) == before)
        return 1;
    unfreeze();
    int late = make_ai(c);
    if (late)
        ALOG("%d car%s made AI late (in the race)", late, late == 1 ? "" : "s");
    int hc = host_client();
    if (hc < 0)
        return 1;
    uint32_t cl = SRV_CLIENT + SRV_CLIENT_SIZE * (uint32_t)hc, own = R32(cl + SRVC_SLOT);
    uint32_t local = R32(LOCAL_CAR), sent = R32(STATE_SENT_AT);
    for (int k = 0; k < ai_count; k++) {
        int s = ai_slot[k];
        if (s >= (int)R32(PART_COUNT) || R32(part(s) + PART_TYPE) != 2)
            continue;
        W32(LOCAL_CAR, (uint32_t)s);
        W32(STATE_SENT_AT, 0);
        W32(cl + SRVC_SLOT, (uint32_t)s);       /* the server passes it on to everyone else */
        /* a call of its own (the original above has returned to this hook's caller: a second
           F_00440530_orig would return there again) */
        sending_ai = 1;
        guest_call(c, 0x440530u, 0);
        sending_ai = 0;
    }
    W32(cl + SRVC_SLOT, own);
    W32(LOCAL_CAR, local);
    W32(STATE_SENT_AT, sent);
    return 1;
}

/* 0x4425f0, called by the race's step (0x48a4b0) after it has given the cars their controls
   (0x49f9b0). In a network race it gives them only to this computer's player's car (type 1, at
   0x48a68c; the others' come from the network), where single player gives them to every car
   (0x48ab09): the AI cars here got the AI's controls but their physics never did, so they stood
   still and nothing could move them. They get theirs here, as single player gives them. */
#define F_VEHICLE_CONTROLS 0x49f9b0u     /* (object, controls, participant) */
#define CONTROLS        0x155d308u      /* 8 bytes each car */
static int cars_step_hook(CPU *c)
{
    if (R32(c->esp) != 0x48a6bbu || !R32(SRV_RUNNING) || !ai_count)
        return 0;                       /* not the network race's step */
    static int told;
    int n = 0;
    for (int s = 0; s < (int)R32(PART_COUNT) && s < 16; s++) {
        uint32_t p = part(s), obj = R32(p + PART_OBJECT);
        if (R32(p + PART_TYPE) != 2 || !obj)
            continue;
        guest_call(c, F_VEHICLE_CONTROLS, 3, obj, CONTROLS + 8u * (uint32_t)s, p);
        n++;
    }
    if (n && !told) {
        told = 1;
        ALOG("the AI's controls go to %d car%s", n, n == 1 ? "" : "s");
    }
    return 0;
}

/* 0x48f340(owner, to, message, length): the server keeps one state message (0x52) waiting for each
   pair of the car owner's computer and the one it goes to (the pairs are made when a computer joins),
   a newer one replacing the one before, and sends the oldest when the connection is free (0x48f170).
   The AI cars all have the host's computer as their owner, so each replaced the one before and the
   joiners never got more than the host's own car. An AI car's message is sent here at once instead,
   as the server sends to its own computer (0x4846d0(to, length, message, 0)), and the queue is given
   a "to" it has no pair for, so that it does nothing. */
#define F_RAW_SEND      0x4846d0u
/* 0x48eca0(now): the server's queue pump. After a race some entry waits with no message (its data
   pointer, +0xc, is 0) and the pump's run of the server's own messages (0x48eab0) reads the first byte
   of it: a crash on the way back to the lobby. Entries like that are taken out first (0x48dc40(entry,
   the one before it) unlinks and frees one). */
/* 0x48eab0(entry): the pump runs one of the server's own messages. An entry can lose its message
   during the pump itself (sending to a player who left mid-race): 0x48eab0 read its first byte and
   crashed after the race. Skipped (the pump takes the entry out after the call). */
static int server_own_hook(CPU *c)
{
    uint32_t e = ARG(0);
    if (e && R32(e + 0xc))
        return 0;
    ALOG("queue: an entry without a message skipped (%x)", e);
    c->ret = R32(c->esp);
    c->esp += 4;
    return 1;
}

static int queue_pump_hook(CPU *c)
{
    uint32_t prev = 0, n = R32(0x21c985cu);
    for (int guard = 0; n && guard < 64; guard++) {
        uint32_t next = R32(n + 0x24);
        if (!R32(n + 0xc)) {
            ALOG("queue: an entry without a message (%x, to %x) taken out", n, R32(n + 0x14));
            guest_call(c, 0x48dc40u, 2, n, prev);
        } else
            prev = n;
        n = next;
    }
    return 0;
}

static int relay_queue_hook(CPU *c)
{
    uint32_t to = ARG(1), msg = ARG(2), len = ARG(3);
    if (!ai_count || !msg || R8(msg) != 0x52 || len > 200)
        return 0;
    int slot = R8(msg + 1);
    for (int k = 0; k < ai_count; k++)
        if (ai_slot[k] == slot) {
            guest_call(c, F_RAW_SEND, 4, to, len, msg, 0);
            W32(c->esp + 8, 0xfffffff0u);
            break;
        }
    return 0;
}

/* 0x455100(slot, checkpoint): a car passes a checkpoint. In a network race each computer reports
   only its own player's car (message 0x13, sub-type 7, to the server, which tells everyone with a
   0x53): for every other car it does nothing, since the car's own computer reports it. The AI cars'
   own computer is the host's, and it reports nothing for them, so they never got a checkpoint or a
   lap on anyone's scoreboard. The host reports them here, as it does its own car. */
#define LAP_COUNTER     0x1b85980u
#define F_CLIENT_SEND   0x483dd0u        /* (length, message) */
static int checkpoint_hook(CPU *c)
{
    uint32_t slot = ARG(0), cp = ARG(1);
    static uint32_t buf;
    if (!ai_count || !R32(SRV_RUNNING) || !R32(0x155d438u) || R32(0x4ce054u) != 1)
        return 0;
    int mine = 0;
    for (int k = 0; k < ai_count; k++)
        if (ai_slot[k] == (int)slot)
            mine = 1;
    if (!mine)
        return 0;
    if (!buf)
        buf = galloc(32);
    for (int i = 0; i < 0x11; i++)
        W8(buf + (uint32_t)i, 0);
    W8(buf, 0x13);
    W8(buf + 0xd, 7);
    W8(buf + 0xe, (uint8_t)slot);
    W8(buf + 0xf, (uint8_t)cp);
    W8(buf + 0x10, R8(LAP_COUNTER));
    guest_call(c, F_CLIENT_SEND, 2, 0x11u, buf);
    ALOG("AI car in slot %u passed checkpoint %u", slot, cp);
    return 0;
}

/* Capture the flag. In a network race each computer reports only its own player's car to the server
   (message 0x13 to the server, which checks it against its record of who holds the flag and tells
   everyone with a 0x53): 0x454dd0(car) a car touched the flag, 0x454e90(car) a car hit the one that
   carries it (a steal), 0x4548e0(carrier, position) the carrier lost it, and 0x457db0 each frame, for
   the carrier reaching the base (the capture, which scores). All four do nothing for a car that is not
   this computer's player's. The AI cars' computer is the host's, which reports nothing for them, so
   they could neither pick up the flag, nor steal it, nor score. The host reports them here as it does
   its own car, with the same messages. */
#define FLAG_HOLDER     0x4c7f30u       /* slot of the car that has it, -1 none */
#define FLAG_COUNTER    0x1bf7f5cu      /* the server ignores a message with the wrong one */
#define FLAG_CARRIER    0x1c54d74u      /* physics object of the car that has it */
#define FLAG_PREV       0x1c54d78u      /* of the car that had it last */
#define FLAG_COOLDOWN   0x1bb6a54u      /* frames before it can be taken or stolen again */
#define FLAG_BASE       0x1bc74d8u      /* where it is taken to: x at +0, z at +8, 16.16 */

static int net_host_race(void)
{
    return ai_count && R32(SRV_RUNNING) && R32(0x155d438u) && R32(0x4ce054u) == 1;
}

static int is_ai_slot(int slot)
{
    for (int k = 0; k < ai_count; k++)
        if (ai_slot[k] == slot)
            return 1;
    return 0;
}

static int ai_slot_of_object(uint32_t obj)
{
    for (int s = 0; obj && s < (int)R32(PART_COUNT) && s < 16; s++)
        if (R32(part(s) + PART_OBJECT) == obj && is_ai_slot(s))
            return s;
    return -1;
}

static uint32_t flag_message(int sub, int a, int b)
{
    static uint32_t buf;
    if (!buf)
        buf = galloc(64);
    for (int i = 0; i < 0x20; i++)
        W8(buf + (uint32_t)i, 0);
    W8(buf, 0x13);
    W8(buf + 0xd, (uint8_t)sub);
    W8(buf + 0xe, (uint8_t)a);
    W8(buf + 0xf, (uint8_t)b);
    return buf;
}

static int flag_take_hook(CPU *c)       /* 0x454dd0(car) */
{
    uint32_t obj = ARG(0);
    int s;
    if (!net_host_race() || (s = ai_slot_of_object(obj)) < 0)
        return 0;
    if ((int)R32(FLAG_HOLDER) == s || ((R32(FLAG_PREV) == obj) && (int32_t)R32(FLAG_COOLDOWN) > 0))
        return 0;
    uint32_t m = flag_message(4, (uint8_t)R32(FLAG_HOLDER), s);
    W8(m + 0x10, R8(FLAG_COUNTER));
    guest_call(c, F_CLIENT_SEND, 2, 0x11u, m);
    ALOG("AI car in slot %d takes the flag (it was %d's)", s, (int)R32(FLAG_HOLDER));
    return 0;
}

static int flag_steal_hook(CPU *c)      /* 0x454e90(car) */
{
    uint32_t obj = ARG(0);
    int s;
    if (!net_host_race() || (s = ai_slot_of_object(obj)) < 0 || (int32_t)R32(FLAG_COOLDOWN) > 0)
        return 0;
    if ((int)R32(FLAG_HOLDER) == s)
        return 0;
    uint32_t m = flag_message(4, (uint8_t)R32(FLAG_HOLDER), s);
    W8(m + 0x10, R8(FLAG_COUNTER));
    guest_call(c, F_CLIENT_SEND, 2, 0x11u, m);
    ALOG("AI car in slot %d steals the flag from %d", s, (int)R32(FLAG_HOLDER));
    return 0;
}

static int flag_drop_hook(CPU *c)       /* 0x4548e0(carrier, position) */
{
    uint32_t obj = ARG(0), pos = ARG(1);
    int h = (int)R32(FLAG_HOLDER);
    if (!net_host_race() || h < 0 || !pos || R32(FLAG_CARRIER) != obj || !is_ai_slot(h))
        return 0;
    uint32_t m = flag_message(5, (uint8_t)h, R8(FLAG_COUNTER));
    W32(m + 0x10, R32(pos));
    W32(m + 0x14, R32(pos + 8));
    guest_call(c, F_CLIENT_SEND, 2, 0x18u, m);
    ALOG("AI car in slot %d drops the flag", h);
    return 0;
}

static int flag_return_hook(CPU *c)     /* 0x457db0(): each frame */
{
    static int reported = -1;
    int h = (int)R32(FLAG_HOLDER);
    if (!net_host_race() || h < 0 || h >= (int)R32(PART_COUNT) || !is_ai_slot(h))
        return 0;
    uint32_t obj = R32(part(h) + PART_OBJECT);
    if (!obj)
        return 0;
    int32_t dx = ((int32_t)(R32(obj + 0x30) - R32(FLAG_BASE))) >> 16;
    int32_t dz = ((int32_t)(R32(obj + 0x38) - R32(FLAG_BASE + 8))) >> 16;
    if (dx * dx + dz * dz > 0x100000)
        return 0;
    uint32_t m = flag_message(6, h, R8(FLAG_COUNTER));
    guest_call(c, F_CLIENT_SEND, 2, 0x10u, m);
    if (reported != (int)R8(FLAG_COUNTER)) {
        reported = (int)R8(FLAG_COUNTER);
        ALOG("AI car in slot %d brings the flag to its base", h);
    }
    return 0;
}

/* 0x4a21a0(object, last, 0): a car's physics step: counted per car for INSANE_NET_LOG */

static int car_physics_hook(CPU *c)
{
    uint32_t obj = ARG(0);
    for (int s = 0; s < 16; s++)
        if (obj && R32(part(s) + 0xb8) == obj && s < (int)R32(PART_COUNT)) {
            phys_steps[s]++;
            break;
        }
    return 0;
}

/* dplay.c: a session ends */
void netai_session_end(void)
{
    stop_fix = -1;
    humans = -1;
    ai_count = 0;
}

/* Loose objects in network races. After reading the level's objtypes.cfg (0x48c610 called from
   0x45d2e8) the game makes every movable object type (kinds 2 and 0xb: fences, signs, cones) a
   fixed one weighing 1e6 when 0x1c54d68 is set, which it is in network games (from 0x15481f4 at
   race start): the original keeps them still, since nothing sends where they are. net_objects =
   loose (the default) leaves them movable as in single player; each computer moves its own, so
   they can lie differently on each screen. fixed: the original's. */
static int cfg_read_hook(CPU *c)
{
    if (R32(c->esp) == 0x45d2edu && R32(0x1c54d68u) &&
        strcasecmp(option_str("net_objects", "loose"), "fixed") != 0) {
        W32(0x1c54d68u, 0);
        ALOG("network race: the level's movable objects stay movable");
    }
    return 0;
}

void netai_init(void)
{
    netai_refresh();
    netlog = getenv("INSANE_NET_LOG") && atoi(getenv("INSANE_NET_LOG"));
    hook_net_game_start = game_start_hook;
    hook_net_game_stop = game_stop_hook;
    hook_net_player_remove = player_remove_hook;
    hook_net_message = net_message_hook;
    hook_net_state_post = state_post_hook;
    hook_net_lamps = lamps_hook;
    hook_car_repair = repair_hook;
    hook_net_client_in = client_in_hook;
    hook_net_server_in = server_in_hook;
    hook_net_server_own = server_own_hook;
    hook_cfg_read = cfg_read_hook;
    hook_net_state_send = state_send_hook;
    hook_net_cars_step = cars_step_hook;
    hook_net_car_physics = car_physics_hook;
    hook_net_relay_queue = relay_queue_hook;
    hook_net_queue_pump = queue_pump_hook;
    hook_net_checkpoint = checkpoint_hook;
    hook_net_flag_take = flag_take_hook;
    hook_net_flag_steal = flag_steal_hook;
    hook_net_flag_drop = flag_drop_hook;
    hook_net_flag_return = flag_return_hook;
    prev_game_start = hook_game_start;  /* enhanced.c's */
    hook_game_start = client_game_start_hook;
    prev_link_pool = hook_link_pool;    /* opponents.c's, if any */
    hook_link_pool = link_pool_hook;
    if (want)
        LOG(LOG_ALWAYS, "netai: network races this computer hosts get %d AI car%s", want, want == 1 ? "" : "s");
}

/* dplay.c's INSANE_NET_LOG=2 watch: the race's cars, "slot:type/id", and for each AI car of
   this computer's, where it is (its physics record +0x30, 16.16), whether that is live (+0x61) and
   the controls the AI gave it (0x155d308: 8 bytes a car) */
void netai_watch(char *out, size_t size)
{
    size_t o;
    out[0] = 0;
    srv_state(out, size);
    o = strlen(out);
    int n = (int)R32(PART_COUNT);
    for (int s = 0; s < n && s < 16 && o + 24 < size; s++)
        o += (size_t)snprintf(out + o, size - o, "%s%d:%u/%x", s ? " " : "", s, R32(part(s) + PART_TYPE),
                              R32(part(s) + PART_ID));
    {   /* this computer's car and what its state sending (0x440530) needs */
        int me = (int)R32(0x4c502c);
        uint32_t ph = me >= 0 && me < 16 ? R32(part(me) + 0xb8) : 0;
        o += (size_t)snprintf(out + o, size - o, " | mine %d: type %u obj %x veh %x sent %u every %d net %u rec %u srvlocal %u joined-mid %u objfix %u",
                              me, me >= 0 && me < 16 ? R32(part(me) + PART_TYPE) : 0, ph, ph ? R32(ph + 0x98) : 0,
                              R32(STATE_SENT_AT), (int)R32(0x4c4d6cu), R32(0x4ce054u), R32(0x4ce058u),
                              R32(0x1ca5e78u), R32(0x155454cu), R32(0x15481f4u));
    }
    for (int s = 0; s < n && s < 16 && o + 260 < size; s++) {
        if (!is_ai_id(R32(part(s) + PART_ID)) && s != 0)
            continue;
        uint32_t ph = R32(part(s) + 0xb8), ctl = 0x155d308u + 8u * (uint32_t)s;
        if (!ph) {
            o += (size_t)snprintf(out + o, size - o, " | %d: no physics", s);
            continue;
        }
        o += (size_t)snprintf(out + o, size - o, " | %d: at %d,%d,%d live %u controls %08x %08x ai[+4 %u, +44 %d, +20f0 %d, +878 %d, +87c %u, +8a0 %d] target %x mode %u flags %x +5c %d +60 %u vel %d,%d,%d physteps %u", s,
                              (int32_t)R32(ph + 0x30) >> 16, (int32_t)R32(ph + 0x34) >> 16,
                              (int32_t)R32(ph + 0x38) >> 16, R8(ph + 0x61), R32(ctl), R32(ctl + 4),
                              R32(0x155d490u + 0x2100u * (uint32_t)s + 4), (int32_t)R32(0x155d490u + 0x2100u * (uint32_t)s + 0x44),
                              (int32_t)R32(0x155d490u + 0x2100u * (uint32_t)s + 0x20f0), (int32_t)R32(0x155d490u + 0x2100u * (uint32_t)s + 0x878),
                              R32(0x155d490u + 0x2100u * (uint32_t)s + 0x87c), (int32_t)R32(0x155d490u + 0x2100u * (uint32_t)s + 0x8a0),
                              R32(part(s) + 0x144), R32(0x4c7f20u),
                              R32(ph + 0x54), (int32_t)R32(ph + 0x5c), R8(ph + 0x60), (int32_t)R32(ph + 0x3c) >> 8,
                              (int32_t)R32(ph + 0x40) >> 8, (int32_t)R32(ph + 0x44) >> 8, phys_steps[s]);
    }
}
