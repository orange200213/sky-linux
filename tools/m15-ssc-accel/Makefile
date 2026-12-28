# M15-T2 bounded 25 Hz BMA4xy accelerometer sampler & offline six-face analyzer
#
# Build all targets (from repo root):
#   make -C tools/m15-ssc-accel all
# Run offline unit tests & default-help check:
#   make -C tools/m15-ssc-accel check
#
# Artifacts written to out/tmp/m15-t2/:
#   - m15-ssc-accel-host   (x86_64 host CLI / offline replay & six-face analyzer)
#   - m15-ssc-accel-test   (x86_64 offline simulated unit tests)
#   - m15-ssc-accel        (static AArch64 CLI for SM4450 sky)

HOST_CC ?= gcc
ARM64_CC ?= aarch64-linux-gnu-gcc
CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror
LDLIBS := -lm
OUT_DIR := ../../out/tmp/m15-t2

HOST_BIN := $(OUT_DIR)/m15-ssc-accel-host
TEST_BIN := $(OUT_DIR)/m15-ssc-accel-test
ARM64_BIN := $(OUT_DIR)/m15-ssc-accel

COMMON_SRCS := m15_accel_core.c
CLI_SRCS := $(COMMON_SRCS) m15_accel_main.c
TEST_SRCS := $(COMMON_SRCS) m15_accel_test.c
HDRS := m15_accel_core.h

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
