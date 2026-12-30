# SPDX-License-Identifier: MIT

PYTHON ?= python3

.PHONY: all check sanitize
all: check

check:
	$(PYTHON) -B check.py

sanitize:
	$(PYTHON) -B check.py --sanitize
