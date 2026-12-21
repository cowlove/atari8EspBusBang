#pragma once
#include <inttypes.h>
#include "esp_attr.h"
#include "core0_hotspots.h"

struct __attribute__((packed)) PbiIocb {
    uint8_t req;
    uint8_t cmd;
    uint8_t a;
    uint8_t x;

    uint8_t y;
    uint8_t carry;
    uint8_t result;
    uint8_t psp;

    uint16_t copybuf;
    uint16_t copylen;

    uint8_t kbcode;
    uint8_t nmien;      // main sets it: the program's NMIEN, which the driver restores on return
    uint8_t stackprog;
    uint8_t consol;
};

int handlePbiRequestCold(PbiIocb *pbiRequest);   // flash: the bus detached
extern int haltLineDetected;            // -1 untested, 0 no, 1 yes
#ifdef ATARI800_SIM
extern "C" CORE0_HOTSPOTS_ATTR void handlePbiRequestHot(PbiIocb *pbiRequest);
#else
CORE0_HOTSPOTS_ATTR void handlePbiRequestHot(PbiIocb *pbiRequest);
#endif

struct MmuState;   // mmu.h
uint8_t *mappedElseCopyIn(PbiIocb *pbiRequest, uint16_t addr, uint16_t len); 
// Scatter/gather between an SIO request's 6502 buffer [addr, addr + len)
// and ESP memory, for a buffer the board maps in pieces (base RAM pieces,
// 4 KB ext bank chunks) or only partly: the mapped runs from addr are
// copied directly; from the first page the board doesn't map, the rest goes
// through COPYBUF (pbiROM[0x400]) in one copy-in or copy-out, which the PBI
// ROM's copy buffer always holds (len <= REQ_MAX_COPYLEN). ms: the mapping
// to use (mmuStateSaved with the bus detached, mmuState while attached).
// allCopied: the whole buffer through COPYBUF (csim's coverage of that path).
//   mappedElseCopyIn(..., run): the piece at addr: COPYBUF if a copy-in
//     already holds [addr, addr + len), else the mapped run (*run bytes),
//     else nullptr with RES_FLAG_NEED_COPYIN set for [addr, addr + len).
//   pbiGather(): the buffer into dst; false (RES_FLAG_NEED_COPYIN set) if a
//     copy-in must come first: return that, and the re-issued request,
//     REQ_FLAG_COPYIN set, gathers it all.
//   pbiScatter(): src into the buffer; RES_FLAG_COPYOUT (copybuf/copylen
//     naming the rest, its data in COPYBUF) if part of it isn't mapped,
//     else RES_FLAG_COMPLETE.
IRAM_ATTR uint8_t *mappedElseCopyIn(MmuState &ms, PbiIocb *pbiRequest, uint16_t addr, uint16_t len,
                                    uint16_t *run, bool allCopied);
IRAM_ATTR bool pbiGather(MmuState &ms, PbiIocb *pbiRequest, uint16_t addr, uint16_t len, uint8_t *dst,
                         bool allCopied);
IRAM_ATTR int pbiScatter(MmuState &ms, PbiIocb *pbiRequest, uint16_t addr, uint16_t len, const uint8_t *src,
                         bool allCopied);
// SIO_RING (2026-12-21): every disk sector write, the Sidecar's (hot,
// SidecarHost::handleSio()) and main's own (cold, handlePbiRequestCold()),
// in a ring of the last kSioRing (reads only counted: a compare's reads
// would push the copy out): unit, command, sector, the 6502's buffer
// and length, PORTB, the length of the buffer's first mapped run, whether
// it went through COPYBUF, and a Fletcher-16 of the data as it left main
// at a write. At a failure exit the ring is listed
// (sioRingReport()), so the sectors of the copy that went wrong can be held
// against the disk image the Sidecar saves (tools/sio_ring_check.py): sums
// that match the image put the damage before main (the 6502's buffer, or
// main's gather), sums that don't put it after (the link, the Sidecar). A
// transfer the board doesn't map whole (split, unmapped or copied) is also
// logged as it comes (SIO_SPLIT:, the first kSioSplitLogs a run). From .1's
// D2:A (2026-12-20): one sector's bytes 3-124 were the file's data from 45
// bytes on, found four copies later.
enum : uint8_t { kSioWrite = 0x01, kSioSplit = 0x02, kSioUnmapped = 0x04, kSioCopied = 0x08 };
void sioNote(MmuState &ms, uint8_t unit, uint8_t cmd, uint16_t sector, uint16_t addr, uint16_t len,
                       bool write, bool copied, const uint8_t *data);
void sioRingReport(bool full);

void dumpScreenToSerial(char tag, uint8_t *mem = NULL);
