// -DLOOPBUF_TEST=1 (2026-12-18): does the LX7's zero-overhead loop buffer
// (L0IBUF, MEMCTL bit 0) keep a loop's passes off internal SRAM on the S3?
// A bare board only (no Atari: core 1 runs this instead of the bus loop).
//
// Core 1 spins in lbCore1() (IRAM) in one of three ways, chosen by core 0:
//   0  a `loop` with the loop buffer on (MEMCTL bit 0 set)
//   1  the same `loop` with the buffer off (bit 0 cleared by core 1 itself)
//   2  a plain branch loop, the same body plus addi/bnez (no hardware loop)
// and core 0, running from RTC fast memory (no internal SRAM fetches of its
// own), times bursts of l32i from the address of core 1's loop body (the
// same SRAM bank) and, as a control, from IRAM code in another bank. With
// core 1 stalled (RUNSTALL) as the baseline. If mode 0's loads cost what the
// stalled baseline's do while modes 1 and 2 cost more, the buffer keeps the
// passes off the bank. Results: LOOPBUF lines, then DONE; main idles.
#ifdef LOOPBUF_TEST
#include <stdint.h>
#include <algorithm>
#include "esp_attr.h"
#include "soc/system_reg.h"
#include "soc/soc.h"
#include "xtensa/hal.h"
#include "esp_rom_sys.h"
#include "main.h"
#include "a8log.h"
#include "arduinoLite.h"
#include "a8log_host.h"

extern "C" void lb_loop_body();
extern "C" void lb_branch_body();

DRAM_ATTR volatile uint32_t lbMode = 0;
DRAM_ATTR volatile uint32_t lbAck = 0xffffffff;
DRAM_ATTR volatile uint32_t lbMemctlAtEntry = 0xffffffff;
DRAM_ATTR volatile uint32_t lbMemctlNow = 0xffffffff;

// Core 1: no memory access inside either loop; one load and two stores per
// outer pass (~2 ms of passes in mode 0/1).
IRAM_ATTR __attribute__((noinline, aligned(64))) void lbCore1() {
    uint32_t memctl;
    __asm__ volatile ("rsr.memctl %0" : "=r" (memctl));
    lbMemctlAtEntry = memctl;
    for (;;) {
        const uint32_t m = lbMode;
        __asm__ volatile ("rsr.memctl %0" : "=r" (memctl));
        memctl = (m == 1) ? (memctl & ~1u) : (memctl | 1u);
        __asm__ volatile ("wsr.memctl %0\n\tisync" :: "r" (memctl));
        __asm__ volatile ("rsr.memctl %0" : "=r" (memctl));
        lbMemctlNow = memctl;
        lbAck = m;
        if (m == 2) {
            __asm__ volatile (
                "movi a8, 32768\n\t"
                ".global lb_branch_body\n"
                "lb_branch_body:\n\t"
                "addi.n a9, a9, 1\n\taddi.n a9, a9, 1\n\taddi.n a9, a9, 1\n\taddi.n a9, a9, 1\n\t"
                "addi.n a9, a9, 1\n\taddi.n a9, a9, 1\n\taddi.n a9, a9, 1\n\taddi.n a9, a9, 1\n\t"
                "addi a8, a8, -1\n\t"
                "bnez a8, lb_branch_body\n\t"
                ::: "a8", "a9");
        } else {
            __asm__ volatile (
                "movi a8, 65536\n\t"
                "loop a8, 2f\n\t"
                ".global lb_loop_body\n"
                "lb_loop_body:\n\t"
                "addi.n a9, a9, 1\n\taddi.n a9, a9, 1\n\taddi.n a9, a9, 1\n\taddi.n a9, a9, 1\n\t"
                "addi.n a9, a9, 1\n\taddi.n a9, a9, 1\n\taddi.n a9, a9, 1\n\taddi.n a9, a9, 1\n"
                "2:\n\t"
                ::: "a8", "a9");
        }
    }
}


// Core 0's fetch probe: n passes of a 64-byte branch loop (no hardware
// loop: every pass fetched), executed from IRAM next to lbCore1 (bank 0)
// or from RTC fast memory (the control: no internal SRAM). Cycles.
#define LB_FETCH_LOOP(label) \
    "movi a8, 0\n\t" \
    label ":\n\t" \
    ".rept 30\n\taddi.n a9, a9, 1\n\t.endr\n\t" \
    "addi a8, a8, 1\n\t" \
    "bne a8, %1, " label "\n\t"
IRAM_ATTR __attribute__((noinline)) uint32_t lbCore0FetchIram(uint32_t n) {
    uint32_t t0, t1, ps;
    __asm__ volatile ("rsil %0, 15" : "=r" (ps));
    __asm__ volatile ("rsr.ccount %0" : "=r" (t0));
    __asm__ volatile (LB_FETCH_LOOP("lb_fetch_iram") : "=r" (t1) : "r" (n) : "a8", "a9");
    __asm__ volatile ("rsr.ccount %0" : "=r" (t1));
    __asm__ volatile ("wsr.ps %0\n\trsync" :: "r" (ps));
    return t1 - t0;
}
static RTC_IRAM_ATTR __attribute__((noinline)) uint32_t lbCore0FetchRtc(uint32_t n) {
    uint32_t t0, t1, ps;
    __asm__ volatile ("rsil %0, 15" : "=r" (ps));
    __asm__ volatile ("rsr.ccount %0" : "=r" (t0));
    __asm__ volatile (LB_FETCH_LOOP("lb_fetch_rtc") : "=r" (t1) : "r" (n) : "a8", "a9");
    __asm__ volatile ("rsr.ccount %0" : "=r" (t1));
    __asm__ volatile ("wsr.ps %0\n\trsync" :: "r" (ps));
    return t1 - t0;
}
extern "C" void lb_fetch_iram();

// Core 0, from RTC fast memory: n passes of 4 l32i from addr; the cycles.
static RTC_IRAM_ATTR __attribute__((noinline)) uint32_t lbTimeLoads(uint32_t addr, uint32_t n) {
    uint32_t t0, t1, tmp, ps;
    __asm__ volatile ("rsil %0, 15" : "=r" (ps));
    __asm__ volatile ("rsr.ccount %0" : "=r" (t0));
    __asm__ volatile (
        "loop %1, 1f\n\t"
        "l32i %0, %2, 0\n\t"
        "l32i %0, %2, 0\n\t"
        "l32i %0, %2, 0\n\t"
        "l32i %0, %2, 0\n"
        "1:\n\t"
        : "=&r" (tmp) : "r" (n), "r" (addr) : "memory");
    __asm__ volatile ("rsr.ccount %0" : "=r" (t1));
    __asm__ volatile ("wsr.ps %0\n\trsync" :: "r" (ps));
    return t1 - t0;
}

static void lbSpin(uint32_t us) {
    const uint32_t t0 = XTHAL_GET_CCOUNT();
    while (XTHAL_GET_CCOUNT() - t0 < us * 240) {}
}

static constexpr uint32_t kPasses = 20000, kLoads = 4 * kPasses;
static constexpr int kReps = 9;

// Cycles per load x100 (median, min, max of kReps bursts).
struct LbStat { uint32_t med, min, max; };
static LbStat lbMeasure(uint32_t addr) {
    uint32_t c[kReps];
    for (int i = 0; i < kReps; ++i) {
        c[i] = lbTimeLoads(addr, kPasses);
        lbSpin(200);
    }
    std::sort(c, c + kReps);
    return { c[kReps / 2] * 100 / kLoads, c[0] * 100 / kLoads, c[kReps - 1] * 100 / kLoads };
}

static constexpr uint32_t kFetchPasses = 20000;
// Cycles per pass x100 (median, min, max).
static LbStat lbMeasureFetch(bool iram) {
    uint32_t c[kReps];
    for (int i = 0; i < kReps; ++i) {
        c[i] = iram ? lbCore0FetchIram(kFetchPasses) : lbCore0FetchRtc(kFetchPasses);
        lbSpin(200);
    }
    std::sort(c, c + kReps);
    return { c[kReps / 2] * 100 / kFetchPasses, c[0] * 100 / kFetchPasses, c[kReps - 1] * 100 / kFetchPasses };
}

static inline uint32_t bankOf(uint32_t iramAddr) {
    return (MAP_IRAM_TO_DRAM(iramAddr) - SOC_DIRAM_DRAM_LOW) >> 15;
}

void loopbufTestRun(uint32_t controlAddr) {
    while (lbAck == 0xffffffff) {}
    uint32_t memctl0;
    __asm__ volatile ("rsr.memctl %0" : "=r" (memctl0));
    const uint32_t loopAddr = (uint32_t)&lb_loop_body & ~3u;
    const uint32_t branchAddr = (uint32_t)&lb_branch_body & ~3u;
    // The control: IRAM code in another bank (core 1's bus loop, idle now).
    const uint32_t ctrlAddr = controlAddr & ~3u;
    LOG("LOOPBUF: core 0 MEMCTL 0x%08x; core 1 MEMCTL at entry 0x%08x (bit 0 = L0IBUF_EN)\n",
        (unsigned)memctl0, (unsigned)lbMemctlAtEntry);
    LOG("LOOPBUF: core 1 loop body 0x%08x (bank %u), branch body 0x%08x (bank %u), lbCore1 0x%08x; "
        "control 0x%08x (bank %u)\n", (unsigned)loopAddr, (unsigned)bankOf(loopAddr),
        (unsigned)branchAddr, (unsigned)bankOf(branchAddr), (unsigned)(uint32_t)&lbCore1,
        (unsigned)ctrlAddr, (unsigned)bankOf(ctrlAddr));
    const uint32_t fetchAddr = (uint32_t)&lb_fetch_iram;
    LOG("LOOPBUF: core 0's fetch probe 0x%08x (bank %u)\n", (unsigned)fetchAddr, (unsigned)bankOf(fetchAddr));
    if (bankOf(fetchAddr) != bankOf(loopAddr))
        LOG("LOOPBUF: WARNING: core 0's fetch probe isn't in core 1's bank\n");
    if (bankOf(loopAddr) != bankOf(branchAddr) || bankOf(ctrlAddr) == bankOf(loopAddr))
        LOG("LOOPBUF: WARNING: the bodies straddle banks or the control shares their bank\n");
    static const char *const names[] = { "loop, buffer on", "loop, buffer off", "branch loop" };
    for (int round = 0; round < 2; ++round) {
        // Baseline: core 1 stalled.
        REG_SET_BIT(SYSTEM_CORE_1_CONTROL_0_REG, SYSTEM_CONTROL_CORE_1_RUNSTALL);
        lbSpin(1000);
        LbStat s = lbMeasure(loopAddr), c = lbMeasure(ctrlAddr);
        LOG("LOOPBUF: round %d core 1 stalled        : bank cycles/load x100 med %u min %u max %u; control med %u min %u max %u\n",
            round, (unsigned)s.med, (unsigned)s.min, (unsigned)s.max, (unsigned)c.med, (unsigned)c.min, (unsigned)c.max);
        s = lbMeasureFetch(true); c = lbMeasureFetch(false);
        LOG("LOOPBUF: round %d core 1 stalled        : FETCH cycles/pass x100 bank med %u min %u max %u; RTC med %u min %u max %u\n",
            round, (unsigned)s.med, (unsigned)s.min, (unsigned)s.max, (unsigned)c.med, (unsigned)c.min, (unsigned)c.max);
        REG_CLR_BIT(SYSTEM_CORE_1_CONTROL_0_REG, SYSTEM_CONTROL_CORE_1_RUNSTALL);
        for (uint32_t m = 0; m < 3; ++m) {
            lbMode = m;
            while (lbAck != m) {}
            lbSpin(5000);   // a few outer passes: well inside the loop
            const uint32_t now = lbMemctlNow;
            const uint32_t addr = (m == 2) ? branchAddr : loopAddr;
            s = lbMeasure(addr);
            c = lbMeasure(ctrlAddr);
            LOG("LOOPBUF: round %d mode %u %-16s (core 1 MEMCTL 0x%08x): bank cycles/load x100 med %u min %u max %u; control med %u min %u max %u\n",
                round, (unsigned)m, names[m], (unsigned)now, (unsigned)s.med, (unsigned)s.min,
                (unsigned)s.max, (unsigned)c.med, (unsigned)c.min, (unsigned)c.max);
            s = lbMeasureFetch(true); c = lbMeasureFetch(false);
            LOG("LOOPBUF: round %d mode %u %-16s: FETCH cycles/pass x100 bank med %u min %u max %u; RTC med %u min %u max %u\n",
                round, (unsigned)m, names[m], (unsigned)s.med, (unsigned)s.min, (unsigned)s.max,
                (unsigned)c.med, (unsigned)c.min, (unsigned)c.max);
        }
    }
    lbMode = 0;
    LOG("DONE %-10.2f 0 LOOPBUF_TEST done\n", millis() / 1000.0);
    a8logFlush();
    for (;;) delay(1000);
}
#endif
