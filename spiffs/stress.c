#include <stdio.h>
#include <stdint.h>
#include <atari.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include "cartridge.h"

CART_DEFINE_BANK_PROBE(0)
CART_DEFINE_BANK_PROBE(1)
CART_DEFINE_BANK_PROBE(2)
CART_DEFINE_BANK_PROBE(3)
CART_DEFINE_BANK_PROBE(4)
CART_DEFINE_BANK_PROBE(5)
CART_DEFINE_BANK_PROBE(6)
CART_DEFINE_BANK_PROBE(7)
#if CART_BANK_COUNT > 8
CART_DEFINE_BANK_PROBE(8)
CART_DEFINE_BANK_PROBE(9)
CART_DEFINE_BANK_PROBE(10)
CART_DEFINE_BANK_PROBE(11)
CART_DEFINE_BANK_PROBE(12)
CART_DEFINE_BANK_PROBE(13)
CART_DEFINE_BANK_PROBE(14)
CART_DEFINE_BANK_PROBE(15)
#endif

CART_FIXED void resetWdt() {
    *watchdog = 0xde;
}

// this seems very marginal, some bankStress() calls failed with 199
// #define ASM_DELAY() "sta $e000 \n nop\n nop\n" //nop\nnop\nnop\nnop\n"

//#define ASM_DELAY() "inc $81\n nop\n"
//sta $e000 \n nop\n nop\n" //nop\nnop\nnop\nnop\n"
//#define ASM_DELAY() "nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n"
#define ASM_DELAY() ""
#define DELAY() delay()

static inline void delay() { 
     __attribute__((leaf)) asm volatile(
       "nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n"
     );
}

// Self-contained tests (no libc, nothing the compiler might turn into a
// call: copies and loops through volatile pointers) live in a bank of their
// own on AtariMax, where bank 0 is full and is switched out while they run.
#ifdef STRESS_MEGACART
#define ST_CODE
#define ST_CALL(function) (function)()
#else
#define ST_CODE CART_BANK(4)
#define ST_CALL(function) CART_CALL(4, (function))
#endif

static volatile uint8_t remaining;
#define TEST_LOCATION "$7000"


ST_CODE uint8_t bankStress(uint8_t count) {
    __attribute__((leaf)) asm volatile(

        // TODO: write loop count into "remaining" global
        "sta %1     \n\t"
        "ldy #$e7   \n\t"  // portb mask for bank 2

        // IDEA - switch as fast as possible between two banks, in a single byte
        // read/verify sequence.  Pre-load data values for bank 1 in X and bank 2 in Y. 
        // Read them back into X and Y for comparison after the switching to ensure the 
        // fastest possible bank switching sequence.  
".LOOP%=:\n\t"
        "ldx #$e3   \n\t"  // portb mask for bank 1
        "lda #$01   \n\t"  
        "stx $d301  \n\t"  // switch to bank 1 and write #1
        ASM_DELAY() 
        "sta "TEST_LOCATION"  \n\t"  
        "sty $d301  \n\t"  // switch to bank 2 and write #2
        ASM_DELAY() 
        "eor #$03   \n\t"
        "sta "TEST_LOCATION"  \n\t"  
        "stx $d301  \n\t"  // load bank 1 value into A
        ASM_DELAY() 
        "lda "TEST_LOCATION" \n\t"
        "sty $d301  \n\t"  // load bank 2 value into X
        ASM_DELAY() 
        "ldx "TEST_LOCATION"  \n\t"

        // compare A and X with expected values, branch to ERR1 and exit the function on fail 
        "cmp #$01       \n\t"
        "bne .RETURN%=    \n\t"
        "txa            \n\t"
        "cmp #$02       \n\t"
        "bne .RETURN%=    \n\t"

        // Round 2, same thing but writing values of 5 and 6
        "ldx #$e3   \n\t"
//        "ldy #$87   \n\t"  // unchanged from being set above 
        "lda #$05   \n\t"  
        "stx $d301  \n\t"  // switch to bank 1 and write #5 
        ASM_DELAY() 
        "sta "TEST_LOCATION" \n\t"  
        "sty $d301  \n\t"  // switch to bank 2 and write #6
        ASM_DELAY() 
        "eor #$03   \n\t"
        "sta "TEST_LOCATION"  \n\t"  
        "stx $d301  \n\t"  // load bank 1 value into A
        ASM_DELAY() 
        "lda "TEST_LOCATION"  \n\t"
        "sty $d301  \n\t"  // load bank 2 value into X
        ASM_DELAY() 
        "ldx "TEST_LOCATION"  \n\t"

        // compare A and X with expected values, branch to ERR1 and exit the function on fail 
        "cmp #$05       \n\t"
        "bne .RETURN%=    \n\t"
        "txa            \n\t"
        "cmp #$06       \n\t"
        "bne .RETURN%=    \n\t"

        // loop using global memory location
        "dec %1         \n\t"
        "beq .RETURN%=  \n\t"
        "jmp .LOOP%=    \n\t"
".RETURN%=:             \n\t"
        "lda #$ff       \n\t"  // restore portb 
        "sta $d301      \n\t"
        "lda %1         \n\t"  // return value is number if iterations remaining

        : "+a"(count), "+m"(remaining)
        :
        : "p", "memory", "x", "y"
    );
    return count /* TODO: count is now error count */;
}

long cartBankErrors = 0;
CART_BANK(1) void testCartBank(int totalCalls) {
    for (uint8_t bank = 0; bank < CART_BANK_COUNT; ++bank) {
      cartBankCalls[bank] = 0;
    }
    for (uint16_t call = 0; call < totalCalls; ++call) {
      CART_CALL_BANK(0);
      CART_CALL_BANK(1);
      CART_CALL_BANK(2);
      CART_CALL_BANK(3);
      CART_CALL_BANK(4);
      CART_CALL_BANK(5);
      CART_CALL_BANK(6);
      CART_CALL_BANK(7);
#if CART_BANK_COUNT > 8
      CART_CALL_BANK(8);
      CART_CALL_BANK(9);
      CART_CALL_BANK(10);
      CART_CALL_BANK(11);
      CART_CALL_BANK(12);
      CART_CALL_BANK(13);
      CART_CALL_BANK(14);
      CART_CALL_BANK(15);
#endif
      resetWdt();
    }

    for (uint8_t bank = 0; bank < CART_BANK_COUNT; ++bank) {
      if (cartBankCalls[bank] != totalCalls) {
        ++cartBankErrors;
      }
    }
}

// Per round: every bank called this many times (CART_CALLS_PER_REPORT, 1800,
// took a couple of seconds a round).
#define CART_CALLS_PER_ROUND 200
CART_BANK(1) void testCartBankBanked(void) {
    testCartBank(CART_CALLS_PER_ROUND);
}

long osErrors = 0;
CART_BANK(1) void testOs(int count) {
    uint8_t origC000 = *osrom;
    // TODO - antic still tries to access the default character set and puts garbage on the screen
    // need to copy the default character set someplace else

        for (long n = 0; n < count; n++) {
            uint8_t osC000 = *osrom;
            __asm("sei");
            *nmien = 0;
            *portb = 0xfe; // turn OS off
            uint8_t noC000 = *osrom;
            if (n > 0 && noC000 != 0xee) osErrors++;
            *osrom = 0xee;
            *portb = 0xff; // turn OS on
            __asm("cli");
            *nmien = 192;
            *osrom = 0x11; // ROM write should be ignored
            osC000 = *osrom;
            if (osC000 != origC000) osErrors++;
            //for(int delay = 0; delay < 10000; delay++) {} // add delay for 130XE with no READY halt
            resetWdt();
        }
}

CART_BANK(1) void testOsBanked(void) {
    testOs(200);
}

struct {
    uint8_t map[32];
    const char *name;
} layouts[] = { {{
    0x00,0x01,0x02,0x03,                  
    0xba,0xba,0xba,0xba,                  
    0x00,0x01,0x02,0x03,                  
    0xba,0xba,0xba,0xba,                  
    0x00,0x01,0x02,0x03,                  
    0xba,0xba,0xba,0xba,                  
    0x00,0x01,0x02,0x03,                  
    0xba,0xba,0xba,0xba,                  
}, "XE"}, {{
    0x00,0x01,0x02,0x03,                  
    0xba,0xba,0xba,0xba,                  
    0x08,0x09,0x0a,0x0b,                  
    0xba,0xba,0xba,0xba,                  
    0x10,0x11,0x12,0x13,                  
    0xba,0xba,0xba,0xba,                  
    0x18,0x19,0x1a,0x1b,                  
    0xba,0xba,0xba,0xba,                  
}, "RAMBO256"}, {{
    0xba, 0xba, 0xba, 0xba,
    0xba, 0xba, 0xba, 0xba,
    0x08, 0x09, 0x0a, 0x0b,
    0xba, 0xba, 0xba, 0xba,
    0x10, 0x11, 0x12, 0x13,
    0xba, 0xba, 0xba, 0xba,
    0x18, 0x19, 0x1a, 0x1b,
    0xba, 0xba, 0xba, 0xba,
}, "RAMBO192"},
};

long memErrors = 0, swapErrors = 0;
uint8_t observedMap[32] = {};
int8_t bankType = -1;

uint8_t swapResult;
ST_CODE void bankStressRound(void) { swapResult = bankStress(255); }

ST_CODE void probeExtMem(void) { 
    //printf("Probed extMem:\n");
    for(int i = 31; i >= 0; i--) {
        *portb = 0xff;
        DELAY();
        *extended_ram = 0xba;
        *portb = 0x83 | (i << 2);
        DELAY();
        *extended_ram = i;
    }
    *portb = 0xff;
    DELAY();
    *extended_ram = 0xba;

    for(uint8_t i = 0; i < 32; i++) {
        *portb = 0x83 | (i << 2);
        DELAY();
        uint8_t got = *extended_ram;;
        *portb = 0xff;
        //printf("%02x:%02x ", i, got);
        //printf("0x%02x,", got);
        //if ((i & 3) == 3) printf("\n");
        observedMap[i] = got;
    }

    for(int s = 0; s < sizeof(layouts) / sizeof(layouts[0]); s++) { 
        for(int i = 0; i < 32; i++) {
            if (layouts[s].map[i] != observedMap[i])
                break;
            if (i == 31) {
                bankType = s;
                return;
            }
        }
    }
}

// ===========================================================================
// Bank tests (formerly banktest.c): does a bank switch reach the very next
// bus cycle?
//
// On the Atari, a PORTB write switches the extended-memory bank, a $D5xx
// access the cartridge bank, and a $D1FF write the PBI ROM at $D800, in time
// for the very next cycle. The board maps PORTB and $D1FF before each
// cycle's address read and the AtariMax $D5xx select in the write cycle
// itself, so those should pass. MegaCart (bank = the data written to
// $D500) is one cycle late on the board: the bank is picked up by the cycle
// after the write (core1.cpp), so a switch falling straight into the window
// misses there; one with a NOP before the window should hit.
//
// The only read that directly follows a write is the next opcode fetch, so
// each test switches with an STA in the last bytes before the banked window
// and falls through into it:
//
//   ext:  $3FFD  STA $D301          falls into $4000
//   cart: $9FFD  STA $D500+B        falls into $A000   (AtariMax)
//         LDA #B / STA $D500, then the probe byte, inside banks 2 and 3
//         (MegaCart; see btMcExact). A +1 variant puts a NOP between: its
//         opcode fetch picks up the bank, its second cycle re-reads the
//         next byte, and the probe's fetch comes after.
//   pbi:  $D7FD  STA $D1FF          falls into $D800
//
// $D7FD is PBI device space, where the board keeps 512 bytes of RAM
// ($D600-$D7FF, main/mmu.cpp); nothing else answers there. For the PBI test
// the OS ROM is off, so the deselected $D800 is RAM (bank A); the selected
// one is the board's PBI ROM, whose unused checksum bytes ($D800-$D801) hold
// the probe while it runs (bank B).
//
// Bank A has RTS at the window's first byte; bank B has INX, RTS. Each
// iteration selects A the ordinary way, then JSRs to the switch, which
// selects B. If the opcode fetch at the window sees B, X counts it; if it
// still sees A, it returns without counting. Only that first byte tells the
// banks apart: by the next read the board has caught up.
//
// The loops run from RAM (the cartridge test switches the program's own
// bank out) with IRQs and NMIs off. ANTIC DMA stays on: a DMA read between
// the STA and the fetch can let the board catch up by luck, so a miss is
// proof of a late switch, but a clean count from the board alone is not
// proof of a fix. Run with DMA off (SDMCTL) for that. Before each test, a
// calibration selects each bank with time to settle and calls the window,
// to check that the seeding took.
//
// basic (AtariMax only): disabling BASIC with STA PORTB at $9FFD falls into
// $A000, where the RAM under BASIC holds RTS: the correct path just returns.
// A late board fetches BASIC ROM's first opcode instead (Atari BASIC: LDA
// $CA; Altirra BASIC: LDX $08). By the next read it has caught up, so the
// operand and what follows come from RAM, seeded to reach JMP basicMiss,
// which counts the miss in memory and returns through the loop's JSR. Only
// the disable direction can be tested: a correct enable would run BASIC.
// The test runs from RAM with the cartridge off, and a startup probe of
// BASIC's opcode picks the seeds. Each enable is followed by a read outside
// $A000-$BFFF, so a late board never drives its RAM over the enabled ROM.
// Skipped on MegaCart: no $D500 value switches it off on both the board
// (cartBanks[$D500 & 0x1f], 8 and up map RAM) and a real cart (bit 7).
//
// Layout. AtariMax maps one 8 KB bank at $A000 at a time, so this code and
// its tables live in bank 1 (BT_CODE, BT_RODATA) and may call nothing in
// bank 0: no libc, and nothing the compiler might turn into a call (no
// memcpy-able loops: copies go through volatile pointers). Its stubs return
// the cartridge to bank 1 (BT_HOME). Its cart stubs sit just below the
// window ($9Exx-$9Fxx), where the screen was: btMoveScreen() lowers RAMTOP
// by 2 KB first. Only 2 KB: the C stack starts at the old MEMTOP, just below
// the old screen, and keeps the 1 KB between. Its probes are the first byte
// of cartridge banks 2 and 3. MegaCart's 16 KB bank 0 has room, so there
// everything stays in bank 0, its cart stubs sit beside the others below
// $4000, and the screen stays put. stress's own bankN_probe()s are only
// linked when testCartBank() is; calibration would catch a misplaced probe.

#define BT_ITERATIONS 200          // per test per round; X counts up to it

#ifdef STRESS_MEGACART
#define BT_CODE
#define BT_RODATA
#define BT_HOME 0                  // the cartridge bank this code runs in
#define BT_CART_LOOP    0x3f40
#define BT_CART_CAL     0x3f60
#define BT_CART_SCRATCH 0x3f80
#define BT_HAVE_BASIC 0
#define BT_MOVE_SCREEN 0           // the stubs sit below $4000, clear of it
#else
#define BT_CODE CART_BANK(1)
#define BT_RODATA __attribute__((section(".bank1.rodata")))
#define BT_HOME 1
#define BT_RAMTOP 0x98
#define BT_CART_LOOP    0x9f00
#define BT_CART_CAL     0x9f40
#define BT_CART_SCRATCH 0x9f80
#define BT_CART_SWITCH  0x9ffd
#define BT_HAVE_BASIC 1
#define BT_MOVE_SCREEN 1
#endif

// Extended memory: two RAMBO256/130XE banks (bit 4 low: CPU sees the bank).
#define BT_PORTB_A 0xe3
#define BT_PORTB_B 0xe7
#define BT_PORTB_MAIN 0xff
// Cartridge banks 2 and 3 hold the probes.
#define BT_CART_A 2
#define BT_CART_B 3
// PBI: deselected (A) and this board's device bit (B, PDEVNUM in asmDefs.h).
#define BT_PBI_A 0x00
#define BT_PBI_B 0x02
#define BT_PORTB_OS_OFF 0xfe
// BASIC: on (bit 1 low); off is BT_PORTB_MAIN (the RAM under it).
#define BT_PORTB_BASIC_ON 0xfd

#define BT_EXT_LOOP   0x3f00
#define BT_PBI_LOOP   0x3f20
#define BT_EXT_SWITCH 0x3ffd
#define BT_PBI_SWITCH 0xd7fd
#define BT_BASIC_LOOP  0x9e00
#define BT_BASIC_MISS_HANDLER 0x9e5d
#define BT_BASIC_PROBE 0x9e80
#define BT_BASIC_MISS  0x9f90      // 16-bit miss count, bumped by the handler
#define BT_BASIC_SAVEY 0x9f93
#define BT_BASIC_CALOFF 0x9f94     // $A000 with BASIC off: the seeded RTS
#define BT_BASIC_CALON 0x9f95      // $A000 with BASIC on: BASIC's opcode
#define BT_BASIC_OPCODE 0x9f96     // the startup probe's reading of it

// From bank 0: AtariMax through the bank trampoline, MegaCart directly.
#ifdef STRESS_MEGACART
#define BT_CALL(function) (function)()
#else
#define BT_CALL(function) CART_CALL(BT_HOME, (function))
#endif

#define BT_STR2(x) #x
#define BT_STR(x) BT_STR2(x)

#ifdef STRESS_MEGACART
// MegaCart: the toolchain copies bank 0's program to the start of every bank
// (so code survives a switch), and a bank's own sections follow it. So the
// switch itself sits in banks 2 and 3, at the same offset in each: the RAM
// loop selects bank 2 (A) and calls the preamble, LDA #3 / STA $D500; the
// fetch right after shows which bank is mapped: A returns, B counts in X.
// Two blocks: exact (the probe byte straight after the STA) and +1 (a NOP
// first: its fetch picks up the bank, and the probe comes a cycle later).
// btMcExact/btMcNop are bank 2's; bank 3 has the same layout. "R": nothing
// calls them by name.
__asm__(".section .bank2,\"axR\",@progbits\n"
        ".globl btMcExact\nbtMcExact:\n\tlda #3\n\tsta 0xd500\n\trts\n\tnop\n"
        ".globl btMcNop\nbtMcNop:\n\tlda #3\n\tsta 0xd500\n\tnop\n\trts\n\tnop\n"
        ".section .bank3,\"axR\",@progbits\n"
        "\tlda #3\n\tsta 0xd500\n\tinx\n\trts\n"
        "\tlda #3\n\tsta 0xd500\n\tnop\n\tinx\n\trts\n"
        ".text\n");
extern const uint8_t btMcExact[], btMcNop[];
#define BT_MC_EXACT_PROBE 5        // offset of the probe byte in each block
#define BT_MC_NOP_PROBE 6
#else
// AtariMax: the cartridge probes are the first byte of banks 2 (A: return
// at once) and 3 (B: count in X first). "R": nothing calls them by name.
__asm__(".section .bank2,\"axR\",@progbits\n"
        "cartProbeA:\n\trts\n"
        ".section .bank3,\"axR\",@progbits\n"
        "cartProbeB:\n\tinx\n\trts\n"
        ".text\n");
#endif

static volatile uint8_t * const btExtWin = (volatile uint8_t *)0x4000;
static volatile uint8_t * const btPbiWin = (volatile uint8_t *)0xd800;
static volatile uint8_t * const btRam = (volatile uint8_t *)0;

// $3F00, entered with X = 0 and Y = BT_ITERATIONS.
BT_RODATA static const uint8_t btExtLoop[] = {
    0xa9, BT_PORTB_A,       // 3F00  lda #PORTB_A
    0x8d, 0x01, 0xd3,       // 3F02  sta PORTB       select A
    0xa9, BT_PORTB_B,       // 3F05  lda #PORTB_B
    0x20, 0xfd, 0x3f,       // 3F07  jsr $3FFD       select B, fall into $4000
    0x88,                   // 3F0A  dey
    0xd0, 0xf3,             // 3F0B  bne $3F00
    0xa9, BT_PORTB_MAIN,    // 3F0D  lda #PORTB_MAIN
    0x8d, 0x01, 0xd3,       // 3F0F  sta PORTB
    0x60,                   // 3F12  rts
};
BT_RODATA static const uint8_t btExtSwitch[] = {
    0x8d, 0x01, 0xd3,       // 3FFD  sta PORTB       next fetch: $4000
};

// $3F20, entered with X = 0 and Y = BT_ITERATIONS, with the OS ROM off.
BT_RODATA static const uint8_t btPbiLoop[] = {
    0xa9, BT_PBI_A,         // 3F20  lda #PBI_A
    0x8d, 0xff, 0xd1,       // 3F22  sta $D1FF       deselect (A)
    0xa9, BT_PBI_B,         // 3F25  lda #PBI_B
    0x20, 0xfd, 0xd7,       // 3F27  jsr $D7FD       select (B), fall into $D800
    0x88,                   // 3F2A  dey
    0xd0, 0xf3,             // 3F2B  bne $3F20
    0xa9, BT_PBI_A,         // 3F2D  lda #PBI_A
    0x8d, 0xff, 0xd1,       // 3F2F  sta $D1FF
    0x60,                   // 3F32  rts
};
BT_RODATA static const uint8_t btPbiSwitch[] = {
    0x8d, 0xff, 0xd1,       // D7FD  sta $D1FF       next fetch: $D800
};

#ifdef STRESS_MEGACART
// $3F40, entered with X = 0 and Y = BT_ITERATIONS from cartridge bank 0.
// The JSR target (offsets 6-7) is patched in: the exact or the +1 block.
// JSR's stack pushes give the board bank A before the call lands.
BT_RODATA static const uint8_t btCartLoop[] = {
    0xa9, BT_CART_A,        // 3F40  lda #A
    0x8d, 0x00, 0xd5,       // 3F42  sta $D500       select A
    0x20, 0x00, 0x00,       // 3F45  jsr block       select B, fetch the probe
    0x88,                   // 3F48  dey
    0xd0, 0xf5,             // 3F49  bne $3F40
    0xa9, BT_HOME,          // 3F4B  lda #HOME
    0x8d, 0x00, 0xd5,       // 3F4D  sta $D500       back to bank 0
    0x8d, 0x80, 0x3f,       // 3F50  sta CART_SCRATCH
    0x60,                   // 3F53  rts
};
#define BT_CART_LOOP_JSR 6
// $3F60: select the bank in byte 1, settle with a write, and call the probe
// byte (patched into offsets 11-12).
BT_RODATA static const uint8_t btCartCal[] = {
    0xa9, 0x00,             // 3F60  lda #n          (n patched in)
    0x8d, 0x00, 0xd5,       // 3F62  sta $D500
    0x8d, 0x80, 0x3f,       // 3F65  sta CART_SCRATCH
    0xa2, 0x00,             // 3F68  ldx #0
    0x20, 0x00, 0x00,       // 3F6A  jsr probe
    0xa9, BT_HOME,          // 3F6D  lda #HOME
    0x8d, 0x00, 0xd5,       // 3F6F  sta $D500       back to bank 0
    0x8d, 0x80, 0x3f,       // 3F72  sta CART_SCRATCH
    0x60,                   // 3F75  rts
};
#define BT_CART_CAL_JSR 11
#else
// $9F00, entered with X = 0 and Y = BT_ITERATIONS from cartridge bank 1.
// JSR's stack pushes are writes, so the board has bank A by the switch. The
// write after the return to bank 1 lets the board take it before RTS.
BT_RODATA static const uint8_t btCartLoop[] = {
    0x8d, BT_CART_A, 0xd5,  // 9F00  sta $D500+A     select A
    0x20, 0xfd, 0x9f,       // 9F03  jsr $9FFD       select B, fall into $A000
    0x88,                   // 9F06  dey
    0xd0, 0xf7,             // 9F07  bne $9F00
    0x8d, BT_HOME, 0xd5,    // 9F09  sta $D500+HOME  back to bank 1
    0x8d, 0x80, 0x9f,       // 9F0C  sta CART_SCRATCH
    0x60,                   // 9F0F  rts
};
BT_RODATA static const uint8_t btCartSwitch[] = {
    0x8d, BT_CART_B, 0xd5,  // 9FFD  sta $D500+B     next fetch: $A000
};
// $9F40: select the bank in byte 1, settle with a write, and call $A000.
BT_RODATA static const uint8_t btCartCal[] = {
    0x8d, 0x00, 0xd5,       // 9F40  sta $D500+n     (n patched in)
    0x8d, 0x80, 0x9f,       // 9F43  sta CART_SCRATCH
    0xa2, 0x00,             // 9F46  ldx #0
    0x20, 0x00, 0xa0,       // 9F48  jsr $A000
    0x8d, BT_HOME, 0xd5,    // 9F4B  sta $D500+HOME  back to bank 1
    0x8d, 0x80, 0x9f,       // 9F4E  sta CART_SCRATCH
    0x60,                   // 9F51  rts
};

// $9E00, entered with Y = BT_ITERATIONS from cartridge bank 1. The four
// seed bytes ($A001-$A004) are patched in at offsets 0x14, 0x19, 0x1E, 0x23.
BT_RODATA static const uint8_t btBasicLoop[] = {
    0x8d, 0x10, 0xd5,       // 9E00  sta $D510       cartridge off
    0x8d, 0x80, 0x9f,       // 9E03  sta CART_SCRATCH
    0xa9, BT_PORTB_MAIN,    // 9E06  lda #$FF        BASIC off: RAM
    0x8d, 0x01, 0xd3,       // 9E08  sta PORTB
    0xad, 0x80, 0x9f,       // 9E0B  lda CART_SCRATCH    settle
    0xa9, 0x60,             // 9E0E  lda #$60
    0x8d, 0x00, 0xa0,       // 9E10  sta $A000       RTS: the correct path
    0xa9, 0x00,             // 9E13  lda #seed1
    0x8d, 0x01, 0xa0,       // 9E15  sta $A001
    0xa9, 0x00,             // 9E18  lda #seed2
    0x8d, 0x02, 0xa0,       // 9E1A  sta $A002
    0xa9, 0x00,             // 9E1D  lda #seed3
    0x8d, 0x03, 0xa0,       // 9E1F  sta $A003
    0xa9, 0x00,             // 9E22  lda #seed4
    0x8d, 0x04, 0xa0,       // 9E24  sta $A004
    0xad, 0x00, 0xa0,       // 9E27  lda $A000       calibrate: BASIC off
    0x8d, 0x94, 0x9f,       // 9E2A  sta BASIC_CALOFF
    0xa9, BT_PORTB_BASIC_ON,// 9E2D  lda #$FD
    0x8d, 0x01, 0xd3,       // 9E2F  sta PORTB       BASIC on
    0xad, 0x80, 0x9f,       // 9E32  lda CART_SCRATCH    settle
    0xad, 0x00, 0xa0,       // 9E35  lda $A000       calibrate: BASIC on
    0x8d, 0x95, 0x9f,       // 9E38  sta BASIC_CALON
    0xa9, BT_PORTB_BASIC_ON,// 9E3B  lda #$FD        loop:
    0x8d, 0x01, 0xd3,       // 9E3D  sta PORTB       BASIC on (A)
    0x8c, 0x93, 0x9f,       // 9E40  sty BASIC_SAVEY     (BASIC's opcode may be LDY)
    0xa9, BT_PORTB_MAIN,    // 9E43  lda #$FF
    0x20, 0xfd, 0x9f,       // 9E45  jsr $9FFD       BASIC off (B), fall into $A000
    0xac, 0x93, 0x9f,       // 9E48  ldy BASIC_SAVEY
    0x88,                   // 9E4B  dey
    0xd0, 0xed,             // 9E4C  bne loop ($9E3B)
    0xa9, BT_PORTB_MAIN,    // 9E4E  lda #$FF
    0x8d, 0x01, 0xd3,       // 9E50  sta PORTB
    0xad, 0x80, 0x9f,       // 9E53  lda CART_SCRATCH    settle
    0x8d, BT_HOME, 0xd5,    // 9E56  sta $D500+HOME  cartridge bank 1 back
    0x8d, 0x80, 0x9f,       // 9E59  sta CART_SCRATCH
    0x60,                   // 9E5C  rts
    0xee, 0x90, 0x9f,       // 9E5D  inc BASIC_MISS  basicMiss: a late fetch
    0xd0, 0x03,             // 9E60  bne $9E65
    0xee, 0x91, 0x9f,       // 9E62  inc BASIC_MISS+1
    0x60,                   // 9E65  rts             back through the loop's JSR
};
BT_RODATA static const uint8_t btBasicSwitch[] = {
    0x8d, 0x01, 0xd3,       // 9FFD  sta PORTB       next fetch: $A000
};
// $9E80: BASIC's opcode at $A000, read with the cartridge off.
BT_RODATA static const uint8_t btBasicProbe[] = {
    0x8d, 0x10, 0xd5,       // 9E80  sta $D510       cartridge off
    0x8d, 0x80, 0x9f,       // 9E83  sta CART_SCRATCH
    0xa9, BT_PORTB_BASIC_ON,// 9E86  lda #$FD
    0x8d, 0x01, 0xd3,       // 9E88  sta PORTB       BASIC on
    0xad, 0x80, 0x9f,       // 9E8B  lda CART_SCRATCH    settle
    0xad, 0x00, 0xa0,       // 9E8E  lda $A000
    0x8d, 0x96, 0x9f,       // 9E91  sta BASIC_OPCODE
    0xa9, BT_PORTB_MAIN,    // 9E94  lda #$FF
    0x8d, 0x01, 0xd3,       // 9E96  sta PORTB       BASIC off
    0xad, 0x80, 0x9f,       // 9E99  lda CART_SCRATCH    settle
    0x8d, BT_HOME, 0xd5,    // 9E9C  sta $D500+HOME  cartridge bank 1 back
    0x8d, 0x80, 0x9f,       // 9E9F  sta CART_SCRATCH
    0x60,                   // 9EA2  rts
};
// BASIC opcodes taking a 2-byte zero-page or immediate form.
BT_RODATA static const uint8_t btTwoByteOps[] = {
    0xa5, 0xa6, 0xa4, 0xa9, 0xa2, 0xa0,     // LDA/LDX/LDY zp, #
    0xc5, 0xc9, 0xe4, 0xe0, 0xc4, 0xc0,     // CMP/CPX/CPY zp, #
    0x24, 0x05, 0x09, 0x25, 0x29, 0x45, 0x49, // BIT zp, ORA/AND/EOR zp, #
};
#endif

// Totals since boot. A round whose calibration fails doesn't count, so the
// miss counts are of the rounds that calibrated. calA/calB count
// calibrations where bank A or bank B answered wrong. cartLate is MegaCart's
// exact fall-through, expected to miss on the board (one cycle late).
struct BtTally {
    uint32_t expected, counted, calA, calB;
};
struct BtTally btExt, btCart, btCartLate, btPbi, btBasic;
uint8_t btBasicOk, btBasicOpcode;

// A copy into RAM through a volatile pointer: no memcpy call (bank 0).
BT_CODE static void btCopy(uint16_t dest, const uint8_t *src, uint8_t len) {
    volatile uint8_t *d = (volatile uint8_t *)dest;
    for (uint8_t i = 0; i < len; ++i) d[i] = src[i];
}

BT_CODE static void btIrqOff(void) {
    __asm__ volatile("sei" ::: "memory");
    *nmien = 0;
}

BT_CODE static void btIrqOn(void) {
    *nmien = 0x40;          // VBI, the OS default
    __asm__ volatile("cli" ::: "memory");
}

// Add a round's hits; nothing is printed here.
BT_CODE static void btTally(struct BtTally *t, uint8_t badA, uint8_t badB, uint8_t hits) {
    if (badA) ++t->calA;
    if (badB) ++t->calB;
    if (badA || badB) return;
    t->expected += BT_ITERATIONS;
    t->counted += hits;
}

BT_CODE static void btSeedExt(void) {
    // Repeated writes and a read give the board time to switch.
    *portb = BT_PORTB_A; *portb = BT_PORTB_A; (void)*btExtWin;
    btExtWin[0] = 0x60;                       // rts
    *portb = BT_PORTB_B; *portb = BT_PORTB_B; (void)*btExtWin;
    btExtWin[0] = 0xe8;                       // inx
    btExtWin[1] = 0x60;                       // rts
    *portb = BT_PORTB_MAIN;
}

// X after a settled select of the bank and a JSR to $4000.
BT_CODE static uint8_t btCalExt(uint8_t portbValue) {
    uint8_t x;
    *portb = portbValue; *portb = portbValue; (void)*btExtWin;
    __asm__ volatile("ldx #0\n\tjsr 0x4000" : "=x"(x) : : "a", "y", "p", "memory");
    *portb = BT_PORTB_MAIN;
    return x;
}

BT_CODE static void btTestExt(void) {
    btIrqOff();
    btSeedExt();
    uint8_t calA = btCalExt(BT_PORTB_A), calB = btCalExt(BT_PORTB_B), x = 0, y = BT_ITERATIONS;
    if (calA == 0 && calB == 1)
        __asm__ volatile("ldx #0\n\tjsr " BT_STR(BT_EXT_LOOP) : "=x"(x), "+y"(y) : : "a", "p", "memory");
    btIrqOn();
    btTally(&btExt, calA != 0, calB != 1, x);
}

// With the OS ROM off: $D800 in RAM (deselected) gets RTS, and the PBI
// ROM's checksum bytes (selected) get INX, RTS until btRestorePbi().
BT_CODE static void btSelectPbi(uint8_t mask) {
    *newport = mask; *newport = mask; (void)*btPbiWin;
}

BT_CODE static uint8_t btCalPbi(uint8_t mask) {
    uint8_t x;
    btSelectPbi(mask);
    __asm__ volatile("ldx #0\n\tjsr 0xd800" : "=x"(x) : : "a", "y", "p", "memory");
    btSelectPbi(BT_PBI_A);
    return x;
}

// Nothing here may touch the OS ROM: it is off from the first PORTB write
// to the last, with IRQs and NMIs masked.
BT_CODE static void btTestPbi(void) {
    btIrqOff();
    *portb = BT_PORTB_OS_OFF; *portb = BT_PORTB_OS_OFF; (void)*btExtWin;
    btSelectPbi(BT_PBI_A);
    btPbiWin[0] = 0x60;                       // rts
    btSelectPbi(BT_PBI_B);
    btPbiWin[0] = 0xe8;                       // inx
    btPbiWin[1] = 0x60;                       // rts
    btSelectPbi(BT_PBI_A);
    uint8_t calA = btCalPbi(BT_PBI_A), calB = btCalPbi(BT_PBI_B), x = 0, y = BT_ITERATIONS;
    if (calA == 0 && calB == 1)
        __asm__ volatile("ldx #0\n\tjsr " BT_STR(BT_PBI_LOOP) : "=x"(x), "+y"(y) : : "a", "p", "memory");
    btSelectPbi(BT_PBI_B);                    // restore the checksum bytes,
    btPbiWin[0] = 0xff;                       // as in main/pbirom.asm
    btPbiWin[1] = 0xff;
    btSelectPbi(BT_PBI_A);
    *portb = BT_PORTB_MAIN; *portb = BT_PORTB_MAIN; (void)*btExtWin;
    btIrqOn();
    btTally(&btPbi, calA != 0, calB != 1, x);
}

BT_CODE static uint8_t btCalCart(uint8_t bank) {
    uint8_t x;
    btRam[BT_CART_CAL + 1] = bank;
    __asm__ volatile("jsr " BT_STR(BT_CART_CAL) : "=x"(x) : : "a", "y", "p", "memory");
    return x;
}

BT_CODE static void btTestCart(struct BtTally *t) {
    btIrqOff();
    uint8_t calA = btCalCart(BT_CART_A), calB = btCalCart(BT_CART_B), x = 0, y = BT_ITERATIONS;
    if (calA == 0 && calB == 1)
        __asm__ volatile("ldx #0\n\tjsr " BT_STR(BT_CART_LOOP) : "=x"(x), "+y"(y) : : "a", "p", "memory");
    btIrqOn();
    btTally(t, calA != 0, calB != 1, x);
}

#if BT_HAVE_BASIC
// Seeds for $A001-$A004 by BASIC's first opcode, patched into the RAM copy
// of the loop. A 2-byte zero-page or immediate op takes $A001 as its operand
// ($D4, an FP register: a harmless read), then runs JMP basicMiss from
// $A002. JMP abs jumps straight there. Returns 0 for any other opcode.
BT_CODE static uint8_t btBasicSeeds(uint8_t opcode) {
    uint8_t s1, s2, s3, s4, twoByte = 0;
    for (uint8_t i = 0; i < sizeof(btTwoByteOps); ++i)
        if (btTwoByteOps[i] == opcode) twoByte = 1;
    if (opcode == 0x4c) {
        s1 = BT_BASIC_MISS_HANDLER & 0xff; s2 = BT_BASIC_MISS_HANDLER >> 8; s3 = s4 = 0xea;
    } else if (twoByte) {
        s1 = 0xd4; s2 = 0x4c; s3 = BT_BASIC_MISS_HANDLER & 0xff; s4 = BT_BASIC_MISS_HANDLER >> 8;
    } else {
        return 0;
    }
    btRam[BT_BASIC_LOOP + 0x14] = s1; btRam[BT_BASIC_LOOP + 0x19] = s2;
    btRam[BT_BASIC_LOOP + 0x1e] = s3; btRam[BT_BASIC_LOOP + 0x23] = s4;
    return 1;
}

// Calibration and the loop run inside BT_BASIC_LOOP; hits are the
// iterations that didn't reach basicMiss. It borrows the cart switch slot.
BT_CODE static void btTestBasic(void) {
    uint8_t y = BT_ITERATIONS;
    btCopy(BT_CART_SWITCH, btBasicSwitch, sizeof(btBasicSwitch));
    btRam[BT_BASIC_MISS] = btRam[BT_BASIC_MISS + 1] = 0;
    btIrqOff();
    __asm__ volatile("jsr " BT_STR(BT_BASIC_LOOP) : "+y"(y) : : "a", "x", "p", "memory");
    btIrqOn();
    btCopy(BT_CART_SWITCH, btCartSwitch, sizeof(btCartSwitch));
    // Plain ifs: as a ?: select this compiled to "bit __set_v", whose
    // byte is in bank 0's libc (bank 1 would test whatever sits there).
    uint8_t hits = 0, badA = 0, badB = 0;
    if (btRam[BT_BASIC_MISS + 1] == 0 && btRam[BT_BASIC_MISS] <= BT_ITERATIONS)
        hits = BT_ITERATIONS - btRam[BT_BASIC_MISS];
    if (btRam[BT_BASIC_CALOFF] != 0x60) badA = 1;
    if (btRam[BT_BASIC_CALON] != btRam[BT_BASIC_OPCODE]) badB = 1;
    btTally(&btBasic, badA, badB, hits);
}
#endif

#ifdef STRESS_MEGACART
// Point the RAM loop at a switch block and the calibration at its probe.
BT_CODE static void btPatchMc(const uint8_t *block, uint8_t probe) {
    const uint16_t entry = (uint16_t)block, probeAddr = entry + probe;
    btRam[BT_CART_LOOP + BT_CART_LOOP_JSR] = entry & 0xff;
    btRam[BT_CART_LOOP + BT_CART_LOOP_JSR + 1] = entry >> 8;
    btRam[BT_CART_CAL + BT_CART_CAL_JSR] = probeAddr & 0xff;
    btRam[BT_CART_CAL + BT_CART_CAL_JSR + 1] = probeAddr >> 8;
}
#endif

BT_CODE static void btInstall(void) {
    btCopy(BT_EXT_LOOP, btExtLoop, sizeof(btExtLoop));
    btCopy(BT_EXT_SWITCH, btExtSwitch, sizeof(btExtSwitch));
    btCopy(BT_PBI_LOOP, btPbiLoop, sizeof(btPbiLoop));
    btCopy(BT_PBI_SWITCH, btPbiSwitch, sizeof(btPbiSwitch));
    btCopy(BT_CART_LOOP, btCartLoop, sizeof(btCartLoop));
    btCopy(BT_CART_CAL, btCartCal, sizeof(btCartCal));
#ifndef STRESS_MEGACART
    btCopy(BT_CART_SWITCH, btCartSwitch, sizeof(btCartSwitch));
    btCopy(BT_BASIC_LOOP, btBasicLoop, sizeof(btBasicLoop));
#endif
}

#if BT_MOVE_SCREEN
// RAMTOP down 2 KB and E: reopened below it (CIO on IOCB 0), so the screen
// leaves the stubs' area (see Layout). The device name is in this bank,
// since CIO reads it while it's mapped.
BT_RODATA static const char btEDevice[] = "E:";
BT_CODE static void btCio(void) {
    __asm__ volatile("ldx #0\n\tjsr 0xe456" : : : "a", "x", "y", "p", "memory");
}

BT_CODE static void btMoveScreen(void) {
    OS.ramtop = BT_RAMTOP;
    OS.iocb[0].command = IOCB_CLOSE;
    btCio();
    OS.iocb[0].command = IOCB_OPEN;
    OS.iocb[0].buffer = (void *)btEDevice;
    OS.iocb[0].aux1 = 12;                     // read/write
    OS.iocb[0].aux2 = 0;
    btCio();
}
#endif

// The report line, built here (bank 1 on AtariMax: no printf) into RAM for
// bank 0 to print. Decimal by subtracting powers of ten: a division would
// call the compiler runtime in bank 0.
char btLine[96];
static uint8_t btLineLen;
BT_RODATA static const uint32_t btPow10[] = {
    1000000000, 100000000, 10000000, 1000000, 100000, 10000, 1000, 100, 10, 1,
};
BT_RODATA static const char btHex[] = "0123456789abcdef";
BT_RODATA static const char btLblBank[] = " x";
BT_RODATA static const char btLblCart[] = " c";
BT_RODATA static const char btLblPbi[] = " p";
BT_RODATA static const char btLblBasic[] = " b";
BT_RODATA static const char btLblLate[] = " l";
BT_RODATA static const char btLblCal[] = " k";
BT_RODATA static const char btLblSetup[] = "bank tests: basic $A000=$";
BT_RODATA static const char btLblSkipped[] = ", skipped";

BT_CODE static void btPutC(char c) {
    if (btLineLen < sizeof(btLine) - 1) btLine[btLineLen++] = c;
    btLine[btLineLen] = 0;
}
BT_CODE static void btPutStr(const char *text) {
    while (*text) btPutC(*text++);
}
BT_CODE static void btPutDec(uint32_t value) {
    uint8_t started = 0;
    for (uint8_t i = 0; i < sizeof(btPow10) / sizeof(btPow10[0]); ++i) {
        char digit = '0';
        while (value >= btPow10[i]) { value -= btPow10[i]; ++digit; }
        if (digit != '0' || started || i == sizeof(btPow10) / sizeof(btPow10[0]) - 1) {
            btPutC(digit);
            started = 1;
        }
    }
}
// " <letter><misses>": the tries are BT_ITERATIONS a round per test (less
// the rounds whose calibration failed, counted in k), so not printed: the
// line has to fit the 40-column screen.
BT_CODE static void btPutTally(const char *label, const struct BtTally *t) {
    btPutStr(label);
    btPutDec(t->expected - t->counted);
}

// Next-cycle bank switches: misses per test (x ext, c cart, p pbi, b basic,
// l MegaCart's exact fall-through, expected to miss on the board; its c has
// the NOP), then k, calibration failures (all tests).
BT_CODE void btReport(void) {
    btLineLen = 0;
    btPutTally(btLblBank, &btExt);
    btPutTally(btLblCart, &btCart);
    btPutTally(btLblPbi, &btPbi);
#if BT_HAVE_BASIC
    btPutTally(btLblBasic, &btBasic);
#endif
#ifdef STRESS_MEGACART
    btPutTally(btLblLate, &btCartLate);
#endif
    btPutStr(btLblCal);
    btPutDec(btExt.calA + btExt.calB + btCart.calA + btCart.calB + btCartLate.calA + btCartLate.calB +
             btPbi.calA + btPbi.calB + btBasic.calA + btBasic.calB);
    btPutC('\n');
}

// Once, before the first round (called from bank 0 via CART_CALL).
BT_CODE void btSetup(void) {
#if BT_MOVE_SCREEN
    btMoveScreen();
#endif
    btInstall();
#if BT_HAVE_BASIC
    btCopy(BT_BASIC_PROBE, btBasicProbe, sizeof(btBasicProbe));
    btIrqOff();
    __asm__ volatile("jsr " BT_STR(BT_BASIC_PROBE) : : : "a", "x", "y", "p", "memory");
    btIrqOn();
    btBasicOpcode = btRam[BT_BASIC_OPCODE];
    btBasicOk = btBasicSeeds(btBasicOpcode);
#endif
    btLineLen = 0;
#if BT_HAVE_BASIC
    btPutStr(btLblSetup);
    btPutC(btHex[btBasicOpcode >> 4]);
    btPutC(btHex[btBasicOpcode & 15]);
    if (!btBasicOk) btPutStr(btLblSkipped);
    btPutC('\n');
#endif
}

// One round of every test that applies (called from bank 0 via CART_CALL).
// The ext test needs extended memory (probeExtMem() found a layout), and is
// left out of the MegaCart build: its C stack starts at MEMTOP (~$7C00),
// inside the $4000-$7FFF bank window, so C code that touched it with an
// ext bank selected would corrupt it. The AtariMax build covers ext.
BT_CODE void btRound(void) {
    btInstall();
#if BT_HAVE_BASIC
    btBasicOk = btBasicSeeds(btBasicOpcode);
#endif
#ifndef STRESS_MEGACART
    if (bankType >= 0) btTestExt();
#endif
#ifdef STRESS_MEGACART
    btPatchMc(btMcNop, BT_MC_NOP_PROBE);
    btTestCart(&btCart);                      // +1 cycle
    btPatchMc(btMcExact, BT_MC_EXACT_PROBE);
    btTestCart(&btCartLate);                  // exact: misses on the board
#else
    btTestCart(&btCart);
#endif
    btTestPbi();
#if BT_HAVE_BASIC
    if (btBasicOk) btTestBasic();
#endif
}

void testExtMem(int count, int v) {
    if (bankType < 0) 
        return;

    ST_CALL(bankStressRound);
    uint8_t bs = swapResult;
    if (bs != 0) { 
        swapErrors++;
        printf("bankStress() failed with %d\n", bs);

        char buf[64] = {0};
        int len = snprintf(buf, sizeof(buf), "MF1 bankStress() failed with %d", bs);
        int f2 = open("J1:LOG", O_CREAT | O_WRONLY);
        write(f2, buf, len);
        close(f2);
    } 
    while(count-- > 0) { 
        if (v) printf("extmem:\n");
        __asm("sei");
        *nmien = 0;
        for(int rewrites = 0; rewrites < 3; rewrites++) { 
            for(int i = 31; i >= 0; i--) {
                *portb = 0x83 | (i << 2);
                DELAY();
                *extended_ram = 0xee;
           }
        }
        *portb = 0xff;
        __asm("cli");
        *nmien = 192;
        for(int i = 31; i >= 0; i--) {
                //if (v) printf("%02d ", i);
                //if (v && (i & 7) == 7) printf("\n");
#define PROTECT1
#ifdef PROTECT1
                __asm("sei");
                *nmien = 0;
                *portb = 0x83 | (i << 2);
                *portb = 0x83 | (i << 2);


#endif
                *portb = 0x83 | (i << 2);
                DELAY();
                *extended_ram = i;
                *extended_ram = i;
                *extended_ram = i;
                *portb = 0xff;
#ifdef PROTECT1
                __asm("cli");
                *nmien = 192;
#endif
        }
        *extended_ram = 0xba;
        if (v) printf("\n");
        for(int i = 31; i >= 0; i--) {
                __asm("sei");
                *nmien = 0;
                *portb = 0x83 | (i << 2);
                DELAY();
                uint8_t expected, got = *extended_ram;
                __asm("cli");
                *nmien = 192;

                expected = observedMap[i];//[bankType].map[i];
                // Atari 130XE bank switch  
                //expected = 0x18 | (i & 0x3);
                //if ((i & 0x4) != 0) expected = 0xba;
               
                // Rambo256 bank layout 
                //expected = (i & 0x1f);
                //if ((i & 0x4) != 0 || i < 4) expected = 0xff;
                
                // Stock XL with no banks
                //expected = 0xff;

                if (got != expected)  { 
                    memErrors++;
                    uint8_t reread = *extended_ram;
                    *portb = 0x83 | (i << 2);
                    DELAY(); DELAY();
                    uint8_t remap = *extended_ram;
                    *portb = 0xff;
                    printf("%ld ext %02x:%02x!=%02x rerd %02x remap %02x\n", memErrors, i, got, 
                            expected, reread, remap);

                    // TODO factor this out into a log(fmt, ...) function
                    char buf[64] = {0};
                    int len = snprintf(buf, sizeof(buf), "%ld MF2 %02x:%02x!=%02x rerd %02x remap %02x\n", 
                            memErrors, i, got, expected, reread, remap);
                    int f2 = open("J1:LOG", O_CREAT | O_WRONLY);
                    write(f2, buf, len);
                    close(f2);
                }
                if (v) { 
                    printf("%02x:%02x=%02x ", i, expected, got);
                    if ((i & 0x3) == 0x3) printf("\n");
                }
                *portb = 0xff;
        }
        resetWdt();
        *portb=0xff;
        if (v) printf("\n");
    }
}

// copy the character map into ram underlaying the OS ROM so that the text screen
// doesn't glitch when OS ROM is swapped out 
void copyCharMap() { 
        memcpy((void *)ram_under_os, (void *)os_rom_base, charmap_size);

        __asm("sei");
        *nmien = 0;
        *portb = 0xfe; // turn OS off

        memcpy((void *)os_rom_base, (void *)ram_under_os, charmap_size);

        *portb = 0xff; // turn OS on
        __asm("cli"); 
        *nmien = 192;
}

// ===========================================================================
// RAM test: every byte of base memory and of each extended bank found by
// probeExtMem(), written and read back with two patterns each round:
//
//   A, rotating by round: $00, $FF, $55, $AA, the address's low byte XOR its
//      page, and that inverted (stuck bits, shorted neighbours, address bits
//      within a page);
//   B, pseudo-random per page and round: (y + add) ^ xor, every value once
//      in a page, both terms changed every page.
//
// Base memory is tested a page at a time, its contents saved first and put
// back after, so the program and the OS keep running (but for $0249 and
// $0600, which main writes itself: see memtestRound()): zero page $00-$7F
// (the compiler's registers and variables are $80-$FF), the hardware stack
// below the stack pointer, $0200-$9FFF ($0200-$7FFF on MegaCart, whose
// cartridge covers $8000-$BFFF), the RAM under the AtariMax cartridge
// ($A000-$BFFF, cartridge off), and the RAM under the OS ROM ($C000-$CFFF,
// $D800-$FFFF, OS off). Extended banks: every page of each bank, then
// pattern B written to all of them and read back once all are written, so
// banks that alias each other (a stuck bank-select bit) show up too.
//
// While a page is under test nothing else may touch it: not the C stack,
// not an interrupt. So one assembly routine (mtPageAsm) does a page's whole
// sequence (PORTB/cartridge setup, save, fill, verify, restore) with IRQs
// and NMIs off, touching only zero page $82-$88 (caller-saved registers)
// and the workspace mtW (two pages): its parameters and error log, and the
// routine itself, copied there so it also runs with the cartridge off. It uses no
// JSR or JMP (relative branches only), so the copy runs anywhere. The
// workspace is tested from C, the save buffers mtS0/mtS1 each with the
// other as its buffer. ANTIC still reads the screen, display list and font
// while their pages are under test: the screen may flicker.
//
// Reported: M<errors> on the round's line, and the first errors as
//   M <region> <address> w<written> r<read> <reread>
// region: z zero page, s stack, b base, c under the cartridge, o under the
// OS, w the workspace, x<bank> an extended bank (PORTB index, as in E).
// The reread is a second read right after the failing one: the same wrong
// value means the RAM holds it; the right value, that the first read was
// wrong on the bus.
// ===========================================================================

#ifdef STRESS_MEGACART
#define MT_CODE
#define MT_CALL(function) (function)()
#define MT_SECTION ".text"
#define MT_RODATA
#define MT_BASE_TOP 0x80           // the cartridge from $8000
#define MT_HAVE_CART 0
#else
#define MT_CODE CART_BANK(5)
#define MT_CALL(function) CART_CALL(5, (function))
#define MT_SECTION ".section .bank5,\"axR\",@progbits"
#define MT_RODATA __attribute__((section(".bank5.rodata")))
#define MT_BASE_TOP 0xa0
#define MT_HAVE_CART 1
#define MT_HOME 5                  // $D500+5: this code's bank back
#endif

// The workspace's layout (offsets into mtW).
#define MT_FLAGS 0
#define MT_PAGE 1
#define MT_LO 2                    // first byte; the loops end at MT_END
#define MT_END 3                   // (MT_LO == MT_END: all 256)
#define MT_PORTB 4                 // PORTB while the page is under test
#define MT_NPAT 5
#define MT_MASK 6                  // pattern n: ((y & mask) + add) ^ xor
#define MT_ADD 8
#define MT_XOR 10
#define MT_SAVE 12                 // the save buffer's page
#define MT_HOMEBANK 13
#define MT_ERRLO 14
#define MT_ERRHI 15
#define MT_BITS 16                 // every bit that read wrong, ORed
#define MT_LOGN 17                 // bytes used in MT_LOG
#define MT_LOG 18                  // 4 entries: y, written, read, reread
#define MT_LOG_BYTES 16
#define MT_CODE_OFS 256            // the routine's copy: the second page

#define MT_F_SAVE 0x01
#define MT_F_RESTORE 0x02
#define MT_F_FILL 0x04
#define MT_F_VERIFY 0x08
#define MT_F_CART 0x10             // cartridge off ($D510) while under test
#define MT_F_STACK 0x20            // end below the stack pointer (page 1)

__attribute__((aligned(256))) uint8_t mtW[512];
__attribute__((aligned(256))) uint8_t mtS0[256];
__attribute__((aligned(256))) uint8_t mtS1[256];

__asm__(MT_SECTION "\n"
        ".globl mtPageAsm\nmtPageAsm:\n"
        "\tsei\n\tlda #0\n\tsta 0xd40e\n"
        "\tlda mtW+" BT_STR(MT_FLAGS) "\n\tand #" BT_STR(MT_F_CART) "\n\tbeq 1f\n"
        "\tsta 0xd510\n"
        "1:\n\tlda mtW+" BT_STR(MT_PORTB) "\n\tsta 0xd301\n"
        "\tlda #0\n\tsta __rc2\n\tsta __rc4\n"
        "\tlda mtW+" BT_STR(MT_PAGE) "\n\tsta __rc3\n"
        "\tlda mtW+" BT_STR(MT_SAVE) "\n\tsta __rc5\n"
        "\tlda mtW+" BT_STR(MT_FLAGS) "\n\tand #" BT_STR(MT_F_STACK) "\n\tbeq 2f\n"
        "\ttsx\n\ttxa\n\tsec\n\tsbc #4\n\tsta mtW+" BT_STR(MT_END) "\n"
        "2:\n\tlda mtW+" BT_STR(MT_FLAGS) "\n\tand #" BT_STR(MT_F_SAVE) "\n\tbeq 3f\n"
        "\tldy mtW+" BT_STR(MT_LO) "\n"
        "4:\n\tlda (__rc2),y\n\tsta (__rc4),y\n\tiny\n\tcpy mtW+" BT_STR(MT_END) "\n\tbne 4b\n"
        "3:\n\tldx #0\n"
        // A pattern: fill, then verify.
        "5:\n\tlda mtW+" BT_STR(MT_FLAGS) "\n\tand #" BT_STR(MT_F_FILL) "\n\tbeq 7f\n"
        "\tldy mtW+" BT_STR(MT_LO) "\n"
        "6:\n\ttya\n\tand mtW+" BT_STR(MT_MASK) ",x\n\tclc\n\tadc mtW+" BT_STR(MT_ADD) ",x\n"
        "\teor mtW+" BT_STR(MT_XOR) ",x\n\tsta (__rc2),y\n"
        "\tiny\n\tcpy mtW+" BT_STR(MT_END) "\n\tbne 6b\n"
        "7:\n\tlda mtW+" BT_STR(MT_FLAGS) "\n\tand #" BT_STR(MT_F_VERIFY) "\n\tbeq 12f\n"
        "\tldy mtW+" BT_STR(MT_LO) "\n"
        "8:\n\ttya\n\tand mtW+" BT_STR(MT_MASK) ",x\n\tclc\n\tadc mtW+" BT_STR(MT_ADD) ",x\n"
        "\teor mtW+" BT_STR(MT_XOR) ",x\n\tsta __rc6\n"
        "\tlda (__rc2),y\n\tcmp __rc6\n\tbeq 9f\n"
        // A wrong byte: count it, OR in its bits, log the first few.
        "\tsta __rc7\n\teor __rc6\n\tora mtW+" BT_STR(MT_BITS) "\n\tsta mtW+" BT_STR(MT_BITS) "\n"
        "\tinc mtW+" BT_STR(MT_ERRLO) "\n\tbne 10f\n\tinc mtW+" BT_STR(MT_ERRHI) "\n"
        "10:\n\tstx __rc8\n\tldx mtW+" BT_STR(MT_LOGN) "\n\tcpx #" BT_STR(MT_LOG_BYTES) "\n\tbcs 11f\n"
        "\ttya\n\tsta mtW+" BT_STR(MT_LOG) ",x\n"
        "\tlda __rc6\n\tsta mtW+" BT_STR(MT_LOG) "+1,x\n"
        "\tlda __rc7\n\tsta mtW+" BT_STR(MT_LOG) "+2,x\n"
        "\tlda (__rc2),y\n\tsta mtW+" BT_STR(MT_LOG) "+3,x\n"
        "\tinx\n\tinx\n\tinx\n\tinx\n\tstx mtW+" BT_STR(MT_LOGN) "\n"
        "11:\n\tldx __rc8\n"
        "9:\n\tiny\n\tcpy mtW+" BT_STR(MT_END) "\n\tbne 8b\n"
        "12:\n\tinx\n\tcpx mtW+" BT_STR(MT_NPAT) "\n\tbne 5b\n"
        "\tlda mtW+" BT_STR(MT_FLAGS) "\n\tand #" BT_STR(MT_F_RESTORE) "\n\tbeq 13f\n"
        "\tldy mtW+" BT_STR(MT_LO) "\n"
        "14:\n\tlda (__rc4),y\n\tsta (__rc2),y\n\tiny\n\tcpy mtW+" BT_STR(MT_END) "\n\tbne 14b\n"
        "13:\n\tlda #0xff\n\tsta 0xd301\n"
        "\tlda mtW+" BT_STR(MT_FLAGS) "\n\tand #" BT_STR(MT_F_CART) "\n\tbeq 15f\n"
        "\tldy mtW+" BT_STR(MT_HOMEBANK) "\n\tsta 0xd500,y\n"
        "15:\n\tlda #0x40\n\tsta 0xd40e\n\tcli\n\trts\n"
        ".globl mtPageAsmEnd\nmtPageAsmEnd:\n"
        ".text\n");
extern const uint8_t mtPageAsm[], mtPageAsmEnd[];

// The first errors since boot, for bank 0 to print and log.
#define MT_LOGGED 8
struct MtErr { uint8_t region, bank, page, y, written, read, reread; };
struct MtErr mtLog[MT_LOGGED];
uint8_t mtLogged = 0, mtPrinted = 0, mtBitsAll = 0, mtRoundOk = 0;
uint32_t mtErrors = 0;
static uint16_t mtSeed = 0xace1;
static uint8_t mtRound = 0, mtBank = 0, mtRegion = 0;

// One pseudo-random byte: a 16-bit Galois LFSR, no multiply (the compiler
// runtime is in bank 0).
MT_CODE static uint8_t mtRand(void) {
    uint8_t lsb = mtSeed & 1;
    mtSeed >>= 1;
    if (lsb) mtSeed ^= 0xb400;
    return (uint8_t)mtSeed;
}

MT_CODE static void mtNote(uint8_t page, uint8_t y, uint8_t written, uint8_t read, uint8_t reread) {
    if (mtLogged >= MT_LOGGED) return;
    struct MtErr *e = &mtLog[mtLogged++];
    e->region = mtRegion; e->bank = mtBank; e->page = page;
    e->y = y; e->written = written; e->read = read; e->reread = reread;
}

// Pattern A for this round and page into slot n.
MT_CODE static void mtPatternA(uint8_t n, uint8_t page) {
    static MT_RODATA const uint8_t constants[4] = { 0x00, 0xff, 0x55, 0xaa };
    uint8_t k = mtRound & 7;
    if (k >= 6) k -= 6;                       // 0-5, roughly evenly
    mtW[MT_MASK + n] = 0; mtW[MT_ADD + n] = 0;
    if (k < 4) {
        mtW[MT_XOR + n] = constants[k];
    } else {
        mtW[MT_MASK + n] = 0xff;
        mtW[MT_XOR + n] = page;
        if (k == 5) mtW[MT_XOR + n] = page ^ 0xff;
        // ((y & ff) + 0) ^ page; inverted: ^ ~page flips every bit of it.
    }
}

MT_CODE static void mtPatternB(uint8_t n, uint8_t add, uint8_t x) {
    mtW[MT_MASK + n] = 0xff; mtW[MT_ADD + n] = add; mtW[MT_XOR + n] = x;
}

// Run the routine on one page (its parameters set) and collect its errors.
MT_CODE static void mtRun(uint8_t page, uint8_t lo, uint8_t end, uint8_t portb, uint8_t flags,
                          uint8_t npat) {
    mtW[MT_FLAGS] = flags; mtW[MT_PAGE] = page; mtW[MT_LO] = lo; mtW[MT_END] = end;
    mtW[MT_PORTB] = portb; mtW[MT_NPAT] = npat;
    mtW[MT_SAVE] = (uint8_t)((uint16_t)mtS0 >> 8);
    if (page == mtW[MT_SAVE]) mtW[MT_SAVE] = (uint8_t)((uint16_t)mtS1 >> 8);
#if MT_HAVE_CART
    mtW[MT_HOMEBANK] = MT_HOME;
#endif
    mtW[MT_ERRLO] = mtW[MT_ERRHI] = mtW[MT_BITS] = mtW[MT_LOGN] = 0;
    // Not through a function pointer: that compiles to a JSR to
    // __call_indir, in bank 0, which isn't mapped here.
    __asm__ volatile("jsr mtW+" BT_STR(MT_CODE_OFS)
                     ::: "a", "x", "y", "p", "rc2", "rc3", "rc4", "rc5", "rc6", "rc7", "rc8", "memory");
    mtErrors += (uint16_t)(mtW[MT_ERRLO] | (mtW[MT_ERRHI] << 8));
    mtBitsAll |= mtW[MT_BITS];
    for (uint8_t i = 0; i < mtW[MT_LOGN]; i += 4)
        mtNote(page, mtW[MT_LOG + i], mtW[MT_LOG + i + 1], mtW[MT_LOG + i + 2], mtW[MT_LOG + i + 3]);
    *watchdog = 0xde;                         // resetWdt(), without the call into bank 0
}

// A base page: save, A, B, restore, with PORTB as given.
MT_CODE static void mtBasePage(uint8_t page, uint8_t lo, uint8_t end, uint8_t portb, uint8_t flags) {
    mtPatternA(0, page);
    mtPatternB(1, mtRand(), mtRand());
    mtRun(page, lo, end, portb,
          flags | MT_F_SAVE | MT_F_RESTORE | MT_F_FILL | MT_F_VERIFY, 2);
}

// The workspace itself, from C: two patterns a page, then the routine back
// in. Volatile: the loops must not become a memset/memcmp call (bank 0).
MT_CODE static void mtTestWorkspace(void) {
  mtRegion = 'w'; mtBank = 0;
  for (uint8_t half = 0; half < 2; ++half) {
    volatile uint8_t *w = mtW + (half ? 256 : 0);
    const uint8_t page = (uint8_t)((uint16_t)w >> 8), add = mtRand(), x = mtRand();
    for (uint8_t pass = 0; pass < 2; ++pass) {
        uint8_t i = 0;
        do { w[i] = pass ? (uint8_t)((i + add) ^ x) : (uint8_t)(i ^ page); } while (++i);
        do {
            const uint8_t want = pass ? (uint8_t)((i + add) ^ x) : (uint8_t)(i ^ page);
            const uint8_t got = w[i];
            if (got != want) {
                ++mtErrors;
                mtBitsAll |= got ^ want;
                mtNote(page, i, want, got, w[i]);
            }
        } while (++i);
    }
  }
    volatile uint8_t *code = mtW + MT_CODE_OFS;
    const uint16_t size = (uint16_t)(mtPageAsmEnd - mtPageAsm);
    for (uint16_t i = 0; i < size; ++i) code[i] = mtPageAsm[i];
}

// Text for bank 0 to print (no printf here: libc is in bank 0): mtLine, the
// errors logged since the last round, one per line; mtTally, " M<errors>",
// then "/<bits>" (every data bit that ever read wrong) once there are any,
// or " M?" if the routine didn't fit its page.
MT_RODATA static const char mtHex[] = "0123456789abcdef";
MT_RODATA static const uint32_t mtPow10[] = {
    1000000000, 100000000, 10000000, 1000000, 100000, 10000, 1000, 100, 10, 1,
};
char mtLine[MT_LOGGED * 26 + 1], mtTally[24];
uint8_t mtLineLen;
static uint8_t mtTallyLen;
MT_CODE static void mtPutC(char *line, uint8_t *len, uint8_t size, char c) {
    if (*len < size - 1) line[(*len)++] = c;
    line[*len] = 0;
}
MT_CODE static void mtPutHex(char *line, uint8_t *len, uint8_t size, uint8_t v) {
    mtPutC(line, len, size, mtHex[v >> 4]);
    mtPutC(line, len, size, mtHex[v & 15]);
}
MT_CODE static void mtReport(void) {
    mtLineLen = 0; mtLine[0] = 0;
    while (mtPrinted < mtLogged) {
        const struct MtErr *e = &mtLog[mtPrinted++];
        mtPutC(mtLine, &mtLineLen, sizeof(mtLine), 'M');
        mtPutC(mtLine, &mtLineLen, sizeof(mtLine), ' ');
        mtPutC(mtLine, &mtLineLen, sizeof(mtLine), (char)e->region);
        if (e->region == 'x') mtPutHex(mtLine, &mtLineLen, sizeof(mtLine), e->bank);
        mtPutC(mtLine, &mtLineLen, sizeof(mtLine), ' ');
        mtPutHex(mtLine, &mtLineLen, sizeof(mtLine), e->page);
        mtPutHex(mtLine, &mtLineLen, sizeof(mtLine), e->y);
        mtPutC(mtLine, &mtLineLen, sizeof(mtLine), ' ');
        mtPutC(mtLine, &mtLineLen, sizeof(mtLine), 'w');
        mtPutHex(mtLine, &mtLineLen, sizeof(mtLine), e->written);
        mtPutC(mtLine, &mtLineLen, sizeof(mtLine), ' ');
        mtPutC(mtLine, &mtLineLen, sizeof(mtLine), 'r');
        mtPutHex(mtLine, &mtLineLen, sizeof(mtLine), e->read);
        mtPutC(mtLine, &mtLineLen, sizeof(mtLine), ' ');
        mtPutHex(mtLine, &mtLineLen, sizeof(mtLine), e->reread);
        mtPutC(mtLine, &mtLineLen, sizeof(mtLine), '\n');
    }
    mtTallyLen = 0;
    mtPutC(mtTally, &mtTallyLen, sizeof(mtTally), ' ');
    mtPutC(mtTally, &mtTallyLen, sizeof(mtTally), 'M');
    if (!mtRoundOk) {
        mtPutC(mtTally, &mtTallyLen, sizeof(mtTally), '?');
        return;
    }
    // Decimal without a division (the compiler runtime is in bank 0).
    uint32_t value = mtErrors;
    uint8_t started = 0;
    for (uint8_t i = 0; i < sizeof(mtPow10) / sizeof(mtPow10[0]); ++i) {
        char digit = '0';
        while (value >= mtPow10[i]) { value -= mtPow10[i]; ++digit; }
        if (digit != '0' || started || i == sizeof(mtPow10) / sizeof(mtPow10[0]) - 1) {
            mtPutC(mtTally, &mtTallyLen, sizeof(mtTally), digit);
            started = 1;
        }
    }
    if (mtBitsAll) {
        mtPutC(mtTally, &mtTallyLen, sizeof(mtTally), '/');
        mtPutHex(mtTally, &mtTallyLen, sizeof(mtTally), mtBitsAll);
    }
#if defined(STRESS_BLANK) && STRESS_BLANK
    mtPutC(mtTally, &mtTallyLen, sizeof(mtTally), ' ');
    mtPutC(mtTally, &mtTallyLen, sizeof(mtTally), 'n');
    mtPutC(mtTally, &mtTallyLen, sizeof(mtTally), 'o');
    mtPutC(mtTally, &mtTallyLen, sizeof(mtTally), 'd');
    mtPutC(mtTally, &mtTallyLen, sizeof(mtTally), 'm');
    mtPutC(mtTally, &mtTallyLen, sizeof(mtTally), 'a');
#endif
}

// The OS-off trap. With the OS ROM switched off, an NMI, RESET or IRQ/BRK
// takes its vector from the RAM under it ($FFFA-$FFFF), which nothing sets:
// $0000, where a $00 makes a BRK storm that leaves no trace of how it
// started (.7, 2026-12-02: always with the OS off, mostly in the RAM test's
// under-OS pages). So those vectors point at this handler, in the
// workspace's first page (tested from C, rebuilt each round; nothing else
// under test). Its first entry records the registers, the pushed P and PC
// (a BRK's PC is its address + 2), S and PORTB at mtW+MT_TRAP_REC, then it
// spins with IRQs masked: resetWdt() stops, main's IO timeout ends the run,
// and the core dump holds the record (tools/stress_core.py).
//   +0 $A5 once set   +1 kind: 1 NMI, 2 RESET, 3 IRQ/BRK   +2 A  +3 X  +4 Y
//   +5 P  +6 PC lo  +7 PC hi  +8 S  +9 (scratch)  +10 PORTB as read
#define MT_TRAP_CODE 0x40
#define MT_TRAP_REC 0xa0
// Entries: three of 6 bytes (pha; lda #kind; jmp common), then common.
MT_CODE static void mtInstallTrap(void) {
    volatile uint8_t *t = mtW + MT_TRAP_CODE;
    const uint16_t code = (uint16_t)(mtW + MT_TRAP_CODE), rec = (uint16_t)(mtW + MT_TRAP_REC);
    const uint16_t common = code + 18;
    uint8_t n = 0;
#define MT_ABS(op, a) do { t[n++] = (op); t[n++] = (uint8_t)(a); t[n++] = (uint8_t)((a) >> 8); } while (0)
    for (uint8_t kind = 1; kind <= 3; ++kind) {
        t[n++] = 0x48;                                // pha
        t[n++] = 0xa9; t[n++] = kind;                 // lda #kind
        MT_ABS(0x4c, common);                         // jmp common
    }
    t[n++] = 0x78;                                    // sei
    MT_ABS(0x8d, rec + 9);                            // sta rec+9      the kind
    MT_ABS(0xad, rec);                                // lda rec+0
    t[n++] = 0xc9; t[n++] = 0xa5;                     // cmp #$A5       recorded before?
    t[n++] = 0xf0; const uint8_t beqAt = n; t[n++] = 0;   // beq spin
    t[n++] = 0x68;                                    // pla            the entry's A
    MT_ABS(0x8d, rec + 2);
    MT_ABS(0x8e, rec + 3);                            // stx
    MT_ABS(0x8c, rec + 4);                            // sty
    MT_ABS(0xad, rec + 9);
    MT_ABS(0x8d, rec + 1);                            // the kind
    for (uint8_t i = 5; i <= 7; ++i) {                // P, PC lo, PC hi
        t[n++] = 0x68;                                // pla
        MT_ABS(0x8d, rec + i);
    }
    t[n++] = 0xba;                                    // tsx
    MT_ABS(0x8e, rec + 8);
    MT_ABS(0xad, 0xd301);                             // lda PORTB
    MT_ABS(0x8d, rec + 10);
    t[n++] = 0xa9; t[n++] = 0xa5;                     // lda #$A5
    MT_ABS(0x8d, rec);                                // sta rec+0      recorded
    t[beqAt] = (uint8_t)(n - (beqAt + 1));
    const uint16_t spin = code + n;
    MT_ABS(0x4c, spin);                               // spin: jmp spin
#undef MT_ABS
    // The vectors under the OS ROM ($FFFA NMI, $FFFC RESET, $FFFE IRQ/BRK).
    __asm__ volatile("sei" ::: "memory");
    *nmien = 0;
    *portb = 0xfe; *portb = 0xfe;
    // IRQ/BRK first: .7 crashed writing $FFFD here (2026-12-02), with the
    // BRK vector not yet set. Writes under the OS seem to be what fails there.
    volatile uint8_t *v = (volatile uint8_t *)0xfffa;
    for (int8_t kind = 2; kind >= 0; --kind) {
        const uint16_t entry = code + kind * 6;
        v[kind * 2] = (uint8_t)entry;
        v[kind * 2 + 1] = (uint8_t)(entry >> 8);
    }
    *portb = 0xff; *portb = 0xff;
    *nmien = 0x40;
    __asm__ volatile("cli" ::: "memory");
}

// Each round, after the workspace test (memtestRound() runs first in the
// round, so it's armed before any other test turns the OS off).
//
// -DSTRESS_BLANK=1 (STRESS_CFLAGS, spiffs/Makefile): ANTIC's DMA off for
// the whole run, from the first round on (SDMCTL, which the OS's VBI copies
// to DMACTL, and DMACTL itself): no display list, screen or font fetches.
// With the OS off, the font fetches read $E000 from the RAM under the OS,
// which main serves: .7 (2026-12-02) took bad opcode fetches with the OS
// off that no CPU access to $C000+ preceded. The screen goes black; main
// still logs it (it reads screen memory, not the display). The tally
// shows " nodma".
MT_CODE static void mtTrapSetup(void) {
    for (uint8_t i = 0; i < 16; ++i) mtW[MT_TRAP_REC + i] = 0;
#if defined(STRESS_BLANK) && STRESS_BLANK
    *sdmctl = 0;
    *dmactl = 0;
#endif
    mtInstallTrap();
}

MT_CODE static void mtRound1(void);

// One round over all of it, and its report (called from bank 0 via CART_CALL).
MT_CODE void memtestRound(void) {
    mtRound1();
    mtReport();
}

MT_CODE static void mtRound1(void) {
    mtRoundOk = (uint16_t)(mtPageAsmEnd - mtPageAsm) <= sizeof(mtW) - MT_CODE_OFS;
    if (!mtRoundOk) return;
    mtTestWorkspace();
    mtTrapSetup();                            // the workspace test wiped it
    const uint8_t wPage = (uint8_t)((uint16_t)mtW >> 8);   // and wPage + 1

    mtRegion = 'z'; mtBank = 0;
    mtBasePage(0x00, 0x00, 0x80, 0xff, 0);
    mtRegion = 's';
    mtBasePage(0x01, 0x00, 0x00, 0xff, MT_F_STACK);
    // Two bytes main itself writes into the Atari's RAM while stress runs
    // stay out (false errors otherwise, and worse: a page's restore would
    // undo main's write): $0249, PDIMSK, whose device bit main sets and
    // clears with each PBI interrupt (raiseInterrupt(), clearInterrupt();
    // restoring a stale PDIMSK under a raised interrupt leaves the OS
    // ignoring it), and $0600, the watchdog byte main clears once it reads
    // resetWdt()'s $DE there. Seen on .5, 2026-12-02: M errors at $0249 only,
    // bit 1, the board's device bit.
    mtRegion = 'b';
    mtBasePage(0x02, 0x00, 0x49, 0xff, 0);
    mtBasePage(0x02, 0x4a, 0x00, 0xff, 0);
    for (uint8_t page = 0x03; page < MT_BASE_TOP; ++page) {
        if (page == wPage || page == (uint8_t)(wPage + 1)) continue;
        if (page == 0x06) mtBasePage(page, 0x01, 0x00, 0xff, 0);
        else mtBasePage(page, 0, 0, 0xff, 0);
    }
#if MT_HAVE_CART
    // Nothing lives under the cartridge: no save, nothing to put back.
    mtRegion = 'c';
    for (uint8_t page = 0xa0; page < 0xc0; ++page) {
        mtPatternA(0, page);
        mtPatternB(1, mtRand(), mtRand());
        mtRun(page, 0, 0, 0xff, MT_F_CART | MT_F_FILL | MT_F_VERIFY, 2);
    }
#endif
    mtRegion = 'o';
    for (uint8_t page = 0xc0; page != 0; ++page)
        if (page < 0xd0 || page >= 0xd8) mtBasePage(page, 0, 0, 0xfe, 0);

    // Extended banks: each page with A and B, then B checked across all of
    // them. The banks are the PORTB indexes that read back their own
    // number in probeExtMem() (an alias reads the lowest index's).
    mtRegion = 'x';
    for (uint8_t i = 0; i < 32; ++i) {
        if (observedMap[i] != i) continue;
        mtBank = i;
        for (uint8_t page = 0x40; page < 0x80; ++page) {
            mtPatternA(0, page);
            mtRun(page, 0, 0, 0x83 | (i << 2), MT_F_FILL | MT_F_VERIFY, 1);
            mtPatternB(0, (uint8_t)(page + mtRound), (uint8_t)(i * 8 + 0x35) ^ mtRound);
            mtRun(page, 0, 0, 0x83 | (i << 2), MT_F_FILL, 1);
        }
    }
    for (uint8_t i = 0; i < 32; ++i) {
        if (observedMap[i] != i) continue;
        mtBank = i;
        for (uint8_t page = 0x40; page < 0x80; ++page) {
            mtPatternB(0, (uint8_t)(page + mtRound), (uint8_t)(i * 8 + 0x35) ^ mtRound);
            mtRun(page, 0, 0, 0x83 | (i << 2), MT_F_VERIFY, 1);
        }
    }
    ++mtRound;
}

// R-Time 8 clock (the board emulates one at $D5B9: main.cpp RTime8Clock),
// as SDX's driver talks to it: $D5B9 reads 0 when idle; writing a register
// number starts a command; then two writes set that register's high and low
// nibble, or two reads return them. Before each command the driver reads
// $D5B9 until it's 0 (it isn't right after a command), and so does this.
// Register 7, the first unused one above day of week (6), as SDX's
// detection uses. AtariMax build only: MegaCart takes any $D5xx write as a
// bank select (Maxflash decodes only $D500-$D51F).
#ifndef STRESS_MEGACART
#define RT_REG 7
#define RT_PER_ROUND 64
static volatile uint8_t * const rtc = (volatile uint8_t *)0xd5b9;
long rtErrors = 0, rtTimeouts = 0;
uint8_t rtPresent = 0, rtValue = 0;
// The first errors, for bank 0 to print: written, read back.
#define RT_LOGGED 8
uint8_t rtLogW[RT_LOGGED], rtLogR[RT_LOGGED], rtLogged = 0, rtPrinted = 0;

ST_CODE static uint8_t rtIdle(void) {
    for (uint16_t n = 0; n < 2000; ++n)
        if ((*rtc & 0x0f) == 0) return 1;
    return 0;
}

// Write v to register RT_REG and read it back: 0 ok, 1 mismatch, 2 never
// idle. got gets what came back.
// A gap after each $D5B9 access (11 NOPs, ~12 us): the board answers
// only once core 0 has taken the access from bmon (a write from the write
// ring, a read from the read ring, best effort), so back-to-back accesses can
// outrun it. A real R-Time 8 answers at once. In bus-cycle csim, with no gap
// ~40 of 64 checks a round failed, with 4 NOPs detection failed, with 11 none
// failed in 4,500. -DRT_TIGHT=1: no gap, to measure how fast the board keeps
// up.
#if defined(RT_TIGHT) && RT_TIGHT
#define RT_GAP()
#else
#define RT_GAP() delay()
#endif
ST_CODE static uint8_t rtCycle(uint8_t v, uint8_t *got) {
    if (!rtIdle()) return 2;
    *rtc = RT_REG; RT_GAP();
    *rtc = v >> 4; RT_GAP();
    *rtc = v & 0x0f; RT_GAP();
    if (!rtIdle()) return 2;
    *rtc = RT_REG; RT_GAP();
    uint8_t hi = *rtc & 0x0f; RT_GAP();
    uint8_t lo = *rtc & 0x0f; RT_GAP();
    *got = (uint8_t)((hi << 4) | lo);
    return *got == v ? 0 : 1;
}

ST_CODE void rtDetect(void) {
    uint8_t got;
    for (uint8_t tries = 0; tries < 3 && !rtPresent; ++tries)
        rtPresent = rtCycle(0x5a, &got) == 0 && rtCycle(0xa5, &got) == 0;
}

ST_CODE void testRtime8(void) {
    if (!rtPresent) return;
    for (uint8_t n = 0; n < RT_PER_ROUND; ++n) {
        uint8_t got = 0;
        rtValue += 0x3b;                      // every nibble value, both halves
        uint8_t r = rtCycle(rtValue, &got);
        if (r == 2) {
            ++rtTimeouts;
        } else if (r == 1) {
            ++rtErrors;
            if (rtLogged < RT_LOGGED) {
                rtLogW[rtLogged] = rtValue;
                rtLogR[rtLogged] = got;
                ++rtLogged;
            }
        }
    }
    *watchdog = 0xde;   // resetWdt(), without the call into bank 0
}
#endif

#if 0 
int mainNO() { 
    printf("HELLO\n");
    while(1) {
        resetWdt();
    }
}
#endif


#if defined(STRESS_LEADIN) && STRESS_LEADIN
// -DSTRESS_LEADIN=1 (stress-leadin.car.gz, boot configurations LEADIN and
// LEADIN64; main built -DHALT_STRESS=1 -DHALT_LEADIN=1, main.cpp
// leadinHold()): the lead-in suite for the A15 flip (TODO.md, "A held 6502
// loses A15"). Instead of the stress rounds, small stubs, each a lead-in
// into a halt (a write to $D301 or to the stack page) and then the held read,
// run round-robin, each held by main for HALT_LEADIN_US. Each stub writes
// 0x80 | the shot's id (from the mailbox, $06ED) to $06E0 just before its
// halting write; main holds only those halts. Interrupts are off from before
// the arming to after the hold (SEI, NMIEN 0): an interrupt's pushes would
// halt on the stack page and take the shot. Every held address has a copy of
// its byte at address ^ $8000, so a read that lost A15 latches the same byte
// (but see v5: a hold main serves can still end in a wrong byte).
//
// History: v1-v3 held at $90xx, the Atari's own RAM: no flip in ~80,000
// holds on .2. v4 added RAM under the OS ROM, BRK held at $FFFE and a timer
// IRQ through the OS's handler held at $C031: none in 45,000. v5 held reads
// main serves: main's PBI ROM at $DA0A (after its PHA at $DA09) flipped 9
// of 9 times at 1.7-3.7 ms; the cartridge's ROM with $BE (LDX abs,Y, the byte
// at $DA0A) held, 5 of 10 at 8-11 ms; with $EA, 1 of 10; with $60, $AD, $A9,
// none. v6 (main.cpp's comment lists the ids):
//   the held byte: STA $D301, then $BE and its eight one-bit neighbours,
//     in the cartridge and in $90xx RAM (the Atari's under LEADIN, main's
//     under LEADIN64);
//   where and what main drives: the $DA09 sequence (PHA, $BE held) in the
//     cartridge and in $D7xx (main's PBI RAM: main serves it, but MPD isn't
//     driven there), each with the PBI device off and on ($D1FF), in $90xx,
//     and main's PBI ROM itself at $DA0A (extSel_ and MPD driven); STA
//     $D301 then $BE at $D7xx (off/on) and in the cartridge (on).
//   ANTIC's DMA off during each shot on a random half of boots.
//   v7: v6's DMA-off LEADIN64 boot flipped only at $DA0A (1569 of 1569, at
//   1.2-1.9 ms), never at $D7xx (main's too, the device on or off) nor in
//   the cartridge: of what main drives, only $DA0A gets MPD. So main edits
//   the held page's control word for the hold (the ctrl mode, box +14):
//   $DA0A without MPD, with MPD only, with nothing, without the data; and
//   MPD added at the cartridge, $D7xx and $90xx (main.cpp: 40-46).
//   v8: two controls, in every configuration, for the A/B table: 47 the
//   cartridge's STA $D301 held at an RTS ($60: main serves a "light" byte,
//   0% in v5) and 48 BRK held at the IRQ vector's fetch, $FFFE (the Atari's
//   own OS ROM serves it, 0 of ~3,500 in v4; mirror $7FFE; VIMIRQ points at
//   an RTI; it halts on the stack page, HALT_STRESS).
//   v9: the light byte. v7 showed the decay's rate following what the data
//   bus carries through the hold, and a light byte ($60) never flipped. So
//   main serves $00 through the hold and the real byte only for its last
//   50 us (the 6502 latches the released cycle's byte alone): 52 $DA0A,
//   53 the cartridge's STA $D301;$BE, 54 $D7xx's, 55 $90xx's (the Atari's
//   own RAM under LEADIN: there the swap does nothing, a control).
//   v9 also drops v6's DRAM-under toggling (ids 30-38, 50, 51, 58 no more).
//   v10: v9's light byte helped the cartridge and $90xx (0 of 480 on .1)
//   but not $D7xx (91%) nor $DA0A (MPD: 100%; there v7's 42, nothing
//   driven, the FP ROM alone, slows it ~10x). $D7xx has no device behind
//   it, so main may drive data without extSel_: 56 $D7xx $00 without
//   extSel_, 57 $D7xx nothing driven (the bus floats), 30 $90xx with extSel_
//   and data off (the Atari's DRAM answers, under LEADIN64 too). All get
//   their lines back 200 us and the real byte 50 us before the release.
//   v11 (2026-12-12): 56 dropped (main driving a byte without extSel_). .1's
//   analyzer answered v10's question: with nothing driven, a held $D71C read
//   $FF (the XL's pull-ups, not its DRAM), so 56 fought nothing; it isn't a
//   candidate rule (the light byte, 52-55, is).
//   Contention: main's cartridge is virtual (the MMU maps the Atari's DRAM
//   at $A000-$BFFF and extSel_ takes each read), so if the DRAM answers a
//   held read until extSel_ lands, the bits where its byte differs from
//   main's fight on every held cycle. On even rounds the DRAM under the
//   stub block holds the same bytes as the cartridge, on odd rounds their
//   complement (the cartridge's shots tallied as id + 30). Written by a
//   routine in RAM ($8F00) with the cartridge off ($D510), as the RAM test
//   does.
#ifdef STRESS_MEGACART
#error "STRESS_LEADIN: the AtariMax build only (MegaCart's cartridge covers $8000-$BFFF)"
#endif
#define LD_VERSION 11
#define LD_CODE CART_BANK(6)
#define LD_RODATA __attribute__((section(".bank6.rodata")))
#define LD_CALL(function) CART_CALL(6, (function))
#define LD_SLOTS 60
#define LD_UNDER_SRC 0x8e00   // the bytes for the DRAM under $A000-$A0FF
#define LD_UNDER_RTN 0x8f00   // the routine that writes them
#define LD_BYTES 9
static volatile uint8_t * const ldBox = (volatile uint8_t *)0x06e0;
#define LD_ARM 0
#define LD_VER 1
#define LD_HELD 2
#define LD_RESULT 4
#define LD_ONSET 5
#define LD_PORTB 7
#define LD_JMP 8
#define LD_SHOT_PORTB 10   // PORTB for the shot
#define LD_SAVE_PORTB 11   // PORTB to go back to
#define LD_FLAGS 12        // bit 0: ANTIC's DMA off for the shot (this boot)
#define LD_ID 13           // 0x80 | the shot's id: the stubs arm with it
#define LD_CTRL 14         // the ctrl mode: main's lines at the held read for the hold
#define LD_NO_MPD 0x01
#define LD_NO_EXTSEL 0x02
#define LD_NO_DATA 0x04
#define LD_ADD_MPD 0x08
#define LD_LIGHT 0x10      // v9: main serves $00 through the hold, the real byte for its last 50 us
// $06F0-$06FD: the held instructions' scratch operand ($06FE/$06FF: the
// sled's, at boot).
//
// The stubs, 16 bytes each from +$10 of their block: 0-8 STA $D301 then
// held byte n, 9 PHA then $BE. Held at +12 (STA) or +10 (PHA).
//   LDA $06ED; STA $06E0 (arm); LDA $06E7 (PORTB's value); the lead-in;
//   the held instruction; (PLA;) RTS
#define LD_STUB_OFS(n) (0x10 + 0x10 * (n))
#define LD_HELD_STA 12
#define LD_HELD_PHA 10
#define LD_PRE 0xad, 0xed, 0x06, 0x8d, 0xe0, 0x06, 0xad, 0xe7, 0x06
LD_RODATA static const uint8_t ldStubBytes[10][16] = {
    {LD_PRE, 0x8d, 0x01, 0xd3, 0xbe, 0xf0, 0x06, 0x60},   // sta $d301; ldx $06f0,y
    {LD_PRE, 0x8d, 0x01, 0xd3, 0xbf, 0xf0, 0x06, 0x60},   // lax $06f0,y
    {LD_PRE, 0x8d, 0x01, 0xd3, 0xbc, 0xf0, 0x06, 0x60},   // ldy $06f0,x
    {LD_PRE, 0x8d, 0x01, 0xd3, 0xba, 0x60},               // tsx
    {LD_PRE, 0x8d, 0x01, 0xd3, 0xb6, 0xf0, 0x60},         // ldx $f0,y
    {LD_PRE, 0x8d, 0x01, 0xd3, 0xae, 0xf0, 0x06, 0x60},   // ldx $06f0
    {LD_PRE, 0x8d, 0x01, 0xd3, 0x9e, 0xf0, 0x06, 0x60},   // shx $06f0,y (writes the scratch)
    {LD_PRE, 0x8d, 0x01, 0xd3, 0xfe, 0xf0, 0x06, 0x60},   // inc $06f0,x
    {LD_PRE, 0x8d, 0x01, 0xd3, 0x3e, 0xf0, 0x06, 0x60},   // rol $06f0,x
    {LD_PRE, 0x48, 0xbe, 0xf0, 0x06, 0x68, 0x60},         // pha; ldx $06f0,y; pla
};
// The same in the cartridge's ROM (main serves it), assembled.
#define LD_CART_PRE "lda 0x06ed\n\tsta 0x06e0\n\tlda 0x06e7\n\t"
#define LD_CART_STA(held) ".balign 16, 0xea\n" LD_CART_PRE "sta 0xd301\n\t" held "\n\trts\n"
__asm__(
    ".section .bank6.rodata.ldcart,\"a\",@progbits\n"
    ".balign 256, 0xea\n"
    ".globl ldCartStubs\n"
    "ldCartStubs:\n"
    ".fill 16, 1, 0xea\n"
    LD_CART_STA("ldx 0x06f0,y")
    LD_CART_STA(".byte 0xbf, 0xf0, 0x06")      // lax abs,y
    LD_CART_STA("ldy 0x06f0,x")
    LD_CART_STA("tsx")
    LD_CART_STA("ldx 0xf0,y")
    LD_CART_STA("ldx 0x06f0")
    LD_CART_STA(".byte 0x9e, 0xf0, 0x06")      // shx abs,y
    LD_CART_STA("inc 0x06f0,x")
    LD_CART_STA("rol 0x06f0,x")
    ".balign 16, 0xea\n" LD_CART_PRE "pha\n\tldx 0x06f0,y\n\tpla\n\trts\n"
    LD_CART_STA("")                            // v8: held at the RTS ($60)
    ".balign 256, 0xea\n"
    ".text\n");
extern const uint8_t ldCartStubs[];
#define LD_RAM_STUBS 0x9000   // $9000: JMP ($06E8), the dispatcher; stubs from $9010
#define LD_D7_STUBS 0xd700    // main's PBI RAM ($D600-$D7FF), its shadow
#define LD_PBI_STUB 0x90c0
#define LD_BRK_STUB 0x90d0
#define LD_BRK_HANDLER 0x90df   // RTI
LD_RODATA static const uint8_t ldBrkStub[] = {
    0xad, 0xed, 0x06, 0x8d, 0xe0, 0x06,          // arm
    0x00, 0xea,                                   // brk (and its padding byte)
    0x60};                                        // rts
static volatile uint16_t * const ldVimirq = (volatile uint16_t *)0x0216;
// VIMIRQ to put back before the shot's CLI (0: none): the BRK shot points it
// at an RTI, and a real IRQ (main's PBI interrupt) after the CLI would find
// that RTI, never be acknowledged, and fire again and again.
static uint16_t ldVimirqRestore;
LD_RODATA static const uint8_t ldPbiStub[] = {
    0xad, 0xed, 0x06, 0x8d, 0xe0, 0x06,          // arm (target mode: the id has 0x40)
    0xa0, 0x00,                                   // ldy #0
    0x20, 0x06, 0xda,                             // jsr RESTORE_REGS_AND_RETURN ($DA06)
    0x60};                                        // rts

// $8F00: cartridge off, copy $8E00-$8EFF to the DRAM at $A000-$A0FF, read
// it back (mismatches to $8F80), bank 6 back on (AtariMax: a write to
// $D5nn selects by its address).
LD_RODATA static const uint8_t ldUnderRtn[] = {
    0x8d, 0x10, 0xd5,             // sta $d510      cartridge off
    0xa0, 0x00,                   // ldy #0
    0xb9, 0x00, 0x8e,             // lda $8e00,y
    0x99, 0x00, 0xa0,             // sta $a000,y
    0xc8,                         // iny
    0xd0, 0xf7,                   // bne
    0xa2, 0x00,                   // ldx #0
    0xb9, 0x00, 0xa0,             // lda $a000,y
    0xd9, 0x00, 0x8e,             // cmp $8e00,y
    0xf0, 0x01,                   // beq +1
    0xe8,                         // inx
    0xc8,                         // iny
    0xd0, 0xf4,                   // bne
    0x8e, 0x80, 0x8f,             // stx $8f80      mismatches
    0x8d, 0x06, 0xd5,             // sta $d506      bank 6 back
    0x60};                        // rts
uint16_t ldUnderBad = 0;
uint8_t ldUnderNow = 0xff, ldDa0aNative = 0;

uint16_t ldShots[LD_SLOTS], ldFlips[LD_SLOTS];
uint16_t ldBad = 0, ldMirrorBad = 0;
uint8_t ldLastBad = 0;
long ldRounds = 0;

// Byte copies through volatile pointers (no memcpy call out of this bank).
LD_CODE static void ldPut(uint16_t at, uint8_t v) {
    *(volatile uint8_t *)at = v;
    *(volatile uint8_t *)(at ^ 0x8000) = v;
}
LD_CODE static void ldPutStubs(uint16_t base) {
    for (uint16_t i = 0x10; i < 0x10 + 0x10 * 10; i++) ldPut(base + i, 0xea);   // (not +0: $9000's dispatcher)
    for (uint8_t n = 0; n < 10; n++)
        for (uint8_t i = 0; i < 16; i++) ldPut(base + LD_STUB_OFS(n) + i, ldStubBytes[n][i]);
}

LD_CODE void ldSetup(void) {
    for (uint16_t i = 0; i < 256; i++) ldPut(0x9000 + i, 0xea);   // NOP
    ldPut(0x9000, 0x6c); ldPut(0x9001, 0xe8); ldPut(0x9002, 0x06);   // jmp ($06e8)
    ldPutStubs(LD_RAM_STUBS);
    ldPutStubs(LD_D7_STUBS);
    for (uint8_t i = 0; i < sizeof ldPbiStub; i++) ldPut(LD_PBI_STUB + i, ldPbiStub[i]);
    for (uint8_t i = 0; i < sizeof ldBrkStub; i++) ldPut(LD_BRK_STUB + i, ldBrkStub[i]);
    ldPut(LD_BRK_HANDLER, 0x40);                                    // rti
    // The OS ROM's IRQ vector at ^ $8000 ($7FFE), the BRK shot's mirror.
    for (uint16_t a = 0xfffe; a != 0; a++) *(volatile uint8_t *)(a ^ 0x8000) = *(volatile uint8_t *)a;
    {
        const uint16_t cart = (uint16_t)(uintptr_t)ldCartStubs;
        for (uint16_t i = 0; i < 256; i++)
            *(volatile uint8_t *)((cart + i) ^ 0x8000) = *(volatile uint8_t *)(cart + i);
    }
    // Main's PBI ROM's held bytes ($DA00-$DA1F to $5A00), read with the
    // device selected.
    __asm__ volatile("sei\n\tlda #0\n\tsta 0xd40e" : : : "a", "p", "memory");
    *(volatile uint8_t *)0xd1ff = 0x02;
    for (uint16_t a = 0xda00; a < 0xda20; a++) *(volatile uint8_t *)(a ^ 0x8000) = *(volatile uint8_t *)a;
    *(volatile uint8_t *)0xd1ff = 0x00;
    __asm__ volatile("lda #0x40\n\tsta 0xd40e\n\tcli" : : : "a", "p", "memory");
    ldBox[LD_ARM] = 0;
    ldBox[LD_VER] = LD_VERSION;
    ldBox[LD_FLAGS] = *(volatile uint8_t *)0xd20a & 1;   // ANTIC's DMA this boot (RANDOM)
    for (uint8_t i = 0; i < sizeof ldUnderRtn; i++) *(volatile uint8_t *)(LD_UNDER_RTN + i) = ldUnderRtn[i];
    ldDa0aNative = *(volatile uint8_t *)0xda0a;          // the FP ROM's byte there (device off)
}

// The DRAM under the stub block: the cartridge's bytes (complement 0) or
// their complement (0xff).
LD_CODE static void ldUnder(uint8_t complement) {
    if (ldUnderNow == complement) return;
    const uint16_t cart = (uint16_t)(uintptr_t)ldCartStubs;
    for (uint16_t i = 0; i < 256; i++)
        *(volatile uint8_t *)(LD_UNDER_SRC + i) = *(volatile uint8_t *)(cart + i) ^ complement;
    __asm__ volatile("sei\n\tjsr 0x8f00\n\tcli" : : : "a", "x", "y", "p", "memory");
    ldUnderBad += *(volatile uint8_t *)0x8f80;
    ldUnderNow = complement;
}

// One shot: arm with id (| 0x40 for target mode), run the stub at entry,
// held at held, the PBI device selected or not. Interrupts on again after.
LD_CODE static void ldFireCtrl(uint8_t id, uint16_t entry, uint16_t held, uint8_t pbi, uint8_t ctrl) {
    ldBox[LD_CTRL] = ctrl;
    ldBox[LD_HELD] = (uint8_t)held; ldBox[LD_HELD + 1] = (uint8_t)(held >> 8);
    ldBox[LD_JMP] = (uint8_t)entry; ldBox[LD_JMP + 1] = (uint8_t)(entry >> 8);
    ldBox[LD_RESULT] = 0xff;
    ldBox[LD_ID] = 0x80 | id;
    const uint8_t portb = *(volatile uint8_t *)0xd301;
    ldBox[LD_SAVE_PORTB] = portb;
    ldBox[LD_SHOT_PORTB] = portb;
    ldBox[LD_PORTB] = portb;
    __asm__ volatile("sei" : : : "p", "memory");
    if (pbi) *(volatile uint8_t *)0xd1ff = 0x02;
    __asm__ volatile(
        "lda #0\n\t"
        "sta 0xd40e\n\t"        // NMIEN off: no VBI pushes
        "lda 0x06ec\n\t"
        "and #1\n\t"
        "beq 1f\n\t"
        "lda #0\n\t"
        "sta 0xd400\n"           // DMACTL: ANTIC's DMA off (this boot)
        "1:\n\t"
        "ldx #0\n\t"
        "ldy #0\n\t"
        "sec\n\t"
        "jsr 0x9000\n\t"
        "lda 0x022f\n\t"
        "sta 0xd400\n\t"        // DMACTL from its shadow, SDMCTL
        "lda #0x40\n\t"
        "sta 0xd40e\n\t"        // the OS's NMIEN (VBI)
        : : : "a", "x", "y", "p", "memory");
    if (pbi) *(volatile uint8_t *)0xd1ff = 0x00;
    if (ldVimirqRestore) { *ldVimirq = ldVimirqRestore; ldVimirqRestore = 0; }
    __asm__ volatile("cli" : : : "p", "memory");
    const uint8_t r = ldBox[LD_RESULT];
    const uint8_t slot = id & 0x3f;   // < LD_SLOTS
    ldShots[slot]++;
    if (r == 1 || r == 2) ldFlips[slot]++;
    // 3 a wrong-page halt, 4 held address unseen, $ff main never saw it
    if (r > 2) { ldBad++; ldLastBad = r; }
    ldBox[LD_ARM] = 0;   // a shot main never took stays unarmed
    ldBox[LD_CTRL] = 0;
}
#define ldFire(id, entry, held, pbi) ldFireCtrl((id), (entry), (held), (pbi), 0)

LD_CODE void ldRound(void) {
    const uint16_t cart = (uint16_t)(uintptr_t)ldCartStubs;
    // v9: no more DRAM-under toggling (v6's contention test: no effect;
    // the ids stay put). Not a race, as first suspected: csim's CIMs in
    // cartridge code at a run's very end were its exit detaching the bus
    // under a held shot (AGENTS.md's end-of-run CIM).
    const uint8_t cx = 0;
    for (uint8_t n = 0; n < LD_BYTES; n++) {
        const uint16_t c = cart + LD_STUB_OFS(n), r = LD_RAM_STUBS + LD_STUB_OFS(n);
        ldFire(cx + n, c, c + LD_HELD_STA, 0);
        ldFire(10 + n, r, r + LD_HELD_STA, 0);
    }
    const uint16_t cp = cart + LD_STUB_OFS(9), dp = LD_D7_STUBS + LD_STUB_OFS(9), rp = LD_RAM_STUBS + LD_STUB_OFS(9);
    ldFire(cx + 20, cp, cp + LD_HELD_PHA, 0);
    ldFire(cx + 21, cp, cp + LD_HELD_PHA, 1);
    ldFire(22, dp, dp + LD_HELD_PHA, 0);
    ldFire(23, dp, dp + LD_HELD_PHA, 1);
    ldFire(24, rp, rp + LD_HELD_PHA, 0);
    ldFire(0x40 | 25, LD_PBI_STUB, 0xda0a, 1);
    const uint16_t ds = LD_D7_STUBS + LD_STUB_OFS(0), cs = cart + LD_STUB_OFS(0);
    ldFire(26, ds, ds + LD_HELD_STA, 0);
    ldFire(27, ds, ds + LD_HELD_STA, 1);
    ldFire(cx + 28, cs, cs + LD_HELD_STA, 1);
    // v7: what main drives at the held read.
    ldFireCtrl(0x40 | 40, LD_PBI_STUB, 0xda0a, 1, LD_NO_MPD);
    ldFireCtrl(0x40 | 41, LD_PBI_STUB, 0xda0a, 1, LD_NO_EXTSEL | LD_NO_DATA);
    ldFireCtrl(0x40 | 42, LD_PBI_STUB, 0xda0a, 1, LD_NO_MPD | LD_NO_EXTSEL | LD_NO_DATA);
    ldFireCtrl(0x40 | 43, LD_PBI_STUB, 0xda0a, 1, LD_NO_DATA);
    ldFireCtrl(44, cs, cs + LD_HELD_STA, 0, LD_ADD_MPD);
    ldFireCtrl(45, ds, ds + LD_HELD_STA, 0, LD_ADD_MPD);
    {
        const uint16_t rs = LD_RAM_STUBS + LD_STUB_OFS(0);
        ldFireCtrl(46, rs, rs + LD_HELD_STA, 0, LD_ADD_MPD);
    }
    // v9: the light byte through the hold.
    ldFireCtrl(0x40 | 52, LD_PBI_STUB, 0xda0a, 1, LD_LIGHT);
    ldFireCtrl(53, cs, cs + LD_HELD_STA, 0, LD_LIGHT);
    ldFireCtrl(54, ds, ds + LD_HELD_STA, 0, LD_LIGHT);
    {
        const uint16_t rs = LD_RAM_STUBS + LD_STUB_OFS(0);
        ldFireCtrl(55, rs, rs + LD_HELD_STA, 0, LD_LIGHT);
    }
    // v10: $D7xx without extSel_; $90xx answered by the Atari's DRAM.
    // (v11: 56, $D7xx $00 without extSel_, dropped: see the header.)
    ldFireCtrl(57, ds, ds + LD_HELD_STA, 0, LD_NO_EXTSEL | LD_NO_DATA);
    {
        const uint16_t rs = LD_RAM_STUBS + LD_STUB_OFS(0);
        ldFireCtrl(30, rs, rs + LD_HELD_STA, 0, LD_NO_EXTSEL | LD_NO_DATA);
    }
    // v8's controls: main serving a light byte, and the Atari's own ROM.
    {
        const uint16_t ls = cart + LD_STUB_OFS(10);
        ldFire(47, ls, ls + LD_HELD_STA, 0);
        __asm__ volatile("sei" : : : "p", "memory");
        ldVimirqRestore = *ldVimirq;   // ldFire() puts it back before its CLI
        *ldVimirq = LD_BRK_HANDLER;
        ldFire(48, LD_BRK_STUB, 0xfffe, 0);
    }
    volatile uint8_t *a = (volatile uint8_t *)0x9000, *b = (volatile uint8_t *)0x1000;
    for (uint16_t i = 0; i < 256; i++)
        if (a[i] != b[i]) { ldMirrorBad++; b[i] = a[i]; }
    ldRounds++;
    *watchdog = 0xde;
}

static void ldMain(void) {
    printf("\n\nLEADIN v%d: held bytes, $D7 vs\ncart vs $DA0A; ramtop $%02x portb $%02x\n", LD_VERSION,
           OS.ramtop, *(volatile uint8_t *)0xd301);
    LD_CALL(ldSetup);
    printf("cart $%04x dma %s; $DA0A native $%02x\nflips: cart = ~, $90, 20-28\n", (unsigned)(uintptr_t)ldCartStubs,
           (ldBox[LD_FLAGS] & 1) ? "off" : "on", ldDa0aNative);
    while (1) {
        LD_CALL(ldRound);
        if ((ldRounds & 31) == 0) {
            uint16_t c = 0, cn = 0, r = 0;
            for (uint8_t n = 0; n < LD_BYTES; n++) { c += ldFlips[n]; cn += ldFlips[30 + n]; r += ldFlips[10 + n]; }
            printf("%ld %u %u %u:", ldRounds, c, cn, r);
            for (uint8_t n = 20; n < 29; n++) printf(" %u", ldFlips[n]);
            printf(" |");
            for (uint8_t n = 40; n < 49; n++) printf(" %u", ldFlips[n]);
            printf(" |");
            for (uint8_t n = 52; n < 56; n++) printf(" %u", ldFlips[n]);
            printf(" | %u %u %u", ldFlips[56], ldFlips[57], ldFlips[30]);
            if (ldBad) printf(" B%u/%02x", ldBad, ldLastBad);
            if (ldMirrorBad) printf(" M%u", ldMirrorBad);
            if (ldUnderBad) printf(" U%u", ldUnderBad);
            printf("\n");
        }
    }
}
#endif

#if defined(STRESS_PORTB) && STRESS_PORTB
// ===========================================================================
// The PORTB storm (2026-12-22, -DSTRESS_PORTB=1: its own cartridge,
// stress-portb.car.gz; boot configuration PORTB_STRESS). .1's x.bat
// failures under exp-align-all's 0/0 timing (CORE1_ALIGN_HEAD_NOPS=0,
// CORE1_ALIGN_WR_NOPS=0: core 1's write sample, P5, two cycles earlier
// than master's) were single reads of $00 in the bank window ($7F96-$7FDC)
// with memory right after: as if the window held the wrong bank for a
// moment. A PORTB byte sampled while the 6502's data was still moving
// would do that: core 1 maps the window from the byte it sampled, until
// the next PORTB write. Here PORTB is written as fast as the 6502 can, each
// write followed by a read of PB_PROBE in the window, checked against the
// byte that select's bank holds (seeded per select first). A mismatch names
// the select written and the bank that answered (what core 1 must have
// sampled). Two forms of the write, for the byte on the bus the cycle
// before it: STX/STY abs ($D3, the address's high byte) and STA abs,X (a
// dummy read of $D301: the PIA drives the old PORTB). IRQs and NMIs off,
// ANTIC's DMA on.
#define PB_CODE CART_BANK(7)
#define PB_CALL(function) CART_CALL(7, (function))
#define PB_PROBE "$7fdc"
static volatile uint8_t * const pbProbe = (volatile uint8_t *)0x7fdc;
static inline uint8_t pbSel(uint8_t i) { return 0x83 | (uint8_t)(i << 2); }   // OS, BASIC off, self test off kept
uint8_t pbMap[32];                       // what each select reads at PB_PROBE
uint8_t pbExt[32];                       // that select maps a bank of its own (not base RAM)
__attribute__((used)) volatile uint8_t pbA, pbB, pbEA, pbEB, pbCount, pbGot, pbWhich;
uint32_t pbSwitches = 0, pbErrors = 0, pbErrAbs = 0, pbErrAbsX = 0;
uint16_t pbErrBySel[32];                 // by the select that was written
long pbRounds = 0;
uint8_t pbMapBad = 0;
#define PB_LOGS 64
uint8_t pbLogged = 0;

PB_CODE static void pbSeed(void) {
    for (int8_t i = 31; i >= 0; i--) {
        *portb = pbSel(i);
        *pbProbe = (uint8_t)i;
    }
    *portb = 0xff;
    *pbProbe = 0xba;
    for (uint8_t i = 0; i < 32; i++) {
        *portb = pbSel(i);
        pbMap[i] = *pbProbe;
    }
    *portb = 0xff;
    for (uint8_t i = 0; i < 32; i++) pbExt[i] = pbMap[i] != 0xba;
}

// One pair, pbCount passes of A then B. pbWhich: 0 clean, 1 A's read
// wrong, 2 B's (pbGot what it read, pbCount the passes left).
PB_CODE static void pbRunAbs(void) {
    __attribute__((leaf)) asm volatile(
        "ldx pbA\n\t"
        "ldy pbB\n\t"
        ".L%=:\n\t"
        "stx $d301\n\t"
        "lda " PB_PROBE "\n\t"
        "cmp pbEA\n\t"
        "bne .EA%=\n\t"
        "sty $d301\n\t"
        "lda " PB_PROBE "\n\t"
        "cmp pbEB\n\t"
        "bne .EB%=\n\t"
        "dec pbCount\n\t"
        "bne .L%=\n\t"
        "lda #0\n\t"
        "beq .D%=\n\t"
        ".EA%=:\n\t"
        "sta pbGot\n\t"
        "lda #1\n\t"
        "bne .D%=\n\t"
        ".EB%=:\n\t"
        "sta pbGot\n\t"
        "lda #2\n\t"
        ".D%=:\n\t"
        "sta pbWhich\n\t"
        "lda #$ff\n\t"
        "sta $d301\n\t"
        ::: "a", "x", "y", "p", "memory");
}
PB_CODE static void pbRunAbsX(void) {
    __attribute__((leaf)) asm volatile(
        "ldx #0\n\t"
        ".L%=:\n\t"
        "lda pbA\n\t"
        "sta $d301,x\n\t"
        "lda " PB_PROBE "\n\t"
        "cmp pbEA\n\t"
        "bne .EA%=\n\t"
        "lda pbB\n\t"
        "sta $d301,x\n\t"
        "lda " PB_PROBE "\n\t"
        "cmp pbEB\n\t"
        "bne .EB%=\n\t"
        "dec pbCount\n\t"
        "bne .L%=\n\t"
        "lda #0\n\t"
        "beq .D%=\n\t"
        ".EA%=:\n\t"
        "sta pbGot\n\t"
        "lda #1\n\t"
        "bne .D%=\n\t"
        ".EB%=:\n\t"
        "sta pbGot\n\t"
        "lda #2\n\t"
        ".D%=:\n\t"
        "sta pbWhich\n\t"
        "lda #$ff\n\t"
        "sta $d301\n\t"
        ::: "a", "x", "y", "p", "memory");
}

// The read storm (2026-12-22): no PORTB writes, no halts. cmphalt's
// compare reads its second buffer with LDA ($86),Y: the cycle before the
// data read fetches the pointer's high byte at $0087, and every one of .1's
// bad reads was at $7F96-$7FDC, where A8-A14 all rise at once from it. The
// same instruction (the pointer in the same zero page bytes, saved and put
// back) over every page of $4000-$7FFF (base RAM, PORTB $FF), filled with
// lo ^ hi ^ $5A, errors counted by page. The fill depends on the page: .1's
// trigger caught core 1 reading A11 low on such a read (2026-12-23: $77BC
// for $7FBC, the 6502 driving $7FBC on the logic analyzer), and with a
// fill of lo ^ $5A alone (until then) a wrong high address bit read the
// same byte: the storms couldn't see it. A wrong read names its source
// page: got ^ lo ^ $5A.
__attribute__((used)) volatile uint8_t prHi, prExp, prGot, prY, prBad, prVariant;
uint32_t prReads = 0, prErrors = 0;
uint16_t prErrByPage[64];
uint8_t prLogHi[PB_LOGS], prLogY[PB_LOGS], prLogGot[PB_LOGS];
uint8_t prLogN = 0;
long prRounds = 0;

PB_CODE static void prFill(void) {
    for (uint16_t a = 0x3f00; a < 0x8000; a++) *(volatile uint8_t *)a = (uint8_t)a ^ (uint8_t)(a >> 8) ^ 0x5a;   // the window and $3F (a control)
}
PB_CODE static void prRunPage(void) {
    __attribute__((leaf)) asm volatile(
        "lda $86\n\t"
        "pha\n\t"
        "lda $87\n\t"
        "pha\n\t"
        "lda #0\n\t"
        "sta $86\n\t"
        "lda prHi\n\t"
        "sta $87\n\t"
        "lda $83\n\t"
        "pha\n\t"
        "lda $8d\n\t"
        "pha\n\t"
        "ldy #0\n\t"
        "lda prVariant\n\t"
        "bne .Z%=\n\t"
        // Variant A: the byte compared in A (as llvm-mos's rebuilt loop
        // did: 60 clean loops at 0/0).
        ".L%=:\n\t"
        "tya\n\t"
        "eor #$5a\n\t"
        "eor prHi\n\t"
        "sta prExp\n\t"
        "lda ($86),y\n\t"
        "cmp prExp\n\t"
        "bne .E%=\n\t"
        "iny\n\t"
        "bne .L%=\n\t"
        "beq .K%=\n\t"
        // Variant B: cmphalt's loop as it failed ($28E0-$28EB): a zero
        // page store, the read, the byte stored to zero page at once ($83),
        // compared from there.
        ".Z%=:\n\t"
        "tya\n\t"
        "eor #$5a\n\t"
        "eor prHi\n\t"
        "sta $8d\n\t"
        "lda ($86),y\n\t"
        "sta $83\n\t"
        "ldx $8d\n\t"
        "cpx $83\n\t"
        "bne .E%=\n\t"
        "iny\n\t"
        "bne .Z%=\n\t"
        ".K%=:\n\t"
        "lda #0\n\t"
        "sta prBad\n\t"
        "beq .D%=\n\t"
        ".E%=:\n\t"
        "sta prGot\n\t"
        "sty prY\n\t"
        "lda #1\n\t"
        "sta prBad\n\t"
        ".D%=:\n\t"
        "pla\n\t"
        "sta $8d\n\t"
        "pla\n\t"
        "sta $83\n\t"
        "pla\n\t"
        "sta $87\n\t"
        "pla\n\t"
        "sta $86\n\t"
        ::: "a", "x", "y", "p", "memory");
}
// Page $7F mostly (x.bat's ~94k reads of $7F96-$7FDC per failure under
// 0/0), with $7E and $3F as controls now and then, the whole window once a
// round; half the passes with ANTIC's DMA off, as x.bat runs (SDX_600XL's
// boot keys: POKE 559,0).
uint32_t prErrDmaOff = 0, prErrB = 0;
uint16_t prErr3f = 0;
PB_CODE static void prPage(uint8_t hi, uint8_t dmaOff) {
    prHi = hi;
    prRunPage();
    if (prBad) {
        prErrors++;
        if (dmaOff) prErrDmaOff++;
        if (prVariant) prErrB++;
        if (hi >= 0x40) prErrByPage[hi - 0x40]++; else prErr3f++;
        prReads += prY;
        if (prLogN < PB_LOGS) {
            prLogHi[prLogN] = hi;
            prLogY[prLogN] = prY;
            prLogGot[prLogN] = prGot;
            prLogN++;
        }
    } else {
        prReads += 256;
    }
}
// Variant C (2026-12-23): cmphalt's compare loop itself ($2896-$28EE in
// the build that failed), instruction for instruction, at its buffers'
// addresses ($79E2 and $7DE4, cmphalt.ld). It differs from A and B where
// they didn't fail: the pointer steps by one each byte and is rebuilt in
// zero page every pass (STA $87 of $7F and STX $86 a few cycles before
// LDA ($86),Y reads them back), and each pass reads the first buffer
// first (LDA ($84),Y, $7Bxx). Every .1 failure (14 by 12-23 18:00) was
// that second read, $7F8C-$7FDC, with A11 low. Both buffers hold the
// second's fill (lo ^ hi ^ $5A of $7DE4+i), i = 0-$21B (the second up to
// $7FFF), so a byte from the wrong page differs.
#define PC_N 0x21c
// The variants (2026-12-24): what in C makes A11 late? Each removes one
// thing C does and B doesn't, and runs interleaved with C, pass by pass,
// so all four share whatever the machine is doing at the time:
//   C  cmphalt's loop, verbatim;
//   N  C without the first buffer's read: LDA ($84),Y (its $0084/$0085
//      reads and the $7Bxx read, 7 cycles before the bad one) replaced by
//      the expected byte computed from the pointer (LDA $83 / EOR $87 /
//      EOR #$5A); STA $8D / LDA ($86),Y as in C;
//   3  C with its first buffer at $71E2: the read 7 cycles before at
//      $73xx (A11 low) instead of $7Bxx (A11 high);
//   L  B with the pointer's low byte $80 (B's is $00): $0086 reads $80,
//      Y 0-$7F, so $7F80-$7FFF; the pointer set once a page, not every byte.
#define PV_C 0
#define PV_N 1
#define PV_3 2
#define PV_L 3
__attribute__((used)) volatile uint8_t pcBad, pcGot, pcWant, pcLo, pcHi, pcLo1, pcHi1;
uint32_t pcReads = 0, pcErrors = 0, pcErrDmaOff = 0;
uint32_t pvReads[4], pvErrors[4], pvErrDmaOff[4];
uint8_t pcLogLo[PB_LOGS], pcLogHi[PB_LOGS], pcLogGot[PB_LOGS], pcLogWant[PB_LOGS], pcLogHi1[PB_LOGS], pcLogVar[PB_LOGS];
uint8_t pcLogN = 0;
PB_CODE static void pcFill(void) {
    for (uint16_t i = 0; i < PC_N; i++) {
        const uint16_t a = 0x7de4 + i;
        const uint8_t v = (uint8_t)a ^ (uint8_t)(a >> 8) ^ 0x5a;
        *(volatile uint8_t *)a = v;
        *(volatile uint8_t *)(0x79e2 + i) = v;
        *(volatile uint8_t *)(0x71e2 + i) = v;   // variant 3's first buffer
    }
}
// cmphalt's loop; FIRST: the first buffer's read (C's LDA ($84),Y), HI1:
// the first buffer's high byte at i = 0 ($79 for $79E2).
#define PC_BODY(FIRST, HI1) \
        "lda $83\n\tpha\n\tlda $84\n\tpha\n\tlda $85\n\tpha\n\tlda $86\n\tpha\n\t" \
        "lda $87\n\tpha\n\tlda $88\n\tpha\n\tlda $89\n\tpha\n\tlda $8d\n\tpha\n\t" \
        "lda $95\n\tpha\n\tlda $9a\n\tpha\n\t" \
        "lda #0\n\t" \
        "sta $95\n\t" \
        "sta $89\n\t" \
        "sta $88\n\t" \
        "sta $9a\n\t" \
        "ldx #0\n\t" \
        "jmp .S%=\n\t" \
        ".N%=:\n\t"                 /* $2896 */ \
        "inc $89\n\t" \
        "bne .T%=\n\t" \
        "inc $88\n\t" \
        ".T%=:\n\t" \
        "ldx $89\n\t" \
        "stx $9a\n\t" \
        "ldx $88\n\t" \
        /* The end test (cmphalt's: the length in a struct, here i == PC_N). */ \
        "cpx #$02\n\t"   /* PC_N's high byte */ \
        "bne .S%=\n\t" \
        "lda $9a\n\t" \
        "cmp #$1c\n\t"   /* and low */ \
        "beq .K%=\n\t" \
        ".S%=:\n\t"                 /* $28b2 */ \
        "ldy $9a\n\t" \
        "sty $89\n\t" \
        "lda #$e2\n\t" \
        "ldy #0\n\t" \
        "clc\n\t" \
        "adc $9a\n\t" \
        "sta $85\n\t" \
        "stx $86\n\t" \
        "stx $88\n\t" \
        "lda #" HI1 "\n\t" \
        "adc $86\n\t" \
        "ldx $85\n\t" \
        "stx $84\n\t" \
        "sta $85\n\t" \
        "lda #$e4\n\t" \
        "clc\n\t" \
        "adc $9a\n\t" \
        "sta $83\n\t" \
        "lda #$7d\n\t" \
        "adc $86\n\t" \
        "sta $87\n\t" \
        "ldy $95\n\t" \
        "ldx $83\n\t" \
        "stx $86\n\t" \
        FIRST                       /* $28e0: the first buffer */ \
        "sta $8d\n\t" \
        "lda ($86),y\n\t"           /* $28e4: the second ($0086, $0087, then $7Fxx) */ \
        "sta $83\n\t" \
        "ldy $8d\n\t" \
        "cpy $83\n\t" \
        "bne .E%=\n\t" \
        "jmp .N%=\n\t" \
        ".E%=:\n\t" \
        "sta pcGot\n\t" \
        "sty pcWant\n\t" \
        "lda $86\n\tsta pcLo\n\tlda $87\n\tsta pcHi\n\t" \
        "lda $84\n\tsta pcLo1\n\tlda $85\n\tsta pcHi1\n\t" \
        "lda #1\n\t" \
        "sta pcBad\n\t" \
        "bne .D%=\n\t" \
        ".K%=:\n\t" \
        "lda #0\n\t" \
        "sta pcBad\n\t" \
        ".D%=:\n\t" \
        "pla\n\tsta $9a\n\tpla\n\tsta $95\n\tpla\n\tsta $8d\n\tpla\n\tsta $89\n\t" \
        "pla\n\tsta $88\n\tpla\n\tsta $87\n\tpla\n\tsta $86\n\tpla\n\tsta $85\n\t" \
        "pla\n\tsta $84\n\tpla\n\tsta $83\n\t"
PB_CODE static void pcRun(void) {
    __attribute__((leaf)) asm volatile(PC_BODY("lda ($84),y\n\t", "$79") ::: "a", "x", "y", "p", "memory");
}
PB_CODE static void pcRunN(void) {
    __attribute__((leaf)) asm volatile(PC_BODY("lda $83\n\teor $87\n\teor #$5a\n\t", "$79") ::: "a", "x", "y", "p", "memory");
}
PB_CODE static void pcRun3(void) {
    __attribute__((leaf)) asm volatile(PC_BODY("lda ($84),y\n\t", "$71") ::: "a", "x", "y", "p", "memory");
}
// L: B's loop over $7F80-$7FFF (the pointer $7F80 set once, Y 0-$7F).
PB_CODE static void pcRunL(void) {
    __attribute__((leaf)) asm volatile(
        "lda $83\n\tpha\n\tlda $86\n\tpha\n\tlda $87\n\tpha\n\tlda $8d\n\tpha\n\t"
        "lda #$80\n\t"
        "sta $86\n\t"
        "lda #$7f\n\t"
        "sta $87\n\t"
        "ldy #0\n\t"
        ".Z%=:\n\t"
        "tya\n\t"
        "ora #$80\n\t"
        "eor #$5a\n\t"
        "eor #$7f\n\t"
        "sta $8d\n\t"
        "lda ($86),y\n\t"
        "sta $83\n\t"
        "ldx $8d\n\t"
        "cpx $83\n\t"
        "bne .E%=\n\t"
        "iny\n\t"
        "bpl .Z%=\n\t"
        "lda #0\n\t"
        "sta pcBad\n\t"
        "beq .D%=\n\t"
        ".E%=:\n\t"
        "sta pcGot\n\t"
        "stx pcWant\n\t"
        "tya\n\t"
        "ora #$80\n\t"
        "sta pcLo\n\t"
        "lda #$7f\n\t"
        "sta pcHi\n\t"
        "sta pcHi1\n\t"
        "lda #1\n\t"
        "sta pcBad\n\t"
        ".D%=:\n\t"
        "pla\n\tsta $8d\n\tpla\n\tsta $87\n\tpla\n\tsta $86\n\tpla\n\tsta $83\n\t"
        ::: "a", "x", "y", "p", "memory");
}
// The accounting after a variant's run (the caller runs it: a dispatch here
// on v became a jump table in bank 0's .rodata, not mapped while bank 7 runs).
PB_CODE static void pcPass(uint8_t v, uint8_t dmaOff) {
    const uint16_t first = v == PV_L ? 0x7f80 : 0x7de4;
    const uint16_t n = v == PV_L ? 0x80 : PC_N;
    if (pcBad) {
        pvErrors[v]++;
        if (dmaOff) pvErrDmaOff[v]++;
        const uint16_t at = ((uint16_t)pcHi << 8) | pcLo;
        pvReads[v] += at - first;
        if (pcLogN < PB_LOGS) {
            pcLogLo[pcLogN] = pcLo;
            pcLogHi[pcLogN] = pcHi;
            pcLogGot[pcLogN] = pcGot;
            pcLogWant[pcLogN] = pcWant;
            pcLogHi1[pcLogN] = pcHi1;
            pcLogVar[pcLogN] = v;
            pcLogN++;
        }
    } else {
        pvReads[v] += n;
    }
    pcReads = pvReads[PV_C];
    pcErrors = pvErrors[PV_C];
    pcErrDmaOff = pvErrDmaOff[PV_C];
}

// "PV C n<reads> e<errors> N n.. e.. 3 n.. e.. L n.. e..", decimal, built
// without snprintf (bank 0's) or a division (a bank 0 libcall).
char pvLine[96];
uint8_t pvLen;
__attribute__((section(".bank7.rodata"))) static const uint32_t pvTens[10] = {1000000000ul, 100000000ul, 10000000ul, 1000000ul, 100000ul,
                                              10000ul, 1000ul, 100ul, 10ul, 1ul};
__attribute__((section(".bank7.rodata"))) static const char pvTag[4] = {'C', 'N', '3', 'L'};
PB_CODE static void pvPut(uint32_t v) {
    uint8_t started = 0;
    for (uint8_t k = 0; k < 10; k++) {
        uint8_t d = 0;
        while (v >= pvTens[k]) { v -= pvTens[k]; d++; }
        if (d || started || k == 9) { pvLine[pvLen++] = '0' + d; started = 1; }
    }
}
PB_CODE void pvFormat(void) {
    pvLen = 0;
    pvLine[pvLen++] = 'P';
    pvLine[pvLen++] = 'V';
    for (uint8_t v = 0; v < 4; v++) {
        pvLine[pvLen++] = ' ';
        pvLine[pvLen++] = pvTag[v];
        pvLine[pvLen++] = ' ';
        pvLine[pvLen++] = 'n';
        pvPut(pvReads[v]);
        pvLine[pvLen++] = ' ';
        pvLine[pvLen++] = 'e';
        pvPut(pvErrors[v]);
    }
    pvLine[pvLen] = 0;
}

PB_CODE void prRound(void) {
    asm volatile("sei");
    *nmien = 0;
    *portb = 0xff;
    prFill();
    const uint8_t sdmctl = OS.sdmctl;
    for (uint8_t half = 0; half < 4; half++) {   // DMA on/off x variant A/B
        const uint8_t dmaOff = half & 1;
        prVariant = half >> 1;
        *dmactl = dmaOff ? 0 : sdmctl;
        for (uint8_t hi = 0x40; hi < 0x80; hi++) prPage(hi, dmaOff);
        for (uint16_t pass = 0; pass < 512; pass++) {
            prPage(0x7f, dmaOff);
            if ((pass & 7) == 0) { prPage(0x7e, dmaOff); prPage(0x3f, dmaOff); }
        }
    }
    // Variant C and its kin last: their fill rewrites $71E2-$73FD and
    // $79E2-$7BFD (A and B's next round fills again first). Each pass runs
    // C, N, 3 and L four times (L's 128 reads to the others' 540).
    pcFill();
    for (uint8_t dmaOff = 0; dmaOff < 2; dmaOff++) {
        *dmactl = dmaOff ? 0 : sdmctl;
        for (uint8_t pass = 0; pass < 128; pass++) {
            pcRun();
            pcPass(PV_C, dmaOff);
            pcRunN();
            pcPass(PV_N, dmaOff);
            pcRun3();
            pcPass(PV_3, dmaOff);
            for (uint8_t k = 0; k < 4; k++) {
                pcRunL();
                pcPass(PV_L, dmaOff);
            }
        }
    }
    *dmactl = sdmctl;
    *nmien = 192;
    asm volatile("cli");
    prRounds++;
    *watchdog = 0xde;
}

// A wrong read, for the report (main loop, out of the bank): kept here.
uint8_t pbLogA[PB_LOGS], pbLogB[PB_LOGS], pbLogGot[PB_LOGS], pbLogHow[PB_LOGS];
uint8_t pbLogN = 0;

// One round: every ordered pair of selects, both write forms. A pair of
// two different extended banks swaps a bank in from PSRAM at every write
// (with EXT_MEM_SRAM_BANKS=1), ~1.5 ms each: a few passes only.
PB_CODE void pbRound(void) {
    asm volatile("sei");
    *nmien = 0;
    pbSeed();
    // The map read twice: a bad seeding isn't a storm failure.
    for (uint8_t i = 0; i < 32; i++) {
        *portb = pbSel(i);
        if (*pbProbe != pbMap[i]) pbMapBad++;
    }
    *portb = 0xff;
    for (uint8_t form = 0; form < 2; form++) {
        for (uint8_t a = 0; a < 32; a++) {
            for (uint8_t b = 0; b < 32; b++) {
                if (a == b) continue;
                const uint8_t passes = (pbExt[a] && pbExt[b] && pbMap[a] != pbMap[b]) ? 2 : 64;
                pbA = pbSel(a); pbB = pbSel(b);
                pbEA = pbMap[a]; pbEB = pbMap[b];
                pbCount = passes;
                if (form == 0) pbRunAbs(); else pbRunAbsX();
                pbSwitches += 2u * (uint8_t)(passes - pbCount);
                if (pbWhich) {
                    pbErrors++;
                    if (form == 0) pbErrAbs++; else pbErrAbsX++;
                    const uint8_t sel = pbWhich == 1 ? a : b;
                    pbErrBySel[sel]++;
                    if (pbLogN < PB_LOGS) {
                        pbLogA[pbLogN] = pbWhich == 1 ? pbSel(a) : pbSel(b);   // written
                        pbLogB[pbLogN] = pbWhich == 1 ? pbSel(b) : pbSel(a);   // the select before it
                        pbLogGot[pbLogN] = pbGot;
                        pbLogHow[pbLogN] = form;
                        pbLogN++;
                    }
                }
            }
        }
    }
    *portb = 0xff;
    *nmien = 192;
    asm volatile("cli");
    pbRounds++;
    *watchdog = 0xde;
}

static void pbLog(const char *line, int len) {
    int f = open("J1:LOG", O_CREAT | O_WRONLY);
    write(f, line, len);
    close(f);
}

// A wrong read of the read storm (variant A/B: 'R'; C, N, 3, L: their letter). got ^ lo ^ $5A:
// the high byte of the address whose byte it is.
static void prBadLog(char tag, uint8_t n, uint8_t hi, uint8_t lo, uint8_t got, uint8_t want) {
    char line[64];
    int len = snprintf(line, sizeof line, "P%c %u: $%02x%02x read %02x, want %02x (page $%02x's byte)", tag, n, hi, lo,
                       got, want, got ^ lo ^ 0x5a);
    printf("%s\n", line);
    pbLog(line, len);
}

static void pbMain(void) {
    char line[96];
    printf("\n\nPORTB STORM: write, read " PB_PROBE "\nportb $%02x\n", *portb);
    PB_CALL(pbRound);
    printf("map:");
    for (uint8_t i = 0; i < 32; i++) printf(" %02x", pbMap[i]);
    printf("\n");
    int len = snprintf(line, sizeof line, "PORTB STORM map %02x %02x %02x %02x %02x %02x %02x %02x ...",
                       pbMap[0], pbMap[1], pbMap[2], pbMap[3], pbMap[4], pbMap[5], pbMap[6], pbMap[7]);
    pbLog(line, len);
    uint8_t shown = 0, prShown = 0, pcShown = 0;
    while (1) {
        PB_CALL(prRound);
        while (prShown < prLogN) {
            prBadLog('R', prShown + 1, prLogHi[prShown], prLogY[prShown], prLogGot[prShown],
                     prLogY[prShown] ^ prLogHi[prShown] ^ 0x5a);
            prShown++;
        }
        while (pcShown < pcLogN) {
            prBadLog("CN3L"[pcLogVar[pcShown]], pcShown + 1, pcLogHi[pcShown], pcLogLo[pcShown], pcLogGot[pcShown],
                     pcLogWant[pcShown]);
            pcShown++;
        }
        PB_CALL(pbRound);
        while (shown < pbLogN) {
            // got: the probe byte read; the bank that holds it is the select
            // core 1 mapped (pbMap: select -> byte; $ba base RAM).
            len = snprintf(line, sizeof line, "PB %lu: wrote %02x (after %02x) %s: read %02x, want %02x",
                           (unsigned long)(shown + 1), pbLogA[shown], pbLogB[shown],
                           pbLogHow[shown] ? "sta,x" : "stx", pbLogGot[shown],
                           pbMap[(pbLogA[shown] >> 2) & 31]);
            printf("%s\n", line);
            pbLog(line, len);
            shown++;
        }
        if ((pbRounds & 3) == 0) {
            len = snprintf(line, sizeof line, "PB R%ld n%lu e%lu (stx %lu sta,x %lu) m%u", pbRounds,
                           (unsigned long)pbSwitches, (unsigned long)pbErrors, (unsigned long)pbErrAbs,
                           (unsigned long)pbErrAbsX, pbMapBad);
            printf("%s\n", line);
            pbLog(line, len);
            uint16_t p7f = prErrByPage[63], p7e = prErrByPage[62], other = 0;
            for (uint8_t i = 0; i < 62; i++) other += prErrByPage[i];
            // dmaoff: A's, B's and C's errors with ANTIC's DMA off (C's
            // reads and errors: the PV line).
            len = snprintf(line, sizeof line, "PR R%ld n%lu e%lu ($7F %u $7E %u $3F %u other %u) dmaoff %lu B %lu",
                           prRounds, (unsigned long)prReads, (unsigned long)prErrors, p7f, p7e, prErr3f, other,
                           (unsigned long)(prErrDmaOff + pcErrDmaOff), (unsigned long)prErrB);
            printf("%s\n", line);
            pbLog(line, len);
            // The variants (above): reads and errors each, interleaved
            // (formatted in bank 7: bank 0 is full).
            PB_CALL(pvFormat);
            printf("%s\n", pvLine);
            pbLog(pvLine, pvLen);
        }
    }
}
#endif

// The report has to fit the 40-column screen with LMARGN 0 (no wrap):
//   <round> E<ext map> S<swap> O<os> K<cart calls> M<ram test> T<rtime8 errors/timeouts>
//    x<ext> c<cart> p<pbi> b<basic> [l<late>] k<cal>   (next-cycle misses)
int main() { 
#if defined(STRESS_LEADIN) && STRESS_LEADIN
    ldMain();
#endif
#if defined(STRESS_PORTB) && STRESS_PORTB
    pbMain();
    __builtin_unreachable();   // pbMain never returns: the rest of main (and what only it calls) drops out of this build
#endif
    printf("\n\n\nS T R E S S\n\n");
    copyCharMap();      // the screen keeps its font while the OS ROM is off
    ST_CALL(probeExtMem);
    for(int i = 0; i < 32; i++) {
        printf("0x%02x, ", observedMap[i]);
        if ((i & 3) == 3) printf("\n");
    }
    printf("ext mem type %d\n", bankType);
    BT_CALL(btSetup);   // reopens E: (AtariMax), which resets LMARGN
    OS.lmargn = 0;
    printf("%s", btLine);
#ifndef STRESS_MEGACART
    ST_CALL(rtDetect);
    printf("rtime8 %s\n", rtPresent ? "found" : "not found");
#endif
    printf("E S O K M T: ext swap os cart ram rtc\n"
           "x c p b l k: next-cycle misses, cal\n");
    int f = open("J1:DUMPSCREEN", O_CREAT);
    close(f);

    long loopCount = 0;
    while(1) { 
        // First: it also arms the OS-off trap (mtTrapSetup()) before any
        // test of the round turns the OS ROM off.
        MT_CALL(memtestRound);
        testExtMem(1, 0);
        CART_CALL(1, testOsBanked);
        CART_CALL(1, testCartBankBanked);
#ifndef STRESS_MEGACART
        ST_CALL(testRtime8);
        while (rtPrinted < rtLogged) {
            printf("T w%02x r%02x\n", rtLogW[rtPrinted], rtLogR[rtPrinted]);
            ++rtPrinted;
        }
#endif
        BT_CALL(btRound);
        if (mtLineLen) {                      // the RAM test's new errors
            printf("%s", mtLine);
            int f2 = open("J1:LOG", O_CREAT | O_WRONLY);
            write(f2, mtLine, mtLineLen);
            close(f2);
        }
        printf("%ld E%ld S%ld O%ld K%ld%s", loopCount, memErrors, swapErrors, osErrors, cartBankErrors,
               mtTally);
#ifndef STRESS_MEGACART
        if (rtPresent) printf(" T%ld/%ld", rtErrors, rtTimeouts);
#endif
        printf("\n");
        BT_CALL(btReport);
        printf("%s", btLine);
        loopCount++;
    }
}
