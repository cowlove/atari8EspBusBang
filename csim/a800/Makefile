# Parallel by default, one job per core: GNU make 4.4+ applies a -j set
# here to this make and passes its job server to the atari800 sub-make.
# An explicit -jN on the command line, or JOBS=N, wins.
JOBS ?= $(shell nproc 2>/dev/null || echo 1)
ifeq ($(filter -j%,$(MAKEFLAGS)),)
MAKEFLAGS += -j$(JOBS)
endif
CXX ?= g++
CCACHE ?= ccache
CXX := $(CCACHE) $(CXX)
PROFILE ?= 0
PGFLAGS ?= -pg
VIDEO ?= 0
RUN_SEC ?= 36000
# BOOT_CONFIG: a run-time setting (the environment: run.sh's default; csim's
# Sidecar reads it before webfs/spiffs/config/current), not compiled in.
# BUS_CYCLE=1: every 6502 access from atari800's CPU runs one bus cycle
# through the board's core 1 loop body (csim_bus_cycle()), so atari800 sees
# the board's memory map (cartridge, extended memory, PBI ROM) wherever it
# asserts extSel_. Several times slower; off by default.
BUS_CYCLE ?= 0
ifeq ($(BUS_CYCLE),1)
BUS_CYCLE_FLAGS := -DCSIM_BUS_CYCLE
endif
# FAKE_SIO=1: core 0 runs the SIO stress test (main/fakeSio.h) against an
# idle 6502 (BOOT_CONFIG=FAKESIO_CSIM, csim/a800/run_fakesio.sh).
FAKE_SIO ?= 0
ifeq ($(FAKE_SIO),1)
BUS_CYCLE_FLAGS += -DFAKE_SIO
endif
# BOARD_VERSION=2: the re-spun main board's pin map (R/W on GPIO15, A14-A15
# on GPIO16-17; main/pinDefs.h; the firmware: -DBOARD_VERSION=2). Default: 1,
# the test pool's boards. BOARD_VERSION=4: experimental (data on GPIO35-42,
# MPD on GPIO43; branch exp-gpio43-mpd).
BOARD_VERSION ?= 1
BOARD_FLAGS := -DA8BB_BOARD_VERSION=$(BOARD_VERSION)
LIBSMB2_DIR := ../../components/libsmb2/libsmb2
LIBSMB2_INCLUDE_DIR := $(abspath $(LIBSMB2_DIR)/include)
LIBSMB2_BUILD_DIR := $(abspath build-libsmb2)
LIBSMB2_LIBDIR := $(LIBSMB2_BUILD_DIR)/lib
LIBSMB2_LIB := $(LIBSMB2_LIBDIR)/libsmb2.so
LIBSMB2_CPPFLAGS := -I$(LIBSMB2_INCLUDE_DIR)/smb2 -I$(LIBSMB2_INCLUDE_DIR)
CSIM_RPATH := -Wl,-rpath,'$$ORIGIN/../build-libsmb2/lib'
CPPFLAGS += $(LIBSMB2_CPPFLAGS) $(BOARD_FLAGS) -DCSIM -DATARI800_SIM -DRUN_SEC=$(RUN_SEC) -g -Iinclude -I../../main -I../../main/csim -I../../components/sidecar_link -I../../components/i2slink/include -I../../components/i2slink/src -I../../components/a8log/include -I../../components/etl/include -I../../components/etl/etl/include
# The Sidecar app runs inside CSIM over the simulated i2slink
# (csim_sidecar.cpp) over the real link code (i2slink.c) on emulated I2S
# (csim_i2s.cpp); csim.h turns on A8BB_SIDECAR.
SIDECAR_LINK_DIR := ../../components/sidecar_link
I2SLINK_DIR := ../../components/i2slink
SIDECAR_APP_DIR := ../../sidecar/main
# Disk images (components/disk_image), shared by the host and Sidecar apps.
DISK_IMAGE_DIR := ../../components/disk_image
SIDECAR_CPPFLAGS := -I$(SIDECAR_APP_DIR) -I$(DISK_IMAGE_DIR)
CPPFLAGS += $(SIDECAR_CPPFLAGS)
RUNNER_MODE ?= 1
ifeq ($(RUNNER_MODE),1)
CPPFLAGS += -DATARI800_SIM_RUNNER
endif
CXXFLAGS ?= -std=gnu++20 -Wall -Wno-sign-compare -fpermissive
CXXFLAGS += -MMD -MP -fPIC
LDFLAGS += -g -Wl,--no-undefined $(CSIM_RPATH)
LDLIBS += $(LIBSMB2_LIB) -lz

ifeq ($(PROFILE),1)
CSIM_PROFILE_FLAGS := $(PGFLAGS)
ATARI800_PROFILE_FLAGS := $(PGFLAGS)
endif
CXXFLAGS += $(CSIM_PROFILE_FLAGS)
LDFLAGS += $(CSIM_PROFILE_FLAGS)

MAIN_DIR := ../../main
BUILD_DIR := build
HYBRID_BUILD_DIR := build-atari
SOURCES := $(wildcard $(MAIN_DIR)/*.cpp)
OBJECTS := $(patsubst $(MAIN_DIR)/%.cpp,$(BUILD_DIR)/%.o,$(SOURCES))
OBJECTS += $(BUILD_DIR)/csim_stubs.o $(BUILD_DIR)/csim_atari800.o
SIDECAR_OBJECT_NAMES := csim_atari_reset.o csim_coroutine.o csim_i2s.o sidecar.o sidecar_file_server.o i2slink.o sidecarApp.o csim_sidecar.o csim_sidecar_net.o csim_httpd.o sidecarWeb.o diskFlash.o gzipImage.o diskImageSmb.o sio.o
OBJECTS += $(addprefix $(BUILD_DIR)/,$(SIDECAR_OBJECT_NAMES))
DEPFILES := $(OBJECTS:.o=.d)

ATARI800_BUILD ?= $(CURDIR)/atari800
ifeq ($(VIDEO),1)
ATARI800_DEFAULT_CONFIGURE_ARGS := --with-video=sdl2 --with-sound=sdl2
else
ATARI800_DEFAULT_CONFIGURE_ARGS := --with-video=no --with-sound=no
endif
ATARI800_CONFIGURE_ARGS ?= $(ATARI800_DEFAULT_CONFIGURE_ARGS) --disable-audiorecording --disable-dependency-tracking
# DEBUG=1: atari800 at -O0 -g3, so gdb sees its state (its CPU registers,
# cartridge and SIO variables) instead of <optimized out>. Several times
# slower; our own sources build without optimization either way.
DEBUG ?= 0
ifeq ($(DEBUG),1)
ATARI800_OPT := -O0 -g3
HYBRID_OPT := -O0 -g3
else
ATARI800_OPT := -g -Ofast
HYBRID_OPT := -g -Ofast
endif
ATARI800_CFLAGS ?= $(ATARI800_OPT) -Wno-error=unused-function
# The board's interface (include/csim_atari800.h), for pbi.c and cpu.c:
# -iquote, so the stub ESP headers beside it can't shadow anything of
# atari800's.
ATARI800_CSIM_FLAGS := -iquote $(abspath include)
ATARI800_CXXFLAGS ?=
ATARI800_LDFLAGS ?=
ATARI800_CC ?= $(CCACHE) gcc
ATARI800_CONFIG_CFLAGS := $(ATARI800_CFLAGS) $(ATARI800_CSIM_FLAGS) $(ATARI800_PROFILE_FLAGS) $(BUS_CYCLE_FLAGS)
ATARI800_CONFIG_CXXFLAGS := $(ATARI800_CXXFLAGS) $(ATARI800_PROFILE_FLAGS)
ATARI800_CONFIG_LDFLAGS := $(ATARI800_LDFLAGS) $(ATARI800_PROFILE_FLAGS)
ATARI800_CONFIG_SIGNATURE := PROFILE=$(PROFILE);VIDEO=$(VIDEO);PGFLAGS=$(PGFLAGS);CC=$(ATARI800_CC);BUS_CYCLE=$(BUS_CYCLE);FAKE_SIO=$(FAKE_SIO)
# The flags too: a change of DEBUG (or ATARI800_CFLAGS/LDFLAGS) reconfigures.
ATARI800_CONFIG_SIGNATURE := $(ATARI800_CONFIG_SIGNATURE);CFLAGS=$(ATARI800_CONFIG_CFLAGS);LDFLAGS=$(ATARI800_CONFIG_LDFLAGS)
HYBRID_BIN ?= $(CURDIR)/build-atari/atari800-csim
HYBRID_OBJECTS := $(patsubst $(MAIN_DIR)/%.cpp,$(HYBRID_BUILD_DIR)/%.o,$(SOURCES))
HYBRID_OBJECTS += $(HYBRID_BUILD_DIR)/csim_stubs.o $(HYBRID_BUILD_DIR)/csim_atari800.o
HYBRID_OBJECTS += $(addprefix $(HYBRID_BUILD_DIR)/,$(SIDECAR_OBJECT_NAMES))
HYBRID_DEPFILES := $(HYBRID_OBJECTS:.o=.d)
HYBRID_CPPFLAGS := $(LIBSMB2_CPPFLAGS) $(BOARD_FLAGS) -DCSIM -DATARI800_SIM -DRUN_SEC=$(RUN_SEC) $(HYBRID_OPT) -Iinclude -I../../main -I../../main/csim -I../../components/sidecar_link -I../../components/i2slink/include -I../../components/i2slink/src -I../../components/a8log/include -I../../components/etl/include -I../../components/etl/etl/include
HYBRID_CPPFLAGS += $(SIDECAR_CPPFLAGS) $(BUS_CYCLE_FLAGS)
# CSIM_DEFINES="-DIRQ_JAM_TEST=5 ...": main's test knobs, as boot.sh's -D's
# (a change rebuilds: it's in the flags stamp below).
CSIM_DEFINES ?=
# Main's LOG() lines in the first 10 s of simulated uptime get a "[%05u] "
# ms prefix, as in main's hardware builds (top-level CMakeLists.txt).
CPPFLAGS += -DA8LOG_BOOT_STAMP_MS=10000
HYBRID_CPPFLAGS += -DA8LOG_BOOT_STAMP_MS=10000
CPPFLAGS += $(CSIM_DEFINES)
HYBRID_CPPFLAGS += $(CSIM_DEFINES)
PROFILE_FLAGS_STAMP := $(BUILD_DIR)/.profile-flags
ATARI800_PROFILE_STAMP := $(abspath $(HYBRID_BUILD_DIR).atari800-profile-flags)

.PHONY: all hybrid atari800-configure clean FORCE

all: hybrid

runner: build/a800-csim-runner

build/a800-csim-runner: $(OBJECTS) $(LIBSMB2_LIB) FORCE
	$(CXX) $(LDFLAGS) -o $@ $(OBJECTS) $(LDLIBS)

hybrid: $(HYBRID_OBJECTS) atari800-configure
	$(MAKE) -C $(ATARI800_BUILD)/src -f $(CURDIR)/hybrid-link.mk atari800-hybrid \
		CSIM_OBJECTS="$(abspath $(HYBRID_OBJECTS))" HYBRID_BIN="$(abspath $(HYBRID_BIN))" \
		CSIM_LDLIBS="$(LIBSMB2_LIB) -lz"

atari800-configure: | $(HYBRID_BUILD_DIR)
	@if [ ! -x "$(ATARI800_BUILD)/configure" ]; then \
		cd "$(ATARI800_BUILD)" && ./autogen.sh; \
	fi
	configure_atari800() { \
		if [ -f "$(ATARI800_BUILD)/src/Makefile" ]; then \
			$(MAKE) -C "$(ATARI800_BUILD)/src" clean; \
		fi; \
		( cd "$(ATARI800_BUILD)" && \
			CC="$(ATARI800_CC)" \
			CFLAGS="$(ATARI800_CONFIG_CFLAGS)" \
			CXXFLAGS="$(ATARI800_CONFIG_CXXFLAGS)" \
			LDFLAGS="$(ATARI800_CONFIG_LDFLAGS)" \
			./configure $(ATARI800_CONFIGURE_ARGS) ); \
	}; \
	if [ ! -f "$(ATARI800_BUILD)/src/Makefile" ]; then \
		configure_atari800 && printf '%s\n' '$(ATARI800_CONFIG_SIGNATURE)' > "$(ATARI800_PROFILE_STAMP)"; \
	elif [ ! -f "$(ATARI800_PROFILE_STAMP)" ]; then \
		configure_atari800 || exit $$?; \
		printf '%s\n' '$(ATARI800_CONFIG_SIGNATURE)' > "$(ATARI800_PROFILE_STAMP)"; \
	elif [ "$$(cat "$(ATARI800_PROFILE_STAMP)")" != '$(ATARI800_CONFIG_SIGNATURE)' ]; then \
		configure_atari800 && printf '%s\n' '$(ATARI800_CONFIG_SIGNATURE)' > "$(ATARI800_PROFILE_STAMP)"; \
	fi

FORCE:

# pbirom.h is generated from pbirom.asm by main/Makefile, which tracks its
# dependencies, so ask that Makefile to bring it up to date on every build,
# before anything compiles (order-only; not in git, so a fresh checkout
# needs it too). Its path matches the compiler's .d files, and make re-reads
# its timestamp after the recipe, so only the objects that include it
# (mmu.cpp, pbi.cpp) rebuild, and only when it actually changed.
PBIROM_H := $(MAIN_DIR)/pbirom.h
$(PBIROM_H): FORCE
	$(MAKE) -C $(MAIN_DIR) pbirom.h

# gitVersion.h (not in git either): tools/updateGitH.sh rewrites it only
# when `git describe` changes, so the same order-only, always-run pattern
# rebuilds only what includes it, and only then.
GITVERSION_H := $(MAIN_DIR)/gitVersion.h
$(GITVERSION_H): FORCE
	../../tools/updateGitH.sh

$(OBJECTS) $(HYBRID_OBJECTS): | $(PBIROM_H) $(GITVERSION_H)

$(BUILD_DIR)/%.o: $(MAIN_DIR)/%.cpp | $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/csim_stubs.o $(BUILD_DIR)/csim_atari800.o: $(BUILD_DIR)/%.o: %.cpp | $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/sidecar.o $(BUILD_DIR)/sidecar_file_server.o: $(BUILD_DIR)/%.o: $(SIDECAR_LINK_DIR)/%.cpp | $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

# The real link code, unchanged, over csim's emulated I2S/GDMA (csim_i2s.cpp):
# C compiled as C++ against csim's stub headers.
$(BUILD_DIR)/i2slink.o: $(I2SLINK_DIR)/src/i2slink.c | $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -x c++ -include csim_c_prelude.h -c $< -o $@

$(BUILD_DIR)/sidecarApp.o $(BUILD_DIR)/sidecarWeb.o: $(BUILD_DIR)/%.o: $(SIDECAR_APP_DIR)/%.cpp | $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/diskFlash.o $(BUILD_DIR)/gzipImage.o $(BUILD_DIR)/diskImageSmb.o $(BUILD_DIR)/sio.o: $(BUILD_DIR)/%.o: $(DISK_IMAGE_DIR)/%.cpp | $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/csim_atari_reset.o $(BUILD_DIR)/csim_sidecar.o $(BUILD_DIR)/csim_sidecar_net.o $(BUILD_DIR)/csim_httpd.o $(BUILD_DIR)/csim_coroutine.o $(BUILD_DIR)/csim_i2s.o: $(BUILD_DIR)/%.o: %.cpp | $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(LIBSMB2_LIB):
	@test -f "$(LIBSMB2_DIR)/CMakeLists.txt" || { \
		echo "libsmb2 submodule missing; run git submodule update --init components/libsmb2/libsmb2" >&2; \
		exit 1; \
	}
	@# A cache from before the submodule moved (csim/libsmb2) names the old
	@# source directory, which cmake refuses: start that build over.
	@if [ -f "$(LIBSMB2_BUILD_DIR)/CMakeCache.txt" ] && ! grep -qx "CMAKE_HOME_DIRECTORY:INTERNAL=$(abspath $(LIBSMB2_DIR))" "$(LIBSMB2_BUILD_DIR)/CMakeCache.txt"; then \
		echo "libsmb2: build cache is for another source directory; rebuilding"; rm -rf "$(LIBSMB2_BUILD_DIR)"; \
	fi
	cmake -S "$(LIBSMB2_DIR)" -B "$(LIBSMB2_BUILD_DIR)" -DBUILD_SHARED_LIBS=ON
	cmake --build "$(LIBSMB2_BUILD_DIR)" --parallel

$(HYBRID_BUILD_DIR)/%.o: $(MAIN_DIR)/%.cpp | $(HYBRID_BUILD_DIR)
	$(CXX) $(HYBRID_CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(HYBRID_BUILD_DIR)/csim_stubs.o $(HYBRID_BUILD_DIR)/csim_atari800.o: $(HYBRID_BUILD_DIR)/%.o: %.cpp | $(HYBRID_BUILD_DIR)
	$(CXX) $(HYBRID_CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(HYBRID_BUILD_DIR)/sidecar.o $(HYBRID_BUILD_DIR)/sidecar_file_server.o: $(HYBRID_BUILD_DIR)/%.o: $(SIDECAR_LINK_DIR)/%.cpp | $(HYBRID_BUILD_DIR)
	$(CXX) $(HYBRID_CPPFLAGS) $(CXXFLAGS) -c $< -o $@

# The real link code, unchanged, over csim's emulated I2S/GDMA (csim_i2s.cpp):
# C compiled as C++ against csim's stub headers.
$(HYBRID_BUILD_DIR)/i2slink.o: $(I2SLINK_DIR)/src/i2slink.c | $(HYBRID_BUILD_DIR)
	$(CXX) $(HYBRID_CPPFLAGS) $(CXXFLAGS) -x c++ -include csim_c_prelude.h -c $< -o $@

$(HYBRID_BUILD_DIR)/sidecarApp.o $(HYBRID_BUILD_DIR)/sidecarWeb.o: $(HYBRID_BUILD_DIR)/%.o: $(SIDECAR_APP_DIR)/%.cpp | $(HYBRID_BUILD_DIR)
	$(CXX) $(HYBRID_CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(HYBRID_BUILD_DIR)/diskFlash.o $(HYBRID_BUILD_DIR)/gzipImage.o $(HYBRID_BUILD_DIR)/diskImageSmb.o $(HYBRID_BUILD_DIR)/sio.o: $(HYBRID_BUILD_DIR)/%.o: $(DISK_IMAGE_DIR)/%.cpp | $(HYBRID_BUILD_DIR)
	$(CXX) $(HYBRID_CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(HYBRID_BUILD_DIR)/csim_atari_reset.o $(HYBRID_BUILD_DIR)/csim_sidecar.o $(HYBRID_BUILD_DIR)/csim_sidecar_net.o $(HYBRID_BUILD_DIR)/csim_httpd.o $(HYBRID_BUILD_DIR)/csim_coroutine.o $(HYBRID_BUILD_DIR)/csim_i2s.o: $(HYBRID_BUILD_DIR)/%.o: %.cpp | $(HYBRID_BUILD_DIR)
	$(CXX) $(HYBRID_CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(OBJECTS) $(HYBRID_OBJECTS): $(LIBSMB2_LIB)

$(OBJECTS) $(HYBRID_OBJECTS): $(PROFILE_FLAGS_STAMP)

$(PROFILE_FLAGS_STAMP): FORCE | $(BUILD_DIR)
	@printf '%s\n' 'PROFILE=$(PROFILE);PGFLAGS=$(PGFLAGS);RUN_SEC=$(RUN_SEC);BUS_CYCLE=$(BUS_CYCLE);FAKE_SIO=$(FAKE_SIO);BOARD_VERSION=$(BOARD_VERSION);LIBSMB2=$(LIBSMB2_DIR);OPT=$(HYBRID_OPT);DEFINES=$(CSIM_DEFINES)' > $@.tmp
	@if ! cmp -s $@.tmp $@; then mv $@.tmp $@; else rm $@.tmp; fi

$(BUILD_DIR):
	mkdir -p $@

$(HYBRID_BUILD_DIR):
	mkdir -p $@

clean:
	rm -rf $(BUILD_DIR) $(HYBRID_BUILD_DIR)

-include $(HYBRID_DEPFILES)

-include $(DEPFILES)
