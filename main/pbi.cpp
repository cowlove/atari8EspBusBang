#ifdef CSIM
#include "csim.h"
#endif
#include "a8log.h"
#include "a8log_host.h"   // a8logSidecarRoute(): the hot io: line
#include "asmDefs.h"
#define PBIROM_SYMBOLS_ONLY
#include "pbirom.h"   // PBIROM_<label> addresses
#include "screenScrape.h"
#include "fakeSio.h"

#include <inttypes.h>
#include <esp_intr_alloc.h>
#include <rtc_wdt.h>
#include <esp_task_wdt.h>
#include <esp_async_memcpy.h>
#include "soc/timer_group_struct.h"
#include "soc/timer_group_reg.h"
#include "soc/io_mux_reg.h"
#include "soc/gpio_reg.h"
#include <rtc_wdt.h>
#include <hal/cache_hal.h>
#include <hal/cache_ll.h>
#include <hal/dedic_gpio_cpu_ll.h>
#include <xtensa/core-macros.h>
#include <xtensa/hal.h>
#include <driver/dedic_gpio.h>
#include <xtensa_timer.h>
#include <xtensa_rtos.h>
#include "rom/ets_sys.h"
#include "soc/dport_access.h"
#include "soc/system_reg.h"
#include "esp_partition.h"
#include "esp_spiffs.h"
#include "esp_mac.h"
#include "esp_err.h"
#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"
#include "dieTemp.h"   // the io: line's die temperature
#include <deque>
#include <functional>
#include <algorithm>
#include <inttypes.h>
#include "soc/soc_caps.h"

#include "main.h"
#include "pbi.h"
#include "hostSio.h"
#include "apt.h"
#include "sfmt.h"
#include "extMem.h"
#include "hostSio.h"
#include "cartridge.h"
#include "sysMonitor.h"
#include "sysConfig.h"
#include "ascii2keypress.h"
#include "cio.h"
#include "log.h"
#include "led.h"
#include "util.h"
#include "hotCacheTrap.h"
#include "consoleScreen.h"
#include "arduinoLite.h"
#if A8BB_SIDECAR
#include "sidecarHost.h"
#endif
#include "screenshot.h"   // screenshotRequested, screenshotToSidecar() (no-ops without the Sidecar)

using std::min;
using std::max;

void connectWifi();

#if defined(PROFILE_GPIO_SAMPLE) && !defined(FAKE_CLOCK)
void IRAM_ATTR profileBus() { 
        // PROFILE_MODE=GPIO: sample the live 6502 bus traffic and timing
        // for a short time (about 4 ms), right after each Sidecar call.
        static DRAM_ATTR uint32_t samplePeriodEsp32Ticks = 1 * 1000 * 1000;
        if (!Hist2::binsFull) 
            profileGpioSampleBurstForCycles(samplePeriodEsp32Ticks);
}
#define PROFILE_BUS() profileBus()
#else
#define PROFILE_BUS() {}
#endif

// Core 1 stalled (RUNSTALL) through every cold section (-DCOLD_CORE1_STALL=0:
// left running, as before 2026-11-28). Detached, it is on the transparent
// map, driving nothing and serving nothing: its bmon entries are discarded
// at the re-attach. Running, it broke the 130XE .5: SPI1 flash operations
// from the cold path (SPIFFS reads, esp_flash_read(), with their cache
// suspends) while core 1 ran its loop left the 6502 wedged soon after the
// re-attach, every boot; the same reads with core 1 stalled, or the same
// data read through the cache (mmap), were clean (SIO_FIRST_TEST 3-6, on
// branch exp-deferred-mount). The mechanism is still unknown. And stalled
// isn't clean everywhere: the 130XE .4 (board v2, Sidecar) wedged with the
// 6502 leaving the stack loop during D1's first-use open, core 1 stalled
// (2026-11-29, exp-deferred-mount's COLD_AB runs; running: 0 in ~150
// boots). Stalled after disableBus() and its settle (so
// it stops on the transparent map), released before the re-attach's 5000-
// tick settle. Noinline IRAM: SYSTEM_CORE_1_CONTROL_0_REG is a peripheral
// register, touched only at the transitions, the bus detached; declared to
// tools/verify_core0_hot_calls.py as cold calls (top-level CMakeLists.txt).
#ifndef COLD_CORE1_STALL
#define COLD_CORE1_STALL 1
#endif
#if COLD_CORE1_STALL && !defined(CSIM)
static IRAM_ATTR __attribute__((noinline)) void coldCore1Stall() {
    REG_SET_BIT(SYSTEM_CORE_1_CONTROL_0_REG, SYSTEM_CONTROL_CORE_1_RUNSTALL);
}
static IRAM_ATTR __attribute__((noinline)) void coldCore1Release() {
    REG_CLR_BIT(SYSTEM_CORE_1_CONTROL_0_REG, SYSTEM_CONTROL_CORE_1_RUNSTALL);
}
#elif COLD_CORE1_STALL && defined(CSIM) && defined(CSIM_BUS_CYCLE)
extern "C" void csim_core1_stall(int on);   // csim/a800/csim_atari800.cpp: serves nothing while stalled
static inline void coldCore1Stall() { csim_core1_stall(1); }
static inline void coldCore1Release() { csim_core1_stall(0); }
#else
static inline void coldCore1Stall() {}
static inline void coldCore1Release() {}
#endif
// For main.cpp's warm restart (the same stall around its rebuild).
void core1StallCold(bool on) {
    if (on) coldCore1Stall();
    else coldCore1Release();
}

struct ScopedInterruptEnable { 
    // TODO: make re-entrant: only perform enable-interrupts step if interrupts are 
    // currently masked, keep state and only disable interrupts in destructor if we
    // enabled them in the constructor
    uint32_t oldint;
    inline ScopedInterruptEnable() { 
        unmapCount++;
        disableBus();
        busyWait6502Ticks(20);
        coldCore1Stall();   // on the transparent map now (COLD_CORE1_STALL)
        hotCacheResume();   // HOT_CACHE_TRAP: cold from here
        enableCore0WDT();
        portENABLE_INTERRUPTS();
        yield();
    }
    inline ~ScopedInterruptEnable() {
        yield();
        portDISABLE_INTERRUPTS();
        //ASM("rsil %0, 15" : "=r"(oldint) : : );
        disableCore0WDT();
        hotCacheSuspend();   // HOT_CACHE_TRAP: hot again from the re-attach
        coldCore1Release();
        busyWait6502Ticks(5000); // wait for core1 to stabilize again 
        enableBus();
    }
};


bool IRAM_ATTR needSafeWait(PbiIocb *pbiRequest) {
    if ((pbiRequest->req & REQ_FLAG_DETACHSAFE) == 0) {
        pbiRequest->result |= RES_FLAG_NEED_DETACHSAFE;
        return true;
    } 
    return false;
}


DRAM_ATTR int pbiIrqHot = 0;   // IRQs finished hot (handlePbiRequestHot())
volatile bool wifiInitialized = false;
void wifiRun() { 
#if !CONFIG_A8BB_WIFI
    return;   // built without WiFi (Kconfig A8BB_WIFI)
#else
    if (config.enableWifi == false)
        return;

    if (wifiInitialized == false) { 
        connectWifi(); // 82876 bytes; main's own smb: drives only
        wifiInitialized = true;
        for(int n = 0; n < Sio::kDrives; n++) {
            // TMP disable until better error handling 
            //if (sio.disk(n) != NULL) sio.disk(n)->start();
        }
    }
#endif   // CONFIG_A8BB_WIFI
}

struct ScopedBlinkLED { 
    DRAM_ATTR static uint8_t cur[3];// = {0};
    uint8_t prev[3];
    ScopedBlinkLED(uint8_t *set) {
        for(int n = 0; n < sizeof(cur); n++) prev[n] = cur[n];
        for(int n = 0; n < sizeof(cur); n++) cur[n] = set[n];
#if HAS_STATUS_LED
        led.write(set[0], set[1], set[2]); 
#endif
    }
    ~ScopedBlinkLED() {  
#if HAS_STATUS_LED
        led.write(prev[0], prev[1], prev[2]); 
#endif
        for(int n = 0; n < sizeof(cur); n++) cur[n] = prev[n];
    }
};
uint8_t ScopedBlinkLED::cur[3];
#ifdef CSIM
#define SCOPED_BLINK_LED(a,b,c) ((void)0)
#else
#define SCOPED_BLINK_LED(a,b,c) ScopedBlinkLED blink((uint8_t []){a,b,c});
#endif

// One line of console input, from main's USB console or the Sidecar's
// ("main <line>" there, fetched by ConsoleIn below).
static void IFLASH_ATTR handleSerialLine(const char *line) {
    char x;
    if (sscanf(line, DRAM_STR("key %c"), &x) == 1) {
        putKey(x);
    } else if (sscanf(line, DRAM_STR("exit %c"), &x) == 1) {
        core0_exit(1, "3 User-requested halt '%c'", x);
    } else if (sscanf(line, DRAM_STR("screen %c"), &x) == 1) {
        dumpScreenToSerial(x);
#if A8BB_SIDECAR
    } else if (strcmp(line, "fetch test") == 0) {
        sidecarHost.fetchReport(SidecarObject::Test);
    } else if (strcmp(line, "fetch fw") == 0) {
        sidecarHost.fetchReport(SidecarObject::Firmware);
#endif
    }
}

void IFLASH_ATTR handleSerialInput() {
#ifndef GPIO19_IN_USE   // else no USJ driver (pinDefs.h): no USB console input
    uint8_t c;
    while(usb_serial_jtag_read_bytes((void *)&c, 1, 0) > 0) { 
        static DRAM_ATTR LineBuffer lb;
        lb.add(c, handleSerialLine);
    }
#endif
#if A8BB_SIDECAR && !A8BB_SIDECAR_LOOPBACK
    // The Sidecar's console input for main (tools/halt.sh, through the
    // Sidecar, on a board whose USB console is gone or out of reach): one
    // round trip per status line.
    Sidecar &sidecar = sidecarHost.sidecar();
    if (sidecar.present() && !sidecar.diagnostic()) {
        ConsoleInCommand command = {};
        ConsoleInResponse response;
        if (sidecar.consoleIn(command, response, 20000) == SidecarResult::Ok && response.body.length > 0) {
            static DRAM_ATTR LineBuffer sidecarLb;
            for (uint16_t i = 0; i < response.body.length; ++i)
                sidecarLb.add(static_cast<char>(response.data[i]), handleSerialLine);
        }
    }
#endif
}

void IFLASH_ATTR dumpScreenToSerial(char tag, uint8_t *mem/*= NULL*/) {
    uint16_t savmsc = (atariRam[89] << 8) + atariRam[88];
    if (mem == NULL) {
        mem = mmuCheckRangeMapped(mmuStateSaved, savmsc, 24 * 40);
        if (mem == NULL) {
            LOG(DRAM_STR("SCREEN%c 00 memory at SAVMSC(%04x) not mapped, no screendump\n"), tag, savmsc);
            return;
        }
    }

    LOG(DRAM_STR("SCREEN%c 00 memory at SAVMSC(%04x):\n"), tag, savmsc);
    LOG(DRAM_STR("SCREEN%c 01 +----------------------------------------+\n"), tag);
    for(int row = 0; row < 24; row++) { 
        LOG(DRAM_STR("SCREEN%c %02d |"), tag, row + 2);
        for(int col = 0; col < 40; col++) { 
            uint8_t c = *(mem + row * 40 + col);
            char buf[16];
            screenMemToAscii(buf, sizeof(buf), c);
            LOG("%s", buf);
        }
        LOG(DRAM_STR("|\n"));
    }
    LOG(DRAM_STR("SCREEN%c 27 +----------------------------------------+\n"), tag);
    mmuDebugPrintMmuState(mmuStateSaved);
}

uint8_t *mappedElseCopyIn(PbiIocb *pbiRequest, uint16_t addr, uint16_t len) { 
    uint8_t *rval = mmuCheckRangeMapped(mmuStateSaved, addr, len);
#ifdef CSIM
    // for csim code coverage, force half IO's to use the copyin path
    static bool alternate = false;
    if (alternate) rval = NULL;
    alternate = !alternate;
#endif
    if (rval != NULL)
        return rval;
    
    if ((pbiRequest->req & REQ_FLAG_COPYIN) == 0 ||
        pbiRequest->copybuf != addr || pbiRequest->copylen < len) {
        // TODO assert(len < REQ_MAX_COPYLEN)
        pbiRequest->copybuf = addr;
        pbiRequest->copylen = len;
        pbiRequest->result |= RES_FLAG_NEED_COPYIN;
        return NULL;
    }
    return &pbiROM[0x400];
}    

IRAM_ATTR uint8_t *mappedElseCopyIn(MmuState &ms, PbiIocb *pbiRequest, uint16_t addr, uint16_t len,
                                    uint16_t *run, bool allCopied) {
    // A copy-in that holds this whole range wins, even over mapped pages: a
    // ROM may send a buffer pre-copied (its data in COPYBUF, the buffer
    // itself not to be trusted), and after our own copy-in of a remainder the
    // re-issued request finds it here.
    if ((pbiRequest->req & REQ_FLAG_COPYIN) != 0 && pbiRequest->copybuf <= addr &&
        uint32_t(addr) + len <= uint32_t(pbiRequest->copybuf) + pbiRequest->copylen &&
        uint32_t(addr - pbiRequest->copybuf) + len <= REQ_MAX_COPYLEN) {
        *run = len;
        return &pbiROM[0x400 + (addr - pbiRequest->copybuf)];
    }
    if (!allCopied) {
        if (uint8_t *mem = mmuMappedRun(ms, addr, len, run))
            return mem;
    }
    pbiRequest->copybuf = addr;
    pbiRequest->copylen = len;
    pbiRequest->result |= RES_FLAG_NEED_COPYIN;
    *run = 0;
    return nullptr;
}

IRAM_ATTR bool pbiGather(MmuState &ms, PbiIocb *pbiRequest, uint16_t addr, uint16_t len, uint8_t *dst,
                         bool allCopied) {
    for (uint16_t off = 0; off < len; ) {
        uint16_t run;
        const uint8_t *src = mappedElseCopyIn(ms, pbiRequest, addr + off, len - off, &run, allCopied);
        if (src == nullptr)
            return false;   // NEED_COPYIN for [addr + off, addr + len)
        memcpy(dst + off, src, run);
        off += run;
    }
    return true;
}

IRAM_ATTR int pbiScatter(MmuState &ms, PbiIocb *pbiRequest, uint16_t addr, uint16_t len, const uint8_t *src,
                         bool allCopied) {
    uint16_t off = 0;
    while (!allCopied && off < len) {
        uint16_t run;
        uint8_t *dst = mmuMappedRun(ms, addr + off, len - off, &run);
        if (dst == nullptr)
            break;
        memcpy(dst, src + off, run);
        off += run;
    }
    if (off == len)
        return RES_FLAG_COMPLETE;
    // The rest, from the first page the board doesn't map, through COPYBUF:
    // the ROM's copy-out writes it with the 6502's own stores, which reach
    // any mapped pages after that one too.
    pbiRequest->copybuf = addr + off;
    pbiRequest->copylen = len - off;
    memcpy(&pbiROM[0x400], src + off, len - off);
    return RES_FLAG_COPYOUT;
}

// SIO_RING (pbi.h).
static constexpr int kSioRing = 256;
static constexpr uint32_t kSioSplitLogs = 64;
struct SioRec { uint16_t sector, addr, len, run0, sum, sec; uint8_t unit, cmd, flags, portb; };
DRAM_ATTR static SioRec sioRing[kSioRing];
DRAM_ATTR static uint32_t sioRingCount = 0, sioReadCount = 0, sioSplitCount = 0, sioCopiedCount = 0;

// IRAM only where the Sidecar's SIO (hot) calls it: standalone, only the
// cold path does, and the IRAM it would take moved handlePbiRequestHot()
// into core 1's bank (board v1, 2026-12-21).
#if A8BB_SIDECAR
#define SIO_NOTE_ATTR IRAM_ATTR
#else
#define SIO_NOTE_ATTR
#endif
static SIO_NOTE_ATTR uint16_t fletcher16(const uint8_t *p, uint16_t n) {
    uint32_t a = 0, b = 0;
    for (uint16_t i = 0; i < n; i++) {
        a += p[i];
        if (a >= 255) a -= 255;
        b += a;
        if (b >= 255) b -= 255;
    }
    return uint16_t(b << 8 | a);
}

DRAM_ATTR static const char kSioW[] = "write", kSioR[] = "read";
SIO_NOTE_ATTR void sioNote(MmuState &ms, uint8_t unit, uint8_t cmd, uint16_t sector, uint16_t addr, uint16_t len,
                       bool write, bool copied, const uint8_t *data) {
    uint16_t run0 = 0;
    uint8_t flags = write ? kSioWrite : 0;
    if (len) {
        if (mmuMappedRun(ms, addr, len, &run0) == nullptr) flags |= kSioUnmapped;
        else if (run0 < len) flags |= kSioSplit;
    }
    if (copied) flags |= kSioCopied;
    // Writes only in the ring: a compare's reads (cmphalt reads ~1000
    // sectors before its HALT) would push out the copy that went wrong.
    SioRec rec{sector, addr, len, run0, data && len ? fletcher16(data, len) : uint16_t(0), uint16_t(elapsedSec),
               unit, cmd, flags, d000Write[0x301]};
    const SioRec &r = rec;
    if (write) sioRing[sioRingCount++ % kSioRing] = rec;
    else sioReadCount++;
    if (flags & (kSioSplit | kSioUnmapped)) sioSplitCount++;
    if (flags & kSioCopied) sioCopiedCount++;
    if ((flags & (kSioSplit | kSioUnmapped | kSioCopied)) && sioSplitCount + sioCopiedCount <= kSioSplitLogs)
        LOGHOT("SIO_SPLIT: D%u %s cmd $%02x sector %u at $%04x+%u: first mapped run %u%s%s, portb $%02x, sum %04x (%u s)\n",
               unit, write ? kSioW : kSioR, cmd, sector, addr, len, run0,
               (flags & kSioUnmapped) ? DRAM_STR(" (unmapped)") : DRAM_STR(""),
               (flags & kSioCopied) ? DRAM_STR(", through COPYBUF") : DRAM_STR(""), r.portb, r.sum,
               (unsigned)elapsedSec);
}

// The exit report's: the counts, and with full (a failure exit) the ring.
void sioRingReport(bool full) {
    LOG("SIO_RING: %u sector writes, %u reads; %u not mapped whole, %u through COPYBUF\n", (unsigned)sioRingCount,
        (unsigned)sioReadCount, (unsigned)sioSplitCount, (unsigned)sioCopiedCount);
    if (!full) return;
    for (uint32_t i = sioRingCount > kSioRing ? sioRingCount - kSioRing : 0; i < sioRingCount; i++) {
        const SioRec &r = sioRing[i % kSioRing];
        LOG("SIO_RING: #%u D%u %c cmd %02x sector %u $%04x+%u run %u portb %02x sum %04x%s%s%s (%u s)\n",
            (unsigned)(i + 1), r.unit, (r.flags & kSioWrite) ? 'W' : 'R', r.cmd, r.sector, r.addr, r.len, r.run0,
            r.portb, r.sum, (r.flags & kSioSplit) ? " split" : "", (r.flags & kSioUnmapped) ? " unmapped" : "",
            (r.flags & kSioCopied) ? " copied" : "", r.sec);
    }
}

// Called from a pbiRequest context to copy in memory from 6502 native ram. 
//   Sets REQ_FLAG_COPYIN and returns false until successive pbi requests 
//   have completed the transfer, then finally returns true
bool pbiReqCopyIn(PbiIocb *pbiRequest, uint16_t start, uint16_t len, uint8_t *mem) {    
    if ((pbiRequest->req & REQ_FLAG_COPYIN) == 0) {
        // first call, initialize pbiRequest structure for copyin
        pbiRequest->copybuf = start;
        pbiRequest->copylen = min(REQ_MAX_COPYLEN, (int)len);
        pbiRequest->result |= RES_FLAG_NEED_COPYIN;
        return false;
    }

    int offset = pbiRequest->copybuf - start;
    for(int i = 0; i < pbiRequest->copylen; i++) 
        *(mem + offset + i) = pbiROM[0x400 + i];

    if (offset + pbiRequest->copylen < len) {
        pbiRequest->copybuf += pbiRequest->copylen;
        pbiRequest->copylen = min(REQ_MAX_COPYLEN, (int)len - offset);
        return false;
    }
    return true;
}

// called from a pbi command context to copy the data currently in native 6502 pages 
//   Sets REQ_FLAG_COPYIN and returns false until successive pbi requests 
//   have completed the transfer, then finally returns true

bool pbiCopyAndMapPages(PbiIocb *p, int startPage, int pages, uint8_t *mem) {
    if (!pbiReqCopyIn(p, startPage * pageSize, pages * pageSize, mem))
        return false;
    mmuMapRangeRW(startPage * pageSize, (startPage + pages) * pageSize - 1, mem);
    return true;
}

// called from a pbi command context to copy the data currently in native 6502 pages 
// into esp32 memory and map them.  
//   Sets REQ_FLAG_COPYIN and returns false until successive pbi requests 
//   have completed the transfer, then finally returns true

bool pbiCopyAndMapPagesIntoBasemem(PbiIocb *p, int startPage, int pages, uint8_t *mem) {
    if (!pbiCopyAndMapPages(p, startPage, pages, mem))
        return false;
    mmuAddBaseRam(startPage * pageSize, (startPage + pages) * pageSize - 1, mem);
    return true;           
}

// In flash: cold (handlePbiRequestCold(), the bus detached; it already calls
// flash code, WiFi and FreeRTOS), and its ~530 bytes of IRAM were the
// margin that keeps core 0's interrupt stack out of core 1's hot-data bank
// (the post-link check, tools/verify_core1_hot_data.py).
#if !A8BB_SIDECAR && !defined(GPIO19_IN_USE) && !defined(CSIM)
// The USB console before a periodic line (standalone builds: the same ones
// as waitForUsbConsoleHost(), main.cpp). IDF's console drops every write
// (EIO) while usb_serial_jtag_is_connected() is false, a flag only its
// FreeRTOS tick hook updates (USB SOFs seen since the last tick). With the
// bus hot, interrupts are masked: no ticks, so a false flag (a USB glitch,
// e.g. the Atari's power-on right after BOOT COMPLETE) can outlive its
// cause. Here, cold with interrupts on, give the ticks up to 20 ms to see
// the host, and clear stdout's error flag. The counts go in the exit report
// (usbConsoleReport()): whether this ever happens, and whether it helped.
DRAM_ATTR static uint32_t usbConsoleWaits = 0, usbConsoleRecovered = 0, usbConsoleGaveUp = 0;
DRAM_ATTR static uint32_t usbConsoleWaitMsMax = 0;
static void usbConsoleBeforePrint() {
    if (!usb_serial_jtag_is_connected()) {
        usbConsoleWaits++;
        const uint32_t start = millis();
        while (!usb_serial_jtag_is_connected() && millis() - start < 20)
            delay(1);
        const uint32_t waited = millis() - start;
        if (waited > usbConsoleWaitMsMax) usbConsoleWaitMsMax = waited;
        if (usb_serial_jtag_is_connected()) usbConsoleRecovered++;
        else usbConsoleGaveUp++;
    }
    if (ferror(stdout)) clearerr(stdout);
}
void usbConsoleReport() {
    LOG("USB console before periodic output: %u waits for the host (%u recovered, %u gave up, "
        "longest %u ms)\n", (unsigned)usbConsoleWaits, (unsigned)usbConsoleRecovered,
        (unsigned)usbConsoleGaveUp, (unsigned)usbConsoleWaitMsMax);
}
#else
static inline void usbConsoleBeforePrint() {}
#endif

// The io: status line (every SERIAL_STATUS_SEC): cold from handleSerialIO()
// (handlePbiRequestCold()), and on Sidecar builds hot too, from the periodic
// PBI IRQ finished hot (handlePbiRequestHot(), ioStatusLineHot()): a quick
// pick boot that never goes cold printed none at all (2026-12-15, .6). Hot,
// it goes out by LOGHOT() (DRAM formats, IRAM nanoprintf, the link); the
// die temperature is a peripheral, read cold only (ioDieTemp).
DRAM_ATTR DieTempText ioDieTemp = {{'?', 0}};
DRAM_ATTR static int ioDieTempSec = -999;
DRAM_ATTR static int ioLastPrint = -999;   // the io: line's last, hot or cold
DRAM_ATTR static int ioLastIoCount = 0;
#if A8BB_SIDECAR
DRAM_ATTR static i2slink_stats_t ioLastLink = {};
#endif
// One body, two copies: Hot prints by LOGHOT() (the IRAM copy,
// ioStatusLineHot()), cold by LOG() (flash; the console when the Sidecar
// route is off). if constexpr keeps LOG() out of the hot copy.
#if A8BB_LOG_VIA_SIDECAR
#define IOLINE(fmt, ...) do { if constexpr (Hot) LOGHOT(fmt, ##__VA_ARGS__); \
                              else LOG(DRAM_STR(fmt), ##__VA_ARGS__); } while (0)
#else
#define IOLINE(fmt, ...) LOG(DRAM_STR(fmt), ##__VA_ARGS__)
#endif
template <bool Hot> static inline __attribute__((always_inline)) void ioStatusLineBody() {
    ioLastPrint = elapsedSec;
    IOLINE("%02d:%02d:%02d io: %8d (%3d) irq %d (%d hot) "
        "halt %d evict %d/%d die %s C",
        elapsedSec/3600, (elapsedSec/60)%60, elapsedSec%60, ioCount,  
        ioCount - ioLastIoCount, 
        pbiInterruptCount, pbiIrqHot, haltCount, extMem.evictCount, extMem.swapCount, ioDieTemp.c);
#if defined(ADDR_RESAMPLE) && ADDR_RESAMPLE
    // mmu.h's addrCheck: the count, and the newest difference since the last
    // line (the first 64 such lines; the newest 16 at the exit, main.cpp).
    {
        static DRAM_ATTR uint32_t addrCheckShown = 0, addrCheckLines = 0;
        const uint32_t n = core1Hot.addrCheck.n;
        IOLINE(" addr2 %u", (unsigned)n);
        if (n != addrCheckShown && addrCheckLines < 64) {
            addrCheckLines++;
            const uint32_t r0 = core1Hot.addrCheck.last[(n - 1) & 15].r0;
            const uint32_t r2 = core1Hot.addrCheck.last[(n - 1) & 15].r2;
            IOLINE("\nADDR_RESAMPLE: %u: P1 $%04x, re-read $%04x (GPIO_IN %08x then %08x; %u new)",
                   (unsigned)n, r0ToAddr(r0), r0ToAddr(r2), (unsigned)r0, (unsigned)r2, (unsigned)(n - addrCheckShown));
        }
        addrCheckShown = n;
    }
#endif
#if A8BB_SIDECAR
    // (A macro, not a lambda: a lambda's body could land in flash.)
#define IOLINE_FAULTS(s) ((s).reads_torn + (s).reads_crc + (s).reads_no_lock + (s).reads_stalled)
    // Sidecar link reads: NEW payloads and faulted reads, total (since
    // the last line), with the faults broken down when there are new ones.
    // TIMEOUT is not a fault: a healthy link with nothing new.
    if (sidecarHost.sidecar().link()) {
        i2slink_stats_t link;
        i2slink_stats(sidecarHost.sidecar().link(), &link);
        const uint32_t newFaults = IOLINE_FAULTS(link) - IOLINE_FAULTS(ioLastLink);
        IOLINE(" sidecar new %u (%u) err %u (%u)",
               (unsigned)link.reads_new, (unsigned)(link.reads_new - ioLastLink.reads_new),
               (unsigned)IOLINE_FAULTS(link), (unsigned)newFaults);
        IOLINE(" sio %u fail %u locks %u fb %u", (unsigned)sidecarHost.sioRequests(),
               (unsigned)sidecarHost.sioFailures(), (unsigned)link.locks,
               (unsigned)link.locks_fallback);
        if (sidecarHost.sioRequests())
            IOLINE(" rt %u/%u us",   // SIO round trip: mean/max
                (unsigned)(sidecarHost.sioTicks() / sidecarHost.sioRequests() / 240U),
                (unsigned)(sidecarHost.sioTicksMax() / 240U));
        IOLINE(" poll %u/%u max %u us",   // bmon-loop polls: served/total, slowest
            (unsigned)sidecarHost.pollsServed, (unsigned)sidecarHost.polls,
            (unsigned)(sidecarHost.pollTicksMax / 240U));
        // Where the polls' time goes: how many found a frame worth
        // reading (a true hint(): a full read follows, up to a beam
        // window's wait), and every poll by its duration.
        IOLINE(" (%u read; us <4/4-15/16-63/64-255/256+ %u/%u/%u/%u/%u)",
            (unsigned)sidecarHost.sidecar().hintReads(),
            (unsigned)sidecarHost.pollUs[0], (unsigned)sidecarHost.pollUs[1],
            (unsigned)sidecarHost.pollUs[2], (unsigned)sidecarHost.pollUs[3],
            (unsigned)sidecarHost.pollUs[4]);
        if (newFaults) {
            IOLINE(" [torn %u crc %u nolock %u stalled %u]",
                   (unsigned)(link.reads_torn - ioLastLink.reads_torn),
                   (unsigned)(link.reads_crc - ioLastLink.reads_crc),
                   (unsigned)(link.reads_no_lock - ioLastLink.reads_no_lock),
                   (unsigned)(link.reads_stalled - ioLastLink.reads_stalled));
        }
        ioLastLink = link;
    }
#endif
    IOLINE("\n");
    ioLastIoCount = ioCount;
}
static void ioStatusLine() { ioStatusLineBody<false>(); }

#if A8BB_LOG_VIA_SIDECAR
// From handlePbiRequestHot()'s IRQ finished hot: the 6502 waits in the PBI
// driver (no writes for core 0 to act on, as for the Sidecar's SIO calls),
// so the link's round trips (~2.5 ms a frame, the line two or three frames)
// lose nothing core 0 needs from bmon; the driver has NMIs masked meanwhile,
// as during any disk I/O.
static IRAM_ATTR __attribute__((noinline)) void ioStatusLineHot() {
    // Only with the Sidecar route open: LOGHOT() goes nowhere else, and a
    // line not sent mustn't hold off the cold one.
    if (a8logSidecarRoute() && elapsedSec - ioLastPrint >= config.serialStatusSec)
        ioStatusLineBody<true>();
}
#endif

void handleSerialIO(PbiIocb *pbiRequest) { 
    if (0 && (pbiRequest->result & (RES_FLAG_NEED_COPYIN | RES_FLAG_COPYOUT)) != 0) { 
        LOG("copy in/out result=0x%02x, addr 0x%04x len %d\n", 
            pbiRequest->result, pbiRequest->copybuf, pbiRequest->copylen);     
    }
    // The console stream's text (consoleScreen.h), kept since the last cold
    // call when there's no Sidecar to send it to: ATARI: lines.
    if (config.logScreen) {
        usbConsoleBeforePrint();
        consoleScreenCold();
    }
#ifdef FAKE_SIO
    fakeSioFlush();   // what fakeSioPoll() queued: printing is safe here
#endif
    // The io: line: ioStatusLine() (above), here at a cold call unless the
    // hot IRQ printed it lately; the lines after it (halts:, bmon:) on their
    // own timer, at cold calls only.
    DRAM_ATTR static int lastPrint = -999;
    if (elapsedSec - lastPrint >= config.serialStatusSec) {
        usbConsoleBeforePrint();
        handleSerialInput();
        lastPrint = elapsedSec;
        if (elapsedSec - ioDieTempSec >= 10) {   // a peripheral: cold only
            ioDieTemp = dieTempText();
            ioDieTempSec = elapsedSec;
        }
        if (elapsedSec - ioLastPrint >= config.serialStatusSec)
            ioStatusLine();
        // Halt latency since the last line (main.cpp, haltLatNote()): halts
        // by how long the 6502 may have been held, and the longest.
        if (haltLatMax.us >= 100) {
            LOG(DRAM_STR("halts: held <20/<100/<300/<1000/>=1000 us %u/%u/%u/%u/%u; longest %u us (%u handling) at $%04x after core 0's %s %04x\n"),
                (unsigned)haltLatBuckets[0], (unsigned)haltLatBuckets[1], (unsigned)haltLatBuckets[2],
                (unsigned)haltLatBuckets[3], (unsigned)haltLatBuckets[4], (unsigned)haltLatMax.us,
                (unsigned)haltLatMax.handledUs, (unsigned)haltLatMax.haltAddr, haltLatPhaseName(haltLatMax.phase),
                (unsigned)haltLatMax.phaseAddr);
        }
        for (auto &b : haltLatBuckets) b = 0;
        haltLatMax = HaltLatMax{};
#if BMON_DELAY_LOG
        // -DBMON_DELAY_LOG=1: the bmon rings' delay profile, a line of its
        // own after the io: line. Since the last line: the high-water marks
        // (write/read ring, entries waiting) and laps. The laps' totals stay
        // in bmonLaps/bmonRdLaps (the exit summary).
        DRAM_ATTR static unsigned int lastLaps = 0, lastRdLaps = 0;
        LOG(DRAM_STR("bmon: hwm %u/%u laps %u/%u"), bmonWrHwm, bmonRdHwm,
            bmonLaps - lastLaps, bmonRdLaps - lastRdLaps);
        lastLaps = bmonLaps; lastRdLaps = bmonRdLaps;
        // Each maximum's source (bmon.h): the phase core 0 was in, its
        // address, the microseconds since that ring's previous drain; then
        // the drains by depth found (1/2-3/4-7/8-15/16-31/32+).
        static const DRAM_ATTR char phaseNames[PH_COUNT][8] = {
            "loop", "write", "reads", "util", "key", "sec", "irq", "pbi", "fakesio", "poll"};
        const BmonMaxTag &w = bmonWrMaxTag, &r = bmonRdMaxTag;
        LOG(DRAM_STR(" (max w %s %04x %uus, r %s %04x %uus) depths w %u/%u/%u/%u/%u/%u r %u/%u/%u/%u/%u/%u"),
            phaseNames[w.phase < PH_COUNT ? w.phase : 0], (unsigned)w.addr, (unsigned)(w.gapCycles / 240U),
            phaseNames[r.phase < PH_COUNT ? r.phase : 0], (unsigned)r.addr, (unsigned)(r.gapCycles / 240U),
            (unsigned)bmonWrDepths[0], (unsigned)bmonWrDepths[1], (unsigned)bmonWrDepths[2],
            (unsigned)bmonWrDepths[3], (unsigned)bmonWrDepths[4], (unsigned)bmonWrDepths[5],
            (unsigned)bmonRdDepths[0], (unsigned)bmonRdDepths[1], (unsigned)bmonRdDepths[2],
            (unsigned)bmonRdDepths[3], (unsigned)bmonRdDepths[4], (unsigned)bmonRdDepths[5]);
#ifdef FAKE_SIO
        DRAM_ATTR static unsigned int lastFakeLaps = 0, lastFakeRdLaps = 0;
        LOG(DRAM_STR(" (fake %u/%u laps %u/%u)"), bmonFakeWrHwm, bmonFakeRdHwm,
            bmonFakeLaps - lastFakeLaps, bmonFakeRdLaps - lastFakeRdLaps);
        lastFakeLaps = bmonFakeLaps; lastFakeRdLaps = bmonFakeRdLaps;
#endif
        LOG(DRAM_STR("\n"));
#endif  // BMON_DELAY_LOG
        bmonStatsClear();
#ifdef FAKE_SIO
        bmonFakeWrHwm = bmonFakeRdHwm = 0;
#endif
        fflush(stdout);
        if (BUS_ANALYZER && elapsedSec > 12) { 
            LOG("DONE\n");
        }
        fflush(stdout);
    }
    if (config.serialScreenDumpSec > 0 &&
        elapsedSec - lastScreenShot >= config.serialScreenDumpSec) {
        usbConsoleBeforePrint();
        handleSerialInput();
        dumpScreenToSerial('Y');
        fflush(stdout);
        lastScreenShot = elapsedSec;
    }
}

// Halt line: not tested, inferred from the memory probe (user,
// 2026-11-12). The board's halt_ drives PBI READY: the 6502's RDY on an XL
// (a clean pause), but through the PBI->ECI adapter a 130XE's ECI HALT:
// ANTIC's HALT output to the 6502C, which the XE's glue logic also latches
// to time ANTIC's cycles; the ECI has no RDY (docs/memory-autodetect.md,
// "Halt line"). It stops the 6502 and floats its bus: not usable. A test can't tell
// the two apart (both stop), so: no native banks (an XL or 600XL) = usable,
// native banks (an XE) = not. An 800XL with an XE-style RAM upgrade is
// taken for an XE (SRAM-only banks: slower, safe).
DRAM_ATTR int haltLineDetected = -1;   // -1 unprobed, 0 not usable, 1 usable

// The native memory probe (docs/memory-autodetect.md), a sketch: the
// overlay at $DC00 (pbirom.asm) brackets its probe with these two
// commands. Both run with the bus detached (inside handlePbiRequestHot()'s ScopedInterruptEnable),
// so the probe map goes into mmuStateSaved, which enableBus() installs on
// the way out. Results are printed only; nothing is reconfigured yet.
// SIO copies overwrite COPYBUF, so PROBE_BEGIN (sent by PBI_INIT before
// it calls the overlay) loads the overlay afresh from pbiROM[]'s flash image
// every time. The probe runs once per main boot: a later PBI init (an Atari
// RESET under a running main) skips it, the map it set up still in place.
DRAM_ATTR bool memProbeActive = false;    // mmuOnChange() leaves the banks alone
DRAM_ATTR int memProbeTopKb = -1;         // native RAM top (16, 48 ...), -1 unprobed
DRAM_ATTR int memProbeNativeBanks = 0;    // distinct native 16K banks at $4000
static MmuState *memProbeSaved = nullptr; // the real map, during the probe

#ifdef CSIM
// csim's coarse main reboot: globals carry over, but setup() builds the
// boot map afresh, so the next PBI init probes again, as on a real boot.
void memProbeForget() {
    memProbeTopKb = -1;
    memProbeNativeBanks = 0;
    haltLineDetected = -1;
}
#endif

static void memProbeBegin() {
    if (memProbeSaved == nullptr)
        memProbeSaved = (MmuState *)heap_caps_malloc(sizeof(MmuState), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (memProbeSaved == nullptr) {
        LOG("memory probe: no RAM for the saved map; not probing\n");
        return;
    }
    memProbeSaved->safeCopy(mmuStateSaved);
    // Board RAM stays at $0000-$3FFF, and $C000-$FFFF (OS ROM, I/O, this
    // PBI window) as it is. $4000-$BFFF goes to the dummy block: no
    // extSel_, so native RAM, if any, answers. Core 1 picks $4000 from
    // extBanks[] and $8000 from basicEnL1BlockMux[]/cartBanks[], so those
    // go too.
    L1Block *const d = (L1Block *)&dummyL1Block;
    mmuStateSaved.l1Blocks[l1Block40] = d;
    mmuStateSaved.l1Blocks[l1Block80] = d;
    for (auto &b : mmuStateSaved.extBanks) b = d;
    for (auto &b : mmuStateSaved.basicEnL1BlockMux) b = d;
    for (auto &b : mmuStateSaved.cartBanks) b = d;
    memProbeActive = true;
}

// AUTO memory (docs/memory-autodetect.md), from the probe's findings, at
// PROBE_REPORT: the bus is detached, so everything lands in mmuStateSaved
// (and the shared L1Blocks), which enableBus() installs on the way out.
//  1. Base RAM: native RAM to 48K or more: free the boot map's pieces above
//     minBaseRam (keeping $D800-$DFFF, as a 2K boot has); otherwise (a
//     600XL) keep all 64K.
//  2. Extended banks: ExtBankPool AUTO with an SRAM budget that leaves
//     minFreeSram of internal RAM free, the halt line and the native banks.
//  3. The halt line: config.haltAvailable, halt_ in pinReleaseMask and the
//     PORTB-write halt follow the probe.
static void autoMemConfig(int minBaseRam, int minFreeSram) {
    const bool halt = haltLineDetected == 1;
    if (memProbeTopKb >= 48 && minBaseRam < 64 * 1024) {
        mmuFreeUnmapBaseRam(minBaseRam, 0xd7ff);
        mmuFreeUnmapBaseRam(0xe000, 0xffff);
        baseMemSz = minBaseRam;
    }
    const int freeSram = (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    // The bank blocks come out of internal RAM after the banks:
    // mmuBuildBankBlocks() gives each mapped bank select its own L1Block
    // (768 bytes; core 1 hot data), so reserve them first: otherwise up to
    // ~12 KB of minFreeSram goes to them. The count is the plan's for the
    // largest budget, an upper bound: with the halt line and PSRAM every
    // budget above 0 maps the same selects; without them (all banks in
    // SRAM) a smaller budget may map fewer, and this over-reserves a little.
    const bool psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >= size_t(13 * 16 * 1024);
    const ExtMemAutoPlan worst = extMemPlanAuto(16, halt, psram, memProbeNativeBanks);
    int mappedSelects = 0;
    for (int b : worst.premap) mappedSelects += b >= 0;
    const int blockCost = mappedSelects * (int)sizeof(L1Block);
    const int spareSram = freeSram - minFreeSram - blockCost;
    int budget = spareSram > 0 ? spareSram / (16 * 1024) : 0;
    // A bank needs 16K in one piece: back off if the heap can't give them.
    while (!extMem.init(16, budget, ExtBankPool::AUTO, halt, memProbeNativeBanks) && budget > 0)
        budget--;
    mmuBuildBankBlocks(*(MmuState *)&mmuStateSaved);
    config.haltAvailable = halt;
    if (halt) mmuState.pinReleaseMask &= bus.halt_.maskInverse;
    else      mmuState.pinReleaseMask |= bus.halt_.mask;
    mmuSetPortbHalt(halt);
    LOG("AUTO memory: base RAM %dK, %d SRAM bank budget (%d free, keeping %d, bank blocks %d), halt line %s; "
           "internal RAM free now %d\n", baseMemSz / 1024, budget, freeSram, minFreeSram, blockCost,
           halt ? "used" : "absent", (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}

// A warm restart (bootAtariSetup()): the probe's results are the machine's,
// so PBI_INIT skips the probe (RES_FLAG_PROBE_SKIP) and its AUTO memory
// with it: apply it here instead, from what the first boot's probe found.
// Nothing before the first probe.
void memProbeReapply() {
    if (config.autoMem && memProbeTopKb >= 0)
        autoMemConfig(config.autoMinBaseRam, config.autoMinFreeSram);
}

static void memProbeReport() {
    const uint8_t *ram = (const uint8_t *)&pbiROM[PBIROM_PROBE_RAM - 0xd800];
    const uint8_t *banks = (const uint8_t *)&pbiROM[PBIROM_PROBE_BANKS - 0xd800];
    if (!memProbeActive) {
        LOG("memory probe: report without a probe map; ignored\n");
        return;
    }
    // Native RAM: the 1 KB blocks above $4000 that held both patterns.
    // Reported in two short lines: a burst of long lines here (the bank
    // groups) never reached the hardware console.
    int topKb = 16;
    while (topKb < 48 && ram[topKb - 16]) topKb++;
    char map[33];
    for (int i = 0; i < 32; i++) map[i] = ram[i] ? 'R' : '.';
    map[32] = 0;
    memProbeTopKb = topKb;
    memProbeNativeBanks = 0;
    if (ram[0]) {
        // Distinct native banks: the readbacks under the CPU-bank PORTB
        // values (bit 4 low; bit 7 high, self-test off) that aren't main
        // memory's (read under bit 4 high).
        const uint8_t mainSig = banks[32 | 0b00100];
        bool seen[256] = {};
        for (int v = 32; v < 64; v++)
            if ((v & 0b00100) == 0 && banks[v] != mainSig && !seen[banks[v]]) {
                seen[banks[v]] = true;
                memProbeNativeBanks++;
            }
    }
    haltLineDetected = memProbeNativeBanks == 0 ? 1 : 0;
    LOG("memory probe: RAM to %dK (%s), %d native banks: %s, halt %s\n", topKb, map,
           memProbeNativeBanks, memProbeNativeBanks ? "an XE" : "an XL",
           haltLineDetected ? "usable" : "not usable (ECI)");
    fflush(stdout);
    delay(20);   // these lines were lost on the hardware console without it
    LOG("memory probe: $4000 under PORTB (v<<2)|3, v=32..63:");
    for (int v = 32; v < 64; v++) LOG(" %02x", banks[v]);
    LOG("\n");
    fflush(stdout);
    delay(20);
    mmuStateSaved.safeCopy(*memProbeSaved);
    heap_caps_free(memProbeSaved);
    memProbeSaved = nullptr;
    memProbeActive = false;
    if (config.autoMem)
        autoMemConfig(config.autoMinBaseRam, config.autoMinFreeSram);
}

// The PBI request's cold part: handlePbiRequestHot() calls it with the bus
// detached (its ScopedInterruptEnable), interrupts on, so it lives in
// flash and may call anything. It returns before the bus is re-attached.
void safeRebootParked();   // main.cpp
extern volatile int rebootRequested;   // below

#if defined(WARM_RESTART) && WARM_RESTART
void warmHeapWatch(int cmd);   // main.cpp: the heap checked at every cold call
#endif
__attribute__((noinline)) int handlePbiRequestCold(PbiIocb *pbiRequest) {
#if defined(WARM_RESTART) && WARM_RESTART
    warmHeapWatch(pbiRequest->cmd);
#endif
    //if (config.haltAvailable == false) pinReleaseMask |= bus.halt_.mask;
    //busyWait6502Ticks(5000);  // why does this cause immediate 13.8sec stackprog timeouts?
    if (pbiRequest->cmd == PBICMD_PROBE_BEGIN) {   // before the screen mapping below:
                                                   // SAVMSC isn't set up at PBI init
        mmuLoadPbiRom(PBIROM_PROBE_OVERLAY - PBIROM_BASE);
        if (!config.autoMem || memProbeTopKb >= 0)
            return RES_FLAG_COMPLETE | RES_FLAG_PROBE_SKIP;   // PBI_INIT skips the overlay
        memProbeBegin();
        return RES_FLAG_COMPLETE;
    }
    if (pbiRequest->cmd == PBICMD_PROBE_REPORT) {
        memProbeReport();
        return RES_FLAG_COMPLETE;
    }
 
    // only do this once, don't try and re-map and follow screen mem around if it moves
    DRAM_ATTR static bool screenMemMapped = false;
    if (!screenMemMapped) { 
        int savmsc = (atariRam[89] << 8) + atariRam[88];
        int len = 20 * 40;
        if (mmuCheckRangeMapped(mmuStateSaved, savmsc, len) == NULL) {
            int numPages = pageNr(savmsc + len) - pageNr(savmsc) + 1;
            if (screenMem == NULL) { 
                // TODO: Consider PSRAM for this Atari screen-memory copy buffer to save internal SRAM.
                screenMem = (uint8_t *)heap_caps_malloc(numPages * pageSize, MALLOC_CAP_INTERNAL);
                assert(screenMem != NULL);
            }
            if(!pbiCopyAndMapPagesIntoBasemem(pbiRequest, pageNr(savmsc), numPages, screenMem))
                return RES_FLAG_NEED_COPYIN;
        }
        screenMemMapped = true;
        atariCart.initMmuBlocks(); // TODO HACK copy the changed ram mappings into the cart banks
    }

    //ScopedPrintStructLog ps(pbiRequest);
    if (structLogs) structLogs->pbi.add(*pbiRequest);
    handleSerialIO(pbiRequest);

    uint8_t iocbNumber = pbiRequest->x / sizeof(AtariIOCB);
    AtariIOCB *iocb = atariMem.ziocb;
    //pbiRequest->y = 1; // assume success
    //pbiRequest->carry = 0; // assume fail 
    if (pbiRequest->cmd == 1) { // open
        pbiRequest->y = 1; // assume success
        pbiRequest->carry = 0; // assume fail 
        bool openSucceeded = cioFiles->open(pbiRequest, iocb, iocbNumber);
        if ((pbiRequest->result & RES_FLAG_NEED_COPYIN) != 0) {
            return RES_FLAG_NEED_COPYIN;
        }
        if (openSucceeded) {
            pbiRequest->carry = 1;
        } else {
            pbiRequest->carry = 0;
        }
        if (config.fakeCio) {
            ioCount++;
            lastIoSec = elapsedSec;
        }
    } else if (pbiRequest->cmd == 2) { // close
        pbiRequest->y = 1; 
        cioFiles->close(pbiRequest, iocbNumber);
        if ((pbiRequest->result & RES_FLAG_NEED_COPYIN) != 0)
            return RES_FLAG_NEED_COPYIN;
        pbiRequest->carry = 1; 
        if (config.fakeCio) {
            ioCount++;
            lastIoSec = elapsedSec;
        }
    } else if (pbiRequest->cmd == 3) { // get
        pbiRequest->y = 1; 
        int c = cioFiles->get(pbiRequest, iocbNumber);
        if ((pbiRequest->result & RES_FLAG_NEED_COPYIN) != 0)
            return RES_FLAG_NEED_COPYIN;
        if (c < 0) 
            pbiRequest->y = 136;
        else
            pbiRequest->a = c; 
        pbiRequest->carry = 1; 
    } else if (pbiRequest->cmd == 4) { // put
        pbiRequest->y = 1; 
        if (!cioFiles->put(pbiRequest, iocbNumber, pbiRequest->a))
            pbiRequest->y = 136;
        if ((pbiRequest->result & RES_FLAG_NEED_COPYIN) != 0)
            return RES_FLAG_NEED_COPYIN;
        pbiRequest->carry = 1; 
    } else if (pbiRequest->cmd == 5) { // status 
        pbiRequest->y = 1; 
        pbiRequest->carry = 0; // assume fail 
    } else if (pbiRequest->cmd == 6) { // special 
        pbiRequest->y = 1; 
        pbiRequest->carry = 0; // assume fail 
    } else if (pbiRequest->cmd == 7) { // low level io, see DCB
        SCOPED_BLINK_LED(20,0,0);
        pbiRequest->y = 1; 
        pbiRequest->carry = 0; // assume fail 
        AtariDCB *dcb = atariMem.dcb;
        uint16_t addr = (((uint16_t)dcb->DBUFHI) << 8) | dcb->DBUFLO;
        int sector = (((uint16_t)dcb->DAUX2) << 8) | dcb->DAUX1;
        if (structLogs) structLogs->dcb.add(*dcb);
        if (0) { 
            LOG(DRAM_STR("DCB: "));
            StructLog<AtariDCB>::printEntry(*dcb);
            fflush(stdout);
        }
#ifdef CSIM
        const int ideResult = handlePbiAptDcb(pbiRequest, dcb);
        // TODO: handle immediate failout with NEED_COPYIN
        if (ideResult >= 0) {
            lastIoSec = elapsedSec;
            ioCount++;
            return ideResult;
        }
#endif
        if (dcb->DDEVIC == 0x31 && dcb->DUNIT >= 1 && dcb->DUNIT < 9) {  // Device D1:
            DiskImage *disk = sio.disk(dcb->DUNIT - 1); 
            lastIoSec = elapsedSec;
            ioCount++;
            if (disk == NULL || disk->valid() == false) { 
                pbiRequest->carry = 0;
                dcb->DSTATS = 0x8A;
                return RES_FLAG_COMPLETE;
            }
            int sectorSize = disk->sectorSize();
            int dbyt = (dcb->DBYTHI << 8) + dcb->DBYTLO;
            // The data goes through sioStage, scattered to or gathered from
            // the 6502's buffer wherever and however much of it the board
            // maps (pbiScatter()/pbiGather(), pbi.h): direct for the mapped
            // runs, COPYBUF for the rest.
            static DRAM_ATTR uint8_t sioStage[512];
            if (dbyt > (int)sizeof(sioStage)) {
                dcb->DSTATS = 0;   // bigger than any sector
                pbiRequest->carry = 0;
                return RES_FLAG_COMPLETE;
            }
            bool allCopied = false;
#ifdef CSIM
            // for csim code coverage, send half the IOs whole through COPYBUF
            static bool alternate = false;
            allCopied = alternate;
            alternate = !alternate;
#endif

            if (dcb->DCOMND == 0x53) { // SIO status command
                // drive status https://www.atarimax.com/jindroush.atari.org/asio.html
                sioStage[0] = (sectorSize != 128) ? 0x20 : 0x00; // bit 0 = frame err, 1 = cksum err, wr err, wr prot, motor on, sect size, unused, med density  
                sioStage[1] = 0xff; // inverted bits: busy, DRQ, data lost, crc err, record not found, head loaded, write pro, not ready 
                sioStage[2] = 0xff; // timeout for format 
                sioStage[3] = 0xff; // copy of wd
                dcb->DSTATS = 0x1;
                pbiRequest->carry = 1;
                return pbiScatter(mmuStateSaved, pbiRequest, addr, 4, sioStage, allCopied);
            }
            
            // The common case: the whole sector is one contiguous mapped run
            // (and no copy-in is pending, which would win): the disk image
            // reads or writes the 6502's buffer in place, no sioStage.
            const int bytes = disk->specificSectorSize(sector);
            uint8_t *direct = nullptr;
            if (!allCopied && (pbiRequest->req & REQ_FLAG_COPYIN) == 0 && dbyt == bytes && dbyt > 0)
                direct = mmuCheckRangeMapped(mmuStateSaved, addr, dbyt);

            if (dcb->DCOMND == 0x52 || dcb->DCOMND == 0xd2) {  // READ sector
                if (direct != nullptr) {
                    if (disk->read(direct, sector) != (size_t)bytes) {
                        dcb->DSTATS = 0;
                        pbiRequest->carry = 0;
                        return RES_FLAG_COMPLETE;
                    }
                    sioNote(mmuStateSaved, dcb->DUNIT, dcb->DCOMND, sector, addr, dbyt, false, false, direct);
                    dcb->DSTATS = 0x1;
                    pbiRequest->carry = 1;
                    return RES_FLAG_COMPLETE;
                }
                if (bytes > (int)sizeof(sioStage) || disk->read(sioStage, sector) != (size_t)bytes) {
                    dcb->DSTATS = 0;   // as a failed write: no garbage sector
                    pbiRequest->carry = 0;
                    return RES_FLAG_COMPLETE;
                }
                dcb->DSTATS = 0x1;
                pbiRequest->carry = 1;
                const int scattered = pbiScatter(mmuStateSaved, pbiRequest, addr, dbyt, sioStage, allCopied);
                sioNote(mmuStateSaved, dcb->DUNIT, dcb->DCOMND, sector, addr, dbyt, false,
                        scattered == RES_FLAG_COPYOUT, sioStage);
                return scattered;
            }
            if (dcb->DCOMND == 0x50 || dcb->DCOMND == 0xd0 || dcb->DCOMND == 0x57) {  // WRITE sector (ignore verify)
                uint8_t *from = direct;
                if (from == nullptr) {
                    // A short DBYT writes zeros past it, not the last I/O's bytes.
                    memset(sioStage + dbyt, 0, sizeof(sioStage) - dbyt);
                    if (!pbiGather(mmuStateSaved, pbiRequest, addr, dbyt, sioStage, allCopied))
                        return RES_FLAG_NEED_COPYIN;
                    from = sioStage;
                }
                sioNote(mmuStateSaved, dcb->DUNIT, dcb->DCOMND, sector, addr, dbyt, true,
                        allCopied || (pbiRequest->req & REQ_FLAG_COPYIN) != 0, from);
                int writeResult = disk->write(from, sector);
                if (writeResult < 0) {
                    dcb->DSTATS = 0;
                    pbiRequest->carry = 0;
                    return RES_FLAG_COMPLETE;
                }
                dcb->DSTATS = 0x1;
                pbiRequest->carry = 1;
                return RES_FLAG_COMPLETE;
            }
            if (dcb->DCOMND == 0x3f) {  // get hi-speed capabilities
                dcb->DSTATS = 0x1;
                pbiRequest->carry = 1;
                sioStage[0] = 0x28;
                return pbiScatter(mmuStateSaved, pbiRequest, addr, 1, sioStage, allCopied);
            }
            if (dcb->DCOMND == 0x48) {  // HAPPY command
                dcb->DSTATS = 0x1;
                pbiRequest->carry = 1;
            }
            if (dcb->DCOMND == 0x4e) {  // read percom block
                struct PercomBlock {
                    uint8_t tracks;
                    uint8_t stepRate;
                    uint8_t secPerTrkHi;
                    uint8_t secPerTrkLo;
                    uint8_t sides;
                    uint8_t mfm;
                    uint8_t bytesPerSectorHi;
                    uint8_t bytesPerSectorLo;
                    uint8_t driveOnline;
                    uint8_t unused[3];
                };
                PercomBlock *percom = (PercomBlock *)sioStage;
                int sectors = disk->sectorCount();
                percom->tracks = 1;
                percom->stepRate = 3;
                percom->secPerTrkHi = sectors >> 8;
                percom->secPerTrkLo = sectors & 0xff;
                percom->sides = 1;
                percom->mfm = 4;
                percom->bytesPerSectorHi = sectorSize >> 8;
                percom->bytesPerSectorLo = sectorSize & 0xff;
                percom->driveOnline = 0xff;
                percom->unused[0] = percom->unused[1] = percom->unused[2] = 0;
                dcb->DSTATS = 0x1;
                pbiRequest->carry = 1;  
                return pbiScatter(mmuStateSaved, pbiRequest, addr,
                                  dbyt < (int)sizeof(PercomBlock) ? dbyt : (int)sizeof(PercomBlock), sioStage,
                                  allCopied);
            }
            if (dcb->DCOMND == 0x4f) {  // write percom block
                if (!pbiGather(mmuStateSaved, pbiRequest, addr, dbyt, sioStage, allCopied))
                    return RES_FLAG_NEED_COPYIN;
                dcb->DSTATS = 0x1;
                pbiRequest->carry = 1;
            }
        }
    } else if (pbiRequest->cmd == 8) { // IRQ
        clearInterrupt();
        pbiInterruptCount++;
        SCOPED_BLINK_LED(0,0,20);
        if (wifiInitialized || (config.wifiConnectDelay > 0 && elapsedSec > config.wifiConnectDelay))
            wifiRun();
        if (screenshotRequested) {   // the Sidecar's SetFlags Screenshot
            screenshotRequested = 0;
            screenshotToSidecar();
        }
        if (rebootRequested)   // requestSafeReboot(): never returns
            safeRebootParked();


#if CONFIG_A8BB_SYSMONITOR
    } else if (pbiRequest->cmd == 11) { // system monitor
        SCOPED_BLINK_LED(0,20,0);
        sysMonitorRequested = 0;
        sysMonitor->pbi(pbiRequest);
        sysMonitor->runColdWork();   // e.g. a cartridge change: we're cold here
#endif
    } else  if (pbiRequest->cmd == 20) {
#if 0 
        uint32_t stsc = XTHAL_GET_CCOUNT();
        for(int i = 0; i < 4 * 1024; i++) 
            psram[i] = *((uint32_t *)&atariRam[i * 4]);
        for(int i = 0; i < 4 * 1024; i++) 
            *((uint32_t *)&atariRam[i * 4]) = psram[i];
        int elapsed = XTHAL_GET_CCOUNT() - stsc;
        LOG("%d ticks to copy 16KB twice\n", elapsed);
        yield();
#endif
    } else if (pbiRequest->cmd == PBICMD_SET_MONITOR_BOOT) {
        config.cartImage = "/SDX450_maxflash1.car.gz";
        config.save();
        openCartImage(config.cartImage);
        mmuOnChange(/*force==*/true);
    }
    return RES_FLAG_COMPLETE;
}

DRAM_ATTR int enableBusInTicks = 0;
// IRQs finished hot (2026-12-13): the periodic PBI interrupt (INTERRUPT_HZ)
// goes cold only when its cold work is waiting: a safe reboot, a screenshot,
// main's own WiFi. Otherwise it is
// cleared and completed hot, without the detach-safe reissue: a detach
// shows ANTIC the Atari's own RAM, where what main wrote itself (disk
// sectors) and serves alone (cartridges, its banks) isn't: glitches 5 times
// a second on quick-pick screens (.6, the user).
static IRAM_ATTR bool irqNeedsCold() {
#if CONFIG_A8BB_WIFI
    if (config.enableWifi) return true;
#endif
    return rebootRequested || screenshotRequested;
}
PbiIocb *lastPbiReq;
DRAM_ATTR int requestLeaveHalted = 0;
// A safe reboot (main.cpp's requestSafeReboot()): the next IRQ call
// reboots main from the cold handler, the 6502 parked in its own RAM.
DRAM_ATTR volatile int rebootRequested = 0;
DRAM_ATTR volatile int warmRestartPending = 0;   // safeRebootParked() -> threadFunc()'s warmRestart()

#ifdef ATARI800_SIM
extern "C" CORE0_HOTSPOTS_ATTR void handlePbiRequestHot(PbiIocb *pbiRequest) {
#else
CORE0_HOTSPOTS_ATTR void handlePbiRequestHot(PbiIocb *pbiRequest) {
#endif
    CORE0_PHASE(PH_PBI, 0);

    pbiRequest->result = 0;
    // NMIEN for the driver to restore on return (it masked NMIs through the
    // mirror $D41E): the program's last write to $D40E, which core 1 keeps
    // in d000Write. NMIEN is write-only and the OS has no shadow of it.
    pbiRequest->nmien = d000Write[0x40e];
    if (diskRotatePending) {   // the idle disk swap (hostSio.h)
        diskRotatePending = false;
        rotateDrives();
    }
#if A8BB_SIDECAR
#if A8BB_SIDECAR_LOOPBACK
    sidecarHost.probe(5000); // simulate overhead of offloaded pbi call
#else
    // Requests for the Sidecar's drives go to sidecarHost instead of
    // handlePbiRequestCold() (below).
    if (sidecarHost.checkPbiRequestHook(pbiRequest)) {
        pbiRequest->result |= sidecarHost.handlePbiRequest(pbiRequest);
        // PROFILE_MODE=GPIO: sample the live bus right after the Sidecar
        // call, still before the 6502 is released (req is still set).
        PROFILE_BUS();
        bmonDropWrites(kDropPbiSidecar);   // the driver's polling: no writes expected
        pbiRequest->req = 0;
        return;
    }
#endif
#endif

    // Investigating halting the cpu instead of the stack-prog wait scheme
    // so far doens't work.
    
    // Assume pbi commands are always issued with the 6502 ready for a bus detach
    //pbiRequest->req = 0x2;

    //if (needSafeWait(pbiRequest))
    //    return;
//#define HALT_6502
#ifdef HALT_6502
    halt6502();
    //resume6502();
#endif
    // PROFILE_MODE=GPIO: sample the live bus before ScopedInterruptEnable
    // detaches it; the 6502 is in the stack-resident wait loop, so the
    // sample sees board and native cycles both.
    PROFILE_BUS();
    // The console stream (consoleScreen.h): the screen's new text, the
    // telnet client's keys. Hot, either way the IRQ goes: the 6502 waits in
    // the driver, and the live map is still in.
    if (pbiRequest->cmd == 8) {
        consoleScreenHot();
#if A8BB_LOG_VIA_SIDECAR
        // A held log route (a stalled Sidecar): its retry, once a second.
        if (a8logSidecarHeld())
            sidecarHost.logRetry(false);
#endif
    }
    if (pbiRequest->cmd == 8 && !irqNeedsCold()) {   // an IRQ with no cold work: done hot
        clearInterrupt();
        pbiInterruptCount++;
        pbiIrqHot++;
        pbiRequest->result |= RES_FLAG_COMPLETE;
#if A8BB_LOG_VIA_SIDECAR
        ioStatusLineHot();   // the io: line, though nothing goes cold
#endif
    } else if (!needSafeWait(pbiRequest)) {   // else it asks for a detach-safe reissue
        // Detach, run the cold part from flash, re-attach (the destructor),
        // all from here: the code on either side of the detach is IRAM.
        ScopedInterruptEnable intEn;
        pbiRequest->result |= handlePbiRequestCold(pbiRequest);
    }

#if CONFIG_A8BB_SYSMONITOR
    if (pbiRequest->consol == 1 || pbiRequest->kbcode == 0xe5 || sysMonitorRequested)  {
        pbiRequest->result |= RES_FLAG_MONITOR;
    }
#endif
#ifdef HALT_6502
    busyWait6502Ticks(100);
    resume6502();
    busyWait6502Ticks(5);
#endif
#if defined(WARM_RESTART) && WARM_RESTART
    if (warmRestartPending) {   // safeRebootParked(): the 6502 stays in the stack wait for the rebuild
        bmonDropWrites(kDropPbiEnd);
        bmonRdTail = bmonRdHead;
        pbiRequest->req = 0;
        return;
    }
#endif
    bmonDropWrites(kDropPbiEnd);
    if ((pbiRequest->req & REQ_FLAG_STACKWAIT) != 0) {
        // The 6502 is in the stack program (SAFE_WAIT, pbirom.asm): the
        // request was its store at $0100. It spins on a BCS (D5-proof bytes)
        // until we write an RTS over it.
        constexpr uint16_t stackLoop =
            0x100 + (PBIROM_stack_res_loop - PBIROM_stack_res_wait);
#if !defined(CSIM) || defined(CSIM_BUS_CYCLE)   // csim's default mode: no bus cycles
        // First see it there: fetches of the BCS in the read ring (which
        // has no refresh cycles), counted from now, so nothing from before
        // or during the detach counts. None in 1 s: the 6502 is wedged
        // somewhere (a corrupted fetch): -3. The loop writes nothing.
        static constexpr DRAM_ATTR uint32_t sprogTimeout = 240000000;
        static constexpr int kStackLoopReads = 4;
        const uint32_t startTsc = XTHAL_GET_CCOUNT();
        int seen = 0;
        bmonRdTail = bmonRdHead;
        while (seen < kStackLoopReads) {
            CSIM_HOOK();
            bmonDropWrites(kDropStackWait);   // writes: none expected (counted if halting)
            // Warning: this is a core0 ifetch hotspot, with a hand-tuned loop delay.
#pragma GCC unroll 8
            for (int poll = 0; poll < 8 && bmonRdHead == bmonRdTail; ++poll) {
                loopNezDelay(33);   // 30 passes + setup
            }
            const unsigned int head = bmonRdHead;
            if (head - bmonRdTail > bmonRdArraySz) bmonRdTail = head - bmonRdArraySz;   // lapped
            for (; bmonRdTail != head && seen < kStackLoopReads; bmonRdTail++) {
                const uint32_t r0 = bmonRdArray[bmonRdTail & bmonRdArraySzMask].r0 >> bmonR0Shift;
                seen += r0ToAddr(r0) == stackLoop;
            }
            if (XTHAL_GET_CCOUNT() - startTsc > sprogTimeout) {
                CORE0_EXIT_HOT(1, "-3 stackprog timeout");
                return; // main loop will exit
            }
        }
        bmonDropWrites(kDropStackWait);
#endif
        pbiRequest->req = 0;
        bmonRdTail = bmonRdHead;   // the request's reads (the driver, the stack loop): none matter
        atariRam[stackLoop] = 0x60;   // RTS over the BCS
        bmonRdLastDrain = XTHAL_GET_CCOUNT();
        haltObserve(bmonHead, bmonRdLastDrain);   // the 6502 runs from here: a halt's latency counts from it
    } else { 
        bmonDropWrites(kDropPbiNoWait);
        bmonRdTail = bmonRdHead;
        pbiRequest->req = 0;
    }
#ifdef HALT_6502
//    busyWait6502Ticks(100);
//    resume6502();
//    busyWait6502Ticks(5);
#endif
}
