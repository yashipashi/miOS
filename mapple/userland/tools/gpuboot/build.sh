#!/bin/bash
# Build gpuboot (see gpuboot.c) into OUT (default ./out); install as /private/var/root/mapple-dev/autorun/10-gpu
# beside /private/var/root/mapple-dev/pvr-metal-publish, so mappled runs it at every boot.
set -e
cd "$(dirname "$0")"; out=${1:-out}; mkdir -p "$out"
xcrun -sdk iphoneos clang -arch arm64 -O2 -o "$out/gpuboot" gpuboot.c
codesign -f -s - --entitlements ../../../cellular/tools/memrd/memrd.entitlements "$out/gpuboot"
