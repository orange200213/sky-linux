# M15-T3 4-way physical orientation & rotation-lock tool (BMA4xy 25 Hz)
#
# Build all targets (from repo root):
#   make -C tools/m15-ssc-orientation all
# Run offline unit tests & default-help check:
#   make -C tools/m15-ssc-orientation check
# Replay real M15-T2 CSVs (if out/tmp/m15-t2/review/ is present locally):
#   make -C tools/m15-ssc-orientation realcheck
#
# Artifacts written to out/tmp/m15-t3/:
#   - m15-ssc-orientation-host   (x86_64 host CLI / offline CSV replayer)
#   - m15-ssc-orientation-test   (x86_64 offline simulated unit tests)
#   - m15-ssc-orientation        (static AArch64 CLI for SM4450 sky)

HOST_CC ?= gcc
ARM64_CC ?= aarch64-linux-gnu-gcc
CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror
LDLIBS := -lm
OUT_DIR := ../../out/tmp/m15-t3

HOST_BIN := $(OUT_DIR)/m15-ssc-orientation-host
TEST_BIN := $(OUT_DIR)/m15-ssc-orientation-test
ARM64_BIN := $(OUT_DIR)/m15-ssc-orientation

COMMON_SRCS := m15_orient_sm.c m15_orient_ssc.c
CLI_SRCS := $(COMMON_SRCS) m15_orient_main.c
TEST_SRCS := $(COMMON_SRCS) m15_orient_test.c
HDRS := m15_orient_sm.h m15_orient_ssc.h

.PHONY: all host test arm64 check realcheck clean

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

realcheck: $(HOST_BIN)
	@for f in static30s face_up face_down face_top face_bottom face_left face_right; do \
		echo "--- REAL T2 CSV: $$f.csv ---"; \
		$(HOST_BIN) --replay-csv ../../out/tmp/m15-t2/review/$$f.csv; \
	done

clean:
	rm -f $(HOST_BIN) $(TEST_BIN) $(ARM64_BIN)
