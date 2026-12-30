#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Host-side build entry point. No ADB, fastboot, slot, GPT or block device I/O."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
PORT = HERE.parent
ROOT = PORT.parents[2]
sys.path[:0] = [str(HERE), str(PORT)]
from stock import generate, need  # noqa: E402
from volumes import assemble  # noqa: E402
from check_ios import check_ipsw, check_unpacked  # noqa: E402


def invoke(*argv, env=None, stdout=None):
    subprocess.run(argv, cwd=ROOT, env=env, stdout=stdout, check=True)


def python(file, *args, env=None, stdout=None):
    invoke(sys.executable, "-B", file, *args, env=env, stdout=stdout)


def external(path):
    p = path.expanduser().resolve()
    need(not p.is_relative_to(ROOT) and not p.is_relative_to("/dev"), "use an external workspace")
    return p


def ios_files(args, work):
    if args.ios:
        ios = external(args.ios)
    else:
        source = external(args.ipsw)
        print(check_ipsw(source), flush=True)
        ios = work / "ios"
        env = dict(os.environ, VENICE_EXCLAVE="1", LC_ALL="C")
        invoke("bash", ROOT / "darwin/tools/unpack.sh", source, ios, env=env)
    print(check_unpacked(ios), flush=True)
    need((ios / "exclave/System/ExclaveKit").is_dir(), "re-extract with VENICE_EXCLAVE=1")
    return ios


def system(ios, work):
    mkid = ROOT / "arch/arm64/boot/mkidentity.py"
    with (work / "apple_identity.h").open("xb") as output:
        python(mkid, ios / "DeviceTree.bin", stdout=output)
    python(mkid, "--blob", work / "identity-24C69-d93ap.bin", ios / "DeviceTree.bin")
    env = {k: v for k, v in os.environ.items()
           if k not in ("STAGE0", "METAL", "LAUNCHDAEMONS", "OBJ", "MODEM_FW", "SAPD_DIR", "JB")}
    env.update(IOS=str(ios), WALLPAPER="stock", VENICE_IMAGE_TREE=str(work / "system-tree"))
    python(HERE / "system_image.py", "--prune", work / "system-24c69-d93ap.apfs", env=env)


def kernel(work):
    need((work / "generated/identity.h").is_file(), "create volumes before compiling the kernel")
    need(not os.path.lexists(work / "xnu") and not os.path.lexists(work / "deps"),
         "start a new workspace for a new kernel, existing build preserved")
    env = dict(os.environ, XNU_SRC=str(work / "xnu"), XNUDEPS=str(work / "deps"),
               HAKIOS_VENICE_WORK=str(work), XNU_ARCH="arm64e", MACHINE_CONFIG="BCM2837",
               KERNEL_CONFIG="DEVELOPMENT", HAKIOS_DEVICES=str(PORT / "target"),
               KCONFIG_FRAGMENTS="hakios", BUILD_CONFIG="build.config.arm64")
    invoke("bash", ROOT / "kernel/build.sh", env=env)


def prepare(args, work):
    need(not os.path.lexists(work), "output must be new")
    work.mkdir(mode=0o700, parents=True)
    if args.stock:
        generate(external(args.stock), work / "generated")
    ios = ios_files(args, work)
    system(ios, work)
    if not args.stock:
        print("System APFS built. No stock inputs supplied, no device image built.")
        return
    assemble(work, ios, external(args.stock))
    if args.kernel:
        kernel(work)
    print("Host files written. No device was accessed.")


def package(args, work):
    # Compose only from a matched, independently built kernel and RAM disk.
    # The private RAM disk is not the System volume and cannot be replaced by the IPSW.
    files = {"kernel": external(args.kernel_file), "identity": work / "identity-24C69-d93ap.bin",
             "ramdisk": external(args.ramdisk)}
    command = external(args.cmdline).read_text().strip()
    need(command and len(command.encode("ascii")) < 700 and "\n" not in command and "\0" not in command,
         "single ASCII command line required")
    need(all(p.is_file() and 0 < p.stat().st_size < 48 << 20 for p in files.values()), "invalid input")
    need((work / "unixnu.img").is_file(), "System, Firmware and Data image required")
    out = work / "root.xnup"
    need(not os.path.lexists(out), "payload already present")
    with tempfile.TemporaryDirectory(dir=work) as tmp:
        buf = Path(tmp) / "root.xnup"
        python(ROOT / "arch/arm64/boot/mkpayload.py", "-o", buf,
               *(name+"="+str(p) for name, p in files.items()), "--cmdline", command)
        need(buf.stat().st_size <= 48 << 20, "payload exceeds RAM carrier")
        os.link(buf, out)
    print("XNUP payload created. This is not a boot partition image.")


def main():
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    prep = commands.add_parser("prepare", help="build a private D93AP System volume and optional unixnu image")
    inputs = prep.add_mutually_exclusive_group(required=True)
    inputs.add_argument("--ipsw", type=Path)
    inputs.add_argument("--ios", type=Path, help="unpacked directory including ExclaveOS")
    prep.add_argument("--stock", type=Path, help="local Venice firmware inputs")
    prep.add_argument("--kernel", action="store_true", help="also run the native kernel build")
    build = commands.add_parser("kernel", help="build from already prepared volumes and headers")
    pack = commands.add_parser("payload", help="pack kernel, identity and an existing RAM disk")
    pack.add_argument("--kernel-file", type=Path, required=True)
    pack.add_argument("--ramdisk", type=Path, required=True)
    pack.add_argument("--cmdline", type=Path, required=True)
    for cmd in (prep, build, pack):
        cmd.add_argument("--work", type=Path, required=True)
    args = parser.parse_args()
    work = external(args.work)
    if args.action == "prepare":
        need(not args.kernel or args.stock, "--kernel requires --stock")
        prepare(args, work)
    elif args.action == "kernel":
        kernel(work)
    else:
        package(args, work)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        sys.exit(str(exc))
