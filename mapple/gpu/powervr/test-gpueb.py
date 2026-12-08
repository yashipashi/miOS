#!/usr/bin/env python3
"""Replay devonn's live LK assignments on Motorola's stock DTB; compile in /tmp."""
import shutil
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
SHIM = ROOT / "mapple/loader/shim"
GPU = "/soc/gpueb@13c00000"
RES = "/reserved-memory/mblock-34-me_GPUEB_SHARED"


def run(*args):
    subprocess.run(args, check=True)


def main():
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        obj = tmp / "gpueb.o"
        binary = tmp / "test"
        headers = "-I" + str(ROOT / "kernel/mediatek/common/iokit/Kernel/arm")
        run("cc", headers, "-std=c11", "-Wall", "-Wextra", "-Werror", "-c", SHIM / "gpueb.c", "-o", obj)
        run("c++", headers, "-std=c++17", "-Wall", "-Wextra", "-Werror", HERE / "test-gpueb.cpp", obj, "-o", binary)
        pvr = ROOT / "kernel/mediatek/common/gpu/pvr"
        includes = ["-I" + str(pvr / part) for part in (pvr / "xnu/ddk_includes.txt").read_text().split()]
        allocation = tmp / "allocation"
        run("clang", "-w", "-O2", "-ffunction-sections", "-fdata-sections", "-Wl,-dead_strip",
            "-D__KERNEL__", "-DPVR_XNU_HOST=1", "-DSUPPORT_TRUSTED_DEVICE=1",
            "-include", pvr / "xnu/config_kernel_xnu.h", *includes,
            HERE / "test-td-allocation.c", "-o", allocation)
        run(allocation)
        stock = ROOT / "stock/devonn-vendor/dt/stock.dtb"
        run(binary, stock, "0")
        live = tmp / "live.dtb"
        shutil.copyfile(stock, live)
        run("fdtput", "-c", live, RES)
        run("fdtput", "-ts", live, RES, "compatible", "mediatek,me_GPUEB_SHARED")
        run("fdtput", live, RES, "no-map")
        run("fdtput", "-tx", live, RES, "reg", "0", "7d600000", "0", "200000")
        run("fdtput", "-tx", live, GPU, "gpueb_mem_addr", "0", "7d600000")
        run("fdtput", "-tx", live, GPU, "gpueb_mem_size", "0", "200000")
        run(binary, live, "1")
        mutations = [
            ("-d", RES, "no-map"),
            ("-ts", RES, "compatible", "mediatek,unrelated"),
            ("-tx", RES, "reg", "0", "7d600000", "0", "1f0000"),
            ("-tx", GPU, "gpueb_mem_addr", "0", "7d200000"),
            ("-tx", GPU, "gpueb_mem_table", "0", "1000", "1", "200000", "2", "180000"),
            ("-tx", GPU, "gpueb_mem_table", "0", "1000", "0", "32000", "2", "180000"),
            ("-tx", GPU, "send_table", "9", "0", "6"),
            ("-d", GPU, "recv_name_table"),
            ("-tx", GPU, "gpueb-support", "0"),
        ]
        for option, node, key, *values in mutations:
            changed = tmp / "bad.dtb"
            shutil.copyfile(live, changed)
            run("fdtput", option, changed, node, key, *values)
            run(binary, changed, "0")
        truncated = tmp / "truncated"
        truncated.write_bytes(live.read_bytes()[:50])
        run(binary, truncated, "0")
        print("GPUEB: live LK assignment, vendor mailbox ABI, protected suballocations and ten invalid DT inputs passed")


if __name__ == "__main__":
    main()
