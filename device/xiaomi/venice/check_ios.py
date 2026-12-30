#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Read-only checks for the Xiaomi 18 reference IPSW and staging directory."""
import argparse
import hashlib
from pathlib import Path
import plistlib
import sys
import zipfile

VERSION = "27.3"
BUILD = "24C69"
PRODUCT = "iPhone17,1"
BOARD = "D93AP"
IPSW_BYTES = 13_224_953_031
IPSW_SHA256 = "3893a2f902a92be57dfdadbff707031c773d4080c596e787ec58df31e9cf0e74"
MANIFEST_SHA256 = "2b72712847ce6a78e1f4411904f0568f76d50a20f8f53ac670a2947a51ee06d5"
MANIFEST = "BuildManifest.plist"
PARTS = ("OS", "Cryptex1,SystemOS", "Cryptex1,AppOS", "DeviceTree")
STAGED = ("rootfs/sbin/launchd", "rootfs/usr/lib/dyld", "DeviceTree.bin", "var.skel",
          "dyld/dyld_shared_cache_arm64e")
INTEGRATION = (
    "tools/venice_desktop.py", "tools/venice_24c69_trials.py",
    "tools/build_manifest_v1/manifest_build.py", "tools/build_manifest_v1/manifests/v520.json",
    "platform/ios-24c69-d93ap-prep/build_system_d93ap.py",
    "out/identity-24c69-d93ap/identity-24C69-d93ap.bin",
    "out/identity-24c69-d93ap/system-24c69-d93ap.apfs",
)


def require(ok, why):
    if not ok:
        raise ValueError(why)


def manifest_members(raw):
    require(hashlib.sha256(raw).hexdigest() == MANIFEST_SHA256, "unexpected BuildManifest.plist")
    data = plistlib.loads(raw)
    require(data["ProductVersion"] == VERSION and data["ProductBuildVersion"] == BUILD
            and PRODUCT in data["SupportedProductTypes"], "unexpected iOS build or product")
    # The common unpacker consumes the first identity, even for a multi-identity IPSW.
    identity = data["BuildIdentities"][0]
    require(identity["Info"]["DeviceClass"].upper() == BOARD, "unexpected first board identity")
    return [identity["Manifest"][name]["Info"]["Path"] for name in PARTS]


def check_ipsw(path):
    require(path.is_file() and path.stat().st_size == IPSW_BYTES,
            f"expected a full {IPSW_BYTES}-byte restore IPSW")
    digest = hashlib.sha256()
    with path.open("rb") as src:
        for block in iter(lambda: src.read(4 * 1024 * 1024), b""):
            digest.update(block)
        require(digest.hexdigest() == IPSW_SHA256, "IPSW SHA-256 mismatch")
        with zipfile.ZipFile(src) as archive:
            for member in manifest_members(archive.read(MANIFEST)):
                require(archive.getinfo(member).file_size > 0, "empty restore component")
    return f"IPSW_OK {PRODUCT} {BOARD} {VERSION} {BUILD}"


def check_files(root, names):
    missing = [name for name in names if not (root / name).is_file()
               or (root / name).stat().st_size == 0]
    require(not missing, "missing or empty: " + ", ".join(missing))


def check_unpacked(root):
    check_files(root, (MANIFEST,))
    require((root / MANIFEST).stat().st_size < 1024 * 1024, "unexpected manifest size")
    manifest_members((root / MANIFEST).read_bytes())
    check_files(root, STAGED)
    for name in ("cryptex/os", "cryptex/app"):
        directory = root / name
        require(directory.is_dir() and any(item.name != ".done" for item in directory.iterdir()),
                "missing or empty: " + name)
    require((root / "dyld").resolve() ==
            (root / "cryptex/os/System/Library/Caches/com.apple.dyld").resolve(),
            "dyld must reference this staging directory's OS cryptex")
    return "LAYOUT_OK (file presence only)"


def check_integration(root):
    check_files(root, INTEGRATION)
    return "INTEGRATION_FILES_PRESENT (run the manifest and image verifiers next)"


def main():
    checks = {"ipsw": check_ipsw, "unpacked": check_unpacked, "integration": check_integration}
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("check", choices=checks)
    cli.add_argument("path", type=Path, help="restore IPSW, unpacked directory or integration root")
    args = cli.parse_args()
    try:
        print(checks[args.check](args.path))
    except (OSError, KeyError, zipfile.BadZipFile, ValueError) as exc:
        # Never include an absolute path, a raw plist or arbitrary archive members in a report.
        reason = str(exc) if type(exc) is ValueError else type(exc).__name__
        print(f"CHECK_FAILED {args.check}: {reason}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
