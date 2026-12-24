#ifdef CSIM
#include "csim.h"
#endif
#ifndef CSIM
#include "soc/usb_serial_jtag_reg.h"   // refresh_ on GPIO19: USB pad off
#endif

#pragma GCC optimize("Ofast")
#include "a8log.h"
#include "a8log_host.h"
#include "dieTemp.h"   // the die temperature, at boot and in the exit report (cold)
#include <esp_intr_alloc.h>
#include <rtc_wdt.h>
#include <esp_task_wdt.h>
#include <esp_task.h>
#include <esp_async_memcpy.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/timer_group_struct.h"
#include "soc/timer_group_reg.h"
#include "soc/io_mux_reg.h"
#ifndef CSIM
#include "soc/rtc_cntl_reg.h"   // pad hold across main's restart (RESTART_PAD_HOLD)
#endif
#include "soc/gpio_reg.h"
#include "soc/gpio_sig_map.h"
#include <rtc_wdt.h>
#include <hal/cache_hal.h>
#include <hal/cache_ll.h>
#include <xtensa/core-macros.h>
#include <xtensa/hal.h>
#include <xtensa_timer.h>
#include <xtensa_rtos.h>
#include "rom/ets_sys.h"
#include "soc/dport_access.h"
#include "soc/system_reg.h"
#ifndef CSIM
#include "esp_cpu.h"   // esp_cpu_get_core_id(), for __wrap_esp_panic_handler
#ifndef CSIM
#include "soc/assist_debug_reg.h"         // core 1's PC record, for a hang
#include "xtensa/xtruntime.h"              // _xtos_set_exception_handler (ROM): core 1's faults
#endif
#include "heap_memory_layout.h"   // SOC_RESERVE_MEMORY_REGION
#include "esp_heap_caps_init.h"   // heap_caps_add_region
#include "esp_system.h"   // esp_reset_reason(), for ROM_BOOT_PROBE=2
#include "esp_random.h"   // esp_random(): HALT_HOLD_DMA_OFF=2
#include "esp_memory_utils.h"   // esp_ptr_internal(), for structLogs
#endif
#include "esp_partition.h"
#include "esp_spiffs.h"
#include "esp_mac.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#ifndef CSIM
// registered_heaps (logHeapInfo()). heap_t's layout as the heap component
// compiles it: its CMakeLists passes -DMULTI_HEAP_FREERTOS (the lock type).
#define MULTI_HEAP_FREERTOS
#include "heap_private.h"
#endif
#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"
#include <deque>
#include <functional>
#include <algorithm>
#include <inttypes.h>
#include <strings.h>
#include "soc/soc_caps.h"

#ifdef ATARI800_SIM
extern "C" uint8_t MEMORY_mem[65538];
#endif


#if !defined(CSIM) && CONFIG_FREERTOS_UNICORE != 1
#error Arduino idf core must be compiled with CONFIG_FREERTOS_UNICORE=y and CONFIG_ESP_INT_WDT=n
#endif

#include <new>   // placement new, for structLogs
#include <vector>
#include <string>
using std::vector;
using std::string;
#include "ascii2keypress.h"
#include "pinDefs.h"
#include "main.h"
#include "boardSelftest.h"
#include "fakeBus.h"
#ifndef ARDUINO
#include "arduinoLite.h"
#endif

#include "asmDefs.h"
#include "extMem.h"
#include "util.h" 
#include "hotCacheTrap.h"
#if A8BB_HOT_CACHE_TRAP
#include "esp32s3/rom/cache.h"
static DRAM_ATTR uint32_t hotCacheAutoloadI, hotCacheAutoloadD;
static DRAM_ATTR bool hotCacheSuspended;
IRAM_ATTR __attribute__((noinline)) void hotCacheSuspend() {
    if (hotCacheSuspended) return;
    hotCacheAutoloadD = Cache_Suspend_DCache();
    hotCacheAutoloadI = Cache_Suspend_ICache();
    hotCacheSuspended = true;
}
IRAM_ATTR __attribute__((noinline)) bool hotCacheResume() {
    if (!hotCacheSuspended) return false;
    Cache_Resume_ICache(hotCacheAutoloadI);
    Cache_Resume_DCache(hotCacheAutoloadD);
    hotCacheSuspended = false;
    return true;
}
void core0Loop();
// core0Loop() with the caches suspended, from IRAM: the suspend can't
// return into threadFunc() (flash), nor can core0Loop() return there
// before the resume.
static IRAM_ATTR __attribute__((noinline)) void core0LoopCacheTrapped() {
    hotCacheSuspend();
    core0Loop();
    hotCacheResume();
}
#endif
#include "screenshot.h"

// The sled: main's startup under an Atari that may already be running
// (sledRun(), core0Loop()'s start; the default since 2026-11-27, was
// -DSLED_TEST=1). Every build with a real 6502: not FAKE_CLOCK (no 6502)
// nor csim's default mode (no bus cycles), which go straight to the map.
#if !defined(FAKE_CLOCK) && (!defined(CSIM) || defined(CSIM_BUS_CYCLE))
#define A8BB_SLED 1
#else
#define A8BB_SLED 0
#endif
#include <time.h>   // libsmb2's headers use time_t without including it
#include "smb2.h"
#include "libsmb2.h"
#include "libsmb2-raw.h"
#include "hostSio.h"
#include "consoleScreen.h"
#include "diskFlash.h"
#include "diskStitch.h"
#include "procFsNodes.h"
#include "cartridge.h"
#include "sysMonitor.h"
#include "sysConfig.h"
#include <fcntl.h>   // SysConfig::save()
#include <unistd.h>
#include "led.h"
#include "pbi.h"
#include "sfmt.h"
#include "const.h"
#include "bmon.h"
#include "mmu.h"
#include "profile.h"
#include "led.h"
#include "log.h"
#include "cio.h"
#include "hwType.h"
#include "sidecarHost.h"
#include "sidecar.h"   // SidecarSampleAction, SidecarSystemFlag (also without the Sidecar)
#include "fakeSio.h"
#include "hotData.h"


void sidecarSampling(SidecarSampleAction action, uint8_t category);   // below
void sidecarSystemFlags(uint32_t set, uint32_t clear);               // below
static bool noDrivesConfigured() {
    for (const auto &d : config.diskSpec) if (!d.empty()) return false;
    return true;
}
void raiseInterrupt();                                               // below
extern volatile int rebootRequested;      // pbi.cpp
extern volatile int warmRestartPending;   // pbi.cpp: a warm restart in place of the reset (WARM_RESTART)
#if defined(WARM_RESTART) && WARM_RESTART
DRAM_ATTR static uint32_t rebootFlagsTaken = 0;   // the Sidecar's Reboot flags main took (WARM_RESTART's log)
extern int bootStartSec;   // below
#endif
#ifdef CSIM
void csim_main_reboot_request();          // csim_atari_reset.cpp: main's reboot, as its EN
#endif

// A safe reboot of main under a running Atari. From the Sidecar's SetFlags
// Reboot: the next IRQ call into the PBI handler (raiseInterrupt()) goes
// cold, as every IRQ call does (the detach-safe reissue), and there, with
// the bus detached and the 6502 in the stack-resident wait in its own page
// 1 (SAFE_WAIT, pbirom.asm: interrupts masked, NMIs off), main reboots
// (safeRebootParked()) instead of returning. Main's next boot catches the
// 6502 in that loop (the sled) and cold-starts it.
IRAM_ATTR void requestSafeReboot() {
    rebootRequested = 1;
    raiseInterrupt();
}
#if defined(BOOT_BUS_PROBE) && BOOT_BUS_PROBE && !defined(CSIM)   // -DBOOT_BUS_PROBE=1
// The bus, sampled by core 0 while it's cold (core 1 not started or
// stopped): is the 6502 alive? A parked 6502 loops (since 2026-11-27 on
// BCS *, reads only: the stack wait at $0104, the sled test's at $3000);
// a wedged one reads elsewhere (the pool's standalone soak reboots:
// $7FFF/$00FF). Counts write cycles (phi2 high with R/W low, counted once per
// cycle) and keeps the last few addresses read and written. busProbeTake()
// samples; busProbeLog() prints (cold). The pre-restart probe goes in RTC
// memory (a software restart keeps it) and is printed at the next boot.
struct BusProbe {
    uint32_t magic;
    char where[24];
    uint32_t samples, cycles, writes;
    uint32_t haltLow, mpdLow, extSelLow, irqLow, gpio48Low;   // samples with the line low
    uint16_t wr[8], rd[8];
};
static constexpr uint32_t kBusProbeMagic = 0xb0b5a8e1;
static RTC_NOINIT_ATTR BusProbe busProbeRestart;
static inline uint16_t busProbeAddr(uint32_t in0) {
    return r0ToAddr(in0);
}
static void busProbeTake(BusProbe &p, const char *where, uint32_t ms) {
    memset(&p, 0, sizeof(p));
    strlcpy(p.where, where, sizeof(p.where));
    int nw = 0, nr = 0;
    bool high = false;
    const uint32_t t0 = XTHAL_GET_CCOUNT();
    while (XTHAL_GET_CCOUNT() - t0 < 240000u * ms) {
        const uint32_t in1 = REG_READ(GPIO_IN1_REG), in0 = REG_READ(GPIO_IN_REG);
        p.samples++;
        p.haltLow += (in1 & bus.halt_.mask) == 0;
        p.mpdLow += (in1 & bus.mpd.mask) == 0;
        p.extSelLow += (in1 & bus.extSel.mask) == 0;
        p.irqLow += (in1 & bus.irq_.mask) == 0;
        p.gpio48Low += (in1 & (1u << (48 - 32))) == 0;   // R1 to RESET on espBusBang boards
        const bool clk = (in1 & bus.clock.mask) != 0;
        if (clk && !high) {   // a new phi2-high phase: one bus cycle
            p.cycles++;
            const uint16_t a = busProbeAddr(in0);
            if ((in0 & bus.rw.mask) == 0) {
                p.writes++;
                p.wr[nw++ & 7] = a;
            } else {
                p.rd[nr++ & 7] = a;
            }
        }
        high = clk;
    }
    p.magic = kBusProbeMagic;
}
static void busProbeLog(const BusProbe &p) {
    char wr[48], rd[48];
    int k = 0;
    for (auto a : p.wr) k += snprintf(wr + k, sizeof(wr) - k, " %04x", a);
    k = 0;
    for (auto a : p.rd) k += snprintf(rd + k, sizeof(rd) - k, " %04x", a);
    LOG("BUS_PROBE %s: %u cycles, %u writes (%u samples); writes%s; reads%s; low: halt_ %u mpd_ %u extsel_ %u irq_ %u gpio48 %u\n",
        p.where, (unsigned)p.cycles, (unsigned)p.writes, (unsigned)p.samples, wr, rd,
        (unsigned)p.haltLow, (unsigned)p.mpdLow, (unsigned)p.extSelLow, (unsigned)p.irqLow, (unsigned)p.gpio48Low);
}
static void busProbe(const char *where) {
    BusProbe p;
    busProbeTake(p, where, 5);
    busProbeLog(p);
}
#define BUS_PROBE(where) busProbe(where)
#else
#define BUS_PROBE(where) do {} while (0)
#endif

// esp_restart() in this single-core build resets CPU 0 only: IDF doesn't
// know about core 1 (ROM-booted by startCpu1()), and stops it only in the
// new app's startup (cpu_start.c: clock gate off, RUNSTALL), after the ROM
// and the second-stage bootloader have run and loaded the image over IRAM
// and DRAM, main's heap included. Through all that, core 1 would keep
// running iloop_pbi with the bus pads live, on memory being rewritten
// under it: the pool's soak reboots wedged the parked 6502 there
// (2026-11-27). So stop core 1 first, the way the panic hook does, and
// release every bus pad: nothing of main's touches the bus again until
// the next boot's startCpu1().
static void IFLASH_ATTR core1StopForRestart() {
    disableBus();              // the transparent map: core 1 drives nothing
    busyWait6502Ticks(20);
    REG_SET_BIT(SYSTEM_CORE_1_CONTROL_0_REG, SYSTEM_CONTROL_CORE_1_RUNSTALL);
    REG_SET_BIT(SYSTEM_CORE_1_CONTROL_0_REG, SYSTEM_CONTROL_CORE_1_RESETING);
    REG_CLR_BIT(SYSTEM_CORE_1_CONTROL_0_REG, SYSTEM_CONTROL_CORE_1_CLKGATE_EN);
    for (auto i : gpios) pinMode(i, INPUT);   // outputs off: data, extSel_, MPD, halt_, irq_
}
// The bus pads' hold (the pad keeps its state while the chip resets: the
// hold bits are in the RTC domain, which a software reset leaves alone).
// GPIO0-21: RTC_CNTL_PAD_HOLD_REG bit n; GPIO22-48: RTC_CNTL_DIG_PAD_HOLD_REG
// bit n - 21 (soc/esp32s3/gpio_periph.c's GPIO_HOLD_MASK). Every pad that
// reaches the boards' connectors: GPIO0 (a boot strap) is held as an input
// with its pull-up, so the boot mode is what it always was; GPIO19/20 (USB,
// main's console on the standalone boards) are held in whatever state
// they are, their function untouched; GPIO18 (v1: READY; Sidecar builds:
// the link's RX) a plain input. GPIO45/46 are straps too, read only with
// GPIO0 low. The bootloader hook releases them after its bus sample
// (bootloader_components/a8bb_boot_pins), setup() again. (2026-11-27: the
// boot found GPIO43/44's hold cleared, likely by the ROM's UART0 setup.)
#ifndef CSIM
static constexpr int kHeldPads[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21,
                                    35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48};
static void busPadsHold(bool on) {
    uint32_t rtc = 0, dig = 0;
    for (int g : kHeldPads) {
        if (g <= 21) rtc |= 1u << g;
        else dig |= 1u << (g - 21);
    }
    if (on) {
        REG_SET_BIT(RTC_CNTL_PAD_HOLD_REG, rtc);
        REG_SET_BIT(RTC_CNTL_DIG_PAD_HOLD_REG, dig);
    } else {
        REG_CLR_BIT(RTC_CNTL_PAD_HOLD_REG, rtc);
        REG_CLR_BIT(RTC_CNTL_DIG_PAD_HOLD_REG, dig);
    }
}
#endif
static void rebootRestart() {
#ifdef CSIM
    csim_main_reboot_request();
#else
    core1StopForRestart();
#if defined(BOOT_BUS_PROBE) && BOOT_BUS_PROBE && !defined(CSIM)
    busProbeTake(busProbeRestart, "just before the restart", 5);   // printed at the next boot
#endif
#if defined(RESTART_PAD_HOLD) && RESTART_PAD_HOLD
    // -DRESTART_PAD_HOLD=1: every bus pad a plain input (no pulls, no
    // output) and held through the reset, so the ROM's reset defaults
    // (pulls, straps, UART pads) never reach the Atari's bus. A test: on
    // the 800XLs a 6502 parked in native RAM leaves its loop within ~10 ms
    // of main's reset (the Sidecar's REBOOT_TIMELINE, 2026-11-27).
    for (int g : kHeldPads) {
        if (g == 19 || g == 20) continue;   // USB: held as they are
        gpio_set_direction(static_cast<gpio_num_t>(g), GPIO_MODE_INPUT);
        gpio_set_pull_mode(static_cast<gpio_num_t>(g), g == 0 ? GPIO_PULLUP_ONLY : GPIO_FLOATING);
    }
    busPadsHold(true);
#endif
#if defined(SLED_RESTART_SYS) && SLED_RESTART_SYS
    // -DSLED_RESTART_SYS=1: a digital system reset (RTC_SW_SYS_RST: every
    // pad back to its reset default, the ROM's full reset path) instead of
    // IDF's CPU-0-only reset (RTC_SW_CPU_RST). A test: on the 800XLs a
    // 6502 parked in native RAM leaves its loop during the ROM's part of a
    // CPU reset (2026-11-27). RTC memory (the tests' records) survives it.
    esp_rom_software_reset_system();
#endif
    esp_restart();
#endif
}
// handlePbiRequestCold()'s IRQ branch, the bus detached: ask the Sidecar
// for the reset (RebootReady), wait for it, and restart main if it doesn't
// come in 3 s (standalone: at once). Never returns.
// Seconds the run had before this boot (-DRESET_AFTER with RESET_REPEAT:
// the soak's earlier boots), for the run-time exit. 0 otherwise.
DRAM_ATTR static int resetSecBefore = 0;
#if defined(RESET_AFTER) && RESET_AFTER > 0
// -DRESET_AFTER=<sec>: a safe reboot of main (requestSafeReboot()) that
// many seconds into the run, once: the boot after it runs normally. The
// mark is in RTC memory, which a software restart keeps (standalone:
// esp_restart()); a Sidecar's EN reset clears it, so with a Sidecar every
// boot reboots after <sec>.
// -DRESET_REPEAT=1 as well: a reboot soak, the same everywhere. Every boot
// reboots after <sec>, main restarting itself (esp_restart(), also with a
// Sidecar: no REBOOT_TIMELINE, but the RTC record survives); the record
// counts the boots and the seconds run, the run-time exit counts the
// total, and no reboot starts when less than <sec> of the run is left, so
// the run ends with its DONE as any other.
struct ResetAfterRecord { uint32_t mark, boots, secBefore; };
static RTC_NOINIT_ATTR ResetAfterRecord resetAfterRtc;
static constexpr uint32_t kResetAfterMark = 0xa8b05e7au;
static bool resetAfterArmed = false;   // this boot reboots at RESET_AFTER
static uint32_t resetBoots = 0;        // the soak's reboots before this boot
#if !defined(RESET_REPEAT)
#define RESET_REPEAT 0
#endif
#endif

#if A8BB_SLED
static void sledLandingReport();   // below
#endif
void safeRebootParked() {
    rebootRequested = 0;
#if A8BB_SLED
    sledLandingReport();   // this boot's sled, now cold (the bus detached, interrupts on)
#endif
#if defined(WARM_RESTART) && WARM_RESTART
    // No reset (docs/WARM_RESTART.md): the 6502 stays in the stack wait (the
    // hot handler leaves it there), core0Loop() returns, and threadFunc()'s
    // warmRestart() rebuilds for the configuration the Sidecar now has; the
    // sled catches the 6502 as at a boot.
    LOG("WARM_RESTART: the 6502 parked in its own RAM; main rebuilds without a reset (Reboot flags taken %u, %d s into the boot)\n",
        (unsigned)rebootFlagsTaken, elapsedSec - bootStartSec);
    sidecarSystemFlags(static_cast<uint32_t>(SidecarSystemFlag::WarmRestart), 0);
    warmRestartPending = 1;
    return;
#endif
#if defined(RESET_AFTER) && RESET_AFTER > 0
    // The next boot is the one after the test's reboot.
    resetAfterRtc = {kResetAfterMark, resetBoots + 1, uint32_t(resetSecBefore + elapsedSec)};
#endif
#if A8BB_SIDECAR && defined(RESET_AFTER) && RESET_AFTER > 0 && RESET_REPEAT
    // The soak restarts main itself (keeping its RTC record); the Sidecar
    // records a bus timeline across it (what the parked 6502 does through
    // main's restart and boot), starting 200 ms before.
    if (sidecarHost.sidecar().present() && !sidecarHost.sidecar().loopback()) {
        sidecarSystemFlags(static_cast<uint32_t>(SidecarSystemFlag::RestartingSelf), 0);
        for (const uint32_t t0 = XTHAL_GET_CCOUNT(); XTHAL_GET_CCOUNT() - t0 < 240u * 1000 * 200;) {
            CSIM_HOOK();
        }
    }
#endif
#if A8BB_SIDECAR
    if (sidecarHost.sidecar().present() && !sidecarHost.sidecar().loopback()
#if defined(RESET_AFTER) && RESET_AFTER > 0
        && !RESET_REPEAT   // the soak: main restarts itself, keeping its RTC record
#endif
        ) {
        LOG("REBOOT: the 6502 parked in its own RAM; the Sidecar resets main\n");
        sidecarSystemFlags(static_cast<uint32_t>(SidecarSystemFlag::RebootReady), 0);
        for (const uint32_t t0 = XTHAL_GET_CCOUNT(); XTHAL_GET_CCOUNT() - t0 < 240u * 1000 * 3000;) {
            CSIM_HOOK();
        }
        LOG("REBOOT: no reset from the Sidecar in 3 s; main restarts\n");
    } else
#endif
    LOG("REBOOT: the 6502 parked in its own RAM; main restarts\n");
    rebootRestart();
#ifdef CSIM
    for (;;) { CSIM_HOOK(); (void)XTHAL_GET_CCOUNT(); }   // the reboot happens at the next CPU tick
#endif
}

DRAM_ATTR AtariMemPointers atariMem;


// boot SDX cartridge image - not working well enough to base stress tests on it 
//#define BOOT_SDX

#ifndef BOOT_SDX
#define RAMBO_XL256
#endif

#if 0 // TMP: investigate removing these, should be unneccessary due to linker script
#undef DRAM_ATTR
#define DRAM_ATTR
#undef IRAM_ATTR
#define IRAM_ATTR 
#endif 

//DRAM_ATTR BUSCTL_VOLATILE uint32_t pinEnableMask = ~0;

//DRAM_ATTR uint32_t busEnabledMark;
//DRAM_ATTR BUSCTL_VOLATILE uint32_t pinDriveMask = 0;
//DRAM_ATTR int busWriteDisable = 0;

DRAM_ATTR int ioCount = 0, pbiInterruptCount = 0, memWriteErrors = 0, unmapCount = 0, 
    watchDogCount = 0, spuriousHaltCount = 0, haltCount = 0;
// resume6502()'s 20 us limit reached before core 1 recorded 2 reads (the
// halt release was blind: the resume-halt race's window). Normally 0.
DRAM_ATTR unsigned resumeTimeouts = 0;

// The wedge detector (-DWEDGE_DETECT=0: off). A wedged 6502 (.8's long-run
// -2 IO timeouts, 2026-12-05) stops: every cycle of its own is a read of one
// address ($00FF there), between ANTIC's DMA reads, and it writes nothing
// more, so the write ring keeps the lead-up but the read ring (2048 since 2026-12-06) holds
// only ~1.2 ms and is all stuck reads long before the 120 s IO timeout.
// This catches it within a few dozen reads: kWedgeHits (3/4) of the last
// kWedgeWindow reads core 0 drained (core0_onBmonReads()) at one address.
// Running code can't: every instruction fetches its opcode and operands
// (a JMP * or BCS * loop reads each of its addresses a third of the time).
// ANTIC's DMA reads distinct addresses but for the character set (not
// counted, below), so a stuck 6502 dominates what's left.
// What holds a live 6502 on one read is excluded: main's halt_ (re-armed
// after resume6502(): the halted reads don't count) and ANTIC's WSYNC (up
// to a line, ~105 reads, after a write to $D40A or a mirror: skipped). Any
// write re-arms it (a 6502 that writes isn't wedged). The exit freezes core
// 1 (core0_exitHot()), with the read ring still holding the reads before
// the wedge; the exit report prints both rings in order.
#ifndef WEDGE_DETECT
#define WEDGE_DETECT 1
#endif
#if WEDGE_DETECT && !defined(FAKE_CLOCK)
#define A8BB_WEDGE_DETECT 1
static constexpr int kWedgeWindow = 64;   // a power of 2
static constexpr int kWedgeHits = 48;
static constexpr unsigned kWedgeWsyncSkip = 160;
DRAM_ATTR static uint16_t wedgeHist[kWedgeWindow];
DRAM_ATTR static uint32_t wedgeN = 0;           // reads noted since the re-arm
DRAM_ATTR static uint16_t wedgeCand = 0;        // Boyer-Moore majority candidate
DRAM_ATTR static int32_t wedgeVotes = 0;
DRAM_ATTR static unsigned int wedgeSkipTo = 0;  // read ring index: earlier ones don't count
DRAM_ATTR static bool wedgeFired = false;
// What the exit report prints (and the core holds): the address, its hits,
// the read ring's head then, and the state that might explain a hold.
DRAM_ATTR uint16_t wedgeAddr = 0;
DRAM_ATTR uint8_t wedgeHits = 0;
DRAM_ATTR unsigned int wedgeRdHead = 0;
DRAM_ATTR uint32_t wedgePinReleaseMask = 0;
DRAM_ATTR uint8_t wedgePortb = 0, wedgeD1ff = 0, wedgeCartBank = 0, wedgeNmien = 0;
static inline __attribute__((always_inline)) void wedgeRearm(unsigned int rdIndex) {
    wedgeSkipTo = rdIndex;
    wedgeN = 0;
    wedgeVotes = 0;
}
static IRAM_ATTR __attribute__((noinline)) void wedgeCheck() {
    int hits = 0;
#pragma GCC unroll 1
    for (int i = 0; i < kWedgeWindow; i++)
        hits += wedgeHist[i] == wedgeCand;
    if (hits < kWedgeHits || wedgeFired) return;
    wedgeFired = true;
    wedgeAddr = wedgeCand;
    wedgeHits = hits;
    wedgeRdHead = bmonRdHead;
    wedgePinReleaseMask = mmuState.pinReleaseMask;
    wedgePortb = d000Write[_0x301];
    wedgeD1ff = d000Write[_0x1ff];
    wedgeCartBank = cartBankLatch;
    wedgeNmien = d000Write[0x40e];
    CORE0_EXIT_HOT(1, "-16 6502 wedged: reads stuck at $%04x", wedgeCand);
}
// The BRK trap (-DBRK_TRAP=0: off; with the wedge detector). .8's wedges
// (2026-12-06) began with a jump to $0000 and a walk of BRKs through zero
// page, ending in a KIL; by the time the 6502 stops, the read ring holds
// only the last BRK. Every OS's BRK path ends JMP ($0206) (VBREAK), whose
// operand reads are $0206 then $0207 at once; ANTIC may steal a cycle or
// two between them, so $0207 within 3 reads of $0206 counts. CPU code
// otherwise puts at least 3 reads between them (LDA $0206 / LDA $0207: the
// opcode and operand fetches; a copy loop more). ANTIC's playfield reads
// walk through page 2 too (the 600XLs .3/.4, 2026-12-06: a line from $01E5
// to $020C, charset fetches between), so not after a $0205 within 8 reads,
// and not if $0208 follows within 4 (the JMP goes on at VBREAK's target).
// The first one exits -17
// at once: the handler takes ~150 reads from the BRK to $0206, so ~100
// reads before the BRK are still in the ring (ANTIC's DMA reads among them).
#ifndef BRK_TRAP
#define BRK_TRAP 1
#endif
DRAM_ATTR static uint8_t brkArm = 0;       // reads left in which $0207 counts
DRAM_ATTR static uint8_t brkPending = 0;   // reads left in which a $0208 cancels
DRAM_ATTR static uint8_t brkSince0205 = 255;
DRAM_ATTR static unsigned int brkAt = 0;   // the $0207 read's index
DRAM_ATTR bool wedgeBrk = false;   // what fired: the BRK trap, not stuck reads
static IRAM_ATTR __attribute__((noinline)) void brkTrapFire(unsigned int rdIndex) {
    if (wedgeFired) return;
    wedgeFired = true;
    wedgeBrk = true;
    wedgeAddr = 0x0206;
    wedgeHits = 0;
    wedgeRdHead = rdIndex;
    wedgePinReleaseMask = mmuState.pinReleaseMask;
    wedgePortb = d000Write[_0x301];
    wedgeD1ff = d000Write[_0x1ff];
    wedgeCartBank = cartBankLatch;
    wedgeNmien = d000Write[0x40e];
    CORE0_EXIT_HOT(1, "-17 6502 BRK: JMP ($0206) at read %u", rdIndex);
}
static inline __attribute__((always_inline)) void wedgeNote(unsigned int rdIndex, uint16_t addr) {
#if BRK_TRAP
#ifdef CSIM
    if (addr != 0xffff)   // atari800's idle/DMA cycles
#endif
    {
        if (brkPending) {
            if (addr == 0x0208) brkPending = 0;
            else if (--brkPending == 0) brkTrapFire(brkAt);
        }
        if (addr == 0x0207 && brkArm) { brkPending = 4; brkAt = rdIndex; }
        brkArm = addr == 0x0206 ? (brkSince0205 > 8 ? 3 : 0) : (brkArm ? brkArm - 1 : 0);
        brkSince0205 = addr == 0x0205 ? 0 : (brkSince0205 < 255 ? brkSince0205 + 1 : 255);
    }
#endif
    if ((int)(rdIndex - wedgeSkipTo) < 0) return;
#ifdef CSIM
    if (addr == 0xffff) return;   // atari800's idle/DMA cycles (not a real bus's)
#endif
    // ANTIC's character fetches: a row of blank characters reads one
    // address 40 times a scanline, every other cycle (.8's ring: R00ff
    // Re007 R00ff Re007...). Not counted: CHBASE's 1 KB (the register's
    // last write).
    if (((addr >> 8) & 0xfc) == (d000Write[0x409] & 0xfc)) return;
    wedgeHist[wedgeN & (kWedgeWindow - 1)] = addr;
    wedgeN++;
    if (addr == wedgeCand) wedgeVotes++;
    else if (wedgeVotes <= 0) { wedgeCand = addr; wedgeVotes = 1; }
    else wedgeVotes--;
    if ((wedgeN & 15) == 0 && wedgeN >= (uint32_t)kWedgeWindow && wedgeVotes > 0)
        wedgeCheck();
}
static inline __attribute__((always_inline)) void wedgeOnWrite(uint16_t addr) {
    const unsigned int head = bmonRdHead;
    wedgeRearm((addr & 0xff0f) == 0xd40a ? head + kWedgeWsyncSkip : head);   // WSYNC: skip a line
}
#else
static inline void wedgeRearm(unsigned int) {}
static inline void wedgeNote(unsigned int, uint16_t) {}
static inline void wedgeOnWrite(uint16_t) {}
#endif
#ifdef HAVE_REFRESH
// Writes that saw refresh_ low. A write is never a refresh cycle, so any
// means refresh_ is stuck low or miswired, and core 1 then records no reads
// at all (it skips refresh cycles): resume6502() times out on every halt,
// and core 1's watchdog sees only writes. Warned once (core0Loop()).
DRAM_ATTR unsigned writesRefreshLow = 0;
DRAM_ATTR static bool refreshLowWarned = false;
#endif
DRAM_ATTR string exitReason = "";
DRAM_ATTR int elapsedSec = 0;
// The run's clock (elapsedSec) keeps going across a warm restart (RUN_SEC,
// DONE, every "last time" a function static keeps); what counts from the
// boot counts from these (0 at a cold boot). Without WARM_RESTART they are
// constant 0, and so is the flag below: the hot loop compiles as before.
#if defined(WARM_RESTART) && WARM_RESTART
DRAM_ATTR int bootStartSec = 0, ioCountAtBoot = 0;
#define WARM_RESTART_PENDING() (warmRestartPending != 0)
#else
static constexpr int bootStartSec = 0, ioCountAtBoot = 0;
#define WARM_RESTART_PENDING() false
#endif
DRAM_ATTR int exitFlag = 0;

// noinline (IFLASH_ATTR) and cold keep the exit code out of the hot-bus
// callers, so they only make one call to it.
DRAM_ATTR static const char *exitHotFormat = nullptr;   // core0_exitHot()'s, until formatted
DRAM_ATTR static uint32_t exitHotArg = 0;
IFLASH_ATTR __attribute__((cold)) void core0_exit(int flag, const char *format, ...) {
    va_list args;
    va_start(args, format);
    exitReason = vsfmt(format, args);
    va_end(args);
    exitHotFormat = nullptr;
    exitFlag = flag;
}
// A failure exit freezes core 1 at once (core1FreezeForExit()), so the bmon
// rings, their heads and the MMU state in the exit report and the core dump
// are the moment core 0 decided, not ~50 ms or more later (core0Loop()'s
// pass, the exit path). The heads at the freeze are kept here (.data/.bss:
// in the core dump, unlike core1_hot, which the exit path copies to
// core1HotCopy). Entries past them were pushed during the detach's settle.
DRAM_ATTR bool core1Frozen = false;
DRAM_ATTR unsigned int core1FrozenWrHead = 0, core1FrozenRdHead = 0;
// Detach (core 1 on the transparent map: drives nothing), settle, stall:
// the exit path's order, moved to the decision. RUNSTALL is a peripheral
// register: core1RunStallForExit() is a declared cold call (top-level
// CMakeLists.txt): the hot bus
// ends here. csim has no RUNSTALL: the heads are kept, core 1's loop body
// runs on (its entries after the heads are the detached bus).
// The bus pins at the decision, before the detach (the exit report's own
// GPIO lines are read after it, with core 1 on the transparent map, so they
// can't show whether halt_ or irq_ was driven when the failure happened).
// Peripheral reads: a declared cold call, as the stall.
DRAM_ATTR uint32_t freezeIn0 = 0, freezeIn1 = 0, freezeEn0 = 0, freezeEn1 = 0;
static IRAM_ATTR __attribute__((noinline)) void core1SamplePinsForExit() {
#ifndef CSIM
    freezeIn0 = REG_READ(GPIO_IN_REG);
    freezeIn1 = REG_READ(GPIO_IN1_REG);
    freezeEn0 = REG_READ(GPIO_ENABLE_REG);
    freezeEn1 = REG_READ(GPIO_ENABLE1_REG);
#endif
}
static IRAM_ATTR __attribute__((noinline)) void core1RunStallForExit() {
#ifndef CSIM
    REG_SET_BIT(SYSTEM_CORE_1_CONTROL_0_REG, SYSTEM_CONTROL_CORE_1_RUNSTALL);
#endif
}
// -DLA_TRIGGER=1: mark a failure exit on the bus for the logic analyzer
// (tools/la_capture.py --trigger fast:1:3:4, the PBI adapter's J3 board:
// REFRESH, EXTSEL, PHI2 on its channels 1-3). With core 1 stalled, extSel_
// goes from core 1's dedicated channel to the pin's plain GPIO output bit
// (0 since setup: the open-drain pad pulls low) for ~2 scanlines, so the
// next refresh cycle's phi2 shows refresh_ and extSel_ low together, which
// never happens otherwise where main doesn't serve page $FF (ANTIC's
// refresh addresses; .8: 0 in 2.85M samples, 2026-12-06; main's extSel_
// from a served cycle does overlap a refresh's phi1, never its phi2). Then
// the pin goes back to core 1's channel (stalled: released).
static IRAM_ATTR __attribute__((noinline)) void laTriggerForExit() {
#if defined(LA_TRIGGER) && LA_TRIGGER && !defined(CSIM)
    const uint32_t cfg = GPIO_FUNC0_OUT_SEL_CFG_REG + 4 * bus.extSel.pin;
    const uint32_t saved = REG_READ(cfg);
    REG_WRITE(GPIO_OUT1_W1TC_REG, bus.extSel.mask);
    REG_WRITE(cfg, SIG_GPIO_OUT_IDX | GPIO_FUNC0_OEN_SEL);   // the pad follows GPIO_OUT1: low
    const uint32_t t0 = XTHAL_GET_CCOUNT();
    while (XTHAL_GET_CCOUNT() - t0 < 240U * 130U) {}          // ~2 scanlines: a refresh's phi2
    REG_WRITE(cfg, saved);                                    // core 1's channel again: released
#endif
}
#if defined(CSIM) && defined(CSIM_BUS_CYCLE)
extern "C" void csim_board_exit_hold(void);   // csim/a800/csim_atari800.cpp
#endif
IRAM_ATTR __attribute__((noinline)) void core1FreezeForExit() {
    if (core1Frozen) return;
#if defined(CSIM) && defined(CSIM_BUS_CYCLE)
    csim_board_exit_hold();   // no 6502 running on into the detach (csim only)
#endif
    core1FrozenWrHead = bmonHead;
    core1FrozenRdHead = bmonRdHead;
    core1SamplePinsForExit();
    disableBus();
    busyWait6502Ticks(20);
    core1RunStallForExit();
    laTriggerForExit();
    core1Frozen = true;
}
IRAM_ATTR void core0_exitHot(int flag, const char *format, uint32_t arg) {
    // The first reason wins: after a freeze, waits on core 1 (a PBI
    // request's stack loop) would time out and name the wrong failure.
    if (exitHotFormat != nullptr) return;
    exitHotFormat = format;
    exitHotArg = arg;
    exitFlag = flag;
#ifndef FAKE_CLOCK
    if (format != nullptr && format[0] == '-')   // a failure: freeze the evidence
        core1FreezeForExit();
#endif
}
IRAM_ATTR bool core0_exitPending() { return exitHotFormat != nullptr || exitReason.length() != 0; }
IFLASH_ATTR void core0_exitHotFinish() {
    if (exitHotFormat == nullptr) return;
    exitReason = sfmt(exitHotFormat, (unsigned)exitHotArg);
    exitHotFormat = nullptr;
}

DRAM_ATTR Sio sio;

// The configuration's drives (sio.h's diskSpecs). Where each goes:
//   "sidecar!<spec>"   the Sidecar, as written
//   "smb://..."        the Sidecar (main mounts no SMB itself)
//   a bare name        ("d1.atr.gz", Sio::isBareName()): the Sidecar's SD
//                      card, then its spiffs; not there (NotFound), main's
//                      own /spiffs
//   anything else      main's own ("/x.atr", "proc:", csim's "./x.atr")
void mountDiskSpecs(const std::string (&diskSpecs)[Sio::kDrives])
{
    static constexpr std::string_view kSidecarPrefix = "sidecar!";
    for (int d = 0; d < Sio::kDrives; d++) {
        const std::string &ds = diskSpecs[d];
        const bool bare = Sio::isBareName(ds);
        std::string sidecarSpec;
        if (ds.starts_with(kSidecarPrefix)) {
            sidecarSpec = ds.substr(kSidecarPrefix.size());
        } else if (ds.starts_with("smb:") || bare) {
            sidecarSpec = ds;
        } else {
            sio.mount(d, ds);
            continue;
        }
        sio.unmount(d);   // the drive is the Sidecar's, unless a bare name isn't there
#if A8BB_SIDECAR
        bool notFound = false;
        if (sidecarHost.mount(d + 1, sidecarSpec, &notFound) || !bare || !notFound) continue;
#else
        if (!bare) {
            LOG("D%d: '%s': no Sidecar in this build (A8BB_SIDECAR)\n", d + 1, sidecarSpec.c_str());
            continue;
        }
#endif
        // A bare name the Sidecar hasn't (or no Sidecar): main's own storage.
        if (sio.mount(d, ds)) LOG("D%d: '%s': main's own %s\n", d + 1, ds.c_str(), sio.resolve(ds.substr(0, ds.find(','))).c_str());
    }
}

DRAM_ATTR bool diskRotatePending = false;

CORE0_HOTSPOTS_ATTR void rotateDrives()
{
#if A8BB_SIDECAR && !A8BB_SIDECAR_LOOPBACK
    if (!sidecarHost.rotateDrives()) {
        LOGHOT("disk swap: the Sidecar didn't rotate its drives; none rotated\n");
        return;
    }
#endif
    sio.rotate();
    LOGHOT("disk swap: drives rotated (D1: has D2:'s disk ... D8: D1:'s)\n");
}

DRAM_ATTR LedRmt led;  

DRAM_ATTR int deferredInterrupt = 0, interruptRequested = 0, sysMonitorRequested = 0;
DRAM_ATTR volatile bool irqJammed = false;   // core 0 holds irq_ itself (irqJam(), below)

IRAM_ATTR void raiseInterrupt() {
    CORE0_PHASE(PH_IRQ, 0);
    if ((d000Write[_0x1ff] & pbiDeviceNumMask) != pbiDeviceNumMask
        && (d000Write[_0x301] & 0x1) != 0
    ) {
        deferredInterrupt = 0;  
        d000Read[_0x1ff] = pbiDeviceNumMask;
        atariRam[PDIMSK] |= pbiDeviceNumMask;
        mmuState.pinReleaseMask &= bus.irq_.maskInverse;
        for(auto &b : l1Blocks)
            for (auto &ctrl : b.ctrl) 
                ctrl |= bus.irq_.mask;
        interruptRequested = 1;
    } else { 
        deferredInterrupt = 1;
    }
}

// Hot or cold: also from handlePbiRequestHot()'s hot IRQ (pbi.cpp).
IRAM_ATTR void clearInterrupt() { 
    for(auto &b : l1Blocks)
        for (auto &ctrl : b.ctrl) 
            ctrl &= bus.irq_.maskInverse;
    busyWait6502Ticks(2);
    if (!irqJammed) mmuState.pinReleaseMask |= bus.irq_.mask;   // the jam keeps the line
    interruptRequested = 0;
    busyWait6502Ticks(10);
    d000Read[_0x1ff] = 0x0;
    atariRam[PDIMSK] &= pbiDeviceNumMaskNOT;
}

// The IRQ jam: core 0 holding irq_ low itself, not through core 1's page
// tables, from the start of setup(), through the cold-bus setup and core
// 1's start, until irqUnjam(). For bringing up a machine with no working
// halt (a 130XE) whose 6502 is already running: an IRQ held low keeps it
// looping in the OS's IRQ handler (when its I flag is clear) instead of
// running its program while main changes the memory under it.
// pinReleaseMask without irq_ keeps core 1's per-cycle release (W1TC) off
// the pin once it starts; clearInterrupt() leaves it out while jammed.
// csim: the pin state its bus cycles track gets the write too
// (csim_core0_gpio_enable1(), csim_atari800.cpp).
#ifdef CSIM
void csim_core0_gpio_enable1(uint32_t set, uint32_t clear);
#endif
// Cold only: core 1 not yet running the bus (setup()).
void irqJam() {
    digitalWrite(bus.irq_.pin, 0);
    pinMode(bus.irq_.pin, OUTPUT_OPEN_DRAIN);
    mmuState.pinReleaseMask &= bus.irq_.maskInverse;
    REG_WRITE(GPIO_ENABLE1_W1TS_REG, bus.irq_.mask);
#ifdef CSIM
    csim_core0_gpio_enable1(bus.irq_.mask, 0);
#endif
    irqJammed = true;
}
// Lift it. hot (core 1 running the bus): only pinReleaseMask, so core 1's
// next cycle releases the pin (no peripheral access from core 0 then);
// cold: the register too. A pending raiseInterrupt() keeps the line.
IRAM_ATTR void irqUnjam(bool hot) {
    irqJammed = false;
    if (interruptRequested) return;
    mmuState.pinReleaseMask |= bus.irq_.mask;
    if (!hot) {
        REG_WRITE(GPIO_ENABLE1_W1TC_REG, bus.irq_.mask);
#ifdef CSIM
        csim_core0_gpio_enable1(0, bus.irq_.mask);
#endif
    }
}

#if A8BB_SLED
// The sled landing (AGENTS.md, power-on with no working halt; the default
// startup since 2026-11-27): catching a 6502 that was already running when main came
// up, and cold-starting it. The "$4C trick": core 1 starts on the
// transparent map (mmuStateDisabled: it drives nothing, native memory
// answers) and warms up; then $0000-$7FFF (every ext bank too) goes live,
// pointer by pointer (every state between is safe), reading $4C
// everywhere, writes going nowhere. Any instruction fetched there, at any
// alignment, is JMP $4C4C, and $4C4C loops on itself; RTS pops $4C4C
// (+1: still JMP $4C4C), RTI pops PC $4C4C (and P $4C: I set, D and V
// too: the stub's CLD); every vector the OS's interrupt handlers jump
// through is $4C4C. Pushes go nowhere, so the first RTS or RTI lands even
// from ROM, as does the next VBI or IRQ; no IRQ jam. $8000 up stays
// transparent: what was there before main came, and no halt bits (a
// halting $D3xx write would wait on core0Loop(), which the wait below
// doesn't run). sledRun() (core0Loop()'s start, hot) sees the loop
// in the read ring ($4C4C-$4C4E and nothing else), turns its JMP to the
// stub in page 6 (low byte, then high: $4C4C, $4C00 (flood: back to
// $4C4C), $0600), waits for the stub's mark, makes the reset a cold start
// (PUPBT1, COLDST) and puts the real map back (enableBus(): page 6, main's
// base RAM, is the same memory in both maps); core0Loop() lets the stub go
// once it runs (sledGoPending): the PIA set up, PORTB $FF, JMP ($FFFC).
static constexpr uint16_t kSledStub = 0x0600, kSledGo = 0x06fe, kSledLanded = 0x06ff, kSledLoop = 0x4c4c;
static constexpr uint8_t kSledLandedMark = 0xa5, kSledFlood = 0x4c;
static DRAM_ATTR uint8_t sledPage[pageSize];
// Page 0 is a scratch page of main's, read and written (native RAM still
// blocked), first flooded too: a loop counting in zero page then ends as
// it would (on the read-only flood it reads $4C forever), so code that
// never returns still reaches its CLI or NMI enable and lands then; stack
// pulls (page 1) and vectors (page 2) stay on the read-only flood. A
// precaution: AltirraOS's reset-time init lands without it (csim,
// 2026-11-26); the XL OS's init is untested.
static DRAM_ATTR uint8_t sledZeroPage[pageSize];
static L1Block *sledLow, *sledAll;   // block 0 (pages 0 and 6 real) and the rest
#if defined(SLED_LOOP) && SLED_LOOP > 0
// -DSLED_LOOP=<sec>: the sled's unit test. Over and over,
// without rebooting main: the flood, the catch, the stub, then an empty-RAM
// map (main's RAM at $0000-$07FF, zeroed but for the stub's page; the rest
// transparent: no PBI device, cartridge or halting page, so the booting OS
// asks main for nothing), the release, the cold boot, <sec> seconds of it
// running, again. kSledLoopCycles cycles a run (the plain boot.sh capture
// ends after 180 s without a line, and a standalone main can't print hot),
// stopping at the first failed one; the exit report prints them all.
static_assert(A8BB_SLED, "SLED_LOOP needs the sled (not FAKE_CLOCK or csim's default mode)");
static constexpr int kSledLoopCycles = 12;
static L1Block *sledEmptyLow;   // block 0 of the empty-RAM map
DRAM_ATTR static uint8_t sledStubImage[64];
DRAM_ATTR static int sledStubLen = 0;
struct SledLoopCycle {
    bool caught, inStub, ok;
    uint32_t loopingMs, stubUs, frames, writes;
};
DRAM_ATTR static SledLoopCycle sledLoopLog[kSledLoopCycles];
DRAM_ATTR static int sledLoopN = 0;
DRAM_ATTR static int sledLoopBase = 0;   // cycles before this boot's first (SLED_LOOP_RESTART)
DRAM_ATTR static volatile bool sledLoopOnly = true;   // core0Loop() runs only the test
// -DSLED_LOOP_RESTART=<n> as well: one cycle a boot, then main restarts
// under the 6502, n cycles in all. After the cycle's check the sled
// catches the running OS again and the stub, told go 2, parks it in native
// RAM (BCS * at $3000; -DSLED_PARK_JMP=1: JMP $3000); main confirms the loop in the read ring,
// core0Loop() returns, threadFunc() prints the cycle (cold: the 6502 no
// longer needs main) and restarts main (rebootRestart(): core 1 stopped,
// the pads released). The cycle count rides in RTC memory (read once at
// boot); the next boot's sled catches the parked loop.
#if defined(SLED_LOOP_RESTART) && SLED_LOOP_RESTART > 0
static constexpr uint16_t kSledPark = 0x3000;
struct SledRestartRecord { uint32_t mark, cycles, catchMsSum, maxCatchMs; };
static constexpr uint32_t kSledRestartMark = 0x5e1d0a8bu;
static RTC_NOINIT_ATTR SledRestartRecord sledRestartRtc;
DRAM_ATTR static SledRestartRecord sledRestart;   // this boot's copy (setup())
DRAM_ATTR static volatile bool sledRestartPending = false;   // core0Loop() returned to restart
DRAM_ATTR static uint32_t sledParkUs = 0;
#endif
#endif

static void sledFill(L1Block *b, bool low) {
    for (int p = 0; p < pagesPerL1Block; p++)
        for (int vid : PAGESEL_EXTRA_VARIATIONS) {
            const bool stub = low && p == pageNr(kSledStub);
            const bool zero = low && p == 0;   // block 0's page 0: the scratch page
            b->pages[p | PAGESEL_RD | vid] = stub ? atariRam + kSledStub : zero ? sledZeroPage : sledPage;
            b->pages[p | PAGESEL_WR | vid] = stub ? atariRam + kSledStub : zero ? sledZeroPage : (uint8_t *)dummyRam;
            b->ctrl[p | PAGESEL_RD | vid] = bus.data.mask | bus.ctrlExtSel.mask;
            b->ctrl[p | PAGESEL_WR | vid] = bus.ctrlExtSel.mask;   // native RAM keeps what it had
        }
}

// setup(), after enableBus() put the real map in (mmuStateSaved keeps it),
// before core 1 starts: the flood's pages and blocks, the stub, and core
// 1's first map the transparent one.
// The sled's L1Blocks: allocated once, at the first boot's sledPrepare() (the
// heap order as before bootAtariSetup() existed: after atariRam and the
// tables); every boot's sledPrepare() refills them.
static void sledAlloc() {
    if (sledLow != nullptr)
        return;
    sledLow = (L1Block *)heap_caps_malloc(sizeof(L1Block), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    sledAll = (L1Block *)heap_caps_malloc(sizeof(L1Block), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    assert(sledLow && sledAll);
#if defined(SLED_LOOP) && SLED_LOOP > 0
    sledEmptyLow = (L1Block *)heap_caps_malloc(sizeof(L1Block), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    assert(sledEmptyLow);
#endif
}

static void sledPrepare() {
    static const uint8_t stub[] = {
        0x78,               // 0600 SEI
        0xd8,               // 0601 CLD
        0xa9, 0x00,         // 0602 LDA #0
        0x8d, 0x0e, 0xd4,   // 0604 STA NMIEN: no more VBIs or DLIs
        0xa9, kSledLandedMark, // 0607 LDA #$A5
        0x8d, 0xff, 0x06,   // 0609 STA $06FF: in the stub
        0xad, 0xfe, 0x06,   // 060C LDA $06FE
        0xf0, 0xfb,         // 060F BEQ $060C: until main says go
        0xc9, 0x02,         // 0611 CMP #2: go 2 parks (SLED_LOOP_RESTART), below
        0xf0, 0x17,         // 0613 BEQ $062C
        // PORTB $FF (the OS ROM in, BASIC and self test out, the main bank),
        // set up as the OS does: a 6502 caught right after its reset finds
        // the PIA with PBCTL 0, where $D301 is the data-direction register
        // and the output register is $00; a bare STA PORTB then made every
        // line an output driving $00: the OS ROM out, JMP ($FFFC) through
        // the RAM under it (zeros), a BRK storm at $0000 (the pool, 2026-11-26).
        0xa9, 0x38,         // 0615 LDA #$38
        0x8d, 0x03, 0xd3,   // 0617 STA PBCTL: $D301 is DDRB
        0xa9, 0xff,         // 061A LDA #$FF
        0x8d, 0x01, 0xd3,   // 061C STA DDRB: all outputs
        0xa9, 0x3c,         // 061F LDA #$3C
        0x8d, 0x03, 0xd3,   // 0621 STA PBCTL: $D301 is PORTB
        0xa9, 0xff,         // 0624 LDA #$FF
        0x8d, 0x01, 0xd3,   // 0626 STA PORTB
        0x6c, 0xfc, 0xff,   // 0629 JMP ($FFFC): the reset handler
        // go 2: park in native RAM (the empty-RAM map's $3000 is
        // transparent), where nothing of main's is needed, interrupts and
        // NMIs still off. Main can restart under it; its next sled catches
        // it (the fetch at $3000 reads the flood). The loop's reads are
        // $3000-$3002.
#if !(defined(SLED_PARK_JMP) && SLED_PARK_JMP)
        // BCS * (carry set), bytes $B0 $FE, both with bit 5 set: the
        // ESP32's ROM drives D5 (GPIO43, U0TXD, idle high) through main's
        // reset, and on the 800XLs that beat their RAM: JMP $3000
        // ($4C $00 $30) read as JMP ($3020), the 6502 lost at every restart;
        // with BCS * the park survived every one (.3, 2026-11-27). The
        // 130XEs and the 600XL never minded.
        0xa9, 0xb0,         // 062C LDA #$B0 (BCS)
        0x8d, 0x00, 0x30,   // 062E STA $3000
        0xa9, 0xfe,         // 0631 LDA #$FE (to itself)
        0x8d, 0x01, 0x30,   // 0633 STA $3001
        0x38,               // 0636 SEC
        0x4c, 0x00, 0x30,   // 0637 JMP $3000
        0xea, 0xea, 0xea, 0xea,   // (the default's length)
#else
        // -DSLED_PARK_JMP=1: JMP $3000 at $3000 (the old park; lost on the
        // 800XLs, above).
        0xa9, 0x4c,         // 062C LDA #$4C
        0x8d, 0x00, 0x30,   // 062E STA $3000
        0xa9, 0x00,         // 0631 LDA #$00
        0x8d, 0x01, 0x30,   // 0633 STA $3001
        0xa9, 0x30,         // 0636 LDA #$30
        0x8d, 0x02, 0x30,   // 0638 STA $3002
        0x4c, 0x00, 0x30,   // 063B JMP $3000
#endif
    };
    static_assert(sizeof(stub) < kSledGo - kSledStub, "the sled's stub runs into its go byte");
    static_assert(sizeof(stub) == 0x3e, "the stub's branch offsets assume this layout");
    memset(sledPage, kSledFlood, sizeof(sledPage));
    memset(sledZeroPage, kSledFlood, sizeof(sledZeroPage));
    memcpy(atariRam + kSledStub, stub, sizeof(stub));
    atariRam[kSledGo] = 0;
    atariRam[kSledLanded] = 0;
    sledAlloc();
    sledFill(sledLow, true);
    sledFill(sledAll, false);
#if defined(SLED_LOOP) && SLED_LOOP > 0
    static_assert(sizeof(stub) <= sizeof(sledStubImage), "sledStubImage too small");
    memcpy(sledStubImage, stub, sizeof(stub));
    sledStubLen = sizeof(stub);
    *sledEmptyLow = *mmuStateDisabled.l1Blocks[0];   // transparent ...
    for (int p = 0; p < pageNr(0x0800); p++)          // ... but $0000-$07FF, main's RAM
        for (int vid : PAGESEL_EXTRA_VARIATIONS) {
            sledEmptyLow->pages[p | PAGESEL_RD | vid] = atariRam + p * pageSize;
            sledEmptyLow->pages[p | PAGESEL_WR | vid] = atariRam + p * pageSize;
            sledEmptyLow->ctrl[p | PAGESEL_RD | vid] = bus.data.mask | bus.ctrlExtSel.mask;
            sledEmptyLow->ctrl[p | PAGESEL_WR | vid] = bus.ctrlExtSel.mask;
        }
#endif
    mmuState.safeCopy(mmuStateDisabled);   // core 1 starts transparent
    LOG("SLED: core 1 starts on the transparent map; the $4C flood ready, the stub at $%04x\n", kSledStub);
}

#ifdef CSIM
extern "C" uint16_t CPU_regPC;          // atari800's 6502, for the timeout's report
extern "C" uint8_t CPU_regP, CPU_regS;
extern "C" uint8_t MEMORY_mem[];        // atari800's memory (the screen at the flood)
extern "C" void CPU_CSIM_TraceDumpN(const char *why, unsigned int max);   // atari800's instruction trace
#endif
// The loop at $4C4C in the read ring: kSledLoopReads reads in a row, all
// of $4C4C-$4C4E (three per JMP), from the reads since the last look (the
// newest part of a lapped ring).
static constexpr int kSledLoopReads = 24;
DRAM_ATTR static int sledLoopRun = 0;
DRAM_ATTR static unsigned int sledRdHead0, sledWrHead0;   // the ring heads as the flood went live
// The stub waits (the real map back) until core0Loop() lets it go: right
// after the sled, before its wait for the 6502's first writes.
DRAM_ATTR static volatile bool sledGoPending = false;
// What the 6502 does after the release (pool soak, 2026-11-27: a third of
// the boots that reached the stub died after it, in a BRK storm at $0000
// with the OS ROM out). Filled hot (memory only), printed by the exit
// report (sledCaptureReport()): the first kSledCapWrites writes core 0
// handles (address, the byte where main can see it, main's PORTB copy
// after), and the read ring's newest kSledSnapReads at three moments.
#if defined(SLED_CAPTURE) && SLED_CAPTURE
struct SledCapWrite { uint16_t addr; uint8_t val, portb; };
static constexpr int kSledCapWrites = 128, kSledSnapReads = 32, kSledSnaps = 3;
DRAM_ATTR static const uint32_t kSledSnapAfterMs[kSledSnaps] = {20, 200, 2000};   // read hot: not flash
DRAM_ATTR static SledCapWrite sledCapWrites[kSledCapWrites];
DRAM_ATTR static int sledCapN = kSledCapWrites;   // kSledCapWrites: not capturing
DRAM_ATTR static uint16_t sledSnap[kSledSnaps][kSledSnapReads];
DRAM_ATTR static uint8_t sledSnapsTaken = kSledSnaps;
DRAM_ATTR static uint32_t sledGoAt = 0;   // CCOUNT at the release
#endif

static inline __attribute__((always_inline)) uint16_t sledR0Addr(uint32_t r0) {   // hot (the sled, the snapshots)
    return r0ToAddr(r0 >> bmonR0Shift);
}

static inline __attribute__((always_inline)) bool sledLoopSeen(uint16_t at = kSledLoop) {   // inlined
    const unsigned int head = bmonRdHead;
    if (head - bmonRdTail > bmonRdArraySz) bmonRdTail = head - bmonRdArraySz;
    for (; bmonRdTail != head; bmonRdTail++) {
        const uint16_t addr = sledR0Addr(bmonRdArray[bmonRdTail & bmonRdArraySzMask].r0);
#ifdef CSIM
        // atari800 makes a taken branch's extra cycles idle bus cycles at
        // $FFFF, not the 6502's dummy read of the next opcode: the park's
        // BCS * would never count.
        if (addr == 0xffff) continue;
#endif
        sledLoopRun = (uint16_t)(addr - at) < 3u ? sledLoopRun + 1 : 0;
        if (sledLoopRun >= kSledLoopReads) return true;
    }
    return false;
}

// The sled's results (sledRun(), hot), for sledLandingReport() (cold): the
// newest bus cycles core 1 logged (addresses only: the rings hold no data)
// just before the flood goes live (whether the 6502 survived main's
// restart and setup: a parked loop's page 1 and $D8xx reads and its
// writes, or a wedged CPU's $00FF), at the catch or its timeout, and
// again if the stub's mark didn't come.
static constexpr int kSledDumpReads = 16, kSledDumpWrites = 8;
struct SledResult {
    bool ran, caught, inStub;
    bool noClock;   // no bus clock at the start (the Atari off): the real map at once, no flood
    uint8_t dumps;
    uint32_t loopingMs, stubUs;
    uint32_t clockedMs;   // ms of the catch wait with the bus clock running (0: the Atari off)
    uint16_t rd[3][kSledDumpReads], wr[3][kSledDumpWrites];
    unsigned int rdN[3], wrN[3];   // logged since the flood went live (the first: since core 1 started)
    const char *why[3];
};
DRAM_ATTR static SledResult sledResult;
// The dumps' labels: DRAM, so sledRun() (hot) stores their addresses
// without a flash literal's string behind them being read hot (only
// sledLandingReport(), cold, reads the text).
DRAM_ATTR static const char kSledWhyBefore[] = "before the flood";
DRAM_ATTR static const char kSledWhyCaught[] = "caught";
DRAM_ATTR static const char kSledWhyNotCaught[] = "not caught";
DRAM_ATTR static const char kSledWhyNoStub[] = "not in the stub";
static inline __attribute__((always_inline)) void sledTakeDump(const char *why) {
    if (sledResult.dumps >= 3) return;
    const int d = sledResult.dumps++;
    sledResult.why[d] = why;
    const unsigned int rh = bmonRdHead, wh = bmonHead;
    for (int i = 0; i < kSledDumpReads; i++)
        sledResult.rd[d][i] = sledR0Addr(bmonRdArray[(rh - kSledDumpReads + i) & bmonRdArraySzMask].r0);
    for (int i = 0; i < kSledDumpWrites; i++)
        sledResult.wr[d][i] = sledR0Addr(bmonArray[(wh - kSledDumpWrites + i) & bmonArraySzMask].r0);
    sledResult.rdN[d] = rh - sledRdHead0;
    sledResult.wrN[d] = wh - sledWrHead0;
}

// The sled, at core0Loop()'s start: hot (the 6502 depends on main from the
// flood going live on), so IRAM, interrupts masked, memory and mmuState
// only: no LOG (printf on a standalone build), no flash, no peripherals.
// (It ran cold in threadFunc(), interrupts on, beside the banner's flash
// code and LOGs: on the pool a third of the boots died in the stub, the
// 6502 fetching native RAM where core 1 missed a cycle: a BRK storm.)
// Core 1 has run on the transparent map since startCpu1(), driving
// nothing: warm. Ends with the 6502 in the stub and the real map back;
// core0Loop() then lets it go.
// In RTC fast memory, not IRAM: only core 0 can execute there, so its
// spin (up to 30 s) shares no SRAM bank with core 1's loop, and IRAM's
// bank 0 (core 0's hotspots) had no 1.4 KB left in the standalone build.
// What it calls (enableBus(), irqUnjam()) is IRAM.
// Main's startup cases (the user, 2026-11-27): no bus clock (the Atari
// off): the real map at once, and the 6502 boots onto it at power-on (the
// map goes in microseconds after the last look; a 6502 then still in its
// reset sequence reads only ROM). A clock: the flood, whether the 6502 is
// running or already parked in native RAM (BCS * at $0104, the safe
// reboot's stack wait, or $3000, the loop test's): a parked one's next
// fetch reads the flood, caught in 0 ms. The report tells them apart from
// the reads before the flood (sledLandingReport()).
static constexpr uint32_t kSledClockCheckMs = 10;
RTC_IRAM_ATTR __attribute__((noinline)) static void sledRun() {
    sledResult.ran = true;
    sledResult.dumps = 0;
    sledResult.noClock = false;
#if !(defined(SLED_LOOP) && SLED_LOOP > 0)   // the loop test waits for a clock (below)
    {
        // Core 1 pushes every bus cycle but refresh into one ring or the
        // other: the heads move exactly when phi2 runs.
        const unsigned int h0 = bmonHead + bmonRdHead;
        const uint32_t t0 = XTHAL_GET_CCOUNT();
        bool clock = false;
        while (!clock && XTHAL_GET_CCOUNT() - t0 < 240000u * kSledClockCheckMs) {
            CSIM_HOOK();
            clock = bmonHead + bmonRdHead != h0;
        }
        if (!clock) {
            sledResult.noClock = true;
            enableBus();   // the real map
            if (irqJammed) irqUnjam(true);
            sledGoPending = false;
            bmonTail = bmonHead;
            bmonRdTail = bmonRdHead;
            return;
        }
    }
#endif
    // The rings have filled since startCpu1() (heads from 0): what the 6502
    // was doing as main came back.
    sledRdHead0 = sledWrHead0 = 0;
    sledTakeDump(kSledWhyBefore);
    bmonRdTail = bmonRdHead;
    sledLoopRun = 0;
#ifdef CSIM
    LOG("SLED: the flood goes live; the 6502 at PC $%04x, P $%02x, S $%02x\n", CPU_regPC, CPU_regP, CPU_regS);
    CPU_CSIM_TraceDumpN("SLED: the flood goes live", 24);
    {   // the screen as atari800 has it (native RAM: main can't read it)
        const uint16_t sav = MEMORY_mem[0x58] | (MEMORY_mem[0x59] << 8);
        for (int row = 0; row < 24; row++) {
            char line[41];
            bool any = false;
            for (int i = 0; i < 40; i++) {
                const uint8_t c = MEMORY_mem[(uint16_t)(sav + row * 40 + i)] & 0x7f;
                line[i] = c < 64 ? c + 32 : c < 96 ? c - 64 : c;
                if (line[i] < 32 || line[i] > 126) line[i] = '.';
                any |= c != 0;
            }
            line[40] = 0;
            if (any) LOG("SLED: screen %2d |%s|\n", row, line);
        }
    }
#endif
    sledRdHead0 = bmonRdHead;
    sledWrHead0 = bmonHead;
    for (int i = 0; i < 256; i++) mmuState.extBanks[i] = sledAll;   // the flood live, a pointer at a time
    mmuState.l1Blocks[0] = sledLow;
    // halt_ released by core 1 every cycle from here, as core0Loop()'s
    // start has it (no startup halt to release: setup() leaves the pin
    // undriven; a halting write's own bit still asserts it).
    mmuState.pinReleaseMask |= bus.halt_.mask;
    // 3 s of the bus clock running (an Atari still off, its power just
    // switched on, isn't counted: the bmon heads move only with phi2), 30 s
    // at most.
    {
        const uint32_t t0 = XTHAL_GET_CCOUNT();
        uint32_t window = t0, clocked = 0;
        unsigned int heads = bmonHead + bmonRdHead;
        while (!sledLoopSeen() && clocked < 3000 && XTHAL_GET_CCOUNT() - t0 < 240u * 1000 * 30000) {
            bmonTail = bmonHead;
            if (XTHAL_GET_CCOUNT() - window >= 240000) {   // a 1 ms window
                window += 240000;
                const unsigned int h = bmonHead + bmonRdHead;
                if (h != heads) clocked++;
                heads = h;
            }
        }
        sledResult.loopingMs = (XTHAL_GET_CCOUNT() - t0) / 240000;
        sledResult.clockedMs = clocked;
    }
    const bool caught = sledLoopRun >= kSledLoopReads;
    sledResult.caught = caught;
    sledTakeDump(caught ? kSledWhyCaught : kSledWhyNotCaught);
    // Memory core 1 and the 6502 change under us: volatile, or the compiler
    // reads the stub's mark once and never again (atariRam isn't volatile:
    // RAM_VOLATILE, mmu.h), and may move the patch's stores.
    volatile uint8_t *const ram = atariRam;
    volatile uint8_t *const flood = sledPage;
    bool inStub = false;
    sledResult.stubUs = 0;
    if (caught) {
        // JMP $4C4C -> $4C00 (the flood: back to $4C4C) -> $0600, a byte at a time.
        flood[(kSledLoop + 1) & pageOffsetMask] = kSledStub & 0xff;
        flood[(kSledLoop + 2) & pageOffsetMask] = kSledStub >> 8;
        const uint32_t t0 = XTHAL_GET_CCOUNT();
        while (ram[kSledLanded] != kSledLandedMark && XTHAL_GET_CCOUNT() - t0 < 240u * 1000 * 100)
            bmonTail = bmonHead;
        sledResult.stubUs = (XTHAL_GET_CCOUNT() - t0) / 240;
        inStub = ram[kSledLanded] == kSledLandedMark;
        if (!inStub) sledTakeDump(kSledWhyNoStub);
    }
    sledResult.inStub = inStub;
#if defined(SLED_LOOP) && SLED_LOOP > 0
    // The empty-RAM map: main's $0000-$07FF zeroed (the 6502 runs only the
    // stub, in page 6, which stays), then block 0 swapped (page 6 the same
    // memory in both), then the $4000 block back to transparent.
    for (int a = 0; a < 0x0800; a++)
        if ((a >> 8) != (kSledStub >> 8)) ram[a] = 0;
    ram[0x0244] = 1;   // COLDST: a cold start (PUPBT1 zeroed: no warm start)
    mmuState.l1Blocks[0] = sledEmptyLow;
    for (int i = 0; i < 256; i++) mmuState.extBanks[i] = mmuStateDisabled.extBanks[i];
#else
    ram[0x033d] = 0;   // PUPBT1: no warm start
    ram[0x0244] = 1;   // COLDST: a cold start
    enableBus();            // the real map back (the stub's page 6 is in it too)
#endif
    if (irqJammed) irqUnjam(true);
    sledGoPending = true;   // core0Loop() lets the stub go, right after
#ifdef CSIM
    if (!inStub) LOG("SLED: the 6502 at PC $%04x, P $%02x, S $%02x\n", CPU_regPC, CPU_regP, CPU_regS);
#endif
}

#if defined(SLED_LOOP) && SLED_LOOP > 0
// Back to the flood's starting state for the next cycle (hot: the OS runs
// on the empty-RAM map meanwhile, never in page 6): the stub, its go and
// mark bytes, the JMP's operand, the scratch page.
static inline __attribute__((always_inline)) void sledRearm() {
    volatile uint8_t *const ram = atariRam;
    volatile uint8_t *const flood = sledPage;
    volatile uint8_t *const zero = sledZeroPage;
    for (int i = 0; i < sledStubLen; i++) ram[kSledStub + i] = sledStubImage[i];
    ram[kSledGo] = 0;
    ram[kSledLanded] = 0;
    flood[(kSledLoop + 1) & pageOffsetMask] = kSledFlood;
    flood[(kSledLoop + 2) & pageOffsetMask] = kSledFlood;
    for (int i = 0; i < pageSize; i++) zero[i] = kSledFlood;
}
static inline __attribute__((always_inline)) uint32_t sledRtclok() {   // $12-$14, the OS's frame counter
    volatile uint8_t *const ram = atariRam;
    return (ram[0x12] << 16) | (ram[0x13] << 8) | ram[0x14];
}
// One cycle of the test (hot): the sled (rearmed first unless it's this
// boot's first), the stub, the empty-RAM map, the release, SLED_LOOP
// seconds of the cold-booted OS. It passes if caught, in the stub, and
// then the OS's VBIs ran (RTCLOK counted at least 100 frames over the
// wait's last SLED_LOOP-1 seconds: a cold boot with no disk spends a few of
// them without; csim: ~300 in 9 s) and the 6502 wrote. A wedged 6502
// counts none.
static inline __attribute__((always_inline)) bool sledCycle(SledLoopCycle &r, bool rearm) {
    volatile uint8_t *const ram = atariRam;
    if (rearm) sledRearm();
    sledRun();
    r.caught = sledResult.caught;
    r.inStub = sledResult.inStub;
    r.loopingMs = sledResult.loopingMs;
    r.stubUs = sledResult.stubUs;
    r.frames = r.writes = 0;
    r.ok = false;
    if (r.inStub) {
        ram[kSledGo] = 1;   // let it go: the PIA, PORTB, JMP ($FFFC)
        const unsigned int w0 = bmonHead;
        uint32_t f1 = 0;
        const uint32_t t0 = XTHAL_GET_CCOUNT();
        bool sampled = false;
        while (XTHAL_GET_CCOUNT() - t0 < 240000000u * SLED_LOOP) {
            bmonTail = bmonHead;
            if (!sampled && XTHAL_GET_CCOUNT() - t0 >= 240000000u) {
                f1 = sledRtclok();
                sampled = true;
            }
        }
        r.frames = sledRtclok() - f1;
        r.writes = bmonHead - w0;
        r.ok = r.writes > 0 && r.frames >= 100;
    }
    return r.ok;
}
static inline __attribute__((always_inline)) void sledCycleLogHot(int c, const SledLoopCycle &r) {
    LOGHOT("SLED_LOOP: cycle %d: %s after %u ms, %s after %u us; then %u frames, %u writes in %d s: %s\n",
           c, r.caught ? DRAM_STR("caught") : DRAM_STR("NOT CAUGHT"), (unsigned)r.loopingMs,
           r.inStub ? DRAM_STR("in the stub") : DRAM_STR("NOT IN THE STUB"), (unsigned)r.stubUs,
           (unsigned)r.frames, (unsigned)r.writes, SLED_LOOP, r.ok ? DRAM_STR("ok") : DRAM_STR("FAILED"));
}

// The test loop (core0Loop()'s start, hot).
RTC_IRAM_ATTR __attribute__((noinline)) static void sledLoop() {
#if defined(SLED_LOOP_RESTART) && SLED_LOOP_RESTART > 0
    volatile uint8_t *const ram = atariRam;
    const int c = (int)sledRestart.cycles;   // cycles done before this boot
    sledLoopBase = c;
    sledRestartPending = false;   // (csim's main reboot keeps its globals)
    SledLoopCycle &r = sledLoopLog[0];
    sledLoopN = 1;
    sledCycle(r, false);
    sledCycleLogHot(c + 1, r);
    if (!r.caught && sledResult.clockedMs == 0) {
        // No bus clock in the whole 30 s wait: the Atari is off, not a
        // sled failure. With a Sidecar, boot.sh's flash of the Sidecar
        // lets main boot its old image with the Atari powered off (the
        // last run's end), and a failure exit's core then ended the next
        // run as "main crashed".
        CORE0_EXIT_HOT(1, "6 SLED_LOOP: cycle %u: no bus clock in 30 s (the Atari off)", (uint32_t)(c + 1));
        return;
    }
    if (!r.ok) {
        CORE0_EXIT_HOT(1, "-7 SLED_LOOP: cycle %u failed", (uint32_t)(c + 1));
        return;
    }
    sledRestart.cycles = c + 1;
    sledRestart.catchMsSum += r.loopingMs;
    if (r.loopingMs > sledRestart.maxCatchMs) sledRestart.maxCatchMs = r.loopingMs;
    if (c + 1 >= SLED_LOOP_RESTART) {
        CORE0_EXIT_HOT(1, "0 SLED_LOOP: all %u cycles passed, main restarted under each", (uint32_t)(c + 1));
        return;
    }
    // Park the 6502 for the restart: catch the running OS, the stub, go 2.
    sledRearm();
    sledRun();
    if (!sledResult.inStub) {
        CORE0_EXIT_HOT(1, "-7 SLED_LOOP: cycle %u: the park's catch failed", (uint32_t)(c + 1));
        return;
    }
    bmonRdTail = bmonRdHead;
    sledLoopRun = 0;
    ram[kSledGo] = 2;
    const uint32_t t0 = XTHAL_GET_CCOUNT();
    while (!sledLoopSeen(kSledPark) && XTHAL_GET_CCOUNT() - t0 < 240000u * 100)
        bmonTail = bmonHead;
    if (sledLoopRun < kSledLoopReads) {
#ifdef CSIM
        LOG("csim: not parked: native $3000-$3002 %02x %02x %02x, C=%d PC=%04x\n", MEMORY_mem[0x3000], MEMORY_mem[0x3001], MEMORY_mem[0x3002], CPU_regP & 1, CPU_regPC);
        for (int k = 16; k > 0; k--) LOG("csim:   read %04x\n", sledR0Addr(bmonRdArray[(bmonRdHead - k) & bmonRdArraySzMask].r0));
#endif
        CORE0_EXIT_HOT(1, "-7 SLED_LOOP: cycle %u: not parked at $3000", (uint32_t)(c + 1));
        return;
    }
    sledParkUs = (XTHAL_GET_CCOUNT() - t0) / 240;
    sledRestartPending = true;   // threadFunc() restarts main, cold
#else
    for (int c = 0; c < kSledLoopCycles; c++) {
        SledLoopCycle &r = sledLoopLog[c];
        sledLoopN = c + 1;
        sledCycle(r, c > 0);
        sledCycleLogHot(c + 1, r);
        if (!r.ok) {
            CORE0_EXIT_HOT(1, "-7 SLED_LOOP: cycle %u failed", (uint32_t)(c + 1));
            return;
        }
    }
    CORE0_EXIT_HOT(1, "0 SLED_LOOP: all %u cycles passed", (uint32_t)kSledLoopCycles);
#endif
}

// The exit report's table (cold).
static void sledLoopReport() {
    for (int c = 0; c < sledLoopN; c++) {
        const SledLoopCycle &r = sledLoopLog[c];
        LOG("SLED_LOOP: cycle %2d: %s after %u ms, %s after %u us; then %u frames, %u writes in %d s: %s\n",
            sledLoopBase + c + 1, r.caught ? "caught" : "NOT CAUGHT", (unsigned)r.loopingMs,
            r.inStub ? "in the stub" : "NOT IN THE STUB", (unsigned)r.stubUs,
            (unsigned)r.frames, (unsigned)r.writes, SLED_LOOP, r.ok ? "ok" : "FAILED");
    }
#if defined(SLED_LOOP_RESTART) && SLED_LOOP_RESTART > 0
    if (sledRestart.cycles)
        LOG("SLED_LOOP: %u of %d cycles passed across main's restarts; catch mean %u ms, max %u ms\n",
            (unsigned)sledRestart.cycles, (int)SLED_LOOP_RESTART,
            (unsigned)(sledRestart.catchMsSum / sledRestart.cycles), (unsigned)sledRestart.maxCatchMs);
#endif
}
#endif

// The sled's results, cold (the exit report, the safe reboot's cold
// handler): its summary line and its ring dumps.
static void sledLandingReport() {
    if (!sledResult.ran) return;
    if (sledResult.noClock) {
        LOG("SLED: no bus clock at core 0's loop start (the Atari off): the real map at once, no flood\n");
        return;
    }
    {   // the 6502 before the flood: parked in native RAM, or running
        int park104 = 0, park3000 = 0, n = 0;
        for (int i = 0; i < kSledDumpReads; i++) {
            const uint16_t a = sledResult.rd[0][i];
#ifdef CSIM
            if (a == 0xffff) continue;   // atari800's idle cycles of a taken branch
#endif
            n++;
            park104 += (uint16_t)(a - 0x0104) < 3u;
            park3000 += (uint16_t)(a - 0x3000) < 3u;
        }
        LOG("SLED: before the flood the 6502 was %s\n",
            n > 0 && park104 == n    ? "parked at $0104 (the safe reboot's stack wait)"
            : n > 0 && park3000 == n ? "parked at $3000 (the loop test's park)"
                                     : "running (not in a park loop)");
    }
    for (int d = 0; d < sledResult.dumps && d < 3; d++) {
        const char *why = sledResult.why[d];
        char line[160];
        int n = 0;
        for (int i = 0; i < kSledDumpReads; i++) n += snprintf(line + n, sizeof(line) - n, " %04x", sledResult.rd[d][i]);
        LOG("SLED: %s: last reads%s\n", why, line);
        n = 0;
        for (int i = 0; i < kSledDumpWrites; i++) n += snprintf(line + n, sizeof(line) - n, " %04x", sledResult.wr[d][i]);
        LOG("SLED: %s: last writes%s (%u reads, %u writes logged since %s)\n", why, line,
            sledResult.rdN[d], sledResult.wrN[d], d == 0 ? "core 1 started" : "the flood");
    }
    LOG("SLED: %s after %u ms, %s after %u us more; the real map back, the stub let go from core0Loop()\n",
        sledResult.caught ? "looping at $4C4C" : "NOT CAUGHT (timed out)", (unsigned)sledResult.loopingMs,
        sledResult.inStub ? "in the stub" : "NOT IN THE STUB", (unsigned)sledResult.stubUs);
}
#endif

#if A8BB_SLED && defined(SLED_CAPTURE) && SLED_CAPTURE   // -DSLED_CAPTURE=1
// The exit report's part (cold): what the capture saw after the release.
static void sledCaptureReport() {
    const int n = sledCapN < kSledCapWrites ? sledCapN : kSledCapWrites;
    LOG("SLED_CAPTURE: the first %d writes after the release (addr=byte portb; byte only where main sees it):\n", n);
    for (int i = 0; i < n; i += 8) {
        char line[200];
        int k = 0;
        for (int j = i; j < n && j < i + 8; j++)
            k += snprintf(line + k, sizeof(line) - k, " %04x=%02x/%02x", sledCapWrites[j].addr,
                          sledCapWrites[j].val, sledCapWrites[j].portb);
        LOG("SLED_CAPTURE: w%3d%s\n", i, line);
    }
    for (int s = 0; s < sledSnapsTaken && s < kSledSnaps; s++) {
        char line[200];
        int k = 0;
        for (int i = 0; i < kSledSnapReads; i++)
            k += snprintf(line + k, sizeof(line) - k, " %04x", sledSnap[s][i]);
        LOG("SLED_CAPTURE: reads %u ms after:%s\n", (unsigned)kSledSnapAfterMs[s], line);
    }
}
#endif

// Halt latency (2026-12-07): a held 6502's A15 decays after ~1 ms (.1 and
// .8), and a halt lasts until core 0 drains its write and resumes it. At
// each halting write: an upper bound on how long the 6502 has been held
// (below), bucketed <20/<100/<300/<1000/>=1000 us, per io: interval and in
// all, and the longest with the phase core 0 was in while the write waited
// (bmon.h's CORE0_PHASE()) and the halting write's address.
DRAM_ATTR uint32_t haltLatBuckets[5] = {}, haltLatTotal[5] = {};
DRAM_ATTR HaltLatMax haltLatMax = {}, haltLatMaxAll = {};
DRAM_ATTR uint32_t haltLatDrainAt = 0;
// The bound (2026-12-07 evening; the backlog-wide "away" above missed a
// >7 ms hold on .8 that the analyzer saw, RDY low through a whole 7.86 ms
// capture): core 0 notes each time it looks at the write ring's head
// (haltObserve(): every write drain, every read drain, the end of a PBI
// request, every backlog drop) and, when the head has moved, keeps the old
// head and the last time it saw it. An entry at index i arrived after the
// newest such record with head <= i: the halt lasted at most from then to
// the resume. The record also keeps core 0's phase when it first saw the
// new head: what it had been doing while the entry waited unseen.
struct HaltObs { uint32_t head, lastSeen; uint16_t phaseAddr; uint8_t phase; };
static constexpr int kHaltObs = 32;
DRAM_ATTR static HaltObs haltObs[kHaltObs];
DRAM_ATTR static uint32_t haltObsN = 0, haltObsHead = 0, haltObsSeen = 0;
IRAM_ATTR void haltObserve(uint32_t head, uint32_t now) {
    if (head != haltObsHead) {
        haltObs[haltObsN++ % kHaltObs] = HaltObs{haltObsHead, haltObsSeen, core0PhaseAddr, core0Phase};
        haltObsHead = head;
    }
    haltObsSeen = now;
}
// Names for hot logs (LOGHOT reads its arguments: DRAM only, so no flash
// string tables or switch jump tables): backlog-drop sites (main.h's
// kDrop*) and core0Phase (bmon.h's PH_*; main.h's haltLatPhaseName() is
// for cold logs).
DRAM_ATTR static const char kDs0[] = "resume", kDs1[] = "halt", kDs2[] = "pbi caller", kDs3[] = "pbi end",
                            kDs4[] = "stack wait", kDs5[] = "pbi no-wait", kDs6[] = "pbi sidecar";
DRAM_ATTR static const char *const kDropSiteNames[] = {kDs0, kDs1, kDs2, kDs3, kDs4, kDs5, kDs6};
static inline const char *dropSiteName(uint8_t site) { return kDropSiteNames[site < 7 ? site : 6]; }
DRAM_ATTR static const char kPh0[] = "loop", kPh1[] = "write", kPh2[] = "reads", kPh3[] = "util", kPh4[] = "key",
                            kPh5[] = "sec", kPh6[] = "irq", kPh7[] = "pbi", kPh8[] = "fakesio", kPh9[] = "poll",
                            kPhX[] = "?";
DRAM_ATTR static const char *const kHotPhaseNames[] = {kPh0, kPh1, kPh2, kPh3, kPh4, kPh5, kPh6, kPh7, kPh8, kPh9, kPhX};
static inline const char *hotPhaseName(uint8_t p) { return kHotPhaseNames[p < 10 ? p : 10]; }

// Halts held over kHaltLongUs: the first kHaltLongLogs a run logged after
// the resume (haltLongReport()), the last kept for the exit report.
static constexpr uint32_t kHaltLongUs = 2000;
static constexpr int kHaltLongLogs = 16;
struct HaltLong { uint32_t us, unseenUs, handledUs, sec; uint16_t haltAddr, phaseAddr; uint8_t phase; bool approx; };
DRAM_ATTR uint32_t haltLongCount = 0;
DRAM_ATTR HaltLong haltLongLast = {};
DRAM_ATTR static bool haltLongPending = false;
// SWAP_HALT (2026-12-16): the halts likeliest to disturb the held 6502,
// each logged live (the first kHaltNoteLogs a run, LOGHOT after the
// resume: in order with the LOG: lines a failing program writes, e.g.
// cmphalt's) and the last kHaltNoteRing kept for the exit report. Which:
// a swap halt EVICT_LIGHT didn't light (no held address found, the held
// address in the bank window, the decode unverified, the byte not main's)
// or found doubtful after, and any halt held kHaltNoteUs or more. .1's
// transient zeros in one read of D1:A (2026-12-15, under 1.36M swap halts
// of ~1.9 ms, 15 of them unlit) couldn't be lined up with any halt.
enum : uint8_t {
    kHnLong = 0x01, kHnNoAddr = 0x02, kHnWindow = 0x04, kHnUnverified = 0x08, kHnUnlit = 0x10, kHnDoubtful = 0x20,
};
static constexpr uint32_t kHaltNoteUs = 3000;
static constexpr uint32_t kHaltNoteLogs = 256;
static constexpr int kHaltNoteRing = 32;
struct HaltNote { uint32_t idx, sec, us; uint16_t haltAddr, held; uint8_t kind; };
DRAM_ATTR static HaltNote haltNotes[kHaltNoteRing];
DRAM_ATTR uint32_t haltNoteCount = 0;
DRAM_ATTR static bool haltNotePending = false;
// This halt's EVICT_LIGHT outcome (evictLightBegin()/evictLightEnd()), taken
// by haltLatNote() after.
DRAM_ATTR static uint8_t haltNoteKind = 0;
DRAM_ATTR static uint16_t haltNoteHeld = 0;
DRAM_ATTR static const char kHnS0[] = " long", kHnS1[] = " no-held-address", kHnS2[] = " in-bank-window",
                            kHnS3[] = " unverified", kHnS4[] = " unlit", kHnS5[] = " doubtful";
DRAM_ATTR static const char *const kHaltNoteNames[] = {kHnS0, kHnS1, kHnS2, kHnS3, kHnS4, kHnS5};
// kind's names into out (DRAM: LOGHOT's %s), no library calls (hot).
static IRAM_ATTR void haltNoteKindText(uint8_t kind, char *out, int size) {
    int n = 0;
    for (int b = 0; b < 6; b++) {
        if (!(kind & (1u << b))) continue;
        for (const char *c = kHaltNoteNames[b]; *c && n < size - 1; c++) out[n++] = *c;
    }
    out[n] = 0;
}
#if defined(WR_RESAMPLE) && WR_RESAMPLE
// -DWR_RESAMPLE=1 (2026-12-22): core 1's three samples of each PORTB write's
// data (mmu.h's wrCheck: P5, the next read, 8 cycles on), compared at the
// halt. A difference means P5 caught the 6502's data still moving: the bank
// core 1 mapped from P5's byte isn't the one the 6502 wrote. Differences
// from the next read are logged live (the first kWrResampleLogs, after the
// resume, with the value before it), the late read's alone only the first
// kWrResampleLateLogs (it may land past phi2's fall); totals at the exit.
static constexpr uint32_t kWrResampleLogs = 64, kWrResampleLateLogs = 4;
DRAM_ATTR static uint32_t wrResampleN = 0, wrResampleDiff2 = 0, wrResampleDiff3 = 0, wrResampleDiff23 = 0;
DRAM_ATTR static uint32_t wrResampleBits2[8], wrResampleBits3[8];
DRAM_ATTR static uint8_t wrResamplePrev = 0xff;
DRAM_ATTR static bool wrResamplePending = false;
DRAM_ATTR static struct { uint32_t n, sec; uint8_t prev, p5, s2, s3; } wrResampleLast;
static IRAM_ATTR void wrResampleNote() {
    const uint8_t p5 = core1Hot.wrCheck.p5 >> bus.data.shift;
    const uint8_t s2 = core1Hot.wrCheck.s2 >> bus.data.shift;
    const uint8_t s3 = core1Hot.wrCheck.s3 >> bus.data.shift;
    const uint8_t prev = wrResamplePrev;
    wrResamplePrev = p5;
    wrResampleN++;
    if (p5 == s2 && p5 == s3) return;
    if (p5 != s2) wrResampleDiff2++;
    if (p5 != s3) wrResampleDiff3++;
    if (s2 != s3) wrResampleDiff23++;
    for (int b = 0; b < 8; b++) {
        if ((p5 ^ s2) & (1u << b)) wrResampleBits2[b]++;
        if ((p5 ^ s3) & (1u << b)) wrResampleBits3[b]++;
    }
    if (p5 != s2) {
        wrResampleLast = {wrResampleN, (uint32_t)elapsedSec, prev, p5, s2, s3};
        if (wrResampleDiff2 <= kWrResampleLogs) wrResamplePending = true;
    } else if (wrResampleDiff3 - wrResampleDiff2 <= kWrResampleLateLogs) {   // late alone (roughly)
        wrResampleLast = {wrResampleN, (uint32_t)elapsedSec, prev, p5, s2, s3};
        wrResamplePending = true;
    }
}
static IRAM_ATTR __attribute__((noinline)) void wrResampleReport() {
    wrResamplePending = false;
    LOGHOT("WR_RESAMPLE: PORTB write %u: P5 $%02x, next read $%02x, late $%02x (before: $%02x) (%u s)\n",
           (unsigned)wrResampleLast.n, wrResampleLast.p5, wrResampleLast.s2, wrResampleLast.s3,
           wrResampleLast.prev, (unsigned)wrResampleLast.sec);
}
#endif
#ifndef CMPHALT_TRIGGER
// On by default with a Sidecar only: a standalone board v1 build has no
// IRAM to spare (verify_iram_hotspots.py: handlePbiRequestHot() reached
// core 1's bank with it, 2026-12-22).
#if defined(A8BB_SIDECAR) && A8BB_SIDECAR
#define CMPHALT_TRIGGER 1
#else
#define CMPHALT_TRIGGER 0
#endif
#endif
#if CMPHALT_TRIGGER
// CMPHALT_TRIGGER (2026-12-22; -DCMPHALT_TRIGGER=0 off): core 0 ends the
// run (-8) with core 1 frozen at once when cmphalt's compare finds a
// difference, so the bus rings end a few 6502 cycles after the bad read
// (the read ring ~1 ms back), where the HALT file's exit came after
// cmphalt's logging, seconds later. Two ways in: the read drain sees one
// of three pairs of reads in a row that only cmphalt's mismatch path makes
// (the cmphalt.EXE cmphalt.ld loads at a fixed address, as built since
// .1's failures): its JMP $2A20 ($28F3, then $2A20), then its JSR sprintf
// ($2AF4, $6554) and JSR logLine ($2AF7, $4423), a JSR's last read then
// its target; milliseconds apart, so the drain's laps (200k-550k a run:
// reads skipped) rarely miss all three; an address range alone fired on
// other programs loaded at $2000 (x.bat's copies). Or a program writes $A8
// to $D6F0 (board RAM). Not a store in cmphalt's loop: any change to
// cmphalt.c, even a call after the loop, made the compiler rebuild that
// loop (CMP ($86),Y, 104 cycles a byte against 121), and the failure may
// hang on that loop's exact bus pattern. Missed, the HALT file's -8 still
// follows. A change to cmphalt.c moves the pairs: check its build.
static constexpr DRAM_ATTR uint32_t cmphaltTrigPairs[3] = {0x28f32a20, 0x2af46554, 0x2af74423};
DRAM_ATTR uint32_t cmphaltTrigRdIdx = 0, cmphaltTrigWrHead = 0, cmphaltRdPrev = 0;
static IRAM_ATTR __attribute__((noinline)) void cmphaltTrigger(uint32_t rdIdx) {
    cmphaltTrigRdIdx = rdIdx;
    cmphaltTrigWrHead = bmonHead;
    CORE0_EXIT_HOT(1, "-8 CMPHALT_TRIGGER: cmphalt's compare found a difference (read %u)", rdIdx);
}
#endif
static IRAM_ATTR void haltNoteAdd(uint16_t haltAddr, uint32_t us) {
    uint8_t kind = haltNoteKind;
    haltNoteKind = 0;
    if (us >= kHaltNoteUs) kind |= kHnLong;
    if (!kind) return;
    haltNotes[haltNoteCount % kHaltNoteRing] =
        HaltNote{(uint32_t)haltCount, (uint32_t)elapsedSec, us, haltAddr, haltNoteHeld, kind};
    haltNoteCount++;
    if (haltNoteCount <= kHaltNoteLogs) haltNotePending = true;
}
static IRAM_ATTR __attribute__((noinline)) void haltNoteReport() {
    haltNotePending = false;
    const HaltNote &h = haltNotes[(haltNoteCount - 1) % kHaltNoteRing];
    DRAM_ATTR static char kinds[96];
    haltNoteKindText(h.kind, kinds, sizeof(kinds));
    LOGHOT("SWAP_HALT: %u: halt %u at $%04x held %u us, held address $%04x:%s (%u s)\n", (unsigned)haltNoteCount,
           (unsigned)h.idx, h.haltAddr, (unsigned)h.us, h.held, kinds, (unsigned)h.sec);
}

IRAM_ATTR void haltLatNote(uint16_t haltAddr, uint32_t haltIdx) {
    const uint32_t now = XTHAL_GET_CCOUNT();
    const uint32_t handled = (now - haltLatDrainAt) / 240U;   // the write's handling (mmuOnChange())
    // The newest record whose head didn't include the halting write yet.
    const HaltObs *r = nullptr;
    const uint32_t n = haltObsN < kHaltObs ? haltObsN : kHaltObs;
    for (uint32_t k = 1; k <= n; k++) {
        const HaltObs &o = haltObs[(haltObsN - k) % kHaltObs];
        if ((int)(haltIdx - o.head) >= 0) { r = &o; break; }
    }
    const bool approx = r == nullptr;   // older than the history: at least this
    if (approx) r = &haltObs[(haltObsN - n) % kHaltObs];
    const uint32_t us = (now - r->lastSeen) / 240U;
    const uint32_t unseen = us > handled ? us - handled : 0;
    const int b = us < 20 ? 0 : us < 100 ? 1 : us < 300 ? 2 : us < 1000 ? 3 : 4;
    haltLatBuckets[b]++;
    haltLatTotal[b]++;
    if (us > haltLatMax.us)
        haltLatMax = HaltLatMax{us, handled, r->phaseAddr, haltAddr, r->phase, (uint32_t)elapsedSec};
    if (us > haltLatMaxAll.us)
        haltLatMaxAll = haltLatMax;
    haltNoteAdd(haltAddr, us);
    if (us >= kHaltLongUs) {
        haltLongCount++;
        haltLongLast = HaltLong{us, unseen, handled, (uint32_t)elapsedSec, haltAddr, r->phaseAddr, r->phase, approx};
        if (haltLongCount <= kHaltLongLogs) haltLongPending = true;
    }
}
static IRAM_ATTR __attribute__((noinline)) void haltLongReport() {
    haltLongPending = false;
    const HaltLong &h = haltLongLast;
    LOGHOT("HALT_LONG: %u: halt at $%04x held up to %s%u us: unseen %u us (core 0 then in %s %04x), handled %u us (%u s)\n",
           (unsigned)haltLongCount, h.haltAddr, h.approx ? DRAM_STR(">=") : DRAM_STR(""), (unsigned)h.us, (unsigned)h.unseenUs,
           hotPhaseName(h.phase), h.phaseAddr, (unsigned)h.handledUs, (unsigned)h.sec);
}

// Backlog drops (2026-12-07): every place that discards the write backlog
// (bmonTail = bmonHead) goes through here, which counts the halting writes
// ($D3xx: PORTB's page) among what it discards. A halting write dropped
// leaves the 6502 held with nobody to resume it, or resumed with its PORTB
// change never applied. The first kHaltLongLogs a run are logged from
// core0_utilityTasks(); the totals and the last in the exit report.
DRAM_ATTR uint32_t haltDropCount = 0, haltDropBySite[7] = {};
struct HaltDrop { uint16_t addr; uint8_t site; uint32_t n, sec; };
DRAM_ATTR HaltDrop haltDropLast = {};
DRAM_ATTR static bool haltDropPending = false;
IRAM_ATTR void bmonDropWrites(uint8_t site) {
    const unsigned int head = bmonHead;
    const unsigned int n = head - bmonTail;
    for (unsigned int i = bmonTail, k = 0; i != head && k < 64; i++, k++) {
        const uint16_t a = r0ToAddr(bmonArray[i & bmonArraySzMask].r0 >> bmonR0Shift);
        if (pageNr(a) == pageNr_d301) {
            haltDropCount++;
            haltDropBySite[site]++;
            haltDropLast = HaltDrop{a, site, n, (uint32_t)elapsedSec};
            if (haltDropCount <= kHaltLongLogs) haltDropPending = true;
            break;
        }
    }
    bmonTail = head;
    haltObserve(head, XTHAL_GET_CCOUNT());
}
IRAM_ATTR void haltDropReport() {
    haltDropPending = false;
    const HaltDrop &d = haltDropLast;
    LOGHOT("HALT_DROP: %u: halting write $%04x dropped with a backlog of %u at %s (%u s)\n", (unsigned)haltDropCount,
           d.addr, (unsigned)d.n, dropSiteName(d.site), (unsigned)d.sec);
}

// Writes queued after a halting write (2026-12-07): the halting branch drops
// the write backlog (bmonTail = bmonHead), safe only if the 6502 was held
// at that write and nothing followed it. A write that did (the halt not
// holding: the resume-halt race, a PORTB write lost) is counted; the first
// kHaltRunOnLogs per run are logged after the resume (LOGHOT: halting write,
// writes after it, the first three of them), the last kept for the exit
// report. An RMW's second write (same address) or pushes right after a
// halting stack write (HALT_STRESS) are expected: RDY doesn't stop writes.
static constexpr int kHaltRunOnLogs = 16;
struct HaltRunOn { uint16_t haltAddr, w[3]; uint32_t n, sec; };
DRAM_ATTR uint32_t haltRunOnHalts = 0, haltRunOnWrites = 0, haltRunOnSameAddr = 0;
DRAM_ATTR HaltRunOn haltRunOnLast = {};
DRAM_ATTR static bool haltRunOnPending = false;
static IRAM_ATTR inline uint16_t bmonWrAddrAt(unsigned int i) {
    return r0ToAddr(bmonArray[i & bmonArraySzMask].r0 >> bmonR0Shift);
}
// At the halting write, before the drop (bmonTail is past the halting write).
static IRAM_ATTR inline void haltRunOnCheck(uint16_t haltAddr) {
    const unsigned int head = bmonHead;
    const unsigned int n = head - bmonTail;
    if (n == 0) return;
    const uint16_t w0 = bmonWrAddrAt(bmonTail);
    if (n == 1 && w0 == haltAddr) { haltRunOnSameAddr++; return; }   // an RMW's second write
    haltRunOnHalts++;
    haltRunOnWrites += n;
    haltRunOnLast = HaltRunOn{haltAddr, {w0, n > 1 ? bmonWrAddrAt(bmonTail + 1) : (uint16_t)0,
                              n > 2 ? bmonWrAddrAt(bmonTail + 2) : (uint16_t)0}, n, (uint32_t)elapsedSec};
    if (haltRunOnHalts <= kHaltRunOnLogs) haltRunOnPending = true;
}
// After the resume (a LOGHOT mustn't lengthen the halt).
static IRAM_ATTR __attribute__((noinline)) void haltRunOnReport() {
    haltRunOnPending = false;
    const HaltRunOn &r = haltRunOnLast;
    LOGHOT("HALT_RUNON: %u: halting write $%04x then %u writes: $%04x $%04x $%04x (%u s)\n",
           (unsigned)haltRunOnHalts, r.haltAddr, (unsigned)r.n, r.w[0], r.w[1], r.w[2], (unsigned)r.sec);
}

#if defined(CSIM) && defined(CSIM_BUS_CYCLE)
extern "C" int csim_board_halted_peek(void);   // csim/a800/csim_atari800.cpp
#endif
#if defined(CSIM) && defined(CSIM_BUS_CYCLE)
// CSIM_HALT_JITTER_US=<max> (csim, 2026-12-17): each halt is held a further
// 0..max us (uniform) before its release, as if core 0 took that much
// longer (a swap's copy, a slow pass): the release lands elsewhere against
// the 6502's program, ANTIC's DMA and the interrupts. The waits come from
// their own generator seeded by CSIM_SEED: a seed's run repeats exactly,
// and seeds differ. Unset or 0: off. Counted at the exit (haltJitter...).
static int csimHaltJitterUs = -1;
static uint32_t csimHaltJitterState;
static uint64_t csimHaltJitterTotalUs = 0, csimHaltJitterCount = 0;
static void csimHaltJitter() {
    if (csimHaltJitterUs < 0) {
        const char *e = getenv("CSIM_HALT_JITTER_US");
        csimHaltJitterUs = e ? atoi(e) : 0;
        if (csimHaltJitterUs < 0) csimHaltJitterUs = 0;
        csimHaltJitterState = csim_seeded(0x85EBCA6BU);
        if (csimHaltJitterUs) {
            LOG("csim: CSIM_HALT_JITTER_US=%d: each halt held 0-%d us more (CSIM_SEED's sequence)\n",
                csimHaltJitterUs, csimHaltJitterUs);
            atexit([] {
                printf("csim halt jitter: %llu halts, %llu us added (max %d us each)\n",
                       (unsigned long long)csimHaltJitterCount, (unsigned long long)csimHaltJitterTotalUs,
                       csimHaltJitterUs);
            });
        }
    }
    if (csimHaltJitterUs == 0) return;
    csimHaltJitterState ^= csimHaltJitterState << 13;
    csimHaltJitterState ^= csimHaltJitterState >> 17;
    csimHaltJitterState ^= csimHaltJitterState << 5;
    const uint32_t us = csimHaltJitterState % uint32_t(csimHaltJitterUs + 1);
    csimHaltJitterTotalUs += us;
    csimHaltJitterCount++;
    const uint32_t t0 = XTHAL_GET_CCOUNT();   // CCOUNT reads yield: the halted cycles go on
    while (XTHAL_GET_CCOUNT() - t0 < 240U * us) {}
}
#endif

IRAM_ATTR void resume6502() { 
#if defined(CSIM) && defined(CSIM_BUS_CYCLE)
    csimHaltJitter();
#endif
    bmonDropWrites(kDropResume);
    // Release halt_ for two read cycles, not a blind 15 ticks: a halting
    // write inside the old window lost its halt (the resume-halt race).
    // Core 1 applies pinReleaseMask at each cycle's P1; the read ring's
    // head, noted after setting the bit, passes 2 once a read cycle that
    // loaded the bit has finished (the first may have loaded it before).
    // The bit is gone again ~2 cycles after the release; the 6502's next
    // halting write (STA abs) is at least 4 cycles after its halted read.
    // Core 1 is untouched: tried and dropped (2026-11-19), core 1 clearing
    // the bit in its read tail broke .1's boot (an RDY edge mid-cycle, a
    // store loaded by the next P1) and the bench's FAKE_SIO bank test.
    // Bounded (20 us), as the blind wait was.
    mmuState.pinReleaseMask |= bus.halt_.mask;
    const unsigned int mark = bmonRdHead;
    const uint32_t t0 = XTHAL_GET_CCOUNT();
    while (bmonRdHead - mark < 2U && XTHAL_GET_CCOUNT() - t0 < 240U * 20U) {}
    mmuState.pinReleaseMask &= haltMaskNOT;
    if (bmonRdHead - mark < 2U) {
        resumeTimeouts++;
#if defined(CSIM) && defined(CSIM_BUS_CYCLE)
        LOG("csim: resume6502() timeout: %u reads in %u ticks; halt_ %s\n", bmonRdHead - mark,
            (unsigned)(XTHAL_GET_CCOUNT() - t0), csim_board_halted_peek() ? "held" : "released");
#endif
    }
    wedgeRearm(bmonRdHead);   // the halted 6502's repeated reads don't count
}

// EVICT_LIGHT (2026-12-13; -DEVICT_LIGHT=0 off, 1 on (the default), 2 on
// or off at random per boot, logged): the light byte in production, on the
// halts that swap a bank in from PSRAM (the long ones: ~1.2 ms at most).
// The A15 drift work (TODO.md) found main serving $00 at the held address
// through a long hold, the real byte back before the release, took the
// held 6502's address drift on the 800XLs from most holds to none
// (-DHALT_LIGHT in HALT_HOLD_US's stretched holds, which found the held
// address by counting ~300 us of reads: too slow here). Here it is decoded
// at once: the halting write is a STA/STX/STY abs (the PORTB write), so
// the read ring's newest reads hold its three fetches p, p+1, p+2 and then
// the held opcode fetch at p+3, repeated while halted, ANTIC's DMA reads
// interleaved. Lit only where main serves the byte (its page's read ctrl:
// data and extSel_, no MPD) outside the bank window ($4000-$7FFF, whose
// memory the swap moves); the real byte goes back just before the release
// (resume6502(), whose release waits for two reads: the 6502 latches the
// released cycle's byte, served from the restored memory). Before it's
// lit the decode is verified on the next 48 reads (the user: a swap's halt
// has the time); at the restore it is checked again against the reads
// meanwhile (the held address's share). -DEVICT_LIGHT_ALL=1 (a test knob): every PORTB halt lit, swap or
// not (csim never swaps: its banks are all "SRAM").
#ifndef EVICT_LIGHT
#define EVICT_LIGHT 1
#endif
#if EVICT_LIGHT
static constexpr unsigned kEvictLightScan = 512;   // reads back from the head searched (~290 us)
static constexpr unsigned kEvictLightGap = 8;      // DMA reads allowed between the STA's fetches
static constexpr unsigned kEvictLightMinHeld = 3;  // held reads after the STA's fetches, at least
static constexpr unsigned kEvictLightVerifyReads = 48;   // reads watched before lighting
static constexpr unsigned kEvictLightVerifyMin = 8;      // the held address among them, at least
DRAM_ATTR uint32_t evictLightOn = 0;
DRAM_ATTR uint32_t evictLightSwaps = 0, evictLightLit = 0, evictLightUnlit = 0, evictLightWindow = 0,
                   evictLightNoAddr = 0, evictLightConfirmed = 0, evictLightDoubtful = 0;
DRAM_ATTR uint16_t evictLightLastAddr = 0, evictLightLastDoubt = 0;
DRAM_ATTR uint32_t evictLightUnchecked = 0, evictLightUnverified = 0;
DRAM_ATTR uint16_t evictLightLastUnverified = 0;
DRAM_ATTR uint32_t evictLightDoubtCnt = 0, evictLightDoubtN = 0, evictLightDoubtOtherCnt = 0;
DRAM_ATTR uint16_t evictLightDoubtOther = 0;
DRAM_ATTR uint16_t evictLightMiss[24] = {};   // the last no-address decode's newest reads, for the exit report
DRAM_ATTR static unsigned evictLightHead = 0;   // bmonRdHead at the decode
struct EvictLight { volatile uint8_t *at; uint16_t addr; uint8_t was; };
DRAM_ATTR static EvictLight evictLight = {};
DRAM_ATTR static uint16_t evictLightRing[kEvictLightScan];   // the newest reads' addresses, newest first

static IRAM_ATTR inline bool evictLightFind(uint16_t want, unsigned from, unsigned n, unsigned *at) {
    const unsigned end = from + kEvictLightGap + 1 < n ? from + kEvictLightGap + 1 : n;
    for (unsigned i = from; i < end; i++)
        if (evictLightRing[i] == want) { *at = i; return true; }
    return false;
}
// The held address (0: not found). For each of the newest reads as the
// candidate h, the newest h-1 older than it with h-2 and h-3 just before
// (each within kEvictLightGap reads), and h at least kEvictLightMinHeld
// times since that h-1: the commonest such h. (No share of the reads
// since: a badline's DMA can take most of them; csim, 2026-12-13.)
static IRAM_ATTR __attribute__((noinline)) uint16_t evictLightHeld() {
    // A dozen more reads first (~7 us; at most 20 us): the write can be seen
    // within ~1 us of it, before the held fetch has repeated. (A CCOUNT
    // poll: csim's core 0 yields there; loopNezDelay() is nothing in csim.)
    const unsigned h0 = bmonRdHead;
    const uint32_t t0 = XTHAL_GET_CCOUNT();
    while (bmonRdHead - h0 < 12U && XTHAL_GET_CCOUNT() - t0 < 240U * 20U) loopNezDelay(33);
    const unsigned head = bmonRdHead;
    evictLightHead = head;
    const unsigned n = kEvictLightScan;
    for (unsigned i = 0; i < n; i++)
        evictLightRing[i] = r0ToAddr(bmonRdArray[(head - 1 - i) & bmonRdArraySzMask].r0 >> bmonR0Shift);
    uint16_t best = 0;
    unsigned bestCnt = 0;
    for (unsigned c = 0; c < 8; c++) {
        const uint16_t h = evictLightRing[c];
        if (h == best) continue;
        unsigned k = 0;
        bool found = false;
        unsigned cnt = 0;
        for (unsigned i = 0; i < n; i++) {
            if (evictLightRing[i] == h) { cnt++; continue; }
            if (evictLightRing[i] != uint16_t(h - 1)) continue;
            unsigned j2, j3;
            if (evictLightFind(uint16_t(h - 2), i + 1, n, &j2) && evictLightFind(uint16_t(h - 3), j2 + 1, n, &j3)) {
                k = i;
                found = true;
                break;
            }
        }
        (void)k;
        if (found && cnt >= kEvictLightMinHeld && cnt > bestCnt) {
            best = h;
            bestCnt = cnt;
        }
    }
    return best;
}

// At a PORTB halt, before mmuOnChange(): light the held byte if a swap is
// ahead (or always: EVICT_LIGHT_ALL).
static IRAM_ATTR __attribute__((noinline)) void evictLightBegin() {
    evictLight.at = nullptr;
    haltNoteKind = 0;
#if !(defined(EVICT_LIGHT_ALL) && EVICT_LIGHT_ALL)
    if (!mmuSwapAhead()) return;
#endif
    evictLightSwaps++;
    if (!evictLightOn) return;
    const uint16_t h = evictLightHeld();
    haltNoteHeld = h;
    if (h == 0) {
        haltNoteKind = kHnNoAddr;
        evictLightNoAddr++;
        for (int i = 0; i < 24; i++) evictLightMiss[i] = evictLightRing[i];
        return;
    }
    if ((h & 0xc000) == 0x4000) { evictLightWindow++; haltNoteKind = kHnWindow; return; }
    // Verified before it's lit (a swap's halt has the time): the next
    // kEvictLightVerifyReads reads (~30 us; at most 100 us) watched, h among
    // them kEvictLightVerifyMin times or more (the held 6502 repeats it on
    // every cycle ANTIC doesn't take).
    {
        const unsigned v0 = bmonRdHead;
        for (const uint32_t t0 = XTHAL_GET_CCOUNT();
             bmonRdHead - v0 < kEvictLightVerifyReads && XTHAL_GET_CCOUNT() - t0 < 240U * 100U;)
            loopNezDelay(33);
        const unsigned v1 = bmonRdHead;
        unsigned cnt = 0;
        for (unsigned i = v0; i != v1 && i - v0 < 256U; i++)
            if (r0ToAddr(bmonRdArray[i & bmonRdArraySzMask].r0 >> bmonR0Shift) == h) cnt++;
        if (cnt < kEvictLightVerifyMin) {
            haltNoteKind = kHnUnverified;
            evictLightUnverified++;
            evictLightLastUnverified = h;
            return;
        }
        evictLightHead = v1;   // the restore's check counts from here
    }
    const int page = pageNr(h);
    L1Block *blk = mmuBlock(mmuState, page2L1Block(page));
    const uint16_t c = blk->ctrl[(page & pageInL1BlockMask) | PAGESEL_RD | PAGESEL_CPU];
    if (!((c & (uint16_t)bus.ctrlExtSel.mask) && (c & (uint16_t)bus.data.mask) && !(c & (uint16_t)bus.ctrlMpd.mask))) {
        evictLightUnlit++;
        haltNoteKind = kHnUnlit;
        return;
    }
    volatile uint8_t *p = &blk->pages[(page & pageInL1BlockMask) | PAGESEL_RD | PAGESEL_CPU][h & pageOffsetMask];
    evictLight = EvictLight{p, h, *p};
    *p = 0x00;
    evictLightLit++;
    evictLightLastAddr = h;
}

// Before resume6502(): the real byte back; the decode checked against the
// reads since it (the newest 1024 at most): the held address a quarter or
// more of them (ANTIC's DMA takes up to about half a line's cycles);
// unchecked under 32 reads (a short halt: EVICT_LIGHT_ALL's).
static IRAM_ATTR __attribute__((noinline)) void evictLightEnd() {
    if (evictLight.at == nullptr) return;
    *evictLight.at = evictLight.was;
    evictLight.at = nullptr;
#ifndef CSIM
    __asm__ __volatile__("memw" ::: "memory");   // the byte stored before the release's store
#else
    __asm__ __volatile__("" ::: "memory");
#endif
#if defined(EVICT_LIGHT_ALL) && EVICT_LIGHT_ALL
    // The test knob's short halts: held on until 64 reads (at most 100 us)
    // so the decode can be checked.
    for (const uint32_t t0 = XTHAL_GET_CCOUNT(); bmonRdHead - evictLightHead < 64U && XTHAL_GET_CCOUNT() - t0 < 240U * 100U;)
        loopNezDelay(33);
#endif
    const unsigned head = bmonRdHead;
    const unsigned n = head - evictLightHead < 1024U ? head - evictLightHead : 1024U;
    if (n < 32) {
        evictLightUnchecked++;
        return;
    }
    unsigned cnt = 0;
    for (unsigned i = 0; i < n; i++)
        if (r0ToAddr(bmonRdArray[(head - 1 - i) & bmonRdArraySzMask].r0 >> bmonR0Shift) == evictLight.addr) cnt++;
    if (4 * cnt >= n) {
        evictLightConfirmed++;
    } else {
        haltNoteKind |= kHnDoubtful;
        evictLightDoubtful++;
        evictLightLastDoubt = evictLight.addr;
        evictLightDoubtCnt = cnt;
        evictLightDoubtN = n;
        unsigned top = 0;   // the commonest other address among those reads (a wrong decode's real one)
        for (unsigned i = 0; i < n && i < 64; i++) {
            const uint16_t a = r0ToAddr(bmonRdArray[(head - 1 - i) & bmonRdArraySzMask].r0 >> bmonR0Shift);
            if (a == evictLight.addr || a == 0xffff) continue;
            unsigned c = 0;
            for (unsigned j = 0; j < n && j < 64; j++)
                if (r0ToAddr(bmonRdArray[(head - 1 - j) & bmonRdArraySzMask].r0 >> bmonR0Shift) == a) c++;
            if (c > top) { top = c; evictLightDoubtOther = a; evictLightDoubtOtherCnt = c; }
        }
    }
}
#endif

#if defined(HALT_HOLD_US) && HALT_HOLD_US > 0
// -DHALT_HOLD_US=<us> (2026-12-07): every HALT_HOLD_EVERY-th halt (default
// 1024), past HALT_HOLD_AFTER s (default 30), core 0 holds the 6502 halted
// that long before resuming it, watching the read ring meanwhile. .8's
// failures (three analyzer/ring catches, 2026-12-06/07) were a held address
// changing late in a halt of ~1 ms: A15 1->0 on the halted 6502's own
// cycles, right again after the release, the byte read at the wrong address
// latched. Here: the hold's reads counted by address; the commonest and an
// address one bit from it (any of A0-A15: since 2026-12-07 evening, SDX's
// PORTB writes are held at $0C9x, with A11/A10/A7 set), each seen 64+
// times, together a quarter or more of the hold's reads (the held 6502's
// are ~half: ANTIC's DMA the rest), all of one's before the first of the
// other, is a flip, logged (LOGHOT; the exit report keeps the
// last) with the reads held before it. csim's halt doesn't hold the 6502
// that long (its code runs on, which looked like flips before the one-
// address rule). A flip will usually crash the 6502 at the release (the
// BRK trap). HALT_HOLD_A15 (default 1): only hold a halt whose held
// address (the commonest address in its first 64 reads) has A15
// set (all three failures did; SDX's PORTB writes run at ~$0C9x, where
// there is no A15 to lose: 40,757 such holds on .8 saw nothing); others are
// released at once (~36 us), and the Nth halt after is tried. The exit report counts the
// held addresses by their top hex digit, skipped ones included.
#ifndef HALT_HOLD_A15
#define HALT_HOLD_A15 1
#endif
#ifndef HALT_HOLD_EVERY
#define HALT_HOLD_EVERY 1024
#endif
#ifndef HALT_HOLD_AFTER
#define HALT_HOLD_AFTER 30
#endif
// The hold's reads by address: an open-addressed table (hashed, linear
// probes), each address's count and its first and last read (from the
// hold's start); full: later addresses go uncounted. 32-bit counts and
// positions (2026-12-11; were 16-bit, saturating at 65535 reads, ~37 ms):
// holds of up to seconds (the 600XLs' drawn-out holds) order their reads.
struct HaltHoldSlot { uint16_t addr; uint32_t cnt, first, last; };
static constexpr int kHaltHoldSlots = 512;
DRAM_ATTR static HaltHoldSlot haltHoldTab[kHaltHoldSlots];
static IRAM_ATTR inline HaltHoldSlot *haltHoldFind(uint16_t a, bool insert) {
    unsigned int i = (a * 2654435761u) >> 23;   // 9 bits
    // At most 32 probes: a 10 ms hold's ~16,000 reads (mostly ANTIC's) fill
    // the table, and 512 probes a read then lapped the read ring (.3,
    // 2026-12-11: 450 laps in 352 holds). An address that finds no slot goes
    // uncounted (the held one is in by then).
    for (int n = 0; n < 32; n++, i = (i + 1) & (kHaltHoldSlots - 1)) {
        HaltHoldSlot &e = haltHoldTab[i];
        if (e.cnt == 0) {
            if (!insert) return nullptr;
            e.addr = a;
            return &e;
        }
        if (e.addr == a) return &e;
    }
    return nullptr;
}
static IRAM_ATTR inline HaltHoldSlot *haltHoldTop() {
    HaltHoldSlot *best = nullptr;
    for (HaltHoldSlot &e : haltHoldTab)
        if (e.cnt && (best == nullptr || e.cnt > best->cnt)) best = &e;
    return best;
}
// haltHoldRunOn: holds during which a write arrived (the 6502 not held:
// csim, whose halted code runs on; its STA $D301 then went with
// resume6502()'s backlog drop and nothing released it, -16 at the next
// fetch). Expected 0 on the hardware.
DRAM_ATTR uint32_t haltHolds = 0, haltHoldFlips = 0, haltHoldLaps = 0, haltHoldSkips = 0, haltHoldRunOn = 0;
DRAM_ATTR uint32_t haltHoldByNibble[17] = {};   // held address's top hex digit; [16] none found
DRAM_ATTR static uint32_t haltHoldCountdown = HALT_HOLD_EVERY;
// -DHALT_HOLD_DMA_OFF=1|2 (2026-12-11): playfield DMA off, to see whether
// ANTIC's DMA cycles during a hold take part in the A15 flips (they came
// only from holds after stack writes, mid-instruction: docs/DIAGNOSTICS.md).
// From 5 s on, core 0 writes 0 to SDMCTL ($022F, main's page 2 with
// AUTO_MIN_BASE_RAM=2K) whenever it isn't; the OS's VBI copies it to DMACTL.
// Refresh DMA (9 cycles a line) can't be turned off. =2: each boot picks
// on or off at random (logged), an interleaved A/B on one build. The hold
// reads' totals (all, and the held address's) show the difference: with
// DMA off the held 6502's share of a hold's reads rises.
#if defined(HALT_HOLD_DMA_OFF) && HALT_HOLD_DMA_OFF
DRAM_ATTR uint32_t haltHoldDmaOff = 0, haltHoldDmaOffWrites = 0;
#endif
DRAM_ATTR uint32_t haltHoldReadSum = 0, haltHoldTopSum = 0;
// -DHALT_LIGHT=1|2 (2026-12-12): the light byte in the stretched holds. The
// lead-in suite (v9/v10, shots 52-55) found main serving $00 at the held
// address through a hold, the real byte back only for its last 50 us (the
// 6502 latches the released cycle's byte alone), took the cartridge's and
// $90xx's A15 drift on .1 from 86-100% of holds to 0. Here: once the hold
// has decided its held address, if main serves that byte (its page's read
// control drives the data and extSel_, no MPD: the PBI ROM's region saw no
// help), main serves $00 there until kHaltLightRestoreUs before the release.
// Not where the Atari serves the byte itself (its RAM, its OS ROM): counted
// as unlit. =2: on or off at random each boot (logged), an A/B on one image.
#if defined(HALT_LIGHT) && HALT_LIGHT
#if HALT_HOLD_US < 1000
#error "-DHALT_LIGHT needs -DHALT_HOLD_US=1000 or more (the held address is decided ~300 us in)"
#endif
static constexpr uint32_t kHaltLightRestoreUs = 50;
DRAM_ATTR uint32_t haltLightOn = 0, haltLightHolds = 0, haltLightUnlit = 0;
#endif
#if defined(A15_PULLUP) && A15_PULLUP
DRAM_ATTR uint32_t a15PullupOn = 0;   // -DA15_PULLUP (setup())
#endif
DRAM_ATTR uint32_t haltHoldLastFlip[6] = {};   // hold, held address, flipped address, reads before, counts
// The flip rule above (the "strict" one) missed .1's flips (2026-12-11, the
// analyzers): A15 sags over ~250 us late in the hold, the address dithers
// between the two, and the flipped one lasts only the hold's last ~40 reads
// (main, whose threshold differs from the analyzer's, saw fewer). So, from
// the held address (decided from the first 64 reads), each hold is also
// classed by the address one bit from it with the most reads, if it has
// kHaltHoldFlipMin or more: "ended flipped" if its last read came after
// the held address's last (the 6502 latched the wrong byte at the release:
// a crash to expect), else "recovered" (a dip mid-hold). The last hold's
// class and its end's read index stay for the exit report, which says how
// many reads before the exit that hold ended: a BRK or a wedge a few
// hundred reads after a hold that ended flipped is that flip; one long
// after a clean hold is something else.
static constexpr uint16_t kHaltHoldFlipMin = 4;
DRAM_ATTR uint32_t haltHoldEndFlips = 0, haltHoldRecovered = 0, haltHoldHeldA15 = 0;
struct HaltHoldLastRec {
    uint32_t hold, endIdx;          // haltHolds then; the read index at the hold's end (bmonRdHead's count)
    uint16_t held, other;           // the held address; the one bit from it with the most reads (or 0)
    uint32_t heldCnt, otherCnt, otherFirst, total;
    uint8_t cls;                    // 0 clean, 1 recovered, 2 ended flipped
};
DRAM_ATTR HaltHoldLastRec haltHoldLast = {};
DRAM_ATTR static uint32_t haltHoldFlipLogs = 0;
DRAM_ATTR static const char kHaltHoldEnded[] = "ENDED FLIPPED", kHaltHoldRecov[] = "recovered";   // hot %s args: DRAM
// A hold that saw writes: the halting write, the held address, the first
// write's address and when it was seen (us into the hold), the last read
// before it was seen, the writes in all. The first kHaltRunOnLogs logged
// after the resume; the last kept for the exit report.
struct HaltHoldRunOnRec { uint16_t haltAddr, heldAddr, firstWrite, readBefore; uint32_t us, n, hold; };
DRAM_ATTR HaltHoldRunOnRec haltHoldRunOnLast = {};
DRAM_ATTR static bool haltHoldRunOnPending = false;
static IRAM_ATTR __attribute__((noinline)) void haltHoldRunOnReport() {
    haltHoldRunOnPending = false;
    const HaltHoldRunOnRec &r = haltHoldRunOnLast;
    LOGHOT("HALT_HOLD: hold %u saw %u writes: halting write $%04x, held $%04x, first write $%04x at %u us after read $%04x\n",
           (unsigned)r.hold, (unsigned)r.n, r.haltAddr, r.heldAddr, r.firstWrite, (unsigned)r.us, r.readBefore);
}

static IRAM_ATTR __attribute__((noinline)) void haltHold(uint16_t haltAddr) {
    if (elapsedSec <= HALT_HOLD_AFTER || --haltHoldCountdown != 0)
        return;
    haltHoldCountdown = HALT_HOLD_EVERY;
    for (HaltHoldSlot &e : haltHoldTab) e.cnt = 0;
    const unsigned int start = bmonRdHead;
    const unsigned int wrStart = bmonHead;
    unsigned int scan = start;
    const uint32_t t0 = XTHAL_GET_CCOUNT();
    bool decided = false;
    uint16_t heldAddr = 0, firstWrite = 0, readBefore = 0;
    uint32_t firstWriteUs = 0;
    bool sawWrite = false;
    // The classing's tracked address: the commonest after 512 reads (by
    // then the held 6502's reads, ~half of all, outnumber any one ANTIC
    // address), and its 16 one-bit neighbours counted from there on
    // directly, not in the table: a long hold's ANTIC fetches (a 10 ms hold:
    // ~16,000 reads) fill the table's 512 slots before a late flip arrives.
    HaltHoldSlot nb[17];   // [0-15] trackAddr ^ (1 << k); [16] trackAddr
#if defined(HALT_LIGHT) && HALT_LIGHT
    volatile uint8_t *lightAt = nullptr;   // the held byte while main serves $00 there
    uint8_t lightWas = 0;
#endif
    uint16_t trackAddr = 0;
    bool tracking = false;
    for (;;) {
        const bool done = XTHAL_GET_CCOUNT() - t0 >= 240U * HALT_HOLD_US;
        const unsigned int head = bmonRdHead;
        if (!sawWrite && bmonHead != wrStart) {
            sawWrite = true;
            firstWriteUs = (XTHAL_GET_CCOUNT() - t0) / 240U;
            firstWrite = bmonWrAddrAt(wrStart);
            readBefore = r0ToAddr(bmonRdArray[(head - 1) & bmonRdArraySzMask].r0 >> bmonR0Shift);
        }
        if (head - scan > bmonRdArraySz - 64) {   // lapped: keep the newest
            scan = head - (bmonRdArraySz - 64);
            haltHoldLaps++;
        }
        for (; scan != head; scan++) {
            const uint32_t r0 = bmonRdArray[scan & bmonRdArraySzMask].r0 >> bmonR0Shift;
            const uint16_t a = r0ToAddr(r0);
            const uint32_t at = scan - start;
            if (tracking) {
                const uint32_t d = a ^ trackAddr;
                if (d == 0 || (d & (d - 1)) == 0) {
                    HaltHoldSlot &n = nb[d == 0 ? 16 : __builtin_ctz(d)];
                    if (n.cnt == 0) n.first = at;
                    n.cnt++;
                    n.last = at;
                }
            }
            HaltHoldSlot *e = haltHoldFind(a, true);
            if (e == nullptr) continue;
            if (e->cnt == 0) e->first = at;
            e->cnt++;
            e->last = at;
        }
        if (!tracking && (scan - start >= 512 || done)) {
            tracking = true;
            const HaltHoldSlot *t = haltHoldTop();
            trackAddr = t ? t->addr : 0;
            for (int k = 0; k < 17; k++) {
                const HaltHoldSlot *c = haltHoldFind(k == 16 ? trackAddr : trackAddr ^ (1U << k), false);
                nb[k] = c ? *c : HaltHoldSlot{0, 0, 0, 0};
                nb[k].addr = k == 16 ? trackAddr : trackAddr ^ (1U << k);
            }
        }
        if (!decided && (scan - start >= 512 || done)) {
            // The held address: the commonest of the first 512 reads (the
            // held 6502's are about half, ANTIC's DMA the rest; the first 64
            // were sometimes ANTIC's charset fetches at $E00x, .1/.3
            // 2026-12-11, so holds at A15=0 addresses were taken as A15
            // holds; a skipped halt now lasts ~300 us, not ~36).
            decided = true;
            const HaltHoldSlot *best = haltHoldTop();
            const bool found = best != nullptr && best->cnt >= 16;
            haltHoldByNibble[found ? best->addr >> 12 : 16]++;
            if (HALT_HOLD_A15 && (!found || !(best->addr & 0x8000))) {
                // Not the next halt (tried: in csim, a short scan on halt
                // after halt under HALT_STRESS lost releases: 84-111
                // resume6502() timeouts, -16 held at a $D301 write).
                haltHoldSkips++;
                return;
            }
            haltHolds++;
            heldAddr = found ? best->addr : 0;
#if defined(HALT_LIGHT) && HALT_LIGHT
            if (haltLightOn && heldAddr != 0 && !done) {
                const int page = pageNr(heldAddr);
                L1Block *blk = mmuBlock(mmuState, page2L1Block(page));
                const uint16_t c = blk->ctrl[(page & pageInL1BlockMask) | PAGESEL_RD | PAGESEL_CPU];
                if ((c & (uint16_t)bus.ctrlExtSel.mask) && (c & (uint16_t)bus.data.mask) &&
                    !(c & (uint16_t)bus.ctrlMpd.mask)) {
                    lightAt = &blk->pages[(page & pageInL1BlockMask) | PAGESEL_RD | PAGESEL_CPU]
                                         [heldAddr & pageOffsetMask];
                    lightWas = *lightAt;
                    *lightAt = 0x00;
                    haltLightHolds++;
                } else {
                    haltLightUnlit++;
                }
            }
#endif
        }
#if defined(HALT_LIGHT) && HALT_LIGHT
        if (lightAt != nullptr && XTHAL_GET_CCOUNT() - t0 >= 240U * (HALT_HOLD_US - kHaltLightRestoreUs)) {
            *lightAt = lightWas;   // the real byte for the release
            lightAt = nullptr;
        }
#endif
        if (done) break;
        loopNezDelay(240);   // ~1 us between passes (~2 reads)
    }
#if defined(HALT_LIGHT) && HALT_LIGHT
    if (lightAt != nullptr) *lightAt = lightWas;
#endif
    if (sawWrite) {
        haltHoldRunOn++;
        haltHoldRunOnLast = HaltHoldRunOnRec{haltAddr, heldAddr, firstWrite, readBefore, firstWriteUs,
                                             bmonHead - wrStart, haltHolds};
        if (haltHoldRunOn <= kHaltRunOnLogs) haltHoldRunOnPending = true;
    }
    const uint32_t total = scan - start;
    if (heldAddr != 0 && tracking && nb[16].cnt != 0) {
        // The tracked address (the first 64 reads' commonest can be ANTIC's:
        // blank-character fetches at $E000+row, one bit from the next row's,
        // took that choice on .1) and its one-bit neighbour with the most
        // reads; of the two, the one read first is the held address.
        const HaltHoldSlot *t = &nb[16];
        const HaltHoldSlot *o = nullptr;
        for (int k = 0; k < 16; k++) {
            const HaltHoldSlot *c = &nb[k];
            if (c->cnt >= kHaltHoldFlipMin && (o == nullptr || c->cnt > o->cnt)) o = c;
        }
        const HaltHoldSlot *h = t;
        if (o != nullptr && o->first < t->first) { h = o; o = t; }
        if (h->addr & 0x8000) haltHoldHeldA15++;
        HaltHoldLastRec &L = haltHoldLast;
        L.hold = haltHolds; L.endIdx = scan; L.held = h->addr;
        L.heldCnt = h->cnt; L.total = total;
        L.other = o ? o->addr : 0; L.otherCnt = o ? o->cnt : 0; L.otherFirst = o ? o->first : 0;
        L.cls = o == nullptr ? 0 : o->last > h->last ? 2 : 1;
        if (L.cls == 2) haltHoldEndFlips++;
        else if (L.cls == 1) haltHoldRecovered++;
        if (L.cls != 0 && ++haltHoldFlipLogs <= 8)
            LOGHOT("HALT_HOLD: hold %u %s: held $%04x (%u reads) / $%04x (%u reads, from read %u to %u) of %u\n",
                   (unsigned)L.hold, L.cls == 2 ? kHaltHoldEnded : kHaltHoldRecov, L.held, (unsigned)L.heldCnt,
                   L.other, (unsigned)L.otherCnt, (unsigned)L.otherFirst, (unsigned)o->last, (unsigned)L.total);
    }
    // A flip: the commonest address and another one bit apart (any of
    // A0-A15), each 64+ reads, together a quarter or more of the hold's
    // reads (ANTIC's blank-character fetches repeat one address a scanline,
    // the next row's one bit apart, but never that many), all of one's
    // before the first of the other.
    const HaltHoldSlot *top = haltHoldTop();
    haltHoldReadSum += total;
    if (top != nullptr) haltHoldTopSum += top->cnt;
    if (top == nullptr || top->cnt < 64)
        return;
    for (int k = 0; k < 16; k++) {
        const HaltHoldSlot *o = haltHoldFind(top->addr ^ (1U << k), false);
        if (o == nullptr || o->cnt < 64 || 4U * (top->cnt + o->cnt) < total)
            continue;
        const HaltHoldSlot *was, *now;
        if (top->last < o->first) { was = top; now = o; }
        else if (o->last < top->first) { was = o; now = top; }
        else continue;
        haltHoldFlips++;
        haltHoldLastFlip[0] = haltHolds; haltHoldLastFlip[1] = was->addr;
        haltHoldLastFlip[2] = now->addr; haltHoldLastFlip[3] = now->first;
        haltHoldLastFlip[4] = was->cnt; haltHoldLastFlip[5] = now->cnt;
        LOGHOT("HALT_HOLD: hold %u (%u us): held $%04x -> $%04x (A%d %d->%d) after %u reads; %u + %u reads\n",
               (unsigned)haltHolds, (unsigned)HALT_HOLD_US, was->addr, now->addr, k,
               (was->addr >> k) & 1, (now->addr >> k) & 1,
               (unsigned)now->first, (unsigned)was->cnt, (unsigned)now->cnt);
        return;
    }
}
#endif

#if defined(HALT_LEADIN) && HALT_LEADIN
// -DHALT_LEADIN=1 (2026-12-11): the lead-in suite. spiffs/stress.c built
// -DSTRESS_LEADIN=1 (stress-leadin.car.gz, boot configuration LEADIN) runs
// small stubs at $9000 in RAM, each a different lead-in to a halt: a write
// to $D301 or to the stack page by STA abs, abs,X, (zp),Y, an RMW, PHA, JSR
// (the held read an opcode fetch, or JSR's operand fetch). Each stub writes
// 0x80 | its pattern number to kLdBox just before its halting write; at the
// halt core 0 finds it there, clears it (one shot), holds the 6502
// HALT_LEADIN_US and counts the held address's reads against its A15
// neighbour's (held ^ $8000): the onset (the first flipped read, us into the
// hold), and whether the hold ended flipped. The stubs are copied to $1000
// too, so a flipped read latches the same byte and the 6502 carries on:
// one run gives a flip count and onset distribution per pattern. A crash
// in this suite is then something else. Needs -DHALT_STRESS=1 (the stack
// page halts). The mailbox (the 6502's side: stress.c, LD_*):
//   +0 arm: 0x80 | pattern; core 0 clears it   +1 the suite's version
//   (v6: the shots, by id, all held at a byte main serves unless noted;
//   "$BE" = LDX abs,Y, the byte held at $DA0A, FLIP's commonest flip; v4-v5
//   found no flip at all in the Atari's own RAM and ROM, and at main's held
//   bytes $60/$AD/$A9, and some at $BE and $EA):
//    0-8  the cartridge, STA $D301, then the held byte: $BE and its one-bit
//         neighbours $BF $BC $BA $B6 $AE $9E $FE $3E (bits 0-7)
//   10-18 the same in RAM at $90xx (the Atari's own under LEADIN, main's
//         under LEADIN64)
//   20/21 the cartridge, PHA then $BE held (as at $DA09/$DA0A), the PBI
//         device off/on ($D1FF)   22/23 the same at $D7xx, main's PBI RAM
//         (main serves it; MPD isn't driven there)   24 the same in $90xx
//   25 main's PBI ROM itself: JSR $DA06, held at $DA0A (extSel_ and MPD)
//   26/27 $D7xx, STA $D301 then $BE, device off/on   28 the cartridge,
//   STA $D301 then $BE, device on.
//   +30: the cartridge's shots (0-8, 20, 21, 28) on the rounds where the
//   Atari's DRAM under the cartridge (main's is virtual: the MMU maps RAM
//   there, extSel_ takes each read) holds the complement of main's bytes;
//   on the others it holds the same bytes. Contention: if the DRAM answers
//   each held read until extSel_ lands, the bits that differ fight.
//   v7, what main drives during the hold (+14, the ctrl mode: core 0 edits
//   the held page's CPU-read control word for the hold and puts it back
//   200 us before the release, so the 6502 still latches main's byte):
//   40-43 $DA0A with: 40 MPD off (extSel_ and the data on: the FP ROM,
//   enabled, fights main's $BE with its $65); 41 MPD only (no one drives
//   the data); 42 none of them (the FP ROM answers alone); 43 extSel_ and
//   MPD, the data off. 44-46 MPD added where it's never driven: the
//   cartridge's STA $D301;$BE (44), $D7xx's (45), $90xx's (46).
//   0x40 in the arm byte: target mode (25): hold the first halt whose held
//   read is the expected address, pass the others, keep armed until then.)
//   +2/+3 the held address the stub expects    +4 result (core 0): 0 clean,
//   1 flipped and recovered, 2 ended flipped, 3 a halt at the wrong page,
//   4 the expected held address never read     +5/+6 onset us ($FFFF none)
#if !defined(HALT_STRESS) || !HALT_STRESS
#error "-DHALT_LEADIN=1 needs -DHALT_STRESS=1 (its stack-page patterns)"
#endif
#if defined(HALT_HOLD_US) && HALT_HOLD_US > 0
#error "-DHALT_LEADIN=1 and -DHALT_HOLD_US: one hold scheme at a time"
#endif
#ifndef HALT_LEADIN_US
#define HALT_LEADIN_US 12000
#endif
static constexpr uint16_t kLdBox = 0x06e0;
static constexpr int kLdPatterns = 64, kLdBins = 26;   // 500 us bins; the last: none seen
// The tallies, packed: page * 10 + lead-in for pages 0-4, then 60-62.
static constexpr int kLdSlots = 60;
static constexpr int ldSlot(unsigned id) { return (int)(id < kLdSlots ? id : kLdSlots - 1); }
static constexpr uint32_t kLdBinUs = 500;
struct LeadinTally {
    uint32_t shots, wrongHalt, notSeen, notHeld, flipped, ended, onsetMin, onsetMax, onsetSum;
    uint16_t held, otherBits;
    uint32_t bins[kLdBins];
};
DRAM_ATTR LeadinTally leadinTally[kLdSlots] = {};
DRAM_ATTR uint32_t leadinShots = 0, leadinVersion = 0, leadinLaps = 0, leadinLastWrongHalt = 0, leadinPassed = 0;
DRAM_ATTR uint32_t leadinDmaOff = 0, leadinDmaOn = 0;
// The ctrl mode's bits (box +14): lines main stops or starts driving at the
// held read for the hold.
static constexpr uint8_t kLdCtrlNoMpd = 0x01, kLdCtrlNoExtSel = 0x02, kLdCtrlNoData = 0x04, kLdCtrlMpd = 0x08;
// v9 (2026-12-11): the held byte in main's page swapped for $00 for the
// hold, the real one back kLdLightRestoreUs before the release (the 6502
// latches only the released cycle's byte). v7's data: the decay's rate
// follows what the data bus carries through the hold (.1: floating 166 us,
// main's $BE 550 us, the Atari's ROM 5.4 ms; a light $60: 0 in 12 ms).
static constexpr uint8_t kLdCtrlLight = 0x10;
static constexpr uint32_t kLdLightRestoreUs = 50;
#if defined(LA_TRIGGER) && LA_TRIGGER
// -DLA_TRIGGER=1 with the suite: mark a hold's start for the logic analyzer
// (2026-12-11; the RDY edge's timing against the flips: on .1 the halting
// write's RDY fall lands 0-39 ns before PHI2's rise, inside any NMOS setup
// time). The analyzer's trigger is refresh_ and extSel_ low in PHI2-high
// (laTriggerForExit()), which happens only if main serves page $FF, ANTIC's
// refresh addresses: core 0 adds extSel_ to page $FF's read control word
// for ~150 us at the hold's start (an MMU-table edit: no peripheral access
// while hot; nothing but refresh reads $FFxx while the 6502 is held), so
// the next refresh cycle fires it and its 786 us of pre-trigger hold the
// halting write's RDY edge. At most one every HALT_LEADIN_LA_SEC (the
// analyzer re-arms); each logged (LEADIN_LA:) with the shot's id, held
// address and outcome, which tools/la_rdy_margin.py pairs with the
// captures by their held address.
#ifndef HALT_LEADIN_LA_SEC
#define HALT_LEADIN_LA_SEC 10
#endif
// How long the mark lasts: 150 us at the analyzer's 100 MHz; at the low
// rates a whole 1 s hold needs (~90 kHz, a sample every ~11 us) a refresh
// cycle's 280 ns of PHI2-high is caught only now and then, so longer
// (.8, 2026-12-11: 3000 us, ~400 refresh cycles).
#ifndef HALT_LEADIN_LA_MARK_US
#define HALT_LEADIN_LA_MARK_US 150
#endif
DRAM_ATTR static int leadinLaLastSec = -1000;
DRAM_ATTR uint32_t leadinLaMarks = 0;
#endif
// Which shots halt at a $D301 write (the rest push: PHA, JSR's target).
static IRAM_ATTR inline bool ldHaltsAtD301(unsigned id) {
    if (id >= 40 && id < 50) return id >= 44 && id != 48;   // 48: BRK, its pushes
    if (id >= 52 && id <= 55) return id != 52;               // 52: $DA0A (PHA)
    const unsigned b = id % 30;
    return b < 20 || b >= 26;
}   // shots with ANTIC's DMA off (the 6502's per-boot choice) / on
DRAM_ATTR static uint32_t leadinLogs = 0;
DRAM_ATTR static const char kLdEnded[] = "ENDED FLIPPED", kLdRecov[] = "recovered";
// Returns whether it took the shot (target mode passes other halts).
static IRAM_ATTR __attribute__((noinline)) bool leadinHold(uint8_t arm, uint16_t haltAddr) {
    volatile uint8_t *box = &atariRam[kLdBox];
    const unsigned id = arm & (kLdPatterns - 1), k = id % 10;
    const uint16_t held = box[2] | box[3] << 8;
    const unsigned int start = bmonRdHead;
    const uint32_t t0 = XTHAL_GET_CCOUNT();
    if (arm & 0x40) {
        // Target mode: is this halt held at the expected address? 8 of its
        // reads there within 100 us (ANTIC's DMA takes about half).
        unsigned int scan = start, hits = 0;
        while (hits < 8 && XTHAL_GET_CCOUNT() - t0 < 240U * 100U) {
            const unsigned int head = bmonRdHead;
            for (; scan != head; scan++)
                hits += r0ToAddr(bmonRdArray[scan & bmonRdArraySzMask].r0 >> bmonR0Shift) == held;
            loopNezDelay(60);
        }
        if (hits < 8) {
            leadinPassed++;
            return false;
        }
    }
    LeadinTally &T = leadinTally[ldSlot(id)];
    leadinShots++;
    leadinVersion = box[1];
    if (box[12] & 1) leadinDmaOff++; else leadinDmaOn++;
    T.shots++;
    T.held = held;
    // Lead-ins 0-3 write $D301; the rest, BRK, the IRQ and the PBI ROM's
    // PHA, the stack page.
    (void)k;
    const bool d301 = ldHaltsAtD301(id);
    if ((haltAddr >> 8) != (d301 ? 0xd3 : 0x01)) {
        T.wrongHalt++;
        leadinLastWrongHalt = haltAddr;
        box[4] = 3;
        return true;
    }
    unsigned int scan = start, lastHeld = start, lastFlip = start;
    uint32_t nHeld = 0, nFlip = 0, onset = UINT32_MAX;
    uint16_t other = 0;
    // The ctrl mode: the held page's control word as core 1 picks it.
    const uint8_t mode = box[14];
    volatile uint16_t *ctrl = nullptr;
    uint16_t ctrlWas = 0;
#if defined(LA_TRIGGER) && LA_TRIGGER
    volatile uint16_t *laCtrl = nullptr;
    uint16_t laWas = 0;
    bool laMarked = false;
    if (elapsedSec - leadinLaLastSec >= HALT_LEADIN_LA_SEC && (held >> 8) != 0xff) {
        laMarked = true;
        leadinLaLastSec = elapsedSec;
        leadinLaMarks++;
        laCtrl = &mmuBlock(mmuState, page2L1Block(0xff))->ctrl[(0xff & pageInL1BlockMask) | PAGESEL_RD | PAGESEL_CPU];
        laWas = *laCtrl;
        *laCtrl = laWas | (uint16_t)bus.ctrlExtSel.mask;
    }
#endif
    volatile uint8_t *lightAt = nullptr;
    uint8_t lightWas = 0;
    if (mode & kLdCtrlLight) {
        const int page = pageNr(held);
        lightAt = &mmuBlock(mmuState, page2L1Block(page))->pages[(page & pageInL1BlockMask) | PAGESEL_RD | PAGESEL_CPU]
                                                               [held & pageOffsetMask];
        lightWas = *lightAt;
        *lightAt = 0x00;
    }
    if (mode & ~kLdCtrlLight) {
        const int page = pageNr(held);
        ctrl = &mmuBlock(mmuState, page2L1Block(page))->ctrl[(page & pageInL1BlockMask) | PAGESEL_RD | PAGESEL_CPU];
        ctrlWas = *ctrl;
        uint16_t c = ctrlWas;
        if (mode & kLdCtrlNoMpd) c &= ~(uint16_t)bus.ctrlMpd.mask;
        if (mode & kLdCtrlNoExtSel) c &= ~(uint16_t)bus.ctrlExtSel.mask;
        if (mode & kLdCtrlNoData) c &= ~(uint16_t)bus.data.mask;
        if (mode & kLdCtrlMpd) c |= (uint16_t)bus.ctrlMpd.mask;
        *ctrl = c;
    }
    for (;;) {
        const uint32_t now = XTHAL_GET_CCOUNT() - t0;
        const bool done = now >= 240U * HALT_LEADIN_US;
#if defined(LA_TRIGGER) && LA_TRIGGER
        if (laCtrl != nullptr && now >= 240U * HALT_LEADIN_LA_MARK_US) {
            *laCtrl = laWas;   // page $FF the Atari's again
            laCtrl = nullptr;
        }
#endif
        if (lightAt != nullptr && now >= 240U * (HALT_LEADIN_US - kLdLightRestoreUs)) {
            *lightAt = lightWas;   // the real byte for the release
            lightAt = nullptr;
        }
        if (ctrl != nullptr && now >= 240U * (HALT_LEADIN_US - 200)) {
            *ctrl = ctrlWas;   // main's own lines again for the release
            ctrl = nullptr;
        }
        const unsigned int head = bmonRdHead;
        if (head - scan > bmonRdArraySz - 64) {   // lapped: keep the newest
            scan = head - (bmonRdArraySz - 64);
            leadinLaps++;
        }
        for (; scan != head; scan++) {
            const uint16_t a = r0ToAddr(bmonRdArray[scan & bmonRdArraySzMask].r0 >> bmonR0Shift);
            const uint32_t d = a ^ held;
            if (d == 0) {
                nHeld++;
                lastHeld = scan;
            } else if (d == 0x8000) {
                if (nFlip++ == 0) onset = now / 240U;
                lastFlip = scan;
            } else if ((d & (d - 1)) == 0) {
                other |= d;
            }
        }
        if (done) break;
        loopNezDelay(240);   // ~1 us between passes (~2 reads)
    }
    if (ctrl != nullptr) *ctrl = ctrlWas;
    if (lightAt != nullptr) *lightAt = lightWas;
#if defined(LA_TRIGGER) && LA_TRIGGER
    if (laCtrl != nullptr) *laCtrl = laWas;
#endif
    T.otherBits |= other;
    // Held at all? A held 6502's reads are about half the hold's (ANTIC's
    // DMA the rest); one that ran on reads everything else (a configuration
    // whose stack page didn't halt looked like clean holds, 2026-12-11).
    if ((nHeld + nFlip) * 4 < scan - start) T.notHeld++;
    uint8_t result = 0;
    if (nHeld == 0) {
        T.notSeen++;
        result = 4;
    } else if (nFlip != 0) {
        const bool ended = lastFlip - start > lastHeld - start;
        result = ended ? 2 : 1;
        T.flipped++;
        if (ended) T.ended++;
        if (onset < T.onsetMin || T.flipped == 1) T.onsetMin = onset;
        if (onset > T.onsetMax) T.onsetMax = onset;
        T.onsetSum += onset;
        T.bins[onset / kLdBinUs < kLdBins - 1 ? onset / kLdBinUs : kLdBins - 2]++;
        if (++leadinLogs <= 12)
            LOGHOT("LEADIN: pattern %u held $%04x flipped at %u us, %s (%u held / %u flipped reads)\n",
                   id, held, (unsigned)onset, ended ? kLdEnded : kLdRecov, (unsigned)nHeld, (unsigned)nFlip);
    } else {
        T.bins[kLdBins - 1]++;
    }
#if defined(LA_TRIGGER) && LA_TRIGGER
    if (laMarked)
        LOGHOT("LEADIN_LA: mark %u at %u s: shot %u held $%04x, result %u, onset %u us, ctrl mode %u, dma %u\n",
               (unsigned)leadinLaMarks, (unsigned)elapsedSec, id, held, (unsigned)result,
               onset == UINT32_MAX ? 0u : (unsigned)onset, (unsigned)mode, (unsigned)(box[12] & 1));
#endif
    box[4] = result;
    box[5] = onset == UINT32_MAX ? 0xff : onset & 0xff;
    box[6] = onset == UINT32_MAX ? 0xff : (onset >> 8) & 0xff;
    return true;
}
#endif

static constexpr DRAM_ATTR int page01 = pageNr(0x100);
static constexpr DRAM_ATTR int l1Block01 = page2L1Block(page01);

IRAM_ATTR void enableBus() {
    //busWriteDisable = 0;
    //pinEnableMask = _0xffffffff;
    busyWait6502Ticks(20);
    cartBankLatch = savedCartBank;
    mmuState.safeCopy(mmuStateSaved); 
    busyWait6502Ticks(10);
//#define STACKPROG_PLUS_HALT
#ifdef STACKPROG_PLUS_HALT 
    for(int vid : PAGESEL_EXTRA_VARIATIONS) {  
        l1Blocks[l1Block01].ctrl[(page01 & pageInL1BlockMask) + PAGESEL_RD + vid] &= bus.halt_.maskInverse;
    }
    busyWait6502Ticks(10);
    mmuState.pinReleaseMask |= bus.halt_.mask;
    busyWait6502Ticks(10);
    mmuState.pinReleaseMask &= haltMaskNOT;
    //busyWait6502Ticks(1000);
#endif
}


// disableBus -// replace all l1Blocks[] pointers with pointers to dummy blocks
// bus core1.cpp loop is still running and will continue to update l1Blocks[] pointers
// and may even mistakenly interpret mis-timed bus data as IO to cartctl region and
// update basicEnL1BlockMux[] from cartBanks[].   Thus everything
// l1Blocks[], basicEnL1BlockMux[], osEnL1BlockMux[], and cartBanks[] all need to be
// replaced with dummy blocks.

IRAM_ATTR void disableBus() {
    mmuStateSaved.safeCopy(mmuState);
#ifdef STACKPROG_PLUS_HALT 
    assert(config.haltAvailable == true);
    //mmuState.pinReleaseMask &= bus.halt_.maskInverse;
    for(int vid : PAGESEL_EXTRA_VARIATIONS) {  
        l1Blocks[l1Block01].ctrl[(page01 & pageInL1BlockMask) + PAGESEL_RD + vid] |= bus.halt_.mask;
    }
    // TODO - if this works, just initialize and keep dummyL1Block.ctrl intialized this way, maybe rename it to
    // disabledBank or something 
    static DRAM_ATTR int firstrun = 1;
    if (config.haltAvailable && firstrun) { 
        firstrun = 0;
        for(auto &c : dummyL1Block.ctrl) c = bus.halt_.mask;
    }
    //busyWait6502Ticks(120);  // why does this cause immediate 13.8sec stackprog timeouts?
#endif    
    mmuState.safeCopy(mmuStateDisabled);
    savedCartBank = cartBankLatch;
    //busWriteDisable = 1;
    //pinEnableMask = bus.halt_.mask;
    //busyWait6502Ticks(20);
}

DRAM_ATTR static const int psram_sz =  32 * 1024;
DRAM_ATTR uint32_t *psram;
DRAM_ATTR uint32_t *psram_end;

DRAM_ATTR static const int testFreq = fakeClockHz;   // fakeBus.h
// SysConfig::save() (sysConfig.h): here, not in sysConfig.cpp, which the
// Sidecar app builds too and which has no Sio.
void SysConfig::save() {
    int fd = ::open(sio.resolve("/config.txt").c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd < 0) return;
    if (::write(fd, cartImage.c_str(), cartImage.length()) < 0) {}   // best effort
    ::close(fd);
}

DRAM_ATTR static const int lateThresholdTicks = 180 * 2 * 1000000 / testFreq;
static const DRAM_ATTR uint32_t halfCycleTicks = 240 * 1000000 / testFreq / 2;

//  socat TCP-LISTEN:9999 - > file.bin
bool sendPsramTcp(const char *buf, int len, bool resetWdt = false) { 
#if 0
    //char *host = "10.250.250.240";
    char *host = "192.168.68.131";
    //wifiConnect();
    wifiDisconnect();
    wifiConnect();
    WiFiClient wc;
    static const int txSize = 1024;
   
    int r = wc.connect(host, 9999);
    LOG("connect() returned %d\n", r);
    uint32_t startMs = millis();
    int count;
    int sent = 0;
    while(sent < len) { 
        if (!wc.connected()) { 
            LOG("lost connection");
            return false;
        }
        int pktLen = min(txSize, len - sent);
        r = wc.write((uint8_t *)(buf + sent), pktLen);
        if (r != pktLen) {
            LOG("write %d returned %d\n", count, r);
            return false;
        }
        sent += r;
        if (count++ % 100 == 0) { 
            LOG("."); 
            fflush(stdout);
        }
        if (resetWdt) wdtReset();
        yield();
    }
    LOG("\nDone %.3f mB/sec\n", psram_sz * sizeof(psram[0]) / 1024.0 / 1024.0 / (millis() - startMs) * 1000.0);
    fflush(stdout);
#endif
    return true;
}


DRAM_ATTR int ramReads = 0, ramWrites = 0;

struct DRAM_ATTR { 
    char buf[64]; // must be power of 2
    int head = 0, tail = 0;
    inline IRAM_ATTR bool available() { return head != tail; }
    inline IRAM_ATTR uint8_t getKey() { 
        if (head == tail) return 0;
        uint8_t c = buf[tail];
        tail = (tail + 1) & (sizeof(buf) - 1);
        if (c == 255) c = 0;
        if (c == '\n') c = '\233';
        return c;
    }
    inline IRAM_ATTR void putKey(char c) { 
            buf[head] = c;
            head = (head + 1) & (sizeof(buf) - 1); 
    }
    inline IRAM_ATTR void putKeys(const char *p) {  
        while(*p != 0) { 
            buf[head] = *p++;
            head = (head + 1) & (sizeof(buf) - 1); 
        }
    }
    inline IRAM_ATTR void putKeys(const char *p, int len) { 
        for(int n = 0; n < len; n++) {
            buf[head] = p[n];
            head = (head + 1) & (sizeof(buf) - 1); 
        }
    }
} simulatedKeyInput;

IRAM_ATTR void putKeys(const char *s, int len) { 
    simulatedKeyInput.putKeys(s, len);
}
void putKey(char c) { 
    simulatedKeyInput.putKey(c);
}
DRAM_ATTR int lastScreenShot;
DRAM_ATTR int secondsWithoutWD = 0, lastIoSec = 0;
DRAM_ATTR StructLogs *structLogs = NULL;

// Turn the struct logs on; until then structLogs is null and every user
// skips them. Internal RAM, never PSRAM: core 0 adds to these rings with
// core 1 hot, and a PSRAM access goes through the cache and MSPI bus that
// core 1 shares. Plain new would land in PSRAM
// (CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL is 0, so every malloc prefers PSRAM).
void structLogsInit()
{
    if (structLogs) {
        return;
    }
    if (void *mem = heap_caps_malloc(sizeof(StructLogs), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)) {
        structLogs = new (mem) StructLogs();
#ifndef CSIM
        assert(esp_ptr_internal(structLogs));
#endif
    } else {
        LOG("structLogs: no %u bytes of internal RAM, struct logs off\n",
               (unsigned)sizeof(StructLogs));
    }
}

// This boot's configuration (sysConfig.h: files only). With a Sidecar, the
// one it serves (SidecarObject::Config: it owns the configuration files and
// chooses: its config/current), written out whole; main's own files don't
// count. Standalone, main's own files: /spiffs/config/current's. With none,
// the defaults (load()'s: BootConfig's members).
// What chooseBootConfig() chose, for its log line and again beside BOOT
// COMPLETE (a USB console's first lines are lost before a host reads them).
static std::string bootConfigSummary;

static void chooseBootConfig()
{
#if A8BB_SIDECAR
    std::string text;
    switch (sidecarHost.fetchConfig(text)) {
    case SidecarHost::ConfigFetch::Got: {
        BootConfig chosen;
        std::vector<BootConfig::Error> errors;
        chosen.fromText(text.c_str(), &errors);
        for (const auto &e : errors) LOG("boot config: line %d: %s\n", e.line, e.msg.c_str());
        static_cast<BootConfig &>(config) = chosen;
        config.applyBuildOverrides();
        const size_t nl = text.find('\n');
        static constexpr const char kHeader[] = "# boot config: ";   // bootConfigChoose()'s first line
        const size_t skip = text.rfind(kHeader, 0) == 0 ? sizeof(kHeader) - 1 : 0;
        bootConfigSummary = text.substr(skip, nl - skip) + ", from the Sidecar";
        break;
    }
    case SidecarHost::ConfigFetch::None:
        bootConfigSummary = "the defaults (the Sidecar has none chosen)";
        break;
    case SidecarHost::ConfigFetch::NoSidecar:
        bootConfigSummary = "the defaults (no Sidecar answered)";
        break;
    }
#else
    BootConfig chosen;
    BootConfigChoice choice;
    bool ok;
    ok = bootConfigFiles::choose("/spiffs/config", chosen, choice);
    for (const auto &e : choice.errors) LOG("boot config: line %d: %s\n", e.line, e.msg.c_str());
    if (ok) {
        static_cast<BootConfig &>(config) = chosen;
        config.applyBuildOverrides();
        bootConfigSummary = choice.name + " (" + choice.how + ", /spiffs/config)";
    } else {
        bootConfigSummary = "the defaults (" + (choice.name.empty() ? choice.how : choice.name + ": " + choice.how) +
                            ", /spiffs/config)";
    }
#endif
    LOG("boot config: %s\n", bootConfigSummary.c_str());
}

void setup();

static uint8_t *setupAtariRam = nullptr;
static size_t setupAtariRamSize = 0;
static bool setupComplete = false;
const static DRAM_ATTR uint32_t bmonTimeout = 240 * 1000 * 10;


#include "lwip/sys.h"

DRAM_ATTR int bmonCaptureDepth = 0;
const static DRAM_ATTR int prerollBufferSize = 32; // must be power of 2
DRAM_ATTR uint32_t prerollBuffer[prerollBufferSize]; 
DRAM_ATTR uint32_t prerollIndex = 0;
DRAM_ATTR uint32_t *psramPtr;

bool IRAM_ATTR bmonExclude(uint32_t bmon) { 
    for(int i = 0; i < sizeof(bmonExcludes)/sizeof(bmonExcludes[0]); i++) { 
        if ((bmon & bmonExcludes[i].mask) == bmonExcludes[i].value) 
            return true;
    }
    return false;
}

void IRAM_ATTR bmonAddToPsram(uint32_t bmon) { 
    *psramPtr = bmon;
    psramPtr++;
    if (psramPtr == psram_end) 
        psramPtr = psram;
}

void IRAM_ATTR bmonLog(uint32_t bmon) {
    const static DRAM_ATTR uint32_t bmonMask = 0x2fffffff;
#ifdef HAVE_REFRESH
    if ((bmon & (bus.refresh_.mask << bmonR0Shift)) == 0)
        return;
#endif

    if (bmonCaptureDepth > 0) {
        if (!bmonExclude(bmon)) {
            bmonCaptureDepth--;
            bmonAddToPsram(bmon & bmonMask);
            return;
        }
    } else { 
        for(int i = 0; i < sizeof(bmonTriggers)/sizeof(bmonTriggers[0]); i++) { 
            BmonTrigger &t = bmonTriggers[i];
            // for(auto &t : bmonTriggers) {
            if (t.count > 0 && t.depth > 0 && (bmon & t.mask) == t.value) {
                if (t.skip > 0) { 
                    t.skip--;
                } else {
                    bmonCaptureDepth = t.depth - 1;
                    t.count--;
                    for(int i = min(prerollBufferSize, t.preroll); i > 0; i--) { 
                        // Compute backIdx as prerollIndex - i;
                        int backIdx = (prerollIndex + (prerollBufferSize - i)) & (prerollBufferSize - 1);
                        if (bmonExclude(prerollBuffer[backIdx]))
                            continue;
                        bmonAddToPsram(bmon);
                    }
                    bmon = (bmon & bmonMask) | (0x80000000 | t.mark);
                    t.mark = 0; 
                    bmonAddToPsram(bmon);
                    bmonAddToPsram(XTHAL_GET_CCOUNT());
                    return;
                }
            }
        }
    }
    prerollBuffer[prerollIndex] = bmon & bmonMask;
    prerollIndex = (prerollIndex + 1) & (prerollBufferSize - 1); 
}

void IRAM_ATTR core0LowPriorityTasks(); 
DRAM_ATTR int consecutiveBusIdle = 0;
DRAM_ATTR volatile int sysMonitorTime = 10;

const static DRAM_ATTR uint32_t bmonMask = 0x2fffffff;


// Toy implementation of the RTime8 real time clock.  TODO: set hardcoded time/date values
// based on NTP server data or something.  
static DRAM_ATTR struct RTime8Clock { 
    uint8_t cmd = 0;
    int nibble = 0;
    uint8_t response[16][4] = {
        {0, 1, 2, 0},
        {0, 3, 4, 0},
        {0, 1, 2, 0},
        {0, 2, 5, 0},
        {0, 0, 6, 0},
        {0, 7, 2, 0},
        {0, 0, 2, 0},
    };
    __attribute__((always_inline)) void read(uint8_t *rdReg) {
        if (nibble == 1) nibble = 2;
        else if (nibble == 2) nibble = 0;
        *rdReg = response[cmd][nibble];
    }
    __attribute__((always_inline)) void write(uint8_t *rdReg, uint8_t *wrReg) {
        if (nibble == 0) {
            cmd = *wrReg & 0xf;
            nibble = 1;
            *rdReg = response[cmd][nibble];
        } else { 
            //printf("wrote %d -> cmd %d nibble %d\n", d000Write[_0x5b9] & 0xf, rtc.cmd, rtc.nibble);
            response[cmd][nibble] = *wrReg & 0xf;
            if (nibble == 1) nibble = 2;
            else if (nibble == 2) nibble = 0;
        }
    }
} rtime8;

// One bmon entry. This and core0_utilityTasks() must never fall behind the
// ring except inside handlePbiRequestHot(): see the rule at bmonArray (bmon.h).
void CORE0_HOTSPOTS_ATTR core0_onBmonChange() { 
    unsigned int bHead = bmonHead;
    if (bHead == bmonTail) {
#ifdef FAKE_SIO
        bmonFakeWrBacklog = false;   // FAKE_SIO's step's backlog drained
#endif
        return;
    }
    const unsigned int depth = bHead - bmonTail;
    const uint32_t now = CSIM_PEEK_CCOUNT();
#ifdef FAKE_SIO
    if (bmonFakeWrBacklog) {   // the test harness's own time: counted apart
        if (depth > bmonFakeWrHwm) bmonFakeWrHwm = depth;
        if (depth > bmonArraySz) bmonFakeLaps++;
    } else
#endif
    {
        ++bmonWrDepths[bmonDepthBucket(depth)];
        if (depth > bmonWrHwm) {   // before the clamp
            bmonWrHwm = depth;
            bmonWrMaxTag = BmonMaxTag{now - bmonWrLastDrain, core0PhaseAddr, core0Phase};
        }
        if (depth > bmonArraySz) bmonLaps++;
    }
    haltLatDrainAt = now;   // the halt latency's "handled" counts from here
    haltObserve(bHead, now);
    bmonWrLastDrain = now;
    if (depth > bmonArraySz) {
        // Lapped (writes lost): go on from the newest entries, short of the
        // one core 1 may be writing.
        bmonTail = bHead - (bmonArraySz - 16);
    }

    PbiIocb *pbiRequest = (PbiIocb *)&pbiROM[0x30];

    //bmonMax = max((bHead - bmonTail) & bmonArraySzMask, bmonMax);
    uint32_t bmon = bmonArray[bmonTail & bmonArraySzMask].r0 & bmonMask;
    // Consume the entry now, not at the end: handlers below that discard the
    // backlog (bmonTail = bmonHead, here or in resume6502()) must have the
    // last word. A closing bmonTail++ after them left the tail one past the
    // head, and core 0 then replayed the whole stale ring (~511 old entries,
    // racing core 1's overwrites), re-running mmuOnChange() on stale writes.
    bmonTail++;

    uint32_t r0 = bmon >> bmonR0Shift;

    uint16_t addr = r0ToAddr(r0);
    if ((r0 & bus.rw.mask) == 0) {   // always: the write ring (reads: core0_onBmonReads())
        CORE0_PHASE(PH_WRITE, addr);
        wedgeOnWrite(addr);   // a 6502 that writes isn't wedged
#ifdef HAVE_REFRESH
        if ((r0 & bus.refresh_.mask) == 0)   // never a refresh cycle (writesRefreshLow)
            writesRefreshLow++;
#endif
        uint32_t lastWrite = addr;
        if ((lastWrite & _0xff00) == _0xd500 && atariCart.accessD500(lastWrite)) {
        } else if (lastWrite == _0xd830 && pbiRequest[0].req != 0) {
            handlePbiRequestHot(&pbiRequest[0]);
            bmonDropWrites(kDropPbiCaller);
        } else if (lastWrite == _0xd840 && pbiRequest[1].req != 0) {
            handlePbiRequestHot(&pbiRequest[1]);
            bmonDropWrites(kDropPbiCaller);
        }
#define RTIME8_CLOCK
#ifdef RTIME8_CLOCK
        else if(lastWrite == _0xd5b9) {
            rtime8.write(&d000Read[_0x5b9], &d000Write[_0x5b9]);
        }
#endif
        // $D1FF (the PBI device select) doesn't halt: core 1 halts only on
        // PORTB writes (mmuInit(), mmuSetPortbHalt(); $D1FF's halt has been
        // commented out there for long). Until 2026-12-07 core 0 still took
        // $D1FF's page as halting: it dropped the write backlog and called
        // resume6502() under a 6502 running on into the PBI driver, losing
        // its next writes (HALT_RUNON: pushes, $0303, $D842), and could
        // release a PORTB write's halt whose write it had just dropped.
#if CMPHALT_TRIGGER
        if (lastWrite == _0xd6f0 && d000Write[0x6f0] == 0xa8)
            cmphaltTrigger(bmonRdHead);
#endif
        if (lastWrite == _0xd1ff)
            mmuOnChange();
        // The halting page ($D3xx): act on the write, then resume
        // the 6502. Tried (2026-11-19) and not kept: first waiting for the
        // halted 6502's read (the read ring's head passing a mark taken at
        // the write), so the remap would see an RMW's second write too; it
        // failed the bench's FAKE_SIO bank test (canary errors, even with
        // only the wait), unexplained; the bench's fake 6502 never halts,
        // so an artifact is suspected but not proven.
        if (pageNr(lastWrite) == pageNr_d301
#if defined(HALT_STRESS) && HALT_STRESS
            || pageNr(lastWrite) == 1   // the stack page halts too (mmuSetPortbHalt())
#endif
        ) {
            if (lastWrite == _0xd301) {
#if defined(WR_RESAMPLE) && WR_RESAMPLE
                if (config.haltAvailable) wrResampleNote();
#endif
                mmuState.l1Blocks[l1Block40] = mmuState.extBanks[d000Write[_0x301]];
#if EVICT_LIGHT
                if (config.haltAvailable) evictLightBegin();   // the held byte $00 through a swap
#endif
                mmuOnChange();
#if EVICT_LIGHT
                evictLightEnd();   // the real byte back for the release
#endif
            }
            // Don't know why it hangs without this wait (it was
            // bmonWaitCycles(2), 2 bus cycles counted in bmon). Still very
            // much the case on both 130XE and 600XL.
            //busyWait6502Ticks(2);
            // The backlog is dropped only with a halt line: the 6502 is
            // halted at this write, so nothing after it is lost (and
            // resume6502() drops it again). Without one (the 130XEs) the
            // 6502 runs on, and dropping the backlog lost its real writes:
            // PBI request triggers (caught only by core0Loop()'s poll,
            // ~50 ms late), $D301/$D1FF writes (2026-11-29, .4).
            if (config.haltAvailable) {
                haltRunOnCheck(addr);
                const uint32_t haltIdx = bmonTail - 1;   // this write's entry
                bmonDropWrites(kDropHalt);
                haltCount++;
                haltLatNote(addr, haltIdx);
#if defined(TEST_WEDGE) && TEST_WEDGE > 0
                // -DTEST_WEDGE=<n>: past n s, the first halting write is
                // never resumed: the 6502 held on one read (halt_), a wedge
                // for the detector (-16), which re-arms only at a release.
                if (elapsedSec > TEST_WEDGE) {
                    wedgeRearm(bmonRdHead);
                } else
#endif
#if defined(TEST_BRK) && TEST_BRK > 0
                // -DTEST_BRK=<n>: past n s, at a halting write (the 6502
                // held), VVBLKI ($0222) is pointed at BRK, NOP, JMP <the old
                // VVBLKI> at $05FB: every VBI executes a BRK and carries on
                // (OS's VBREAK RTIs to the JMP), for the BRK trap (-17).
                {
                    DRAM_ATTR static bool testBrkDone = false;
                    if (elapsedSec > TEST_BRK && !testBrkDone) {
                        testBrkDone = true;
                        atariRam[0x05fb] = 0x00;   // BRK
                        atariRam[0x05fc] = 0xea;   // (its padding byte)
                        atariRam[0x05fd] = 0x4c;   // JMP old VVBLKI
                        atariRam[0x05fe] = atariRam[0x0222];
                        atariRam[0x05ff] = atariRam[0x0223];
                        atariRam[0x0222] = 0xfb;
                        atariRam[0x0223] = 0x05;
                    }
                }
#endif
#if defined(HALT_HOLD_US) && HALT_HOLD_US > 0
                haltHold(addr);
#endif
#if defined(HALT_LEADIN) && HALT_LEADIN
                if (atariRam[kLdBox] & 0x80) {
                    const uint8_t arm = atariRam[kLdBox];
                    if (!(arm & 0x40)) atariRam[kLdBox] = 0;   // one shot
                    if (leadinHold(arm, addr) && (arm & 0x40)) atariRam[kLdBox] = 0;
                }
#endif
                resume6502();
                if (haltRunOnPending) haltRunOnReport();
                if (haltLongPending) haltLongReport();
                if (haltNotePending) haltNoteReport();
#if defined(WR_RESAMPLE) && WR_RESAMPLE
                if (wrResamplePending) wrResampleReport();
#endif
#if defined(HALT_HOLD_US) && HALT_HOLD_US > 0
                if (haltHoldRunOnPending) haltHoldRunOnReport();
#endif
            }
        }
#if A8BB_SLED && defined(SLED_CAPTURE) && SLED_CAPTURE
        if (sledCapN < kSledCapWrites) {
            SledCapWrite &w = sledCapWrites[sledCapN++];
            w.addr = lastWrite;
            w.val = (lastWrite & _0xf800) == _0xd000 ? d000Write[lastWrite & 0x7ff]
                  : lastWrite < 0x800 ? atariRam[lastWrite] : 0;
            w.portb = d000Write[_0x301];
        }
#endif
        // repeatedBrokenRead detection is disabled below.
    }
#ifdef HAVE_REFRESH
    else if ((r0 & bus.refresh_.mask) != 0) {
#else
    else { 
#endif  // HAVE_REFRESH
     
        // (Reads are in their own ring now: R-Time 8's are handled in
        // core0_onBmonReads().)
#if 0  // repeatedBrokenRead seems to get triggered on the 600XL when the 6502 is halted during stackprog
        uint16_t lastRead = addr;
        #ifdef FAKE_CLOCK
        if (addr == 0x180) break;
        #endif
        DRAM_ATTR static uint16_t lastLastRead = 0;
        if (lastRead == lastLastRead) { 
            repeatedBrokenRead++;
            if (repeatedBrokenRead > 300 && elapsedSec > 20) {
                CORE0_EXIT_HOT(1, "-4 6502 repeat reads %04x", lastRead);
                break;
            }
        } else { 
            repeatedBrokenRead = 0;
        }
        lastLastRead = lastRead;
        //if ((lastRead & _0xff00) == 0xd500 && atariCart.accessD500(lastRead)) 
        //    onMmuChange();
        //if (bankNr(lastWrite) == pageNr_d500)) resume6502(); 
#endif
    }    
    //PROFILE_BMON((bHead - bmonTail) & bmonArraySzMask);

#if 0  // this should be do-nothing code, why does it destroy core0 loop timing after
// heavy interrupts
    if (bmonCaptureDepth > 0) {
        bool skip = false;
        for(int i = 0; i < sizeof(bmonExcludes)/sizeof(bmonExcludes[0]); i++) { 
            if ((bmon & bmonExcludes[i].mask) == bmonExcludes[i].value) {
                skip = true;
                break;
            }
        }
        if (skip) 
            continue;
        bmonCaptureDepth--;
        *psramPtr = bmon;
        psramPtr++;
        if (psramPtr == psram_end) 
            psramPtr = psram; 
    } else { 
        for(int i = 0; i < sizeof(bmonTriggers)/sizeof(bmonTriggers[0]); i++) { 
//                for(auto &t : bmonTriggers) {
            BmonTrigger &t = bmonTriggers[i];
            if (t.count > 0 && t.depth > 0 && (bmon & t.mask) == t.value) {
                if (t.skip > 0) { 
                    t.skip--;
                } else {
                    bmonCaptureDepth = t.depth - 1;
                    t.count--;
                    for(int i = min(prerollBufferSize, t.preroll); i > 0; i--) { 
                        // Compute backIdx as prerollIndex - i;
                        int backIdx = (prerollIndex + (prerollBufferSize - i)) & (prerollBufferSize - 1);
                        bool skip = false;
                        for(int i = 0; i < sizeof(bmonExcludes)/sizeof(bmonExcludes[0]); i++) { 
                            if ((prerollBuffer[backIdx] & bmonExcludes[i].mask) == bmonExcludes[i].value) {
                                skip = true;
                                break;
                            }
                        }
                        if (skip) 
                            continue;
                        *psramPtr = prerollBuffer[backIdx];
                        psramPtr++;
                        if (psramPtr == psram_end) 
                            psramPtr = psram; 
                    }

                    bmon |= (0x80000000 | t.mark | busEnabledMark);
                    t.mark = 0; 
                    *psramPtr = bmon;
                    psramPtr++;
                    if (psramPtr == psram_end) 
                        psramPtr = psram;
                    *psramPtr = XTHAL_GET_CCOUNT();
                    psramPtr++;
                    if (psramPtr == psram_end) 
                        psramPtr = psram;
                    break;
                }
            }
        }
        if (bmonCaptureDepth > 0)
            continue;
    }
    #ifdef BMON_PREROLL
    prerollBuffer[prerollIndex] = bmon;
    prerollIndex = (prerollIndex + 1) & (prerollBufferSize - 1); 
    #endif
#endif // #if 0
    if (bmonHead == bmonTail) CSIM_CORE0_YIELD();
}

// The read ring (bmon.h), best effort: called after each write (the loop
// alternates), bmonRdBatch entries at a time, so a write waits behind at
// most that many reads. Only R-Time 8's $D5B9 reads matter (each advances
// its nibble sequence).
void CORE0_HOTSPOTS_ATTR core0_onBmonReads() {
    const unsigned int rHead = bmonRdHead;
    const unsigned int depth = rHead - bmonRdTail;
#ifdef FAKE_SIO
    if (depth == 0)
        bmonFakeRdBacklog = false;
    if (bmonFakeRdBacklog) {
        if (depth > bmonFakeRdHwm) bmonFakeRdHwm = depth;
        if (depth > bmonRdDrainSz) bmonFakeRdLaps++;
    } else
#endif
    {
        const uint32_t now = CSIM_PEEK_CCOUNT();
        if (depth > 0) ++bmonRdDepths[bmonDepthBucket(depth)];
        if (depth > bmonRdHwm) {   // before the clamp
            bmonRdHwm = depth;
            bmonRdMaxTag = BmonMaxTag{now - bmonRdLastDrain, core0PhaseAddr, core0Phase};
        }
        if (depth > bmonRdDrainSz) bmonRdLaps++;   // reads skipped: fine (see bmon.h)
        bmonRdLastDrain = now;
        haltObserve(bmonHead, now);   // the halt latency's bound: a look at the write ring's head too
    }
    // No CORE0_PHASE() here: a read drain is short (bmonRdBatch reads), and
    // with the rings alternating it runs between a write's handling and
    // the next write drain, so marking it would hide that write (a $D1FF
    // write's ~10 us showed as "reads").
    if (depth > bmonRdDrainSz)   // only the newest: core 0's work as with a 256 ring
        bmonRdTail = rHead - (bmonRdDrainSz - 16);
    // Not unrolled: IRAM is tight (GCC's unrolled copy was ~1 KB, and
    // pushed .data, core 0's interrupt stack with it, into core 1's hot
    // data bank: verify_core1_hot_data).
#pragma GCC unroll 1
    for (int n = 0; n < bmonRdBatch && bmonRdTail != rHead; ++n) {
        const uint32_t r0 = (bmonRdArray[bmonRdTail & bmonRdArraySzMask].r0 & bmonMask) >> bmonR0Shift;
        bmonRdTail++;   // (refresh cycles aren't in the ring: core 1 skips them)
        wedgeNote(bmonRdTail - 1, r0ToAddr(r0));
#if CMPHALT_TRIGGER
        {
            const uint32_t pair = (cmphaltRdPrev << 16) | r0ToAddr(r0);
            if (__builtin_expect(pair == cmphaltTrigPairs[0] || pair == cmphaltTrigPairs[1] || pair == cmphaltTrigPairs[2], 0))
                cmphaltTrigger(bmonRdTail - 1);
            cmphaltRdPrev = pair;   // the low half: this read
        }
#endif
#ifdef RTIME8_CLOCK
        if (r0ToAddr(r0) == _0xd5b9) {
            rtime8.read(&d000Read[_0x5b9]);
        }
#endif
    }
}
// Core 0's housekeeping between bus monitor passes: simulated key input, PBI
// interrupts, the once-a-second checks (elapsedSec, the watchdog, exit
// conditions). core0Loop() calls it once per bmonTimeout pass (about every
// 50 ms) on hardware, and csim_board_tick() calls it at the same interval.
// Always inlined, so core0Loop() keeps the code it had when this was
// written out in its loop. An exit condition calls core0_exit() (exitReason
// and exitFlag) and returns true at once, so the first one to fire names
// the exit and core0Loop() breaks out of its loop, as the inline code did.
// csim, which keeps calling this, ends the run on exitFlag.
// PBI requests core0_utilityTasks()'s poll handled because bmon never
// dispatched them (reported at the end of the run).
DRAM_ATTR int pbiPollCatches = 0;
#ifndef CSIM
// Core 1's watchdog: core 0 checks once a second that core 1 still serves
// the bus (the bmon heads move: core 1 pushes every bus cycle but refresh
// into one ring or the other, the 6502 halted or not). Quiet for
// kCore1QuietSec with phi2 running, core 1 is dead: core 0 ends the run
// with a failure exit (core0_exit(), "-10 CORE1_FAULT ..." with the fault,
// or "-10 CORE1_HANG ..." with core 1's PC from the assist-debug unit), so
// the exit report, DONE, then EXIT_COREDUMP's panic: a core dump, the
// reboot and the Sidecar's fetch. A core 1 fault used to leave main hung:
// core 1 runs on the ROM's vectors, whose fatal handler prints on the ROM
// UART and spins (ets_fatal_exception_handler), so no reboot, no boot
// report and no core. core1ExceptionHandler() (below) records it instead.
// Quiet with phi2 stopped is an Atari powered off: logged, not a failure.
// A long PBI request can't fake it: the once-a-second block fires once on
// its return, not once per second missed.
struct Core1Fault {
    uint32_t valid;   // set last, by core1ExceptionHandler()
    uint32_t pc, exccause, excvaddr;
};
DRAM_ATTR volatile Core1Fault core1Fault = {};
static constexpr int kCore1QuietSec = 3;
DRAM_ATTR static unsigned core1WatchHeads = 0;
DRAM_ATTR static int core1QuietSec = 0;
DRAM_ATTR static bool core1ClockStoppedLogged = false;
static void core1Stalled();   // below (flash: core 1 isn't on the bus)
#endif
#if (defined(TEST_CORE1_FAULT) || defined(TEST_CORE1_HANG)) && !defined(CSIM)
DRAM_ATTR bool testCore1Armed = false;   // setup(): this boot didn't follow a panic
#endif
#if defined(TEST_PANIC) && TEST_PANIC > 0 && !defined(CSIM)
DRAM_ATTR bool testPanicArmed = false;   // setup(): this boot didn't follow a panic
// The wild pointer, through a volatile so the compiler can't see it's bad.
DRAM_ATTR volatile uintptr_t testPanicAddr = 4;
#endif


#if A8BB_SIDECAR && !defined(CSIM)
// Diagnostic mode: for the Sidecar's work that reads or writes main's flash
// (fetching a core dump, a firmware update). Entered only at boot, from
// setup(), when the Sidecar's reply to the boot report (BootStatus) asks for
// it: before core 1 starts or the bus is ever attached, so a running Atari
// is simply never served (it crashes, which is accepted: either main just
// crashed, which is why there's a core dump, or the Atari isn't powered on
// yet). The Sidecar can't put a running main in diagnostic mode; to force
// it, it resets main and answers the next boot report. From here on core 0
// only serves the link, the core dump (Core) included. Only a reset leaves
// it. The hot bmon loop never polls the link at all.
// Planned hardware: main will also hold the Atari's reset line low here, so
// an Atari left running unserved can't hurt itself. No reset line on the
// current boards yet.
// The flags (SidecarDiagnosticFlag):
//   Panic: abort(), a deliberate crash to test core dumps (the panic
//     handler writes one and reboots).
//   FetchFirmware: pull the Sidecar's Firmware object into the next app
//     slot and restart into it (SidecarHost::installFirmware()).
[[noreturn]] static void sidecarDiagnosticMode() {
    const uint8_t flags = sidecarHost.diagnosticFlags();
    LOG("Diagnostic mode (Sidecar, flags %02x): bus never attached; serving the link until reset\n",
           flags);
    fflush(stdout);
    if (flags & static_cast<uint8_t>(SidecarDiagnosticFlag::Panic)) {
        // Serve the link briefly first: the ack of the Sidecar's reply.
        const int64_t start = esp_timer_get_time();
        while (esp_timer_get_time() - start < 100000)
            sidecarHost.pollDiagnostic();
        LOG("Diagnostic mode: panic requested by the Sidecar\n");
        fflush(stdout);
        abort();
    }
    if (flags & static_cast<uint8_t>(SidecarDiagnosticFlag::FetchFirmware)) {
        sidecarHost.installFirmware();   // restarts into the new app; back here only on failure
        LOG("Diagnostic mode: OTA failed; serving the link until reset\n");
        fflush(stdout);
    }
    for (;;)
        sidecarHost.pollDiagnostic();   // serves Core (the core dump) too
}
#endif

#ifdef FAKE_SIO
// The bench (or csim) SIO stress test's fake 6502 (fakeSio.h), every
// FAKE_SIO_TICK_US from the bmon loop rather than from the 50 ms utility
// pass: roughly what the bmon loop sees under a real Atari's heavy PBI load,
// with core0_utilityTasks() still at its production rate. One step submits
// a request; then the dispatch a real 6502's trigger write ($D830/$D840)
// would get through core0_onBmonChange(), counted apart from the utility
// pass's catches (which should stay at 0); then another step completes it
// (or re-issues it for a copy-in, dispatched in the same tick too).
#ifndef FAKE_SIO_TICK_US
#define FAKE_SIO_TICK_US 1000
#endif
DRAM_ATTR int fakeSioTriggers = 0;
static inline __attribute__((always_inline)) IRAM_ATTR void core0_fakeSioTick() {
    CORE0_PHASE(PH_FAKESIO, 0);
    PbiIocb *pbiRequest = (PbiIocb *)&pbiROM[0x30];
    fakeSioPoll();
    bmonFakeWrBacklog = bmonFakeRdBacklog = true;   // (bmon.h)
    // A step that leaves a request pending (a new one, or a copy-in's
    // re-issue) gets its trigger at once, as a 6502's would: up to 4 rounds.
    for (int round = 0; round < 4; ++round) {
        // In order: whatever bmon holds goes first, as a trigger write
        // would come after it. Bounded, as in core0_utilityTasks().
        for (int n = 0; n <= bmonArraySzMask && bmonHead != bmonTail; ++n)
            core0_onBmonChange();
        if (pbiRequest[0].req != 0) {
            fakeSioTriggers++;
            handlePbiRequestHot(&pbiRequest[0]);
        } else if (pbiRequest[1].req != 0) {
            fakeSioTriggers++;
            handlePbiRequestHot(&pbiRequest[1]);
        } else {
            break;
        }
        fakeSioPoll();
        bmonFakeWrBacklog = bmonFakeRdBacklog = true;
    }
}
#endif

DRAM_ATTR bool everyNRanThisPass = false;   // EVERYN_TICKS (main.h)

static inline __attribute__((always_inline)) IRAM_ATTR bool core0_utilityTasks() {
    everyNRanThisPass = false;
#if A8BB_SLED && defined(SLED_CAPTURE) && SLED_CAPTURE
    if (sledSnapsTaken < kSledSnaps &&
        XTHAL_GET_CCOUNT() - sledGoAt >= 240000u * kSledSnapAfterMs[sledSnapsTaken]) {
        const unsigned int h = bmonRdHead;
        for (int i = 0; i < kSledSnapReads; i++)
            sledSnap[sledSnapsTaken][i] = sledR0Addr(bmonRdArray[(h - kSledSnapReads + i) & bmonRdArraySzMask].r0);
        sledSnapsTaken++;
    }
#endif
    // The Sidecar link is polled here every 100 ms (below; branch
    // exp-txalign: the bmon loop serving Sidecar->main commands, which
    // until now only diagnostic mode did, sidecarDiagnosticMode()).
    // Main->Sidecar commands (SIO, CIO, Mount) are main's own calls.
    // A PBI request normally reaches handlePbiRequestHot() through bmon: the
    // 6502's write to the request block ($D830/$D840) is the one that sets
    // req. A pending req here means that dispatch never happened: the bmon
    // entry was lost, or a backlog discard (bmonTail = bmonHead) dropped it.
    // Every build polls both blocks on each pass (about every 50 ms) and
    // counts what it catches, which on real hardware should be nothing.
    // With FAKE_CLOCK (no 6502, so no trigger writes) this is the only way in.
    // Only with bmon drained: a trigger write still queued there gets its
    // normal dispatch (which then finds req clear, if this ran first). So
    // drain it here first: the work above (the Sidecar poll, ...) takes
    // longer than the longest write-free gap of a busy bus (FAKE_CLOCK's
    // fake bus: ~2.8 us), so without this the check almost never saw bmon
    // empty (11 of 590 passes) and the fallback never fired. Bounded, so a
    // write flood can't keep us here.
    for (int n = 0; n <= bmonArraySzMask && bmonHead != bmonTail; ++n)
        core0_onBmonChange();
    CORE0_PHASE(PH_UTIL, 0);
    if (haltDropPending) haltDropReport();
    if (bmonHead == bmonTail) {
        PbiIocb *pbiRequest = (PbiIocb *)&pbiROM[0x30];
        if (pbiRequest[0].req != 0) {
            pbiPollCatches++;
            handlePbiRequestHot(&pbiRequest[0]);
        } else if (pbiRequest[1].req != 0) {
            pbiPollCatches++;
            handlePbiRequestHot(&pbiRequest[1]);
        }
    }


    if (deferredInterrupt 
        && (d000Write[_0x1ff] & pbiDeviceNumMask) != pbiDeviceNumMask
        && (d000Write[_0x301] & 0x1) != 0
    )
        raiseInterrupt();

    if (/*XXINT*/1 && (ioCount > ioCountAtBoot ||
            (config.interruptStartDelay > 0 && elapsedSec - bootStartSec > config.interruptStartDelay))) {
        static DRAM_ATTR uint32_t ltsc = 0;
        if (config.interruptTicks > 0 && XTHAL_GET_CCOUNT() - ltsc > config.interruptTicks) { 
            ltsc = XTHAL_GET_CCOUNT();
            raiseInterrupt();
        }
    }

#if defined(FAKE_CLOCK) 
// TODO: before we support FAKE io, avoid adding flakey data
// to the profile counters by copying them before enabling 
// core0 interrupts, and restoring the profile arrays after
// re-disabling interrupts, maybe in SCOPED_INTERRUPTS_ENABLE
    if (0 && elapsedSec > 10) { //XXFAKEIO
        // Stuff some fake PBI commands to exercise code in the core0 loop during timing tests 
        DRAM_ATTR static uint32_t lastTsc = XTHAL_GET_CCOUNT();
        DRAM_ATTR static constexpr uint32_t tickInterval = 240 * 1000;
        if (XTHAL_GET_CCOUNT() - lastTsc > tickInterval) {
            lastTsc = XTHAL_GET_CCOUNT();
            PbiIocb *pbiRequest = (PbiIocb *)&pbiROM[0x30];
            static int step = 0;
            if (step == 0) { 
                // stuff a fake CIO put request
                pbiRequest->cmd = 1; // interrupt 
                pbiRequest->stackprog = 0x82;
                pbiRequest->req = REQ_FLAG_STACKWAIT;
            } else if (step == 1) { 
                // stuff a fake SIO sector read request 
                AtariDCB *dcb = atariMem.dcb;
                dcb->DBUFHI = 0x40;
                dcb->DBUFLO = 0x00;
                dcb->DDEVIC = 0x31; 
                dcb->DUNIT = 2;
                dcb->DAUX1++; 
                dcb->DAUX2 = 0;
                dcb->DCOMND = 0x52;
                pbiRequest->cmd = 2; // read a sector 
                pbiRequest->stackprog = 0x82;
                pbiRequest->req = REQ_FLAG_STACKWAIT;
            } else if (step == 2) { 
                
            }
            step = (step + 1) % 2;
        }
    }
#endif 

    EVERYN_TICKS(240 * 1000010) { // XXSECOND
        CORE0_PHASE(PH_SEC, 0);
        elapsedSec++;
#if defined(HALT_HOLD_US) && HALT_HOLD_US > 0 && defined(HALT_HOLD_DMA_OFF) && HALT_HOLD_DMA_OFF
        if (haltHoldDmaOff && elapsedSec >= 5 && atariRam[0x022f] != 0) {
            atariRam[0x022f] = 0;   // SDMCTL
            haltHoldDmaOffWrites++;
        }
#endif
#if defined(RESET_AFTER) && RESET_AFTER > 0
        if (resetAfterArmed && elapsedSec == RESET_AFTER) {
            resetAfterArmed = false;
            if (config.runSec > 0 && resetSecBefore + elapsedSec + RESET_AFTER >= config.runSec) {
                // LOGHOT: interrupts are masked here (core0Loop()); LOG() is
                // printf() on a standalone build, whose lock aborts.
                LOGHOT("RESET_AFTER: %d s: no reboot, the run ends in less than %d s\n", (int)RESET_AFTER, (int)RESET_AFTER);
            } else {
                LOGHOT("RESET_AFTER: %d s: safe reboot %u of main (the 6502 parked first)\n", (int)RESET_AFTER,
                       (unsigned)(resetBoots + 1));
                requestSafeReboot();
            }
        }
#endif
        if (config.diskIdleSwapDelay >= 0 && ioCount > 0 && elapsedSec > config.diskIdleSwapDelay + lastIoSec) { 
            lastIoSec = elapsedSec;
            if (--config.diskIdleSwapRepeat < 0) 
                config.diskIdleSwapDelay = -1;
            simulatedKeyInput.putKeys(config.diskIdleSwapKeys);
            diskRotatePending = true;   // rotateDrives(), at the next PBI request
        }


#if defined(TEST_PANIC) && TEST_PANIC > 0 && !defined(CSIM)
        // -DTEST_PANIC=<n>: crash core 0 here, hot, once elapsedSec passes
        // n, as a bug in normal operation would (a wild store:
        // StoreProhibited), to test the core dump path end to end: the
        // panic handler's dump, the reboot, the Sidecar's fetch. Once per
        // boot that didn't follow a panic (testPanicArmed), so main doesn't
        // crash-loop when nothing stops it after the reboot.
        if (testPanicArmed && elapsedSec > TEST_PANIC) {
            *reinterpret_cast<volatile uint32_t *>(testPanicAddr) = elapsedSec;
        }
#endif
#ifdef HAVE_REFRESH
        // refresh_ stuck low (writesRefreshLow): warn once, after enough
        // writes that a glitch can't be it.
        if (!refreshLowWarned && writesRefreshLow >= 1000) {
            refreshLowWarned = true;
            LOGHOT("WARNING: refresh_ (GPIO%d) read low on %u of %u writes: stuck low or miswired? "
                   "Core 1 records no reads; halts release blind (resume6502() timeouts %u)\n",
                   (int)bus.refresh_.pin, writesRefreshLow, bmonHead, resumeTimeouts);
        }
#endif
#ifndef CSIM
        {   // Core 1's watchdog (core1Fault, above).
            const unsigned heads = bmonHead + bmonRdHead;
            if (heads != core1WatchHeads) {
                core1WatchHeads = heads;
                core1QuietSec = 0;
                core1ClockStoppedLogged = false;
            } else if (++core1QuietSec >= kCore1QuietSec) {
                hotCacheResume();    // HOT_CACHE_TRAP: core1Stalled() is flash code
                core1Stalled();
                hotCacheSuspend();
            }
        }
#endif
#if defined(TEST_CORE1_FAULT) && TEST_CORE1_FAULT > 0 && !defined(CSIM)
        // -DTEST_CORE1_FAULT=<n>: core 1 faults mid-run once elapsedSec
        // passes n (its L1 block pointers made wild for 1 ms: its next bus
        // cycle's load is a LoadProhibited), to test the watchdog's fault path.
        // Once per boot that didn't follow a panic. Not with FAKE_SIO: its
        // core 0 code reads the same pointers and can fault in that 1 ms.
        if (testCore1Armed && elapsedSec > TEST_CORE1_FAULT) {
            testCore1Armed = false;
            // Wild for 1 ms (core 1's next bus cycle is ~1 us away), then
            // back, so core 0's own later reads (the exit report's MMU dump)
            // find them intact.
            // Every table core 1 picks a block from: l1Blocks[], and for
            // $4000 and $C000 extBanks[] and osEnL1BlockMux[].
            static volatile uintptr_t wild = 4;   // volatile: the compiler can't see it's bad
            static L1Block *saved[nrL1Blocks + 256 + 4];
            L1Block **tables[] = {mmuState.l1Blocks, mmuState.extBanks, mmuState.osEnL1BlockMux};
            const int sizes[] = {nrL1Blocks, 256, 4};
            int n = 0;
            for (int t = 0; t < 3; ++t)
                for (int i = 0; i < sizes[t]; ++i) {
                    saved[n++] = tables[t][i];
                    tables[t][i] = reinterpret_cast<L1Block *>(wild);
                }
            const uint32_t t0 = XTHAL_GET_CCOUNT();
            while (XTHAL_GET_CCOUNT() - t0 < 240 * 1000) {}
            n = 0;
            for (int t = 0; t < 3; ++t)
                for (int i = 0; i < sizes[t]; ++i)
                    tables[t][i] = saved[n++];
        }
#endif
#if defined(TEST_CORE0_HANG) && TEST_CORE0_HANG > 0 && !defined(CSIM)
        // -DTEST_CORE0_HANG=<n>: core 0 hangs (spins, interrupts masked: no
        // watchdog, no reboot) once elapsedSec passes n, so main goes
        // silent on the link: the Sidecar's main link watchdog
        // (MAIN_LINK_SILENT, ioTimeoutSec). Its reset boots main in
        // diagnostic mode, where this never runs.
        if (elapsedSec > TEST_CORE0_HANG)
            for (;;) { asm volatile("" ::: "memory"); }
#endif
#if defined(TEST_CORE1_HANG) && TEST_CORE1_HANG > 0 && !defined(CSIM)
        // -DTEST_CORE1_HANG=<n>: core 1 stops (stalled, RUNSTALL) once
        // elapsedSec passes n, as a hang would: the watchdog's hang path.
        if (testCore1Armed && elapsedSec > TEST_CORE1_HANG) {
            testCore1Armed = false;
            REG_SET_BIT(SYSTEM_CORE_1_CONTROL_0_REG, SYSTEM_CONTROL_CORE_1_RUNSTALL);
        }
#endif
#if defined(IRQ_JAM_TEST) && IRQ_JAM_TEST > 0
        if (irqJammed && elapsedSec >= IRQ_JAM_TEST) {
            irqUnjam(true);   // the bus is hot: core 1 releases the pin
            LOGHOT("IRQ_JAM_TEST: irq_ released at %d s\n", elapsedSec);
        }
#endif
#if defined(TEST_FAIL_EXIT) && TEST_FAIL_EXIT > 0
        // -DTEST_FAIL_EXIT=<n>: a failure exit (negative, as the timeouts'
        // are) once elapsedSec passes n, to test the exit's core dump
        // (EXIT_COREDUMP) where nothing else fails: the timeouts are off
        // in FAKE_CLOCK builds.
        if (elapsedSec > TEST_FAIL_EXIT && exitFlag == 0)
            CORE0_EXIT_HOT(1, "-9 TEST_FAIL_EXIT");
#endif
        // At 15 s, once the boot's first I/O has come (DOS is up), or with
        // no drives at all (nothing to wait for: a BASIC or cartridge boot).
        if (elapsedSec - bootStartSec == 15 && (ioCount > ioCountAtBoot || noDrivesConfigured())) {
            simulatedKeyInput.putKeys(config.bootKeyboardInput);
        }
#if CONFIG_A8BB_SYSMONITOR
        if (config.sysMonitorSec > 0 && (elapsedSec % config.sysMonitorSec) == 0) {  // XXSYSMON
            sysMonitorRequested = 1;
        }
#endif

#ifndef FAKE_CLOCK
        DRAM_ATTR static int lastWD = 0;
        if (watchDogCount == lastWD) { 
            secondsWithoutWD++;
        } else { 
            secondsWithoutWD = 0;
        }
        lastWD = watchDogCount;
#if 0 // XXPOSTDUMP
        if (sizeof(bmonTriggers) >= sizeof(BmonTrigger) && secondsWithoutWD == config.wdTimeoutSec - 1) {
            bmonTriggers[0].value = bmonTriggers[0].mask = 0;
            bmonTriggers[0].depth = 3000;
            bmonTriggers[0].count = 1;
    
        }
#endif
        if (config.wdTimeoutSec > 0 && secondsWithoutWD >= config.wdTimeoutSec) { 
            CORE0_EXIT_HOT(1, "-1 Watchdog timeout");
            return true;
        }
        if (config.ioTimeoutSec > 0 && elapsedSec - lastIoSec > config.ioTimeoutSec) {  
            CORE0_EXIT_HOT(1, "-2 IO timeout");
            return true;
        }
        if (1 && atariRam[_0x600] == 0xde) { 
            atariRam[_0x600] = 0;
            lastIoSec = elapsedSec;
            secondsWithoutWD = 0;
            ioCount++;
        }
#endif // #ifndef FAKE_CLOCK
        if (elapsedSec - bootStartSec == 1) { 
            bmonMax = mmuChangeBmonMaxEnd = mmuChangeBmonMaxStart = 0;
            bmonStatsClear();
#ifdef FAKE_SIO
            bmonFakeWrHwm = bmonFakeRdHwm = 0;
#endif
        }
#if 0 // XXPOSTDUMP
        if (sizeof(bmonTriggers) >= sizeof(BmonTrigger) && elapsedSec == conf.runSec - 1) {
            bmonTriggers[0].value = bmonTriggers[0].mask = 0;
            bmonTriggers[0].depth = 1000;
            bmonTriggers[0].count = 1;
        }
#endif

        // config.runSec directly: a "static int runSec = config.runSec" here
        // got a C++ init guard (a flash call every second).
        const int runSec = config.runSec;
        if(elapsedSec + resetSecBefore > runSec && runSec > 0) {
            CORE0_EXIT_HOT(1, "0 Specified run time reached");
            return true;
        }
        if(atariRam[754] == 0xef || atariRam[764] == 0xef) {
            CORE0_EXIT_HOT(1, "1 Exit hotkey pressed");
            return true;
        }
        if(atariRam[754] == 0xee || atariRam[764] == 0xee) {
            config.wdTimeoutSec = config.ioTimeoutSec = 1200;
            lastIoSec = elapsedSec;
            secondsWithoutWD = 0;
            atariRam[712] = 255;
        }
        if(exitFlag) {
            if (!core0_exitPending())
                CORE0_EXIT_HOT(exitFlag, "2 Exit command received");
            return true;
        }
    }
    // (EVERYN blocks from here on: longest interval first, main.h.)
    if (1) {
        static const DRAM_ATTR int keyTicks = 301 * 240 * 1000; // 150ms
        EVERYN_TICKS(keyTicks) {
            CORE0_PHASE(PH_KEY, 0); 
            // Inject the next key only once the Atari has taken the
            // last one (CH, $2FC, back to $FF), so none is overwritten.
            if (simulatedKeyInput.available() && atariRam[764] == 255) {
                uint8_t c = simulatedKeyInput.getKey();
                if (c != 255)  {
                    bmonMax = 0;
                    atariRam[764] = ascii2keypress[c];
                }
            }
        }
    }

#if A8BB_SIDECAR
    // Serve the Sidecar from the bmon loop, every 100 ms: poll() is one
    // i2slink_hint() when nothing is new; when it is, it reads the frame
    // (waiting at most one beam window, ~374 us) and answers one command
    // (Nop, the host's object reads; hot-safe: IRAM, memory only). Its
    // time counts against the bmon keep-up rule (bmon.h): the two rings
    // mean only reads can be lost while it runs, never a write. The
    // slowest poll goes into the io: line ("poll"). Last of the EVERYN
    // blocks: the shortest interval goes last (main.h), or it starves them.
    // -DNO_LINK_POLL=1 (bench A/B): leave it out.
#ifndef NO_LINK_POLL
    EVERYN_TICKS(240 * 100000) {
        CORE0_PHASE(PH_POLL, 0);
        const uint32_t t0 = XTHAL_GET_CCOUNT();
        if (sidecarHost.poll())
            sidecarHost.pollsServed++;
        // The Sidecar's one-shot flags (SetFlags, SidecarMainFlag), acted on
        // here, after the poll that took them. Interrupt: the PBI device's
        // IRQ, as config.interruptTicks raises it (deferred by
        // raiseInterrupt() itself while the device isn't selectable).
        if (sidecarHost.sidecar().takeMainFlags(static_cast<uint32_t>(SidecarMainFlag::Interrupt)))
            raiseInterrupt();
        // Screenshot: sent from the cold PBI handler's next IRQ call (pbi.cpp).
        if (sidecarHost.sidecar().takeMainFlags(static_cast<uint32_t>(SidecarMainFlag::Screenshot)))
            screenshotRequested = 1;
        // Reboot: park the 6502, then reset (requestSafeReboot()).
        if (sidecarHost.sidecar().takeMainFlags(static_cast<uint32_t>(SidecarMainFlag::Reboot))) {
#if defined(WARM_RESTART) && WARM_RESTART
            rebootFlagsTaken++;
#endif
            requestSafeReboot();
        }
        const uint32_t dt = XTHAL_GET_CCOUNT() - t0;
        sidecarHost.polls++;
        if (dt > sidecarHost.pollTicksMax)
            sidecarHost.pollTicksMax = dt;
        const uint32_t us = dt / 240U;
        ++sidecarHost.pollUs[us < 4 ? 0 : us < 16 ? 1 : us < 64 ? 2 : us < 256 ? 3 : 4];
    }
#endif   // NO_LINK_POLL
#endif

    return false;
}

// heap_caps_print_heap_info() through LOG(): IDF's prints with printf(),
// which only reaches main's own console, so -sc captures (the Sidecar's
// console) lost the startup and shutdown heap reports. The same function,
// line for line, on IDF's private region list (heap_private.h, from the
// heap component's directory: main/CMakeLists.txt): each region's
// multi_heap_get_info() takes and drops its lock, and LOG() runs outside
// it. Flash code, cold bus only, like IDF's.
#ifdef CSIM
static void logHeapInfo(uint32_t) {}   // csim has no ESP heap
#else
static void logHeapInfo(uint32_t caps) {
    multi_heap_info_t info;
    LOG("Heap summary for capabilities 0x%08" PRIX32 ":\n", caps);
    heap_t *heap;
    SLIST_FOREACH(heap, &registered_heaps, next) {
        if (heap_caps_match(heap, caps)) {
            multi_heap_get_info(heap->heap, &info);
            LOG("  At 0x%08x len %d free %d allocated %d min_free %d\n", (unsigned)heap->start,
                (int)(heap->end - heap->start), (int)info.total_free_bytes, (int)info.total_allocated_bytes,
                (int)info.minimum_free_bytes);
            LOG("    largest_free_block %d alloc_blocks %d free_blocks %d total_blocks %d\n",
                (int)info.largest_free_block, (int)info.allocated_blocks, (int)info.free_blocks,
                (int)info.total_blocks);
        }
    }
    LOG("  Totals:\n");
    heap_caps_get_info(&info, caps);
    LOG("    free %d allocated %d min_free %d largest_free_block %d\n", (int)info.total_free_bytes,
        (int)info.total_allocated_bytes, (int)info.minimum_free_bytes, (int)info.largest_free_block);
}
#endif

volatile float foo = 1.01;
CORE0_HOTSPOTS_ATTR void core0Loop() {
    psramPtr = psram;

    // disable PBI ROM by corrupting it 
    //pbiROM[0x03] = 0xff;

    int bmonCaptureDepth = 0;

    const static DRAM_ATTR int prerollBufferSize = 64; // must be power of 2
    uint32_t prerollBuffer[prerollBufferSize]; 
    uint32_t prerollIndex = 0;

    if (psram == NULL) {
        for(auto &t : bmonTriggers) t.count = 0;
    }
#if A8BB_SLED
    // The sled, hot: core 0 has been in its hot regime since threadFunc()
    // masked interrupts (sledRun()). Its report waits for a cold moment
    // (sledLandingReport()); a Sidecar build sends a summary now.
#if defined(SLED_LOOP) && SLED_LOOP > 0
    // A runtime branch, not a bare return: the rest of core0Loop() stays
    // linked (handlePbiRequestHot() and the hot checks with it).
    if (sledLoopOnly) {
        sledLoop();
        return;
    }
#endif
    sledRun();
    if (sledResult.noClock)
        LOGHOT("SLED: no bus clock (the Atari off): the real map at once\n");
    else LOGHOT("SLED: %s after %u ms, %s after %u us more; the real map back, the stub let go\n",
           sledResult.caught ? DRAM_STR("looping at $4C4C") : DRAM_STR("NOT CAUGHT (timed out)"),
           (unsigned)sledResult.loopingMs,
           sledResult.inStub ? DRAM_STR("in the stub") : DRAM_STR("NOT IN THE STUB"), (unsigned)sledResult.stubUs);
#endif
    busyWait6502Ticks(10000);
    // TODO: why is this needed?  seems to hint at a bug in core1 loop maybe impacting resume6502 
    // elsewhere.  Possibly figured out, see notes in resume6502()
    //REG_WRITE(GPIO_ENABLE1_W1TC_REG, bus.halt_.mask);
    // Not resume6502(): its blind wait can end before core 1 has served a
    // cycle here, and the 6502 never boots (it waited 15 bmon entries
    // when bmon logged reads too). Hold the halt release until the 6502 has
    // written twice; bmon logs only writes now. Wait as long as the Atari
    // takes to power up and run: a short timeout here took the release
    // back before core 1 had served a cycle on miner6 #2, whose Atari
    // comes up later, and the 6502 stayed halted. The wait gives up after
    // 1 s with a bench FAKE_CLOCK and 30 s on real hardware, and the run
    // ends there (exit -6). Only time with the bus clock running counts:
    // an Atari still off (phi2 stopped) is waited for, not a failure. A
    // main that booted while its Sidecar was being flashed (boot.sh -sc,
    // the Atari off; ~40 s on miner6 .4) timed out here every run, and
    // its core dump was the next run's "main crashed" (2026-11-25). The
    // clock test is memory only (core 1 is on the bus: no GPIO reads from
    // core 0): core 1 pushes every bus cycle but refresh into one bmon ring
    // or the other, the 6502 halted or not, so the heads move exactly when
    // phi2 runs; each 1 ms window counts if they moved in it.
    bmonTail = bmonHead;
    mmuState.pinReleaseMask |= bus.halt_.mask;
#if A8BB_SLED
    // The sled's stub, spinning in page 6 since sledRun(): let it go now,
    // with core 0 in its loop (interrupts masked, bmon kept up); its PORTB
    // write and the OS's cold start are the writes waited for below.
    if (sledGoPending) {
        sledGoPending = false;
#if defined(SLED_CAPTURE) && SLED_CAPTURE
        sledCapN = 0;
        sledSnapsTaken = 0;
        sledGoAt = XTHAL_GET_CCOUNT();
#endif
        ((volatile uint8_t *)atariRam)[kSledGo] = 1;
    }
#endif
#if !defined(CSIM) || defined(CSIM_BUS_CYCLE)   // csim: core 0 is a coroutine there
    {
#ifdef FAKE_CLOCK
        static const DRAM_ATTR uint64_t firstWriteTimeout = 240000000ULL;       // 1 s
#else
        static const DRAM_ATTR uint64_t firstWriteTimeout = 30 * 240000000ULL;  // 30 s
#endif
        static constexpr uint32_t kWindow = 240000;   // 1 ms
        uint32_t windowStart = XTHAL_GET_CCOUNT();
        unsigned windowHeads = bmonHead + bmonRdHead;
        uint64_t waited = 0;   // with the clock running; CCOUNT wraps every 17.9 s
        for (int n = 0; n < 2; n++) {
            const unsigned int oldHead = bmonHead;
            while (oldHead == bmonHead && waited < firstWriteTimeout) {
                AsmNops<30>::generate();
                const uint32_t now = XTHAL_GET_CCOUNT();
                if (now - windowStart >= kWindow) {
                    const unsigned heads = bmonHead + bmonRdHead;
                    if (heads != windowHeads)   // bus cycles: phi2 runs
                        waited += now - windowStart;
                    windowHeads = heads;
                    windowStart = now;
                }
            }
        }
        // Fatal: return through threadFunc's exit path, which stalls core 1
        // and unmasks interrupts before printing. No printf here: with
        // interrupts masked, newlib's stdout lock calls abort().
        if (waited >= firstWriteTimeout) {
            CORE0_EXIT_HOT(1, "-6 Startup timeout, no 6502 writes seen");
            return;
        }
    }
#endif
    busyWait6502Ticks(15);
    mmuState.pinReleaseMask &= haltMaskNOT;

#if defined(PROFILE_GPIO_SAMPLE) && defined(FAKE_CLOCK)
    profileGpioSampleBurstForCycles(PROFILE_GPIO_SAMPLE_CYCLES);
    CORE0_EXIT_HOT(1, "0 Specified sample time reached");
#endif

    bmonTail = bmonHead;
    haltObserve(bmonHead, XTHAL_GET_CCOUNT());   // the halt latency's bound starts here
    wedgeRearm(bmonRdHead);
#ifdef FAKE_SIO
    // Short bmon passes for the fake 6502 (core0_fakeSioTick()); the utility
    // tasks still every ~50 ms, every fakeSioUtilityEvery-th pass.
    constexpr int fakeSioUtilityEvery = 50 * 1000 / FAKE_SIO_TICK_US;
    int fakeSioPasses = 0;
#endif
    while(!exitFlag && !WARM_RESTART_PENDING()) {
        uint32_t stsc = XTHAL_GET_CCOUNT();
#ifdef FAKE_SIO
        const static DRAM_ATTR uint32_t bmonTimeout = 240 * FAKE_SIO_TICK_US;
#else
        const static DRAM_ATTR uint32_t bmonTimeout = 240 * 1000 * 50;
#endif
	    while(XTHAL_GET_CCOUNT() - stsc < bmonTimeout && !exitFlag && !WARM_RESTART_PENDING()) {   // a hot exit: at once (a frozen core 1 moves no head)
            CSIM_HOOK();
#if !defined(CSIM) || defined(CSIM_BUS_CYCLE)
            // Warning: this is a core0 ifetch hotspot, with a hand-tuned loop delay.
            // Either ring wakes it (reads arrive on nearly every cycle;
            // the rings are drained alternately: a write, then a few reads).
            while(
                XTHAL_GET_CCOUNT() - stsc < bmonTimeout && 
                bmonHead == bmonTail && bmonRdHead == bmonRdTail) {
#pragma GCC unroll 8
                // (Writes only here: unrolled 8 times, every check costs IRAM.)
                for (int poll = 0; poll < 8 && bmonHead == bmonTail; ++poll) {
                    loopNezDelay(33);   // 30 passes + setup; was 15 two-cycle passes
                }
                // csim: nothing to do until the 6502's next bus cycle, so let
                // it run now instead of spinning out the clock-read budget.
                CSIM_CORE0_YIELD();
            }
#endif // CS
            // Alternate: a write, then a few reads (bmonRdBatch), so a
            // write backlog can't hold R-Time 8's $D5B9 reads (the
            // time-critical ones: each must be answered before the next,
            // ~4 bus cycles on) behind it; the writes' work tolerates a
            // few us more (I/O and resume latency).
            if (bmonHead != bmonTail)
                core0_onBmonChange();
            if (bmonRdHead != bmonRdTail)
                core0_onBmonReads();
        }
        //restartHalted6502();
#ifdef FAKE_SIO
        core0_fakeSioTick();
        if (++fakeSioPasses < fakeSioUtilityEvery)
            continue;
        fakeSioPasses = 0;
#endif
        if (core0_exitPending() || core0_utilityTasks())   // a hot exit named: no utility pass after it
            break;
    }
}

#if !A8BB_SIDECAR && !defined(GPIO19_IN_USE) && !defined(CSIM)
static void waitForUsbConsoleHost(const char *when, uint32_t timeoutMs);
void usbConsoleReport();   // pbi.cpp
#endif

// The core dump holds .data, .bss and the heap, not core 1's hot section
// (.dram0.core1_hot, core1_last.ld: mmuState with the bmon heads, both
// rings, l1Blocks, d000Read/d000Write, pbiROM, cartBankLatch, the bmon
// tails). The exit path copies it whole into a PSRAM block allocated before
// the bus goes hot, so a core has it: in gdb, a symbol X of that section is
// at core1HotCopy + (&X - core1HotCopyBase); tools/bmon_core.py prints the rings from it.
extern "C" uint8_t _core1_hot_start[], _core1_hot_end[];   // core1_last.ld
DRAM_ATTR uint8_t *core1HotCopy = nullptr;
DRAM_ATTR uintptr_t core1HotCopyBase = 0, core1HotCopySize = 0;
DRAM_ATTR unsigned int bmonCopyWrHead = 0, bmonCopyRdHead = 0;
#ifndef CSIM   // csim: no such section, no core dump
static IFLASH_ATTR void core1HotCopyAlloc() {
    core1HotCopyBase = (uintptr_t)_core1_hot_start;
    core1HotCopySize = _core1_hot_end - _core1_hot_start;
    core1HotCopy = (uint8_t *)heap_caps_malloc(core1HotCopySize, MALLOC_CAP_SPIRAM);
}
static IFLASH_ATTR void core1HotCopyFill() {
    if (core1HotCopy != nullptr)
        memcpy(core1HotCopy, _core1_hot_start, core1HotCopySize);
}
#else
static void core1HotCopyAlloc() {}
static void core1HotCopyFill() {}
#endif
#ifndef FAKE_CLOCK
// The exit report's ring listing: oldest first, ending at the newest
// (head - 1), 16 a line ("W0015", "R00ff"); "|F|" marks the head at a
// failure's freeze (entries after it: the detach's settle), "|D|" the
// wedge detector's head (the reads it judged end there). Only the newest
// `tail` entries, reaching back far enough to show each marker with 32
// entries before it; -DBMON_DUMP_FULL=1: the whole ring (a failure's core
// has the whole ring either way: tools/bmon_core.py).
#ifndef BMON_DUMP_FULL
#define BMON_DUMP_FULL 0
#endif
static IFLASH_ATTR void bmonPrintRing(const char *name, const BmonEntry *ring, unsigned size, unsigned head,
                                      unsigned frozenHead, bool frozen, unsigned detHead, bool det,
                                      unsigned tail) {
    unsigned n = size;
    if (!BMON_DUMP_FULL) {
        n = tail;
        if (frozen && head - frozenHead + 32 > n) n = head - frozenHead + 32;
        if (det && head - detHead + 32 > n) n = head - detHead + 32;
        n = (n + 15) & ~15u;
        if (n > size) n = size;
    }
    LOG("bmon %s ring, oldest first (head %u, newest %u of %u%s):\n", name, head, n, size,
        frozen ? ", |F| the freeze" : "");
    std::string line;
    for (unsigned k = 0; k < n; k++) {
        const unsigned idx = head - n + k;
        if (frozen && idx == frozenHead) line += "|F| ";
        if (det && idx == detHead) line += "|D| ";
        const uint32_t r0 = ring[idx & (size - 1)].r0 >> bmonR0Shift;
        char e[8];
        snprintf(e, sizeof(e), "%c%04x ", (r0 & bus.rw.mask) ? 'R' : 'W', (unsigned)r0ToAddr(r0));
        line += e;
        if (k % 16 == 15) { LOG("bmon %s: %s\n", name, line.c_str()); line.clear(); }
    }
    if (!line.empty()) LOG("bmon %s: %s\n", name, line.c_str());
}
#endif

#if defined(WARM_RESTART) && WARM_RESTART
static void warmRestart();   // below
#endif
// Core 1's loop variant (iloop_pbi<>'s cartridge bank select), fixed when
// core 1 starts: a warm restart can't change it (WARM_RESTART).
DRAM_ATTR static volatile bool core1DataBankSel = false;
void IFLASH_ATTR threadFunc(void *) { 
    LOG("CORE0: threadFunc() start\n");

    if (resetSecBefore > 0)
        LOG("runSec %d (%d s of the run before this boot: %d s left)\n", config.runSec, resetSecBefore,
            config.runSec - resetSecBefore);
    else
        LOG("runSec %d\n", config.runSec);
    uint8_t chipid[6];
    esp_read_mac(chipid, ESP_MAC_WIFI_STA);
    mmuDebugPrint();
    LOG("HW_TYPE %s\n", HW_TYPE);
    LOG("BOARD_VERSION %s\n", A8BB_BOARD_NAME);   // the pin map (-DBOARD_VERSION, pinDefs.h)
    LOG("MAC: %02X:%02X:%02X:%02X:%02X:%02X\n",chipid[0], chipid[1], chipid[2], chipid[3], chipid[4], chipid[5]);
    LOG("GIT: " GIT_VERSION " \n");
#ifdef BOOT_TOKEN
    // -DBOOT_TOKEN=<n>: a per-build marker, so a test (boot.sh -sc's
    // reflash soak) can tell this build's image from the last one's.
    LOG("BOOT_TOKEN %d\n", (int)(BOOT_TOKEN));
#endif
    // Setup is done and core 1 has the bus: boot.sh powers on the Atari at
    // this line (tools/power_on_when_up.sh). Keep the text as it is. The
    // Sidecar, told so, releases the Atari's RESET, which it held while
    // main booted.
    LOG("boot config: %s\n", bootConfigSummary.c_str());
    // (BOOT COMPLETE came early, in setup(): the Atari can power on before the sled.)

    //XT_INTEXC_HOOK oldnmi = _xt_intexc_hooks[XCHAL_NMILEVEL];
    uint32_t oldint;

#ifndef FAKE_CLOCK
    // The exit report's copy of both rings, allocated now: core0Loop()'s
    // return is still hot (core 1 serving), so no malloc there.
    BmonEntry *bmonCopy = new BmonEntry[bmonArraySz + bmonRdArraySz];
#endif
    core1HotCopyAlloc();
    // Boot time, the last cold moment: core 1 running (on the transparent
    // map), core 0 about to go hot, where core0Loop() first chooses the
    // sled's map or the real one (sledRun()). esp_timer_get_time() is the
    // S3's system timer, running from the chip's reset (the ROM's and the
    // bootloader's time included).
    LOG("BOOT_TIME: %u ms of uptime: core 1 running, core 0 going hot (the sled or the real map next)\n",
        (unsigned)(esp_timer_get_time() / 1000));
#if A8BB_HOT_CACHE_TRAP
    LOG("HOT_CACHE_TRAP: caches suspended while core 0 is hot (a hidden flash/PSRAM access panics)\n");
#endif
    portDISABLE_INTERRUPTS();
    disableCore0WDT();
    //_xt_intexc_hooks[XCHAL_NMILEVEL] = my_nmi; 
    //__asm__ __volatile__("rsil %0, 1" : "=r"(oldint) : );

    for (;;) {
#if A8BB_HOT_CACHE_TRAP
        core0LoopCacheTrapped();   // IRAM all the way: threadFunc() itself is flash
#else
        core0Loop();
#endif
#if defined(WARM_RESTART) && WARM_RESTART
        if (warmRestartPending && !exitFlag) {
            warmRestart();   // cold; back hot (interrupts masked) for core0Loop()'s sled
            continue;
        }
#endif
        break;
    }
#if defined(SLED_LOOP) && SLED_LOOP > 0 && defined(SLED_LOOP_RESTART) && SLED_LOOP_RESTART > 0
    if (sledRestartPending) {
        // The 6502 is parked in native RAM: main may go cold and restart.
        enableCore0WDT();
        portENABLE_INTERRUPTS();
        sledLoopReport();
        LOG("SLED_LOOP: parked at $%04x after %u us; main restarts under it\n", kSledPark, (unsigned)sledParkUs);
        sledRestartRtc = sledRestart;
#if A8BB_SIDECAR
        // The Sidecar records a bus timeline across the restart (what the
        // parked 6502 does through it), from 200 ms before.
        if (sidecarHost.sidecar().present() && !sidecarHost.sidecar().loopback()) {
            sidecarSystemFlags(static_cast<uint32_t>(SidecarSystemFlag::RestartingSelf), 0);
            vTaskDelay(pdMS_TO_TICKS(200));
        }
#endif
        rebootRestart();   // core 1 stopped, the pads released, esp_restart()
#ifdef CSIM
        for (;;) { CSIM_HOOK(); (void)XTHAL_GET_CCOUNT(); }   // the reboot happens at the next CPU tick
#endif
    }
#endif
#ifndef FAKE_CLOCK
    // Both rings (writes, then reads): the reads show a wedged 6502's loop.
    // With their heads: the report prints them oldest first.
    bmonCopyWrHead = bmonHead;
    bmonCopyRdHead = bmonRdHead;
    for(int i = 0; i < bmonArraySz; i++)
        bmonCopy[i].r0 = bmonArray[i].r0;
    for(int i = 0; i < bmonRdArraySz; i++)
        bmonCopy[bmonArraySz + i].r0 = bmonRdArray[i].r0;
#endif
    // Detach before stalling core 1: stalled mid-cycle, it could hold
    // extSel_, MPD or the data bus driven under the Atari. Then put the
    // tables back (core 1 is stopped): the exit report reads them. A
    // failure exit did it already, at the decision (core1FreezeForExit()):
    // a second disableBus() would save the transparent tables over the real.
    if (!core1Frozen) {
#if defined(CSIM) && defined(CSIM_BUS_CYCLE)
        csim_board_exit_hold();   // no 6502 running on into the detach (csim only)
#endif
        disableBus();
        busyWait6502Ticks(20);
        REG_SET_BIT(SYSTEM_CORE_1_CONTROL_0_REG, SYSTEM_CONTROL_CORE_1_RUNSTALL);
    }
    mmuState.safeCopy(mmuStateSaved);
    core1HotCopyFill();   // core 1 stopped, its real tables back: into the core dump
    uint32_t in0 = REG_READ(GPIO_IN_REG);
    uint32_t in1 = REG_READ(GPIO_IN1_REG);
    uint32_t en0 = REG_READ(GPIO_ENABLE_REG);
    uint32_t en1 = REG_READ(GPIO_ENABLE1_REG);

    busywait(.001);
    enableCore0WDT();
    portENABLE_INTERRUPTS();
    a8logSidecarReopen();
    core0_exitHotFinish();   // cold now: the hot exit's reason into exitReason
#if defined(RESET_AFTER) && RESET_AFTER > 0
    LOG("RESET_AFTER: the run's end: %u safe reboots, %d s in all\n", (unsigned)resetBoots,
        elapsedSec + resetSecBefore);
#endif
#if !A8BB_SIDECAR && !defined(GPIO19_IN_USE) && !defined(CSIM)
    waitForUsbConsoleHost("exit report", 2000);
    usbConsoleReport();   // pbi.cpp: the periodic output's waits for the host
#endif
#ifdef FAKE_CLOCK
    LOG("Shutdown atariRam[0x0180]=%02x\n", atariRam[0x0180]);
#endif
    //_xt_intexc_hooks[XCHAL_NMILEVEL] = oldnmi;
    //__asm__("wsr %0,PS" : : "r"(oldint));
#ifndef CSIM   // (csim has no GPIO registers to sample)
    if (core1Frozen) {
        LOG("FREEZE pins (at the failure, before the detach): GPIO_IN %08" PRIx32 " %08" PRIx32
            " EN %08" PRIx32 " %08" PRIx32 ": halt_ %s%s, irq_ %s%s\n", freezeIn0, freezeIn1, freezeEn0, freezeEn1,
            (freezeIn1 & bus.halt_.mask) ? "high" : "LOW", (freezeEn1 & bus.halt_.mask) ? " (driven)" : "",
            (freezeIn1 & bus.irq_.mask) ? "high" : "LOW", (freezeEn1 & bus.irq_.mask) ? " (driven)" : "");
    }
#endif
    LOG("GPIO_IN_REG: %08" PRIx32 " %08" PRIx32 "\n", in0, in1);
    LOG("GPIO_EN_REG: %08" PRIx32 " %08" PRIx32 "\n", en0, en1);
    LOG("in1: ");
    if ((in1 & bus.extSel.mask) == 0) LOG("(extsel_ AL)");
    if ((in1 & bus.halt_.mask) == 0) LOG("(halt_ AL)");
    if ((in1 & bus.irq_.mask) == 0) LOG("(irq_ AL)");
    if ((in1 & bus.mpd.mask) == 0) LOG("(mpd_ AL)");
    LOG("\n");
    LOG("en1: ");
    if ((en1 & bus.extSel.mask) != 0) LOG("(extsel_)");
    if ((en1 & bus.halt_.mask) != 0) LOG("(halt_)");
    if ((en1 & bus.irq_.mask) != 0) LOG("(irq_)");
    if ((en1 & bus.mpd.mask) != 0) LOG("(mpd_)");
    LOG("\n");
    logHeapInfo(MALLOC_CAP_SPIRAM);
    logHeapInfo(MALLOC_CAP_INTERNAL);
    mmuDebugPrint();
#ifndef FAKE_CLOCK
    LOG("bmonMax: %d mmuChangeBmonMaxEnd: %d mmuChangeBmonMaxStart: %d laps: writes %u reads %u\n", bmonMax,
        mmuChangeBmonMaxEnd, mmuChangeBmonMaxStart, bmonLaps, bmonRdLaps);   
    LOG("bmonArray:\n");
    uint16_t *addrHistogram = (uint16_t *)(uint8_t *)heap_caps_malloc(64 * 1024 * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    LOG("addrHistogram allocated %p\n", addrHistogram);
    if (addrHistogram != NULL) { 
        for(int n = 0; n < 64 * 1024; n++) addrHistogram[n] = 0;

        for(int i = 0; i < (int)(bmonArraySz + bmonRdArraySz); i++) { 
            uint32_t r0 = (bmonCopy[i].r0) >> bmonR0Shift;
            uint16_t addr = r0ToAddr(r0);
            addrHistogram[addr]++;
 	
            uint8_t data = (bmonCopy[i].r0 & 0xff);
            if (bmonExclude(bmonCopy[i].r0)) continue;
            if (0) { // exhaustively print every bmon entry  
                char rw = (r0 & bus.rw.mask) != 0 ? 'R' : 'W';
#ifdef HAVE_REFRESH
                if ((r0 & bus.refresh_.mask) == 0) rw = 'F';
#endif
                    LOG("%c %04x %02x\n", rw, addr, data);
            }
        }
        for(int addrCount = 0; addrCount < 10; addrCount++) {
            uint16_t hotAddr = 0;
            int hotAddrCount = 0;
            for(int n = 0; n < 64 * 1024; n++) {
                if (addrHistogram[n] > hotAddrCount) {
                    hotAddr = n;
                    hotAddrCount = addrHistogram[n];
                }
            }
            LOG("bmon hotspot %d: addr=%04x count=%d\n", addrCount, (int)hotAddr, hotAddrCount);
            addrHistogram[hotAddr] = 0;
       }
    }
#if A8BB_WEDGE_DETECT
    if (wedgeFired && wedgeBrk)
        LOG("BRK TRAP: JMP ($0206) at read head %u; pinReleaseMask %08" PRIx32
            " (halt_ %s), PORTB %02x, D1FF %02x, cart bank %02x, NMIEN %02x\n",
            wedgeRdHead, wedgePinReleaseMask,
            (wedgePinReleaseMask & bus.halt_.mask) ? "released" : "held where core 1 asserts it",
            wedgePortb, wedgeD1ff, wedgeCartBank, wedgeNmien);
    else if (wedgeFired)
        LOG("WEDGE: reads stuck at $%04x (%u of the last %d drained), read head %u; pinReleaseMask %08" PRIx32
            " (halt_ %s), PORTB %02x, D1FF %02x, cart bank %02x, NMIEN %02x\n",
            wedgeAddr, wedgeHits, kWedgeWindow, wedgeRdHead, wedgePinReleaseMask,
            (wedgePinReleaseMask & bus.halt_.mask) ? "released" : "held where core 1 asserts it",
            wedgePortb, wedgeD1ff, wedgeCartBank, wedgeNmien);
    const bool wedgeDet = wedgeFired;
    const unsigned wedgeDetHead = wedgeRdHead;
#else
    const bool wedgeDet = false;
    const unsigned wedgeDetHead = 0;
#endif
    bmonPrintRing("writes", bmonCopy, bmonArraySz, bmonCopyWrHead, core1FrozenWrHead, core1Frozen, 0, false, 128);
    bmonPrintRing("reads", bmonCopy + bmonArraySz, bmonRdArraySz, bmonCopyRdHead, core1FrozenRdHead, core1Frozen,
                  wedgeDetHead, wedgeDet, 512);
 #endif


#ifdef PROFILE_ENABLE_ARRAY
    profilePrint(opt.histogram, ramReads);
#endif
    
    LOG("DUMP %.2f\n", millis() / 1000.0);
    
    if (opt.tcpSendPsram && psram != NULL) { 
        LOG("TCP SEND %.2f\n", millis() / 1000.0);
        //j.begin();
        //wdtReset();
        yield();
        //disableCore0WDT();
        //disableLoopWDT();
        while(!sendPsramTcp((char *)psram, psram_sz)) delay(1000);
    }
#ifndef FAKE_CLOCK
    if (opt.dumpPsram && psram != NULL) {
        const char *ops[256] = {0}; // XXOPS
        //ops[0] = "brk";
        ops[0x60] = "rts";
        ops[0xd8] = "cld";
        ops[0x68] = "pla";
        ops[0x85] = "sta $xx";
        ops[0x95] = "sta $xx,x";
        ops[0x8d] = "sta $xxxx";
        ops[0x9d] = "sta $xxxx,x";
        ops[0x81] = "sta ($xx,x)";
        ops[0x91] = "sta ($xx,y)";
        ops[0x95] = "sta $xxxx,y";

        ops[0xa9] = "lda #nn";
        ops[0xa5] = "lda $nn";
        ops[0xad] = "lda $nnnn";

        ops[0x40] = "rti";
        ops[0x4c] = "jmp $nnnn";

        ops[0xaa] = "tax";
        ops[0xa8] = "tay";
        ops[0x98] = "tya";
        ops[0xba] = "tsx";
        ops[0x9a] = "txs";

        ops[0xa0] = "ldy #nn";

        ops[0x8e] = "stx $nnnn";
        ops[0x86] = "stx $nn";
        ops[0x96] = "stx $nn,y";

        ops[0x8c] = "sty $nnnn";
        ops[0x84] = "sty $nn";
        ops[0x94] = "sty $nn,x";
        ops[0x58] = "cli";
        ops[0x78] = "sei";

        ops[0xf0] = "beq $nn";
        ops[0xd0] = "bne $nn";
        ops[0x30] = "bmi $nn";
        ops[0x10] = "bpl $nn";
        ops[0x90] = "bcc $nn";
        ops[0xb0] = "bcs $nn";

        ops[0x20] = "jsr $aaaa";
        ops[0xa2] = "ldx #nn";
        ops[0x24] = "bit $nn";
        ops[0x2c] = "bit $nnnn";

        ops[0xce] = "dec $nnnn";
        ops[0xde] = "dec $nn,x";
        ops[0xee] = "inc $nnnn";
        ops[0xfe] = "inc $nn,x";

        ops[0x6c] = "jmp ($nnnn)";
        ops[0xe6] = "inc $nn";
        ops[0xcc] = "cpy $nnnn";
        ops[0x0e] = "asl #nn";
        ops[0x08] = "php";
        ops[0xc0] = "cpy #nn";
        ops[0xc8] = "iny";
        ops[0xb9] = "lda $nnnn,y";
        ops[0x38] = "sec";
        ops[0x18] = "clc";


        uint32_t lastTrigger = 0;

        for(uint32_t *p = psram; p < psram + min(opt.dumpPsram, (int)(psram_end - psram)); p++) {
            //printf("P %08X\n",*p);
            //if ((*p & copyResetMask) && !(*p &pins.extDecode.mask))
            //if ((*p & copyResetMask) != 0)
            //s += sfmt("%08x\n", *p);

            if (1) {
                if ((*p & 0x80000000) != 0 && p < psram_end - 1) {
                    LOG("BT%7d us ", (int)(*(p + 1) - lastTrigger) / 240);
                    lastTrigger = *(p + 1);
                } else if (*p != 0) { 
                    LOG("B            ");
                }
                uint32_t r0 = ((*p) >> bmonR0Shift);
                uint16_t addr = r0ToAddr(r0);
                char rw = (r0 & bus.rw.mask) != 0 ? 'R' : 'W';
#ifdef HAVE_REFRESH
                if ((r0 & bus.refresh_.mask) != 0) rw = 'F';
#endif
                uint8_t data = (*p & 0xff);
                const char *op = ops[data];
                if (op == NULL) op = "";
                if (*p != 0) {
                    LOG("%c %04x %02x   %s\n", rw, addr, data, op);
                }
                if ((*p & 0x80000000) != 0 && p < psram_end - 1) {
                    // skip the timestamp
                    p++;
                }
            }
            //if (p > psram + 1000) break;
            //wdtReset();
            //if (((p - psram) % 0x1000) == 0) printf("%08x\n", p - psram);
        }
        yield();
    }
    LOG("atariRam[754] = %d\n", atariRam[754]);
    LOG("pbiROM[0x100] = %d\n", pbiROM[0x100]);
    LOG("reg[0xd301] = 0x%02x\n", d000Write[0x301]);
#if A8BB_SLED
    sledLandingReport();
#if defined(SLED_CAPTURE) && SLED_CAPTURE
    sledCaptureReport();
#endif
#if defined(SLED_LOOP) && SLED_LOOP > 0
    sledLoopReport();
#endif
#endif
    LOG("reg[0xd1ff] = 0x%02x\n", d000Write[0x1ff]);
    LOG("ioCount %d, interruptCount %d\n", ioCount, pbiInterruptCount);
    if (structLogs) structLogs->print();
    LOG("Page 6: ");
    for(int i = 0x600; i < 0x620; i++) { 
        LOG("%02x ", atariRam[i]);
    }
    LOG("\nHATABS: ");
    for(int x = 0x031A; x <= 0x31a + 36 && atariRam[x] != 0; x += 3) { 
        LOG("%c=%04x ", atariRam[x], atariRam[x + 1] + (atariRam[x + 2] << 8));
    }
    LOG("\npbiROM:\n");
    for(int i = 0; i < min((int)sizeof(pbiROM), 0x60); i++) { 
        LOG("%02x ", pbiROM[i]);
        if (i % 16 == 15) LOG("\n");
    }
    LOG("\nstack:\n");
    for(int i = 0; i < 256; i++) { 
        if (i % 16 == 0) LOG("\n0x1%02x: ", i);
        LOG("%02x ", atariRam[i + 0x100]);
    }
    LOG("\ndisplay list:\n");
    uint16_t dlist = atariRam[560] + (atariRam[561] << 8);
    for(int i = 0; i < 32; i++) { 
        if (i % 8 == 0) LOG("%04x: ", dlist + i);
        LOG("%02x ", atariRam[dlist + i]);
        if (i % 8 == 7) LOG("\n");
    }
    dumpScreenToSerial('B');      // the text screen: always (small)
#if defined(SCREEN_DUMP_LOG) && SCREEN_DUMP_LOG
    dumpScreenshot("shutdown");   // graphics modes too: tools/screenshot_png.py
#endif
#endif
    
    int memReadErrors = 0;//(atariRam[0x609] << 24) + (atariRam[0x608] << 16) + (atariRam[0x607] << 16) + atariRam[0x606];
    LOG("SUMMARY %-10.2f/%d e%d i%d d%d %s\n", millis()/1000.0, config.runSec, memReadErrors, 
        pbiInterruptCount, ioCount, exitReason.c_str());
    LOG("PBI requests caught by the poll, not bmon: %d\n", pbiPollCatches);
#ifdef FAKE_SIO
    LOG("FAKE_SIO: %d requests dispatched by the fake trigger (core0_fakeSioTick())\n", fakeSioTriggers);
    fakeSioReport();
#endif
    LOG("pbi_init_complete %d, halts %d, resume6502() timeouts %u\n", pbiROM[0x20], haltCount, resumeTimeouts);
    consoleScreenReport();
    LOG("halts: held <20/<100/<300/<1000/>=1000 us %u/%u/%u/%u/%u; longest %u us (%u handling) at $%04x after core 0's %s %04x, %u s\n",
        (unsigned)haltLatTotal[0], (unsigned)haltLatTotal[1], (unsigned)haltLatTotal[2], (unsigned)haltLatTotal[3],
        (unsigned)haltLatTotal[4], (unsigned)haltLatMaxAll.us, (unsigned)haltLatMaxAll.handledUs,
        (unsigned)haltLatMaxAll.haltAddr, haltLatPhaseName(haltLatMaxAll.phase), (unsigned)haltLatMaxAll.phaseAddr,
        (unsigned)haltLatMaxAll.sec);
    LOG("HALT_LONG: %u halts held %u us or more\n", (unsigned)haltLongCount, (unsigned)kHaltLongUs);
#if EVICT_LIGHT
    LOG("EVICT_LIGHT: %u (knob %d%s): %u swap halts, %u lit, %u unlit (the Atari's byte, or MPD), %u in the bank window, "
        "%u no held address, %u unverified (last $%04x); after: confirmed %u, doubtful %u, unchecked %u (last lit $%04x, last doubtful $%04x)\n",
        (unsigned)evictLightOn, (int)EVICT_LIGHT,
#if defined(EVICT_LIGHT_ALL) && EVICT_LIGHT_ALL
        ", ALL: every PORTB halt",
#else
        "",
#endif
        (unsigned)evictLightSwaps, (unsigned)evictLightLit, (unsigned)evictLightUnlit, (unsigned)evictLightWindow,
        (unsigned)evictLightNoAddr, (unsigned)evictLightUnverified, (unsigned)evictLightLastUnverified,
        (unsigned)evictLightConfirmed, (unsigned)evictLightDoubtful,
        (unsigned)evictLightUnchecked, (unsigned)evictLightLastAddr, (unsigned)evictLightLastDoubt);
    if (evictLightDoubtful)
        LOG("EVICT_LIGHT: the last doubtful: $%04x %u of %u reads; the commonest other $%04x %u of the newest 64\n",
            (unsigned)evictLightLastDoubt, (unsigned)evictLightDoubtCnt, (unsigned)evictLightDoubtN,
            (unsigned)evictLightDoubtOther, (unsigned)evictLightDoubtOtherCnt);
    if (evictLightNoAddr) {
        LOG("EVICT_LIGHT: the last miss's newest reads:");
        for (int i = 0; i < 24; i++) LOG(" %04x", (unsigned)evictLightMiss[i]);
        LOG("\n");
    }
#endif
    LOG("SWAP_HALT: %u halts unlit, doubtful or held %u us or more (the first %u logged as they came)\n",
        (unsigned)haltNoteCount, (unsigned)kHaltNoteUs, (unsigned)kHaltNoteLogs);
    for (uint32_t i = haltNoteCount > kHaltNoteRing ? haltNoteCount - kHaltNoteRing : 0; i < haltNoteCount; i++) {
        const HaltNote &h = haltNotes[i % kHaltNoteRing];
        char kinds[96];
        haltNoteKindText(h.kind, kinds, sizeof(kinds));
        LOG("SWAP_HALT: #%u: halt %u at $%04x held %u us, held address $%04x:%s (%u s)\n", (unsigned)(i + 1),
            (unsigned)h.idx, h.haltAddr, (unsigned)h.us, h.held, kinds, (unsigned)h.sec);
    }
#if defined(WR_RESAMPLE) && WR_RESAMPLE
    LOG("WR_RESAMPLE: %u PORTB writes checked: P5 differs from the next read in %u, from the late read in %u; "
        "the two later reads differ in %u\n", (unsigned)wrResampleN, (unsigned)wrResampleDiff2,
        (unsigned)wrResampleDiff3, (unsigned)wrResampleDiff23);
    LOG("WR_RESAMPLE: by bit D0-D7, next read:");
    for (int b = 0; b < 8; b++) LOG(" %u", (unsigned)wrResampleBits2[b]);
    LOG("; late read:");
    for (int b = 0; b < 8; b++) LOG(" %u", (unsigned)wrResampleBits3[b]);
    LOG("\n");
    if (wrResampleDiff2 + wrResampleDiff3)
        LOG("WR_RESAMPLE: the last logged: PORTB write %u: P5 $%02x, next read $%02x, late $%02x (before: $%02x) (%u s)\n",
            (unsigned)wrResampleLast.n, wrResampleLast.p5, wrResampleLast.s2, wrResampleLast.s3,
            wrResampleLast.prev, (unsigned)wrResampleLast.sec);
#endif
#if defined(ADDR_RESAMPLE) && ADDR_RESAMPLE
    {   // mmu.h's addrCheck, the newest 16 (core 1 is stopped by now).
        const uint32_t n = core1Hot.addrCheck.n;
        LOG("ADDR_RESAMPLE: %u read cycles' address lines differ between P1 and the re-read\n", (unsigned)n);
        for (uint32_t i = n > 16 ? n - 16 : 0; i < n; i++) {
            const uint32_t r0 = core1Hot.addrCheck.last[i & 15].r0, r2 = core1Hot.addrCheck.last[i & 15].r2;
            LOG("ADDR_RESAMPLE: #%u: P1 $%04x, re-read $%04x, differ %08x (GPIO_IN %08x, %08x; read ring head %u)\n",
                (unsigned)(i + 1), r0ToAddr(r0), r0ToAddr(r2), (unsigned)(r0 ^ r2), (unsigned)r0, (unsigned)r2,
                (unsigned)core1Hot.addrCheck.last[i & 15].head);
        }
    }
#endif
    sioRingReport(exitFlag < 0);   // the ring itself only at a failure (pbi.h)
    if (haltLongCount)
        LOG("HALT_LONG: the last: halt at $%04x held up to %s%u us: unseen %u us (core 0 then in %s %04x), handled %u us (%u s)\n",
            haltLongLast.haltAddr, haltLongLast.approx ? ">=" : "", (unsigned)haltLongLast.us,
            (unsigned)haltLongLast.unseenUs, haltLatPhaseName(haltLongLast.phase), haltLongLast.phaseAddr,
            (unsigned)haltLongLast.handledUs, (unsigned)haltLongLast.sec);
    LOG("HALT_DROP: %u halting writes dropped with a backlog (resume %u, halt %u, pbi caller %u, pbi end %u, "
        "stack wait %u, pbi no-wait %u, pbi sidecar %u)\n", (unsigned)haltDropCount, (unsigned)haltDropBySite[0],
        (unsigned)haltDropBySite[1], (unsigned)haltDropBySite[2], (unsigned)haltDropBySite[3],
        (unsigned)haltDropBySite[4], (unsigned)haltDropBySite[5], (unsigned)haltDropBySite[6]);
    if (haltDropCount)
        LOG("HALT_DROP: the last: halting write $%04x dropped with a backlog of %u at %s (%u s)\n",
            haltDropLast.addr, (unsigned)haltDropLast.n, dropSiteName(haltDropLast.site), (unsigned)haltDropLast.sec);
    LOG("HALT_RUNON: %u halts with writes after the halting write (%u writes; %u RMW second writes not counted)\n",
        (unsigned)haltRunOnHalts, (unsigned)haltRunOnWrites, (unsigned)haltRunOnSameAddr);
    if (haltRunOnHalts)
        LOG("HALT_RUNON: the last: halting write $%04x then %u writes: $%04x $%04x $%04x (%u s)\n",
            haltRunOnLast.haltAddr, (unsigned)haltRunOnLast.n, haltRunOnLast.w[0], haltRunOnLast.w[1],
            haltRunOnLast.w[2], (unsigned)haltRunOnLast.sec);
#if defined(HALT_HOLD_US) && HALT_HOLD_US > 0
    LOG("HALT_HOLD: %u holds of %u us (every %u halts past %u s), %u flips seen, %u ring laps\n",
        (unsigned)haltHolds, (unsigned)HALT_HOLD_US, (unsigned)HALT_HOLD_EVERY, (unsigned)HALT_HOLD_AFTER,
        (unsigned)haltHoldFlips, (unsigned)haltHoldLaps);
    LOG("HALT_HOLD: %u holds saw writes (6502 not held: expected 0 but in csim)\n", (unsigned)haltHoldRunOn);
    LOG("HALT_HOLD: reads in holds %u, at the held address %u (%u%%)\n", (unsigned)haltHoldReadSum,
        (unsigned)haltHoldTopSum, haltHoldReadSum ? (unsigned)(100ULL * haltHoldTopSum / haltHoldReadSum) : 0u);
#if defined(HALT_HOLD_DMA_OFF) && HALT_HOLD_DMA_OFF
    LOG("HALT_HOLD: DMA_OFF %u (SDMCTL zeroed %u times)\n", (unsigned)haltHoldDmaOff, (unsigned)haltHoldDmaOffWrites);
#endif
#if defined(HALT_LIGHT) && HALT_LIGHT
    LOG("HALT_HOLD: LIGHT %u (knob %d): %u holds lit, %u unlit (the Atari serves the held byte, or MPD)\n",
        (unsigned)haltLightOn, (int)HALT_LIGHT, (unsigned)haltLightHolds, (unsigned)haltLightUnlit);
#endif
#if defined(A15_PULLUP) && A15_PULLUP
    LOG("HALT_HOLD: A15_PULLUP %u\n", (unsigned)a15PullupOn);
#endif
    LOG("HALT_HOLD: A15-only %d, %u skipped; held addresses by top digit 0-F, none:"
        " %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u\n", HALT_HOLD_A15, (unsigned)haltHoldSkips,
        (unsigned)haltHoldByNibble[0], (unsigned)haltHoldByNibble[1], (unsigned)haltHoldByNibble[2],
        (unsigned)haltHoldByNibble[3], (unsigned)haltHoldByNibble[4], (unsigned)haltHoldByNibble[5],
        (unsigned)haltHoldByNibble[6], (unsigned)haltHoldByNibble[7], (unsigned)haltHoldByNibble[8],
        (unsigned)haltHoldByNibble[9], (unsigned)haltHoldByNibble[10], (unsigned)haltHoldByNibble[11],
        (unsigned)haltHoldByNibble[12], (unsigned)haltHoldByNibble[13], (unsigned)haltHoldByNibble[14],
        (unsigned)haltHoldByNibble[15], (unsigned)haltHoldByNibble[16]);
    if (haltHoldRunOn)
        LOG("HALT_HOLD: the last hold with writes: hold %u, %u writes: halting write $%04x, held $%04x, first write $%04x at %u us after read $%04x\n",
            (unsigned)haltHoldRunOnLast.hold, (unsigned)haltHoldRunOnLast.n, haltHoldRunOnLast.haltAddr,
            haltHoldRunOnLast.heldAddr, haltHoldRunOnLast.firstWrite, (unsigned)haltHoldRunOnLast.us,
            haltHoldRunOnLast.readBefore);
    LOG("HALT_HOLD: by the held address: %u holds ended flipped, %u recovered (an address one bit away, %u+ reads); the strict rule: %u; %u holds held at an A15=1 address (the whole hold's)\n",
        (unsigned)haltHoldEndFlips, (unsigned)haltHoldRecovered, (unsigned)kHaltHoldFlipMin, (unsigned)haltHoldFlips,
        (unsigned)haltHoldHeldA15);
    if (haltHoldLast.hold != 0) {
        const HaltHoldLastRec &L = haltHoldLast;
        static const char *const kCls[] = {"clean", "recovered", "ENDED FLIPPED"};
        // bmonRdHead stopped at the failure decision (core 1 frozen); the
        // BRK trap's and the wedge's own read index when they fired.
        const unsigned int exitIdx = wedgeFired ? wedgeRdHead : bmonRdHead;
        LOG("HALT_HOLD_LAST: hold %u %s, held $%04x (%u reads) / $%04x (%u reads from read %u) of %u; ended %u reads before the exit\n",
            (unsigned)L.hold, kCls[L.cls], L.held, (unsigned)L.heldCnt, L.other, (unsigned)L.otherCnt,
            (unsigned)L.otherFirst, (unsigned)L.total, (unsigned)(exitIdx - L.endIdx));
    }
    if (haltHoldFlips)
        LOG("HALT_HOLD: the last flip: hold %u, held $%04x -> $%04x after %u reads (%u + %u reads)\n",
            (unsigned)haltHoldLastFlip[0], (unsigned)haltHoldLastFlip[1], (unsigned)haltHoldLastFlip[2],
            (unsigned)haltHoldLastFlip[3], (unsigned)haltHoldLastFlip[4], (unsigned)haltHoldLastFlip[5]);
#endif
#if defined(HALT_LEADIN) && HALT_LEADIN
    {
        static const char *const kLdBytes[9] = {"$BE ldx abs,y", "$BF lax abs,y", "$BC ldy abs,x", "$BA tsx",
                                                "$B6 ldx zp,y", "$AE ldx abs", "$9E shx abs,y", "$FE inc abs,x",
                                                "$3E rol abs,x"};
        static const char *const kLdOther[10] = {
            "cart pha;$BE, pbi off", "cart pha;$BE, pbi on", "$D7 pha;$BE, pbi off", "$D7 pha;$BE, pbi on",
            "$90 pha;$BE", "PBI ROM $DA0A (extSel+MPD)", "$D7 sta;$BE, pbi off", "$D7 sta;$BE, pbi on",
            "cart sta;$BE, pbi on", "?"};
        static const char *const kLdCtrl[9] = {
            "$DA0A, MPD off (ROM fights main)", "$DA0A, MPD only (data floats)", "$DA0A, nothing (the ROM alone)",
            "$DA0A, extSel+MPD, no data", "cart sta;$BE + MPD", "$D7 sta;$BE + MPD", "$90 sta;$BE + MPD",
            "CONTROL cart sta;$60 rts (light)", "CONTROL OS ROM $FFFE (BRK)"};
        LOG("LEADIN: %u shots (suite version %u), holds of %u us, %u ring laps, %u halts passed in target mode;"
            " ANTIC's DMA off for %u shots, on for %u\n",
            (unsigned)leadinShots, (unsigned)leadinVersion, (unsigned)HALT_LEADIN_US, (unsigned)leadinLaps,
            (unsigned)leadinPassed, (unsigned)leadinDmaOff, (unsigned)leadinDmaOn);
#if defined(LA_TRIGGER) && LA_TRIGGER
        LOG("LEADIN_LA: %u holds marked for the logic analyzer (one per %u s at most)\n", (unsigned)leadinLaMarks,
            (unsigned)HALT_LEADIN_LA_SEC);
#endif
        if (leadinShots == 0)
            LOG("LEADIN: NO SHOTS: the 6502 never armed one (not the lead-in cart? boot configuration LEADIN, "
                "stress-leadin.car.gz from spiffs/stress.c -DSTRESS_LEADIN=1)\n");
        for (int k = 0; k < kLdSlots; k++) {
            const LeadinTally &T = leadinTally[k];
            if (T.shots == 0) continue;
            char name[48];
            const int b = k % 30;
            const char *under = k < 30 ? "" : ", under ~";
            static const char *const kLdLight[4] = {"LIGHT $DA0A ($00 till 50 us)", "LIGHT cart sta;$BE ($00)",
                                                    "LIGHT $D7 sta;$BE ($00)", "LIGHT $90 sta;$BE ($00)"};
            if (k >= 40 && k < 49) snprintf(name, sizeof name, "%s", kLdCtrl[k - 40]);
            else if (k == 56) snprintf(name, sizeof name, "%s", "V10 $D7 $00, no extSel");
            else if (k == 57) snprintf(name, sizeof name, "%s", "V10 $D7 nothing driven");
            else if (k == 30) snprintf(name, sizeof name, "%s", "V10 $90 the Atari's DRAM answers");
            else if (k >= 52 && k <= 55) snprintf(name, sizeof name, "%s", kLdLight[k - 52]);
            else if (b < 9) snprintf(name, sizeof name, "cart sta;%s%s", kLdBytes[b], under);
            else if (b >= 10 && b < 19) snprintf(name, sizeof name, "$90 sta;%s", kLdBytes[b - 10]);
            else if (b >= 20) snprintf(name, sizeof name, "%s%s", kLdOther[b - 20], under);
            else snprintf(name, sizeof name, "?");
            LOG("LEADIN: %2d %-40s held $%04x: %u shots, %u flipped (%u ended flipped), onset us min %u mean %u max %u;"
                " wrong halt %u, held address unseen %u, NOT HELD %u, other one-bit neighbours $%04x\n",
                k, name, T.held, (unsigned)T.shots, (unsigned)T.flipped, (unsigned)T.ended,
                (unsigned)T.onsetMin, T.flipped ? (unsigned)(T.onsetSum / T.flipped) : 0u, (unsigned)T.onsetMax,
                (unsigned)T.wrongHalt, (unsigned)T.notSeen, (unsigned)T.notHeld, T.otherBits);
            if (T.flipped) {
                char line[kLdBins * 7 + 1];
                int n = 0;
                for (int b = 0; b < kLdBins - 1; b++) n += snprintf(line + n, sizeof line - n, " %u", (unsigned)T.bins[b]);
                LOG("LEADIN: %2d onsets by %u us:%s\n", k, (unsigned)kLdBinUs, line);
            }
        }
        if (leadinLastWrongHalt)
            LOG("LEADIN: the last wrong-page halt: $%04x\n", (unsigned)leadinLastWrongHalt);
    }
#endif
#ifdef HAVE_REFRESH
    LOG("writes with refresh_ low: %u of %u%s\n", writesRefreshLow, bmonHead,
        writesRefreshLow ? " (refresh_ stuck low or miswired?)" : "");
#endif
    LOG("GPIO_IN_REG: %08" PRIx32 " %08" PRIx32 "\n", REG_READ(GPIO_IN_REG),REG_READ(GPIO_IN1_REG)); 
    LOG("GPIO_EN_REG: %08" PRIx32 " %08" PRIx32 "\n", REG_READ(GPIO_ENABLE_REG),REG_READ(GPIO_ENABLE1_REG)); 
    LOG("extMem swaps %d evictions %d d1ff %02x pinDr %08lx\n", 
        extMem.swapCount, extMem.evictCount, d000Write[0x1ff], 0L/*pinDriveMask*/);

    LOG("cartBankLatch %02x atariCart.bankA0 %02x l1Blocks[0xa0] %p cartBanks[1] %p atariCart.image[1].l1Block %p\n",
        cartBankLatch, atariCart.bankA0, mmuState.l1Blocks[l1BlockA0], mmuState.cartBanks[1], atariCart.image != NULL ? &atariCart.image[1].l1Block : 0);
    LOG("interruptTicks=%d,interruptRequested=%d,deferredInterrupt=%d\n", config.interruptTicks, interruptRequested, deferredInterrupt);
    LOG("STACK HIGH-WATER: minimum unused / configured stack (bytes)\n");
    auto printStackHighWater = [](const char *name, TaskHandle_t task, size_t stackSizeBytes) {
        if (task == 0) {
            LOG("STACK %-16s not running\n", name);
            return;
        }
        UBaseType_t freeBytes = uxTaskGetStackHighWaterMark(task) * sizeof(StackType_t);
        LOG("STACK %-16s %u/%u bytes free\n", name, (unsigned)freeBytes,
            (unsigned)stackSizeBytes);
    };
    auto printNamedTaskStackHighWater = [&printStackHighWater](const char *name, size_t stackSizeBytes) {
        printStackHighWater(name, xTaskGetHandle(name), stackSizeBytes);
    };
    // core0Loop() runs on the main task (setup() calls threadFunc() directly;
    // its own task is gone), so one stack: ESP_TASK_MAIN_STACK.
    printStackHighWater("main (core0Loop)", xTaskGetCurrentTaskHandle(), ESP_TASK_MAIN_STACK);
    printNamedTaskStackHighWater("sys_evt", ESP_TASKD_EVENT_STACK);
#if CONFIG_COMPILER_OPTIMIZATION_NONE
    constexpr size_t ipcStackSizeBytes = CONFIG_ESP_IPC_TASK_STACK_SIZE + 0x100;
#else
    constexpr size_t ipcStackSizeBytes = CONFIG_ESP_IPC_TASK_STACK_SIZE;
#endif
    printNamedTaskStackHighWater("ipc0", ipcStackSizeBytes);
    printNamedTaskStackHighWater("ipc1", ipcStackSizeBytes);
    printNamedTaskStackHighWater("esp_timer", ESP_TASK_TIMER_STACK);
    printNamedTaskStackHighWater(CONFIG_FREERTOS_TIMER_SERVICE_TASK_NAME,
        CONFIG_FREERTOS_TIMER_TASK_STACK_DEPTH);
    printNamedTaskStackHighWater("tcpip_thread", ESP_TASK_TCPIP_STACK);
    printNamedTaskStackHighWater(CONFIG_ESP32_PTHREAD_TASK_NAME_DEFAULT,
        CONFIG_PTHREAD_TASK_STACK_SIZE_DEFAULT);
    sidecarSampling(SidecarSampleAction::Stop, 0);   // the run is over: the Sidecar reports the last period
    a8logReport();
    // A failure exit (its reason starts with a negative number: "-2 IO
    // timeout", "-3 stackprog timeout" ...): panic after the report, so the
    // run leaves a core dump of the state it failed in (atariRam, the maps,
    // the bmon rings). DONE still comes first, unchanged, for the tools that
    // read it; the capture scripts read on after a negative DONE (boot.sh:
    // to the panic's "Rebooting", for crash_bundle.sh; -sc: to the
    // Sidecar's fetch of the core). The pause lets the capture reopen the
    // port. Test: -DTEST_FAIL_EXIT=<n>.
    // -DEXIT_COREDUMP=0 (2026-12-11): no panic and no core, main idles after
    // DONE: the boot scripts see "EXIT_COREDUMP: off" and don't wait for a
    // core fetch, so a test that fails every run on purpose (the A15 flip
    // tests) runs faster and fills nothing with cores.
#ifndef EXIT_COREDUMP
#define EXIT_COREDUMP 1
#endif
    const bool failExit = exitReason.size() > 1 && exitReason[0] == '-'
                          && isdigit((unsigned char)exitReason[1]) && EXIT_COREDUMP;
#ifndef CSIM
    if (failExit)
        LOG("EXIT_COREDUMP: a failure exit; panicking after DONE, for a core dump\n");
    else if (!EXIT_COREDUMP && exitReason.size() > 1 && exitReason[0] == '-')
        LOG("EXIT_COREDUMP: off (-DEXIT_COREDUMP=0): a failure exit, no core dump\n");
#endif
    LOG("die temperature: %s C (main's, at the exit)\n", dieTempText().c);
    LOG("DONE %-10.2f %s\n", millis() / 1000.0 + resetSecBefore, exitReason.c_str());
    a8logFlush();
    delay(100);
#ifndef CSIM
    if (failExit) {
        delay(1000);
        esp_system_abort(exitReason.c_str());
    }
#else
    (void)failExit;
#endif
    
    //ESP.restart();
#ifndef CSIM
    LOG("CORE0 idle\n");
    while(1) { 
        //printf("CORE0 idle\n");
        delay(10); 
        yield();
    }
#endif
}

// Core 1's stack, static so it sits at a fixed place in internal SRAM
// (.bss) rather than wherever the heap puts it, possibly beside data core 0
// hammers. app_cpu_init() loads app_cpu_stack_ptr into a1 as the initial
// stack pointer: Xtensa stacks grow down, so that is the array's top.
alignas(16) uint8_t app_cpu_stack[4096];
void *app_cpu_stack_ptr = app_cpu_stack + sizeof(app_cpu_stack);
static void IFLASH_ATTR app_cpu_main();
static void IFLASH_ATTR app_cpu_init()
{
    // Reset the reg window. This will shift the A* registers around,
    // so we must do this in a separate ASM block.
    // Otherwise the addresses for the stack pointer and main function will be invalid.
    ASM(                                \
        "movi a0, 0\n"                            \
        "wsr  a0, WindowStart\n"                \
        "movi a0, 0\n"                            \
        "wsr  a0, WindowBase\n"                    \
        );
    // init the stack pointer and jump to main function
    ASM("l32i a1, %0, 0\n"::"r"(&app_cpu_stack_ptr));
    ASM("callx4   %0\n"::"r"(app_cpu_main));
    REG_CLR_BIT(SYSTEM_CORE_1_CONTROL_0_REG, SYSTEM_CONTROL_CORE_1_CLKGATE_EN);
}

// Keep the heap out of the DRAM the ROM uses when startCpu1() boots core 1.
// In single-core builds IDF recycles the ROM's reserved DRAM into the heap
// ("recycled by heap allocator in app_main task", heap/port/esp32s3/
// memory_layout.c), assuming the ROM is done with it. But startCpu1() resets
// core 1 through the ROM, which then runs on its APP CPU stack (.stack_app)
// and re-initializes its own data (.bss_ets ... .bss_xtos), writing over any
// heap objects placed there. Seen as a FreeRTOS assert in
// xTaskRemoveFromEventList: the partition-list mutex sat at 0x3fcee360, and
// its xTasksWaitingToSend header, at the ROM's _Pri_4/_Pri_5_HandlerAddress
// (0x3fcee370), held their ROM defaults _Level4FromVector/_Level5FromVector.
// Layout from the ROM ELF (esp32s3_rev0_rom.elf): .stack_app starts at
// 0x3fceb710; .bss_xtos ends at 0x3fceee34, where IDF's own reservation for
// the ROM's USB/UART data begins.
//
// Most of the span is needed only while the ROM boots core 1: once core 1 is
// in app_cpu_main() it runs our code on our own stack with interrupts masked.
// So setup() reclaims the span after that (reclaimRomAppCpuBootDram()), all
// but .data_xtos: core 1 keeps the ROM's vectors, which dispatch a core 1
// exception through the tables there (xtos_exc_handler_table and friends;
// the ROM's core 1 boot also writes _Pri_4/_Pri_5_HandlerAddress there).
// startCpu1() runs once per boot, and a panic stops core 1 rather than
// restarting it, so the ROM never boots core 1 again over the heap.
//
// This rests on measurements of the current ROM and IDF (docs/DESIGN_NOTES.md, "ROM
// core 1 boot DRAM", has them and how to repeat them), so the reclaim checks
// them on every boot: the parts are filled with a pattern before startCpu1()
// and are reclaimed only if the pattern survives core 1's boot.
#if !defined(CSIM) && CONFIG_ESP_SYSTEM_SINGLE_CORE_MODE
#define ROM_APP_CPU_BOOT_START 0x3fceb710
#define ROM_APP_CPU_BOOT_END 0x3fceee34
#define ROM_XTOS_DATA_START 0x3fcedf60   // .data_xtos: exception/interrupt tables
#define ROM_XTOS_DATA_END 0x3fcee378
SOC_RESERVE_MEMORY_REGION(ROM_APP_CPU_BOOT_START, ROM_APP_CPU_BOOT_END, rom_app_cpu_boot);
#endif

// Set by core 1 once it is out of the ROM and running app_cpu_main().
DRAM_ATTR volatile bool appCpuRunning = false;

#if !defined(CSIM) && CONFIG_ESP_SYSTEM_SINGLE_CORE_MODE
// The span minus .data_xtos: the part the heap gets back.
static const struct { uintptr_t start, end; } kRomReclaimParts[] = {
    {ROM_APP_CPU_BOOT_START, ROM_XTOS_DATA_START},
    {ROM_XTOS_DATA_END, ROM_APP_CPU_BOOT_END},
};
static constexpr uint8_t kRomReclaimPattern = 0xa5;

// Fill the parts to reclaim, reserved and unused until then, so a later
// check shows whether anything wrote them.
static void romReclaimFill(uint8_t pattern) {
    for (const auto &part : kRomReclaimParts) {
        memset((void *)part.start, pattern, part.end - part.start);
    }
}

// Count the bytes of [start, end) that differ from expected[] (or, without
// it, from pattern), printing each changed stretch (changes up to 16 bytes
// apart merged).
static size_t romSpanChanges(const char *when, uintptr_t start, uintptr_t end, uint8_t pattern,
                             const uint8_t *expected = nullptr) {
    const uint8_t *span = (const uint8_t *)start;
    const size_t length = end - start;
    auto same = [&](size_t i) { return span[i] == (expected ? expected[i] : pattern); };
    size_t changed = 0;
    for (size_t i = 0; i < length;) {
        if (same(i)) { ++i; continue; }
        size_t last = i + 1, gap = 0;
        for (size_t j = i; j < length && gap < 16; ++j) {
            if (!same(j)) { last = j + 1; gap = 0; } else { ++gap; }
        }
        size_t count = 0;
        for (size_t j = i; j < last; ++j) count += !same(j);
        LOG("  %s: %08x..%08x changed (%u of %u bytes)\n", when, (unsigned)(start + i),
               (unsigned)(start + last), (unsigned)count, (unsigned)(last - i));
        changed += count;
        i = last;
    }
    return changed;
}

static size_t romReclaimChanges(const char *when, uint8_t pattern) {
    size_t changed = 0;
    for (const auto &part : kRomReclaimParts) {
        changed += romSpanChanges(when, part.start, part.end, pattern);
    }
    return changed;
}

// Give the span, minus .data_xtos, to the heap once core 1 is out of the
// ROM, and only if the ROM's core 1 boot left those parts untouched
// (romReclaimFill(kRomReclaimPattern) ran before startCpu1()). A ROM or IDF
// change that starts using them shows up here as a refusal, not as heap
// corruption. Returns the bytes added.
static size_t reclaimRomAppCpuBootDram() {
    const uint32_t start = XTHAL_GET_CCOUNT();
    while (!appCpuRunning) {
        if (XTHAL_GET_CCOUNT() - start > 240u * 1000u * 1000u) {
            LOG("ROM DRAM reclaim: core 1 not up after 1 s; keeping the span reserved\n");
            return 0;
        }
    }
    const size_t changed = romReclaimChanges("ROM core 1 boot", kRomReclaimPattern);
    if (changed) {
        LOG("ROM DRAM reclaim: the ROM's core 1 boot wrote %u bytes outside .data_xtos; "
               "keeping the span reserved (see AGENTS.md)\n", (unsigned)changed);
        return 0;
    }
    size_t added = 0;
    for (const auto &part : kRomReclaimParts) {
        if (heap_caps_add_region(part.start, part.end) == ESP_OK) {
            added += part.end - part.start;
        } else {
            LOG("ROM DRAM reclaim: heap_caps_add_region(%08x, %08x) failed\n",
                   (unsigned)part.start, (unsigned)part.end);
        }
    }
    return added;
}

#ifdef ROM_BOOT_PROBE
// Re-verification (docs/DESIGN_NOTES.md, "ROM core 1 boot DRAM"): idf.py -DROM_BOOT_PROBE=N
//   1: report what the ROM's core 1 boot writes in .data_xtos and whether
//      anything writes the reclaimed parts in the 3 s after; then allocate
//      from the reclaimed heap and check every heap;
//   2: 1, then abort() once, to check the panic reboot and core dump;
//   3: 1, then a core 1 fault 5 s after core 1 starts (core 0 should panic);
//   4: 3 without the reclaim (the control).
static uint8_t romXtosBefore[ROM_XTOS_DATA_END - ROM_XTOS_DATA_START];

// Allocate 8 KB, which the heap's good-fit search serves from the larger
// reclaimed part while that is the smallest free block that fits; report
// whether it landed there, write it, free it, and check every heap.
static void romBootProbeExercise() {
    const size_t size = 8 * 1024;
    uint8_t *block = (uint8_t *)heap_caps_malloc(size, MALLOC_CAP_INTERNAL);
    bool inPart = false;
    for (const auto &part : kRomReclaimParts) {
        inPart |= (uintptr_t)block >= part.start && (uintptr_t)block + size <= part.end;
    }
    if (block) memset(block, 0x3c, size);
    LOG("ROM_BOOT_PROBE exercise: %u-byte block at %p (%s the reclaimed parts)\n",
           (unsigned)size, block, inPart ? "in" : "NOT in");
    heap_caps_free(block);
    LOG("ROM_BOOT_PROBE heap integrity: %s\n",
           heap_caps_check_integrity_all(true) ? "ok" : "CORRUPT");
}
#endif
#endif

// Panic hook (linked with -Wl,--wrap=esp_panic_handler, main/CMakeLists.txt).
// This is a single-core FreeRTOS build, so IDF's panic path knows nothing of
// the bare-metal loop startCpu1() runs on core 1, and leaves it running:
//   - while the core dump is written to flash with the cache off, where its
//     PSRAM accesses would fault;
//   - through the panic reboot (a CPU-only reset), into the next boot, where
//     it faults on mmuState cleared by .bss init before setup() rebuilds it.
// So stop core 1 first: stall it, then hold it in reset with its clock off
// (startCpu1() then sees it stopped and restarts it normally).
//
// Also give the core dump time to finish. IDF arms the RTC watchdog for 10 s
// for the whole panic handler (port/panic_handler.c) and the core dump code
// does not feed it; erasing and writing a DRAM+PSRAM-heap dump (~2.5 MB) takes
// longer, so the reset cut the dump short (an "ffff" checksum at the next
// boot). Re-arm it for kPanicWdtMs, still a backstop against a hung handler.
#ifndef CSIM
extern "C" void esp_panic_handler_enable_rtc_wdt(uint32_t timeout_ms);
static constexpr uint32_t kPanicWdtMs = 120 * 1000;
extern "C" void __real_esp_panic_handler(void *info);
extern "C" IRAM_ATTR void __wrap_esp_panic_handler(void *info) {
    if (esp_cpu_get_core_id() == 0) {
        REG_SET_BIT(SYSTEM_CORE_1_CONTROL_0_REG, SYSTEM_CONTROL_CORE_1_RUNSTALL);
        REG_SET_BIT(SYSTEM_CORE_1_CONTROL_0_REG, SYSTEM_CONTROL_CORE_1_RESETING);
        REG_CLR_BIT(SYSTEM_CORE_1_CONTROL_0_REG, SYSTEM_CONTROL_CORE_1_CLKGATE_EN);
        // HOT_CACHE_TRAP: the caches back on (if suspended), so the panic
        // handler's flash code and the core dump can run. Without this a
        // panic with them suspended wrote no core: the dump faulted again
        // and the chip reset (67b3744's cold suspend, a reboot loop on .3/.6).
        hotCacheResume();
    }
#if CONFIG_ESP_COREDUMP_ENABLE
    esp_panic_handler_enable_rtc_wdt(kPanicWdtMs);
#endif
    __real_esp_panic_handler(info);
}
#endif

#ifndef CSIM
// Core 1's exceptions: every cause's C handler in the ROM's xtos table
// (xtos_c_handler_table, in the .data_xtos span setup() keeps reserved: see
// docs/DESIGN_NOTES.md, "ROM core 1 boot DRAM"), set by core 1 itself before its bus
// loop. Core 0 runs on IDF's own vectors, so this table is core 1's alone.
// Records the fault for core 0's watchdog and parks core 1 here, in IRAM.
static IRAM_ATTR void core1ExceptionHandler(void *)
{
    uint32_t epc1, cause, vaddr;
    asm volatile("rsr.epc1 %0" : "=r"(epc1));
    asm volatile("rsr.exccause %0" : "=r"(cause));
    asm volatile("rsr.excvaddr %0" : "=r"(vaddr));
    core1Fault.pc = epc1;
    core1Fault.exccause = cause;
    core1Fault.excvaddr = vaddr;
    core1Fault.valid = 1;
    for (;;) {}
}

static const char *exceptionName(uint32_t cause)
{
    switch (cause) {
    case 0: return "IllegalInstruction";
    case 2: return "InstructionFetchError";
    case 3: return "LoadStoreError";
    case 6: return "IntegerDivideByZero";
    case 9: return "LoadStoreAlignment";
    case 20: return "InstFetchProhibited";
    case 28: return "LoadProhibited";
    case 29: return "StoreProhibited";
    default: return "exception";
    }
}

// Core 1 stopped serving the bus (core 0's watchdog, core1Fault above).
static IFLASH_ATTR __attribute__((noinline, cold)) void core1Stalled()
{
    // Is the bus clock running? Core 1 isn't on the bus, so a GPIO read
    // from core 0 can't disturb it. ~8000 reads: over 100 us, many phi2
    // edges at a 6502's 1.78 MHz or the fake clock's 1.4 MHz.
    uint32_t last = REG_READ(bus.clock.regRd) & bus.clock.mask, edges = 0;
    for (int i = 0; i < 8000; ++i) {
        const uint32_t v = REG_READ(bus.clock.regRd) & bus.clock.mask;
        edges += v != last;
        last = v;
    }
    // LOG() (printf, newlib's locks) aborts with interrupts masked, as core
    // 0's loop runs: unmask them around it. Harmless here: there's no bus
    // traffic for core 0's interrupts to disturb.
    if (edges < 8) {
        if (!core1ClockStoppedLogged) {
            portENABLE_INTERRUPTS();
            LOG("core 1 watchdog: no bus cycles for %d s, and phi2 is stopped (the Atari off?): "
                "not a core 1 failure\n", core1QuietSec);
            portDISABLE_INTERRUPTS();
        }
        core1ClockStoppedLogged = true;
        core1QuietSec = 0;
        return;
    }
    // A failure exit (negative: EXIT_COREDUMP, a core dump after the report).
    if (core1Fault.valid) {
        core0_exit(1, "-10 CORE1_FAULT: core 1 %s (EXCCAUSE %u) at PC 0x%08x, EXCVADDR 0x%08x; "
                   "no bus cycles for %d s with phi2 running", exceptionName(core1Fault.exccause),
                   (unsigned)core1Fault.exccause, (unsigned)core1Fault.pc, (unsigned)core1Fault.excvaddr,
                   core1QuietSec);
        return;
    }
    // A hang: where core 1 is, from the assist-debug unit's PC record
    // (turned on only now, so it can't touch core 1's timing).
    REG_SET_BIT(SYSTEM_CPU_PERI_CLK_EN_REG, SYSTEM_CLK_EN_ASSIST_DEBUG);
    REG_CLR_BIT(SYSTEM_CPU_PERI_RST_EN_REG, SYSTEM_RST_EN_ASSIST_DEBUG);
    REG_WRITE(ASSIST_DEBUG_CORE_1_RCD_PDEBUGENABLE_REG, 1);
    REG_WRITE(ASSIST_DEBUG_CORE_1_RCD_RECORDING_REG, 1);
    uint32_t pcs[4];
    for (auto &pc : pcs) {
        const uint32_t t0 = XTHAL_GET_CCOUNT();
        while (XTHAL_GET_CCOUNT() - t0 < 240 * 1000) {}   // 1 ms
        pc = REG_READ(ASSIST_DEBUG_CORE_1_RCD_PDEBUGPC_REG);
    }
    core0_exit(1, "-10 CORE1_HANG: no bus cycles for %d s with phi2 running, no fault recorded; "
               "core 1 PC 0x%08x 0x%08x 0x%08x 0x%08x (stalled: %s)", core1QuietSec, (unsigned)pcs[0],
               (unsigned)pcs[1], (unsigned)pcs[2], (unsigned)pcs[3],
               REG_GET_BIT(SYSTEM_CORE_1_CONTROL_0_REG, SYSTEM_CONTROL_CORE_1_RUNSTALL) ? "yes" : "no");
}
#endif

void IFLASH_ATTR startCpu1() {  
    if (REG_GET_BIT(SYSTEM_CORE_1_CONTROL_0_REG, SYSTEM_CONTROL_CORE_1_CLKGATE_EN)) {
        LOG("APP CPU is already running!\n");
        return;
    }

    DPORT_REG_WRITE(SYSTEM_CORE_1_CONTROL_1_REG, 0);
    DPORT_REG_WRITE(SYSTEM_CORE_1_CONTROL_0_REG, 0);
    DPORT_REG_SET_BIT(SYSTEM_CORE_1_CONTROL_0_REG, SYSTEM_CONTROL_CORE_1_RESETING);
    DPORT_REG_CLR_BIT(SYSTEM_CORE_1_CONTROL_0_REG, SYSTEM_CONTROL_CORE_1_RESETING);

    ets_set_appcpu_boot_addr((uint64_t)&app_cpu_init);
    DPORT_REG_SET_BIT(SYSTEM_CORE_1_CONTROL_0_REG, SYSTEM_CONTROL_CORE_1_CLKGATE_EN);
}


#include <fcntl.h>
#include "esp_err.h"
#include "esp_log.h"


// SystemControl, the Sidecar's bus sampler: a period of category, or stop.
// Main starts category 0 when core 1 takes the bus and stops it before its
// exit report (the last period is printed then). Hot-safe.
IRAM_ATTR void sidecarSampling(SidecarSampleAction action, uint8_t category)
{
#if A8BB_SIDECAR
    Sidecar &sidecar = sidecarHost.sidecar();
    if (sidecar.present() && !sidecar.loopback())
        sidecar.systemControl(0, 0, action, category, 200000);
#else
    (void)action;
    (void)category;
#endif
}

// SystemControl, the Sidecar's system flags (SidecarSystemFlag): set, then
// clear, these bits; the others unchanged. Hot-safe.
IRAM_ATTR void sidecarSystemFlags(uint32_t set, uint32_t clear)
{
#if A8BB_SIDECAR
    Sidecar &sidecar = sidecarHost.sidecar();
    if (sidecar.present() && !sidecar.loopback())
        sidecar.systemControl(set, clear, SidecarSampleAction::None, 0, 200000);
#else
    (void)set;
    (void)clear;
#endif
}

// The boot profile's cartridge (also a cartridge change): a local VFS path,
// or "sidecar!<path>", fetched from the Sidecar's storage over the link
// (its path resolved as for "sidecar!" diskSpecs, e.g.
// "sidecar!/sd/SDX451_atarimax128.car.gz"). Cold: setup(), or with the bus
// detached.
void openCartImage(const std::string &spec)
{
    static constexpr std::string_view kSidecarPrefix = "sidecar!";
#if A8BB_SIDECAR
    // A bare name ("SDX450_maxflash1.car.gz"): the Sidecar's SD card, then
    // its spiffs (its file server resolves it so), else main's own.
    if (Sio::isBareName(spec)) {
        uint8_t *data = nullptr;
        size_t size = 0;
        if (sidecarHost.fetchFile(spec, 1024 * 1024, &data, &size)) {
            LOG("cartImage '%s': from the Sidecar\n", spec.c_str());
            atariCart.openImage(spec.c_str(), data, size);
            heap_caps_free(data);
            return;
        }
        LOG("cartImage '%s': not on the Sidecar; main's own\n", spec.c_str());
    }
#endif
    if (spec.starts_with(kSidecarPrefix)) {
        const std::string path = spec.substr(kSidecarPrefix.size());
#if A8BB_SIDECAR
        uint8_t *data = nullptr;
        size_t size = 0;
        if (sidecarHost.fetchFile(path, 1024 * 1024, &data, &size)) {
            atariCart.openImage(path.c_str(), data, size);
            heap_caps_free(data);
            return;
        }
        LOG("cartImage '%s': not fetched from the Sidecar; no cartridge\n", spec.c_str());
#else
        LOG("cartImage '%s': no Sidecar in this build; no cartridge\n", spec.c_str());
#endif
        atariCart.close();
        return;
    }
    atariCart.open(sio.resolve(spec).c_str());
}

#if !A8BB_SIDECAR && !defined(GPIO19_IN_USE) && !defined(CSIM)
// Wait, at most 2 s, until a host is reading the USB console.
// IDF's USB-Serial-JTAG console drops all output (write() fails) while it
// thinks no host is attached, and it decides that in a FreeRTOS tick hook
// (no USB SOF for 4 ms). After boot.sh's flash, the chip's reset re-
// enumerates the USB, so the flag goes false at boot. If the host isn't
// back before BOOT COMPLETE, where core 0 masks interrupts for the run, no
// tick ever sets it true again: the whole run is silent (BOOT COMPLETE
// included, so boot.sh never powers on the Atari) until the exit report
// re-enables interrupts. A reader matters too: lines written before
// boot.sh's cat opens the port are dropped. So: wait for SOFs, then for the
// host to take a packet (fsync() returns 0).
// Also at the exit report: interrupts masked for the whole run leave the
// console dropping output once they're back, until a tick sees the host.
static void waitForUsbConsoleHost(const char *when, uint32_t timeoutMs)
{
    const uint32_t start = millis();
    while (millis() - start < timeoutMs) {
        if (usb_serial_jtag_is_connected()) {
            printf("\n");
            fflush(stdout);
            clearerr(stdout);
            if (fsync(fileno(stdout)) == 0) {
                LOG("USB console (%s): host reading after %u ms\n", when, (unsigned)(millis() - start));
                return;
            }
        }
        delay(10);
    }
    clearerr(stdout);
    LOG("USB console (%s): no host reading after %u ms; going on\n", when, (unsigned)timeoutMs);
}
#endif

// What the second-stage bootloader's hook found GPIO43/44 (D5/D6, the
// pads' reset function U0TXD/U0RXD) set to before it made them plain
// inputs (bootloader_components/a8bb_boot_pins/hooks.c, which documents
// the word): taken at setup()'s start, reported once main's output reaches
// the Sidecar.
#ifndef CSIM
#include "soc/rtc_cntl_reg.h"
#endif
static uint32_t bootPinsWord = 0;
static uint32_t padHoldRtc = 0, padHoldDig = 0;   // the pad hold bits setup() found (RESTART_PAD_HOLD)
static void bootPinsTake() {
#ifndef CSIM
    bootPinsWord = REG_READ(RTC_CNTL_STORE0_REG);
    REG_WRITE(RTC_CNTL_STORE0_REG, 0);
#endif
}
static void bootPinsReport() {
#ifndef CSIM
    LOG("pad hold at setup()'s start: RTC pads %08" PRIx32 ", digital pads %08" PRIx32 "%s\n", padHoldRtc, padHoldDig,
        padHoldRtc | padHoldDig ? " (held through the reset, released by setup())"
                                : " (none: no hold, or the bootloader released it)");
    if ((bootPinsWord >> 16) != 0xa8b0) {
        LOG("boot pins: no report from the bootloader (an older bootloader: OTA and boot.sh -sc don't flash main's)\n");
        return;
    }
    char text[2][64];
    for (int p = 0; p < 2; p++) {
        const uint32_t s = (bootPinsWord >> (4 * p)) & 0xf;
        snprintf(text[p], sizeof(text[p]), "%s, %s%s%s", (s & 1) ? "OUTPUT" : "input",
                 (s & 2) ? (p ? "U0RXD" : "U0TXD") : "GPIO", (s & 4) ? ", pull-up" : "", (s & 8) ? ", pull-down" : "");
    }
    LOG("boot pins: at the bootloader's start GPIO43 (D5) %s; GPIO44 (D6) %s; both made plain inputs\n", text[0], text[1]);
    {
        const uint32_t s = (bootPinsWord >> 8) & 0xf;
        LOG("boot pins: GPIO48 (R1 to RESET on espBusBang boards) %s, %s%s%s, %s at the bootloader's start; "
            "the bus then: phi2 %s, the park loop %s, writes or GPIO48 low %s\n",
            (s & 1) ? "OUTPUT" : "input", (s & 2) ? "not GPIO" : "GPIO", (s & 4) ? ", pull-up" : "",
            (s & 8) ? ", pull-down" : "", (bootPinsWord >> 12) & 1 ? "high" : "LOW",
            (bootPinsWord >> 13) & 1 ? "ran" : "stopped", (bootPinsWord >> 14) & 1 ? "seen" : "not seen",
            (bootPinsWord >> 15) & 1 ? "seen" : "none");
    }
    for (int p = 0; p < 2; p++)
        if ((bootPinsWord >> (4 * p)) & 1)
            LOG("BOOT_PIN_WARNING: GPIO%d (Atari D%d) was an output when the bootloader started: the chip drove the "
                "Atari's data bus through its ROM boot\n", 43 + p, 5 + p);
#endif
}

// The bus pins main drives must never be driven while setup() runs under
// a running Atari (a reboot of main mid-run, the sled): each open-drain
// line gets its level released (1) before pinMode() enables its pad, so
// it can't pull low for even a moment, then its enable off and its level
// 0, ready for core 1 (which drives it with the enable bit, as for halt_
// and irq_). On the pool (2026-11-26) a parked 6502 lived through main's
// reset and died ~150 ms into its boot.
#ifndef CSIM
// Core 1's dedicated output channel n's GPIO matrix signal. Not
// CORE1_GPIO_OUT0_IDX + n: the S3's are 129-131 for channels 0-2, then
// 252-255, then 54 (soc/gpio_sig_map.h). HALT_DEDIC's first boot routed
// halt_ to 129 + 3 = 132, another peripheral's signal, which held RDY low
// from power-on (.1, 2026-12-11).
static constexpr int core1DedicOutSignal(int ch) {
    constexpr int sig[8] = {CORE1_GPIO_OUT0_IDX, CORE1_GPIO_OUT1_IDX, CORE1_GPIO_OUT2_IDX, CORE1_GPIO_OUT3_IDX,
                            CORE1_GPIO_OUT4_IDX, CORE1_GPIO_OUT5_IDX, CORE1_GPIO_OUT6_IDX, CORE1_GPIO_OUT7_IDX};
    return sig[ch];
}
static_assert(core1DedicOutSignal(1) == CORE1_GPIO_OUT1_IDX && core1DedicOutSignal(2) == CORE1_GPIO_OUT2_IDX &&
              core1DedicOutSignal(3) == CORE1_GPIO_OUT3_IDX, "dedicated channel signals");
#endif
#ifndef CSIM
// pinDefs.h's routing invariant: only extSel_, mpd_, halt_ (HALT_DEDIC) and
// the profile pin (PIN mode) reach core 1's dedicated channels, since the
// ctrl words and pinReleaseMask also write channels 4-7 (irq_, D0, D1) every
// cycle. Before core 1 starts; a violation is fatal (abort()). Signal 54 is
// channel 7's and only core 1's (soc/gpio_sig_map.h).
static void checkCore1ChannelRoutes() {
    int bad = 0;
    for (int g = 0; g < GPIO_PIN_COUNT; g++) {
        if (!GPIO_IS_VALID_OUTPUT_GPIO(g)) continue;
        const uint32_t sig = REG_READ(GPIO_FUNC0_OUT_SEL_CFG_REG + 4 * g) & GPIO_FUNC0_OUT_SEL_V;
        for (int ch = 0; ch < 8; ch++) {
            if (sig != (uint32_t)core1DedicOutSignal(ch)) continue;
            const bool ok = (ch == bus.ctrlExtSel.shift && g == bus.extSel.pin)
                         || (ch == bus.ctrlMpd.shift && g == bus.mpd.pin)
#if A8BB_HALT_DEDIC
                         || (ch == bus.halt_.shift && g == bus.halt_.pin)
#endif
#ifdef PROFILE_GPIO_PIN_OUTPUT
                         || (ch == 0 && g == profPin)
#endif
                ;
            if (!ok) {
                LOG("CHANNEL ROUTE ERROR: GPIO%d is routed to core 1's dedicated channel %d (signal %u)\n", g, ch,
                    (unsigned)sig);
                bad++;
            }
        }
    }
    if (bad) {
        LOG("CHANNEL ROUTE ERROR: %d pads on core 1's channels that the ctrl words and pinReleaseMask also write "
            "(pinDefs.h); stopping\n", bad);
        abort();
    }
}
#endif
static void pinOpenDrainIdle(int pin, uint32_t mask1) {
    digitalWrite(pin, 1);
    pinMode(pin, OUTPUT_OPEN_DRAIN);
    REG_WRITE(GPIO_ENABLE1_W1TC_REG, mask1);
    digitalWrite(pin, 0);
}

void memProbeReapply();   // pbi.cpp: a warm restart's AUTO memory

// The repeatable half of main's boot (docs/WARM_RESTART.md): everything a
// boot configuration sets, in one place and one order, with nothing else
// allocating between its steps. setup() calls it once, after the one-time
// init (pins, the link, spiffs...); a warm restart will
// call it again after bootAtariTeardown(). The configuration is chosen
// before it (chooseBootConfig()).
static void bootAtariSetup() {
    baseMemSz = config.baseMemSz; 
    ESP_ERROR_CHECK(baseMemSz > 0 && baseMemSz % 256 == 0 ? ESP_OK : ESP_ERR_INVALID_SIZE);
    if (setupAtariRam != nullptr) {
        // csim: atari800's 64K backs atariRam; the board serves its first
        // baseMemSz bytes, atari800's native RAM (its -ram) answers above.
        if (setupAtariRamSize < static_cast<size_t>(baseMemSz))
            abort();
        atariRam = setupAtariRam;
    } else {
        // AUTO memory: atariRam is only the first 2K, which stays; mmuInit()
        // maps the rest in pieces that autoMemConfig() can free.
        const int atariRamSz = config.autoMem ? 2 * 1024 : baseMemSz;
        atariRam = (uint8_t *)heap_caps_aligned_alloc(16,
                                                      atariRamSz,
                                                      MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
        assert(atariRam != NULL);
        bzero(atariRam, atariRamSz);
        // TODO: still paranoid about OS peeking under basic ROM and thinking there
        // is a cartridge there because of 0-intialized RAM
        // (By atariRam's size, not baseMemSz: under AUTO memory atariRam is
        // 2K, and this wrote $FF 48 KB past it into the heap on every
        // SDX_AUTO boot; a warm restart's populated heap crashed on it, .1
        // 2026-12-12, tlsf assert in the next free.)
        if (atariRamSz > 0xbffc) atariRam[0xbffc] = 0xff;

    }
    atariMem.dcb = (AtariDCB *)&atariRam[0x300];
    atariMem.ziocb = (AtariIOCB *)&atariRam[0x20];
    atariMem.iocb0 = (AtariIOCB *)&atariRam[0x320];
    if (!extMem.init(16, config.extMemSramBanks, config.extMemConf))
        LOG("Extended memory unavailable; continuing without it\n");
    openCartImage(config.cartImage);
    pbiROM[DISABLE_BASIC - PBIROM_BASE] = (atariCart.bankA0 >= 0 || config.enableBasic == false);
    clearInterrupt();   // the tables' irq_ bits, $D1FF's, PDIMSK in atariRam: after its allocation
    mmuInit();
#if defined(WARM_RESTART) && WARM_RESTART
    memProbeReapply();   // a warm restart's AUTO memory (pbi.cpp); nothing at the first boot
#endif
#ifdef FAKE_CLOCK
    setupFakeBusMmu();
#endif
#ifdef CSIM
    // Why isn't this sufficient
    mmuState.l1Blocks[l1BlockC0] = mmuState.osEnL1BlockMux[0]; // OS disabled
#endif
    if (mmuCheckBaseMemPages(atariRam, config.autoMem ? 2 * 1024 : config.baseMemSz)) {
        LOG("MMU ERROR: stale base-RAM pages (mmu.cpp); stopping\n");
        abort();
    }
    mountDiskSpecs(config.diskSpec);
    //if (sio.disk(2) == NULL)
    //    sio.mount(2, "smb://miner6.local/pub");
    //if (sio.disk(3) == NULL)
    //    sio.mount(3, "proc:");
    mmuDebugPrint();
    enableBus();
#if A8BB_SLED
    sledPrepare();
#endif
}

#if defined(WARM_RESTART) && WARM_RESTART
// bootAtariSetup()'s undo, in reverse, for a warm restart: what a boot
// configuration built goes back (docs/WARM_RESTART.md). The bus detached and
// core 1 stalled; cold.
static void bootAtariTeardown() {
    for (int d = 0; d < Sio::kDrives; d++) {
        sio.unmount(d);
#if A8BB_SIDECAR
        sidecarHost.mount(d + 1, "");   // the Sidecar's drive too, if it had one
#endif
    }
    atariCart.close();
    mmuFreeUnmapBaseRam(0x0000, 0xffff);   // mmuInit()'s base-RAM pieces (AUTO memory's too)
    extMem.release();
    if (setupAtariRam == nullptr && atariRam != nullptr)
        heap_caps_free(atariRam);
    atariRam = nullptr;
    mmuResetBusState();   // the PBI ROM, the shadows, the cartridge latch and its saved copy
}

// The warm restart (WARM_RESTART; docs/WARM_RESTART.md), from threadFunc():
// core0Loop() has returned for safeRebootParked(), the 6502 in the stack
// wait in its own RAM, the old map still in. Detach, stall core 1, fetch the
// configuration the Sidecar now has, tear down, set up (which ends on the
// transparent map with the new tables saved), release core 1 and return hot:
// core0Loop()'s sled then catches the 6502 as at a boot.
void core1StallCold(bool on);   // pbi.cpp
// Where the cartridge's and atariRam's allocations are, and (dump) the bytes
// around each one's start: TLSF's size word is the 4 bytes before it, so an
// overrun of the block before shows there.
static void warmCartDump(bool dump) {
    LOG("WARM_RESTART: atariRam %p; cart image %p (%d banks)", atariRam, atariCart.image, atariCart.bankCount);
    for (int i = 0; atariCart.image && i < atariCart.bankCount && i < 4; i++) LOG(", bank %d mem %p", i, atariCart.image[i].mem);
    LOG("\n");
    if (!dump) return;
    auto hex = [](const char *what, const uint8_t *p) {
        if (!p) return;
        LOG("WARM_RESTART: %s %p, from -48:", what, p);
        for (int i = -48; i < 16; i++) LOG("%s%02x", (i & 15) == 0 ? " | " : " ", p[i]);
        LOG("\n");
    };
    hex("atariRam", atariRam);
    hex("cart image", (const uint8_t *)atariCart.image);
    for (int i = 0; atariCart.image && i < atariCart.bankCount && i < 4; i++) hex("cart bank mem", atariCart.image[i].mem);
}
// The heap at every cold PBI call (handlePbiRequestCold()): the first
// corruption's time, the command, and the bytes around the cartridge's.
static int warmWatchOkSec = -1;
static bool warmWatchFired = false;
void warmHeapWatch(int cmd) {
    if (warmWatchFired) return;
    if (heap_caps_check_integrity_all(false)) {
        warmWatchOkSec = elapsedSec;
        return;
    }
    warmWatchFired = true;
    LOG("WARM_RESTART: heap CORRUPT at %d s (%d s into the boot), at a cold PBI call (cmd %d); last checked ok at %d s\n",
        elapsedSec, elapsedSec - bootStartSec, cmd, warmWatchOkSec);
    heap_caps_check_integrity_all(true);
    warmCartDump(true);
}
// The heaps checked at each step (cold): a corruption names its step.
static void warmHeapCheck(const char *when) {
    const bool ok = heap_caps_check_integrity_all(true);
    LOG("WARM_RESTART: heap integrity %s: %s\n", when, ok ? "ok" : "CORRUPT");
}
static void warmRestart() {
    warmRestartPending = 0;
    disableBus();
    busyWait6502Ticks(20);
    core1StallCold(true);
    enableCore0WDT();
    portENABLE_INTERRUPTS();
#if A8BB_SIDECAR && A8BB_LOG_VIA_SIDECAR
    // LOG()'s route to the Sidecar's console, as a boot opens it
    // (SidecarHost::begin()): it closes itself after three SerialOut frames
    // in a row go unanswered (a busy link: HELLO_CART's screen text on .1),
    // and only a boot opened it again, so every warm restart after went
    // to main's USB console alone (2026-12-12).
    a8logSidecarStart(!sidecarHost.sidecar().diagnostic() &&
                      (sidecarHost.sidecar().capabilities() & static_cast<uint8_t>(SidecarCapability::SerialOut)));
#endif
    warmHeapCheck("at the warm restart (the last boot's run)");
    const size_t freeBefore = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    chooseBootConfig();
    if (config.haltAvailable == false) {
        mmuState.pinReleaseMask |= bus.halt_.mask;
    } else {
        mmuState.pinReleaseMask &= bus.halt_.maskInverse;
    }
    bootAtariTeardown();
    warmHeapCheck("after the teardown");
    const size_t freeTorn = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    bootAtariSetup();
    warmHeapCheck("after the setup");
    warmCartDump(false);
    // What a warm restart can't change: core 1's loop variant, chosen from
    // the cartridge when core 1 started (a MegaCart128 selects banks by the
    // data byte). Into another variant, a reset of main: the 6502 is still in
    // the stack wait in its own page 1 (the bus detached), the Sidecar's
    // current names the new configuration, and the next boot's sled catches
    // it (BANKTEST/TBASIC -> STRESS_MC: a BRK storm, .1, 2026-12-12).
    if ((atariCart.header.type == AtariCart::MegaCart128) != core1DataBankSel) {
        LOG("WARM_RESTART: core 1's cartridge bank select changes (%s); main restarts instead\n",
            core1DataBankSel ? "data -> address" : "address -> data");
        a8logFlush();
        vTaskDelay(pdMS_TO_TICKS(200));   // the line out
        rebootRestart();
    }
#if A8BB_SIDECAR
    // The Sidecar's SetFlags retries (a timeout while main was busy) can
    // deliver this reboot's Reboot|Interrupt again after main took them: a
    // chip reset would lose the copy, a warm restart would restart twice (.1,
    // 2026-12-12). What's pending now belongs to the reboot just done.
    if (const uint32_t stale = sidecarHost.sidecar().takeMainFlags(
            static_cast<uint32_t>(SidecarMainFlag::Reboot) | static_cast<uint32_t>(SidecarMainFlag::Interrupt)))
        LOG("WARM_RESTART: discarded the Sidecar's flags %02x left from this reboot\n", (unsigned)stale);
#endif
    LOG("WARM_RESTART: internal heap free %u before, %u torn down, %u rebuilt (largest block %u)\n",
        (unsigned)freeBefore, (unsigned)freeTorn, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    // The run's clock keeps going (function statics remember times on it);
    // the boot keys and the like count from here.
    bootStartSec = elapsedSec;
    ioCountAtBoot = ioCount;
    // No interrupt from the last boot: core0Loop()'s last pass can raise one
    // with the device still selected (the cold handler's), which defers it,
    // and a deferred one fires at the new 6502's first moment with the
    // device deselected, mid-OS-init with PDIMSK cleared: an IRQ storm (csim,
    // BASIC -> HELLO_CART). bootAtariSetup()'s clearInterrupt() cleared the
    // line and interruptRequested.
    deferredInterrupt = 0;
    sysMonitorRequested = 0;
    lastIoSec = elapsedSec;
    secondsWithoutWD = 0;
    LOG("boot config: %s\n", bootConfigSummary.c_str());
    portDISABLE_INTERRUPTS();
    disableCore0WDT();
    core1StallCold(false);
    busyWait6502Ticks(5000);   // as the cold sections' re-attach
}
#endif

void setup() {
    if (setupComplete)
        return;
#ifndef CSIM
    // The hold bits as the boot found them (RESTART_PAD_HOLD: did the hold
    // survive the reset? A bootloader with the release clears them first).
    padHoldRtc = REG_READ(RTC_CNTL_PAD_HOLD_REG);
    padHoldDig = REG_READ(RTC_CNTL_DIG_PAD_HOLD_REG);
    busPadsHold(false);   // a RESTART_PAD_HOLD restart's hold, if a bootloader without the release left it
#endif
    bootPinsTake();
#if defined(BOOT_BUS_PROBE) && BOOT_BUS_PROBE && !defined(CSIM)
    BusProbe setupStartProbe;   // first thing: printed once LOG() works
    busProbeTake(setupStartProbe, "setup()'s start", 5);
    const bool restartProbe = busProbeRestart.magic == kBusProbeMagic;
    BusProbe restartProbeCopy = busProbeRestart;
    busProbeRestart.magic = 0;
#endif
#if defined(IRQ_JAM_TEST) && IRQ_JAM_TEST > 0
    // -DIRQ_JAM_TEST=<sec>: the IRQ jam from here, lifted <sec> seconds into
    // core0Loop() (a test of the jam itself).
    irqJam();
#endif
#if !A8BB_SIDECAR && !defined(GPIO19_IN_USE) && !defined(CSIM)
    waitForUsbConsoleHost("boot", 2000);   // then go on: boot.sh powers on blind after 10 s
#endif
#ifdef ATARI800_SIM
    setupAtariRam = MEMORY_mem;
    setupAtariRamSize = 65536;
    // atariRam itself is set by bootAtariSetup() (from setupAtariRam), as on
    // the hardware: a use before it is a null dereference here too (the
    // hardware's crash of 05728d31, clearInterrupt() ahead of the allocation,
    // passed in csim because this line used to set it here).
#endif
    for(auto i : gpios)
        if (!(irqJammed && i == bus.irq_.pin)) pinMode(i, INPUT);
#if defined(GPIO19_IN_USE) && !defined(CSIM)
    // refresh_ on GPIO19, main's USB D-: the USB-Serial-JTAG PHY owns the
    // pad (and the ROM turned it on), so turn the pad and its pull-ups off
    // and make it a plain input. From here main has no USB console; LOG()
    // goes through the Sidecar.
    CLEAR_PERI_REG_MASK(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_USB_PAD_ENABLE |
        USB_SERIAL_JTAG_DP_PULLUP | USB_SERIAL_JTAG_DM_PULLUP | USB_SERIAL_JTAG_PAD_PULL_OVERRIDE);
    pinMode(bus.refresh_.pin, INPUT_PULLUP);   // (the bench: nothing drives it)
#endif
#ifdef PROFILE_GPIO_SAMPLE
    profileGpioInitCore0();
#endif
    // No startup halt (since 2026-11-27 in every build; was SLED_TEST's): the pin set up (open drain, low) but not driven;
    // core 1's page bits still drive it for halting writes. On a 130XE the
    // ECI pin it's wired to is ANTIC's HALT output, and pulling it low
    // under a running machine (a reboot of main mid-run) crashed it (the
    // pool, 2026-11-26); the sled catches the 6502 without the halt.
    pinOpenDrainIdle(bus.halt_.pin, bus.halt_.mask);
#if defined(BOOT_BUS_PROBE) && BOOT_BUS_PROBE && !defined(CSIM)
    if (restartProbe) busProbeLog(restartProbeCopy);
    busProbeLog(setupStartProbe);
#endif

    BUS_PROBE("before the config");
    config.load();
    BUS_PROBE("after the config");
    if (config.startupDelayMs > 0) delay(config.startupDelayMs);


#if HAS_STATUS_LED
    led.init();
    led.write(20, 0, 0);
#endif
    //delay(500);
    //printf("setup()\n");
#if 0
    ledcAttachChannel(43, testFreq, 1, 0);
    ledcWrite(0, 1);

    while(1) { 
        pinMode(44, OUTPUT);
        pinMode(0, INPUT);
        digitalWrite(44, 1);
        ledcWrite(0, 0);
        delay(500);
        digitalWrite(44, 0);
        ledcWrite(0, 1);
        delay(500);
        LOG("OK %d %d\n", digitalRead(44), digitalRead(0));
    }
#endif
    if (0) { 
        for(auto p : gpios) pinMode(p, INPUT);

        while(1) { 
            for(auto p : gpios) {
                LOG("%02d:%d ", p, digitalRead(p));
            }
            LOG("\n");
            delay(50);
        }
    }

    //for(auto i : gpios) pinMode(i, INPUT);

#ifndef GPIO19_IN_USE   // (pinDefs.h: the install turns the USB pads back on)
    usb_serial_jtag_driver_config_t jtag_config = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    usb_serial_jtag_driver_install(&jtag_config);
#endif

    if (opt.testPins) { 
        for(auto p : gpios) pinMode(p, INPUT_PULLUP);
        while(1) { 
            for(auto p : gpios) {
                LOG("%02d:%d ", p, digitalRead(p));
            }
            LOG("\n");
            delay(200);
        }
    }
    

    esp_vfs_spiffs_conf_t conf = {
      .base_path = "/spiffs",
      .partition_label = NULL,
      .max_files = 5,
      .format_if_mount_failed = false
    };
    LOG("mounting spiffs...\n");
    esp_err_t ret = esp_vfs_spiffs_register(&conf);
    if (ret == ESP_FAIL) {
        // Not a SPIFFS (a new board's erased or never-written partition):
        // format it, so main always comes up, and the Sidecar (its link
        // begins just below) can fill it in diagnostic mode, or with the
        // console's "flash spiffs". Several seconds, first boot only.
        LOG("spiffs: no filesystem; formatting it\n");
        conf.format_if_mount_failed = true;
        const uint32_t t0 = millis();
        ret = esp_vfs_spiffs_register(&conf);
        LOG("spiffs: format %s in %u ms\n", ret == ESP_OK ? "done" : esp_err_to_name(ret),
            (unsigned)(millis() - t0));
    }
    while (ret != ESP_OK) {
        LOG("Could not mount or format spiffs! (%s)\n", esp_err_to_name(ret));
        delay(500);
    } 
    LOG("mounted\n");
#if A8BB_SIDECAR
    // The Sidecar link, early: the boot report, diagnostic mode (main's
    // files need the spiffs above, nothing below), and the Sidecar's
    // storage for what setup() loads next (a "sidecar!" cartridge).
    sidecarHost.begin();   // probes, sends the boot report, takes the Sidecar's reply
#ifndef CSIM
    if (sidecarHost.diagnostic())
        sidecarDiagnosticMode();   // never returns: the bus is never attached
#endif
#endif
#if defined(BOARD_SELFTEST) && BOARD_SELFTEST && !defined(CSIM)
    boardSelftestRun();   // never returns: the bus is never attached
#endif

    // This boot's configuration (its Atari half), now the link is up and
    // spiffs mounted: everything from here (memory, cartridge, drives) is
    // set by it.
    chooseBootConfig();
    // A cold boot in the middle of a run (the Sidecar reset main: a reboot
    // without RebootReady, or any reboot without WARM_RESTART): the run's
    // seconds so far, so RUN_SEC and DONE count the whole run. elapsedSec
    // and bootStartSec still start at 0: what counts from the boot (the
    // boot keys, the interrupts' start, the 15 s check) is unchanged. Only
    // here, at a cold boot: a warm restart keeps elapsedSec running.
    resetSecBefore = config.runSecBefore > 0 ? config.runSecBefore : 0;
    bootPinsReport();
#if defined(SLED_LOOP_RESTART) && SLED_LOOP_RESTART > 0
    {
        const bool followed = sledRestartRtc.mark == kSledRestartMark;
        sledRestart = followed ? sledRestartRtc : SledRestartRecord{kSledRestartMark, 0, 0, 0};
        sledRestartRtc.mark = 0;   // read once: another restart (an OTA, a panic) starts over
        LOG("SLED_LOOP: cycle %u of %d%s\n", (unsigned)sledRestart.cycles + 1, (int)SLED_LOOP_RESTART,
            followed ? ", after main's restart" : ": the first boot");
    }
#endif
#if defined(RESET_AFTER) && RESET_AFTER > 0
    {
        const bool followed = resetAfterRtc.mark == kResetAfterMark;
        resetAfterRtc.mark = 0;   // read once: a later restart (OTA, a panic) isn't the test's
        resetBoots = followed ? resetAfterRtc.boots : 0;
        resetSecBefore = followed ? int(resetAfterRtc.secBefore) : resetSecBefore;
        if (RESET_REPEAT) {
            resetAfterArmed = true;
            LOG("RESET_AFTER: soak boot %u (%u reboots so far, %d s run before this boot); reboots after %d s\n",
                (unsigned)resetBoots + 1, (unsigned)resetBoots, resetSecBefore, (int)RESET_AFTER);
        } else {
            resetAfterArmed = !followed;
            if (resetAfterArmed) LOG("RESET_AFTER: this boot reboots main after %d s\n", (int)RESET_AFTER);
            else LOG("RESET_AFTER: this boot followed the test's reboot: no reboot\n");
        }
    }
#endif
    // The sled catches a running 6502, so the Atari can be powered on before it,
    // at the first line main's output reaches the Sidecar's console (the
    // link is up): boot.sh powers it on at BOOT COMPLETE
    // (tools/power_on_when_up.sh), which otherwise comes after the sled has
    // waited for a 6502 still off and timed out.
    LOG("boot config: %s\n", bootConfigSummary.c_str());
#if defined(HALT_HOLD_US) && HALT_HOLD_US > 0 && defined(HALT_HOLD_DMA_OFF) && HALT_HOLD_DMA_OFF
    haltHoldDmaOff = HALT_HOLD_DMA_OFF == 2 ? (esp_random() & 1) : 1;
    LOG("HALT_HOLD: DMA_OFF %u this boot (knob %d)\n", (unsigned)haltHoldDmaOff, (int)HALT_HOLD_DMA_OFF);
#endif
#if EVICT_LIGHT
    evictLightOn = EVICT_LIGHT == 2 ? (esp_random() & 1) : 1;
    LOG("EVICT_LIGHT: %u this boot (knob %d)\n", (unsigned)evictLightOn, (int)EVICT_LIGHT);
#endif
#if defined(HALT_LIGHT) && HALT_LIGHT
    haltLightOn = HALT_LIGHT == 2 ? (esp_random() & 1) : 1;
    LOG("HALT_HOLD: LIGHT %u this boot (knob %d)\n", (unsigned)haltLightOn, (int)HALT_LIGHT);
#endif
#if defined(A15_PULLUP) && A15_PULLUP && !defined(CSIM)
    // -DA15_PULLUP=1|2 (2026-12-11): the A15 pad's internal pull-up (~45k to
    // 3.3 V) on, to see whether a held 6502's A15 decay (1->0 after ~1 ms,
    // the 800XLs .1/.8) is its driver going weak (a pull-up holds the line)
    // or its pull-down turning on (a pull-up only slows it). =2: on or off
    // at random each boot (logged), an interleaved A/B on one build.
    a15PullupOn = A15_PULLUP == 2 ? (esp_random() & 1) : 1;
    if (a15PullupOn) gpio_pullup_en(static_cast<gpio_num_t>(addrBitPin(15)));
    LOG("A15_PULLUP %u this boot (knob %d)\n", (unsigned)a15PullupOn, (int)A15_PULLUP);
#endif
    LOG("BOOT COMPLETE\n");
    sidecarSystemFlags(static_cast<uint32_t>(SidecarSystemFlag::BootComplete), 0);
    if (config.haltAvailable == false) {
        mmuState.pinReleaseMask |= bus.halt_.mask;
    } else { 
        mmuState.pinReleaseMask &= bus.halt_.maskInverse;
    }

    size_t total = 0, used = 0;
    ret = esp_spiffs_info(conf.partition_label, &total, &used);
    if (ret != ESP_OK) {
        LOG("Failed to get SPIFFS partition information (%s)\n", esp_err_to_name(ret));
    } else {
        LOG("Partition size: total: %zu, used: %zu\n", total, used);
    }

    psram = (uint32_t *) heap_caps_aligned_alloc(64, psram_sz,  MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    psram_end = psram + (psram_sz / sizeof(psram[0]));
    if (psram != NULL)
        bzero(psram, psram_sz);


    LOG("cartImage='%s'\n", config.cartImage.c_str());
    sio.setNetworkUp(wifiRun);
    sio.setProcFsNodes(&procFsNodes);
    // The drives are mounted below, after sidecarHost.begin().

#if 0 //ndef BOOT_SDX
    // 169572 before sdkconf changes
    // 174595 after malloc and malloc 0 changes
    // 91719 with wiFi 
    // 92207 after lwip and wifi changes

    connectWifi(); // 82876 bytes 
#endif

    while(0) { 
        yield();
        delay(500);
        LOG("OK\n");
    }
    //for(auto i : gpios) pinMode(i, INPUT);
    while(opt.watchPins) { 
            delay(100);
            LOG("PU   %08" PRIx32 " %08" PRIx32 "\n", REG_READ(GPIO_IN_REG),REG_READ(GPIO_IN1_REG));
    }

#ifdef FAKE_CLOCK
    setupFakeBusInjection();
#endif

    //pinDisable(bus.extDecode.pin);
    for(int i = 0; i < 1; i++) { 
        LOG("GPIO_IN_REG: %08" PRIx32 " %08" PRIx32 "\n", REG_READ(GPIO_IN_REG),REG_READ(GPIO_IN1_REG)); 
    }
    LOG("freq %.4fMhz threshold %d halfcycle %d psram %p\n", 
        testFreq / 1000000.0, lateThresholdTicks, (int)halfCycleTicks, psram);

    esp_rom_gpio_connect_in_signal(bus.clock.pin, CORE1_GPIO_IN0_IDX, false);
#ifdef PROFILE_GPIO_SAMPLE
    profileGpioInitCore1();
#endif
    if (!irqJammed) {   // jammed: irqJam() set the pin up, held low
    digitalWrite(bus.irq_.pin, 1);
    pinMode(bus.irq_.pin, OUTPUT_OPEN_DRAIN);
    digitalWrite(bus.irq_.pin, 1);
    }
    //initLed();
#if HAS_STATUS_LED
    led.write(0, 20, 0);
#endif

    if (!irqJammed) {
    pinMode(bus.irq_.pin, OUTPUT_OPEN_DRAIN);
    REG_WRITE(GPIO_ENABLE1_W1TC_REG, bus.irq_.mask);
    digitalWrite(bus.irq_.pin, 0);
    }

    digitalWrite(bus.extSel.pin, 1);   // released before the pad's output is on (pinOpenDrainIdle())
#ifdef FAKE_CLOCK
    pinMode(bus.extSel.pin, OUTPUT_OPEN_DRAIN | PULLUP);
#else
    pinMode(bus.extSel.pin, OUTPUT_OPEN_DRAIN);
#endif
    REG_WRITE(GPIO_ENABLE1_W1TC_REG, bus.extSel.mask);
    digitalWrite(bus.extSel.pin, 0);
    // extSel_ and mpd_ from core 1's dedicated output channels (pinDefs.h),
    // inverted so 1 pulls low. Core 1's channel outputs reset to 0, i.e.
    // released, so the route can go in before the output enable. The pads
    // stay open drain; OEN_SEL makes each enable its GPIO_ENABLE1 bit, which
    // stays on: pinReleaseMask doesn't include them. mpd_ had no explicit
    // pin setup before (GPIO_OUT1 low, its enable bit toggled).
    digitalWrite(bus.mpd.pin, 1);   // released until core 1's channel (released too) drives it
#ifdef FAKE_CLOCK
    pinMode(bus.mpd.pin, OUTPUT_OPEN_DRAIN | PULLUP);
#else
    pinMode(bus.mpd.pin, OUTPUT_OPEN_DRAIN);
#endif
#ifndef CSIM   // csim has no pads or GPIO matrix
    if (!(REG_READ(SYSTEM_CPU_PERI_CLK_EN_REG) & SYSTEM_CLK_EN_DEDICATED_GPIO))
        LOG("dedicated GPIO clock was off\n");
    REG_SET_BIT(SYSTEM_CPU_PERI_CLK_EN_REG, SYSTEM_CLK_EN_DEDICATED_GPIO);
#if A8BB_HALT_DEDIC
    // Reset it first: every channel 0, released (halt_'s channel 3 included,
    // which master's loop sets and never clears), whatever an earlier boot
    // (a CPU-0-only restart) left there.
    REG_SET_BIT(SYSTEM_CPU_PERI_RST_EN_REG, SYSTEM_RST_EN_DEDICATED_GPIO);
#endif
    REG_CLR_BIT(SYSTEM_CPU_PERI_RST_EN_REG, SYSTEM_RST_EN_DEDICATED_GPIO);
    esp_rom_gpio_connect_out_signal(bus.extSel.pin, core1DedicOutSignal(bus.ctrlExtSel.shift), true, false);
    REG_SET_BIT(GPIO_FUNC0_OUT_SEL_CFG_REG + 4 * bus.extSel.pin, GPIO_FUNC0_OEN_SEL);
    esp_rom_gpio_connect_out_signal(bus.mpd.pin, core1DedicOutSignal(bus.ctrlMpd.shift), true, false);
    REG_SET_BIT(GPIO_FUNC0_OUT_SEL_CFG_REG + 4 * bus.mpd.pin, GPIO_FUNC0_OEN_SEL);
#endif
    REG_WRITE(GPIO_ENABLE1_W1TS_REG, bus.extSel.mask | bus.mpd.mask);
    LOG("extSel_ and mpd_ on core 1 dedicated channels %d and %d\n",
           bus.ctrlExtSel.shift, bus.ctrlMpd.shift);

    pinOpenDrainIdle(bus.halt_.pin, bus.halt_.mask);   // no startup halt (above)
#if A8BB_HALT_DEDIC && !defined(CSIM)
    // -DHALT_DEDIC=1: halt_ from core 1's dedicated channel 3 (pinDefs.h).
    // Set up as extSel_ and mpd_ are (above): the pad open drain
    // (pinOpenDrainIdle()), then routed to its channel, inverted (1 pulls RDY
    // low). One difference, on purpose: OEN_SEL stays 0, as the routing call
    // leaves it, so the pad's output enable is the channel signal's own, and
    // halt_'s GPIO_ENABLE1 bit (set by halting ctrl words, cleared by
    // pinReleaseMask every cycle) no longer reaches it; extSel_'s and mpd_'s
    // enable bits are never toggled, so theirs can be OEN_SEL=1. The channel
    // is 0 (released, reset above) until core 1's first halting write.
    // Undone by pinMode(INPUT) (core1StopForRestart(), the bus probe): IDF's
    // output disable sets OEN_SEL and clears the enable bit.
    esp_rom_gpio_connect_out_signal(bus.halt_.pin, core1DedicOutSignal(bus.halt_.shift), true, false);
    for (const uint32_t t0 = XTHAL_GET_CCOUNT(); XTHAL_GET_CCOUNT() - t0 < 240U * 10U;) {}   // 10 us: the pad settles
    LOG("halt_ on core 1 dedicated channel %d (HALT_DEDIC); the pad reads %s\n", bus.halt_.shift,
        (REG_READ(GPIO_IN1_REG) & bus.halt_.mask) ? "high (released)" : "LOW");
#endif
    //REG_WRITE(GPIO_ENABLE1_W1TC_REG, bus.halt_.mask);
    //digitalWrite(bus.halt_.pin, 0);

    for(int i = 0; i < 8; i++) {
#ifdef FAKE_CLOCK
        pinMode(bus.data.pin + i, OUTPUT | PULLUP); // TODO: Investigate OUTPUT_OPEN_DRAIN doesn't work, would enable larger page sizes if it did
#else
        // Input, output off: core 1 turns the drivers on per read cycle it
        // serves (GPIO_ENABLE1). OUTPUT here drove D0-D7 from this line
        // until core 1's first cycle, through mmuInit(), the disks and the
        // cartridge: fatal under a running Atari (a reboot of main mid-run).
        pinMode(bus.data.pin + i, INPUT);
#endif
    }
#ifndef CSIM
    // The address pads as the chip has them (2026-12-07: a held 6502's A15
    // decays 1->0 after ~1 ms on .1 and .8; is a pull on it?): pull-up,
    // pull-down, input, output enable, drive strength, IO_MUX function.
    {
        char line[400];
        int k = 0;
        for (int a = 0; a < 16; a++) {
            const int g = addrBitPin(a);
            gpio_io_config_t c = {};
            gpio_get_io_config(static_cast<gpio_num_t>(g), &c);
            k += snprintf(line + k, sizeof(line) - k, " A%d=G%d:%s%s%s%s/d%d/f%d", a, g, c.pu ? "U" : "", c.pd ? "D" : "",
                          c.ie ? "i" : "-", c.oe ? "o" : "", (int)c.drv, (int)c.fun_sel);
        }
        LOG("address pads (U pull-up, D pull-down, i input, o output, d drive, f function):%s\n", line);
    }
#endif
    {
        extern DieTempText ioDieTemp;   // pbi.cpp: the io: line's, from here until its first cold refresh
        ioDieTemp = dieTempText();
        LOG("die temperature: %s C (main's, at boot)\n", ioDieTemp.c);
    }
#if (defined(TEST_CORE1_FAULT) || defined(TEST_CORE1_HANG)) && !defined(CSIM)
    testCore1Armed = esp_reset_reason() != ESP_RST_PANIC;
    LOG("TEST_CORE1_%s: core 1 %s after %d s%s\n",
#ifdef TEST_CORE1_FAULT
        "FAULT", "faults", TEST_CORE1_FAULT,
#else
        "HANG", "stops", TEST_CORE1_HANG,
#endif
        testCore1Armed ? "" : " (not this boot: it followed a panic)");
#endif
#if defined(TEST_PANIC) && TEST_PANIC > 0 && !defined(CSIM)
    testPanicArmed = esp_reset_reason() != ESP_RST_PANIC;
    LOG("TEST_PANIC: core 0 crashes after %d s%s\n", TEST_PANIC,
        testPanicArmed ? "" : " (not this boot: it followed a panic)");
#endif
    // The repeatable part (docs/WARM_RESTART.md). Its allocations come
    // before the one-time allocations below, as they did before it was
    // gathered: atariRam can be 64 KB of internal RAM in one piece (no AUTO
    // memory, LEADIN64), and after boot the internal heap's largest free
    // block is ~31 KB. A warm restart's teardown then gives back the same
    // holes it refills.
    LOG("internal heap before bootAtariSetup(): %u free, largest block %u\n",
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    BUS_PROBE("before mmuInit()");
    bootAtariSetup();
#if defined(WARM_RESTART) && WARM_RESTART
    LOG("WARM_RESTART: heap integrity after the boot's setup: %s\n",
        heap_caps_check_integrity_all(true) ? "ok" : "CORRUPT");
#endif
    // One-time allocations, after the repeatable ones (above).
#if CONFIG_A8BB_SYSMONITOR
    sysMonitor = new SysMonitor();
#endif
//    initProcFsNodes();
    cioFiles = new CioDispatcher();
    // Off while soak testing the struct logs' removal (809b496) on test
    // devices 5 and 6; structLogsInit() turns them on.
    structLogsInit();
    consoleScreenBegin();   // the console stream: the Sidecar's, else the standalone screen log
    screenshotStreamBegin();   // screenshots for the Sidecar (SidecarMainFlag::Screenshot)
    // WiFi's driver memory now, before the heap report, the ROM DRAM
    // reclaim guard and core 1, and before AUTO memory
    // sizes its banks at PBI init; the radio start and connect stay deferred.
#if CONFIG_A8BB_WIFI
    if (config.enableWifi)
        wifiPreinit();
#endif
    logHeapInfo(MALLOC_CAP_SPIRAM);
    logHeapInfo(MALLOC_CAP_INTERNAL);
    reportHotDataBanks();
#if !defined(CSIM) && CONFIG_ESP_SYSTEM_SINGLE_CORE_MODE
    romReclaimFill(kRomReclaimPattern);
#ifdef ROM_BOOT_PROBE
    memcpy(romXtosBefore, (const void *)ROM_XTOS_DATA_START, sizeof(romXtosBefore));
#endif
#endif
#ifdef FAKE_SIO
    fakeSioInit();   // allocates and prints: before core 1 and the masked loop
#endif
    BUS_PROBE("before startCpu1()");
#ifndef CSIM
    checkCore1ChannelRoutes();
#endif
    {
        int bad = mmuCheckCtrlWords(const_cast<MmuState &>(mmuState), "mmuState");
        bad += mmuCheckCtrlWords(const_cast<MmuState &>(mmuStateSaved), "mmuStateSaved");
        bad += mmuCheckCtrlWords(const_cast<MmuState &>(mmuStateDisabled), "mmuStateDisabled");
        if (bad) {
            LOG("MMU ERROR: %d ctrl blocks with bits core 1 must never write (pinDefs.h); stopping\n", bad);
            abort();
        }
    }
    startCpu1();
    busywait(.01);
    sidecarSampling(SidecarSampleAction::Start, 0);   // the bus is ours from here
#if !defined(CSIM) && CONFIG_ESP_SYSTEM_SINGLE_CORE_MODE
#ifdef ROM_BOOT_PROBE
    while (!appCpuRunning) {}
    LOG("ROM_BOOT_PROBE: %u bytes of .data_xtos changed by core 1 boot\n",
           (unsigned)romSpanChanges(".data_xtos", ROM_XTOS_DATA_START, ROM_XTOS_DATA_END, 0,
                                    romXtosBefore));
    LOG("ROM_BOOT_PROBE: %u bytes of the reclaimed parts changed by core 1 boot\n",
           (unsigned)romReclaimChanges("boot", kRomReclaimPattern));
    busywait(3);
    LOG("ROM_BOOT_PROBE: %u bytes of the reclaimed parts changed 3 s later\n",
           (unsigned)romReclaimChanges("3 s", kRomReclaimPattern));
#endif
    {
        const size_t gap = mmuHotDataGapToHeap();
        LOG("Core 1 hot data at a bank start; %u bytes before it to the heap\n", (unsigned)gap);
    }
    {
        const size_t internalBefore = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
#if defined(ROM_BOOT_PROBE) && ROM_BOOT_PROBE == 4
        const size_t reclaimed = 0;   // the control: keep the span reserved
#else
        const size_t reclaimed = reclaimRomAppCpuBootDram();
#endif
        LOG("Reclaimed %u bytes of ROM core 1 boot DRAM; internal heap free %u -> %u\n",
               (unsigned)reclaimed, (unsigned)internalBefore,
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    }
#ifdef ROM_BOOT_PROBE
    romBootProbeExercise();
#if ROM_BOOT_PROBE >= 3
    // Core 1 faults 5 s after it starts: core 0 should panic about then.
    for (int i = 0; i < 4; ++i) {
        busywait(2);
        LOG("ROM_BOOT_PROBE: %d s, no panic yet; heap integrity %s\n", 2 * (i + 1),
               heap_caps_check_integrity_all(true) ? "ok" : "CORRUPT");
    }
#endif
#if ROM_BOOT_PROBE == 2
    {
        static RTC_NOINIT_ATTR uint32_t probeAborts;
        if (esp_reset_reason() != ESP_RST_PANIC) probeAborts = 0;
        if (probeAborts++ == 0) {
            LOG("ROM_BOOT_PROBE: abort() to exercise the panic path\n");
            abort();
        }
        LOG("ROM_BOOT_PROBE: booted after the panic; not aborting again\n");
    }
#endif
#endif
#endif
#ifndef CSIM
    //xTaskCreatePinnedToCore(threadFunc, "core0Loop", 12 * 1024, NULL, 0, NULL, 0);
    threadFunc(nullptr);
    while(1) { yield(); delay(1000); };
#endif
    setupComplete = true;
}
        
void loop() {
    while(1) { yield(); delay(1); }
}

static void app_cpu_main() {
#ifndef CSIM
    uint32_t oldint;
    //XT_INTEXC_HOOK oldnmi = _xt_intexc_hooks[XCHAL_NMILEVEL];
    //_xt_intexc_hooks[XCHAL_NMILEVEL] = my_nmi;  // saves 5 cycles, could save more 
    //
    ASM("rsil %0, 15" : "=r"(oldint) : : );
    // Core 1's exceptions to core1ExceptionHandler() (core 0's watchdog
    // reports them), not the ROM's fatal handler, which spins silently.
    for (int cause = 0; cause < 64; ++cause)
        _xtos_set_exception_handler(cause, reinterpret_cast<_xtos_handler>(core1ExceptionHandler));
    // Out of the ROM and masked: core 1 no longer uses the ROM's DRAM (not
    // even its interrupt handler table), so setup() may reclaim it.
    appCpuRunning = true;
#if defined(ROM_BOOT_PROBE) && ROM_BOOT_PROBE >= 3
    {   // ROM_BOOT_PROBE 3/4: a core 1 fault 5 s in, through the ROM's vectors
        const uint32_t t0 = XTHAL_GET_CCOUNT();
        while (XTHAL_GET_CCOUNT() - t0 < 5u * 240u * 1000u * 1000u) {}
        volatile uintptr_t bad = 4;
        *(volatile uint32_t *)bad = 0;
    }
#endif
    core1DataBankSel = atariCart.header.type == AtariCart::MegaCart128;
    if (core1DataBankSel)
        iloop_pbi<CartBankSelect::D500_DATA_BANK_SEL>();
    else
        iloop_pbi<CartBankSelect::D500_ADDR_BANK_SEL>();
    while(1) {}
#endif
}


// https://www.oocities.org/dr_seppel/pbi1_eng.htm
// https://www.oocities.org/dr_seppel/pbi2_eng.htm
// https://github.com/maarten-pennings/6502/blob/master/4ram/README.md

//PBI pins
// A0-15
// D0-7
// _ExtSel - override RAM access
// _MPD
// _CasInh - output 0 = atari is reading ram, 1 atari is reading a rom 


// D1FF NEWPORT
// D301 PORTB and MMU  bit 0 - OS ROMS enable, 1 basic ROM enable, 2 1200XL leds, 4-5 130xe bank switch, 5000-57FF RAM 
// D800-DFFF    Math ROM  
// D800 ROM cksum lo
// D801 ROM cksum hi
// D802 ROM version
// D803 ID num
// D804 Device Type
// D805 JMP (0x4C)
// D809 ISR vect LO
// D80A ISR vect HI
// D80B ID num 2 (0x91)
// D80C Device Name (ASCII)
// D80A-D818 device vectors
// D819 JMP ($4C)
// D820 Init Vector LO
// D821 Init vector hi

// OS sequentally sets each bit in NEWPORT, then 
//OS checks D808 for 0x4C and D80B for 0x91, then jumps to D819 
// Actual bus trace shows it seems to read D803 checking for == 80
//RAM MAP
// $8000-9FFF
// $A000-BFFF

// $C000-FFFF OS ROM
// $D000-D7FF 2K for mmapped chips, GTIA, POKEY, PIA, ANTIC
// $D000 GTIA  
// $D200 POKEY 
// $D300 PIA
// $D400 ANTIC

// need PBI lines extDecode, WRT, phi2, ADDR0-15, DATA0-7, EXTSEL

// NOTES:
// 8-pin i2c io expander: https://media.digikey.com/pdf/Data%20Sheets/NXP%20PDFs/PCF8574(A).pdf
// TODO: verify polarity of RW, MPD, casInh, etc 


int LineBuffer::add(char c, std::function<void(const char *)> f/* = NULL*/) {
        int r = 0;
        if (c != '\r' && c != '\n')
                line[len++] = c; 
        if (len >= sizeof(line) - 1 || c == '\n') {
                r = len;
                line[len] = 0;
                len = 0;
                if (f != NULL) { 
                        f(line);
                }
        }
        return r;
}

#ifdef ATARI800_SIM
// csim's atari800 interface, the app's side (main.h; the board's side is
// csim/a800/csim_atari800.cpp).

#ifndef CSIM_BUS_CYCLE
// The default mode's core 0: one pass of csim's own pieces of it, in line
// on each CPU tick. (Bus-cycle mode runs the real core0Loop() instead.)
void csim_app_core0_pass() {
    const uint64_t now = CSIM_PEEK_CCOUNT64();
    elapsedSec = static_cast<int>(now / (240ULL * 1000000ULL));

    static uint64_t lastInterruptTsc = 0;
    if (config.interruptTicks > 0 && !interruptRequested && ioCount > 0
        && now - lastInterruptTsc > static_cast<uint64_t>(config.interruptTicks)) {
        lastInterruptTsc = now;
        interruptRequested = 1;
        atariRam[PDIMSK] |= pbiDeviceNumMask;
    }
#ifdef FAKE_SIO
    // As core0Loop() does: the fake 6502 every FAKE_SIO_TICK_US.
    static uint64_t lastFakeSioTsc = 0;
    if (now - lastFakeSioTsc > 240ULL * FAKE_SIO_TICK_US) {
        core0_fakeSioTick();
        lastFakeSioTsc = now;
    }
#endif
    static uint64_t lastUtilityTsc = 0;
    if (now - lastUtilityTsc > bmonTimeout) {
        core0_utilityTasks();
        lastUtilityTsc = now;
    }
    if (exitFlag) { 
#ifdef CSIM
        sio.reportStats();
#endif
#ifdef FAKE_SIO
        fakeSioReport();
#endif
        a8logReport();
        core0_exitHotFinish();   // a CORE0_EXIT_HOT() reason (the run time's) is formatted here
        LOG("die temperature: %s C (main's, at the exit)\n", dieTempText().c);
        LOG("DONE %-10.2f %s\nExit reason %d %s\n", millis() / 1000.0 + resetSecBefore, exitReason.c_str(), exitFlag, exitReason.c_str());
        a8logFlush();
        csim_core_on_fail(atoi(exitReason.c_str()), exitReason.c_str());   // CSIM_CORE_ON_FAIL
        exit(0);
    }
}
#else
// threadFunc() has returned on core 0's coroutine: the run is over.
void csim_app_finish() {
    sio.reportStats();
    LOG("Exit reason %d %s\n", exitFlag, exitReason.c_str());
    fflush(stdout);
    csim_core_on_fail(atoi(exitReason.c_str()), exitReason.c_str());   // CSIM_CORE_ON_FAIL
    exit(0);
}
#endif

int csim_app_irq() {
    return interruptRequested != 0 || irqJammed;   // the request, or the jam (irqJam())
}

bool csim_app_setup_done() {
    return setupComplete;
}

// csim's coarse main reboot (csim/a800/csim_atari_reset.cpp; core 0's
// coroutine already abandoned): LOG() off the link, main's link end closed
// (begin() opens it again), and setup() again. Globals and the heap carry
// over: not a fresh boot, a re-run of the boot sequence.
#ifdef CSIM_BUS_CYCLE
void csim_app_reboot() {
#if A8BB_LOG_VIA_SIDECAR
    a8logSidecarStop("csim main reboot");
#endif
    sidecarHost.sidecar().end();
    mmuStaticReinit();
    void memProbeForget();   // pbi.cpp
    memProbeForget();
    setupComplete = false;
    rebootRequested = 0;
    // The run's clock from 0, as a real boot's: the boot keys (typed at
    // elapsedSec 15) and the per-second tests go by it.
    elapsedSec = 0;
    LOG("csim: main reboot: setup() again\n");
    setup();
}
#endif

void csim_app_setup(uint8_t *ram, size_t ramSize) {
    if (setupComplete)
        return;
    setupAtariRam = ram;
    setupAtariRamSize = ramSize;
    // atariRam itself: bootAtariSetup() (from setupAtariRam), as on the
    // hardware, so a use before it is a null dereference here too (05728d31
    // crashed every pool boot with clearInterrupt() ahead of the allocation,
    // and passed csim because atariRam was set here).
    setup();
}
#endif
