# SPDX-License-Identifier: MIT
PYTHON ?= python3
export CC
.PHONY: test sanitize
test:
	$(PYTHON) -B tests/run.py

sanitize:
	$(PYTHON) -B tests/run.py --sanitize
