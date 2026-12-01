# VacuumSeed build
#
#   Host (Linux/macOS), for development and CI:
#       make            build qrngd and the test runner
#       make test       run the unit and integration tests
#
#   QNX 8.0 (run qnxsdp-env.sh / qnxsdp-env.bat first):
#       make QNX=1 [ARCH=x86_64|aarch64le]
#       Output goes to build/qnx-$(ARCH)/: qrngd, qrngctl, vs_tests, noise_rm
#
# SPDX-License-Identifier: MIT

ARCH    ?= x86_64
CORE     = src/vs_config.c src/vs_source.c src/vs_entropy.c src/vs_health.c \
           src/vs_toeplitz.c src/vs_engine.c
DAEMON   = src/qrngd.c src/vs_http.c src/vs_web_index.c src/vs_seed.c src/vs_log.c
WARN     = -Wall -Wextra -Wshadow -Wpointer-arith -Wstrict-prototypes -Wformat=2
CFLAGS  ?= -O2 -g
CFLAGS  += -std=gnu11 $(WARN)

ifeq ($(QNX),1)
  CC      = qcc -Vgcc_nto$(ARCH)
  OUT     = build/qnx-$(ARCH)
  DAEMON += src/vs_resmgr_qnx.c
  LDLIBS  = -lsocket -lm
  DLIBS   = -lslog2
  TOOLS   = $(OUT)/qrngctl $(OUT)/noise_rm
else
  CC     ?= cc
  OUT     = build/host
  LDLIBS  = -lm -lpthread
  TOOLS   =
endif

.PHONY: all test clean web

all: $(OUT)/qrngd $(OUT)/vs_tests $(TOOLS)

$(OUT):
	mkdir -p $(OUT)

$(OUT)/qrngd: $(CORE) $(DAEMON) src/*.h | $(OUT)
	$(CC) $(CFLAGS) -o $@ $(CORE) $(DAEMON) $(LDLIBS) $(DLIBS)

$(OUT)/vs_tests: $(CORE) tests/run_tests.c src/*.h | $(OUT)
	$(CC) $(CFLAGS) -o $@ $(CORE) tests/run_tests.c $(LDLIBS)

$(OUT)/qrngctl: tools/qrngctl.c src/vs_devctl.h src/vs_engine.h | $(OUT)
	$(CC) $(CFLAGS) -o $@ tools/qrngctl.c $(LDLIBS)

# The codelab's complete program (docs/CODELAB.md)
$(OUT)/noise_rm: docs/codelab/noise_rm.c | $(OUT)
	$(CC) $(CFLAGS) -o $@ docs/codelab/noise_rm.c $(LDLIBS)

test: $(OUT)/vs_tests
	./$(OUT)/vs_tests

# Regenerate the embedded dashboard after editing web/index.html
web:
	python3 tools/embed_html.py web/index.html src/vs_web_index.c

clean:
	rm -rf build
