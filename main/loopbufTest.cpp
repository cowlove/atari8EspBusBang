// -DLOOPBUF_TEST=1 (exp-loopbuf, a dead-end branch; 2026-12-18): does the
// LX7's zero-overhead loop buffer (L0IBUF, MEMCTL bit 0) keep a loop's passes
// off internal SRAM on the S3? A bare board only (no Atari: core 1 runs this
// instead of the bus loop).
//
// v3, roles reversed: core 1 is the victim and times its own loop with CCOUNT,
// segment by segment (512 passes), from IRAM in SRAM bank B (lbCore1's bank):
//   V0  a `loop` with the loop buffer on (MEMCTL bit 0 set)
//   V1  the same `loop` with the buffer off (bit 0 cleared by core 1 itself)
//   V2  a plain branch loop, the same body plus addi/bnez (no hardware loop)
//   V3  a `loop` (buffer on) of 8 l32i from bank B's DRAM alias: the positive
//       control (data loads into a bank core 0 hammers must slow down)
// while core 0 runs an aggressor for ~20 ms:
//   A0  none (an addi loop in RTC fast memory: no internal SRAM at all)
//   A1  8 l32i a pass from bank B's DRAM alias (code reads: memprot's DRAM0_0
//       area is READ), a `loop` in RTC fast memory: ~1 load a cycle
//   A2  the same loads from a DRAM buffer in another bank (the control)
//   A3  v2's branch loop, fetched from bank B (core 0's instruction fetch)
// If V2 and V1 slow under A1 and V0 doesn't (with V3 slowing), the buffer keeps
// a loop's passes off its bank. Results: LOOPBUF lines, then DONE; main idles.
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

extern "C" void lb_victim_loop();

static constexpr uint32_t kSegPasses = 512;

DRAM_ATTR volatile uint32_t lbWin = 0, lbAck = 0xffffffff, lbVictim = 0, lbArmed = 0, lbSeg = 0;
DRAM_ATTR volatile uint32_t lbLoadAddr = 0;
DRAM_ATTR volatile uint32_t lbCnt = 0, lbSum = 0, lbMin = 0, lbMax = 0;
DRAM_ATTR volatile uint32_t lbMemctlAtEntry = 0xffffffff, lbMemctlNow = 0xffffffff;
DRAM_ATTR __attribute__((aligned(64))) uint32_t lbCtrlBuf[16];

#define LB_8(insn) insn "\n\t" insn "\n\t" insn "\n\t" insn "\n\t" insn "\n\t" insn "\n\t" insn "\n\t" insn "\n\t"
#define LB_8LOADS(reg) \
    "l32i a9, " reg ", 0\n\tl32i a9, " reg ", 4\n\tl32i a9, " reg ", 8\n\tl32i a9, " reg ", 12\n\t" \
    "l32i a9, " reg ", 16\n\tl32i a9, " reg ", 20\n\tl32i a9, " reg ", 24\n\tl32i a9, " reg ", 28\n\t"

// Core 1: one timed segment of victim v; cycles.
static IRAM_ATTR __attribute__((always_inline)) inline uint32_t lbVictimSeg(uint32_t v, uint32_t addr) {
    uint32_t t0, t1;
    if (v == 2) {
        __asm__ volatile (
            "rsr.ccount %0\n\t"
            "movi a8, %c2\n"
            "3:\n\t"
            LB_8("addi.n a9, a9, 1")
            "addi a8, a8, -1\n\t"
            "bnez a8, 3b\n\t"
            "rsr.ccount %1\n\t"
            : "=&r" (t0), "=&r" (t1) : "i" (kSegPasses) : "a8", "a9");
    } else if (v == 3) {
        __asm__ volatile (
            "rsr.ccount %0\n\t"
            "movi a8, %c2\n\t"
            "loop a8, 4f\n\t"
            LB_8LOADS("%3")
            "4:\n\t"
            "rsr.ccount %1\n\t"
            : "=&r" (t0), "=&r" (t1) : "i" (kSegPasses), "r" (addr) : "a8", "a9", "memory");
    } else {
        __asm__ volatile (
            "rsr.ccount %0\n\t"
            "movi a8, %c2\n\t"
            "loop a8, 5f\n\t"
            ".global lb_victim_loop\n"
            "lb_victim_loop:\n\t"
            LB_8("addi.n a9, a9, 1")
            "5:\n\t"
            "rsr.ccount %1\n\t"
            : "=&r" (t0), "=&r" (t1) : "i" (kSegPasses) : "a8", "a9");
    }
    return t1 - t0;
}

IRAM_ATTR __attribute__((noinline, aligned(64))) void lbCore1() {
    uint32_t memctl;
    __asm__ volatile ("rsr.memctl %0" : "=r" (memctl));
    lbMemctlAtEntry = memctl;
    uint32_t cur = 0, v = 0, addr = 0, cnt = 0, sum = 0, mn = 0, mx = 0;
    for (;;) {
        const uint32_t w = lbWin;
        if (w != cur || lbAck != cur) {
            cur = w;
            v = lbVictim;
            addr = lbLoadAddr;
            __asm__ volatile ("rsr.memctl %0" : "=r" (memctl));
            memctl = (v == 1) ? (memctl & ~1u) : (memctl | 1u);
            __asm__ volatile ("wsr.memctl %0\n\tisync" :: "r" (memctl));
            __asm__ volatile ("rsr.memctl %0" : "=r" (memctl));
            lbMemctlNow = memctl;
            cnt = sum = mx = 0;
            mn = 0xffffffff;
            lbCnt = 0;
            lbAck = w;
        }
        const uint32_t a0 = lbArmed;
        const uint32_t t = lbVictimSeg(v, addr);
        const uint32_t a1 = lbArmed;
        if (a0 == cur && a1 == cur) {
            ++cnt;
            sum += t;
            mn = std::min(mn, t);
            mx = std::max(mx, t);
            lbSum = sum; lbMin = mn; lbMax = mx; lbCnt = cnt;
        }
        lbSeg = lbSeg + 1;
    }
}

// Core 0's aggressors. Each runs n passes with interrupts masked; cycles.
static RTC_IRAM_ATTR __attribute__((noinline)) uint32_t lbAggIdle(uint32_t n) {
    uint32_t t0, t1, ps;
    __asm__ volatile ("rsil %0, 15" : "=r" (ps));
    __asm__ volatile ("rsr.ccount %0" : "=r" (t0));
    __asm__ volatile ("loop %0, 1f\n\t" LB_8("addi.n a9, a9, 1") "1:\n\t" :: "r" (n) : "a9");
    __asm__ volatile ("rsr.ccount %0" : "=r" (t1));
    __asm__ volatile ("wsr.ps %0\n\trsync" :: "r" (ps));
    return t1 - t0;
}
static RTC_IRAM_ATTR __attribute__((noinline)) uint32_t lbAggLoads(uint32_t addr, uint32_t n) {
    uint32_t t0, t1, ps;
    __asm__ volatile ("rsil %0, 15" : "=r" (ps));
    __asm__ volatile ("rsr.ccount %0" : "=r" (t0));
    __asm__ volatile ("loop %0, 1f\n\t" LB_8LOADS("%1") "1:\n\t" :: "r" (n), "r" (addr) : "a9", "memory");
    __asm__ volatile ("rsr.ccount %0" : "=r" (t1));
    __asm__ volatile ("wsr.ps %0\n\trsync" :: "r" (ps));
    return t1 - t0;
}
// v2's fetch loop: 30 addi.n + addi + bne, every pass fetched (from IRAM).
IRAM_ATTR __attribute__((noinline)) uint32_t lbAggFetch(uint32_t n) {
    uint32_t t0, t1, ps;
    __asm__ volatile ("rsil %0, 15" : "=r" (ps));
    __asm__ volatile ("rsr.ccount %0" : "=r" (t0));
    __asm__ volatile (
        "movi a8, 0\n\t"
        ".global lb_fetch_iram\n"
        "lb_fetch_iram:\n\t"
        ".rept 30\n\taddi.n a9, a9, 1\n\t.endr\n\t"
        "addi a8, a8, 1\n\t"
        "bne a8, %0, lb_fetch_iram\n\t"
        :: "r" (n) : "a8", "a9");
    __asm__ volatile ("rsr.ccount %0" : "=r" (t1));
    __asm__ volatile ("wsr.ps %0\n\trsync" :: "r" (ps));
    return t1 - t0;
}
extern "C" void lb_fetch_iram();

static void lbSpin(uint32_t us) {
    const uint32_t t0 = XTHAL_GET_CCOUNT();
    while (XTHAL_GET_CCOUNT() - t0 < us * 240) {}
}

static inline uint32_t bankOfDram(uint32_t dramAddr) { return (dramAddr - SOC_DIRAM_DRAM_LOW) >> 15; }
static inline uint32_t bankOf(uint32_t iramAddr) { return bankOfDram(MAP_IRAM_TO_DRAM(iramAddr)); }

void loopbufTestRun(uint32_t) {
    while (lbAck == 0xffffffff) {}   // core 1 is up (lbWin 0 acknowledged)
    uint32_t memctl0;
    __asm__ volatile ("rsr.memctl %0" : "=r" (memctl0));
    const uint32_t victim = (uint32_t)&lb_victim_loop;
    const uint32_t bankLoads = MAP_IRAM_TO_DRAM((victim & ~31u));   // 32 bytes of core 1's own code, as data
    const uint32_t ctrlLoads = (uint32_t)lbCtrlBuf;
    const uint32_t fetch = (uint32_t)&lb_fetch_iram;
    LOG("LOOPBUF v3: core 0 MEMCTL 0x%08x; core 1 MEMCTL at entry 0x%08x (bit 0 = L0IBUF_EN)\n",
        (unsigned)memctl0, (unsigned)lbMemctlAtEntry);
    LOG("LOOPBUF v3: core 1 victim 0x%08x (bank %u); loads 0x%08x (bank %u); control loads 0x%08x (bank %u); "
        "core 0 fetch loop 0x%08x (bank %u); state 0x%08x (bank %u)\n",
        (unsigned)victim, (unsigned)bankOf(victim), (unsigned)bankLoads, (unsigned)bankOfDram(bankLoads),
        (unsigned)ctrlLoads, (unsigned)bankOfDram(ctrlLoads), (unsigned)fetch, (unsigned)bankOf(fetch),
        (unsigned)(uint32_t)&lbWin, (unsigned)bankOfDram((uint32_t)&lbWin));
    const uint32_t b = bankOf(victim);
    if (bankOfDram(bankLoads) != b || bankOf(fetch) != b || bankOfDram(ctrlLoads) == b || bankOfDram((uint32_t)&lbWin) == b)
        LOG("LOOPBUF v3: WARNING: placement isn't as the test assumes\n");
    lbLoadAddr = bankLoads;
    static const char *const vNames[] = { "V0 loop, buffer on ", "V1 loop, buffer off", "V2 branch loop     ", "V3 loads, bank B   " };
    static const char *const aNames[] = { "A0 none          ", "A1 loads, bank B ", "A2 loads, other  ", "A3 fetch, bank B " };
    // ~20 ms each at full speed.
    static constexpr uint32_t kIdle = 600000, kLoads = 600000, kFetch = 140000;
    uint32_t win = 0;
    for (int round = 0; round < 2; ++round) {
        for (uint32_t v = 0; v < 4; ++v) {
            for (uint32_t a = 0; a < 4; ++a) {
                lbVictim = v;
                lbWin = ++win;
                while (lbAck != win) {}
                lbSpin(500);
                lbArmed = win;
                uint32_t aggCyc, aggUnits;
                switch (a) {
                case 0: aggCyc = lbAggIdle(kIdle); aggUnits = kIdle * 8; break;
                case 1: aggCyc = lbAggLoads(bankLoads, kLoads); aggUnits = kLoads * 8; break;
                case 2: aggCyc = lbAggLoads(ctrlLoads, kLoads); aggUnits = kLoads * 8; break;
                default: aggCyc = lbAggFetch(kFetch); aggUnits = kFetch; break;
                }
                lbArmed = 0;
                const uint32_t s = lbSeg;
                while (lbSeg - s < 2) {}
                const uint32_t cnt = lbCnt, sum = lbSum, mn = lbMin, mx = lbMax, mc = lbMemctlNow;
                const uint64_t div = (uint64_t)cnt * kSegPasses;
                LOG("LOOPBUF v3: round %d %s (MEMCTL %x) | %s: core 1 cycles/pass x100 mean %u min %u max %u (%u segs) | "
                    "core 0 cycles/%s x100 %u\n",
                    round, vNames[v], (unsigned)mc, aNames[a],
                    (unsigned)(div ? (uint64_t)sum * 100 / div : 0),
                    (unsigned)(mn * 100 / kSegPasses), (unsigned)(mx * 100 / kSegPasses), (unsigned)cnt,
                    a == 3 ? "pass" : "op  ", (unsigned)((uint64_t)aggCyc * 100 / aggUnits));
            }
        }
    }
    lbVictim = 0;
    lbWin = ++win;
    LOG("DONE %-10.2f 0 LOOPBUF_TEST done\n", millis() / 1000.0);
    a8logFlush();
    for (;;) delay(1000);
}
#endif
