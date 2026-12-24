KEXT        := HP14SSMC
VERSION     := 1.1.3
MIN_OS      ?= 10.13
SCRATCH     ?= deps
SDK         ?= $(SCRATCH)/MacKernelSDK
LILU        ?= $(SCRATCH)/Lilu/Lilu
VSMC        ?= $(SCRATCH)/VirtualSMC

CXX         := xcrun clang++
CC          := xcrun clang
RESDIR      := $(shell xcrun clang -print-resource-dir 2>/dev/null)
CCKEXT      := $(firstword $(wildcard $(RESDIR)/lib/darwin/libclang_rt.cc_kext.a) -lcc_kext)
ARCH        := -arch x86_64 -mmacosx-version-min=$(MIN_OS)

COMMON      := $(ARCH) -mkernel -nostdinc -fno-builtin -fno-common -mno-red-zone \
               -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT \
               -DPRODUCT_NAME=$(KEXT) -DMODULE_VERSION=$(VERSION) -DKEXT_VERSION='"$(VERSION)"' \
               -I$(SDK)/Headers -I$(LILU) -I$(VSMC) -I$(KEXT) \
               -Wall -Wextra -Wno-unused-parameter -Wno-deprecated-declarations -Os
CXXFLAGS    := $(COMMON) -std=gnu++17 -fapple-kext -fno-rtti -fno-exceptions -fno-stack-protector
CFLAGS      := $(COMMON) -std=gnu11 -fno-stack-protector
LDFLAGS     := -arch x86_64 -kext -undefined dynamic_lookup -no_fixup_chains \
               -macos_version_min $(MIN_OS)

BUILD       := build
OBJ         := $(BUILD)/obj
OUT         := $(BUILD)/$(KEXT).kext

.PHONY: all test acpi clean

all: $(OUT)

$(OBJ):
	mkdir -p $@

$(OBJ)/HP14SSMC.o: $(KEXT)/HP14SSMC.cpp $(KEXT)/HP14SSMC.hpp $(KEXT)/HP14SSMCLogic.hpp | $(OBJ)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(OBJ)/kmod_info.o: $(KEXT)/kmod_info.c | $(OBJ)
	$(CC) $(CFLAGS) -c $< -o $@

$(OUT): $(OBJ)/HP14SSMC.o $(OBJ)/kmod_info.o $(KEXT)/Info.plist
	rm -rf $@ && mkdir -p $@/Contents/MacOS
	xcrun ld $(LDFLAGS) -o $@/Contents/MacOS/$(KEXT) $(OBJ)/HP14SSMC.o $(OBJ)/kmod_info.o \
		$(SDK)/Library/x86_64/libkmod.a $(CCKEXT)
	strip -S $@/Contents/MacOS/$(KEXT)
	sed 's/__VERSION__/$(VERSION)/g' $(KEXT)/Info.plist > $@/Contents/Info.plist

test: | $(BUILD)
	$(CXX) -std=c++17 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror \
		-I$(KEXT) tests/test_hp14s_smc.cpp -o $(BUILD)/test_hp14s_smc
	ASAN_OPTIONS=detect_leaks=0 ./$(BUILD)/test_hp14s_smc

acpi: | $(BUILD)
	iasl -ve -p $(BUILD)/SSDT-HP14S-THRM ACPI/SSDT-HP14S-THRM.dsl

$(BUILD):
	mkdir -p $@

clean:
	rm -rf $(BUILD)
