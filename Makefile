CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wno-format-truncation -Isrc/generated -Isrc/runtime -Isrc/c
GEN_CFLAGS ?= -std=c11 -O2 -Wall -Wno-parentheses -Isrc/generated -Isrc/runtime

HOST_SRCS = \
  src/c/util.c \
  src/c/config.c \
  src/c/fstar_oracle.c \
  src/c/c_oracle.c \
  src/c/report.c

GEN_OBJ = build/Custard.o
BIN = build/targeted-mutation-pulse
TEST_BIN = build/test_core

.PHONY: all verify-fstar verify-lean build test clean

all: build

verify-fstar:
	sh scripts/verify-fstar.sh

verify-lean:
	cd proof/lean && ~/.elan/bin/lake build && ./.lake/build/bin/tmt-pulse-decide --self-test

$(GEN_OBJ): src/generated/Custard.c src/generated/Custard.h src/runtime/tmt_krml_runtime.h
	@mkdir -p build
	$(CC) $(GEN_CFLAGS) -c src/generated/Custard.c -o $(GEN_OBJ)

build: $(BIN)

$(BIN): $(GEN_OBJ) $(HOST_SRCS) src/c/main.c src/generated/Custard.h src/c/tmt_internal.h
	@mkdir -p build
	$(CC) $(CFLAGS) $(GEN_OBJ) $(HOST_SRCS) src/c/main.c -o $(BIN)
	@ln -sf targeted-mutation-pulse build/tmpulse

$(TEST_BIN): $(GEN_OBJ) $(HOST_SRCS) tests/test_core.c src/generated/Custard.h src/c/tmt_internal.h
	@mkdir -p build
	$(CC) $(CFLAGS) $(GEN_OBJ) $(HOST_SRCS) tests/test_core.c -o $(TEST_BIN)

test: $(BIN) $(TEST_BIN)
	$(TEST_BIN) verification/pict/lexer-extractor.tsv verification/pict/interval-verdict.tsv
	sh tests/test_cli.sh $(BIN) verification/pict/orchestrator-cli.tsv
	sh tests/test_layer2.sh $(BIN)

clean:
	rm -rf build
