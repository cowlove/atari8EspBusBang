#pragma once

// The Sidecar app proper: its SidecarService (the SIO/CIO handlers) and one
// iteration of its outer loop. Hardware-independent, so the same code runs
// on the Sidecar ESP32 (main.cpp's core-1 loop) and inside CSIM (the same
// loop on a coroutine of its own, csim/a800/csim_sidecar.cpp).

#include "i2slink.h"

// The Sidecar's link: it drives the clock. Pins of the bench Sidecar board
// (the i2sDmaSenderBench SLAVE); the host side is the follower.
extern const i2slink_config_t sidecarLinkConfig;

// Start the link and the service. Call once.
void sidecarAppBegin();

// One pass of the outer loop: service at most one command, plus the
// Sidecar's other periodic work. Never blocks.
void sidecarAppPoll();

// The service loop's watchdog (2026-12-15): the task watchdog on the
// service task, fed once a second from sidecarAppPoll(); 120 s without a
// pass panics the Sidecar (its core in its coredump partition, a reboot,
// main reset with it). Call from app_main() (core 0: the watchdog's
// interrupt there) with the service task. csim: none.
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
void sidecarWatchdogBegin(TaskHandle_t serviceTask);

// The Sidecar's link end (stats, csim's end-of-run report).
i2slink_t *sidecarAppLink();
// The response-time histogram (SidecarPeer::responseTimes()), printed: csim's end-of-run report.
void sidecarAppReportTiming();

// Run one console command line (fetch test, ping, ...): the USB console on
// the board, CSIM_SIDECAR_CMD in csim.
void sidecarAppCommand(const char *line);
// The console's line queue ("sleep", "batch <file>", "batch -abort"): every
// console line goes in here; consoleQueuePoll() runs them, from the app's loop.
void consoleQueuePush(const char *line);
void consoleQueuePoll();


// The web console (sidecarWeb.cpp's /console/...). Everything the Sidecar
// prints (main's proxied output included) is mirrored into a ring buffer,
// read by offset; web command lines are queued and run by the service loop
// as if typed on the USB console.
#include <cstddef>
#include <cstdint>
#include <string>
// Mirror stdout into the ring (the board: app_main(), first; csim: none,
// the ring stays empty).
void sidecarConsoleTeeBegin();
// The console's bytes from offset `since` (since the Sidecar started), up
// to max into out; returns how many. *next: the offset after them; *lost:
// bytes after `since` already overwritten (skipped).
size_t sidecarConsoleRead(uint64_t since, char *out, size_t max, uint64_t *next, uint64_t *lost);
uint64_t sidecarConsoleTotal();
// The previous boot's console, oldest first, kept across a reset that leaves
// DRAM as it was (a panic's, a watchdog's, esp_restart()'s; not a power-on
// or a brownout): its length, 0 if none (csim: always none).
size_t sidecarConsolePrev(const char **data);
// Queue one command line from the web; false (with why) if refused: too
// long, the queue full, or a USB-only command (recv/send).
bool sidecarConsoleQueue(const std::string &line, std::string *why);

// The latest screenshot from main (SidecarMainFlag::Screenshot: main's
// dumpScreenshot() text), and its sequence number (counts from 1); false
// if none has come yet. Any task.
#include <string>
bool sidecarScreenshotLatest(std::string *text, uint32_t *seq);

// Boot configurations (main/sysConfig.h bootConfigFiles): this app's
// directory of them (csim: under CSIM_WEB_ROOT), and the one chosen for
// main's boot (its name; false: none chosen, main boots its fallback).
// Any task.
std::string sidecarConfigDir();
bool sidecarBootConfigName(std::string *name);

// The QUICK PICK page's list (sidecarApp.cpp, "quickpick"): every
// cartridge and disk image on the Sidecar's storage (/sd, /spiffs; csim:
// under CSIM_WEB_ROOT), by name (the file's, its suffix off), A-Z, case
// ignored. kind: 'd' disk, 'c' cartridge; setSize: the disks a pick of it
// mounts (a "<stem>1" with its "<stem>2"...; else 1). Any task (file
// reads only: the web server's, as its file API).
#include <vector>
struct QuickPickItem {
    std::string name, path;
    char kind;
    int setSize;
};
std::vector<QuickPickItem> sidecarQuickPickList();
