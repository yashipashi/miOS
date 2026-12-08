#!/bin/bash
# Package our two development tools, their private framework, and the compiled test shader.
set -euo pipefail

if [[ $# != 3 ]]; then
    echo "usage: $0 IPHONEOS_BUILD OUTPUT.tgz SIGNING_IDENTITY" >&2
    exit 2
fi
build=$(cd "$1" && pwd)
archive_dir=$(cd "$(dirname "$2")" && pwd)
archive="$archive_dir/$(basename "$2")"
identity=$3
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

stage="$work/MapplePVRTest"
framework=Frameworks/MapplePVRRenderer.framework
mkdir -p "$stage/Frameworks"
cp -R "$build/$framework" "$stage/Frameworks/"
cp "$build"/{mapple-pvr-runtime,surface-check,word-check.metallib} "$stage/"
codesign --force --sign "$identity" "$stage/$framework"
for name in mapple-pvr-runtime surface-check; do
    codesign --force --sign "$identity" --identifier "org.openmapple.PowerVR.$name" "$stage/$name"
done
for image in "$framework" mapple-pvr-runtime surface-check; do
    codesign --verify --strict "$stage/$image"
done
COPYFILE_DISABLE=1 /usr/bin/tar -czf "$work/package.tgz" -C "$work" MapplePVRTest
mv "$work/package.tgz" "$archive"
shasum -a 256 "$archive"
