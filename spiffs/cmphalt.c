// CMPHALT first-file second-file [copies [report-file [log-file]]]
//
// Compares two files (the first one read `copies` times against one pass of
// the second). On a difference, before writing report-file (x.bat's
// D3:\HALT, which ends the run), it collects what it can while the state is
// still there (x.bat erases its copies only after the compares):
//   - the failing read itself, before anything reads over it: how many of
//     its bytes differ, first and last, the runs, how many of them each file
//     has as zero and as FILL (never delivered: each read fills its buffer
//     with FILL first), and each file's bytes against the pattern (D1:A's:
//     tools/cmphalt_pattern.py, the byte at offset o is (o/2) >> 8*(o&1)),
//     so the read that went wrong is named; and the buffers' addresses;
//   - re-seek (POINT) both files to the chunk that differed and read it again
//     (SDX may answer from its own sector buffers: same bytes there don't
//     prove the disk holds them);
//   - two full passes from fresh opens, each reading both files to the end:
//     lengths, how many bytes differ, the first and last, the runs (closer
//     than RUN_GAP: one), the first few bytes as first/second/XOR, and at
//     each run the pattern word in both files (D1:A, tools/cmphalt_pattern.py:
//     the word at offset 2n holds n, so a word m is offset 2m's data);
//   - each file against the pristine reference (spiffs/a, D1:A's source:
//     the CRC of every 256-byte block, cmphalt_ref.h), so the copy that is
//     wrong is named without trusting any read of D1:A.
// Each line goes to the screen and, with log-file (x.bat: D3:\LOG, main's
// LOG: lines), as one write. Offsets ("off") count from 0, blocks are
// off / 256; the summary's "byte N" counts from 1, as it always has.
// Exit status: 0 match, 1 differ (report written), 2 an error.
#include <atari.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "cmphalt_ref.h"   // REF_LEN, REF_BLOCKS, refCrc[] (tools/cmphalt_ref.py)

#define FIRST_CHANNEL 1
#define SECOND_CHANNEL 2
#define LOG_CHANNEL 3
// IOCB_POINT (37, _atarios.h): SpartaDOS takes the file position in aux3-5
#define IO_BUFFER_SIZE 1024
// The read buffers sit where they were in .1's failure (2026-12-15): $79E2
// in the $4000-$7FFF bank window, $7DE4 across $8000 (cmphalt.ld: fixed,
// whatever the program's size). Each read fills its buffer with FILL first,
// so bytes a read never delivered show as FILL (the pattern has $A5 only at
// even offsets, as a word's low byte).
extern unsigned char cmphalt_buf0[IO_BUFFER_SIZE], cmphalt_buf1[IO_BUFFER_SIZE];
#define FILL 0xA5
#define BLOCK 256
#define WINDOW 16
#define MAX_RUNS 4
#define MAX_DETAIL 6
#define RUN_BYTES 4     // bytes at a run's start matched against the pattern (patternSource())
#define MAX_BAD 12
#define RUN_GAP 16      // differences closer than this are one run (the pattern's
                        // misplaced data differs in every other byte)

static unsigned char cio(unsigned char channel) {
    unsigned char iocbOffset = (unsigned char)(channel << 4);
    __asm__ volatile("tax\n\tjsr $E456" : "+a"(iocbOffset) : : "x", "y", "memory");
    return OS.iocb[channel].status;
}

static unsigned char openFile(unsigned char channel, char *path, unsigned char mode) {
    volatile iocb_t *iocb = &OS.iocb[channel];
    iocb->command = IOCB_OPEN;
    iocb->buffer = path;
    iocb->aux1 = mode;
    iocb->aux2 = 0;
    return cio(channel);
}

static unsigned char closeFile(unsigned char channel) {
    OS.iocb[channel].command = IOCB_CLOSE;
    return cio(channel);
}

static unsigned char readBytes(unsigned char channel, unsigned char *buffer,
                               unsigned int capacity, unsigned int *bytesRead) {
    volatile iocb_t *iocb = &OS.iocb[channel];
    memset(buffer, FILL, capacity);
    iocb->command = IOCB_GETCHR;
    iocb->buffer = buffer;
    iocb->buflen = capacity;
    {
        unsigned char status = cio(channel);
        *bytesRead = iocb->buflen;
        return status;
    }
}

static unsigned char writeBytes(unsigned char channel, unsigned char *buffer, unsigned int size) {
    volatile iocb_t *iocb = &OS.iocb[channel];
    iocb->command = IOCB_PUTCHR;
    iocb->buffer = buffer;
    iocb->buflen = size;
    return cio(channel);
}

static unsigned char pointFile(unsigned char channel, unsigned long position) {
    volatile iocb_t *iocb = &OS.iocb[channel];
    iocb->command = IOCB_POINT;
    iocb->aux3 = (unsigned char)position;
    iocb->aux4 = (unsigned char)(position >> 8);
    iocb->aux5 = (unsigned char)(position >> 16);
    return cio(channel);
}

static int writeFile(unsigned char channel, char *path, unsigned char *buffer, unsigned int size) {
    int success;
    closeFile(channel);
    if (openFile(channel, path, 8) != 1) return 0;
    success = writeBytes(channel, buffer, size) == 1;
    if (closeFile(channel) != 1) success = 0;
    return success;
}

static int parseCopies(const char *text, unsigned long *copies) {
    unsigned long value = 0;
    if (*text == '\0') return 0;
    while (*text != '\0') {
        unsigned int digit;
        if (*text < '0' || *text > '9') return 0;
        digit = (unsigned int)(*text++ - '0');
        if (value > (ULONG_MAX - digit) / 10) return 0;
        value = value * 10 + digit;
    }
    if (value == 0) return 0;
    *copies = value;
    return 1;
}

#define MAX_ARGS 5

static int parseCommandLine(char *argv[], char args[][64]) {
    unsigned int comtab = (unsigned int)OS.dosvec;
    volatile unsigned char *line = (volatile unsigned char *)(uintptr_t)(comtab + 63);
    unsigned int i = 0;
    unsigned int argc = 0;
    unsigned int length = 0;
    char commandLine[65];

    while (length < sizeof(commandLine) - 1) {
        unsigned char c = line[length];
        if (c == 0 || c == 0x9B) break;
        commandLine[length++] = (char)c;
    }
    commandLine[length] = '\0';

    while (i < length && commandLine[i] != ' ' && commandLine[i] != '\t') ++i;
    while (i < length) {
        unsigned int out = 0;
        while (i < length && (commandLine[i] == ' ' || commandLine[i] == '\t')) ++i;
        if (i == length) break;
        if (argc == MAX_ARGS) return -1;
        if (commandLine[i] == '"') {
            ++i;
            while (i < length && commandLine[i] != '"') {
                if (out == 63) return -1;
                args[argc][out++] = commandLine[i++];
            }
            if (i == length) return -1;
            ++i;
        } else {
            while (i < length && commandLine[i] != ' ' && commandLine[i] != '\t') {
                if (out == 63) return -1;
                args[argc][out++] = commandLine[i++];
            }
        }
        args[argc][out] = '\0';
        ++argc;
        argv[argc] = args[argc - 1];
    }
    argv[0] = (char *)"CMPHALT";
    return (int)argc + 1;
}

// ---- logging: the screen, and one write per line to the log file ----

static char *logPath = NULL;
static char line[128];

static void logLine(void) {
    unsigned int n = strlen(line);
    puts(line);
    if (logPath == NULL) return;
    line[n] = (char)0x9B;
    closeFile(LOG_CHANNEL);
    if (openFile(LOG_CHANNEL, logPath, 8) == 1)
        writeBytes(LOG_CHANNEL, (unsigned char *)line, n + 1);
    closeFile(LOG_CHANNEL);
    line[n] = '\0';
}

// ---- CRC-16/CCITT, as tools/cmphalt_ref.py's binascii.crc_hqx(b, 0xFFFF) ----

static unsigned int crcTable[256];

static void crcInit(void) {
    unsigned int i, c;
    unsigned char k;
    for (i = 0; i < 256; ++i) {
        c = i << 8;
        for (k = 0; k < 8; ++k) c = (c & 0x8000) ? (unsigned int)((c << 1) ^ 0x1021) : (unsigned int)(c << 1);
        crcTable[i] = c;
    }
}

// ---- the pattern (D1:A, tools/cmphalt_pattern.py) ----

static unsigned char patternByte(unsigned long off) {
    unsigned long word = off >> 1;
    return (unsigned char)((off & 1) ? word >> 8 : word);
}

// The offset whose pattern bytes b[0..RUN_BYTES) are, at either alignment
// (the word at 2n holds n, low byte first), or NO_SOURCE: so data moved by an
// odd count is still found (.1's D2:A, 2026-12-20: 45 bytes on, which the
// even-offset word read as 5632). Only on a difference: the error path.
#define NO_SOURCE 0xFFFFFFFFUL
static unsigned long patternSource(const unsigned char *b) {
    unsigned long o;
    unsigned char k, a;
    for (a = 0; a < 2; ++a) {
        if (a == 0) o = 2UL * (b[0] | (unsigned int)(b[1] << 8));           // b[0] at an even offset
        else {
            unsigned long m = b[1] | (unsigned int)(b[2] << 8);             // b[1] at an even one
            if (m == 0) continue;
            o = 2UL * m - 1;
        }
        for (k = 0; k < RUN_BYTES && patternByte(o + k) == b[k]; ++k) {}
        if (k == RUN_BYTES) return o;
    }
    return NO_SOURCE;
}

// ---- a full pass over both files ----

typedef struct {
    unsigned long len[2];
    unsigned char openStatus[2], readStatus[2];   // 1: fine
    unsigned long ndiff, firstDiff, lastDiff;     // over the bytes both files have
    unsigned int nruns;
    unsigned long runStart[MAX_RUNS], runLen[MAX_RUNS];
    // Each file's first RUN_BYTES bytes at each run's start, matched against
    // the pattern at either alignment after the scan (patternSource()): whose
    // data they are, so a shift by an odd count reads as one.
    unsigned char runBytes[2][MAX_RUNS][RUN_BYTES];
    unsigned char runBytesOk[MAX_RUNS];
    unsigned char ndetail;
    unsigned long detailOff[MAX_DETAIL];
    unsigned char detailA[MAX_DETAIL], detailB[MAX_DETAIL];
    unsigned int nbad[2];                         // blocks unlike the reference
    unsigned char bad[2][MAX_BAD];
} Scan;

static void badBlock(Scan *s, unsigned char k, unsigned long block) {
    if (s->nbad[k] < MAX_BAD) s->bad[k][s->nbad[k]] = block > 255 ? 255 : (unsigned char)block;
    ++s->nbad[k];
}

static void blockDone(Scan *s, unsigned char k, unsigned long block, unsigned int crc) {
    if (block >= REF_BLOCKS || refCrc[block] != crc) badBlock(s, k, block);
}

__attribute__((section(".text.hi"))) static void scan(Scan *s, char *path[2], unsigned char *buf[2]) {
    static const unsigned char channel[2] = {FIRST_CHANNEL, SECOND_CHANNEL};
    unsigned char open[2], k, r;
    unsigned long pos[2] = {0, 0};
    unsigned int crc[2] = {0xFFFF, 0xFFFF};
    unsigned int cnt[2], i, n;

    memset(s, 0, sizeof(*s));
    for (k = 0; k < 2; ++k) {
        closeFile(channel[k]);
        s->openStatus[k] = openFile(channel[k], path[k], 4);
        s->readStatus[k] = 1;
        open[k] = s->openStatus[k] == 1;
    }
    while (open[0] || open[1]) {
        unsigned char eof[2] = {0, 0};
        for (k = 0; k < 2; ++k) {
            cnt[k] = 0;
            if (!open[k]) continue;
            r = readBytes(channel[k], buf[k], IO_BUFFER_SIZE, &cnt[k]);
            if (r == 136) eof[k] = 1;
            else if (r != 1) { s->readStatus[k] = r; eof[k] = 1; cnt[k] = 0; }
        }
        // Both read the same lengths from the same position until one ends.
        if (pos[0] == pos[1]) {
            n = cnt[0] < cnt[1] ? cnt[0] : cnt[1];
            for (i = 0; i < n; ++i) {
                unsigned char a = buf[0][i], b = buf[1][i];
                unsigned long off;
                if (a == b) continue;
                off = pos[0] + i;
                if (s->ndiff == 0) s->firstDiff = off;
                if (s->ndiff == 0 || off - s->lastDiff >= RUN_GAP) {
                    if (s->nruns < MAX_RUNS) {
                        s->runStart[s->nruns] = off;
                        s->runLen[s->nruns] = 0;
                        if (i + RUN_BYTES <= n) {
                            memcpy(s->runBytes[0][s->nruns], buf[0] + i, RUN_BYTES);
                            memcpy(s->runBytes[1][s->nruns], buf[1] + i, RUN_BYTES);
                            s->runBytesOk[s->nruns] = 1;
                        }
                    }
                    ++s->nruns;
                }
                if (s->nruns <= MAX_RUNS) s->runLen[s->nruns - 1] = off - s->runStart[s->nruns - 1] + 1;
                s->lastDiff = off;
                ++s->ndiff;
                if (s->ndetail < MAX_DETAIL) {
                    s->detailOff[s->ndetail] = off;
                    s->detailA[s->ndetail] = a;
                    s->detailB[s->ndetail] = b;
                    ++s->ndetail;
                }
            }
        }
        for (k = 0; k < 2; ++k) {
            unsigned int c = crc[k];
            unsigned char *p = buf[k];
            unsigned long off = pos[k];
            for (i = 0; i < cnt[k]; ++i, ++off) {
                c = (unsigned int)(c << 8) ^ crcTable[(unsigned char)((c >> 8) ^ p[i])];
                if ((off & (BLOCK - 1)) == BLOCK - 1) { blockDone(s, k, off / BLOCK, c); c = 0xFFFF; }
            }
            crc[k] = c;
            pos[k] = off;
            if (eof[k]) {
                open[k] = 0;
                if (pos[k] & (BLOCK - 1)) blockDone(s, k, pos[k] / BLOCK, crc[k]);
                closeFile(channel[k]);
            }
        }
    }
    for (k = 0; k < 2; ++k) {
        s->len[k] = pos[k];
        {   // the blocks it lacks altogether
            unsigned long b = (pos[k] + BLOCK - 1) / BLOCK;
            for (; b < REF_BLOCKS; ++b) badBlock(s, k, b);
        }
    }
}

static int appendf(char *out, unsigned int size, const char *fmt, unsigned long a,
                   unsigned long b, unsigned long c, unsigned long d) {
    unsigned int len = strlen(out);
    if (len + 24 >= size) return 0;
    sprintf(out + len, fmt, a, b, c, d);
    return 1;
}

// One run's source in each file: "pass1 run 1003: first has off 1003's data,
// second off 1048's (45 on)"; pass 0: the failing read's ("read run ...").
static void logRunSource(int pass, unsigned long off, const unsigned char *b0, const unsigned char *b1) {
    const unsigned char *b[2];
    unsigned long src;
    unsigned char k;
    b[0] = b0;
    b[1] = b1;
    if (pass) sprintf(line, "pass%d run %lu:", pass, off);
    else sprintf(line, "read run %lu:", off);
    for (k = 0; k < 2; ++k) {
        appendf(line, sizeof(line), k ? ", second" : " first", 0, 0, 0, 0);
        src = patternSource(b[k]);
        if (src == NO_SOURCE) {
            appendf(line, sizeof(line), " not the pattern (%02lX%02lX%02lX", b[k][0], b[k][1], b[k][2], 0);
            appendf(line, sizeof(line), "%02lX)", b[k][3], 0, 0, 0);
        } else if (src == off) {
            appendf(line, sizeof(line), " has its own data", 0, 0, 0, 0);
        } else {
            if (src > off) appendf(line, sizeof(line), " has off %lu's data (+%lu)", src, src - off, 0, 0);
            else appendf(line, sizeof(line), " has off %lu's data (-%lu)", src, off - src, 0, 0);
        }
    }
    logLine();
}

static void logScan(int pass, Scan *s, char *path[2]) {
    unsigned char k;
    unsigned int i;
    sprintf(line, "pass%d: len %lu/%lu (ref %lu), %lu bytes differ in %u runs",
            pass, s->len[0], s->len[1], REF_LEN, s->ndiff, s->nruns);
    if (s->ndiff) appendf(line, sizeof(line), ", off %lu-%lu", s->firstDiff, s->lastDiff, 0, 0);
    logLine();
    for (k = 0; k < 2; ++k)
        if (s->openStatus[k] != 1 || s->readStatus[k] != 1) {
            sprintf(line, "pass%d: %s open status %u, read status %u", pass, path[k],
                    s->openStatus[k], s->readStatus[k]);
            logLine();
        }
    if (s->nruns) {
        sprintf(line, "pass%d runs (off+span):", pass);
        for (i = 0; i < s->nruns && i < MAX_RUNS; ++i)
            appendf(line, sizeof(line), " %lu+%lu", s->runStart[i], s->runLen[i], 0, 0);
        logLine();
        for (i = 0; i < s->nruns && i < MAX_RUNS; ++i)
            if (s->runBytesOk[i])
                logRunSource(pass, s->runStart[i], s->runBytes[0][i], s->runBytes[1][i]);
        sprintf(line, "pass%d bytes (off:first/second^xor):", pass);
        for (i = 0; i < s->ndetail; ++i)
            appendf(line, sizeof(line), " %lu:%02lX/%02lX^%02lX", s->detailOff[i], s->detailA[i],
                    s->detailB[i], (unsigned long)(s->detailA[i] ^ s->detailB[i]));
        logLine();
    }
    for (k = 0; k < 2; ++k) {
        if (s->nbad[k] == 0) {
            sprintf(line, "pass%d: %s matches the reference", pass, path[k]);
        } else {
            sprintf(line, "pass%d: %s unlike the reference in %u blocks:", pass, path[k], s->nbad[k]);
            for (i = 0; i < s->nbad[k] && i < MAX_BAD; ++i)
                appendf(line, sizeof(line), " %lu", s->bad[k][i], 0, 0, 0);
        }
        logLine();
    }
}

// ---- the failing read: its whole extent, before the re-seek reads over it ----

static void firstReadExtent(char *path[2], unsigned char *buf[2], unsigned long chunkStart,
                            unsigned int count) {
    unsigned int i, ndiff = 0, nruns = 0, zero[2] = {0, 0}, fill[2] = {0, 0}, unlike[2] = {0, 0};
    unsigned int first = 0, last = 0;
    unsigned int runStart[MAX_RUNS], runLen[MAX_RUNS];
    for (i = 0; i < count; ++i) {
        unsigned char a = buf[0][i], b = buf[1][i], want = patternByte(chunkStart + i);
        if (chunkStart + i < REF_LEN) {
            if (a != want) ++unlike[0];
            if (b != want) ++unlike[1];
        }
        if (a == b) continue;
        if (a == 0) ++zero[0];
        if (b == 0) ++zero[1];
        if (a == FILL) ++fill[0];
        if (b == FILL) ++fill[1];
        if (ndiff == 0 || i - last >= RUN_GAP) {
            if (nruns < MAX_RUNS) { runStart[nruns] = i; runLen[nruns] = 0; }
            ++nruns;
        }
        if (nruns <= MAX_RUNS) runLen[nruns - 1] = i - runStart[nruns - 1] + 1;
        if (ndiff == 0) first = i;
        last = i;
        ++ndiff;
    }
    sprintf(line, "read @%lu+%u: %u bytes differ in %u runs, off %lu-%lu", chunkStart, count, ndiff, nruns,
            chunkStart + first, chunkStart + last);
    logLine();
    if (nruns) {
        strcpy(line, "read runs (off+span):");
        for (i = 0; i < nruns && i < MAX_RUNS; ++i)
            appendf(line, sizeof(line), " %lu+%lu", chunkStart + runStart[i], runLen[i], 0, 0);
        logLine();
        for (i = 0; i < nruns && i < MAX_RUNS; ++i)
            if (runStart[i] + RUN_BYTES <= count)
                logRunSource(0, chunkStart + runStart[i], buf[0] + runStart[i], buf[1] + runStart[i]);
    }
    sprintf(line, "read: among them zero %s %u, %s %u; fill $%02X %s %u, %s %u", path[0], zero[0],
            path[1], zero[1], FILL, path[0], fill[0], path[1], fill[1]);
    logLine();
    sprintf(line, "read: unlike the pattern: %s %u, %s %u", path[0], unlike[0], path[1], unlike[1]);
    logLine();
    sprintf(line, "read: buffers $%04X (%s), $%04X (%s); first differing at $%04X, $%04X",
            (unsigned int)buf[0], path[0], (unsigned int)buf[1], path[1], (unsigned int)(buf[0] + first),
            (unsigned int)(buf[1] + first));
    logLine();
}

// ---- re-seek: the chunk that differed, read again where it was ----

static unsigned char savedWindow[2][WINDOW];

static const char *reseekOne(unsigned char channel, unsigned long chunkStart, unsigned char *buf,
                             unsigned int count, unsigned int windowAt, unsigned char *saved,
                             unsigned char *status) {
    unsigned int got = 0;
    *status = pointFile(channel, chunkStart);
    if (*status != 1) return "POINT failed";
    *status = readBytes(channel, buf, count, &got);
    if (*status != 1 && *status != 136) return "read failed";
    if (got < windowAt + WINDOW) return "short read";
    return memcmp(buf + windowAt, saved, WINDOW) == 0 ? "same" : "CHANGED";
}

static void reseek(char *path[2], unsigned char *buf[2], unsigned long chunkStart,
                   unsigned int count, unsigned int index) {
    unsigned int windowAt = index & ~(WINDOW - 1);
    unsigned char status[2];
    const char *what[2];
    if (windowAt + WINDOW > count) windowAt = count >= WINDOW ? count - WINDOW : 0;
    memcpy(savedWindow[0], buf[0] + windowAt, WINDOW);
    memcpy(savedWindow[1], buf[1] + windowAt, WINDOW);
    what[0] = reseekOne(FIRST_CHANNEL, chunkStart, buf[0], count, windowAt, savedWindow[0], &status[0]);
    what[1] = reseekOne(SECOND_CHANNEL, chunkStart, buf[1], count, windowAt, savedWindow[1], &status[1]);
    sprintf(line, "reseek off %lu: %s %s (%u), %s %s (%u)", chunkStart, path[0], what[0], status[0],
            path[1], what[1], status[1]);
    logLine();
    if (what[0][0] != 'P' && what[1][0] != 'P' && what[0][0] != 'r' && what[1][0] != 'r'
        && what[0][0] != 's' && what[1][0] != 's') {
        sprintf(line, "reseek: off %lu now %s", chunkStart + index,
                buf[0][index] == buf[1][index] ? "MATCHES" : "still differs");
        logLine();
    }
    {
        unsigned int i;
        sprintf(line, "first read @%lu: ", chunkStart + windowAt);
        for (i = 0; i < WINDOW; ++i) appendf(line, sizeof(line), "%02lX", savedWindow[0][i], 0, 0, 0);
        appendf(line, sizeof(line), " / ", 0, 0, 0, 0);
        for (i = 0; i < WINDOW; ++i) appendf(line, sizeof(line), "%02lX", savedWindow[1][i], 0, 0, 0);
        logLine();
    }
}

static const char *verdict(const Scan *s, unsigned char k, char *text) {
    if (s->nbad[k] == 0) return "ok";
    sprintf(text, "%u bad", s->nbad[k]);
    return text;
}

int main(void) {
    char args[MAX_ARGS][64];
    char *argv[MAX_ARGS + 1];
    int argc = parseCommandLine(argv, args);
    unsigned char *buffer[2];
    char *path[2];
    unsigned int firstCount;
    unsigned int secondCount;
    unsigned int compareCount;
    unsigned int i;
    unsigned char firstStatus;
    unsigned char secondStatus;
    unsigned char status;
    unsigned long copies = 1;
    unsigned long copy;
    int result = 0;
    unsigned long position = 0;
    unsigned long mismatchPosition = 0;
    int eofChannel = 0;
    int logOk;
    int reportReady = 0;
    char report[256];
    unsigned int reportLength;

    if (argc < 3 || argc > MAX_ARGS + 1) {
        puts("Usage: CMPHALT first-file second-file [copies [report-file [log-file]]]");
        return 2;
    }
    if (argc >= 4 && !parseCopies(argv[3], &copies)) {
        puts("copies must be a positive decimal integer");
        return 2;
    }
    if (argc == 6) logPath = argv[5];
    path[0] = argv[1];
    path[1] = argv[2];
    buffer[0] = cmphalt_buf0;
    buffer[1] = cmphalt_buf1;
    crcInit();
    if ((status = openFile(FIRST_CHANNEL, argv[1], 4)) != 1) {
        sprintf(report, "Cannot open first file: %s (status %u)", argv[1], status);
        result = 1;
        reportReady = 1;
        goto done;
    }
    if ((status = openFile(SECOND_CHANNEL, argv[2], 4)) != 1) {
        sprintf(report, "Cannot open second file: %s (status %u)", argv[2], status);
        closeFile(FIRST_CHANNEL);
        result = 1;
        reportReady = 1;
        goto done;
    }

    for (copy = 0; copy < copies && result == 0; ++copy) {
        if (copy != 0 && openFile(FIRST_CHANNEL, argv[1], 4) != 1) {
            puts("Cannot reopen first file");
            result = 2;
            break;
        }
        for (;;) {
            firstStatus = readBytes(FIRST_CHANNEL, buffer[0], IO_BUFFER_SIZE, &firstCount);
            if (firstStatus != 1 && firstStatus != 136) {
                sprintf(line, "Error reading %s: status %u at off %lu", argv[1], firstStatus, position);
                logLine();
                result = 2;
                break;
            }
            if (firstCount == 0 && firstStatus == 136) break;
            if (firstCount == 0) {
                puts("Empty successful read from first file");
                result = 2;
                break;
            }
            secondStatus = readBytes(SECOND_CHANNEL, buffer[1], firstCount, &secondCount);
            if (secondStatus != 1 && secondStatus != 136) {
                sprintf(line, "Error reading %s: status %u at off %lu", argv[2], secondStatus, position);
                logLine();
                result = 2;
                break;
            }
            compareCount = firstCount < secondCount ? firstCount : secondCount;
            for (i = 0; i < compareCount; ++i) {
                if (buffer[0][i] != buffer[1][i]) {
                    // Main's CMPHALT_TRIGGER: $A8 to $D6F0 (board RAM: harmless
                    // anywhere) ends the run at once with core 1's bus rings
                    // frozen, ~1 ms of reads back from here, before the
                    // logging below moves them on.
                    *(volatile unsigned char *)0xd6f0 = 0xa8;
                    result = 1;
                    mismatchPosition = position + i + 1;
                    break;
                }
            }
            if (result != 0) {
                // The bytes as first read, then the same chunk again, while
                // both files are still open where they were.
                sprintf(line, "CMPHALT %s %s: differ at off %lu, %02X/%02X", argv[1], argv[2],
                        position + i, buffer[0][i], buffer[1][i]);
                logLine();
                firstReadExtent(path, buffer, position, compareCount);
                reseek(path, buffer, position, compareCount, i);
                position += i;
                break;
            }
            position += compareCount;
            if (secondCount < firstCount) {
                result = 1;
                mismatchPosition = position + 1;
                eofChannel = SECOND_CHANNEL;
                break;
            }
            if (secondStatus == 136 && firstStatus != 136) {
                result = 1;
                mismatchPosition = position + 1;
                eofChannel = SECOND_CHANNEL;
                break;
            }
            if (firstStatus == 136) break;
        }
        if (closeFile(FIRST_CHANNEL) != 1 && result == 0) {
            puts("Error closing first file");
            result = 2;
        }
    }

    if (result == 0) {
        secondStatus = readBytes(SECOND_CHANNEL, buffer[1], 1, &secondCount);
        if (secondStatus == 1 && secondCount != 0) {
            result = 1;
            mismatchPosition = position + 1;
            eofChannel = FIRST_CHANNEL;
        } else if (secondStatus != 136) {
            puts("Error reading second file");
            result = 2;
        }
    }
    if (closeFile(SECOND_CHANNEL) != 1 && result == 0) {
        puts("Error closing second file");
        result = 2;
    }

    if (result == 1) {
        // Two full passes from fresh opens: does the difference stay put?
        static Scan pass1, pass2;
        char v0[12], v1[12];
        int same;
        if (eofChannel != 0) {
            sprintf(line, "CMPHALT %s %s: EOF on %s after %lu bytes", argv[1], argv[2],
                    eofChannel == FIRST_CHANNEL ? argv[1] : argv[2], position);
            logLine();
        }
        scan(&pass1, path, buffer);
        logScan(1, &pass1, path);
        scan(&pass2, path, buffer);
        same = memcmp(&pass1, &pass2, sizeof(pass1)) == 0;
        if (same) {
            strcpy(line, "pass2: the same as pass1");
            logLine();
        } else {
            logScan(2, &pass2, path);
        }
        if (eofChannel != 0)
            sprintf(report, "%s %s differ: EOF on %s after byte %lu", argv[1], argv[2],
                    eofChannel == FIRST_CHANNEL ? argv[1] : argv[2], position);
        else
            sprintf(report, "%s %s differ: byte %lu", argv[1], argv[2], mismatchPosition);
        reportLength = strlen(report);
        sprintf(report + reportLength, "; %lu bytes in %u runs off %lu-%lu; passes %s; ref %s %s, %s %s",
                pass1.ndiff, pass1.nruns, pass1.firstDiff, pass1.lastDiff,
                same ? "agree" : "DIFFER", argv[1], verdict(&pass1, 0, v0), argv[2], verdict(&pass1, 1, v1));
        reportReady = 1;
    }

done:

    if (result == 0) {
        puts("MATCH");
    } else if (result == 1) {
        puts(report);
        if (argc >= 5) {
            reportLength = strlen(report);
            report[reportLength++] = (char)0x9B;
            logOk = writeFile(FIRST_CHANNEL, argv[4], (unsigned char *)report, reportLength);
            if (!logOk) {
                puts("Could not write report file");
                result = 2;
            }
        }
    }
    return result;
}
