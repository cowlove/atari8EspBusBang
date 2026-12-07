# ascope_esp32: the analog scope firmware for a classic ESP32 (a D1 Mini
# ESP32 clone). Build and flash: tools/ascope_esp32/flash.sh <port>.
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(ascope_esp32)
