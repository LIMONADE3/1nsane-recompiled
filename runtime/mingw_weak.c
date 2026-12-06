/* mingw_weak.c: the toolkit's weak references a port may leave undefined (drawhash.c's Direct3D 9
   method tables, eh.c's hooks), defined empty for a GCC build on Windows (MSYS2's make). GCC's
   COFF output reaches an undefined weak symbol through a .refptr that the linker must fill, so
   one left undefined stops the link; clang (Zig, the release build) makes them null instead, and
   on Linux they stay null as well. Empty, they mean what null means: drawhash.c finds no method
   (1NSANE draws with Direct3D 7), and eh.c's hooks are set but the translated code never calls them. */
#if defined(_WIN32) && !defined(__clang__)
#include <stddef.h>
#include "runtime.h"

const char *const d3d_device_methods[] = {NULL};
const char *const d3d_device_argkinds[] = {NULL};
int (*hook_jump_to_continuation)(CPU *c);
int (*hook_test_throw)(CPU *c);
#else
typedef int mingw_weak_unused;     /* (an empty file is not valid C) */
#endif
