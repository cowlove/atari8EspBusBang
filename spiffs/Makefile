.DEFAULT_GOAL := all

# Default: setup-build-env.sh's prefix, else the older ~/opt/llvm-mos (as
# tools/export_build_env.sh picks).
LLVM_MOS_BIN ?= $(firstword $(wildcard $(HOME)/opt/llvm-mos-atarimax128/bin $(HOME)/opt/llvm-mos/bin) $(HOME)/opt/llvm-mos-atarimax128/bin)
ATARIMAX_CC ?= $(LLVM_MOS_BIN)/mos-atari8-cart-atarimax128-clang
HELLO_CC ?= $(LLVM_MOS_BIN)/mos-atari8-cart-std-clang
MEGACART_CC ?= $(LLVM_MOS_BIN)/mos-atari8-cart-megacart-clang
DOS_CC ?= $(LLVM_MOS_BIN)/mos-atari8-dos-clang
IDF_PATH ?= /opt/esp-idf
SPIFFS_GEN := $(IDF_PATH)/components/spiffs/spiffsgen.py
BUILD_DIR := .build
ROM_BUILD := $(BUILD_DIR)/stress.rom
CART_BUILD := $(BUILD_DIR)/stress.car
HELLO_BUILD := $(BUILD_DIR)/hello.rom
HELLO_EXE_BUILD := $(BUILD_DIR)/hello.exe
SIMPLEMEM_BUILD := $(BUILD_DIR)/simplemem.rom
MEGACART_ROM_BUILD := $(BUILD_DIR)/stress-megacart.rom
MEGACART_CART_BUILD := $(BUILD_DIR)/stress-megacart.car
# The A15 lead-in suite (stress.c -DSTRESS_LEADIN=1; main -DHALT_LEADIN=1,
# boot configuration LEADIN): its own cartridge, so it never shadows stress.
LEADIN_ROM_BUILD := $(BUILD_DIR)/stress-leadin.rom
LEADIN_CART_BUILD := $(BUILD_DIR)/stress-leadin.car
# The PORTB storm (stress.c -DSTRESS_PORTB=1, boot configuration
# PORTB_STRESS): its own cartridge too.
PORTB_ROM_BUILD := $(BUILD_DIR)/stress-portb.rom
PORTB_CART_BUILD := $(BUILD_DIR)/stress-portb.car
CMPHALT_EXE := $(BUILD_DIR)/cmphalt.EXE
# x.bat's test of the failure path: one byte written into a file in place.
CORRUPT_EXE := $(BUILD_DIR)/corrupt.EXE
# x.bat's test file (D1:A, an engineered pattern) and cmphalt's reference to
# it, both from tools/cmphalt_pattern.py.
PATTERN_A := $(BUILD_DIR)/a
CMPHALT_REF := $(BUILD_DIR)/cmphalt_ref.h
# The spiffs partition size, from ../partitions.csv (spiffs.bin depends on it).
IMAGE_SIZE := $(shell ../tools/partinfo.sh spiffs size)
# gzipped images only: no uncompressed .atr/.car (simplemem.rom, 8 KB, is
# listed by name below). Disks inflate into PSRAM on mount.
IMAGE_FILE_GLOBS := *.[cC][aA][rR].[gG][zZ] *.[rR][oO][mM].[gG][zZ] *.[aA][tT][rR].[gG][zZ] *.[rR][oO][mM]
IMAGE_FILES := $(filter-out stress.car,$(wildcard $(IMAGE_FILE_GLOBS)))
CONFIG_FILE := $(wildcard config.txt)
# Boot configurations (main/sysConfig.h bootConfigFiles): config/<NAME>.cfg,
# config/current, packed as they are. The .cfg files are tracked: the repo's
# configurations, the only source of them (no built-in profiles); current
# (the name of the one to boot: boot.sh -bc writes it) stays untracked.
BOOT_CONFIG_FILES := $(wildcard config/*)
# The fewest erased 4 KB blocks a built image may have. SPIFFS rewrites a
# sector by writing new pages and garbage-collecting the old ones, and a fresh
# image has nothing to collect, so without free blocks every write fails with
# SPIFFS_ERR_FULL (-10001) while reads still work.
MIN_FREE_BLOCKS ?= 32

.PHONY: all clean

# STRESS_CFLAGS (the environment or the command line): extra flags for
# stress.c's two builds, e.g. STRESS_CFLAGS=-DSTRESS_BLANK=1 (ANTIC's DMA
# off; testpool_run.sh can put it in front of a boot.sh line). The stamp is
# rewritten when the Makefile is read, only when the flags changed, so a
# change rebuilds both carts and spiffs.bin, and "make -q" stays quiet
# otherwise (tools/flash_spiffs.sh -u flashes only a changed image).
STRESS_CFLAGS ?=
STRESS_CFLAGS_STAMP := $(BUILD_DIR)/stress.cflags
$(shell mkdir -p $(BUILD_DIR); printf '%s\n' '$(STRESS_CFLAGS)' | cmp -s - $(STRESS_CFLAGS_STAMP) 2>/dev/null || printf '%s\n' '$(STRESS_CFLAGS)' > $(STRESS_CFLAGS_STAMP))

# XBAT_CORRUPT=1 or D2, or D8 (the environment, e.g. in front of a boot.sh
# line, as STRESS_CFLAGS): d2's x.bat with that drive's CORRUPT.EXE line on
# (D2:B, or the RAMDISK's D8:B), a deliberate failure of the compare (tools/prepare_spiffs_disk.sh). Stamped the same
# way, so switching it rebuilds d2.
XBAT_CORRUPT ?=
XBAT_CORRUPT_STAMP := $(BUILD_DIR)/xbat.corrupt
$(shell printf '%s\n' '$(XBAT_CORRUPT)' | cmp -s - $(XBAT_CORRUPT_STAMP) 2>/dev/null || printf '%s\n' '$(XBAT_CORRUPT)' > $(XBAT_CORRUPT_STAMP))

$(PATTERN_A) $(CMPHALT_REF) &: ../tools/cmphalt_pattern.py | $(BUILD_DIR)
	python3 -I ../tools/cmphalt_pattern.py $(PATTERN_A) $(CMPHALT_REF)

$(CMPHALT_EXE): Makefile cmphalt.c cmphalt.ld $(CMPHALT_REF) | $(BUILD_DIR)
	$(LLVM_MOS_BIN)/mos-atari8-dos-clang -Oz -I$(BUILD_DIR) -T cmphalt.ld cmphalt.c -o $@

$(CORRUPT_EXE): Makefile corrupt.c | $(BUILD_DIR)
	$(LLVM_MOS_BIN)/mos-atari8-dos-clang -Oz corrupt.c -o $@

cmphalt: $(CMPHALT_EXE)
.PHONY: cmphalt

all: spiffs.bin

$(ROM_BUILD): Makefile stress.c read.s cartridge.h atari_memory.h $(STRESS_CFLAGS_STAMP) | $(BUILD_DIR)
	$(ATARIMAX_CC) $(STRESS_CFLAGS) stress.c read.s -Oz -Wl,--defsym=__cart_rom_size=128 -o $@
	$(call check_banked_bit,$@)

$(BUILD_DIR)/hello.rom: Makefile hello.c read.s cartridge.h atari_memory.h | $(BUILD_DIR)
	$(HELLO_CC) hello.c read.s -Oz -o $@

$(SIMPLEMEM_BUILD): Makefile simplemem.c | $(BUILD_DIR)
	$(HELLO_CC) simplemem.c -Oz -o $@

simplemem.rom: $(SIMPLEMEM_BUILD)
	cp -- $< $@

$(MEGACART_ROM_BUILD): Makefile stress.c read.s cartridge.h atari_memory.h $(STRESS_CFLAGS_STAMP) | $(BUILD_DIR)
	$(MEGACART_CC) $(STRESS_CFLAGS) -DSTRESS_MEGACART=1 stress.c read.s -Oz -Wl,--defsym=__cart_rom_size=128 -o $@

# AtariMax: llvm-mos sets V with BIT __set_v, a byte in bank 0 ($B387): from
# code in banks 1-15 (all at $A000-$BFFF) that reads another bank's byte.
# Fail the build on any BIT of $A000-$BFFF outside bank 0 (stress.c's
# lead-in suite, 2026-12-11: a condition that was never true).
define check_banked_bit
	@if $(LLVM_MOS_BIN)/llvm-objdump -d --no-show-raw-insn $(1).elf | grep -E '^ *10[1-9a-f][ab][0-9a-f]{3}:' | grep -E 'bit[[:space:]]+\$$[ab][0-9a-f]{3}' ; then \
		echo "$(1): BIT of the cartridge window outside bank 0 (__set_v is in bank 0): rewrite that condition" >&2; mv -f $(1) $(1).bad; exit 1; fi
endef

$(LEADIN_ROM_BUILD): Makefile stress.c read.s cartridge.h atari_memory.h | $(BUILD_DIR)
	$(ATARIMAX_CC) -DSTRESS_LEADIN=1 stress.c read.s -Oz -Wl,--defsym=__cart_rom_size=128 -o $@
	$(call check_banked_bit,$@)

$(LEADIN_CART_BUILD): $(LEADIN_ROM_BUILD) ../tools/make_cart.py
	python3 ../tools/make_cart.py $(LEADIN_ROM_BUILD) $@ --type 41 --enable-dos

stress-leadin.car.gz: $(LEADIN_CART_BUILD) Makefile
	gzip -n -c $< > $@.tmp
	mv $@.tmp $@

$(PORTB_ROM_BUILD): Makefile stress.c read.s cartridge.h atari_memory.h | $(BUILD_DIR)
	$(ATARIMAX_CC) -DSTRESS_PORTB=1 stress.c read.s -Oz -Wl,--defsym=__cart_rom_size=128 -o $@
	$(call check_banked_bit,$@)

$(PORTB_CART_BUILD): $(PORTB_ROM_BUILD) ../tools/make_cart.py
	python3 ../tools/make_cart.py $(PORTB_ROM_BUILD) $@ --type 41 --enable-dos

stress-portb.car.gz: $(PORTB_CART_BUILD) Makefile
	gzip -n -c $< > $@.tmp
	mv $@.tmp $@

$(CART_BUILD): $(ROM_BUILD) ../tools/make_cart.py
	python3 ../tools/make_cart.py $(ROM_BUILD) $@ --type 41 --enable-dos

$(MEGACART_CART_BUILD): $(MEGACART_ROM_BUILD) ../tools/make_cart.py
	python3 ../tools/make_cart.py $(MEGACART_ROM_BUILD) $@ --type 29 --enable-dos

$(HELLO_EXE_BUILD): Makefile hello.c | $(BUILD_DIR)
	$(DOS_CC) -Oz hello.c -o $@

hello.rom.gz: $(HELLO_BUILD) Makefile
	gzip -n -c $< > $@.tmp
	mv $@.tmp $@

stress.car.gz: $(CART_BUILD) Makefile
	gzip -n -c $< > $@.tmp
	mv $@.tmp $@

stress-megacart.car.gz: $(MEGACART_CART_BUILD) Makefile
	gzip -n -c $< > $@.tmp
	mv $@.tmp $@

d1.atr.gz: $(HELLO_EXE_BUILD) $(CMPHALT_EXE) $(CORRUPT_EXE) x2.cmd x.cmd x256.cmd x192.cmd config.sys $(PATTERN_A) ../tools/prepare_spiffs_disk.sh
	../tools/prepare_spiffs_disk.sh d1

d2.atr.gz: $(HELLO_EXE_BUILD) x.bat $(XBAT_CORRUPT_STAMP) ../tools/prepare_spiffs_disk.sh
	XBAT_CORRUPT='$(XBAT_CORRUPT)' ../tools/prepare_spiffs_disk.sh d2

llvm_d1.atr.gz: $(HELLO_EXE_BUILD) ../tools/prepare_spiffs_disk.sh
	../tools/prepare_spiffs_disk.sh llvm_d1

$(BUILD_DIR):
	mkdir -p $@

spiffs.bin: hello.rom.gz simplemem.rom Makefile ../partitions.csv stress.car.gz stress-megacart.car.gz stress-leadin.car.gz stress-portb.car.gz d1.atr.gz d2.atr.gz llvm_d1.atr.gz $(IMAGE_FILES) $(CONFIG_FILE) $(BOOT_CONFIG_FILES)
	@set -eu; \
	stage="$$(mktemp -d ./.spiffs-stage.XXXXXX)"; \
	trap 'rm -rf "$$stage"' EXIT; \
	for file in $(IMAGE_FILE_GLOBS); do \
		test -f "$$file" || continue; \
		[ "$$file" != stress.car ] || continue; \
		echo "$$file" "$$stage"; \
		cp -- "$$file" "$$stage/"; \
	done; \
	cp -- simplemem.rom "$$stage/"; \
	if [ -f config.txt ]; then cp -- config.txt "$$stage/"; fi; \
	if [ -d config ]; then mkdir "$$stage/config" && cp -- config/* "$$stage/config/" 2>/dev/null || true; fi; \
	python3 "$(SPIFFS_GEN)" $(IMAGE_SIZE) "$$stage" "$@" \
		--block-size 4096 --page-size 256 --obj-name-len 32 --meta-len 4 \
		--no-magic --no-magic-len; \
	python3 -I -c 'import sys; d = open(sys.argv[1], "rb").read(); B = 4096; \
	free = sum(d[i:i + B] == b"\xff" * B for i in range(0, len(d), B)); \
	print(f"{sys.argv[1]}: {free} of {len(d) // B} blocks free"); \
	sys.exit(0 if free >= int(sys.argv[2]) else \
		f"{sys.argv[1]}: fewer than {sys.argv[2]} free blocks (MIN_FREE_BLOCKS): writes would fail with SPIFFS_ERR_FULL")' \
		"$@" $(MIN_FREE_BLOCKS) || { rm -f "$@"; exit 1; }

clean:
	rm -rf .build simplemem.rom stress.car.gz stress-megacart.car.gz spiffs.bin
