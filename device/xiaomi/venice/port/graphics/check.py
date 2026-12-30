# SPDX-License-Identifier: MIT
"""Build and run each test in isolation using the host C and C++ compilers."""
import argparse
import os
from pathlib import Path
import shlex
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parent
C = ("frame_gate_test", "ddr_history_test")
CXX = ("mfb_cost_test", "pressure_test", "surface_guard_test", "writer_plan_test")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true", help="enable address and undefined behavior checks")
    options = parser.parse_args()
    common = ["-Wall", "-Wextra", "-Werror", "-UNDEBUG"]
    if options.sanitize:
        common.extend(["-O1", "-g", "-fsanitize=address,undefined",
                       "-fno-omit-frame-pointer", "-fno-sanitize-recover=all"])
    else:
        common.append("-O2")
    with tempfile.TemporaryDirectory(dir=ROOT) as work:
        dest = Path(work)
        env = dict(os.environ, TMPDIR=work, CLANG_MODULE_CACHE_PATH=str(dest / "modules"))
        for language, default, std, suffix, cases in (
            ("CC", "cc", "c11", ".c", C), ("CXX", "c++", "c++17", ".cpp", CXX)
        ):
            compiler = shlex.split(env.get(language, default))
            for case in cases:
                test = dest / case
                command = [*compiler, "-std=" + std, *common, str(ROOT / (case + suffix)), "-o", str(test)]
                subprocess.run(command, check=True, cwd=dest, env=env)
                subprocess.run([str(test)], check=True, cwd=dest, env=env)


if __name__ == "__main__":
    main()
