# ascope: the analog scope firmware for a spare Gusman analyzer board
# (Pico 2). Build: tools/ascope/build.sh (PICO_SDK_PATH, default ~/opt/pico-sdk).
cmake_minimum_required(VERSION 3.13)
if(NOT DEFINED PICO_SDK_PATH)
    if(DEFINED ENV{PICO_SDK_PATH})
        set(PICO_SDK_PATH $ENV{PICO_SDK_PATH})
    else()
        set(PICO_SDK_PATH $ENV{HOME}/opt/pico-sdk)
    endif()
endif()
set(PICO_BOARD pico2)
# a24's Ubuntu packages picolibc, not newlib, for arm-none-eabi.
set(PICO_CLIB picolibc)
# pico-sdk's boot stage 2 links with --specs=nosys.specs (newlib's): give it
# one that pulls in picolibc's, found through -B.
# ...and this picolibc's sys/cdefs.h has no __printflike (the SDK's headers use it).
add_compile_options("-D__printflike(a,b)=__attribute__((__format__(__printf__,a,b)))")
set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -B${CMAKE_CURRENT_LIST_DIR}/specs")
include(${PICO_SDK_PATH}/pico_sdk_init.cmake)
project(ascope C CXX ASM)
pico_sdk_init()
add_executable(ascope main.c)
target_link_libraries(ascope pico_stdlib hardware_adc hardware_dma hardware_irq)
pico_enable_stdio_usb(ascope 1)
pico_enable_stdio_uart(ascope 0)
pico_add_extra_outputs(ascope)
