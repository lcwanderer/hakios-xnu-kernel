#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build and run the standalone Venice menu tests in temporary host storage."""
import argparse
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent
SOURCES = ["menu.c", "menu_keys.c", "render.c"]
TESTS = ["test_menu.c", "test_ui.c"]


def run(mode, flags):
    cc = shlex.split(os.environ.get("CC", "cc"))
    if not cc:
        raise SystemExit("CC must select a host C compiler")
    common = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-pthread"]
    print(f"Running {mode} tests", flush=True)
    with tempfile.TemporaryDirectory(prefix=".host-", dir=ROOT) as temporary:
        dest = Path(temporary)
        env = dict(os.environ, TMPDIR=temporary, CLANG_MODULE_CACHE_PATH=str(dest / "cache"),
                   UBSAN_OPTIONS="halt_on_error=1", ASAN_OPTIONS="detect_leaks=0")
        for test in TESTS:
            exe = dest / Path(test).stem
            command = [*cc, *common, *flags, *SOURCES, test, "-o", str(exe)]
            subprocess.run(command, cwd=ROOT, env=env, check=True, timeout=120)
            subprocess.run([str(exe)], cwd=dest, env=env, check=True, timeout=60)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true",
                        help="also repeat with AddressSanitizer and UndefinedBehaviorSanitizer")
    args = parser.parse_args()
    run("optimized", ["-O2"])
    if args.sanitize:
        run("ASan/UBSan", ["-O1", "-g", "-fno-omit-frame-pointer",
                           "-fsanitize=address,undefined", "-fno-sanitize-recover=all"])


if __name__ == "__main__":
    main()
