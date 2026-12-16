Third-party sources fetched and built locally (not committed):

- SDL3 (zlib licence): official source release from github.com/libsdl-org/SDL, unpacked here
  as SDL3-<version>/ and installed into sdl3/ (static library + headers) by the build.
- NVIDIA DLSS SDK 310.9.1 (NVIDIA RTX SDKs licence, DLSS/LICENSE.txt): cloned from
  github.com/NVIDIA/DLSS at tag v310.9.1 into DLSS/ (its Linux and ARM libraries and git history
  can be removed: DLSS/SOURCE.txt). The build
  takes its headers, lib/Windows_x86_64/x64/nvsdk_ngx_d.lib (linked with lld, runtime/dlss.h) and
  copies lib/Windows_x86_64/rel/nvngx_dlss.dll next to the program. Windows only so far; without
  the folder the game builds without DLSS (ANTI-ALIASING offers OFF, 4X and FSR).
- FidelityFX Super Resolution 2.2.1 (MIT licence, Advanced Micro Devices): source cloned from
  github.com/GPUOpen-Effects/FidelityFX-FSR2 at tag v2.2.1 into FidelityFX-FSR2/. Its tools/sc folder holds Windows programs; they are never run
  here: the shaders are compiled with the Linux Vulkan tools instead. The build takes only its
  API and Vulkan backend (src/ffx-fsr2-api, as AMD ships them; runtime/fsr2_compat.h stands in
  for two Windows library calls), with the shader permutations tools/fsr2_shaders.py compiles
  with glslangValidator into build/fsr2/. Without the folder the game builds without FSR (its
  ANTI-ALIASING offers OFF and 4X). A program built with it carries this notice:

      FidelityFX Super Resolution 2.2
      Copyright (c) 2022-2023 Advanced Micro Devices, Inc. All rights reserved.

      Permission is hereby granted, free of charge, to any person obtaining a copy
      of this software and associated documentation files (the "Software"), to deal
      in the Software without restriction, including without limitation the rights
      to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
      copies of the Software, and to permit persons to whom the Software is
      furnished to do so, subject to the following conditions:

      The above copyright notice and this permission notice shall be included in
      all copies or substantial portions of the Software.

      THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
      IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
      FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL THE
      AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
      LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
      OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
      THE SOFTWARE.

For the player download (tools/release/linux.sh), also:

- Zig 0.17.0 (MIT licence): the official Linux x86_64 build from ziglang.org, unpacked as
  zig-x86_64-linux-0.17.0/. It builds the download, and the download carries it (without doc/) to
  compile the player's translation.
- SDL3 again, built with that Zig for glibc 2.31 into sdl3-rel/: rel-tools/ holds zcc, zcxx, zar
  and zranlib (`zig cc -target x86_64-linux-gnu.2.31`, and so on); configure SDL3-<version> in
  SDL3-build-rel/ with CMAKE_C_COMPILER, CMAKE_AR and CMAKE_RANLIB set to them,
  CMAKE_C_FLAGS="-idirafter /usr/include -idirafter /usr/include/x86_64-linux-gnu",
  CMAKE_LIBRARY_PATH=/usr/lib/x86_64-linux-gnu, SDL_SHARED=OFF, SDL_STATIC=ON,
  SDL_X11_XSCRNSAVER=OFF, CMAKE_BUILD_TYPE=Release, CMAKE_INSTALL_PREFIX=sdl3-rel; then build
  and install.
- python-standalone/: CPython 3.14.8 for any Linux with glibc 2.17 or later, from
  github.com/astral-sh/python-build-standalone (release 20261020,
  cpython-3.14.8+20261020-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz, 36,606,645
  bytes, sha256 b88a4ac994ac55c35a03a3672103618d5c5d5bf342db7b2093b8d328b6516b42, as its
  SHA256SUMS lists), unpacked as python/. The download carries it, without Tk and the test
  suite, to run the translator's Python files (this computer's own Python needs glibc 2.38).
- pack-venv/: a Python virtual environment with Capstone (5.0.9; its manylinux build needs
  glibc 2.14), whose package the download puts beside that Python, and PyInstaller (6.22).
- appimagetool-x86_64.AppImage, from github.com/AppImage/appimagetool (continuous release), and
  appimage-runtime-x86_64, the runtime it puts at the front of an AppImage (it fetches one from
  github.com/AppImage/type2-runtime each time otherwise; this one was taken from the front of
  the first AppImage it made, up to its --appimage-offset).
- innoextract 1.9 (zlib licence, Daniel Scharrer): the author's ready-made builds from
  github.com/dscharrer/innoextract (release 1.9: innoextract-1.9-linux.tar.xz and
  innoextract-1.9-windows.zip, signed with key 28555A66D7E1DEC9), in innoextract/: bin/amd64's
  program copied up as innoextract, the Windows one as innoextract.exe, and its license/ folder
  (the libraries built into it: Boost, liblzma, bzip2, zlib, libstdc++). It unpacks the GOG
  installer for the player without running it.

For the Windows download (tools/release/windows.sh, cross-built on Linux with the Linux Zig above; no
MSYS2), also, in win/ unless said otherwise:

- zig-x86_64-windows-0.17.0/: the official Windows build of the same Zig (ziglang.org,
  zig-x86_64-windows-0.17.0.zip, sha256 b5663f69581dcf391293fbf16c06cb80d81d806545ce618b4d0bab7f0eb8c428),
  which the zip carries to compile the player's translation. (Taken from td6-native's copy.)
- python-win/python/: CPython 3.14.8 for Windows from python-build-standalone (release 20261020,
  cpython-3.14.8+20261020-x86_64-pc-windows-msvc-install_only_stripped.tar.gz, sha256
  6761cf0dd740591df7643cf55fd03913c8ec7ddd88b419fe2f170abe3479e198): the zip carries it, without Tk
  and the test suite, to run the translator's Python files.
- capstone-win/: capstone-5.0.9-py3-none-win_amd64.whl from PyPI, unpacked (sha256
  732cedbbb56d42e723f14d7af6387f1454194a820b4b96b56d1e53f865ef85d0).
- tools/: wcc, wcxx, war, wranlib, wrc (`zig cc -target x86_64-windows-gnu` and so on), wcc-ff (wcc
  without the GNU ld options FFmpeg's configure adds for MinGW, which lld refuses) and
  toolchain.cmake, a CMake toolchain file using them.
- sdl3/: SDL3 3.4.18 built with that toolchain (SDL_SHARED=OFF, SDL_STATIC=ON, SDL_TEST_LIBRARY=OFF);
  zlib/: zlib 1.3.1's sources compiled into zlib/lib/libz.a, headers and LICENSE beside it;
  vulkan/: Vulkan's headers and lib/libvulkan-1.a, an import library made with `zig dlltool` from
  vulkan-1.def (every vk* function the Linux loader exports, which covers all 1NSANE calls). These
  three as td6-native built them (its third_party/README.md).
- tools/release/win_deps.sh builds the rest into win/ from the sources below (unpacked here, the
  archives in downloads/): freetype/, libarchive/ (libarchive-13.dll), 7zip/ (7z.exe), ffmpeg-exe/.
- FreeType 2.15.0 (FreeType Licence): download.savannah.gnu.org/releases/freetype
  (freetype-2.15.0.tar.xz, sha256 93cd47eb719c325107f2d3cf087d06299e944c3b48a40b55537302304dea1dd5),
  unpacked as freetype-2.15.0/: the modules OpenType fonts need, for the runtime and the launcher.
- libarchive 3.8.10 (BSD licence): www.libarchive.org/downloads (libarchive-3.8.10.tar.xz, sha256
  56cad765459d5ee25a3b761f90c47d99379d28297fbfb72d908880d6b875fb96, with its .asc), unpacked as
  libarchive-3.8.10/: a DLL without compression or crypto libraries (RAR needs none), loaded by
  mods.c for RAR fan downloads.
- 7-Zip 26.06 (LGPL 2.1 with the unRAR restriction): github.com/ip7z/7zip/releases/download/26.06
  (7z2606-src.tar.xz, sha256 a4e374c8f864f51df48c2cfd0e1413ec3b2ea030deae852d6a655402ebb61ac4, as
  GitHub's release lists it), unpacked into 7zip-26.06/: its console 7zz (Bundles/Alone2) as 7z.exe,
  for the RAR 2.0 entries libarchive cannot unpack. The zip's release carries the source archive.
- FFmpeg 8.0.1 (LGPL 2.1 or later): ffmpeg-8.0.1.tar.xz from ffmpeg.org (sha256
  05ee0b03119b45c0bdb4df654b96802e909e0a752f72e4fe3794f487229e5a41, with its .asc), unpacked as
  ffmpeg-8.0.1/: ffmpeg.exe with only what the intro videos use (AVI, Indeo 5, PCM, raw output). The
  zip's release carries the source archive.
- DLSS/ as above (NVIDIA DLSS SDK 310.9.1); innoextract/win/ (the author's Windows build, as above).

Testing the Windows build under Wine (Proton 10): Wine keeps the low memory the program needs for its
own allocations, so runs need td6-native's tools/dev/wine_lowfree.c (LD_PRELOAD into Wine; it says why).
