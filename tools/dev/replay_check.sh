#!/bin/bash
# a fan car's replay through the TV cameras (issue #21: seats showing through chrome bodies), 80T's settings; VEHICLE (vwcon)
cd ~/DevWork/1nsane-native
make -j"$T7_JOBS" build/1nsane > work/t21.make.log 2>&1 || exit 1
rm -rf work/t21; mkdir -p work/t21/r.user work/t21/f
printf 'cars %s\n' ~/.local/share/1nsane-native/modcache/Vehicles > work/t21/r.user/mods.txt
K='5000:RETURN*4,5400:DOWN*4,5500:RETURN*4,5700:DOWN*4,5740:DOWN*4,5780:DOWN*4,5900:RIGHT*4,6200:RIGHT*4,6500:RIGHT*4'
KEEP=1 INSANE_MODS=1 VEHICLE=${VEHICLE:-vwcon} OPTS="shadows = raytraced; mods = on; antialiasing = fsr; render_scale = native; ambient_occlusion = on; reflections = raytraced; distance_fade = on; smoke = volumetric" \
  INSANE_OPP_WIN=4600 MORE_KEYS="$K" SIZE=1920x1080 INSANE_DUMP_FRAMES=work/t21/f INSANE_DUMP_LIST=5850,5910 \
  tools/dev/race.sh work/t21/r 3 algeria original 6700 | head -1
