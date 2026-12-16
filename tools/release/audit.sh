#!/bin/bash
# tools/release/audit.sh PATH...: refuses a download that names this computer or another of its projects.
# (From doublesteal2-recomp's, 2026-12-14; here it also looks for the farm PCs' names and the Windows
# account's home folder, which the Windows builds' paths carried.)
# Reads every byte of every file under each PATH (binaries, Python bytecode, sources, licences) for
#   - this account's home folder, its user name and the git author address,
#   - every project folder beside this one (a name of 6+ characters with a dash, underscore or digit in it,
#     so ordinary words don't match) and this folder's own name,
#   - any /home/NAME other than the examples upstream sources carry (Zig's, listed below).
# Exit 0 = clean; 1 = something found, listed (file, and what it names).
set -uo pipefail
export LC_ALL=C
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
# the project's main checkout (a release is built in a worktree under its work/): its folder and the ones
# beside it are the names to look for
MAIN=$(cd "$ROOT" && dirname "$(realpath "$(git rev-parse --git-common-dir)")")
[ $# -gt 0 ] || { echo "usage: audit.sh PATH..."; exit 2; }
pat=$(mktemp); trap 'rm -f "$pat"' EXIT
{
    printf '%s\n' "$HOME" "$(id -un)" "$(git -C "$ROOT" config user.email 2>/dev/null)" "$(basename "$(dirname "$MAIN")")/"
    ls -1 "$(dirname "$MAIN")" | awk 'length($0) >= 6 && $0 ~ /[-_0-9]/' | grep -v -x -E 'extract-xiso' |   # (a public tool's name)
        grep -v -x -F "$(basename "$MAIN")" |  # (this project's own name is its players' data folder's: ~/.local/share/1nsane-native)
        while read -r n; do                    # (and names the public toolkit's own files already carry: AntiStatic's to answer for)
            git -C "$ROOT/third_party/antistatic" grep -q -F "$n" 2>/dev/null || echo "$n"; done
} | awk 'length($0) >= 4' | sort -u > "$pat"
bad=0
hits=$(grep -rnaoF -f "$pat" -- "$@" 2>/dev/null | awk -F: '{print $1 ": " $NF}' | sort | uniq -c | sort -rn)
if [ -n "$hits" ]; then
    echo "audit: these files name this computer or one of its projects:"
    echo "$hits" | head -40
    bad=1
fi
# /home/NAME for any other NAME (upstream examples excepted)
allow='absolute|andy|foo|ifreund|user|username|name|example|me|you|dcg-adlr-edliu-output\.cosmos623'   # (the last: NVIDIA's own build path, in its signed nvngx_dlss.dll)
other=$(grep -rhaoE '/home/[A-Za-z0-9_.-]+' -- "$@" 2>/dev/null | sort -u | grep -v -E "^/home/($allow)\$" || true)
if [ -n "$other" ]; then
    echo "audit: other /home/ names found (add to the allow list only if they are upstream examples):"
    echo "$other" | head -20
    grep -rlaE "$(printf '%s' "$other" | head -20 | paste -sd'|')" -- "$@" 2>/dev/null | head -20
    bad=1
fi
# the farm's PC names and the Windows account's folder (any case)
pcs='\bpenguin-360|phx-studio|stubuntu|phoenix-reborn|\blappy\b|\bleona\b|\bwin-?max\b|users[\\/]+antair'
pc=$(grep -rnaoiE "$pcs" -- "$@" 2>/dev/null | awk -F: '{print $1 ": " $NF}' | sort | uniq -c | sort -rn)
if [ -n "$pc" ]; then
    echo "audit: PC names or the Windows account's folder found:"
    echo "$pc" | head -20
    bad=1
fi
[ "$bad" = 0 ] && echo "audit: clean ($(cat "$pat" | wc -l) names, every file under $*)"
exit "$bad"
