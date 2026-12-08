# SPDX-License-Identifier: GPL-3.0-or-later
# mapple android-compat: libhybris (bionic linker + hooks) ported to Darwin, plus the Darwin bionic shim.
#   make            host build (macOS arm64): build/q.so, build/libandroid-compat.dylib, build/hwvk_probe,
#                   build/stubs/*.so (empty ELF stand-ins for the Android system libraries)
#   make IOS=1      the same for iOS arm64 (the phone); needs the iPhoneOS SDK
#   make probe-env  prints the environment for running build/hwvk_probe against a stock vendor tree
comma := ,
LLVM   ?= /opt/homebrew/opt/llvm/bin
ifeq ($(IOS),1)
B      ?= build-ios
IOS_SDK ?= /Applications/Xcode-15.4.app/Contents/Developer/Platforms/iPhoneOS.platform/Developer/SDKs/iPhoneOS.sdk
TARGET := -arch arm64 -isysroot $(IOS_SDK) -miphoneos-version-min=16.0
UNSIGN := codesign --remove-signature
else
B      ?= build
UNSIGN := true
TARGET := -arch arm64
endif
H      := libhybris/hybris
Q      := $(H)/common/q
COMMON := -D_FORTIFY_SOURCE=0 -fno-stack-protector -g -O1 -fPIC $(TARGET) \
          -include darwin-compat/darwin_compat.h -Idarwin-compat/include -I$(H)/include -I$(H)/common -Iinclude
CFLAGS_HYBRIS := $(COMMON) -include darwin-compat/glibc_on_darwin.h -std=gnu99 -w
CXXFLAGS_Q    := $(COMMON) -std=gnu++17 -w -I$(Q) -I$(Q)/bionic/libc -I$(Q)/bionic/libc/include -D_USING_LIBCXX \
                 -DDEFAULT_HYBRIS_LD_LIBRARY_PATH='"/vendor/lib64/hw:/vendor/lib64/egl:/vendor/lib64:/system/lib64"'
CFLAGS_SHIM   := -D_FORTIFY_SOURCE=0 -g -O1 -fPIC $(TARGET) -std=gnu11 -Wall -Wno-unused-parameter -Iinclude \
                 -I$(H)/include

Q_SRCS := hybris_compat.cpp dlfcn.cpp linker_allocator.cpp linker_block_allocator.cpp linker.cpp linker_cfi.cpp \
          linker_config.cpp linker_dlwarning.cpp linker_gdb_support.cpp linker_globals.cpp linker_logger.cpp \
          linker_main.cpp linker_mapped_file_fragment.cpp linker_memory.cpp linker_namespaces.cpp linker_phdr.cpp \
          linker_sdk_versions.cpp linker_soinfo.cpp linker_tls.cpp linker_utils.cpp rt.cpp \
          bionic/libc/bionic/bionic_call_ifunc_resolver.cpp bionic/libc/bionic/bionic_elf_tls.cpp \
          bionic/libc/bionic/bionic_allocator.cpp
Q_OBJS := $(patsubst %.cpp,$(B)/q/%.o,$(Q_SRCS)) $(B)/q/strlcpy.o $(B)/q/strlcat.o $(B)/q/mapple_elf_darwin.o

HYBRIS_C := $(H)/common/hooks.c $(H)/common/hooks_shm.c $(H)/common/logging.c $(H)/common/sysconf.c \
            $(H)/common/legacy_properties/properties.c $(H)/common/legacy_properties/cache.c \
            $(H)/common/legacy_properties/runtime_cache.c darwin-compat/glibc_on_darwin.c
HYBRIS_CXX := $(H)/common/dso_handle_counters.cpp
SHIM_C := shim/bionic_libc.c shim/bionic_printf.c shim/bionic_xlat.c shim/bionic_pthread.c shim/bionic_mutex.c shim/bionic_cond.c shim/native_image.c shim/android_stubs.c \
          shim/mapple_hooks.c shim/runtime.c shim/elf_unwind.c bridge/devices.c
UNW := third_party/libunwind
UNW_OBJS := $(B)/unw/libunwind.o $(B)/unw/UnwindLevel1.o $(B)/unw/UnwindLevel1-gcc-ext.o \
            $(B)/unw/UnwindRegistersSave.o $(B)/unw/UnwindRegistersRestore.o
UNW_FLAGS := $(TARGET) -g -O1 -fPIC -D_LIBUNWIND_HIDE_SYMBOLS -D_LIBUNWIND_IS_NATIVE_ONLY -fvisibility=hidden \
             -funwind-tables -I$(UNW)/include -w
LIB_OBJS := $(UNW_OBJS) $(patsubst %.c,$(B)/lib/%.o,$(HYBRIS_C)) $(patsubst %.cpp,$(B)/lib/%.o,$(HYBRIS_CXX)) \
            $(patsubst %.c,$(B)/lib/%.o,$(SHIM_C)) $(B)/lib/shim/aapcs_variadic.o

# Android libraries the vendor GPU closure links against that are served by the hook tables
STUB_LIBS := libc.so libm.so libdl.so liblog.so libnativewindow.so libsync.so libhardware.so libcutils.so \
             libutils.so libbase.so libhidlbase.so libhidlmemory.so libgralloctypes.so libvndksupport.so \
             libutilscallstack.so libEGL.so libz.so libgpud.so libgpu_aux.so libged.so libgralloc_extra.so \
             libion.so libdmabufheap.so libgralloc_metadata.so libdpframework.so \
             android.hardware.graphics.common@1.0.so android.hardware.graphics.common@1.1.so \
             android.hardware.graphics.common@1.2.so android.hardware.graphics.mapper@2.0.so \
             android.hardware.graphics.mapper@2.1.so android.hardware.graphics.mapper@3.0.so \
             android.hardware.graphics.mapper@4.0.so vendor.mediatek.hardware.mms@1.5.so libPVRMtkutils.so

all: $(B)/q.so $(B)/libandroid-compat.dylib $(B)/hwvk_probe $(B)/eh_probe $(B)/gl_probe $(addprefix $(B)/stubs/,$(STUB_LIBS))

ifneq ($(IOS),1)
$(B)/mutex-abi-test: tools/mutex_abi_test.c
	@mkdir -p $(@D)
	clang $(TARGET) -O2 -Wall -Wextra -Werror $< -o $@
test-mutex-abi: $(B)/mutex-abi-test $(B)/libandroid-compat.dylib
	$(B)/mutex-abi-test $(abspath $(B)/libandroid-compat.dylib)
$(B)/elf-page-test: tools/elf_page_test.c darwin-compat/mapple_elf_darwin.c
	@mkdir -p $(@D)
	clang $(TARGET) -O2 -Wall -Wextra -Werror -Idarwin-compat/include $^ -o $@
test-elf-pages: $(B)/elf-page-test
	$(B)/elf-page-test
.PHONY: test-mutex-abi test-elf-pages
endif

# test ELF for the unwinder; links against Android's libc++.so (LIBCXX_SO, from the system image)
LIBCXX_SO ?= $(firstword $(wildcard $(ACOMPAT_ROOT)/system/lib64/libc++.so))
$(B)/test/libmapple_ehtest.so: tools/eh_test.cpp $(B)/stubs/libc.so
	@mkdir -p $(B)/test
	$(LLVM)/clang++ --target=aarch64-linux-android29 -fuse-ld=lld -nostdlib -nostdinc++ -shared -fPIC -O1 \
	  -fexceptions -Wl,-soname,libmapple_ehtest.so -Wl,-z,max-page-size=16384 $< $(LIBCXX_SO) $(B)/stubs/libc.so -o $@
$(B)/gl_probe: tools/gl_probe.c $(B)/libandroid-compat.dylib
	clang $(CFLAGS_SHIM) -o $@ $< -L$(B) -landroid-compat -Wl,-rpath,@executable_path
	$(UNSIGN) $@
$(B)/eh_probe: tools/eh_probe.c $(B)/libandroid-compat.dylib
	clang $(CFLAGS_SHIM) -o $@ $< -L$(B) -landroid-compat -Wl,-rpath,@executable_path
	$(UNSIGN) $@

$(B)/q/%.o: $(Q)/%.cpp
	@mkdir -p $(dir $@)
	clang++ $(CXXFLAGS_Q) -c $< -o $@
$(B)/q/strlcpy.o: $(H)/common/strlcpy.c
	@mkdir -p $(dir $@)
	clang $(CFLAGS_HYBRIS) -c $< -o $@
$(B)/q/strlcat.o: $(H)/common/strlcat.c
	clang $(CFLAGS_HYBRIS) -c $< -o $@
$(B)/q/mapple_elf_darwin.o: darwin-compat/mapple_elf_darwin.c
	clang $(TARGET) -g -O1 -Wall -Idarwin-compat/include -c $< -o $@
# libhybris loads its linker as a plugin (dlopen of <dir>/q.so); a Mach-O bundle under that name works as is.
$(B)/q.so: $(Q_OBJS)
	clang++ $(TARGET) -dynamiclib -undefined dynamic_lookup -o $@ $^
	$(UNSIGN) $@

$(B)/lib/%.o: %.c
	@mkdir -p $(dir $@)
	clang $(if $(filter shim/% bridge/%,$<),$(CFLAGS_SHIM),$(CFLAGS_HYBRIS)) -c $< -o $@
$(B)/lib/%.o: %.cpp
	@mkdir -p $(dir $@)
	clang++ $(COMMON) -std=gnu++17 -w -c $< -o $@
$(B)/unw/%.o: $(UNW)/src/%.cpp
	@mkdir -p $(dir $@)
	clang++ $(UNW_FLAGS) -std=c++17 -fno-exceptions -fno-rtti -c $< -o $@
$(B)/unw/%.o: $(UNW)/src/%.c
	@mkdir -p $(dir $@)
	clang $(UNW_FLAGS) -std=c99 -c $< -o $@
$(B)/unw/%.o: $(UNW)/src/%.S
	@mkdir -p $(dir $@)
	clang $(UNW_FLAGS) -c $< -o $@
$(B)/lib/shim/native_image.o: shim/native_image.c include/native_image.h
	@mkdir -p $(dir $@)
	clang $(CFLAGS_SHIM) -I../../../external/mesa/include/android_stub -I../../../kernel/mediatek/common/gpu/pvr/xnu -c $< -o $@
$(B)/lib/shim/aapcs_variadic.o: shim/aapcs_variadic.S
	@mkdir -p $(dir $@)
	clang $(TARGET) -c $< -o $@
KM_SYMS := PVRXnuSetTrace PVRXnuDriverInit PVRXnuOpen PVRXnuClose PVRXnuIoctl pvr_host_timeline_open pvr_host_timeline_ioctl pvr_host_fence_ioctl
$(B)/libandroid-compat.dylib: $(LIB_OBJS)
	clang++ $(TARGET) -dynamiclib -install_name @rpath/libandroid-compat.dylib -o $@ $^ -lz $(addprefix -Wl$(comma)-U$(comma)_,$(KM_SYMS)) -framework IOSurface -framework CoreFoundation
	$(UNSIGN) $@

VK_INC := -I../../../external/mesa/include
$(B)/vk-queue-check: tools/vk-queue-check.c
	@mkdir -p $(@D)
	clang $(TARGET) $(VK_INC) -std=c11 -O2 -Wall -Wextra -Werror -o $@ $<

$(B)/hwvk_probe: tools/hwvk_probe.c tools/pvr_caps.c tools/pvr_caps_gen.h $(B)/libandroid-compat.dylib
	clang $(CFLAGS_SHIM) $(VK_INC) -o $@ tools/hwvk_probe.c tools/pvr_caps.c -L$(B) -landroid-compat -Wl,-rpath,@executable_path
	$(UNSIGN) $@

# host only: hwvk_probe with the pvrsrvkm port linked in (ACOMPAT_DEVICE=km), hardware stubbed, connect-only
KM_HOST := ../../../kernel/mediatek/common/gpu/pvr/host
km-objs:
	$(MAKE) -C $(KM_HOST) OUT=out-nosan SAN= out-nosan/pvrkm_host
$(B)/hwvk_probe_km: tools/hwvk_probe.c tools/pvr_caps.c $(B)/libandroid-compat.dylib km-objs
	clang $(CFLAGS_SHIM) $(VK_INC) -o $@ tools/hwvk_probe.c tools/pvr_caps.c $(filter-out %/main.o,$(wildcard $(KM_HOST)/out-nosan/*.o)) \
	  -L$(B) -landroid-compat -Wl,-rpath,@executable_path -Wl,-export_dynamic
.PHONY: km-objs

ifneq ($(IOS),1)
$(B)/sync_merge_test: tools/sync_merge_test.c $(B)/libandroid-compat.dylib km-objs
	clang $(CFLAGS_SHIM) -I$(KM_HOST)/../xnu -o $@ $< $(filter-out %/main.o,$(wildcard $(KM_HOST)/out-nosan/*.o)) \
	  -L$(B) -landroid-compat -Wl,-rpath,@executable_path -Wl,-export_dynamic
test-sync-merge: $(B)/sync_merge_test
	$(B)/sync_merge_test --unsupported
	$(B)/sync_merge_test
.PHONY: test-sync-merge
endif

# tools/pvr_caps_gen.h is generated (checked in): make caps-gen to refresh it from vulkan_core.h
caps-gen:
	python3 tools/gen_caps.py ../../../external/mesa/include/vulkan/vulkan_core.h tools/pvr_caps_gen.h
.PHONY: caps-gen

$(B)/stubs/%.so:
	@mkdir -p $(B)/stubs
	echo 'int __mapple_stub;' | $(LLVM)/clang --target=aarch64-linux-android29 -fuse-ld=lld -nostdlib -shared \
	  -fPIC -Wl,-soname,$*.so -Wl,-z,max-page-size=16384 -x c - -o $@

probe-env:
	@echo 'ACOMPAT_ROOT=<android root: vendor/ -> stock vendor tree, system/lib64/ -> build/stubs + libc++.so>'
	@echo 'HYBRIS_LINKER_DIR=$(abspath $(B)) HYBRIS_LD_LIBRARY_PATH=$$ACOMPAT_ROOT/vendor/lib64/hw:$$ACOMPAT_ROOT/vendor/lib64/mt6855:$$ACOMPAT_ROOT/vendor/lib64:$$ACOMPAT_ROOT/system/lib64'
	@echo 'HYBRIS_BUILD_PROP=$$ACOMPAT_ROOT/vendor/build.prop ACOMPAT_DEVICE=none|mock'

clean:
	rm -rf $(B)
.PHONY: all clean probe-env

$(B)/lib/shim/mapple_hooks.o: shim/mapple_hooks.def
$(LIB_OBJS): include/acompat.h

# M4a: the ICD over the HAL (M4-WSI-PLUGIN.md §1) and its probe; icd_probe_km links the host km harness like
# hwvk_probe_km (the dylib resolves the km symbols from the executable)
$(B)/libvulkan_pvr.dylib: icd/libvulkan_pvr.c $(B)/libandroid-compat.dylib
	clang $(CFLAGS_SHIM) $(VK_INC) -dynamiclib -fvisibility=hidden -install_name @rpath/libvulkan_pvr.dylib -o $@ $< \
	  -L$(B) -landroid-compat -Wl,-rpath,@loader_path
	$(UNSIGN) $@
$(B)/icd_probe_km: tools/icd_probe.c $(B)/libvulkan_pvr.dylib km-objs
	clang $(CFLAGS_SHIM) $(VK_INC) -o $@ tools/icd_probe.c $(filter-out %/main.o,$(wildcard $(KM_HOST)/out-nosan/*.o)) \
	  -L$(B) -landroid-compat -Wl,-rpath,@executable_path -Wl,-export_dynamic
	$(UNSIGN) $@
