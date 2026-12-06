/* Network play: the game keeps drawing while its window is in the background.

   1NSANE hides itself when its window loses the focus: WM_ACTIVATEAPP(0) sends itself
   WM_SIZE(SIZE_MINIMIZED) (the window procedure, 0x4a6083), which clears the renderer's "active"
   flag (renderer 0xa3ca88 +0x6c5c) that every draw checks, and getting the focus back asks the
   message loop (0x4a62e0) to restore the device. In a network race the simulation goes on
   regardless, so a player whose window wasn't in front when the race began (the joiner, when
   two copies share one computer and the host clicks Start) sees the last menu frame for the
   whole race, with its sound and its car still running.

   The game has a switch for exactly this, its developers' -nomutex option (0x221d444, read at
   start-up 0x4a5560): one copy per computer is no longer enforced, and the window procedure
   neither minimizes on WM_ACTIVATEAPP(0) nor restores on (1) (and lets Alt keys and
   WM_SYSCOMMAND through to DefWindowProc). The port's windows aren't exclusive full-screen
   surfaces, so drawing in the background is safe: it is turned on for as long as a DirectPlay
   session lasts (dplay.c) and put back afterwards, so the single-player game still pauses its
   drawing when it isn't in front. */
#include "runtime.h"

#define GAME_NOMUTEX    0x221d444u      /* -nomutex: several copies, no minimizing in the background */

static int saved = -1;

void netai_session_end(void);

void port_net_session(int on)
{
    if (on && saved < 0) {
        saved = (int)R32(GAME_NOMUTEX);
        W32(GAME_NOMUTEX, 1);
    } else if (!on && saved >= 0) {
        netai_session_end();
        W32(GAME_NOMUTEX, (uint32_t)saved);
        saved = -1;
    }
}
