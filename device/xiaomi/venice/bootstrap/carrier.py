#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build a host-only, 48 MiB payload carrier for the Venice RAM layout."""
import argparse
from hashlib import sha256
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

from first_install import PORT, external, need
from memory_map import apply

UEFI = PORT / "uefi"
BASE, APP, FD = 0xc7800000, 0xc7880000, 0xc7a00000
WINDOW, PAYLOAD, HEAP, GKI, END = 0xc8000000, 0xcc500000, 0xcf500000, 0xd0000000, 0xd2960000
TOTAL = END - BASE
PAGE = 4096
MU_REV = "cfb93724a06ff86ff5ba971413368a7809ee42a5"
STOCK_GKI = "b96b9dd3fa4f42dda0a7e8c5576c88382a1293ec6a583898050ab8097f48aa36"


def read(path, limit):
    need(path.is_file() and 0 < path.stat().st_size <= limit, "missing or oversized carrier input")
    return path.read_bytes()


def android_kernel(path):
    raw = read(path, 96 << 20)
    need(raw[:8] == b"ANDROID!" and len(raw) == 96 << 20, "expected stock boot.img")
    fields = struct.unpack_from("<9I", raw, 8)
    need(fields == (42674688, 0, 0, 1584, 0, 0, 0, 0, 4), "wrong boot image format")
    data = raw[PAGE:PAGE+fields[0]]
    need(sha256(data).hexdigest() == STOCK_GKI, "different GKI revision")
    return data


def shim(tmp):
    src = UEFI / "BootShim"
    for name in ("stage.S", "stamp.c"):
        subprocess.run(["clang", "--target=aarch64-none-elf", "-std=c11", "-O2", "-ffreestanding",
                        "-mgeneral-regs-only", "-mstrict-align", "-fno-builtin", "-fno-stack-protector",
                        "-fno-unwind-tables", "-fno-pic", f"-DIMAGE_BYTES={TOTAL}", f"-DGKI_AT={GKI-BASE}",
                        "-c", src / name, "-o", name+".o"], cwd=tmp, check=True)
    subprocess.run(["ld.lld", "-T", src / "entry.ld", "--no-undefined", "--fatal-warnings",
                    "stage.S.o", "stamp.c.o", "-o", "entry.elf"], cwd=tmp, check=True)
    subprocess.run(["llvm-objcopy", "-O", "binary", "entry.elf", "entry.bin"], cwd=tmp, check=True)
    code = read(tmp / "entry.bin", 65536)
    need(code[56:60] == b"ARMd" and struct.unpack_from("<3Q", code, 8) == (0, TOTAL, 10), "bad shim")
    return code


def resident(tmp, mu, efi_size, payload_size):
    rev = subprocess.check_output(["git", "-C", mu, "rev-parse", "HEAD"], text=True).strip()
    need(rev == MU_REV, "use the pinned Mu BaseCore revision")
    tools = mu / "BaseTools"
    host = tmp / "Host"
    shutil.copytree(UEFI / "Host", host)
    apply(host)
    conf = tmp / "Conf"
    conf.mkdir()
    for name in ("target", "tools_def", "build_rule"):
        shutil.copyfile(tools / "Conf" / (name+".template"), conf / (name+".txt"))
    bin_dir = tmp / "toolchain"
    bin_dir.mkdir()
    for tool in ("clang", "llvm-lib", "llvm-rc", "lld-link"):
        located = shutil.which(tool)
        need(located, "missing "+tool)
        (bin_dir / tool).symlink_to(located)
    env = dict(os.environ, WORKSPACE=str(tmp), EDK_TOOLS_PATH=str(tools), CONF_PATH=str(conf),
               PYTHON_COMMAND=sys.executable, PYTHONDONTWRITEBYTECODE="1", CLANG_BIN=str(bin_dir)+"/",
               PACKAGES_PATH=os.pathsep.join(map(str, (tmp, mu))),
               PATH=os.pathsep.join([str(tools / "Source/C/bin"), str(tools / "BinWrappers/PosixLike"),
                                     os.environ["PATH"]]))
    subprocess.run(["build", "-p", "Host/Host.dsc", "-a", "AARCH64", "-t", "CLANGPDB",
                    "-b", "RELEASE", "-D", f"HAKI_EFI_BYTES={efi_size}",
                    "-D", f"HAKI_XNUP_BYTES={payload_size}"], cwd=tmp, env=env, check=True)
    image = read(tmp / "Build/HakiHost/RELEASE_CLANGPDB/FV/HAKI_HOST.fd", 4 << 20)
    need(len(image) == 4 << 20, "wrong resident FD size")
    return image


def main():
    os.umask(0o077)
    p = argparse.ArgumentParser(description=__doc__)
    for arg in ("work", "mu", "efi", "stock-boot"):
        p.add_argument("--"+arg, type=Path, required=True)
    args = p.parse_args()
    work = external(args.work)
    gki = android_kernel(external(args.stock_boot))
    app = read(external(args.efi), 0x40000)
    xnup = read(work / "root.xnup", HEAP-PAYLOAD-1)
    need(app[:2] == b"MZ" and xnup[:4] == b"XNUP", "expected EFI and XNUP")
    with tempfile.TemporaryDirectory(dir=work) as d:
        tmp = Path(d)
        code = shim(tmp)
        fd = resident(tmp, external(args.mu), len(app), len(xnup))
        with (tmp / "carrier").open("xb") as out:
            out.write(struct.pack("<8s9I", b"ANDROID!", TOTAL, 0, 0, 1584, 0, 0, 0, 0, 4))
            out.truncate(PAGE+TOTAL)
            for addr, data, stop in ((BASE, code, BASE+65536), (APP, app, BASE+0xc0000),
                                     (FD, fd, WINDOW), (PAYLOAD, xnup, HEAP), (GKI, gki, END)):
                need(addr+len(data) <= stop, "RAM image overlap")
                out.seek(PAGE+addr-BASE)
                out.write(data)
            out.flush()
            os.fsync(out.fileno())
        os.link(tmp / "carrier", work / "candidate-ram-only.img")
    print("Experimental RAM image only. Never write this file into a boot partition.")


if __name__ == "__main__":
    main()
