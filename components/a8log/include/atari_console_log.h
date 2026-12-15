#pragma once

// AtariConsoleLog: the Atari's console stream (main's consoleScreen.cpp:
// the screen's new text as telnet shows it) as log lines, "ATARI: <line>".
// Used by the Sidecar (the Console stream from main) and by a main
// without one (its own copy of the stream, printed at cold calls).
//
// The stream: text, rows ending "\r\n", inverse video as ANSI "\033[7m"
// ... "\033[0m" (dropped here), and '\f' before a full refresh (the screen
// from its top again: a partial line is ended). A line still open after
// kPartialMs with no new text is printed marked incomplete,
// "ATARI~ <text>"; when it ends it is printed whole, "ATARI: <text>". Blank
// lines aren't printed (as the old screen log).
//
// Not thread-safe; feed() and poll() from one task. print(line) gets the
// whole log line without a newline.

#include <cstddef>
#include <cstdint>

class AtariConsoleLog {
public:
    static constexpr uint32_t kPartialMs = 2000;
    static constexpr size_t kLineMax = 160;   // longer: printed in pieces
    using PrintFn = void (*)(const char *line, void *ctx);

    AtariConsoleLog(PrintFn print, void *ctx) : print_(print), ctx_(ctx) {}

    void feed(const uint8_t *data, size_t len, uint32_t nowMs)
    {
        for (size_t i = 0; i < len; ++i)
            feedByte(data[i], nowMs);
    }

    // The incomplete line's timeout: call now and then (and after feed()).
    void poll(uint32_t nowMs)
    {
        if (len_ > 0 && !partialShown_ && nowMs - lastByteMs_ >= kPartialMs) {
            emit('~');
            partialShown_ = true;
        }
    }

    // Start over (a new session: what was open is gone).
    void reset()
    {
        len_ = 0;
        esc_ = Esc::None;
        partialShown_ = false;
    }

private:
    enum class Esc : uint8_t { None, Esc, Csi };

    void feedByte(uint8_t c, uint32_t nowMs)
    {
        if (esc_ == Esc::Esc) {
            esc_ = c == '[' ? Esc::Csi : Esc::None;
            return;
        }
        if (esc_ == Esc::Csi) {
            if (c >= 0x40 && c <= 0x7e)
                esc_ = Esc::None;   // the final byte
            return;
        }
        switch (c) {
        case 0x1b:
            esc_ = Esc::Esc;
            return;
        case '\r':
            return;
        case '\n':
        case '\f':
            endLine();
            return;
        default:
            break;
        }
        if (c < 0x20)
            c = '.';
        if (len_ == kLineMax)
            endLine();
        line_[len_++] = static_cast<char>(c);
        lastByteMs_ = nowMs;
        // More text after an incomplete line was printed: print it again
        // (once more) if it stalls again.
        partialShown_ = false;
    }

    void endLine()
    {
        size_t n = len_;
        while (n > 0 && line_[n - 1] == ' ')
            --n;
        len_ = n;
        if (n > 0)
            emit(':');
        len_ = 0;
        partialShown_ = false;
    }

    void emit(char mark)
    {
        size_t n = len_;
        while (n > 0 && line_[n - 1] == ' ')
            --n;
        if (n == 0)
            return;
        char out[kLineMax + 8] = {'A', 'T', 'A', 'R', 'I', mark, ' '};
        for (size_t i = 0; i < n; ++i)
            out[7 + i] = line_[i];
        out[7 + n] = '\0';
        print_(out, ctx_);
    }

    PrintFn print_;
    void *ctx_;
    char line_[kLineMax];
    size_t len_ = 0;
    uint32_t lastByteMs_ = 0;
    Esc esc_ = Esc::None;
    bool partialShown_ = false;
};
