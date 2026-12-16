// Why the Sidecar last started, and its own stored core dump: for a host
// that sees the Sidecar only over the network (tools/boot_net.sh), where its
// panic's Backtrace never reaches a console. Board only (not csim).
//
// At boot (app_main(), once the console ring is up) the Sidecar prints
//   SIDECAR_RESET reason=<NAME> crash=<0|1> core=<bytes[,bad][,stale]|none>
//                 prevlog=<bytes> acked=<0|1> [panic="<the core's reason>"]
// reason: esp_reset_reason()'s, by name (PANIC, TASK_WDT, SW, POWERON...).
// crash=1: a panic, a watchdog, a brownout, a power glitch or a CPU lockup.
// core: the coredump partition's image; stale when this start's reset
// writes no core (all but PANIC, INT_WDT, TASK_WDT): an older crash's. prevlog: the previous boot's console
// kept (GET /console/prev). The same line, with acked, is GET /debug/reset;
// POST /debug/reset/ack[?erase=1] marks the crash handled for this boot
// (acked=1: the host doesn't report it twice) and erases the core.
#pragma once
#include <string>

void resetInfoBegin();
std::string resetInfoLine();
// Marks this start's crash handled; with erase, erases the stored core.
// False if the erase failed.
bool resetInfoAck(bool erase);
