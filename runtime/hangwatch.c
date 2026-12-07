/* Hang watch (a diagnostic, always on; it writes only when the game stops). A thread looks at the
   frame count twice a second; when no frame has been finished for 3 seconds it logs, as "hang:"
   lines in last-run.log, where each of the game's threads is: the game code's calls under way, read
   from its stack (each a return address just after a call instruction, innermost first), and its
   registers. It logs again after 10 more seconds without a frame (the same calls: a loop or a wait
   in them; others: it is moving), and nothing more until frames come again. Loading a level can
   take 3 seconds too: a "hang:" line with frames coming again after it is that. */
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include "runtime.h"

#define CODE_LO 0x401000u
#define CODE_HI 0x4bd000u

static int is_return(uint32_t v)
{
    if (v < CODE_LO + 6 || v >= CODE_HI)
        return 0;
    if (R8(v - 5) == 0xe8) {                    /* call rel32 */
        uint32_t to = v + R32(v - 4);
        return to >= CODE_LO && to < CODE_HI;
    }
    for (uint32_t k = 2; k <= 7; k++)           /* call r/m32 (ff /2) */
        if (R8(v - k) == 0xff && ((R8(v - k + 1) >> 3) & 7) == 2)
            return 1;
    return 0;
}

static const char *report_when;

static void report_cpu(CPU *c, void *arg)
{
    (void)arg;
    const char *when = report_when;
    uint32_t esp = c->esp, hi = c->stack_hi;
    LOG(LOG_ALWAYS, "hang: %s: thread %d%s, frame %lu, esp %08x eax %08x ecx %08x edx %08x ebx %08x ebp %08x esi %08x edi %08x ret %08x",
        when, c->thread_index, c == main_cpu ? " (the game's)" : "", frame_count, esp, c->eax, c->ecx, c->edx, c->ebx, c->ebp, c->esi, c->edi, c->ret);
    char line[1024];
    size_t o = 0;
    int n = 0;
    if (!hi || hi <= esp || hi - esp > 0x400000u)
        hi = esp + 0x10000u;
    for (uint32_t a = esp & ~3u; a + 4 <= hi && n < 40 && o + 32 < sizeof line; a += 4) {
        uint32_t v = R32(a);
        if (!is_return(v))
            continue;
        uint32_t to = R8(v - 5) == 0xe8 ? v + R32(v - 4) : 0;
        o += (size_t)snprintf(line + o, sizeof line - o, " %x%s", v, to ? "" : "*");
        if (to)
            o += (size_t)snprintf(line + o, sizeof line - o, "(%x)", to);
        n++;
    }
    line[o] = 0;
    LOG(LOG_ALWAYS, "hang: %s: thread %d calls (return address(function called); * through a pointer):%s", when,
        c->thread_index, line);
}

int cpu_each(void (*fn)(CPU *c, void *arg), void *arg);
int dplay_lock_free(void);

/* every thread of the game's (a thread waiting on a lock another holds: the other's calls show where
   that one is) */
static void report(const char *when)
{
    report_when = when;
    if (!cpu_each(report_cpu, NULL))
        LOG(LOG_ALWAYS, "hang: %s: no game thread", when);
    LOG(LOG_ALWAYS, "hang: %s: the network's lock is %s", when, dplay_lock_free() ? "free" : "held");
}

static void *watch(void *arg)
{
    (void)arg;
    unsigned long last = frame_count;
    double since = now_ms();
    int told = 0;
    for (;;) {
        struct timespec ts = {0, 500000000L};
        nanosleep(&ts, NULL);
        unsigned long f = frame_count;
        double t = now_ms();
        if (f != last) {
            if (told)
                LOG(LOG_ALWAYS, "hang: frames again (frame %lu) after %.1f s", f, (t - since) / 1000.0);
            last = f;
            since = t;
            told = 0;
            continue;
        }
        if (!last)
            continue;                           /* (not started yet) */
        if (told == 0 && t - since > 3000) {
            report("no frame for 3 s");
            told = 1;
        } else if (told == 1 && t - since > 13000) {
            report("no frame for 13 s");
            told = 2;
        }
    }
    return NULL;
}

void hangwatch_init(void)
{
    pthread_t t;
    if (pthread_create(&t, NULL, watch, NULL) == 0)
        pthread_detach(t);
}
