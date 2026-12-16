#!/bin/bash
# tools/release/win_deps.sh [TP]: the Windows zip's own builds of its third-party pieces, made once on
# Linux with Zig 0.17.0 for x86_64-windows-gnu from the sources third_party/README.md lists, into
# TP/win/ (TP: third_party, or another checkout's). windows.sh then takes them from there.
#   freetype/    FreeType 2.15.0, the modules OpenType fonts need (static: the FONT option, the launcher)
#   libarchive/  libarchive 3.8.10 as libarchive-13.dll (mods.c loads it for RAR fan downloads), no
#                compression libraries (RAR needs none; mods.c reads zips itself)
#   7zip/        7-Zip 26.06's console 7zz (Bundles/Alone2, every format) as 7z.exe, static: the RAR 2.0
#                entries libarchive cannot unpack (mods.c)
#   ffmpeg-exe/  FFmpeg 8.0.1's ffmpeg.exe with only what the intro videos need (video.c), static
# Each is skipped when already built; delete its folder to build it again.
set -euo pipefail
export LC_ALL=C
cd "$(dirname "$0")/../.."
TP=$(realpath "${1:-third_party}")
W=$TP/win
T=$W/tools
JOBS=${JOBS:-${T7_JOBS:-8}}
for x in "$T/wcc" "$T/wcxx" "$T/war" "$T/wranlib" "$T/wcc-ff" "$T/toolchain.cmake" \
         "$TP/freetype-2.15.0/include/ft2build.h" "$TP/libarchive-3.8.10/CMakeLists.txt" \
         "$TP/7zip-26.06/CPP/7zip/Bundles/Alone2/makefile.gcc" "$TP/ffmpeg-8.0.1/configure"; do
    [ -e "$x" ] || { echo "needs $x (third_party/README.md)"; exit 1; }
done
export ZIG_GLOBAL_CACHE_DIR=$W/zig-cache ZIG_LOCAL_CACHE_DIR=$W/zig-cache

if [ ! -f "$W/freetype/lib/libfreetype.a" ]; then
    echo "== FreeType, with the modules OpenType fonts need (docs/INSTALL.ANY)"
    FT=$TP/freetype-2.15.0 O=$W/freetype/obj
    rm -rf "$W/freetype"; mkdir -p "$O" "$W/freetype/lib" "$W/freetype/include"
    cat > "$O/ftmodule_min.h" <<'EOF'
FT_USE_MODULE( FT_Module_Class, autofit_module_class )
FT_USE_MODULE( FT_Driver_ClassRec, tt_driver_class )
FT_USE_MODULE( FT_Driver_ClassRec, cff_driver_class )
FT_USE_MODULE( FT_Module_Class, psaux_module_class )
FT_USE_MODULE( FT_Module_Class, psnames_module_class )
FT_USE_MODULE( FT_Module_Class, pshinter_module_class )
FT_USE_MODULE( FT_Module_Class, sfnt_module_class )
FT_USE_MODULE( FT_Renderer_Class, ft_smooth_renderer_class )
EOF
    for s in base/ftsystem base/ftinit base/ftdebug base/ftbase base/ftbitmap base/ftglyph base/ftbbox base/ftmm \
             sfnt/sfnt truetype/truetype cff/cff psaux/psaux pshinter/pshinter psnames/psnames smooth/smooth \
             autofit/autofit gzip/ftgzip; do
        "$T/wcc" -O2 -DFT2_BUILD_LIBRARY '-DFT_CONFIG_MODULES_H=<ftmodule_min.h>' -I"$O" -I"$FT/include" \
            -c "$FT/src/$s.c" -o "$O/$(basename $s).o"
    done
    "$T/war" rcs "$W/freetype/lib/libfreetype.a" "$O"/*.o
    cp -r "$FT/include/ft2build.h" "$FT/include/freetype" "$W/freetype/include/"
    cp "$FT/LICENSE.TXT" "$FT/docs/FTL.TXT" "$W/freetype/"
fi

if [ ! -f "$W/libarchive/libarchive-13.dll" ]; then
    echo "== libarchive (a DLL, as mods.c loads it), without compression or crypto libraries"
    B=$W/libarchive-build
    rm -rf "$B" "$W/libarchive"; mkdir -p "$B" "$W/libarchive"
    cmake -S "$TP/libarchive-3.8.10" -B "$B" -DCMAKE_TOOLCHAIN_FILE="$T/toolchain.cmake" -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_SHARED_LIBS=ON -DENABLE_TEST=OFF -DENABLE_TAR=OFF -DENABLE_CPIO=OFF -DENABLE_CAT=OFF \
        -DENABLE_UNZIP=OFF -DENABLE_INSTALL=OFF -DENABLE_ZLIB=OFF -DENABLE_BZip2=OFF -DENABLE_LZMA=OFF \
        -DENABLE_ZSTD=OFF -DENABLE_LZ4=OFF -DENABLE_LZO=OFF -DENABLE_LIBB2=OFF -DENABLE_LIBXML2=OFF \
        -DENABLE_EXPAT=OFF -DENABLE_PCREPOSIX=OFF -DENABLE_PCRE2POSIX=OFF -DENABLE_OPENSSL=OFF \
        -DENABLE_MBEDTLS=OFF -DENABLE_NETTLE=OFF -DENABLE_CNG=OFF -DENABLE_ICONV=OFF -DENABLE_ACL=OFF \
        -DENABLE_XATTR=OFF -DENABLE_WERROR=OFF > "$B/cmake.log"
    cmake --build "$B" -j"$JOBS" --target archive > "$B/build.log"
    dll=$(find "$B" -name '*archive*.dll' | head -1)
    [ -n "$dll" ] || { echo "libarchive: no DLL built (see $B/build.log)"; exit 1; }
    cp "$dll" "$W/libarchive/libarchive-13.dll"
    cp "$TP/libarchive-3.8.10/COPYING" "$W/libarchive/COPYING"
fi

if [ ! -f "$W/7zip/7z.exe" ]; then
    echo "== 7-Zip's console program (Alone2: every format, RAR included), static"
    S=$TP/7zip-26.06 B=$W/7zip-build
    rm -rf "$B" "$W/7zip"; mkdir -p "$B" "$W/7zip"
    # its resource (version and icon only) left out: an empty object in its place
    printf '#!/bin/sh\nfor o; do :; done\necho > "$o.c" && %s -c "$o.c" -o "$o" && rm -f "$o.c"\n' "$T/wcc" > "$B/norc"
    chmod +x "$B/norc"
    make -C "$S/CPP/7zip/Bundles/Alone2" -f makefile.gcc -j"$JOBS" IS_MINGW=1 MSYSTEM=MINGW64 O="$B" \
        CC="$T/wcc" CXX="$T/wcxx" RC="$B/norc" CFLAGS_WARN_WALL= LIB_HTMLHELP= LFLAGS_STRIP=-s > "$B/build.log" 2>&1 \
        || { tail -30 "$B/build.log"; exit 1; }
    cp "$B/7zz.exe" "$W/7zip/7z.exe"
    cp "$S/DOC/License.txt" "$S/DOC/unRarLicense.txt" "$S/DOC/readme.txt" "$W/7zip/"
fi

if [ ! -f "$W/ffmpeg-exe/ffmpeg.exe" ]; then
    echo "== a small ffmpeg: the intro videos are AVI with Indeo 5 and PCM, decoded to raw pictures and sound"
    B=$W/ffmpeg-exe-build
    rm -rf "$B" "$W/ffmpeg-exe"; mkdir -p "$B" "$W/ffmpeg-exe"
    FFCONF="--target-os=mingw32 --arch=x86_64 --enable-cross-compile --enable-w32threads
            --disable-everything --disable-autodetect --disable-doc --disable-ffplay --disable-ffprobe
            --disable-network --disable-debug --disable-x86asm --enable-protocol=file,pipe --enable-demuxer=avi
            --enable-decoder=indeo5,pcm_s16le --enable-encoder=rawvideo,pcm_s16le --enable-muxer=rawvideo,pcm_s16le
            --enable-filter=scale,format,aresample,aformat,null,anull --extra-ldflags=-static"
    # (the tools by name, found on PATH: ffmpeg.exe keeps its configure line, which named this PC's paths)
    (cd "$B" && PATH="$T:$PATH" "$TP/ffmpeg-8.0.1/configure" $FFCONF --cc=wcc-ff --cxx=wcxx --ar=war \
        --ranlib=wranlib --nm=nm > configure.log 2>&1 && PATH="$T:$PATH" make -j"$JOBS" ffmpeg.exe > make.log 2>&1) \
        || { tail -30 "$B/configure.log" "$B/make.log" 2>/dev/null; exit 1; }
    cp "$B/ffmpeg.exe" "$W/ffmpeg-exe/"
    echo "$FFCONF" | tr -s ' \n' ' ' > "$W/ffmpeg-exe/configure-flags.txt"
fi
ls -la "$W/freetype/lib/libfreetype.a" "$W/libarchive/libarchive-13.dll" "$W/7zip/7z.exe" "$W/ffmpeg-exe/ffmpeg.exe"
