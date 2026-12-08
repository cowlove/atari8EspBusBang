# The Sidecar app: firmware for the optional second ESP32 (see
# ../components/sidecar_link/sidecar.h). A separate IDF project in the same
# repo; it shares the sidecar_link and disk_image components with the host app, and
# builds with the same ESP-IDF as the host (tools/export_build_env.sh).
#
#   . tools/export_build_env.sh
#   idf.py -C sidecar build flash monitor
cmake_minimum_required(VERSION 3.16)

set(EXTRA_COMPONENT_DIRS
    "${CMAKE_CURRENT_LIST_DIR}/../components/a8log"          # LOG()
    "${CMAKE_CURRENT_LIST_DIR}/../components/sidecar_link"
    "${CMAKE_CURRENT_LIST_DIR}/../components/i2slink"
    "${CMAKE_CURRENT_LIST_DIR}/../components/disk_image"
    "${CMAKE_CURRENT_LIST_DIR}/../components/bus_profiler"   # sidecarSampler.cpp
    "${CMAKE_CURRENT_LIST_DIR}/../components/libsmb2")   # disk_image: smb: diskSpecs

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# The link's wire rate and RX edges: as main's (../CMakeLists.txt), which
# boot.sh passes on here (and clears from this cache when not given).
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
project(sidecar)

# libsmb2 (components/libsmb2, a wrapper around its libsmb2/ submodule) warns about these in its
# own sources. The host app builds with CONFIG_COMPILER_DISABLE_DEFAULT_ERRORS,
# so they were never fatal there; keep them non-fatal here without relaxing
# the rest of the Sidecar build.
idf_component_get_property(libsmb2_lib libsmb2 COMPONENT_LIB)
target_compile_options(${libsmb2_lib} PRIVATE
    -Wno-error=implicit-fallthrough
    -Wno-error=type-limits)

