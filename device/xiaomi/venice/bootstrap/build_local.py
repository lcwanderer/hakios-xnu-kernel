#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Orchestrate the host-only single-CPU source build. No device operations."""
import argparse
import os
from pathlib import Path

from first_install import HERE, external, need, python


def main():
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    inputs = parser.add_mutually_exclusive_group(required=True)
    inputs.add_argument("--ipsw", type=Path)
    inputs.add_argument("--ios", type=Path)
    for key in ("stock", "work", "mu", "stock-boot"):
        parser.add_argument("--"+key, required=True, type=Path)
    parser.add_argument("--sign", required=True, help="local signing identity name")
    args = parser.parse_args()
    work = external(args.work)
    source = ("--ios", external(args.ios)) if args.ios else ("--ipsw", external(args.ipsw))
    ios = external(args.ios) if args.ios else work / "ios"
    mu = external(args.mu)
    boot = external(args.stock_boot)
    need(boot.is_file() and (mu / "BaseTools").is_dir(), "stock boot image and Mu checkout required")
    python(HERE / "first_install.py", "prepare", *source, "--stock", external(args.stock),
           "--work", work, "--kernel")
    python(HERE / "boot_volume.py", "--work", work, "--ios", ios, "--sign", args.sign)
    kernel = work / "xnu/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837"
    need(kernel.is_file(), "no linked DEVELOPMENT kernel")
    cmdline = work / "bringup.args"
    with cmdline.open("x") as stream:
        stream.write("-v rd=md0 cpus=1 root_apfs=/dev/ufs_unixnu_os var_apfs=0 "
                     "ufs_write=0 gpu=0 metal=0 wifi=0 bt=0 sound=0\n")
    python(HERE / "first_install.py", "payload", "--work", work, "--kernel-file", kernel,
           "--ramdisk", work / "flashboot.apfs", "--cmdline", cmdline)
    python(HERE / "efi.py", "--work", work, "--mu", mu)
    python(HERE / "carrier.py", "--work", work, "--mu", mu, "--efi",
           work / "venice-md0-48m.efi", "--stock-boot", boot)


if __name__ == "__main__":
    main()
