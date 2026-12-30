#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu
cd "$(dirname "$0")"
work=$(mktemp -d ./.check-XXXXXXXX)
trap 'rm -rf -- "$work"' EXIT
trap 'exit 1' HUP INT TERM
export TMPDIR="$PWD/${work#./}"
export CLANG_MODULE_CACHE_PATH="$TMPDIR/cache"
for mode in optimized sanitized; do
    case "$mode" in
        optimized) set -- -O2 ;;
        sanitized) set -- -O2 -fsanitize=address,undefined -fno-sanitize-recover=all ;;
    esac
    printf '%s\n' "$mode"
    for t in control frame thermal usb ir video; do
        src="tests/test_$t.c"
        if [ "$t" = ir ]; then
            "${CC:-cc}" -std=c11 -Wall -Wextra -Werror -I. "$@" "$src" infrared/ir_spi_proto.c -o "$work/$t"
        else
            "${CC:-cc}" -std=c11 -Wall -Wextra -Werror -I. "$@" "$src" -o "$work/$t"
        fi
        "$work/$t"
    done
done
