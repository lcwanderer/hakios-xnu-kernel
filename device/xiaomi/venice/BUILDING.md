<!-- SPDX-License-Identifier: MIT -->
# Checking the Venice profile

From a clean source checkout or unpacked source archive, run `make check-venice`. It requires Python 3.10 or newer, Make, POSIX threads, C11 and C++17 compilers with AddressSanitizer and UndefinedBehaviorSanitizer. The command validates the 23 profile arguments and the generated headers, then runs [five host suites](port/README.md). Use `CC=clang CXX=clang++ make check-venice` to select Clang explicitly.

Use a checkout of HakiOS common with the Venice files in place. The reference revision is `af2c28996adea7dabcc63fe323a8170e1e8b9dd3`. Run the commands below from the kernel repository root with Python 3. They work offline and require no phone.

## Generate the board tables

The device files live together in `device/xiaomi/venice/`. The configuration reader expects a **parent directory of packages**. Use the parent `device/xiaomi` and keep this checkout free of any older `arch/arm64/boot/dts/venice` copy. Common picks the built-in copy first when both exist.

```sh
python3 tools/boards.py --devices device/xiaomi check
python3 tools/boards.py --devices device/xiaomi status venice
python3 tools/boards.py --devices device/xiaomi doctor venice
python3 tools/boards.py --devices device/xiaomi gen --out build/venice-check
python3 tools/defconfig.py venice_first
python3 tools/package.py --list-devices
```

For a process that invokes the board reader indirectly, use the equivalent environment setting in that process. For example, this should list `venice` with SoC `sm8950`.

```sh
HAKIOS_DEVICES="$PWD/device/xiaomi" python3 tools/boards.py list
```

The generated headers are `board_table.h`, `platforms.h` and `user_boards.h`. The parser checks the package and emits a board entry. No Venice loader entry is expected. The doctor should report missing firmware and loader prerequisites. The product listing should include `hakios_venice` and the defconfig should resolve to the same arguments as the board and product. The defconfig lives in `arch/arm64/configs/venice_first_defconfig`.

## Check a portable board copy

Skip this section for an in-place checkout. To test common's import and export tools, use a fresh disposable kernel checkout with the Venice files in place. The importer recursively copies the package directory. Stage only the three board files so product definitions, build instructions and unrelated local files stay out of the imported tree.

```sh
set -eu
test ! -e arch/arm64/boot/dts/venice
mkdir -p build
work=$(mktemp -d build/venice-review.XXXXXX)
mkdir -p "$work/source/venice" "$work/export"
for name in board.dts soc.dtsi README.md
do
    cp "device/xiaomi/venice/$name" "$work/source/venice/"
done
python3 tools/device.py available --from "$work/source"
python3 tools/device.py add venice --from "$work/source"
python3 tools/boards.py check
python3 tools/boards.py gen --out "$work/headers"
python3 tools/device.py export venice "$work/export"
for name in board.dts soc.dtsi README.md
do
    cmp "$work/source/venice/$name" "$work/export/venice/$name"
done
```

The common importer adds a local source marker to its working copy. Leave that marker and all generated output in the disposable checkout. A portable three-file package carries only the board description. Product discovery and named defconfig lookup use their separate in-tree files.

## Verification boundary

A temporary local checkout of the reference revision passed board validation, product discovery, config parsing and the three-file export comparison. Both discovery methods produced byte-identical headers. Reproducing the development image requires other components outside this package. This procedure ends at metadata and header generation.
