# AIRGAP host test harness. No Arduino toolchain required.
# AIRGAP :: Makefile :: v1.4.1
#
# usage:
#   make            build both suites
#   make test       build and run both, and print the frame error rate table
#   make clean
#
# The core, the optical front end and the acoustic front end all compile for
# the host because none of them call the Arduino API. That is what lets the
# whole protocol be tested on a laptop with no hardware present.

CXX      ?= g++
CXXFLAGS ?= -O2 -Wall -Wextra -std=c++11
SRC       = ../airgap_rx/airgap_core.cpp \
            ../airgap_rx/airgap_light.cpp \
            ../airgap_rx/airgap_sound.cpp \
            ../airgap_rx/airgap_sha256.cpp \
            ../airgap_rx/airgap_spatial.cpp
HDR       = ../airgap_rx/airgap_core.h \
            ../airgap_rx/airgap_light.h \
            ../airgap_rx/airgap_sound.h \
            ../airgap_rx/airgap_sha256.h \
            ../airgap_rx/airgap_spatial.h

all: test_core test_channel

test_core: test_core.cpp $(SRC) $(HDR)
	$(CXX) $(CXXFLAGS) -o $@ test_core.cpp $(SRC)

test_channel: test_channel.cpp channel_model.h $(SRC) $(HDR)
	$(CXX) $(CXXFLAGS) -o $@ test_channel.cpp $(SRC) -lm

test: all js
	./test_core vectors.json
	./test_channel

fer: test_channel
	./test_channel --fer-only > FER.md
	@echo "wrote FER.md"

# The browser tool's core, run under node against the same vectors. Skipped
# with a note rather than failing if node is not installed, because the C++
# suites do not need it.
js:
	@if command -v node >/dev/null 2>&1; then \
		node ../tools/jstest.js; \
	else \
		echo "node not installed, skipping airgap.html core test"; \
	fi

clean:
	rm -f test_core test_channel FER.md

.PHONY: all test fer clean
