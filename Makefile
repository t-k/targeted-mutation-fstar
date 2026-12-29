CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wno-format-truncation -Isrc/generated -Isrc/runtime -Isrc/c
GEN_CFLAGS ?= -std=c11 -O2 -Wall -Wno-parentheses -Isrc/generated -Isrc/runtime
PREFIX ?= /usr/local

ifeq ($(OS),Windows_NT)
  EXE := .exe
else
  EXE :=
endif

HOST_SRCS = \
  src/c/util.c \
  src/c/config.c \
  src/c/fstar_oracle.c \
  src/c/c_oracle.c \
  src/c/report.c

HEADERS = \
  src/generated/Custard.h \
  src/runtime/tmt_krml_runtime.h \
  src/runtime/tmt_c_probe.h \
  src/runtime/tmt_simd_scan.h \
  src/c/tmt_internal.h

GEN_OBJ = build/Custard.o
BIN = build/targeted-mutation-fstar$(EXE)
TEST_BIN = build/test_core$(EXE)
SIGNAL_BIN = build/signal_at_exit

.PHONY: all check-proved-c check-toolchain-lock verify-fstar verify-tla verify-lean build test test-core test-host test-cli test-layer2 install uninstall clean

all: build

check-proved-c: check-toolchain-lock

check-toolchain-lock:
	sh scripts/check-toolchain-lock.sh

verify-fstar: check-toolchain-lock
	sh scripts/verify-fstar.sh

verify-tla:
	sh scripts/verify-tla.sh

verify-lean:
	cd proof/lean && ~/.elan/bin/lake build && ./.lake/build/bin/tmt-pulse-decide --self-test

$(GEN_OBJ): src/generated/Custard.c src/generated/Custard.h src/runtime/tmt_krml_runtime.h
	@mkdir -p build
	$(CC) $(GEN_CFLAGS) -c src/generated/Custard.c -o $(GEN_OBJ)

build: $(BIN)

$(BIN): $(GEN_OBJ) $(HOST_SRCS) src/c/main.c $(HEADERS)
	@mkdir -p build
	$(CC) $(CFLAGS) $(GEN_OBJ) $(HOST_SRCS) src/c/main.c -o $(BIN)
	@if [ -z "$(EXE)" ]; then ln -sf targeted-mutation-fstar build/tmfstar; fi

$(TEST_BIN): $(GEN_OBJ) $(HOST_SRCS) tests/test_core.c $(HEADERS) | check-proved-c
	@mkdir -p build
	$(CC) $(CFLAGS) $(GEN_OBJ) $(HOST_SRCS) tests/test_core.c -o $(TEST_BIN)

$(SIGNAL_BIN): $(GEN_OBJ) $(HOST_SRCS) src/c/main.c tests/signal_at_exit.c $(HEADERS)
	@mkdir -p build
	$(CC) $(CFLAGS) $(GEN_OBJ) $(HOST_SRCS) tests/signal_at_exit.c -o $(SIGNAL_BIN)

# The suites are independent: `make -j3 test` runs them in parallel.
# test-cli and test-layer2 need F* (FSTAR_EXE).
test: test-core test-host test-cli test-layer2

test-core: $(TEST_BIN)
	$(TEST_BIN) verification/pict/lexer-extractor.tsv verification/pict/interval-verdict.tsv

test-host: $(BIN) $(SIGNAL_BIN)
	python3 tests/test_cross_lang.py $(BIN)
	python3 tests/test_cache_dir.py $(BIN)
	python3 tests/test_issue_regressions.py $(BIN)
	python3 tests/test_exit_codes.py $(BIN) $(SIGNAL_BIN)
	python3 tests/test_verify_script.py

test-cli: $(BIN)
	sh tests/test_cli.sh $(BIN) verification/pict/orchestrator-cli.tsv

test-layer2: $(BIN)
	sh tests/test_layer2.sh $(BIN)

install: $(BIN)
	install -d "$(DESTDIR)$(PREFIX)/bin" "$(DESTDIR)$(PREFIX)/include/targeted-mutation-fstar"
	install -m 755 "$(BIN)" "$(DESTDIR)$(PREFIX)/bin/targeted-mutation-fstar"
	ln -sf targeted-mutation-fstar "$(DESTDIR)$(PREFIX)/bin/tmfstar"
	install -m 644 src/runtime/tmt_c_probe.h "$(DESTDIR)$(PREFIX)/include/targeted-mutation-fstar/tmt_c_probe.h"

uninstall:
	rm -f "$(DESTDIR)$(PREFIX)/bin/targeted-mutation-fstar" "$(DESTDIR)$(PREFIX)/bin/tmfstar"
	rm -rf "$(DESTDIR)$(PREFIX)/include/targeted-mutation-fstar"

clean:
	rm -rf build

PULSE_EQUIV ?= ../pulse-equiv

.PHONY: verify-simd
verify-simd:
	@set -e; for fn in newline index_first; do \
		python3 "$(PULSE_EQUIV)/tools/pequiv-compare.py" --mode checked \
			--a verification/scan.c reference --b verification/scan.c $$fn --bytes 16; \
	done
