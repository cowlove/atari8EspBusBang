// -DBOARD_SELFTEST=1|2: a new main board's bring-up test (boardSelftest.h),
// with the board OFF the Atari. Three parts, all on main's 31 bus pins
// (bus.*: A0-A15, D0-D7, R/W, phi2, extSel_, MPD, halt_ (RDY), irq_,
// refresh_; not the link's 0/18/48, the USB pair 19/20, which is J3's RESET
// option on the XL board, or the padless 33/34):
//
//  1. Shorts, main alone. Every pin an input with its pull-up: one reading
//     low is held low (shorted to GND, or something attached); with pull-
//     downs, one reading high is held high (except extSel_ and refresh_,
//     which the Sidecar's sampler pulls up, and MPD, which D2 and R17 pull
//     toward 3V3). Then each pin driven low in turn, the rest pulled up: a
//     pin that follows it is shorted to it. Blind to open joints.
//  2. Opens on the nets the Sidecar also taps (Sidecar builds): phi2, R/W,
//     extSel_, D0, D1, A0, refresh_ (its sampler's inputs) and D5/D6 (its
//     serial flasher's, through R13/R12). Main drives each net high among
//     the others low, then low among highs, and asks the Sidecar for its
//     GPIO_IN (SystemControl's ReadPins): exactly that net must follow.
//  3. The analyzer walk (the PBI logic-analyzer adapter as the fixture: the
//     board on its J2 edge; tools/board_selftest.sh). For
//     BOARD_SELFTEST_WALK_SEC seconds, cycles of: a marker (D0, PHI2, A14,
//     A10, A6, A2, A1, A5 high, everything else low: on the adapter's
//     master channels 0-15, D0 REFRESH EXTSEL PHI2 A14 A12 A10 A8 A6 A4 A2
//     A0 A1 A3 A5 A7, the pattern 1001 1010 1010 1010 (complex:0:16:0x5559).
//     No walk step makes it (one high among lows, or one low among highs),
//     nor part 2, which leaves A1-A14 undriven (a 4-bit marker on D0, PHI2,
//     REFRESH and EXTSEL alone was matched by part 2's switching)),
//     then each pin high among lows, then each pin low among highs, at
//     fixed times (interrupts off, CCOUNT), so the checker
//     (tools/board_selftest_check.py) reads each step's state at its slot.
//     Between cycles every pin goes back to an input for a moment, and a
//     phi2 edge there (an Atari powered on under the test) stops it.
//
// Safety: refused if phi2 moves (an Atari running) before anything is
// driven; with BOARD_SELFTEST=1 also if more than 3 pins read low on their
// pull-ups (an Atari attached but off, whose chips would be back-powered:
// 2 skips that check, for a fixture whose inputs pull low). Drive strength
// is the weakest (~5 mA). The build is refused by boot.sh on a machine that
// powers its Atari on.
#if defined(BOARD_SELFTEST) && BOARD_SELFTEST && !defined(CSIM)

#include "boardSelftest.h"

#include "a8log.h"
#include "arduinoLite.h"
#include "pinDefs.h"
#if A8BB_SIDECAR
#include "sidecarHost.h"
#endif

#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/gpio_reg.h"
#include "xtensa/core-macros.h"

#include <inttypes.h>
#include <string.h>

#ifndef BOARD_SELFTEST_WALK_SEC
#define BOARD_SELFTEST_WALK_SEC 30
#endif

namespace {

struct TestPin {
    int gpio;
    const char *name;   // as tools/la_names/pbi_adapter_j3_master.txt names the net
    bool pulledUpElsewhere;   // skip the pulled-down "held high" check
};

// The walk's order; tools/board_selftest_check.py has the same list.
constexpr int kPins = 31;
const TestPin kPinList[kPins] = {
    {bus.addrLo.pin + 0, "A0", false},   {bus.addrLo.pin + 1, "A1", false},
    {bus.addrLo.pin + 2, "A2", false},   {bus.addrLo.pin + 3, "A3", false},
    {bus.addrLo.pin + 4, "A4", false},   {bus.addrLo.pin + 5, "A5", false},
    {bus.addrLo.pin + 6, "A6", false},   {bus.addrLo.pin + 7, "A7", false},
    {bus.addrLo.pin + 8, "A8", false},   {bus.addrLo.pin + 9, "A9", false},
    {bus.addrLo.pin + 10, "A10", false}, {bus.addrLo.pin + 11, "A11", false},
    {bus.addrLo.pin + 12, "A12", false}, {bus.addrLo.pin + 13, "A13", false},
    {bus.addrHi.pin + 0, "A14", false},  {bus.addrHi.pin + 1, "A15", false},
    {bus.data.pin + 0, "D0", false},     {bus.data.pin + 1, "D1", false},
    {bus.data.pin + 2, "D2", false},     {bus.data.pin + 3, "D3", false},
    {bus.data.pin + 4, "D4", false},     {bus.data.pin + 5, "D5", false},
    {bus.data.pin + 6, "D6", false},     {bus.data.pin + 7, "D7", false},
    {bus.rw.pin, "RW", false},           {bus.clock.pin, "PHI2", false},
    {bus.extSel.pin, "EXTSEL", true},    {bus.mpd.pin, "MPD", true},
    {bus.halt_.pin, "RDY", false},       {bus.irq_.pin, "IRQ", false},
    {bus.refresh_.pin, "REFRESH", true},
};
// The marker's pins (kPinList indexes): D0 PHI2 A14 A10 A6 A2 A1 A5.
constexpr int kMarker[] = {16, 25, 14, 10, 6, 2, 1, 5};

// The walk's timing (tools/board_selftest_check.py: the same numbers).
constexpr uint32_t kMarkerUs = 500, kGapUs = 200, kStepUs = 200, kDrivenUs = 100;

inline uint32_t inBits(int gpio) { return gpio < 32 ? REG_READ(GPIO_IN_REG) : REG_READ(GPIO_IN1_REG); }
inline bool readPin(int gpio) { return (inBits(gpio) >> (gpio & 31)) & 1; }

void setOut(int gpio, bool high)
{
    if (gpio < 32)
        REG_WRITE(high ? GPIO_OUT_W1TS_REG : GPIO_OUT_W1TC_REG, 1u << gpio);
    else
        REG_WRITE(high ? GPIO_OUT1_W1TS_REG : GPIO_OUT1_W1TC_REG, 1u << (gpio - 32));
}

void asInput(int gpio, gpio_pull_mode_t pull)
{
    gpio_set_direction(static_cast<gpio_num_t>(gpio), GPIO_MODE_INPUT);
    gpio_set_pull_mode(static_cast<gpio_num_t>(gpio), pull);
}

void asOutput(int gpio, bool high)
{
    setOut(gpio, high);
    gpio_set_pull_mode(static_cast<gpio_num_t>(gpio), GPIO_FLOATING);
    gpio_set_direction(static_cast<gpio_num_t>(gpio), GPIO_MODE_INPUT_OUTPUT);   // push-pull, readable
}

void allInputs(gpio_pull_mode_t pull)
{
    for (const TestPin &p : kPinList) asInput(p.gpio, pull);
}

void allOutputs(bool high)
{
    for (const TestPin &p : kPinList) asOutput(p.gpio, high);
}

// Every pin a plain GPIO (the IO_MUX function, its matrix output the
// GPIO_OUT bit), the weakest drive.
void claimPins()
{
    for (const TestPin &p : kPinList) {
        gpio_reset_pin(static_cast<gpio_num_t>(p.gpio));
        gpio_set_drive_capability(static_cast<gpio_num_t>(p.gpio), GPIO_DRIVE_CAP_0);
    }
    allInputs(GPIO_FLOATING);
}

// Edges on phi2 (an input, pulled down) over ms.
uint32_t phi2Edges(int ms)
{
    asInput(bus.clock.pin, GPIO_PULLDOWN_ONLY);
    esp_rom_delay_us(200);
    uint32_t edges = 0;
    bool last = readPin(bus.clock.pin);
    const uint32_t t0 = XTHAL_GET_CCOUNT();
    while (XTHAL_GET_CCOUNT() - t0 < 240000u * ms) {
        const bool now = readPin(bus.clock.pin);
        edges += now != last;
        last = now;
    }
    return edges;
}

void settle() { esp_rom_delay_us(100); }   // ~45k pulls against a few pF

char listBuf[256];
const char *names(uint32_t set)   // a set of kPinList indexes
{
    listBuf[0] = 0;
    for (int i = 0; i < kPins; ++i)
        if (set & (1u << i)) {
            strlcat(listBuf, " ", sizeof(listBuf));
            strlcat(listBuf, kPinList[i].name, sizeof(listBuf));
        }
    return listBuf[0] ? listBuf : " none";
}

// Part 1. Returns the problems found.
int testShorts(uint32_t &heldLow)
{
    int problems = 0;
    allInputs(GPIO_PULLUP_ONLY);
    settle();
    heldLow = 0;
    for (int i = 0; i < kPins; ++i)
        if (!readPin(kPinList[i].gpio)) heldLow |= 1u << i;
    if (heldLow) {
        LOG("BOARD_SELFTEST: pulled up, read low (shorted to GND, or held by what's attached):%s\n",
            names(heldLow));
        problems += __builtin_popcount(heldLow);
    }
    allInputs(GPIO_PULLDOWN_ONLY);
    settle();
    uint32_t heldHigh = 0;
    for (int i = 0; i < kPins; ++i)
        if (!kPinList[i].pulledUpElsewhere && readPin(kPinList[i].gpio)) heldHigh |= 1u << i;
    if (heldHigh) {
        LOG("BOARD_SELFTEST: pulled down, read high (shorted to a supply):%s\n", names(heldHigh));
        problems += __builtin_popcount(heldHigh);
    }
    // Each pin low among pull-ups: the ones that follow are shorted to it.
    // Pins already held low can't show it.
    uint32_t reported = 0;
    for (int i = 0; i < kPins; ++i) {
        if (heldLow & (1u << i)) continue;
        allInputs(GPIO_PULLUP_ONLY);
        asOutput(kPinList[i].gpio, false);
        settle();
        uint32_t follow = 0;
        for (int j = 0; j < kPins; ++j)
            if (j != i && !(heldLow & (1u << j)) && !readPin(kPinList[j].gpio)) follow |= 1u << j;
        if (follow && !(reported & (1u << i))) {
            LOG("BOARD_SELFTEST: SHORT: %s driven low pulls%s low\n", kPinList[i].name, names(follow));
            problems += 1;
            reported |= follow | (1u << i);
        }
    }
    allInputs(GPIO_FLOATING);
    return problems;
}

#if A8BB_SIDECAR
// Part 2: main's pin -> the Sidecar's GPIO on the same net.
struct SharedNet {
    int pinIndex;   // in kPinList
    int sidecarGpio;
};
const SharedNet kShared[] = {
    {25, 4},    // PHI2
    {24, 5},    // R/W
    {26, 6},    // extSel_
    {16, 7},    // D0
    {17, 15},   // D1
    {0, 16},    // A0
    {30, 17},   // refresh_
#if A8BB_DATA_LOW
    // Version 4: the serial flasher's lines (main's UART0, GPIO43/44) are MPD and PHI2.
    {27, 13},   // MPD (through R13: the serial flasher's RX)
    {25, 12},   // PHI2 (through R12: its TX, an input but in a flash)
#else
    {21, 13},   // D5 (through R13: the serial flasher's RX)
    {22, 12},   // D6 (through R12: its TX, an input but in a flash)
#endif
};
constexpr int kSharedN = sizeof(kShared) / sizeof(kShared[0]);

bool sidecarPins(uint32_t &in)
{
    Sidecar &sc = sidecarHost.sidecar();
    if (!sc.present() || sc.loopback()) return false;
    const SidecarResult r = sc.systemControl(0, 0, SidecarSampleAction::ReadPins, 0, 200000, nullptr, &in);
    return r == SidecarResult::Ok;
}

int testSidecarNets()
{
    uint32_t in;
    if (!sidecarPins(in)) {
        LOG("BOARD_SELFTEST: the Sidecar didn't answer ReadPins (no Sidecar, or one too old for it): "
            "the shared nets not checked\n");
        return 0;
    }
    int problems = 0;
    for (int phase = 0; phase < 2; ++phase) {
        const bool level = phase == 0;   // the net under test: high among lows, then low among highs
        for (int k = 0; k < kSharedN; ++k) {
            for (int m = 0; m < kSharedN; ++m)
                asOutput(kPinList[kShared[m].pinIndex].gpio, m == k ? level : !level);
            settle();
            if (!sidecarPins(in)) {
                LOG("BOARD_SELFTEST: the Sidecar stopped answering ReadPins\n");
                allInputs(GPIO_FLOATING);
                return problems + 1;
            }
            char wrong[160] = "";
            for (int m = 0; m < kSharedN; ++m) {
                const bool want = m == k ? level : !level;
                const bool got = (in >> kShared[m].sidecarGpio) & 1;
                if (got != want) {
                    char one[40];
                    snprintf(one, sizeof(one), " %s(GPIO%d)=%d", kPinList[kShared[m].pinIndex].name,
                             kShared[m].sidecarGpio, got);
                    strlcat(wrong, one, sizeof(wrong));
                }
            }
            if (wrong[0]) {
                LOG("BOARD_SELFTEST: SIDECAR NET: %s %s among %s: the Sidecar read%s\n",
                    kPinList[kShared[k].pinIndex].name, level ? "high" : "low", level ? "lows" : "highs", wrong);
                ++problems;
            }
        }
    }
    allInputs(GPIO_FLOATING);
    if (!problems)
        LOG("BOARD_SELFTEST: the Sidecar's %d shared nets follow main's pins, both polarities\n", kSharedN);
    return problems;
}
#endif

void waitUntil(uint32_t t0, uint32_t us)
{
    while (XTHAL_GET_CCOUNT() - t0 < 240u * us) {}
}

// Part 3: one walk cycle, interrupts off (~13 ms), all pins outputs.
void walkCycle()
{
    allOutputs(false);
    portDISABLE_INTERRUPTS();
    uint32_t t = 0;
    const uint32_t t0 = XTHAL_GET_CCOUNT();
    for (const int m : kMarker) setOut(kPinList[m].gpio, true);
    waitUntil(t0, t += kMarkerUs);
    for (const int m : kMarker) setOut(kPinList[m].gpio, false);
    waitUntil(t0, t += kGapUs);
    for (int i = 0; i < kPins; ++i) {   // each high among lows
        setOut(kPinList[i].gpio, true);
        waitUntil(t0, t + kDrivenUs);
        setOut(kPinList[i].gpio, false);
        waitUntil(t0, t += kStepUs);
    }
    for (int i = 0; i < kPins; ++i) setOut(kPinList[i].gpio, true);
    waitUntil(t0, t += kGapUs);
    for (int i = 0; i < kPins; ++i) {   // each low among highs
        setOut(kPinList[i].gpio, false);
        waitUntil(t0, t + kDrivenUs);
        setOut(kPinList[i].gpio, true);
        waitUntil(t0, t += kStepUs);
    }
    for (int i = 0; i < kPins; ++i) setOut(kPinList[i].gpio, false);
    waitUntil(t0, t += kGapUs);
    portENABLE_INTERRUPTS();
    allInputs(GPIO_FLOATING);
}

// Part 3b: the fast walk, at main's operating drive (the reset default,
// GPIO_DRIVE_CAP_2), for a 100 MHz capture (tools/board_selftest_check.py
// --fast): edges per pin at the connector, against the others, show a joint
// that only resists (a slow or late edge), and a pin that moves while
// another switches shows crosstalk or ground bounce. Its own marker (on the
// master's channels 0-15: 0110 0101 0101 0101 = complex:0:16:0xAAA6: REFRESH
// EXTSEL A12 A8 A4 A0 A3 A7 high), 20 us; then 4 us steps: each pin high
// for 2 us among lows, all high, each low for 2 us among highs, all low;
// then the groups toggled together, 4 times each (2 us high, 2 us low), the
// rest low: D0-D7, A0-A15, all 31. ~330 us, interrupts off, CCOUNT timing.
constexpr int kFastMarker[] = {30, 26, 12, 8, 4, 0, 3, 7};
constexpr uint32_t kFastMarkerNs = 20000, kFastStepNs = 4000, kFastDrivenNs = 2000, kFastToggles = 4;

inline void waitNs(uint32_t t0, uint32_t ns) { while (XTHAL_GET_CCOUNT() - t0 < ns * 6u / 25u) {} }   // 240 MHz

struct BankMask {
    uint32_t lo = 0, hi = 0;   // GPIO0-31, GPIO32-48
    void add(int gpio) { (gpio < 32 ? lo : hi) |= 1u << (gpio & 31); }
    void set(bool high) const
    {
        if (lo) REG_WRITE(high ? GPIO_OUT_W1TS_REG : GPIO_OUT_W1TC_REG, lo);
        if (hi) REG_WRITE(high ? GPIO_OUT1_W1TS_REG : GPIO_OUT1_W1TC_REG, hi);
    }
};

void fastCycle()
{
    BankMask all, data, addr, marker;
    for (int i = 0; i < kPins; ++i) {
        all.add(kPinList[i].gpio);
        if (i < 16) addr.add(kPinList[i].gpio);
        else if (i < 24) data.add(kPinList[i].gpio);
    }
    for (const int m : kFastMarker) marker.add(kPinList[m].gpio);
    for (const TestPin &p : kPinList)
        gpio_set_drive_capability(static_cast<gpio_num_t>(p.gpio), GPIO_DRIVE_CAP_2);
    allOutputs(false);
    portDISABLE_INTERRUPTS();
    uint32_t t = 0;
    const uint32_t t0 = XTHAL_GET_CCOUNT();
    marker.set(true);
    waitNs(t0, t += kFastMarkerNs);
    marker.set(false);
    waitNs(t0, t += kFastStepNs);
    for (int i = 0; i < kPins; ++i) {
        setOut(kPinList[i].gpio, true);
        waitNs(t0, t + kFastDrivenNs);
        setOut(kPinList[i].gpio, false);
        waitNs(t0, t += kFastStepNs);
    }
    all.set(true);
    waitNs(t0, t += kFastStepNs);
    for (int i = 0; i < kPins; ++i) {
        setOut(kPinList[i].gpio, false);
        waitNs(t0, t + kFastDrivenNs);
        setOut(kPinList[i].gpio, true);
        waitNs(t0, t += kFastStepNs);
    }
    all.set(false);
    waitNs(t0, t += kFastStepNs);
    for (const BankMask *g : {&data, &addr, &all}) {
        for (uint32_t k = 0; k < kFastToggles; ++k) {
            g->set(true);
            waitNs(t0, t + kFastDrivenNs);
            g->set(false);
            waitNs(t0, t += kFastStepNs);
        }
    }
    waitNs(t0, t += kFastStepNs);
    portENABLE_INTERRUPTS();
    allInputs(GPIO_FLOATING);
    for (const TestPin &p : kPinList)
        gpio_set_drive_capability(static_cast<gpio_num_t>(p.gpio), GPIO_DRIVE_CAP_0);
}

}  // namespace

void boardSelftestRun()
{
    LOG("BOARD_SELFTEST: %d bus pins, board version %d; the board must be OFF the Atari\n", kPins,
        A8BB_BOARD_VERSION);
    claimPins();
    const char *verdict = "FAIL";
    int problems = 0;
    const uint32_t edges = phi2Edges(50);
    if (edges > 4) {
        LOG("BOARD_SELFTEST: REFUSED: phi2 moves (%u edges in 50 ms): an Atari is running on this bus\n",
            (unsigned)edges);
        verdict = "REFUSED (phi2 moving)";
    } else {
        uint32_t heldLow = 0;
        problems += testShorts(heldLow);
        if (BOARD_SELFTEST == 1 && __builtin_popcount(heldLow) > 3) {
            LOG("BOARD_SELFTEST: REFUSED: %d pins held low: attached to an Atari (off) or a load; nothing "
                "driven high. Off the Atari, or -DBOARD_SELFTEST=2 for a fixture that pulls its inputs low\n",
                __builtin_popcount(heldLow));
            verdict = "REFUSED (pins held low: attached?)";
            problems = -1;
        }
        if (problems >= 0) {
#if A8BB_SIDECAR
            problems += testSidecarNets();
#endif
            LOG("BOARD_SELFTEST: internal checks: %d problem%s\n", problems, problems == 1 ? "" : "s");
            LOG("BOARD_SELFTEST: WALK for %d s: marker %u us (D0 PHI2 A14 A10 A6 A2 A1 A5 high; trigger complex:0:16:0x5559), gap %u us, "
                "%d steps of %u us (%u driven) each high among lows, gap, each low among highs, gap; order:",
                BOARD_SELFTEST_WALK_SEC, (unsigned)kMarkerUs, (unsigned)kGapUs, kPins, (unsigned)kStepUs,
                (unsigned)kDrivenUs);
            for (const TestPin &p : kPinList) LOG(" %s", p.name);
            LOG("\n");
            LOG("BOARD_SELFTEST: and after each, the FAST walk (operating drive; trigger complex:0:16:0xAAA6): "
                "marker %u ns, %u ns steps (%u driven), then D0-D7, A0-A15 and all toggled together %u times\n",
                (unsigned)kFastMarkerNs, (unsigned)kFastStepNs, (unsigned)kFastDrivenNs, (unsigned)kFastToggles);
            const uint32_t start = millis();
            uint32_t cycles = 0, lastNote = start;
            bool stopped = false;
            while (millis() - start < BOARD_SELFTEST_WALK_SEC * 1000u) {
                walkCycle();
                fastCycle();
                ++cycles;
                const uint32_t e = phi2Edges(20);
                if (e > 4) {
                    LOG("BOARD_SELFTEST: WALK STOPPED: phi2 moved between cycles (%u edges): an Atari?\n",
                        (unsigned)e);
                    stopped = true;
                    ++problems;
                    break;
                }
                if (millis() - lastNote > 5000) {   // keeps the link (and its watchdog) busy
                    lastNote = millis();
                    LOG("BOARD_SELFTEST: walk: %u cycles\n", (unsigned)cycles);
                }
                vTaskDelay(1);
            }
            LOG("BOARD_SELFTEST: walk %s after %u cycles\n", stopped ? "stopped" : "done", (unsigned)cycles);
            verdict = problems ? "FAIL" : "PASS (internal checks; the walk is judged by board_selftest_check.py)";
        }
    }
    allInputs(GPIO_FLOATING);
    LOG("BOARD_SELFTEST: %s\n", verdict);
    // DONE 0 whatever the verdict: a negative DONE expects a core dump to
    // follow (boot_sidecar.sh reads on for one). tools/board_selftest.sh
    // judges the BOARD_SELFTEST lines.
    LOG("DONE %-10.2f 0 board self-test: %s (%d problem%s)\n", millis() / 1000.0, verdict, problems < 0 ? 0 : problems,
        problems == 1 ? "" : "s");
    for (;;) {
#if A8BB_SIDECAR
        sidecarHost.pollDiagnostic();
#else
        vTaskDelay(100);
#endif
    }
}

#endif
