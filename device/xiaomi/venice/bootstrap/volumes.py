# SPDX-License-Identifier: MIT
"""Construct a new sparse unixnu filesystem image in a private host directory."""
import errno
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import stat
import struct
import sys
import uuid

from stock import PORT, need

ROOT = PORT.parents[2]
sys.path.insert(0, str(ROOT / "tools/apfs"))
import mkapfs as fmt  # noqa: E402

BS = 4096
TOTAL = 52_428_800
SYSTEM = 256
LOG = 3_932_160
FIRMWARE = 4_194_304
FW_BLOCKS = 16_384
DATA = 8_388_608
END = 52_412_416
STAMP = 1_794_960_000 * 1_000_000_000


def var_tree(skel):
    """Apply the directory and symlink records in memory, never to the host."""
    tree = fmt.Node("", stat.S_IFDIR | 0o755)
    for line in skel.read_text().splitlines():
        if not line:
            continue
        fields = line.split("\t")
        directory = fields[0] == "d" and len(fields) == 5
        need(directory or (fields[0] == "l" and len(fields) == 3), "bad var.skel record")
        parts = PurePosixPath(fields[-1]).relative_to("/private/var").parts
        need(parts and ".." not in parts, "bad var.skel path")
        parent = tree
        for name in parts[:-1]:
            parent = parent.children.setdefault(name, fmt.Node(name, stat.S_IFDIR | 0o755))
            need(stat.S_ISDIR(parent.mode), "symlink in var.skel parent path")
        name = parts[-1]
        if directory:
            node = parent.children.setdefault(name, fmt.Node(name, stat.S_IFDIR))
            need(stat.S_ISDIR(node.mode), "conflicting Data records")
            node.mode = stat.S_IFDIR | (int(fields[1], 8) & 0o7777)
            node.uid, node.gid = int(fields[2]), int(fields[3])
        else:
            need(name not in parent.children or stat.S_ISLNK(parent.children[name].mode),
                 "unexpected link over Data directory")
            parent.children[name] = fmt.Node(name, stat.S_IFLNK | 0o777, target=os.fsencode(fields[1]))
    return tree


def fixed_volume(path, tree, name, blocks, seed, role=0):
    # Use a unique UUID pair per installation. Emit the same values into the
    # generated driver header so the kernel can reject an unrelated Data volume.
    class Container(fmt.Container):
        def uuid(self, key):
            return uuid.uuid5(seed, key).bytes

    vol = fmt.Volume(0, name, tree, False, STAMP)
    disk = Container([vol], 0, str(seed))
    vol.collect()
    needed = disk._layout(blocks)
    need(needed < blocks, f"{name} exceeds its reserved extent")
    disk.block_count = blocks
    if role:
        need((disk.desc_blocks, disk.data_blocks) == (280, 27672), "unexpected Data geometry")
    old = fmt.XID
    try:
        fmt.XID = 2
        disk.write(path)
    finally:
        fmt.XID = old
    if role:
        with path.open("r+b") as f:
            f.seek(vol.sb_bno * BS)
            sb = bytearray(f.read(BS))
            need(sb[32:36] == b"APSB", "missing APFS volume superblock")
            struct.pack_into("<H", sb, 0x3c4, role)
            struct.pack_into("<Q", sb, 0, fmt.fletcher64(sb))
            f.seek(vol.sb_bno * BS)
            f.write(sb)
    return disk.uuid("container"), disk.uuid("volume 0")


def identity(path, ids):
    nx, vol = ids
    def octets(raw):
        return '"' + "".join(f"\\x{c:02x}" for c in raw) + '"'
    path.write_text(f"""#pragma once
#include <stdint.h>
#define VDR_FIRST UINT64_C({DATA})
#define VDR_END UINT64_C({END})
#define VDR_BLOCKS (VDR_END - VDR_FIRST)
#define VDR_BS {BS}u
#define VDR_DESC 280u
#define VDR_DATA 27672u
#define VDR_DATA_FIRST (1u + VDR_DESC)
#define VDR_NX_ID "{uuid.UUID(bytes=nx)}"
#define VDR_VOLUME_ID "{uuid.UUID(bytes=vol)}"
#define VDR_NX_BYTES {octets(nx)}
#define VDR_VOLUME_BYTES {octets(vol)}
#define VDR_DEVICE "/dev/venice_data_ro"
#define VDR_MOUNT "/dev/venice_data_verify"
struct apfs_nx;
int venice_data_volume_id(struct apfs_nx *, uint64_t);
""")


def build_header(system):
    size = system.stat().st_size
    need(size > BS and size % BS == 0 and size <= (LOG-SYSTEM)*BS, "invalid System length")
    sha = hashlib.sha256()
    with system.open("rb") as f:
        first = f.read(BS)
        need(first[32:36] == b"NXSB" and struct.unpack_from("<IQ", first, 36) == (BS, size // BS),
             "expected a 4 KiB System APFS container")
        sha.update(first)
        for chunk in iter(lambda: f.read(4 << 20), b""):
            sha.update(chunk)
    buf = bytearray(BS)
    start = SYSTEM * BS
    struct.pack_into("<8sIIQ", buf, 0, b"SHNGROOT", 2, 4, start + size)
    struct.pack_into("<32sQQII32s40s", buf, 24, b"OS", start, size, 512, 1, sha.digest(), b"")
    buf[-32:] = hashlib.sha256(buf[:-32]).digest()
    return buf


def copy_extent(src, dst, first, end):
    size = src.stat().st_size
    need(0 < size <= (end-first)*BS, "volume overlaps reserved area")
    with src.open("rb", buffering=0) as f:
        at = 0
        while at < size:
            try:
                begin = os.lseek(f.fileno(), at, os.SEEK_DATA)
            except OSError as exc:
                if exc.errno == errno.ENXIO and at > 0:
                    break
                raise
            hole = min(size, os.lseek(f.fileno(), begin, os.SEEK_HOLE))
            need(at <= begin < hole, "invalid sparse extent")
            f.seek(begin)
            dst.seek(first * BS + begin)
            left = hole - begin
            while left:
                data = f.read(min(4 << 20, left))
                need(data, "unexpected end of APFS file")
                dst.write(data)
                left -= len(data)
            at = hole


def assemble(work, ios, stock):
    system = work / "system-24c69-d93ap.apfs"
    fw = work / "firmware.apfs"
    data = work / "data.apfs"
    # Only a dedicated firmware subtree is eligible. Do not package the OTA,
    # baseband state, calibration store, persistent partitions or Android user data.
    tree = fmt.Node("", stat.S_IFDIR | 0o755)
    folder = stock / "fw"
    need(folder.is_dir() and not folder.is_symlink(), "missing stock/fw")
    for path in folder.rglob("*"):
        need(not path.is_symlink() and (path.is_dir() or path.is_file()), "unsafe firmware tree")
    tree.children["fw"] = fmt.read_tree(str(folder), "fw")
    fixed_volume(fw, tree, "Firmware", FW_BLOCKS, uuid.uuid4())
    ids = fixed_volume(data, var_tree(ios / "var.skel"), "Data", END - DATA, uuid.uuid4(), 64)
    identity(work / "generated" / "identity.h", ids)
    header = build_header(system)
    (work / "shngroot-v2.bin").write_bytes(header)
    layout = [("System", system, SYSTEM, LOG), ("Firmware", fw, FIRMWARE, FIRMWARE+FW_BLOCKS),
              ("Data", data, DATA, END)]
    # Never open a device, pre-existing output, or a symlink for writing.
    partial = work / "unixnu.partial"
    with partial.open("xb") as out:
        out.truncate(TOTAL * BS)
        for _, source, start, stop in layout:
            copy_extent(source, out, start, stop)
        out.seek(0)
        out.write(header)
        out.flush()
        os.fsync(out.fileno())
    info = {"unit": "4096-byte block relative to unixnu", "size": TOTAL,
            "reserved": {"HKLOG": [LOG, LOG+16384], "tail": [END, TOTAL]},
            "volumes": [{"name": name, "start": start, "blocks": src.stat().st_size // BS}
                        for name, src, start, stop in layout]}
    (work / "layout.json").write_text(json.dumps(info, indent=2) + "\n")
    partial.rename(work / "unixnu.img")
