# M15-T1-R5 standalone bounded read-only SSC discovery & attribute diagnostic tool
#
# Build all targets (from repo root):
#   make -C tools/m15-ssc-discovery all
# Run offline unit tests:
#   make -C tools/m15-ssc-discovery check
#
# Artifacts are written to out/tmp/m15-t1-r5/:
#   - m15-ssc-discovery-host   (x86_64 host CLI)
#   - m15-ssc-discovery-test   (x86_64 offline mock unit test runner)
#   - m15-ssc-discovery        (static AArch64 CLI for SM4450 sky)

HOST_CC ?= gcc
ARM64_CC ?= aarch64-linux-gnu-gcc
CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror
OUT_DIR := ../../out/tmp/m15-t1-r5

HOST_BIN := $(OUT_DIR)/m15-ssc-discovery-host
TEST_BIN := $(OUT_DIR)/m15-ssc-discovery-test
ARM64_BIN := $(OUT_DIR)/m15-ssc-discovery

COMMON_SRCS := m15_ssc_proto.c
CLI_SRCS := $(COMMON_SRCS) m15_ssc_discovery.c
TEST_SRCS := $(COMMON_SRCS) m15_ssc_discovery_test.c
HDRS := m15_ssc_proto.h

.PHONY: all host test arm64 check clean

all: host test arm64

$(OUT_DIR):
	mkdir -p $(OUT_DIR)

host: $(HOST_BIN)
$(HOST_BIN): $(CLI_SRCS) $(HDRS) | $(OUT_DIR)
	$(HOST_CC) $(CFLAGS) -o $@ $(CLI_SRCS)

test: $(TEST_BIN)
$(TEST_BIN): $(TEST_SRCS) $(HDRS) | $(OUT_DIR)
	$(HOST_CC) $(CFLAGS) -o $@ $(TEST_SRCS) -lm

arm64: $(ARM64_BIN)
$(ARM64_BIN): $(CLI_SRCS) $(HDRS) | $(OUT_DIR)
	$(ARM64_CC) $(CFLAGS) -static -o $@ $(CLI_SRCS)

check: $(TEST_BIN) $(HOST_BIN)
	$(TEST_BIN)
	$(HOST_BIN) --help >/dev/null 2>&1

clean:
	rm -f $(HOST_BIN) $(TEST_BIN) $(ARM64_BIN)
