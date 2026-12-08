#!/bin/bash
set -euo pipefail
src="$(cd "$(dirname "$0")" && pwd)"
out="${1:?pass the output executable path}"
mkdir -p "$(dirname "$out")"
xcrun --sdk iphoneos clang -target arm64-apple-ios16.0 -fobjc-arc -O2 -Wall \
    -framework Foundation -framework CoreFoundation "$src/cellservice.m" -o "$out"
codesign --force --sign - --identifier org.openmapple.cellular "$out"
