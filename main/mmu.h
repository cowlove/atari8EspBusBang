#pragma once
//#pragma GCC optimize("O1")

#include "esp_attr.h"
#include <inttypes.h>
#include "pinDefs.h"
#include "util.h"
#include "asmDefs.h"   // PDEVNUM
#include "bmon.h"      // BmonEntry, bmonArraySz (Core1Hot, below)

#ifndef DRAM_ATTR
#error only to pacify up vscode, DRAM_ATTR is required  
#define DRAM_ATTR
#endif

#define l1BlockBits 2
#define pageBits 8
#define nrPages (1 << pageBits)
#define pageSize  (64 * 1024 / nrPages)
static constexpr DRAM_ATTR uint16_t pageOffsetMask = pageSize - 1;
static constexpr DRAM_ATTR uint16_t pageMask = ~pageOffsetMask;
static constexpr DRAM_ATTR int pageShift = 16 - pageBits;
#define pageNr(x) ((x) >> pageShift)
static constexpr DRAM_ATTR int PAGESEL_RD = (1 << (pageBits - l1BlockBits));
static constexpr DRAM_ATTR int PAGESEL_WR = 0;
static constexpr DRAM_ATTR int PAGESEL_VID = (1 << (pageBits - l1BlockBits + 1));
static constexpr DRAM_ATTR int PAGESEL_CPU = 0;

//#define USE_PAGESEL_VID
#ifdef USE_PAGESEL_VID
static constexpr DRAM_ATTR int PAGESEL_EXTRA_BITS = 2;
static constexpr DRAM_ATTR uint32_t PAGESEL_VARIANT_SET[] = {PAGESEL_CPU, PAGESEL_VID};
#else
static constexpr DRAM_ATTR int PAGESEL_EXTRA_BITS = 1;
static constexpr DRAM_ATTR uint32_t PAGESEL_EXTRA_VARIATIONS[] = {PAGESEL_CPU};
#endif

#define BUSCTL_VOLATILE volatile
#define RAM_VOLATILE //volatile

// Core 1 hot data's definitions (below): zero-initialized statics in
// .core1_hot, which main/core1_last.ld places after .bss at the start of a
// 32 KB SRAM bank (the gap before it goes to the heap: mmuHotDataGapToHeap()).
// Not .bss, so mmu.cpp zeroes it before any other static constructor runs.
#if defined(ESP_PLATFORM) && !defined(CSIM)
#define CORE1_HOT_BSS __attribute__((section(".core1_hot")))
#else
#define CORE1_HOT_BSS
#endif
// The DRAM between .bss and core 1's hot data (the bank alignment) to the
// heap; from setup(), first thing. Returns the bytes added.
size_t mmuHotDataGapToHeap();

extern int baseMemSz;

//extern BUSCTL_VOLATILE DRAM_ATTR uint32_t pinDriveMask;  // = 0;
//extern BUSCTL_VOLATILE DRAM_ATTR uint32_t pinEnableMask;
//extern DRAM_ATTR int busWriteDisable;     // = 0;
// pinReleaseMask lives in MmuState (mmuState.pinReleaseMask).

struct L1Block;
struct MmuState;

void mmuInit(); 
void mmuOnChange(bool force = false);
bool mmuSwapAhead();   // mmuOnChange() would swap a bank in from PSRAM (mmu.cpp)
void mmuMapPbiRom(bool pbiEn, bool osEn);
void mmuRemapBaseRam(uint16_t start, uint16_t end);
void mmuUnmapRange(uint16_t start, uint16_t end);
void mmuMapRangeRO(uint16_t start, uint16_t end, uint8_t *mem); 
void mmuMapRangeRWIsolated(uint16_t start, uint16_t end, uint8_t *mem); 
void mmuMapRangeRW(uint16_t start, uint16_t end, uint8_t *mem);
uint8_t *mmuAllocAddBaseRam(uint16_t start, uint16_t end);
void mmuFreeUnmapBaseRam(uint16_t start, uint16_t end);   // only pages mmuAllocAddBaseRam() allocated
void mmuBuildBankBlocks(MmuState &ms);   // from extMem.premap; frees the previous build's blocks
void mmuSetPortbHalt(bool on);           // halt on PORTB writes ($C000 blocks)
void mmuForEachL1Block(void (*fn)(L1Block *block, void *ctx), void *ctx);
void mmuAddBaseRam(uint16_t start, uint16_t end, uint8_t *mem);
uint8_t *mmuCheckRangeMapped(MmuState &ms, uint16_t addr, uint16_t len);   // whole range mapped, contiguous
uint8_t *mmuMappedRun(MmuState &ms, uint16_t addr, uint16_t len, uint16_t *run);   // the contiguous mapped run at addr
void mmuMapL1BlockRO(uint16_t addr, L1Block *block);
void mmuRemapL1BlockBaseRam(uint16_t addr);
void mmuDebugPrint();


//extern RAM_VOLATILE uint8_t *pages[nrPages * (1 << PAGESEL_EXTRA_BITS)];
//extern uint32_t pageEnable[nrPages * (1 << PAGESEL_EXTRA_BITS)];
extern RAM_VOLATILE uint8_t *baseMemPages[nrPages];
extern RAM_VOLATILE uint8_t dummyRam[pageSize];
extern RAM_VOLATILE uint8_t d000Write[0x800];
extern RAM_VOLATILE uint8_t d000Read[0x800];
extern RAM_VOLATILE uint8_t *screenMem;
extern RAM_VOLATILE uint8_t *atariRam;
extern RAM_VOLATILE uint8_t cartROM[];
extern "C" RAM_VOLATILE uint8_t pbiROM[2 * 1024];
void mmuLoadPbiRom(size_t from);   // pbiROM[from...] from its flash image (cold only)
#ifdef CSIM
void mmuStaticReinit();   // csim's coarse main reboot: pbiROM[] and the shadows as at boot
#endif

static constexpr DRAM_ATTR uint16_t pageNr_d301 = pageNr(0xd301);
static constexpr DRAM_ATTR uint16_t pageNr_d1ff = pageNr(0xd1ff);
static constexpr DRAM_ATTR uint16_t pageNr_d500 = pageNr(0xd500);

// First-level MMU blocks cover 16 KiB of the Atari address space and contain page mappings.
// Sketched in just enough to simulate timing in the core1 loop 
#define l1BlockBits 2
#define nrL1Blocks (1 << l1BlockBits)
static constexpr DRAM_ATTR uint16_t l1BlockSize = (64 * 1024 / nrL1Blocks);
#define l1BlockShift (16 - l1BlockBits)
#define l1BlockNr(x) ((x) >> l1BlockShift)
static constexpr DRAM_ATTR uint16_t l1BlockOffsetMask = (l1BlockSize - 1);
#define pagesPerL1Block (nrPages / nrL1Blocks)
#define pageInL1BlockMask (pagesPerL1Block - 1)
#define page2L1Block(p) ((p) >> (l1BlockShift - pageShift))

// TODO: rename the the 16K L1Block mappings to "blocks" or something to avoid widespread confusion with
// ctrl comes first: core 1 loads it on the way to the pin enable, and at
// offset 0 its address is one addx2 (behind 512 bytes of pages it also
// needed an addmi, as l16ui's offset only reaches 510).
struct L1Block {
    uint16_t ctrl[pagesPerL1Block * (1 << PAGESEL_EXTRA_BITS)];  // array of page bus control bits
    uint8_t *pages[pagesPerL1Block * (1 << PAGESEL_EXTRA_BITS)]; // array a page data pointers
};

extern RAM_VOLATILE L1Block l1Blocks[nrL1Blocks];

extern uint8_t cartBankLatch;   // core1.cpp: the D500_ADDR cart bank
extern uint8_t savedCartBank;   // mmu.cpp: cartBankLatch across disableBus()/enableBus()
// The MMU's bus state back to a boot's (warm restart, docs/WARM_RESTART.md):
// the PBI ROM afresh, the $D000-$D7FF shadows (PORTB, $D1FF, $D500, the PBI
// RAM), the cartridge bank latch and its saved copy. Not pinReleaseMask.
void mmuResetBusState();
int mmuCheckBaseMemPages(const uint8_t *ram, size_t ramSize);   // stale base-RAM pages (after a setup)

// Core 1 hot data (mmuState, the static L1Blocks, d000Read/d000Write,
// pbiROM, bmonArray/bmonHead/bmonTail, cartBankLatch) lives in .bss, not
// .data: no DRAM_ATTR and no initializers (mmu.cpp's static initializer
// sets the few non-zero values). At the front of .data it shares an SRAM
// bank with the end of IRAM code (WiFi RX, flash) and core 0's interrupt
// stack; when cf24ba7c (system monitor off) slid it there, .5 (130XE)
// failed within minutes. Since 2026-11-24 it is in its own section at the
// start of a bank (CORE1_HOT_BSS, above): placing it by position kept
// breaking as code and data moved (moving ~10 KB of cold code out of IRAM
// left it 1.5 KB short of the next bank in standalone builds).
// tools/verify_core1_hot_data.py checks this after every build.
static constexpr uint32_t kPinReleaseMaskInit = bus.irq_.mask | bus.data.mask | bus.halt_.mask
#if A8BB_HALT_DEDIC
    // core 1's channel release takes extSel_ and mpd_ from it (pinDefs.h)
    | bus.ctrlExtSel.mask | bus.ctrlMpd.mask
#endif
    ;
struct MmuState {
    // The bus pins core 1 releases at the end of a cycle (core 0 sets and
    // clears the halt_ and irq_ bits in it). First, so core 1 reaches it at
    // offset 0 from the &mmuState register it already holds, rather than an
    // l32r of a separate global's address. Not one of the L1Block tables:
    // safeCopy() leaves it alone, so swapping in a saved or disabled MMU
    // state never changes it.
    // extSel_ and mpd_ aren't in it (but HALT_DEDIC, whose head releases the
    // channels with it, puts their stand-in bits in: pinDefs.h): core 1
    // releases them through its dedicated outputs, and the pads' own output
    // enables stay on.
    // No initializer, so mmuState can live in .bss: mmu.cpp's static
    // initializer sets it (kPinReleaseMaskInit).
    BUSCTL_VOLATILE uint32_t pinReleaseMask;
    // The bmon rings' heads (bmon.h: bmonHead, bmonRdHead), written by core
    // 1 only, free-running (core 0 masks them to index, and sees a lapped
    // ring as head - tail > bmonArraySz). Here at small offsets from the
    // &mmuState register core 1 holds, rather than in a register (or l32r)
    // of their own. Before l1Blocks: safeCopy() leaves them alone, and the
    // saved and disabled MMU states' copies are unused.
    volatile unsigned int wrHead;
    volatile unsigned int rdHead;
    L1Block *l1Blocks[nrL1Blocks];
    L1Block *basicEnL1BlockMux[2];
    L1Block *osEnL1BlockMux[4];
    L1Block *cartBanks[32];
    // By the raw PORTB byte, so core 1 indexes it without masking. The bank
    // select is bits 2-6; the 8 values that differ only in bits 0, 1 and 7
    // share one L1Block, so a page table patch reaches all of them.
    L1Block *extBanks[256];
    inline IRAM_ATTR void safeCopy(MmuState &b) { 
        // The L1Block tables only, from l1Blocks to the end (not pinReleaseMask).
        L1Block **dest = (L1Block **)&l1Blocks[0];
        L1Block **end = (L1Block **)(this + 1);
        L1Block **src = (L1Block **)&b.l1Blocks[0];
        while(dest != end) 
            *(dest++) = *(src++);

    }
};
void mmuDebugPrintMmuState(MmuState &);
// Every ctrl word reachable from ms carries only the bits core 1 may write
// (pinDefs.h's invariants): else an MMU ERROR per bad block, and the count.
int mmuCheckCtrlWords(MmuState &ms, const char *which);

// Core 1's hot struct: the MMU state, then the two bmon rings (bmon.h),
// one object, so core 1 reaches the rings off the &mmuState register it
// already holds: a ring's base is one addmi (offsets in steps of 256, so
// the rings are 256-aligned), not an l32r of a separate global's address
// on every cycle. mmuState (below) is a reference to its first member, so
// every file's mmuState is this one object.
struct alignas(256) Core1Hot {
    MmuState mmu;
    alignas(256) BmonEntry bmonWr[bmonArraySz];   // writes (bmonArray)
    BmonEntry bmonRd[bmonRdArraySz];              // reads (bmonRdArray)
#if defined(WR_RESAMPLE) && WR_RESAMPLE
    // -DWR_RESAMPLE=1 (2026-12-22, exp-align-all): at each halting write
    // (PORTB), core 1's P5 sample and two more reads of the data lines after
    // it (the next APB read, then 8 cycles on), stored before the write's
    // bmon entry is published; core 0 compares them at the halt (main.cpp,
    // wrResampleNote()). Does P5 catch the 6502's data still moving?
    struct { uint32_t p5, s2, s3; } wrCheck;
#endif
#if defined(ADDR_RESAMPLE) && ADDR_RESAMPLE
    // -DADDR_RESAMPLE=1 (2026-12-23, exp-align-all): every read cycle's
    // GPIO_IN read again in the read tail (after P3 and the bmon push; the
    // tail waits for phi2 anyway), its address and R/W bits (GPIO1-17)
    // compared with P1's r0. A difference: n counts it and last[] keeps the
    // newest 16 (both samples, and the read ring's head at the time: r0 is
    // that ring's newest entry unless it was a refresh cycle). .1's
    // failures read A11 low at P1 while the logic analyzer saw it high at
    // the card from ~50 ns: is it still low ~200 ns after the fall?
    struct { uint32_t n; struct { uint32_t r0, r2, head; } last[16]; } addrCheck;
#endif
};
extern RAM_VOLATILE Core1Hot core1Hot;   // core 1 hot data: .bss (above)
inline constexpr RAM_VOLATILE MmuState &mmuState = core1Hot.mmu;
// The rings by their bmon.h names.
inline constexpr BmonEntry (&bmonArray)[bmonArraySz] = core1Hot.bmonWr;
inline constexpr BmonEntry (&bmonRdArray)[bmonRdArraySz] = core1Hot.bmonRd;
inline constexpr volatile unsigned int &bmonHead = core1Hot.mmu.wrHead;
inline constexpr volatile unsigned int &bmonRdHead = core1Hot.mmu.rdHead;
extern RAM_VOLATILE MmuState mmuStateSaved;
extern RAM_VOLATILE MmuState mmuStateDisabled;
extern RAM_VOLATILE L1Block dummyL1Block;

static constexpr DRAM_ATTR int pageD5 = pageNr(0xd500) | PAGESEL_CPU | PAGESEL_WR;   // page to watch for cartidge control accesses
static constexpr DRAM_ATTR int l1Block40 = page2L1Block(pageNr(0x4000)); // L1 block for extended memory
static constexpr DRAM_ATTR int l1Block80 = page2L1Block(pageNr(0x8000)); // L1 block for cartridge mapping
static constexpr DRAM_ATTR int l1BlockA0 = page2L1Block(pageNr(0xa000)); // L1 block for extended memory
static constexpr DRAM_ATTR int l1BlockC0 = page2L1Block(pageNr(0xc000)); // L1 block for OS ROM mapping

// Core 1 maps the $4000 (ext bank) and $C000 (OS/PBI) blocks every cycle
// from extBanks[] and osEnL1BlockMux[], selected by the PORTB and $D1FF
// bytes in d000Write[], and doesn't keep l1Blocks[l1Block40] or
// l1Blocks[l1BlockC0] current. Core 0 code that walks an MmuState's
// l1Blocks[] gets those two through this, as core 1 sees them. IRAM: hot
// callers use it (mmuMappedRun(), the mapped-buffer SIO path), and GCC may
// emit a static inline out of line, which would otherwise land in flash.
static IRAM_ATTR inline L1Block *mmuBlock(const MmuState &ms, int b) {
    const uint8_t portb = d000Write[0x301];
    if (b == l1Block40)
        return ms.extBanks[portb];
    if (b == l1BlockC0)
        return ms.osEnL1BlockMux[(portb & 0x1) | (d000Write[0x1ff] & PDEVNUM)];
    return ms.l1Blocks[b];
}
