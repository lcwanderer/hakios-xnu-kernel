#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Validate the common profile and run only the standalone Venice host tests."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
PORT = HERE / "port"
PYTHON = (sys.executable, "-B")


def require(ok, message):
    if not ok:
        raise SystemExit(message)


def main():
    sys.path.insert(0, str(ROOT / "tools"))
    import boards
    os.environ["HAKIOS_DEVICES"] = str(HERE.parent)
    os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
    require(not (ROOT / "arch/arm64/boot/dts/venice").exists(),
            "An imported board shadows the product. Use a clean checkout.")
    product = json.loads((HERE / "product.json").read_text())
    desc = boards.load()[1]["venice"]
    require(product["codename"] == desc["name"] == "venice" and
            product["soc"] == desc["soc"] == "sm8950", "Inconsistent board identity")
    args = subprocess.check_output([*PYTHON, "tools/defconfig.py", "venice_first"],
                                   cwd=ROOT, text=True).split()
    require(args == product["bootargs"] == desc["boot"]["bootargs"],
            "Boot arguments must agree across defconfig, product and board")
    require(product["cpus"] == desc["boot"]["cpus"] == 1 and not desc["features"] and
            not product["features"] and not product["apple"] and "loader" not in desc and
            "ufs_write=0" in args and "cpus=1" in args and
            all(a in ("-v", "cpus=1") or a.endswith("=0") for a in args),
            "The discovery profile must not enable device features")
    products = subprocess.check_output([*PYTHON, "tools/package.py", "--list-devices"],
                                       cwd=ROOT, text=True)
    require(any(line.split()[:3] == ["hakios_venice", "venice", "sm8950"]
                for line in products.splitlines()), "Product not discoverable")
    with tempfile.TemporaryDirectory() as work:
        subprocess.run([*PYTHON, "tools/boards.py", "gen", "--out", work], cwd=ROOT, check=True)
        for name in ("user_boards.h", "board_table.h", "platforms.h"):
            text = (Path(work) / name).read_text()
            require(("venice" in text) == (name != "platforms.h"), "Unexpected board in " + name)
    print(f"Venice profile OK ({len(args)} arguments). Running host checks.", flush=True)
    for section, command in [
        ("wlan", ("make", "check", "sanitize")),
        ("graphics", ("make", "check", "sanitize")),
        ("peripherals", ("sh", "check.sh")),
        ("storage", ("make", "test", "sanitize")),
        ("boot", (*PYTHON, "check.py", "--sanitize")),
    ]:
        print(f"== {section} ==", flush=True)
        subprocess.run(command, cwd=PORT / section, check=True, timeout=300)
    print("Venice host checks passed. No device was used.")


if __name__ == "__main__":
    main()
