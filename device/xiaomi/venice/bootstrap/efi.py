#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the experimental single-CPU md0 EFI child, with no device transport."""
import argparse
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

from first_install import ROOT, PORT, external, need, python

UEFI = PORT / "uefi"
MD0 = UEFI / "md0"
BOOT = Path("arch/arm64/boot")


def profile(payload):
    need(payload.is_file() and 8 < payload.stat().st_size < 48 << 20, "missing or oversized XNUP")
    buf = payload.read_bytes()
    need(struct.unpack_from("<4sI", buf) == (b"XNUP", len(buf)-8), "invalid XNUP")
    offset = 8
    entries = {}
    while offset + 24 <= len(buf):
        raw, size, reserved = struct.unpack_from("<16sII", buf, offset)
        offset += 24
        key = raw.rstrip(b"\0")
        if not key:
            need(size == reserved == 0 and offset == len(buf), "invalid trailer")
            break
        need(key not in entries and reserved == 0 and 0 < size <= len(buf)-offset, "bad XNUP member")
        entries[key] = memoryview(buf)[offset:offset+size]
        offset += (size+15) & ~15
    else:
        raise ValueError("unterminated XNUP")
    need(set(entries) == {b"kernel", b"ramdisk", b"identity", b"cmdline"}, "unexpected XNUP members")
    args = bytes(entries[b"cmdline"])
    need(len(args) <= 700 and args.endswith(b"\0") and b"\0" not in args[:-1], "bad command line")
    command = args[:-1].decode("ascii")
    tokens = command.split()
    need([t for t in tokens if t.startswith("cpus=")] == ["cpus=1"] and "rd=md0" in tokens,
         "this bring-up loader requires one CPU and md0")
    need(not any(t.partition("=")[0] in {"ab_switch_b", "ufs_write", "bootcpu", "cpumask"}
                 and t.partition("=")[2] != "0" for t in tokens), "unsupported storage or CPU options")
    return command, len(entries[b"ramdisk"])


def patch(root, path):
    with path.open("rb") as src:
        subprocess.run(["patch", "-s", "-f", "-F", "0", "-p1"], cwd=root, stdin=src, check=True)


def stage(tmp, work):
    command, ramdisk = profile(work / "root.xnup")
    boot = tmp / BOOT
    (boot / "src").mkdir(parents=True)
    for file in ("loader.c", "efi.h"):
        shutil.copyfile(ROOT / BOOT / file, boot / file)
    shutil.copytree(ROOT / BOOT / "src", boot / "src", dirs_exist_ok=True)
    for step in ("run-single", "venice-cpu-properties", "loader-board", "resident-profile"):
        patch(tmp, MD0 / (step+".patch"))
    shutil.copyfile(UEFI / "platform/loader-board/venice_board.h", boot / "src/venice_board.h")
    shutil.copyfile(UEFI / "platform/venice_loader.h", boot / "src/venice_loader.h")
    patch(boot, MD0 / "ufs-linked/provider/loader.patch")
    loader = boot / "loader.c"
    code = loader.read_text()
    for old, new in (
        ('#include "src/logstore.c"', '#include "boot_mailbox.h"\n#include "src/logstore.c"'),
        ('\tST = st;', '\tif (!vpm_bind(st, image)) return EFI_ERROR_BIT | 3;\n\tST = st;'),
        ('pi.ramdisk_size != 32768', f'pi.ramdisk_size != {ramdisk}'),
    ):
        need(code.count(old) == 1, "unsupported upstream loader revision")
        code = code.replace(old, new, 1)
    loader.write_text(code)
    shutil.copyfile(work / "apple_identity.h", tmp / "identity.h")
    python(ROOT / "tools/boards.py", "--devices", PORT / "target", "gen", "--out", tmp)
    table = tmp / "platforms.h"
    if "static const struct platform platform_venice " not in table.read_text():
        with table.open("a") as out:
            out.write('\n#include "venice_platform.h"\n')
    (tmp / "profile.h").write_text(
        "#define VENICE_MD0_COMMAND " + json.dumps(command) + "\n"
        "#define PAYLOAD_BASE 0xCC500000ULL\n#define PAYLOAD_MAX_SIZE 0x03000000ULL\n")
    return boot


def build(work, mu):
    lib = mu / "MdePkg/Library/BaseFdtLib/libfdt/libfdt"
    need((lib / "fdt.c").is_file(), "Mu BaseCore requires its libfdt submodule")
    with tempfile.TemporaryDirectory(dir=work) as scratch:
        tmp = Path(scratch)
        boot = stage(tmp, work)
        flags = ["clang", "--target=aarch64-unknown-windows", "-ffreestanding", "-fno-builtin",
                 "-fno-stack-protector", "-fshort-wchar", "-mgeneral-regs-only", "-mstrict-align", "-O1",
                 "-DHAKIOS_VENICE_SINGLE_CPU", "-DHAKIOS_VENICE_COMPACT", "-include", tmp / "profile.h",
                 "-ffunction-sections", "-fdata-sections", "-fno-autolink"]
        for path in (tmp, boot, MD0 / "include", lib, UEFI / "platform/loader-board", MD0 / "observer",
                     MD0 / "provider", MD0 / "ufs-linked/provider"):
            flags += ["-I", path]
        files = [boot / "loader.c", UEFI / "loader/Strings.c", MD0 / "observer/inner.c",
                 MD0 / "observer/observer.c", MD0 / "ufs-fast/export_fast.c", MD0 / "provider/provider_path.c"]
        files.extend(lib / name for name in ("fdt.c", "fdt_ro.c", "fdt_check.c", "fdt_sw.c"))
        objects = []
        for src in files:
            obj = tmp / (src.name+".obj")
            subprocess.run([*flags, "-c", src, "-o", obj], cwd=tmp, check=True)
            objects.append(obj)
        image = tmp / "venice-md0-48m.efi"
        subprocess.run(["lld-link", "/subsystem:efi_application", "/entry:efi_main", "/nodefaultlib",
                        "/Brepro", "/opt:ref", "/base:0", "/out:"+str(image), *objects], check=True, cwd=tmp)
        need(64 <= image.stat().st_size <= 0x40000, "EFI child too large for RAM layout")
        os.link(image, work / image.name)


if __name__ == "__main__":
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mu", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    args = parser.parse_args()
    build(external(args.work), external(args.mu))
