#!/bin/sh
# tests/net/run.sh: builds and runs dplay_test (runtime/dplay.c's DirectPlay, a host and two
# clients over UDP on this computer). Linux; needs gen/ (a translated Game.exe) for the runtime's
# headers, as the rest of the runtime does.
set -e
cd "$(dirname "$0")/../.."
AS=${ANTISTATIC:-third_party/antistatic}/runtime
mkdir -p build/test
${CC:-gcc} -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-format-truncation -fno-strict-aliasing \
    -Iruntime -I$AS/win32 -I$AS/d3d7 -I$AS/cpu -Igen \
    tests/net/dplay_test.c runtime/dplay.c runtime/netsock.c \
    -Wl,--wrap=ns_sendto -pthread -o build/test/dplay_test
exec build/test/dplay_test
