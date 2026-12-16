#!/bin/bash
# tools/release/windows.sh OUT_DIR: the Windows download (a zip), with no part of the game in it, cross-built
# on Linux with Zig (no MSYS2, no Windows PC).
#
# In a checkout of its own (a git worktree): its build/ becomes the release build. Like linux.sh it needs the
# user's Game.exe once (gen/: GAME=<folder with Game.exe>, the Makefile's default otherwise; FUNCS_SHA256),
# and the tools third_party/README.md lists for it (TP: that folder, or another checkout's). Run
# tools/release/win_deps.sh once first: it builds FreeType, libarchive, 7-Zip and ffmpeg for Windows.
#
# Everything is built with the Linux Zig 0.17.0 for x86_64-windows-gnu, with the flags the players' Zig uses
# (launcher/launcher.c; linux.sh says why: no -frounding-math, -fno-slp-vectorize), through the Makefile's
# Windows branch (OS=Windows_NT): the toolkit's runtime/win host, FSR 2 (zig c++), DLSS (NVIDIA's link
# library, with empty stand-ins for the MSVC runtime libraries its objects name: zig cc has no
# -nodefaultlib; the toolkit's msvc_shim.c has what they use) and FreeType. SDL3 and zlib are static
# builds made with the same Zig, Vulkan's import library is made from the loader's function list
# (third_party/win). The zip is one folder: the launcher with its bundle beside it, and bin/ (DLSS's
# library, libarchive and 7-Zip for fan downloads, a small ffmpeg for the intro videos), which the launcher
# copies next to the game it builds. Its Python (python-build-standalone) runs the translator's files.
set -euo pipefail
export LC_ALL=C
cd "$(dirname "$0")/../.."
ROOT=$PWD
OUT=$(realpath -m "${1:?usage: windows.sh OUT_DIR}")
JOBS=${JOBS:-${T7_JOBS:-8}}
TP=$(realpath "${TP:-$ROOT/third_party}")
W=$TP/win
Z=$TP/zig-x86_64-linux-0.17.0/zig
ZW=$W/zig-x86_64-windows-0.17.0
T=x86_64-windows-gnu
DLSS=$TP/DLSS
FSR2=$TP/FidelityFX-FSR2/src/ffx-fsr2-api
INNO=$TP/innoextract/win
PY=${PY:-$TP/pack-venv/bin/python}        # (the build's own translation: any Python with Capstone)
for x in "$Z" "$ZW/zig.exe" "$W/sdl3/lib/libSDL3.a" "$W/zlib/lib/libz.a" "$W/vulkan/lib/libvulkan-1.a" \
         "$W/freetype/lib/libfreetype.a" "$W/libarchive/libarchive-13.dll" "$W/7zip/7z.exe" "$W/ffmpeg-exe/ffmpeg.exe" \
         "$W/python-win/python/python.exe" "$W/capstone-win/capstone" "$FSR2/ffx_fsr2.h" \
         "$INNO/innoextract.exe" "$TP/ffmpeg-8.0.1/COPYING.LGPLv2.1"; do
    [ -e "$x" ] || { echo "needs $x (third_party/README.md; win_deps.sh)"; exit 1; }
done
SRC=(ffmpeg-8.0.1.tar.xz 7z2606-src.tar.xz)       # (the LGPL parts' sources, published beside the zip)
for s in "${SRC[@]}"; do [ -f "$TP/downloads/$s" ] || { echo "needs third_party/downloads/$s"; exit 1; }; done
export ZIG_GLOBAL_CACHE_DIR=$ROOT/build/zig-cache ZIG_LOCAL_CACHE_DIR=$ROOT/build/zig-cache

R=$ROOT/build/rel
rm -rf "$R"; mkdir -p "$R/inc" "$R/lib" "$R/bin" "$OUT"
echo "== the third-party headers and static libraries the runtime is built and linked with"
# (only these: MinGW's own C headers and libraries come with Zig)
cp -r "$W/sdl3/include/SDL3" "$W/vulkan/include/vulkan" "$W/vulkan/include/vk_video" "$W/zlib/include/zlib.h" \
      "$W/zlib/include/zconf.h" "$W/freetype/include/ft2build.h" "$W/freetype/include/freetype" "$R/inc/"
cp "$W/sdl3/lib/libSDL3.a" "$W/zlib/lib/libz.a" "$W/vulkan/lib/libvulkan-1.a" "$W/freetype/lib/libfreetype.a" "$R/lib/"
# (and uuid: NGX's objects name it too, and lld looks for that file; Zig's own -luuid has the GUIDs)
for n in MSVCRT OLDNAMES msvcprt uuid; do "$Z" ar rc "$R/lib/lib$n.a"; done
# the Makefile asks pkg-config for FreeType (this one answers with the build above) and runs windres for
# the manifest (zig rc writes a COFF object when its output is a .o)
printf '#!/bin/sh\ncase "$*" in *--exists*) exit 0;; *--cflags*) echo "-I%s";; *--libs*) echo "-L%s -lfreetype";; esac\n' \
    "$R/inc" "$R/lib" > "$R/bin/pkg-config"
printf '#!/bin/sh\n# windres -I DIR IN -O coff -o OUT\nexec %s rc /i "$2" /fo "$7" "$3"\n' "$Z" > "$R/bin/windres"
chmod +x "$R/bin/pkg-config" "$R/bin/windres"

echo "== the game built with Zig (the runtime is what the download carries; the rest checks it)"
rm -rf build/obj build/1nsane.exe build/nvngx_dlss.dll      # (from scratch: make doesn't see changed flags)
AS=third_party/antistatic/runtime         # (AntiStatic, the shared toolkit: its runtime and translator)
# No path of this PC in the download (2026-12-14: the earlier zips carried the Windows account's home folder in their
# libraries and ffmpeg.exe): source paths written as if built in /build, the shipped libraries stripped of
# debug information (win_deps.sh builds its parts the same way); tools/release/audit.sh checks every file
# before the zip is made.
PREFIX="-ffile-prefix-map=$ROOT=/build -ffile-prefix-map=$HOME=/build"
STRIP=${STRIP:-llvm-strip-20}
COMMON="-std=gnu11 -g $PREFIX -fno-strict-aliasing -fno-omit-frame-pointer -Iruntime -I$AS/win32 -I$AS/d3d7 -I$AS/cpu -Igen -I$R/inc"
SYSLIBS="-luser32 -lgdi32 -lwinmm -limm32 -lole32 -loleaut32 -lversion -luuid -ladvapi32 -lsetupapi \
         -lcfgmgr32 -lshell32 -lpsapi -ldbghelp -ldinput8 -lws2_32 -lz -lpthread"
GUI="-Wl,--subsystem,windows -Wl,-e,mainCRTStartup"
LIBS="-static $R/lib/libSDL3.a -L$R/lib -lfreetype $SYSLIBS -lvulkan-1 -lc++ -Wl,--stack,8388608 $GUI"
[ -f "$DLSS/include/nvsdk_ngx_vk.h" ] && LIBS="$LIBS $DLSS/lib/Windows_x86_64/x64/nvsdk_ngx_d.lib"   # (DLSS optional)
MK=(OS=Windows_NT JOBS="$JOBS" PY="$PY" SDL3="$R" FSR2="$FSR2" DLSS="$DLSS" HELPERS=
    CC="$Z cc -target $T" CXX="$Z c++ -target $T -I$R/inc"
    CFLAGS_COMMON="$COMMON" CFLAGS_GEN="$COMMON -O2 -w -DCPU_FAST_MEM -fno-slp-vectorize" LDFLAGS="$LIBS")
MK+=(GAME="${GAME:-$HOME/.local/share/1nsane-native/game}")    # (the Makefile's Windows default is %APPDATA%'s)
PATH="$R/bin:$PATH" make "${MK[@]}"
CFRT=$(PATH="$R/bin:$PATH" make -s "${MK[@]}" --eval='pv: ; @echo $(CFLAGS_RT)' pv)
NEED="HAVE_FREETYPE HAVE_FSR2"; [ -f "$DLSS/include/nvsdk_ngx_vk.h" ] && NEED="$NEED HAVE_DLSS"
for d in $NEED; do
    grep -q -- "-D$d" <<< "$CFRT" || { echo "the runtime was built without $d"; exit 1; }
done

B=$OUT/1nsane-recompiled
rm -rf "$B"
mkdir -p "$B/lib" "$B/include" "$B/builds" "$B/bin" "$B/tools" "$B/licenses"

echo "== the runtime"
# (only the objects of today's sources: build/ may still hold ones of files since moved to the toolkit)
RT_OBJS=$(for f in runtime/*.c runtime/*.cpp; do o=build/obj/rt_$(basename "${f%.*}").o; [ -f "$o" ] && echo "$o"; done
          ls build/obj/as_*.o build/obj/fsr2_*.o build/obj/rt_platform_win_res.o)
"$Z" ar rcs "$B/lib/libruntime.a" $RT_OBJS
cp "$R"/lib/*.a "$B/lib/"
for a in "$B"/lib/*.a; do case $a in */libvulkan-1.a|*/libMSVCRT.a|*/libOLDNAMES.a|*/libmsvcprt.a|*/libuuid.a) ;;
    *) "$STRIP" --strip-debug "$a" ;; esac; done    # (not the import library or the empty stand-ins)
[ -f "$DLSS/include/nvsdk_ngx_vk.h" ] && cp "$DLSS/lib/Windows_x86_64/x64/nvsdk_ngx_d.lib" "$B/lib/"   # (DLSS optional)
cp $AS/cpu/*.h $AS/win32/runtime.h runtime/port.h "$B/include/"   # (what the generated C includes: all the CPU headers, v0.2.46 on)
cp builds/gog_1_0.py builds/gog_1_0.manifest.sha256 "$B/builds/"
sha256sum gen/funcs.h | cut -c1-64 > "$B/FUNCS_SHA256"
REL=$(cat tools/release/VERSION)        # (the release, as 0.2.0-alpha; the launcher shows it)
echo "1nsane-recompiled $REL $(date -u +%Y-%m-%d) $(git rev-parse --short HEAD) windows" > "$B/VERSION"

echo "== beside the game: DLSS's library, libarchive and 7-Zip, ffmpeg"
[ -f build/nvngx_dlss.dll ] && cp build/nvngx_dlss.dll "$B/bin/"
cp "$W/libarchive/libarchive-13.dll" "$W/7zip/7z.exe" "$W/ffmpeg-exe/ffmpeg.exe" "$B/bin/"

echo "== the translator: its Python files on python-build-standalone's Python with Capstone"
TR=third_party/antistatic/translator
cp $TR/*.py "$B/tools/"
cp -a "$W/python-win/python" "$B/python"
rm -rf "$B/python/Lib/test" "$B/python/Lib/idlelib" "$B/python/Lib/tkinter" "$B/python/Lib/turtledemo" \
       "$B/python/Lib/ensurepip" "$B/python/tcl" "$B/python/include" "$B/python/libs"
cp -r "$W/capstone-win/capstone" "$B/python/Lib/site-packages/"
find "$B/python" -name __pycache__ -prune -exec rm -r {} +

echo "== the launcher"
"$Z" cc -target $T -O2 -s $PREFIX -Igen -I"$R/inc" -o "$B/1nsane-recompiled.exe" launcher/launcher.c launcher/sha256.c \
    build/obj/rt_platform_win_res.o "$R/lib/libSDL3.a" -L"$R/lib" -lfreetype $SYSLIBS -static $GUI
rm -f "$B"/*.pdb

echo "== Zig, the fan pack's list, innoextract"
cp -a "$ZW" "$B/zig"
rm -rf "$B/zig/doc"
PACK=https://github.com/AntAir267/1nsane-recompiled-fan-pack/releases/download/v1
{ echo "url $PACK"
  sums=$(curl -fsSL "$PACK/SHA256SUMS")
  rel=$(curl -fsSL https://api.github.com/repos/AntAir267/1nsane-recompiled-fan-pack/releases/tags/v1)
  for f in fan-cars.tar fan-maps.tar; do
      size=$(printf '%s' "$rel" | python3 -c "import json,sys; print(next(a['size'] for a in json.load(sys.stdin)['assets'] if a['name']==sys.argv[1]))" "$f")
      echo "$(printf '%s\n' "$sums" | grep " $f\$" | cut -c1-64) $size $f"
  done; } > "$B/fanpack.txt"
[ "$(wc -l < "$B/fanpack.txt")" = 3 ] || { echo "the fan pack's list is incomplete"; exit 1; }
cp "$INNO/innoextract.exe" "$B/innoextract.exe"
cp -r "$INNO/license" "$B/innoextract-license"

echo "== the licences (every part the download carries; CREDITS.md names them)"
L=$B/licenses
mkdir -p "$L/FreeType" "$L/FFmpeg" "$L/FidelityFX-FSR2" "$L/DLSS" "$L/Zig" "$L/Python" "$L/capstone" "$L/SDL3" \
         "$L/zlib" "$L/libarchive" "$L/7-Zip"
cp "$W/freetype/LICENSE.TXT" "$W/freetype/FTL.TXT" "$L/FreeType/"
cp "$TP/ffmpeg-8.0.1/COPYING.LGPLv2.1" "$L/FFmpeg/"
{ echo "bin/ffmpeg.exe is FFmpeg 8.0.1 (LGPL 2.1 or later), built unchanged from its source release"
  echo "ffmpeg-8.0.1.tar.xz (from https://ffmpeg.org/releases/, and beside this download: SOURCES.txt) with"
  echo "Zig 0.17.0 (zig cc -target x86_64-windows-gnu) and:"
  echo "configure $(cat "$W/ffmpeg-exe/configure-flags.txt")"; } > "$L/FFmpeg/SOURCE.txt"
cp "$TP/FidelityFX-FSR2/LICENSE.txt" "$L/FidelityFX-FSR2/"
[ -f "$DLSS/LICENSE.txt" ] && cp "$DLSS/LICENSE.txt" "$L/DLSS/" || rmdir "$L/DLSS"     # (DLSS is optional: without it, no notice)
cp "$ZW/LICENSE" "$L/Zig/"
for d in libcxx libcxxabi libunwind; do cp "$ZW/lib/$d/LICENSE.TXT" "$L/Zig/$d-LICENSE.TXT"; done
[ -f "$ZW/lib/libc/mingw/COPYING" ] && cp "$ZW/lib/libc/mingw/COPYING" "$L/Zig/MinGW-w64-COPYING.txt"
cp "$W/python-win/python/LICENSE.txt" "$L/Python/"
cp "$W"/capstone-win/capstone-*.dist-info/LICENSE.TXT "$L/capstone/"
cp "$TP"/SDL3-*/LICENSE.txt "$L/SDL3/"
cp "$W/zlib/LICENSE" "$L/zlib/"
cp "$W/libarchive/COPYING" "$L/libarchive/"
cp "$W/7zip/License.txt" "$W/7zip/unRarLicense.txt" "$W/7zip/readme.txt" "$L/7-Zip/"
cp assets/1nsanefont/README.md "$L/1nsaneFont-README.md"
cp CREDITS.md LICENSE "$L/"
cp third_party/antistatic/LICENSE "$L/AntiStatic-LICENSE.txt"

echo "== the LGPL parts' exact sources, to publish beside the zip"
rm -rf "$OUT/sources"; mkdir -p "$OUT/sources"
for s in "${SRC[@]}"; do cp "$TP/downloads/$s" "$OUT/sources/"; done
cat > "$L/SOURCES.txt" <<'EOF'
Two parts of this download are under the GNU LGPL, and their exact sources are published with it,
as files beside the zip on the release page it came from:

- bin/ffmpeg.exe, FFmpeg 8.0.1: ffmpeg-8.0.1.tar.xz (also https://ffmpeg.org/releases/), built as
  FFmpeg/SOURCE.txt says.
- bin/7z.exe, 7-Zip 26.06 (its console program 7zz, CPP/7zip/Bundles/Alone2): 7z2606-src.tar.xz
  (also https://github.com/ip7z/7zip/releases), built unchanged with Zig 0.17.0 for
  x86_64-windows-gnu (makefile.gcc; its version resource left out). Its RAR code is under the unRAR
  licence restriction (7-Zip/unRarLicense.txt).
EOF

echo "== the privacy audit (every file)"
bash tools/release/audit.sh "$B" || { echo "windows.sh: the audit found this PC's names: no zip"; exit 1; }

echo "== zip"
ZIP=1NSANE_Recompiled-$REL-windows-x86_64.zip
rm -f "$OUT"/1NSANE_Recompiled-*windows-x86_64.zip
(cd "$OUT" && python3 -c '
import os, sys, zipfile
with zipfile.ZipFile(sys.argv[1], "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for d, dirs, files in os.walk(sys.argv[2]):
        dirs.sort()
        for f in sorted(files):
            p = os.path.join(d, f)
            z.write(p, p)
' "$ZIP" 1nsane-recompiled)        # (Python's zipfile: no zip program needed on the build PC)
(cd "$OUT" && sha256sum "$ZIP" > SHA256SUMS && cd sources && sha256sum * >> ../SHA256SUMS)
ls -la "$OUT/$ZIP" "$OUT/sources"
