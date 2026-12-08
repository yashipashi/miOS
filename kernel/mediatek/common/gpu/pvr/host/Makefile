# Host (macOS arm64) build of the DDK km + the XNU OS layer with the hardware stubbed, for testing the bridge
# dispatch (SRVCORE CONNECT etc.) without the phone. `make` builds out/pvrkm_host and runs nothing; `make test` runs it.
PVR   := ..
OUT   ?= out
CC    := clang
SAN   ?= address,undefined
INCS  := $(addprefix -I$(PVR)/,$(shell cat $(PVR)/xnu/ddk_includes.txt))
DEFS  := -D__KERNEL__ -DPVR_XNU_HOST=1 -include $(PVR)/xnu/config_kernel_xnu.h
CFLAGS := -MMD -g -O1 -std=gnu11 -fno-strict-aliasing -w $(DEFS) $(INCS) -I. $(if $(SAN),-fsanitize=$(SAN))
DDK_SRCS := $(addprefix $(PVR)/ddk/,$(shell cat $(PVR)/xnu/ddk_sources.txt))
XNU_SRCS := $(filter-out $(PVR)/xnu/%_kern.c,$(wildcard $(PVR)/xnu/*.c))
HOST_SRCS := $(wildcard *.c)
objs = $(addprefix $(OUT)/,$(notdir $(1:.c=.o)))
OBJS := $(call objs,$(DDK_SRCS)) $(call objs,$(XNU_SRCS)) $(call objs,$(HOST_SRCS))
vpath %.c $(sort $(dir $(DDK_SRCS) $(XNU_SRCS))) .

all: $(OUT)/pvrkm_host
$(OUT):
	mkdir -p $@
$(OUT)/%.o: %.c | $(OUT)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/pvrkm_host: $(OBJS)
	$(CC) $(if $(SAN),-fsanitize=$(SAN)) $^ -o $@ -lpthread
test: $(OUT)/pvrkm_host
	$(OUT)/pvrkm_host
$(OUT)/test-native-checkpoints.o: ../../../../../../mapple/gpu/powervr/test-native-checkpoints.c | $(OUT)
	$(CC) $(CFLAGS) -c $< -o $@
# The replay supplies the firmware-owned checkpoint words and includes the
# actual pvr_native_sync callbacks. Keep the project's normal fd backend.
$(OUT)/test-native-checkpoints: $(OUT)/test-native-checkpoints.o $(filter-out $(OUT)/main.o $(OUT)/pvr_xnu_module.o,$(OBJS))
	$(CC) $(if $(SAN),-fsanitize=$(SAN)) -Wl,-dead_strip $^ -o $@ -lpthread
test-checkpoints: $(OUT)/test-native-checkpoints
	$(OUT)/test-native-checkpoints
clean:
	rm -rf $(OUT)
.PHONY: all test test-checkpoints clean
-include $(wildcard $(OUT)/*.d)
