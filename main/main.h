#pragma once 
// csim's cooperative switches (csim/a800/include/csim.h): nothing anywhere
// else, including csim's default (non-bus-cycle) mode.
#ifdef CSIM
#include "csim.h"
#endif
#ifndef CSIM_6502_YIELD
#define CSIM_6502_YIELD() ((void)0)
#endif
#ifndef CSIM_CORE0_YIELD
#define CSIM_CORE0_YIELD() ((void)0)
#endif
#ifndef CSIM
// A clock read that never yields (csim: a peek at the simulated clock; a
// plain CCOUNT read elsewhere): for timestamps in the drains.
#define CSIM_PEEK_CCOUNT() XTHAL_GET_CCOUNT()
#endif
//#pragma GCC optimize("O1")
#include <string>
#include <functional>
#ifndef CSIM
#include "soc/gpio_struct.h"
#include "soc/io_mux_reg.h"
#include "soc/gpio_sig_map.h"
#include "hal/gpio_ll.h"
#include "rom/gpio.h"
#include "esp_rom_gpio.h"
#include <esp_timer.h>
#include "driver/gpio.h"

#include "gitVersion.h"
#include "const.h"
#include "mmu.h"
#include "bmon.h"
#include "profile.h"
#include "led.h"

#define IFLASH_ATTR __attribute__((noinline))

#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wattributes"

#define ASM(x) __asm__ __volatile__ (x)
#else // CSIM
#define ASM(x) do {} while (0)
#endif // CSIM

enum class CartBankSelect : uint8_t {
    D500_ADDR_BANK_SEL,
    D500_DATA_BANK_SEL,
};

// Keep this template and main/link.lf synchronized: Xtensa emits literal pools
// per specialization, and each generated .literal.<mangled-name> section must
// be mapped into IRAM. Adding or changing a specialization requires updating
// the linker fragment and rechecking the linked IRAM placement.
template <CartBankSelect BankSelect>
__attribute__((section(".text.iloop_pbi"), noinline, used)) void iloop_pbi();

// Usable pins
// 0-18 21            (20)
// 38-48 (6-16)     (11)
//pin 01234567890123456789012345678901
//    11111111111111111110001000000000
//    00000011111111110000000000000000

//data 8
//addr 16
//clock sync halt write 
// TODO: investigate GPIO input filter, GPIO output sync 

//GPIO0 bits: TODO rearrange bits so addr is in low bits and avoids needed a shift
// Need 19 pines on gpio0: ADDR(16), clock, casInh, RW



static const DRAM_ATTR struct {
   bool testPins      = 0;
   bool watchPins     = 0;      // loop forever printing pin values w/ INPUT_PULLUP
   bool dumpSram      = 0;   ;
   bool timingTest    = 0;
   bool bitResponse   = 0;
   bool core0Led      = 0; // broken, PBI loop overwrites entire OUT1 register including 
   int dumpPsram      = INT_MAX;
   bool forceMemTest  = 0;
   bool tcpSendPsram  = 0;
   bool histogram     = 1;
} opt;

extern DRAM_ATTR std::string exitReason;
extern DRAM_ATTR int exitFlag;
// End the run: set exitReason (printf-style) and exitFlag. Cold code only:
// it lives in flash and formats a std::string.
void core0_exit(int flag, const char *format, ...) __attribute__((format(printf, 2, 3)));
// The same from hot-bus code (core0Loop(), handlePbiRequestHot(),
// mmuOnChange(): core 1 serving the 6502): IRAM, memory only. It records
// the flag, the format (a DRAM string: CORE0_EXIT_HOT() wraps it in
// DRAM_STR()) and one argument; core0_exitHotFinish() formats them into
// exitReason once the bus is cold (threadFunc(), after core0Loop()). A
// later exit, hot or cold, replaces an earlier one, as core0_exit() does.
void core0_exitHot(int flag, const char *format, uint32_t arg = 0);
void core0_exitHotFinish();
bool core0_exitPending();   // an exit recorded, hot or cold
#define CORE0_EXIT_HOT(flag, fmt, ...) core0_exitHot((flag), DRAM_STR(fmt), ##__VA_ARGS__)
extern DRAM_ATTR int elapsedSec;
extern DRAM_ATTR int lastScreenShot;
extern DRAM_ATTR int ioCount, pbiInterruptCount, memWriteErrors, unmapCount, lastIoSec,
    watchDogCount, spuriousHaltCount, haltCount, sysMonitorRequested;
#ifdef ATARI800_SIM
// The app's side of csim's atari800 interface: what csim/a800/
// csim_atari800.cpp (the board's side of include/csim_atari800.h) calls.
void csim_app_setup(uint8_t *ram, size_t ramSize);   // setup() over atari800's RAM
bool csim_app_setup_done();
int csim_app_irq();            // the PBI interrupt line
extern "C" void csim_core_on_fail(int flag, const char *why);   // csim_atari800.cpp: CSIM_CORE_ON_FAIL
#ifdef CSIM_BUS_CYCLE
void csim_app_finish();        // core 0's threadFunc() returned: report, exit
void csim_app_reboot();        // the Sidecar reset main: setup() again (csim_atari_reset.cpp)
#else
void csim_app_core0_pass();    // the default mode's in-line pass of core 0
#endif
#endif
#ifdef CSIM
// One bus cycle through csim's reference version of core 1's loop
// (main/core1.cpp): true when it asserted extSel_ (this board handled the
// access).
bool csim_bus_cycle(uint16_t addr, bool read, uint8_t *data);
#endif

// EVERYN_TICKS(n) { /* runs once every n CCOUNT ticks */ }, catching up
// (lastTsc += n) if a pass is late; EVERYN_TICKS_NO_CATCHUP restarts the
// interval instead. They're used in core0Loop() beside the hot bus, so
// their state must be constant-initialized: a function-local static with a
// dynamic initializer (the old "= XTHAL_GET_CCOUNT()") gets a C++ init
// guard, and this toolchain calls __cxa_guard_acquire, which is in flash,
// on every pass (~2 us each, a flash access from core 0). So the timestamp
// starts at 0 and the first pass sets it (0 means "not started"; CCOUNT is
// exactly 0 for one cycle in 17.9 s, which only delays that one start): the
// interval still counts from the first pass, as before, with no catch-up
// burst from boot.
//
// At most one EVERYN body runs per core0_utilityTasks() pass (which clears
// everyNRanThisPass at its start), so periodic jobs never stack up in one
// pass: the worst pass is the slowest single job, not their sum. A timer
// that comes due behind another runs on the next pass (~50 ms later); with
// catch-up its average rate stays exact. (Salting the intervals, e.g. 1.023
// s, only makes the collisions rarer; this rules them out.)
// Order matters: put the EVERYN blocks longest interval first, shortest
// last. A timer whose interval is no longer than the pass interval is due
// on every pass, and with catch-up it stays due: placed first, it would
// win every pass and starve the rest (found on the bench: the 100 ms
// Sidecar poll, first, stopped the 1 s tick, so elapsedSec, the io: lines
// and the run's end never came). Longest first, each rare timer takes one
// pass and then isn't due for a long time.
extern bool everyNRanThisPass;
#define TOKEN_PASTE(A, B) A##B
#define CONCAT_HELPER(A, B) TOKEN_PASTE(A,B)
#define UNIQUE_LOCAL(A) CONCAT_HELPER(A, __LINE__)
#define EVERYN_TICKS_IMPL(ticks, next) \
    static DRAM_ATTR uint32_t UNIQUE_LOCAL(lastTsc) = 0; \
    static constexpr uint32_t UNIQUE_LOCAL(interval) = (ticks); \
    const uint32_t UNIQUE_LOCAL(tsc) = XTHAL_GET_CCOUNT(); \
    bool UNIQUE_LOCAL(doLoop) = false; \
    if (UNIQUE_LOCAL(lastTsc) == 0) { \
        UNIQUE_LOCAL(lastTsc) = UNIQUE_LOCAL(tsc); \
    } else if (!everyNRanThisPass && \
               UNIQUE_LOCAL(tsc) - UNIQUE_LOCAL(lastTsc) > UNIQUE_LOCAL(interval)) { \
        UNIQUE_LOCAL(lastTsc) = (next); \
        UNIQUE_LOCAL(doLoop) = true; \
        everyNRanThisPass = true; \
    } \
    if (UNIQUE_LOCAL(doLoop))
#define EVERYN_TICKS(ticks) \
    EVERYN_TICKS_IMPL(ticks, UNIQUE_LOCAL(lastTsc) + UNIQUE_LOCAL(interval))
#define EVERYN_TICKS_NO_CATCHUP(ticks) EVERYN_TICKS_IMPL(ticks, UNIQUE_LOCAL(tsc))


#include "atariStructs.h"   // AtariDCB, AtariIOCB (shared with the Sidecar)

static const DRAM_ATTR struct AtariDefStruct {
    int IOCB0 = 0x340;
    int ZIOCB = 0x20;
    int NUMIOCB = 0x8;
    int IOCB_CMD_CLOSE = 0xc;
    int IOCB_CMD_OPEN = 0x3;
    int IOCB_OPEN_READ = 0x4;
    int IOCB_OPEN_WRITE = 0x8;
    int NEWPORT = 0x31ff;
    int PBI_COPYBUF = 0xdc00;
} AtariDef;

extern DRAM_ATTR struct AtariMemPointers { 
    AtariDCB *dcb;// = (AtariDCB *)&atariRam[0x300];
    AtariIOCB *ziocb;// = (AtariIOCB *)&atariRam[0x20];
    AtariIOCB *iocb0;// = (AtariIOCB *)&atariRam[0x320];
} atariMem;


class LineBuffer {
public:
        char line[128];
        int len = 0;
        int add(char c, std::function<void(const char *)> f = NULL);
        void add(const char *b, int n, std::function<void(const char *)> f);
        void add(const uint8_t *b, int n, std::function<void(const char *)> f);
};

IRAM_ATTR void enableBus();
IRAM_ATTR void disableBus();
void clearInterrupt();
IRAM_ATTR void resume6502();
// Halt latency (main.cpp, haltLatNote()): printed with the io: line (pbi.cpp).
struct HaltLatMax { uint32_t us, handledUs; uint16_t phaseAddr, haltAddr; uint8_t phase; uint32_t sec; };
IRAM_ATTR void haltLatNote(uint16_t haltAddr, uint32_t haltIdx);
IRAM_ATTR void haltObserve(uint32_t head, uint32_t now);
// Backlog drops: bmonTail = bmonHead, counting halting writes discarded
// (main.cpp); the site for the report.
enum : uint8_t { kDropResume, kDropHalt, kDropPbiCaller, kDropPbiEnd, kDropStackWait, kDropPbiNoWait, kDropPbiSidecar };
IRAM_ATTR void bmonDropWrites(uint8_t site);
extern uint32_t haltLatBuckets[5], haltLatTotal[5];
extern HaltLatMax haltLatMax, haltLatMaxAll;
static constexpr const char *haltLatPhaseName(uint8_t p) {
    return p == 0 ? "loop" : p == 1 ? "write" : p == 2 ? "reads" : p == 3 ? "util" : p == 4 ? "key" : p == 5 ? "sec"
         : p == 6 ? "irq" : p == 7 ? "pbi" : p == 8 ? "fakesio" : p == 9 ? "poll" : "?";
}

void putKey(char c);
#ifndef BUS_ANALYZER
#define BUS_ANALYZER 0
#endif
