#pragma once 
#include <vector>
#include "esp_attr.h"
#include "sdkconfig.h"
#include "soc/gpio_reg.h"

using std::vector;

template<int n, int len=1> struct Pin {
   static constexpr int pin = n;
   static constexpr int bits = len;
   static constexpr int shift = pin & 31;
   static constexpr int mask = ((1 << bits) - 1) << shift;
   static constexpr int maskInverse = ~(((1 << bits) - 1) << shift);
#ifndef CSIM   // csim's GPIO registers are variables (csim.h), not addresses
   static constexpr int regRd = pin > 31 ? GPIO_IN1_REG : GPIO_IN_REG; 
   static constexpr int regWr = pin > 31 ? GPIO_OUT1_REG : GPIO_OUT_REG; 
#endif
};

using std::vector;
// Every bus GPIO, for setup loops. A constexpr array, not a std::vector: no
// static constructor or heap copy in each of the files that include this.
static constexpr int gpios[] = {
// GPIO0 PINS:
//
// +--Audio/Unused (v2: link TX)             +-- board v1: A14 A15 R/W;
// | +--- ADDR 0-13                          |   board v2: R/W A14 A15
// | |                                       |        +-- Sidecar link RX (was READY)
// | |                                       |        |  +-- Refresh
// | |                                       |        |  | 
   0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,      15,16,17,18,21,

// GPIO1 PINS:                          
//    
// +--HALT_ output                                     
// |   +-Clock                          +--MPD out  
// |   |   +-IRQ_ output                |  +-- ext sel out   
// |   |   |    +--DATA 0-7             |  |  
// |   |   |    |                       |  |    
// V   V   V    V  +  +  +  +  +  +  +  V  V    
   35, 36, 37, 38,39,40,41,42,43,44,45,46,47/*,48*/
};

// The Atari refresh_ input: CONFIG_A8BB_REFRESH_GPIO (Kconfig), GPIO21 in
// every build (Sidecar builds too: their link RX is GPIO18 now); 0 = none.
// 19 (main's USB D-, the pad turned off at boot) was the Sidecar builds'
// spot while the link RX had GPIO21, and still works if set. HAVE_REFRESH
// gates every use of bus.refresh_. -DNO_REFRESH=1 (bench) drops refresh_ in
// any build.
#if CONFIG_A8BB_REFRESH_GPIO > 0 && !defined(NO_REFRESH)
#define HAVE_REFRESH 1
#endif
// GPIO19_IN_USE: main uses GPIO19 (USB D-), so its USB-Serial-JTAG pad is
// turned off at boot and the USJ driver is never installed: IDF's
// usb_serial_jtag_driver_install() turns the pads back on (found on .6:
// the pin never received). No USB console input then (handleSerialInput()).
#if defined(HAVE_REFRESH) && CONFIG_A8BB_REFRESH_GPIO == 19
#define GPIO19_IN_USE 1
#endif
#if A8BB_SIDECAR && CONFIG_A8BB_REFRESH_GPIO == 18
#error "refresh_ on GPIO18 collides with the Sidecar link's RX: A8BB_REFRESH_GPIO"
#endif

// The main board's version (CMake -DBOARD_VERSION=1|2|3, main/CMakeLists.txt,
// which defines A8BB_BOARD_VERSION; csim: BOARD_VERSION=2): where R/W and
// A14-A15 sit. The default, nothing given, is version 1.
#ifndef A8BB_BOARD_VERSION
#define A8BB_BOARD_VERSION 1
#endif
#if A8BB_BOARD_VERSION != 1 && A8BB_BOARD_VERSION != 2 && A8BB_BOARD_VERSION != 3
#error "A8BB_BOARD_VERSION: 1, 2 or 3"
#endif
// Version 3: PCBWay's bare-module boards (hardware/sidecar_pcb_xl, REV
// 6d0de9f6, 2026-12): version 2's pin map; a version of its own for its
// defaults (the i2slink's rate: top-level CMakeLists.txt).
#define A8BB_PINMAP_V2 (A8BB_BOARD_VERSION >= 2)
// Version 1 (the test pool's boards today): A0-A15 on GPIO1-16, R/W on
// GPIO17. Version 2 (the re-spin: hardware/espBusBangSidecar and
// sidecar_pcb_xl): R/W on GPIO15, between A13 and A14, so it sits
// right above A8-A13 and core 1 takes the page's table index (page in block,
// PAGESEL_RD) with one extract (core1.cpp). The address is addrLo (A0-A13)
// and addrHi (A14-A15): use r0ToAddr()/addrToR0() (below), not a shift.
#if A8BB_BOARD_VERSION == 3
#define A8BB_BOARD_NAME "3 (the SMD XL board: version 2's pins)"
#elif A8BB_BOARD_VERSION == 2
#define A8BB_BOARD_NAME "2 (R/W on GPIO15)"
#else
#define A8BB_BOARD_NAME "1 (R/W on GPIO17)"
#endif

static const DRAM_ATTR struct BusPins {
   // GPIO0 pins, primarily input 
   static const Pin<36>     clock; 
   static const Pin<1,14>  addrLo;   // A0-A13
#if A8BB_PINMAP_V2
   static const Pin<15>    rw;
   static const Pin<16,2>  addrHi;   // A14-A15
#else
   static const Pin<15,2>  addrHi;   // A14-A15
   static const Pin<17>    rw;
#endif
   // GPIO18 was READY (extDecode, never used): the Sidecar link's RX now.
#ifdef HAVE_REFRESH
   static const Pin<CONFIG_A8BB_REFRESH_GPIO> refresh_; // active low 
#endif
   // GPIO1 pins, primarily output 
   static const Pin<35>    halt_;    // active low 
   static const Pin<38, 8> data;
   static const Pin<46>    mpd;
   static const Pin<47>    extSel;
   static const Pin<37>    irq_;     // active low 
   // Stand-ins, not pins we use: their GPIO_ENABLE1 bits stand for extSel_
   // and mpd_ in the MMU's ctrl[] words (see below), which core 1 also
   // writes to its dedicated outputs. GPIO33/34 are real pads on the chip,
   // unconnected on main's quad-PSRAM modules (N8R2); with octal PSRAM they
   // are PSRAM data lines (#error below).
   static const Pin<33>    ctrlExtSel;
   static const Pin<34>    ctrlMpd;
} bus;

// The address lines in r0 (GPIO_IN), and conversions both ways. constexpr,
// so pre-shifted constants (bmon triggers, csim) cost nothing. On board
// version 1 addrHi follows addrLo, so r0ToAddr() is one shift and mask.
static constexpr uint32_t r0AddrMask = uint32_t(bus.addrLo.mask) | uint32_t(bus.addrHi.mask);
static constexpr bool addrContiguous = bus.addrHi.shift == bus.addrLo.shift + bus.addrLo.bits;
static constexpr __attribute__((always_inline)) inline uint16_t r0ToAddr(uint32_t r0) {
    if constexpr (addrContiguous)
        return uint16_t((r0 & r0AddrMask) >> bus.addrLo.shift);
    else
        return uint16_t(((r0 & bus.addrLo.mask) >> bus.addrLo.shift)
                        | (((r0 & bus.addrHi.mask) >> bus.addrHi.shift) << bus.addrLo.bits));
}
static constexpr __attribute__((always_inline)) inline uint32_t addrToR0(uint16_t addr) {
    return ((uint32_t(addr) & ((1U << bus.addrLo.bits) - 1)) << bus.addrLo.shift)
           | ((uint32_t(addr) >> bus.addrLo.bits) << bus.addrHi.shift);
}
// The GPIO of address bit n (0-15), for setup loops.
static constexpr inline int addrBitPin(int n) {
    return n < bus.addrLo.bits ? bus.addrLo.pin + n : bus.addrHi.pin + (n - bus.addrLo.bits);
}
static_assert(bus.addrLo.bits + bus.addrHi.bits == 16, "16 address lines");
static_assert(r0ToAddr(addrToR0(0xd5b9)) == 0xd5b9 && r0ToAddr(addrToR0(0x4000)) == 0x4000,
              "r0ToAddr/addrToR0 round trip");
static_assert((r0AddrMask & bus.rw.mask) == 0, "R/W isn't an address line");

// GPIO48 is shared: the status LED when free; the profiling pin core 1
// drives in PROFILE_MODE=PIN (PROFILE_GPIO_PIN_OUTPUT); or the Sidecar link's
// BCLK (A8BB_SIDECAR). PROFILE_MODE=GPIO only samples it as an input
// (the LED stays off so nothing drives it), so it works with the Sidecar.
// LEGACY profiling doesn't use it.
#if A8BB_SIDECAR && defined(PROFILE_GPIO_PIN_OUTPUT)
#error "PROFILE_MODE=PIN (drives GPIO48) can't be used with A8BB_SIDECAR"
#endif
// No status LED on board version 1 either (since 2026-11-27; was
// SLED_TEST's rule): there GPIO48 is R1 to the Atari's RESET, and main may
// boot under a running 6502 (a reboot's parked one) under setup() and the
// cold handler's blinks.
#if A8BB_SIDECAR || defined(PROFILE_GPIO_SAMPLE) || A8BB_BOARD_VERSION == 1
DRAM_ATTR static const int ledPin = -1;
#define HAS_STATUS_LED 0
#else
DRAM_ATTR static const int ledPin = 48;
#define HAS_STATUS_LED 1
#endif
DRAM_ATTR static const int profPin = 48;

#if A8BB_SIDECAR
// Host pins for the Sidecar link (see main/sidecarHost.h). BCLK takes GPIO48
// (above). CSIM wires virtual numbers to the Sidecar's pins instead.
//
// Hardware: host GPIO0 (TX) -> Sidecar GPIO9, Sidecar GPIO46 -> host GPIO18
// (RX), host GPIO48 BCLK -> Sidecar GPIO10; the host drives BCLK (pin
// choices: sidecar/main/sidecarApp.cpp). The carrier and XL boards hard-wire
// RX to GPIO18; on the test pool's espBusBang boards GPIO18 is a READY input
// nothing in the firmware uses (the Atari side must not drive it). TX:
// - GPIO0 (TX) is routed to the PBI bus audio input, and is a strapping pin.
//   The line's loading keeps loopback from ever locking on at least one test
//   pool board (miner6 board 5). Future revisions isolate GPIO0; any Atari
//   audio input would come from the Sidecar, which has free pins.
static const int sidecarBclkPin = 48;
#ifdef CSIM
static const int sidecarTxPin = 100, sidecarRxPin = 101;
#else
static const int sidecarTxPin = 0, sidecarRxPin = 18;
#endif
#endif

// extSel_ and mpd_ come from core 1's dedicated GPIO outputs (channels
// bus.ctrlExtSel.shift and bus.ctrlMpd.shift, i.e. 1 and 2), not from their
// GPIO_ENABLE1 bits like the other bus pins: an APB store's pin edge lands
// ~25 ticks after it, and both lines are sampled at phi2's rising edge
// (30-50 ns setup). The pads are open drain with their output enables left
// on, and the GPIO matrix inverts the channels: 1 pulls the line low
// (asserted), 0 leaves it to the pull-up. Core 0's setup is in main.cpp;
// core 1 drives them in core1.cpp. Channel 0 is the profile pin.
//
// In an L1Block::ctrl[] word (the pin-enable mask core 1 writes to
// GPIO_ENABLE1_W1TS each cycle) they are bus.ctrlExtSel and bus.ctrlMpd:
// GPIO33's and GPIO34's enable bits, not the pins' own. Those pads exist on
// the ESP32-S3 chip but go nowhere on main's modules (quad PSRAM, N8R2:
// octal PSRAM would use GPIO33-37 for its data, #error below), so enabling
// them drives an unconnected pad, and their ENABLE1 bits 1 and 2 are
// exactly the two channels.
//
// The invariants this double use rests on, and what checks each:
//  - Ctrl words carry only data, extSel_/mpd_ (bits 1/2), halt_, irq_:
//    never bit 0 (GPIO32, a flash/PSRAM bus pad; channel 0, the profile
//    pin), PHI2's bit (GPIO36: bit 4; on board version 4, GPIO44), nor the
//    extSel_/mpd_ pads' own enable bits.
//    mmuCheckCtrlWords() (mmu.cpp), before core 1 starts: an MMU ERROR and
//    abort().
//  - Only extSel_, mpd_, halt_ (HALT_DEDIC) and the profile pin (PIN mode)
//    are routed to core 1's channels: irq_ and D0/D1 write junk to channels
//    5/6/7 every cycle. checkCore1ChannelRoutes() (main.cpp), before core 1
//    starts: an error and abort().
//  - GPIO33-35's enables reach no live pad: quad PSRAM (#error below).
//  - &core1Hot's low byte is 0 (HALT_DEDIC's release): static_assert in
//    core1.cpp.
#if !defined(CSIM) && defined(CONFIG_SPIRAM_MODE_OCT)
#error "main needs quad PSRAM: with octal PSRAM GPIO33-37 are PSRAM data lines, and the ctrl words enable GPIO33/34(/35) as stand-ins"
#endif Core 1 asserts both lines with one ee.wr_mask_gpio_out of the
// ctrl word as value and mask: it sets the channels whose bits are set and
// leaves the rest. The word's other bits only reach channels routed to no
// pin (halt_: 3, D0/D1: 6/7); bit 0 (channel 0, the profile pin) is
// GPIO32's, never used.
//
// -DHALT_DEDIC=1 (2026-12-11; the default since 2026-12-13, -DHALT_DEDIC=0
// for the old APB path): halt_ from core 1's dedicated
// channel 3 too. halt_'s own GPIO_ENABLE1 bit (GPIO35: bit 3) already is
// channel 3's position, so extSelAssert()'s write of a halting page's ctrl
// word sets it at P2, with extSel_: RDY then falls ~100 ns before PHI2's
// rise instead of 0-39 ns (the APB store's late edge, inside the NMOS
// 6502's RDY setup time). The pad is routed to the channel, inverted, with
// OEN_SEL=0: its output enable comes from the channel's signal, not from
// its GPIO_ENABLE1 bit, which the ctrl words (W1TS) and pinReleaseMask
// (W1TC) keep toggling and which then does nothing (as the pad's
// GPIO_OUT1 bit). The release is core 1's too: each cycle's head writes
// the previous cycle's pinReleaseMask to the channels as a mask with value
// 0 (in place of extSelRelease()'s fixed clear of channels 1 and 2), so
// pinReleaseMask carries extSel_'s and mpd_'s ctrl bits always (their W1TC
// clears the enables of padless GPIO33/34: nothing) and halt_'s when core
// 0 releases it. The rest of it reaches unrouted channels (irq_: 5, D0/D1:
// 6/7) or none. Core 0 still never drives the pin while core 1 runs.
// The bits doing double duty, all of them (static_asserts below):
//  - ctrl word bits 1/2/3: GPIO33/34/35's ENABLE1 bits (written by W1TS)
//    and channels 1/2/3, extSel_/mpd_/halt_ (written by ee.wr_mask_gpio_out);
//    33 and 34 have no pads, 35 is halt_'s own pad but OEN_SEL=0 cuts its
//    enable bit off.
//  - pinReleaseMask: the W1TC mask (data, irq_) and the channels' release
//    mask (bits 1-3), a cycle later; bits 5-7 reach unrouted channels.
//  - &core1Hot's low byte as the release's 0 (core1.cpp, with the loop's
//    other register economies).
#if !defined(HALT_DEDIC) || HALT_DEDIC
#define A8BB_HALT_DEDIC 1
static_assert(bus.halt_.shift == 3, "halt_'s ctrl bit must be dedicated channel 3");
static_assert(((bus.data.mask | bus.irq_.mask) & (1 | bus.ctrlExtSel.mask | bus.ctrlMpd.mask | bus.halt_.mask)) == 0,
              "pinReleaseMask's other bits would reach a routed channel");
#else
#define A8BB_HALT_DEDIC 0
#endif
static_assert(bus.ctrlExtSel.shift == 1 && bus.ctrlMpd.shift == 2,
              "extSel_'s and mpd_'s ctrl bits must be dedicated channels 1 and 2");
static_assert(((bus.data.mask | bus.halt_.mask | bus.irq_.mask)
               & (1 | bus.ctrlExtSel.mask | bus.ctrlMpd.mask)) == 0,
              "a ctrl bit would reach the profile pin's or extSel_/mpd_'s channel");
