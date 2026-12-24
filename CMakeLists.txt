# The following lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.5)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Main TX-frame-auto-syncs only with MAIN_TX_SYNC (experimental: it shifts its
# TX so the Sidecar's RX lock is aligned, phase and lane only, no slot tuning;
# measured 2026-12-10, docs/LINK_TIMING.md: ~2% slower than without, now the
# Sidecar's unaligned decode is cheap);
# by default the Sidecar alone syncs and main only reports its lock, and that
# code stays out of main's IRAM (components/i2slink/src/i2slink.c).
option(MAIN_TX_SYNC "Main shifts its link TX so the Sidecar decodes aligned (experimental)" OFF)
if(MAIN_TX_SYNC)
    idf_build_set_property(COMPILE_DEFINITIONS "A8BB_MAIN_TX_SYNC=1" APPEND)
    idf_build_set_property(COMPILE_DEFINITIONS "I2SLINK_SLOT_TUNE_CODE=0" APPEND)
else()
    idf_build_set_property(COMPILE_DEFINITIONS "I2SLINK_TX_AUTO_SYNC_CODE=0" APPEND)
endif()
# SMB disk images follow main's Kconfig A8BB_WIFI (components/disk_image/
# smbNetwork.h): without WiFi, libsmb2 and lwIP drop out of the link. The
# Sidecar app always has them.
idf_build_set_property(COMPILE_DEFINITIONS "DISK_IMAGE_SMB_KCONFIG=1" APPEND)
# The link's wire rate and RX edges (components/i2slink/include/i2slink.h),
# for sweeps: the rate both ends must agree on; I2SLINK_RX_BCLK_INVERT is
# both ends' default edge, MAIN_RX_BCLK_INVERT / SIDECAR_RX_BCLK_INVERT
# (0 rising, 1 falling) one end's (main/sidecarHost.cpp,
# sidecar/main/sidecarApp.cpp). boot.sh passes these on to the Sidecar's
# build too (boot_sidecar.sh, boot_net.sh), and tools/clear_build_defines.sh
# clears them (this list) when not given.
# Board version 3 (PCBWay's bare-module XL boards, main/pinDefs.h) has its own
# link defaults: 468,750 frames/s (15 MHz BCLK), rising edge at both ends:
# clean on its direct traces (link sweep, 2026-12-08), where the DevKitC
# carrier's wiring wasn't. An explicit -DI2SLINK_FRAMES_PER_SECOND wins.
# boot_sidecar.sh / boot_net.sh pass BOARD_VERSION to the Sidecar's build,
# so both ends agree.
# -DLINK_FAST=1 (board version 3 only, a compile-time option, not the
# default): 1,250,000 frames/s (40 MHz BCLK), rising edge at both ends, the
# slaves' sampling clock at 3 x BCLK (i2slink's I2SLINK_SLAVE_CLOCK_FPS
# default above 468,750): clean on .9 for ~6 h, dies at -16 to +97 C
# (2026-12-08), but one board pair; a real workload's gain is unmeasured.
# Both ends must agree (boot_sidecar.sh / boot_net.sh pass it on), and a
# change of rate strands main behind the Sidecar: one boot.sh -sc --bringup.
option(LINK_FAST "Board version 3: the link at 1,250,000 frames/s, rising edge (experimental)" OFF)
if(DEFINED BOARD_VERSION AND BOARD_VERSION STREQUAL "3" AND NOT DEFINED I2SLINK_FRAMES_PER_SECOND)
    if(LINK_FAST)
        idf_build_set_property(COMPILE_DEFINITIONS "I2SLINK_FRAMES_PER_SECOND=1250000" APPEND)
        if(NOT DEFINED I2SLINK_RX_BCLK_INVERT)
            idf_build_set_property(COMPILE_DEFINITIONS "I2SLINK_RX_BCLK_INVERT=0" APPEND)
        endif()
    else()
        idf_build_set_property(COMPILE_DEFINITIONS "I2SLINK_FRAMES_PER_SECOND=468750" APPEND)
    endif()
elseif(LINK_FAST)
    message(FATAL_ERROR "LINK_FAST is for board version 3 (-DBOARD_VERSION=3) without an explicit I2SLINK_FRAMES_PER_SECOND")
endif()
foreach(link_define_name I2SLINK_FRAMES_PER_SECOND I2SLINK_SLAVE_CLOCK_FPS I2SLINK_RX_BCLK_INVERT MAIN_RX_BCLK_INVERT SIDECAR_RX_BCLK_INVERT)
    if(DEFINED ${link_define_name})
        idf_build_set_property(COMPILE_DEFINITIONS "${link_define_name}=${${link_define_name}}" APPEND)
    endif()
endforeach()
# The Sidecar: CMake options, not Kconfig, so a branch's sdkconfig needn't
# differ by whether its boards have one. boot.sh -sc passes -DSIDECAR=ON;
# tools/clear_build_defines.sh turns these off for any run that doesn't pass
# them. Global definitions, always 0 or 1: components/a8log's header reads
# A8BB_LOG_VIA_SIDECAR too.
option(SIDECAR "Main uses the Sidecar coprocessor over the i2slink (A8BB_SIDECAR); turns off the status LED" OFF)
option(SIDECAR_LOOPBACK "Test mode, implies SIDECAR: the link receives its own transmissions; runs on a bare board, LOG() stays local" OFF)
option(SIDECAR_LOG_ONLY "With SIDECAR: LOG() lines go only to the Sidecar's console, not also main's (A8BB_LOG_CONSOLE_TOO 0)" OFF)
set(a8bb_sidecar 0)
set(a8bb_loopback 0)
set(a8bb_log_via_sidecar 0)
set(a8bb_log_console_too 1)
if(SIDECAR OR SIDECAR_LOOPBACK)
    set(a8bb_sidecar 1)
endif()
if(SIDECAR_LOOPBACK)
    set(a8bb_loopback 1)
elseif(a8bb_sidecar)
    set(a8bb_log_via_sidecar 1)
    if(SIDECAR_LOG_ONLY)
        set(a8bb_log_console_too 0)
    endif()
endif()
idf_build_set_property(COMPILE_DEFINITIONS "A8BB_SIDECAR=${a8bb_sidecar}" APPEND)
idf_build_set_property(COMPILE_DEFINITIONS "A8BB_SIDECAR_LOOPBACK=${a8bb_loopback}" APPEND)
idf_build_set_property(COMPILE_DEFINITIONS "A8BB_LOG_VIA_SIDECAR=${a8bb_log_via_sidecar}" APPEND)
idf_build_set_property(COMPILE_DEFINITIONS "A8BB_LOG_CONSOLE_TOO=${a8bb_log_console_too}" APPEND)
# LOG() lines in the first 10 s of uptime get a "[%05u] " ms prefix
# (components/a8log/include/a8log.h): for timing the boot. Main only: the
# Sidecar app and csim leave it undefined.
idf_build_set_property(COMPILE_DEFINITIONS "A8LOG_BOOT_STAMP_MS=10000" APPEND)
# Core 1's bus loop last in IRAM, unpadded (main/core1_last.ld). A build
# link option, not target_linker_script(): ld resolves the script's
# INSERT AFTER .iram0.text only when the script comes before sections.ld,
# and build link options precede IDF's -T list.
idf_build_set_property(LINK_OPTIONS "-T${CMAKE_CURRENT_LIST_DIR}/main/core1_last.ld" APPEND)
# -DCORE1_LOOP_ALIGN=<n> -DCORE1_LOOP_OFS=<bytes> (an experiment, 2026-12-23):
# the loop starts at ALIGN(n) + ofs, padding before it, so its position
# moves and nothing else does (.1's x.bat failures came with the loop at
# $20 mod 64, none at $0C/$38). Unset: ALIGN(4), as always.
if(DEFINED CORE1_LOOP_ALIGN)
    idf_build_set_property(LINK_OPTIONS "-Wl,--defsym=core1_loop_align=${CORE1_LOOP_ALIGN}" APPEND)
endif()
if(DEFINED CORE1_LOOP_OFS)
    idf_build_set_property(LINK_OPTIONS "-Wl,--defsym=core1_loop_ofs=${CORE1_LOOP_OFS}" APPEND)
endif()
project(atari8EspBusBang)
set_property(TARGET ${CMAKE_PROJECT_NAME}.elf APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/main/core1_last.ld")

# With explicit Core0 hotspot placement, the link's polling loops go in the
# core0_hotspots section, which main/link.lf maps (components/i2slink/src/i2slink_hot.h).
if(CONFIG_A8BB_CORE0_HOTSPOTS_EXPLICIT_PLACEMENT)
    idf_component_get_property(i2slink_lib i2slink COMPONENT_LIB)
    target_compile_definitions(${i2slink_lib} PRIVATE I2SLINK_HOT_SECTION=".text.core0_hotspots")
endif()

find_package(PythonInterp REQUIRED)
add_custom_command(
    TARGET ${PROJECT_NAME}.elf
    POST_BUILD
    COMMAND ${PYTHON_EXECUTABLE} "${CMAKE_CURRENT_LIST_DIR}/tools/verify_iram_hotspots.py"
        --nm "${CMAKE_NM}"
        --elf "$<TARGET_FILE:${PROJECT_NAME}.elf>"
    COMMENT "Verifying Core0/Core1 IRAM hotspot separation"
    VERBATIM
)
# Core 1's hot data must not share an SRAM bank with IRAM code or core 0's
# interrupt stack (main/mmu.h): a layout shift that put it there broke .5.
add_custom_command(
    TARGET ${PROJECT_NAME}.elf
    POST_BUILD
    COMMAND ${PYTHON_EXECUTABLE} "${CMAKE_CURRENT_LIST_DIR}/tools/verify_core1_hot_data.py"
        --nm "${CMAKE_NM}"
        --elf "$<TARGET_FILE:${PROJECT_NAME}.elf>"
    COMMENT "Verifying core 1 hot data stays out of IRAM code's SRAM banks"
    VERBATIM
)
add_custom_command(
    TARGET ${PROJECT_NAME}.elf
    POST_BUILD
    COMMAND ${PYTHON_EXECUTABLE} "${CMAKE_CURRENT_LIST_DIR}/tools/verify_core0_hot_calls.py"
        --nm "${CMAKE_NM}"
        --objdump "${CMAKE_OBJDUMP}"
        --elf "$<TARGET_FILE:${PROJECT_NAME}.elf>"
        --map "${CMAKE_BINARY_DIR}/${PROJECT_NAME}.map"
    COMMENT "Verifying the Sidecar call chain stays in vetted IRAM code with no peripheral access"
    VERBATIM
)
# LOG()'s Sidecar route (main/a8log.cpp): LOGHOT() and its synchronous
# send run with core 1 hot. LOGHOT()'s formatter
# (nanoprintf, a8logFmt.cpp) writes through its own putc callbacks: a
# closed object. Skipped without A8BB_LOG_VIA_SIDECAR (its roots aren't linked).
add_custom_command(
    TARGET ${PROJECT_NAME}.elf
    POST_BUILD
    COMMAND ${PYTHON_EXECUTABLE} "${CMAKE_CURRENT_LIST_DIR}/tools/verify_core0_hot_calls.py"
        --nm "${CMAKE_NM}"
        --objdump "${CMAKE_OBJDUMP}"
        --elf "$<TARGET_FILE:${PROJECT_NAME}.elf>"
        --map "${CMAKE_BINARY_DIR}/${PROJECT_NAME}.map"
        --root a8log_hot --root SidecarHost::logFlush
        --allow-archive libmain.a --allow-archive libsidecar_link.a --allow-archive libi2slink.a
        --closed-object a8logFmt.cpp.obj
        --check-data --what "LOGHOT()"
    COMMENT "Verifying LOGHOT() is hot-safe"
    VERBATIM
)
# The PBI request's hot part (main/pbi.cpp's handlePbiRequestHot(), before
# handlePbiRequestCold() detaches the bus): the Sidecar's PBI commands and SIO
# (mapped-buffer SIO through mmuMappedRun()), the idle disk swap, and the
# Sidecar sampler and system flags. main's code is walked too, so a header
# inline GCC emits out of line in flash is caught. Skipped without the
# Sidecar (sidecarHost's roots aren't linked).
add_custom_command(
    TARGET ${PROJECT_NAME}.elf
    POST_BUILD
    COMMAND ${PYTHON_EXECUTABLE} "${CMAKE_CURRENT_LIST_DIR}/tools/verify_core0_hot_calls.py"
        --nm "${CMAKE_NM}"
        --objdump "${CMAKE_OBJDUMP}"
        --elf "$<TARGET_FILE:${PROJECT_NAME}.elf>"
        --map "${CMAKE_BINARY_DIR}/${PROJECT_NAME}.map"
        --root SidecarHost::checkPbiRequestHook --root SidecarHost::handlePbiRequest
        --root SidecarHost::rotateDrives --root rotateDrives
        --root sidecarSampling --root sidecarSystemFlags --root i2slink_hint
        --allow-archive libmain.a --allow-archive libsidecar_link.a --allow-archive libi2slink.a
        --closed-object a8logFmt.cpp.obj
        --check-data --what "the PBI request's Sidecar path"
    COMMENT "Verifying the PBI request's Sidecar path is hot-safe"
    VERBATIM
)
# core0Loop() and everything it reaches: core 0's whole hot regime, from
# the sled's flood going live (sledRun(), RTC fast memory) to the loop's
# exit. Two cold calls are declared: handlePbiRequestCold() and yield()'s
# vTaskDelay(), both on the detached side of ScopedInterruptEnable
# (main/pbi.cpp), and core1Stalled() (core 1 off the bus). Exits go
# through core0_exitHot() (IRAM), never the flash core0_exit().
# FAKE_SIO on the FAKE_CLOCK bench: its bank ops reprogram the fake bus's
# pins from core 0 with core 1 hot, by design (no 6502 to crash; main/
# fakeSio.cpp); only its BENCH_PINS functions are excused, nothing else.
set(FAKE_SIO_BENCH_PINS_OK "")
# HOT_CACHE_TRAP (main/hotCacheTrap.h, a diagnostic): the cache suspend and
# resume at the hot/cold transitions (the detach, core1Stalled()), and around
# the PSRAM bank swap-in's copies (ExtBankPool::getBank(), the 6502 halted).
if(HOT_CACHE_TRAP)
    foreach(caller core0Loop handlePbiRequestHot ExtBankPool::getBank)
        foreach(f hotCacheSuspend hotCacheResume)
            list(APPEND FAKE_SIO_BENCH_PINS_OK --cold-call "${caller}>${f}")
        endforeach()
    endforeach()
endif()
if(FAKE_CLOCK AND FAKE_SIO)
    foreach(f ioMux outSel holdRwHigh readDataLines probeDataLines)
        list(APPEND FAKE_SIO_BENCH_PINS_OK --peripheral-ok ${f})
    endforeach()
endif()
add_custom_command(
    TARGET ${PROJECT_NAME}.elf
    POST_BUILD
    COMMAND ${PYTHON_EXECUTABLE} "${CMAKE_CURRENT_LIST_DIR}/tools/verify_core0_hot_calls.py"
        --nm "${CMAKE_NM}"
        --objdump "${CMAKE_OBJDUMP}"
        --elf "$<TARGET_FILE:${PROJECT_NAME}.elf>"
        --map "${CMAKE_BINARY_DIR}/${PROJECT_NAME}.map"
        --root core0Loop
        --allow-archive libmain.a --allow-archive libsidecar_link.a --allow-archive libi2slink.a
        --closed-object a8logFmt.cpp.obj
        --cold-call "handlePbiRequestHot>handlePbiRequestCold"
        --cold-call "handlePbiRequestHot>vTaskDelay"
        --cold-call "core0Loop>core1Stalled"
        --cold-call "handlePbiRequestHot>coldCore1Stall"
        --cold-call "handlePbiRequestHot>coldCore1Release"
        --cold-call "core1FreezeForExit>core1RunStallForExit"
        --cold-call "core1FreezeForExit>core1SamplePinsForExit"
        --cold-call "core1FreezeForExit>laTriggerForExit"
        ${FAKE_SIO_BENCH_PINS_OK}
        --check-data --what "core0Loop()"
    COMMENT "Verifying core0Loop() (core 0's hot regime) is hot-safe"
    VERBATIM
)
# The system monitor runs hot (main/sysMonitor.h): no flash code or data, no
# PSRAM, no peripherals. Skipped when CONFIG_A8BB_SYSMONITOR is off.
add_custom_command(
    TARGET ${PROJECT_NAME}.elf
    POST_BUILD
    COMMAND ${PYTHON_EXECUTABLE} "${CMAKE_CURRENT_LIST_DIR}/tools/verify_core0_hot_calls.py"
        --nm "${CMAKE_NM}"
        --objdump "${CMAKE_OBJDUMP}"
        --elf "$<TARGET_FILE:${PROJECT_NAME}.elf>"
        --map "${CMAKE_BINARY_DIR}/${PROJECT_NAME}.map"
        --root SysMonitor::pbi --allow-archive libmain.a
        --closed-object sysMonitor.cpp.obj --check-data --what "the system monitor"
    COMMENT "Verifying the system monitor is hot-safe"
    VERBATIM
)
# -DADDR_RESAMPLE=1 (main/mmu.h's addrCheck) adds a test to the read tail.
set(CORE1_COUNT_EXTRA "")
if(ADDR_RESAMPLE)
    set(CORE1_COUNT_EXTRA --addr-resample)
endif()
add_custom_command(
    TARGET ${PROJECT_NAME}.elf
    POST_BUILD
    COMMAND ${PYTHON_EXECUTABLE} "${CMAKE_CURRENT_LIST_DIR}/tools/core1_cycle_count.py"
        --nm "${CMAKE_NM}"
        --objdump "${CMAKE_OBJDUMP}"
        --elf "$<TARGET_FILE:${PROJECT_NAME}.elf>"
        --refresh-bit "${CONFIG_A8BB_REFRESH_GPIO}"
        ${CORE1_COUNT_EXTRA}
        --strict
    COMMENT "Core 1 static cycle counts per sample point (P1-P6); no l32r before P1"
    VERBATIM
)

#idf_build_set_property(COMPILE_OPTIONS "-mabi=call0" APPEND)
idf_build_set_property(COMPILE_OPTIONS "-mno-serialize-volatile" APPEND)
