// The Atari's console stream: see consoleScreen.h. The screen tracking
// (what's new since the last update, scrolling) came from main's old telnet
// server by way of telnetScreen.cpp (the Sidecar's telnet half, cold until
// 2026-12-15); now hot, and the one source of the ATARI: log too.
//
// Hot: everything here but CONSOLE_COLD runs from the PBI interrupt with
// core 1 serving the bus (main/link.lf: consoleScreen is noflash). No
// flash, PSRAM, peripherals, heap or printf: the buffers come from the
// internal heap at consoleScreenBegin(), the screen through the live map,
// the text through the link (SidecarStream: IRAM, memory and transact()).

#ifdef CSIM
#include "csim.h"
#endif

#include "consoleScreen.h"

#include "sdkconfig.h"
#ifndef CSIM
#include "esp_attr.h"   // IRAM_ATTR, DRAM_ATTR (both builds)
#include "esp_memory_utils.h"   // esp_ptr_internal()
#endif

#include <string.h>

#include "a8log.h"
#include "esp_heap_caps.h"
#include "main.h"
#include "mmu.h"
#include "screenScrape.h"
#include "sysConfig.h"
#include "util.h"
#if A8BB_SIDECAR
#include "sidecarHost.h"
#endif

#define CONSOLE_COLD __attribute__((section(".text.console_cold")))

namespace {

constexpr uint8_t kBreakHotkey = 0x03;     // Ctrl-C: BRKKEY
constexpr uint8_t kRefreshHotkey = 0x12;   // Ctrl-R: the whole screen again
constexpr uint8_t kExitHotkey = 0x10;      // Ctrl-P: end the run (exit 4)
constexpr int kColumns = AtariScreenColumns;
constexpr int kBytes = AtariScreenBytes;

// A byte ring (power of two). The Sidecar's stream has its own; this one is
// the standalone log's: written hot, read cold, both on core 0.
constexpr uint32_t kLocalBytes = 2048;
constexpr uint32_t kRxBytes = 256;
constexpr uint32_t kTxBytes = 2048;   // a full screen is ~1 KB of text, more with inverse runs
// A Stream frame's answer comes within a Sidecar service pass. A miss
// (the Sidecar busy or away) holds the parked 6502 for the timeout, so
// back off for a few interrupts after one.
constexpr uint32_t kPumpUs = 20000;
constexpr int kPumpFramesPerIrq = 8;
constexpr int kPumpBackoffIrqs = 10;

struct State {
    AtariScreenSnapshot previous;
    AtariScreenSnapshot current;
    bool havePrevious;
    bool forceFull;
    bool overflow;      // text dropped: redraw at the next update
    bool inverse;       // inside an ANSI inverse run
    int oldCursor;      // screen offset sent up to
    uint8_t *local;     // the standalone ring
    uint32_t localHead, localTail;
    // For the exit report (consoleScreenReport()).
    uint32_t changed, scrolls, cursorBacks, overflows, bytes, maxCycles, unreadable;
    uint32_t redraws[3];   // forced (start, Ctrl-R, overflow), a new screen address, resync
};

DRAM_ATTR State *state = nullptr;
DRAM_ATTR bool useStream = false;
DRAM_ATTR int pumpBackoff = 0;

#if A8BB_SIDECAR
DRAM_ATTR SidecarStream consoleStream;
DRAM_ATTR uint32_t seenOpens = 0, seenCloses = 0;
// Our own open() pending: its session carries the redraw already queued
// (data written before the Open goes after it), so it needs no second one.
DRAM_ATTR bool ownOpenPending = false;
#endif

// Text out. Drops what doesn't fit and marks the overflow.
IRAM_ATTR void put(const char *data, uint32_t len)
{
    State &s = *state;
    if (s.overflow)
        return;
#if A8BB_SIDECAR
    if (useStream) {
        const uint32_t n = consoleStream.write(reinterpret_cast<const uint8_t *>(data), len);
        s.bytes += n;
        if (n != len) {
            s.overflow = true;
            ++s.overflows;
        }
        return;
    }
#endif
    if (kLocalBytes - (s.localHead - s.localTail) < len) {
        s.overflow = true;
        ++s.overflows;
        return;
    }
    s.bytes += len;
    for (uint32_t i = 0; i < len; ++i)
        s.local[(s.localHead + i) & (kLocalBytes - 1)] = static_cast<uint8_t>(data[i]);
    s.localHead += len;
}

IRAM_ATTR void putInverse(bool on)
{
    if (state->inverse == on)
        return;
    state->inverse = on;
    if (on)
        put("\033[7m", 4);
    else
        put("\033[0m", 4);
}

// A screen code as ASCII. ATASCII's control glyphs (and DEL) as '.': they
// would be control characters to a terminal.
IRAM_ATTR char screenCodeChar(uint8_t c)
{
    c &= 0x7f;
    if (c < 64)
        c += 32;
    else if (c < 96)
        c -= 64;
    return c < 0x20 || c == 0x7f ? '.' : static_cast<char>(c);
}

// The screen as the 6502 left it, through the live map. Hot: the 6502 is
// parked, so the copy can't tear (no second read to compare). Not mapped
// (a native page), or not internal RAM, is NotMapped.
IRAM_ATTR AtariScreenReadResult readScreen(AtariScreenSnapshot &snapshot)
{
    const uint32_t address = (static_cast<uint32_t>(atariRam[89]) << 8) | atariRam[88];
    if (address + kBytes > UINT16_MAX + 1U)
        return AtariScreenReadResult::AddressOutOfRange;
    const uint8_t cursorRow = atariRam[84];
    const uint8_t cursorColumn = atariRam[85];
    if (cursorRow >= AtariScreenRows || cursorColumn >= kColumns)
        return AtariScreenReadResult::InvalidCursor;
    const uint8_t *memory = mmuCheckRangeMapped(mmuState, static_cast<uint16_t>(address), kBytes);
    if (memory == nullptr)
        return AtariScreenReadResult::NotMapped;
#ifndef CSIM
    if (!esp_ptr_internal(memory) || !esp_ptr_internal(memory + kBytes - 1))
        return AtariScreenReadResult::NotMapped;
#endif
    memcpy(snapshot.cells, memory, kBytes);
    snapshot.address = static_cast<uint16_t>(address);
    snapshot.cursorRow = cursorRow;
    snapshot.cursorColumn = cursorColumn;
    return AtariScreenReadResult::Ok;
}

IRAM_ATTR void updateScreen()
{
    State &s = *state;
    AtariScreenSnapshot &screen = s.current;
    if (readScreen(screen) != AtariScreenReadResult::Ok) {
        // Not readable now (the cursor's row/column out of range mid-update,
        // a screen in a native page): skip this one. The last good screen
        // stays the reference, so the next good one continues from it
        // rather than redrawing (a redraw repeats the screen in the log).
        ++s.unreadable;
        return;
    }
    if (s.overflow) {
        // Room again? Then redraw (what was dropped is gone).
#if A8BB_SIDECAR
        const uint32_t room = useStream ? consoleStream.txFree() : kLocalBytes - (s.localHead - s.localTail);
#else
        const uint32_t room = kLocalBytes - (s.localHead - s.localTail);
#endif
        if (room < kLocalBytes / 2)
            return;
        s.overflow = false;
        s.forceFull = true;
    }

    const int newCursor = screen.cursorRow * kColumns + screen.cursorColumn;
    const bool sameScreen = s.havePrevious && s.previous.address == screen.address;
    if (sameScreen && !s.forceFull && newCursor == s.oldCursor &&
        memcmp(s.previous.cells, screen.cells, kBytes) == 0)
        return;   // nothing new (most interrupts)

    ++s.changed;
    bool fullRefresh = s.forceFull || !sameScreen;
    if (fullRefresh)
        ++s.redraws[s.forceFull || !s.havePrevious ? 0 : 1];
    int scrollRows = 0;
    if (!fullRefresh) {
        const AtariScreenAlignment alignment = findAtariScreenAlignment(s.previous, screen);
        if (alignment.confident)
            scrollRows = alignment.scrollRows;
        if (scrollRows == 0 && atariScreenNeedsFullResync(s.previous, screen)) {
            fullRefresh = true;
            ++s.redraws[2];
#ifdef CSIM
            if (getenv("CSIM_CONSOLE_DEBUG")) {
                printf("CONSOLE RESYNC prev cursor %d,%d cur cursor %d,%d\n", s.previous.cursorRow,
                       s.previous.cursorColumn, screen.cursorRow, screen.cursorColumn);
                for (int r = 0; r < AtariScreenRows; ++r) {
                    char a[41], b[41];
                    for (int c = 0; c < kColumns; ++c) {
                        a[c] = screenCodeChar(s.previous.cells[r * kColumns + c]);
                        b[c] = screenCodeChar(screen.cells[r * kColumns + c]);
                    }
                    a[40] = b[40] = 0;
                    printf("CONSOLE %2d |%s| |%s|\n", r, a, b);
                }
            }
#endif
        }
        if (scrollRows > 0)
            ++s.scrolls;
    }

    int oldCursor = s.oldCursor;
    if (fullRefresh) {
        oldCursor = 0;
    } else if (scrollRows > 0) {
        oldCursor -= scrollRows * kColumns;
        if (oldCursor < 0)
            oldCursor = 0;
    } else if (newCursor < oldCursor) {
        // The cursor went back (an edit, a cursor move): nothing new yet.
        ++s.cursorBacks;
        s.oldCursor = newCursor;
        s.previous = screen;
        s.havePrevious = true;
        return;
    }
    if (oldCursor < 0 || oldCursor > kBytes)
        oldCursor = 0;

    if (fullRefresh)
        put("\f", 1);

    const uint8_t *mem = screen.cells;
    for (int rowStart = oldCursor; rowStart < newCursor;) {
        const int rowBoundary = ((rowStart / kColumns) + 1) * kColumns;
        const int rowEnd = rowBoundary > newCursor ? newCursor : rowBoundary;

        int contentEnd = rowEnd;
        if (rowEnd == rowBoundary) {
            while (contentEnd > rowStart && mem[contentEnd - 1] == 0)
                --contentEnd;
        }
        int contentStart = rowStart;
        const int firstContentColumn = (rowStart / kColumns) * kColumns + 2;   // the left margin
        if (contentStart < firstContentColumn)
            contentStart = firstContentColumn;

        for (int n = contentStart; n < contentEnd; ++n) {
            putInverse((mem[n] & 0x80) != 0);
            const char c = screenCodeChar(mem[n]);
            put(&c, 1);
        }
        putInverse(false);
        if (rowEnd == rowBoundary)
            put("\r\n", 2);
        rowStart = rowEnd;
    }
    s.oldCursor = newCursor;
    s.previous = screen;
    s.havePrevious = true;
    s.forceFull = false;
}

#if A8BB_SIDECAR
// The telnet client's keys (the Sidecar drops them when TELNET_READONLY):
// hotkeys here, the rest typed.
IRAM_ATTR void handleInput(const uint8_t *data, uint32_t len)
{
    uint32_t start = 0;
    for (uint32_t i = 0; i < len; ++i) {
        const uint8_t c = data[i];
        if (c != kBreakHotkey && c != kRefreshHotkey && c != kExitHotkey)
            continue;
        if (i > start)
            putKeys(reinterpret_cast<const char *>(data) + start, i - start);
        start = i + 1;
        if (c == kBreakHotkey)
            atariRam[0x11] = 0;
        else if (c == kRefreshHotkey)
            state->forceFull = true;
        else
            CORE0_EXIT_HOT(1, "4 Telnet Ctrl-P exit hotkey received");
    }
    if (start < len)
        putKeys(reinterpret_cast<const char *>(data) + start, len - start);
}

IRAM_ATTR void streamHot()
{
    // A session ended (the Sidecar restarted, or refused our data): a new
    // one, and the whole screen in it.
    if (consoleStream.closes() != seenCloses) {
        seenCloses = consoleStream.closes();
        if (!consoleStream.isOpen()) {
            consoleStream.open();
            ownOpenPending = true;
            state->forceFull = true;
        }
    }
    if (consoleStream.opens() != seenOpens) {
        seenOpens = consoleStream.opens();
        if (ownOpenPending)
            ownOpenPending = false;
        else
            state->forceFull = true;   // the Sidecar opened one
    }
    uint8_t input[64];
    while (uint32_t n = consoleStream.read(input, sizeof(input)))
        handleInput(input, n);
}

IRAM_ATTR void pumpHot()
{
    if (pumpBackoff > 0) {
        --pumpBackoff;
        return;
    }
    for (int i = 0; i < kPumpFramesPerIrq && consoleStream.pending(); ++i) {
        if (!consoleStream.pump(sidecarHost.sidecar(), kPumpUs)) {
            pumpBackoff = kPumpBackoffIrqs;
            break;
        }
    }
}
#endif

}  // namespace

CONSOLE_COLD void consoleScreenBegin()
{
    if (state)
        return;
    bool stream = false;
#if A8BB_SIDECAR
    stream = sidecarHost.sidecar().present();
#endif
    if (!stream && !config.logScreen)
        return;   // nobody to tell
    state = static_cast<State *>(heap_caps_malloc(sizeof(State), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (!state) {
        LOG("console screen: no memory\n");
        return;
    }
    memset(state, 0, sizeof(*state));
    state->forceFull = true;
#if A8BB_SIDECAR
    if (stream) {
        uint8_t *rx = static_cast<uint8_t *>(heap_caps_malloc(kRxBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        uint8_t *tx = static_cast<uint8_t *>(heap_caps_malloc(kTxBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        if (rx && tx) {
            consoleStream.init(static_cast<uint8_t>(SidecarChannel::Console), rx, kRxBytes, tx, kTxBytes);
            sidecarHost.sidecar().attachStream(consoleStream);
            consoleStream.open();
            ownOpenPending = true;   // forceFull is set: the first update redraws
            useStream = true;
            return;
        }
        LOG("console screen: no memory for the stream buffers\n");
        heap_caps_free(rx);
        heap_caps_free(tx);
        if (!config.logScreen) {
            heap_caps_free(state);
            state = nullptr;
            return;
        }
    }
#endif
    state->local = static_cast<uint8_t *>(heap_caps_malloc(kLocalBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (!state->local) {
        LOG("console screen: no memory for the log ring\n");
        heap_caps_free(state);
        state = nullptr;
    }
}

IRAM_ATTR void consoleScreenHot()
{
    if (!state)
        return;
    const uint32_t start = XTHAL_GET_CCOUNT();
#if A8BB_SIDECAR
    if (useStream)
        streamHot();
#endif
    updateScreen();
    const uint32_t cycles = XTHAL_GET_CCOUNT() - start;   // the screen's work, not the link's
    if (cycles > state->maxCycles)
        state->maxCycles = cycles;
#if A8BB_SIDECAR
    if (useStream)
        pumpHot();
#endif
}

// The exit report's line: how the screen tracking went.
CONSOLE_COLD void consoleScreenReport()
{
    if (!state)
        return;
    const State &s = *state;
    LOG("console screen: %s, %u changes, %u scrolls, %u cursor backs, redraws %u forced %u new address %u "
        "resync, %u unreadable, %u overflows, %u bytes, longest %u us\n",
        useStream ? "to the Sidecar" : "logged here", (unsigned)s.changed, (unsigned)s.scrolls,
        (unsigned)s.cursorBacks, (unsigned)s.redraws[0], (unsigned)s.redraws[1], (unsigned)s.redraws[2],
        (unsigned)s.unreadable, (unsigned)s.overflows, (unsigned)s.bytes, (unsigned)(s.maxCycles / 240));
}

// The standalone ring's text, up to max bytes (consoleLog.cpp).
CONSOLE_COLD uint32_t consoleScreenLocalRead(uint8_t *out, uint32_t max)
{
    if (!state || useStream || !state->local)
        return 0;
    State &s = *state;
    uint32_t n = 0;
    while (n < max && s.localTail != s.localHead)
        out[n++] = s.local[s.localTail++ & (kLocalBytes - 1)];
    return n;
}
