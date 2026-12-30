# SPDX-License-Identifier: MIT
# No downloads, installation or device access. Use an isolated test directory.
CC ?= cc
TESTS = tests/sta_test.c tests/lease_test.c tests/management_test.c
FLAGS = -std=c11 -Wall -Wextra -Werror -Wshadow -Wstrict-prototypes -pedantic -UNDEBUG
.PHONY: check sanitize
check:
	@set -eu; \
	dir=$$(mktemp -d ./.wlan-test.XXXXXXXX); \
	trap 'if test -f "$$dir/check"; then rm "$$dir/check"; fi; rmdir "$$dir"' EXIT; \
	export TMPDIR=$$(cd "$$dir" && pwd); \
	for src in $(TESTS); do \
		$(CC) $(CPPFLAGS) -Iinclude -O2 $(CFLAGS) $(FLAGS) "$$src" $(LDFLAGS) -o "$$dir/check"; \
		"$$dir/check"; \
	done
sanitize:
	@$(MAKE) check CFLAGS="$(CFLAGS) -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"
