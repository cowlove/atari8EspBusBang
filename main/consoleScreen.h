#pragma once

#include <cstdint>

// The Atari's console stream: the screen's new text, worked out from screen
// memory (scrolls, the cursor: screenScrape.h) at each PBI interrupt with
// the 6502 parked in the driver, hot. One producer for every user:
//
// - With the Sidecar: sent over the link's Console stream
//   (SidecarChannel::Console), always open. The Sidecar logs it as ATARI:
//   lines (LOG_SCREEN) and passes it to its telnet client; the client's
//   keys come back on the same stream and are typed here.
// - Without one (standalone, or the Sidecar absent): kept in a small ring
//   and logged as ATARI: lines at the next cold call (LOG_SCREEN only); a
//   full ring drops the text and the next update redraws the screen.
//
// The stream's form is AtariConsoleLog's (components/a8log/include/
// atari_console_log.h): text, "\r\n" row ends, ANSI inverse, '\f' before a
// full redraw.

// Allocate the buffers and attach the stream. After sidecarHost.begin().
void consoleScreenBegin();

// Hot (IRAM, memory and the link only): the client's keys, the screen's new
// text, the stream's sends. From the PBI interrupt done hot
// (handlePbiRequestHot()): the 6502 waits in the driver.
void consoleScreenHot();

// Cold: the standalone ring's text into the log as ATARI: lines (LOG;
// consoleLog.cpp). From the cold PBI handler (handleSerialIO()).
void consoleScreenCold();
// Cold: take up to max bytes of the standalone ring (none with the stream).
uint32_t consoleScreenLocalRead(uint8_t *out, uint32_t max);
// Cold: the exit report's line (counts, the longest update).
void consoleScreenReport();
