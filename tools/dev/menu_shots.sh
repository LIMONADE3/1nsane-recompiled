#!/bin/bash
# menu screenshots from the main menu: KEYS (INSANE_KEYS) and DUMP (frame list); OUT folder
cd ~/DevWork/1nsane-native
O=${OUT:-work/menus}; rm -rf $O; mkdir -p $O/f $O/user
INSANE_ENHANCED=1 INSANE_GPU_OFFSCREEN=1 INSANE_GPU_OFFSCREEN_SIZE=1280x720 INSANE_KEYS="$KEYS" \
  INSANE_DUMP_FRAMES=$O/f INSANE_DUMP_LIST="$DUMP" \
  timeout 600 build/1nsane --game ~/.local/share/1nsane-native/game --user $O/user --test --frames ${FRAMES:-2000} --logfile $O/log.txt > /dev/null 2>&1
echo exit $?
