# AIRGAP top level convenience targets.
# AIRGAP :: Makefile :: v1.4.1
#
# Everything here delegates. The real work is in tests/Makefile and tools/.
#
#   make test     every suite: Python, C++, and the browser core under node
#   make fer      regenerate the frame error rate tables
#   make size     compile the sketch for an Uno and check it still fits
#   make firmware compile the sketch and put a copy inside airgap.html
#   make embed    copy tests/vectors.json into airgap.html
#   make clean
#
# Copyright (C) 2026 M. B. Parks. Licensed GPL-3.0. See LICENSE.

.PHONY: test fer size embed firmware vectors clean

test:
	python3 airgap.py selftest
	$(MAKE) -C tests test

fer:
	$(MAKE) -C tests fer

size:
	tools/size.sh

embed:
	python3 tools/embed_vectors.py

vectors:
	python3 tools/gen_vectors.py
	python3 tools/embed_vectors.py

firmware:
	python3 tools/embed_firmware.py

clean:
	$(MAKE) -C tests clean
	rm -rf __pycache__ build
