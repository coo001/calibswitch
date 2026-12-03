# Build with the QNX SDP 8.0 toolchain (source qnxsdp-env.sh first).
# Target: x86_64 QNX 8.0 (QEMU). For aarch64 targets use VARIANT=gcc_ntoaarch64le.
VARIANT ?= gcc_ntox86_64
CC      := qcc -V$(VARIANT)
CFLAGS  := -Wall -Wextra -O2 -Iinclude
OUT     := build/$(VARIANT)
BINS    := $(OUT)/calibswitchd $(OUT)/calibctl $(OUT)/ctrlloop $(OUT)/calibtest

all: $(BINS)
$(OUT):
	mkdir -p $@
$(OUT)/calibswitchd: src/calibswitchd/calibswitchd.c include/calibswitch.h | $(OUT)
	$(CC) $(CFLAGS) -o $@ $<
$(OUT)/calibctl: src/calibctl/calibctl.c include/calibswitch.h | $(OUT)
	$(CC) $(CFLAGS) -o $@ $<
$(OUT)/ctrlloop: src/ctrlloop/ctrlloop.c include/calibswitch.h include/altsrc.h | $(OUT)
	$(CC) $(CFLAGS) -o $@ $< -lm
$(OUT)/calibtest: tests/calibtest.c include/calibswitch.h include/altsrc.h | $(OUT)
	$(CC) $(CFLAGS) -o $@ $<
clean:
	rm -rf build
.PHONY: all clean
