#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compile the freestanding Venice PID 1 on macOS, then create a Boot APFS on the host."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from first_install import PORT, ROOT, external, need, python


def compile_init(directory, signer):
    src = PORT / "init"
    sdk = subprocess.check_output(["xcrun", "--sdk", "iphoneos", "--show-sdk-path"], text=True).strip()
    target = "arm64e-apple-ios27.0"
    objects = []
    for name in ("entry.S", "init_v3_core.c", "init_v3.c"):
        obj = directory / (name + ".o")
        subprocess.run(["xcrun", "clang", "-isysroot", sdk, "-target", target, "-Oz",
                        "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
                        "-mgeneral-regs-only", "-I", src, "-c", src / name, "-o", obj], check=True)
        objects.append(obj)
    exe = directory / "init"
    subprocess.run(["xcrun", "ld", "-arch", "arm64e", "-static", "-e", "_start",
                    "-no_uuid", "-platform_version", "ios", "27.0", "27.0",
                    *objects, "-o", exe], check=True)
    subprocess.run(["codesign", "--sign", signer, "--identifier", "org.hakios.venice.init",
                    "--pagesize", "4096", "--timestamp=none", exe], check=True)
    return exe


def build(work, ios, signer):
    output = work / "flashboot.apfs"
    need(work.is_dir() and not os.path.lexists(output), "use a prepared workspace without a Boot volume")
    need((ios / "var.skel").is_file(), "supply the extracted IPSW with var.skel")
    with tempfile.TemporaryDirectory(dir=work) as scratch:
        tmp = Path(scratch)
        executable = compile_init(tmp, signer)
        tree = tmp / "root"
        for d in ("sbin", "dev", "flash", "fw", "Cryptexes/OS", "Cryptexes/App",
                  "hakios/bin", "hakios/etc", "hakios/var", "hakios/LaunchDaemons",
                  "hakios/LaunchAngels", "hakios/xpc", "hakios/empty", "hakios/lib"):
            (tree / d).mkdir(mode=0o755, parents=True)
        shutil.copyfile(executable, tree / "sbin/launchd")
        (tree / "sbin/launchd").chmod(0o755)
        shutil.copyfile(ios / "var.skel", tree / "hakios/etc/var.skel")
        for folder in [tree, *tree.rglob("*")]:
            if folder.is_dir():
                folder.chmod(0o755)
        python(ROOT / "tools/apfs/mkapfs.py", "-o", tmp / output.name, "-z", "--plain", "sbin",
               "--slack", "16", "Boot=" + str(tree))
        os.link(tmp / output.name, output)


if __name__ == "__main__":
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--ios", type=Path)
    parser.add_argument("--sign", required=True, help="authorized local signing identity, never a key or password")
    args = parser.parse_args()
    workspace = external(args.work)
    build(workspace, external(args.ios) if args.ios else workspace / "ios", args.sign)
