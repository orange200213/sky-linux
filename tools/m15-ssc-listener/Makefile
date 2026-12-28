# M15-T1-R4 Standalone Sandboxed SSC FastRPC Listener Makefile
#
# Builds host unit test, host CLI, and static AArch64 CLI into out/tmp/m15-t1-r4/
# strictly against #93 mainline UAPI include/uapi/misc/fastrpc.h.

OUT_DIR      ?= ../../out/tmp/m15-t1-r4
UAPI_SRC     ?= /root/sky-build/linux-7.3-2d2255712702/include/uapi/misc/fastrpc.h
UAPI_STAGE   ?= /tmp/m15-t1-r4-uapi

CC_HOST      ?= gcc
CC_AARCH64   ?= aarch64-linux-gnu-gcc
CFLAGS_BASE  := -std=c11 -O2 -Wall -Wextra -Werror -pthread -I$(UAPI_STAGE)

COMMON_SRCS  := m15_vfs.c m15_fastrpc_proto.c
CLI_SRCS     := $(COMMON_SRCS) m15_ssc_listener.c
TEST_SRCS    := $(COMMON_SRCS) m15_ssc_listener_test.c

.PHONY: all stage-uapi host test aarch64 clean

all: host test aarch64

stage-uapi:
	@mkdir -p $(UAPI_STAGE)/misc $(OUT_DIR)
	@cp -f $(UAPI_SRC) $(UAPI_STAGE)/misc/fastrpc.h

host: stage-uapi
	$(CC_HOST) $(CFLAGS_BASE) -o $(OUT_DIR)/m15-ssc-listener-host $(CLI_SRCS)

test: stage-uapi
	$(CC_HOST) $(CFLAGS_BASE) -o $(OUT_DIR)/m15-ssc-listener-test $(TEST_SRCS)

aarch64: stage-uapi
	$(CC_AARCH64) $(CFLAGS_BASE) -static -o $(OUT_DIR)/m15-ssc-listener $(CLI_SRCS)

clean:
	rm -f $(OUT_DIR)/m15-ssc-listener-host $(OUT_DIR)/m15-ssc-listener-test $(OUT_DIR)/m15-ssc-listener
