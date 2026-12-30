# SPDX-License-Identifier: MIT
"""Compile and run standalone fixtures in a temporary directory."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    common = [os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra",
              "-Werror", "-pedantic", "-pthread", "-Iinclude"]
    if args.sanitize:
        common += ["-O1", "-g", "-fsanitize=address,undefined",
                   "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
    else:
        common += ["-O2"]
    suites = {
        "checkpoint": ["src/storage_bounds.c", "src/checkpoint.c"],
        "storage": ["src/storage_bounds.c", "src/dirty_runs.c"],
        "commit_model": [],
    }
    with tempfile.TemporaryDirectory(dir=root) as work:
        wd = Path(work)
        env = dict(os.environ, TMPDIR=work, CLANG_MODULE_CACHE_PATH=str(wd / "cache"))
        for suite, sources in suites.items():
            binary = wd / suite
            subprocess.run([*common, *sources, f"tests/test_{suite}.c", "-o", binary],
                           cwd=root, env=env, timeout=60, check=True)
            subprocess.run([binary], cwd=wd, env=env, timeout=30, check=True)


if __name__ == "__main__":
    main()
