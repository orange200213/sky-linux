# M15-T4-A bounded ON_CHANGE BU27030 ambient_light sampler & offline cycle analyzer
#
# Build all targets (from repo root):
#   make -C tools/m15-ssc-als all
# Run offline unit tests & default-help check:
#   make -C tools/m15-ssc-als check
#
# Artifacts written to out/tmp/m15-t4-a/:
#   - m15-ssc-als-host   (x86_64 host CLI / offline replay & cycle analyzer)
#   - m15-ssc-als-test   (x86_64 offline simulated unit tests)
#   - m15-ssc-als        (static AArch64 CLI for SM4450 sky)

HOST_CC ?= gcc
ARM64_CC ?= aarch64-linux-gnu-gcc
CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror
LDLIBS := -lm
OUT_DIR := ../../out/tmp/m15-t4-a

HOST_BIN := $(OUT_DIR)/m15-ssc-als-host
TEST_BIN := $(OUT_DIR)/m15-ssc-als-test
ARM64_BIN := $(OUT_DIR)/m15-ssc-als

COMMON_SRCS := m15_als_core.c
CLI_SRCS := $(COMMON_SRCS) m15_als_main.c
TEST_SRCS := $(COMMON_SRCS) m15_als_test.c
HDRS := m15_als_core.h

.PHONY: all host test arm64 check clean

all: host test arm64

$(OUT_DIR):
	mkdir -p $(OUT_DIR)

host: $(HOST_BIN)
$(HOST_BIN): $(CLI_SRCS) $(HDRS) | $(OUT_DIR)
	$(HOST_CC) $(CFLAGS) -o $@ $(CLI_SRCS) $(LDLIBS)

test: $(TEST_BIN)
$(TEST_BIN): $(TEST_SRCS) $(HDRS) | $(OUT_DIR)
	$(HOST_CC) $(CFLAGS) -o $@ $(TEST_SRCS) $(LDLIBS)

arm64: $(ARM64_BIN)
$(ARM64_BIN): $(CLI_SRCS) $(HDRS) | $(OUT_DIR)
	$(ARM64_CC) $(CFLAGS) -static -o $@ $(CLI_SRCS) $(LDLIBS)

check: $(TEST_BIN) $(HOST_BIN)
	$(TEST_BIN)
	$(HOST_BIN) >/dev/null

clean:
	rm -f $(HOST_BIN) $(TEST_BIN) $(ARM64_BIN)
