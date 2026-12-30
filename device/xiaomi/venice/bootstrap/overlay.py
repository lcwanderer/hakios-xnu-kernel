#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Place Venice translation units into a newly assembled, external XNU build."""
import json
import os
from pathlib import Path
import re
import shutil
import sys

from stock import PORT, need


def overlay(tree, work):
    tree = tree.resolve()
    work = work.resolve()
    need(tree == work / "xnu" and (tree / ".git").is_dir(), "expected isolated XNU assembly")
    need(not work.is_relative_to(PORT.parents[2]), "do not generate proprietary headers in Git")
    generated = work / "generated"
    units = json.loads((PORT / "native/sources.json").read_text())
    groups = {
        "arch/arm64/kernel": ("osfmk/arm64", "osfmk/conf/files.arm64", "standard"),
        "drivers/board": ("bsd/dev/board", "bsd/conf/files", "standard"),
        "drivers/iokit": ("iokit/Kernel", "iokit/conf/files", "optional iokitcpp"),
        "fs/apfs": ("bsd/miscfs/apfs", "bsd/conf/files", "optional apfs"),
    }
    for relative, target in units.items():
        src = PORT / relative
        destdir, listing, rule = groups[str(Path(target).parent)]
        output = tree / destdir / Path(target).name
        name = src.parent.name
        need(src.resolve().is_relative_to(PORT / "native") and src.is_file(), "invalid native unit")
        unit = output.parent / "venice" / name
        shutil.copytree(src.parent, unit)
        if (generated / name).is_dir():
            shutil.copytree(generated / name, unit, dirs_exist_ok=True)
        if name.startswith(("apfs_", "ufs5_")):
            shutil.copyfile(generated / "identity.h", unit / "identity.h")
        # Quoted includes moved two levels deeper. Keep private copies of
        # incompatible driver headers while resolving the ordinary XNU headers
        # against the actual assembly rather than an old developer checkout.
        for file in unit.iterdir():
            if file.suffix not in (".cpp", ".c", ".h", ".inc"):
                continue
            def include(match):
                header = match[1]
                if (unit / header).is_file():
                    return match[0]
                for parent in (output.parent, tree / "bsd/dev/board", tree / "bsd/sys/board",
                               tree / "bsd/miscfs/apfs", tree / "iokit/Kernel"):
                    candidate = (parent / header).resolve()
                    if candidate.is_relative_to(tree) and candidate.is_file():
                        return '#include "' + os.path.relpath(candidate, unit) + '"'
                return match[0]
            body = file.read_text()
            updated = re.sub(r'^\s*#\s*include\s*"([^"\n]+)"', include, body, flags=re.M)
            if updated != body:
                file.write_text(updated)
        output.write_text(f'#include "venice/{name}/{src.name}"\n')
        conf = tree / listing
        filename = str(output.relative_to(tree))
        if not re.search(r"^\s*" + re.escape(filename) + r"\s", conf.read_text(), re.M):
            with conf.open("a") as out:
                out.write(f"\n{filename}\t{rule}\n")


if __name__ == "__main__":
    overlay(Path(sys.argv[1]), Path(sys.argv[2]))
