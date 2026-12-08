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
if(DEFINED BOARD_VERSION AND BOARD_VERSION STREQUAL "3" AND NOT DEFINED I2SLINK_FRAMES_PER_SECOND)
    idf_build_set_property(COMPILE_DEFINITIONS "I2SLINK_FRAMES_PER_SECOND=468750" APPEND)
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

