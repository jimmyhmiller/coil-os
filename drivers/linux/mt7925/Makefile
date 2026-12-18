# SPDX-License-Identifier: GPL-2.0-only
# Build build/wifi/wifi.bin: Linux's MT7925 driver, mac80211 and cfg80211 with
# the kernel functions they need. Run from the repository root by tools/boot.coil:
#   make -f drivers/linux/mt7925/Makefile

HERE := drivers/linux/mt7925
LINUX := $(HERE)/upstream
OUT := build/wifi
LLVM := /opt/homebrew/opt/llvm/bin
MT76 := drivers/net/wireless/mediatek/mt76

SOURCES := $(shell cat $(HERE)/sources.txt)
OBJECTS := $(SOURCES:%.c=$(OUT)/upstream/%.o) \
	   $(patsubst $(HERE)/kernel/%.c,$(OUT)/kernel/%.o,$(wildcard $(HERE)/kernel/*.c)) \
	   $(patsubst $(HERE)/kernel/%.S,$(OUT)/kernel/%.asm.o,$(wildcard $(HERE)/kernel/*.S))

# compat/include replaces two headers: see the comments in them.
INCLUDES := -nostdinc -I$(HERE)/compat/include \
	-I$(LINUX)/arch/x86/include -I$(LINUX)/arch/x86/include/generated \
	-I$(LINUX)/include \
	-I$(LINUX)/arch/x86/include/uapi -I$(LINUX)/arch/x86/include/generated/uapi \
	-I$(LINUX)/include/uapi -I$(LINUX)/include/generated/uapi \
	-include $(LINUX)/include/linux/compiler-version.h \
	-include $(LINUX)/include/linux/kconfig.h \
	-include $(LINUX)/include/linux/compiler_types.h

# Linux's own x86-64 flags, but position-independent, so that the image can be
# loaded anywhere. No floating point or vector registers.
FLAGS := --target=x86_64-linux-gnu -D__KERNEL__ -std=gnu11 -O2 \
	-fmacro-prefix-map=$(LINUX)/= \
	-fPIE -fvisibility=hidden -fdirect-access-external-data \
	-ffunction-sections -fdata-sections \
	-fshort-wchar -funsigned-char -fno-common -fno-strict-aliasing \
	-fno-strict-overflow -fno-delete-null-pointer-checks -fstrict-flex-arrays=3 \
	-ftrivial-auto-var-init=zero -fno-stack-protector \
	-fno-asynchronous-unwind-tables -fcf-protection=none \
	-mno-sse -mno-mmx -mno-sse2 -mno-3dnow -mno-avx -mno-80387 \
	-mno-red-zone -mstack-alignment=16

name = $(subst -,_,$(basename $(notdir $1)))
module = $(subst -,_,$(notdir $(patsubst %/,%,$(dir $1))))
naming = -DKBUILD_BASENAME='"$(call name,$1)"' -DKBUILD_MODNAME='"$(call name,$1)"' \
	 -DKBUILD_MODFILE='"$(call module,$1)"' -D__KBUILD_MODNAME=kmod_$(call name,$1)

$(OUT)/wifi.bin: $(OUT)/wifi.elf
	@$(LLVM)/llvm-objcopy -O binary $< $@

$(OUT)/wifi.elf: $(OBJECTS) $(HERE)/image.ld
	@ld.lld -pie --no-dynamic-linker -z norelro --gc-sections -T $(HERE)/image.ld -o $@ $(OBJECTS)

$(OUT)/upstream/%.o: $(LINUX)/%.c $(HERE)/Makefile
	@mkdir -p $(dir $@)
	@$(LLVM)/clang $(INCLUDES) $(FLAGS) -w -I$(dir $<) $(call naming,$<) -MMD -c $< -o $@

$(OUT)/kernel/%.o: $(HERE)/kernel/%.c $(HERE)/Makefile
	@mkdir -p $(dir $@)
	@$(LLVM)/clang $(INCLUDES) $(FLAGS) -Wall -Werror -Wno-unused-function \
		-Wno-pointer-sign -Wno-address-of-packed-member -Wno-gnu \
		-I$(LINUX)/$(MT76) -I$(LINUX)/net/mac80211 -I$(LINUX)/net/wireless \
		-I$(LINUX)/net/core $(call naming,$<) -MMD -c $< -o $@

$(OUT)/kernel/%.asm.o: $(HERE)/kernel/%.S $(HERE)/Makefile
	@mkdir -p $(dir $@)
	@$(LLVM)/clang --target=x86_64-linux-gnu -c $< -o $@

-include $(OBJECTS:.o=.d)
