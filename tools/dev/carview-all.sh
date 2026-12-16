#!/bin/bash
# every car (stock and fan) in the car view on dark grey: work/cvall/frame_*.ppm + work/cvall.cars
cd ~/DevWork/1nsane-native
make -j"$T7_JOBS" build/1nsane > work/cvmake.log 2>&1 || { echo make failed; exit 1; }
FAN=1 BG=dark SIZE=1280x960 CARS=tools/dev/carview-cars.txt tools/dev/carview.sh work/cvall
