#pragma once
// The host app's LOG() plumbing with the Sidecar link (main/a8log.cpp;
// A8BB_LOG_VIA_SIDECAR). LOG() itself is components/a8log; the
// sending is SidecarHost::log()/logHot().
#include <stddef.h>
#include <stdint.h>

#include "sdkconfig.h"

#if defined(A8BB_LOG_VIA_SIDECAR) && A8BB_LOG_VIA_SIDECAR
// From SidecarHost::begin(), on core 0's task, once the Sidecar has
// answered its boot report: send LOG() text from here on if it can print
// it (SidecarCapability::SerialOut) and the route is wanted (csim:
// CSIM_LOG_ROUTE=sidecar|both).
void a8logSidecarStart(bool sidecarCanPrint);
// The link failed to take the text: back to the console, until a warm restart
// or the exit report. Hot-safe.
void a8logSidecarStop(const char *why);
// Frames unanswered (a stalled Sidecar, e.g. its service loop in a slow SMB
// read): the route off, lines held in SidecarHost, a frame tried each second
// (SidecarHost::logRetry()); answered: a8logSidecarResume(), the held lines
// sent. Lines meanwhile go to this board's console too. Both hot-safe.
void a8logSidecarHold(const char *why);
void a8logSidecarResume();
bool a8logSidecarHeld();
// The exit report (cold): open a route that a8logSidecarStop() closed, or the
// report and DONE never reach the Sidecar, which then takes a finished main
// for a silent one (-12; 2026-12-14). Still unanswered: it closes again.
void a8logSidecarReopen();
bool a8logSidecarRoute();

// Send a partial line still in SidecarHost's line buffer (the end of a run).
void a8logFlush();
// End of run: the route's counters, if it was ever used. Cold.
void a8logReport();
#else
static inline void a8logSidecarReopen() {}
static inline void a8logFlush() {}
static inline void a8logReport() {}
#endif
