#!/bin/bash
# The shim for the moto g power 5G - 2023 (devonn, MT6855), as the raw arm64 Image that LK starts directly
# (device.conf boot lk-shim): out/devonn/Image. tools/lkshim_bootimg.py appends the payload and gzips it into the
# phone's own boot image. The boot-args record (bootrec.c) is read, with mp_bootrec=1, from LUN 2's partition that
# mp_ufsroot= names on this SoC's UFS host (0x112b0000); devonn's device.conf starts with mp_bootrec=0.
# CHECK_ABS=path/to/check-abs.py checks that nothing needs an absolute address (the shim runs where LK puts it).
# Arguments go to the compiler (-DMAPPLE_RELEASE=1: nothing on the screen unless the boot fails).
set -euo pipefail
cd "$(dirname "$0")"
CFLAGS="--target=aarch64-none-elf -I. -I../../../kernel/mediatek/common/iokit/Kernel/arm -O2 -ffreestanding -nostdlib -fno-pic -mgeneral-regs-only -mstrict-align -fno-stack-protector -Wall -Wextra -DMT6781_SHIM -DDEVONN -DSHIM_APPENDED_PAYLOAD -DUFS_BASE=0x112b0000UL $*"
LLD=${LLD:-ld.lld}
mkdir -p out/devonn
OBJS=()
for f in start.S mt6855.c console.c fdt.c gpueb.c holes.c identity.c loader.c bootrec.c; do
	o=out/devonn/${f%.*}.o
	clang $CFLAGS -c $f -o $o
	OBJS+=($o)
done
[ -z "${CHECK_ABS:-}" ] || python3 "$CHECK_ABS" out/devonn/mt6855.o out/devonn/console.o out/devonn/fdt.o out/devonn/gpueb.o out/devonn/holes.o out/devonn/identity.o out/devonn/loader.o out/devonn/bootrec.o
$LLD -T shim.ld --build-id=none -N "${OBJS[@]}" -o out/devonn/shim.elf
$LLD -T shim.ld --build-id=none -N "${OBJS[@]}" --oformat=binary -o out/devonn/Image
size=$(python3 -c "import struct,sys; d=open('out/devonn/Image','rb').read(64); print(struct.unpack_from('<Q', d, 16)[0])")
python3 -c "f=open('out/devonn/Image','r+b'); f.truncate($size)"
ls -l out/devonn/Image
