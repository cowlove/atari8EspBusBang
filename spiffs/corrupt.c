// CORRUPT file offset byte [log-file]
//
// Writes one byte into a file in place, for testing what x.bat's compare
// (CMPHALT) and the failure path record: x.bat has a commented-out line,
// e.g. "D1:CORRUPT.EXE D2:B 5000 85 $LOGFILE$", that damages a copy partway
// through its chain (a CIO path: SDX's drive letters such as O: are its
// command processor's, status 130 here). offset counts from 0, byte 0-255: decimal, or $hex / 0x hex
// (not $ in a batch file: SDX expands $NAME$ there). The file is opened for update (SpartaDOS: mode
// 12), POINTed to offset, one byte written, closed.
// Exit status: 0 written, 2 an error.
#include <atari.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHANNEL 1
#define LOG_CHANNEL 2
#define MAX_ARGS 4

static unsigned char cio(unsigned char channel) {
    unsigned char iocbOffset = (unsigned char)(channel << 4);
    __asm__ volatile("tax\n\tjsr $E456" : "+a"(iocbOffset) : : "x", "y", "memory");
    return OS.iocb[channel].status;
}

static int parseNumber(const char *text, unsigned long *value) {
    unsigned long v = 0;
    unsigned int base = 10;
    if (text[0] == '$') {
        base = 16;
        ++text;
    } else if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        base = 16;
        text += 2;
    }
    if (*text == '\0') return 0;
    for (; *text != '\0'; ++text) {
        unsigned int digit;
        char c = *text;
        if (c >= '0' && c <= '9') digit = (unsigned int)(c - '0');
        else if (base == 16 && c >= 'A' && c <= 'F') digit = (unsigned int)(c - 'A' + 10);
        else if (base == 16 && c >= 'a' && c <= 'f') digit = (unsigned int)(c - 'a' + 10);
        else return 0;
        if (v > 0xFFFFFFUL) return 0;   // a file position is 24 bits
        v = v * base + digit;
    }
    *value = v;
    return 1;
}

// The command line after the program's name, as cmphalt.c reads it (SDX's
// COMTAB buffer at DOSVEC+63).
static int parseCommandLine(char args[][64]) {
    unsigned int comtab = (unsigned int)OS.dosvec;
    volatile unsigned char *line = (volatile unsigned char *)(uintptr_t)(comtab + 63);
    unsigned int i = 0, length = 0, argc = 0;
    char commandLine[65];
    while (length < sizeof(commandLine) - 1) {
        unsigned char c = line[length];
        if (c == 0 || c == 0x9B) break;
        commandLine[length++] = (char)c;
    }
    commandLine[length] = '\0';
    while (i < length && commandLine[i] != ' ') ++i;   // the program's name
    while (i < length) {
        unsigned int out = 0;
        while (i < length && commandLine[i] == ' ') ++i;
        if (i == length) break;
        if (argc == MAX_ARGS) return -1;
        while (i < length && commandLine[i] != ' ') {
            if (out == 63) return -1;
            args[argc][out++] = commandLine[i++];
        }
        args[argc++][out] = '\0';
    }
    return (int)argc;
}

static char *logPath = NULL;
static char message[128];

// The message on the screen and, with a log file (x.bat: D3:\LOG, main's
// LOG: lines), as one write to it.
static void report(void) {
    volatile iocb_t *log = &OS.iocb[LOG_CHANNEL];
    unsigned int n = strlen(message);
    puts(message);
    if (logPath == NULL) return;
    message[n] = (char)0x9B;
    log->command = IOCB_CLOSE;
    cio(LOG_CHANNEL);
    log->command = IOCB_OPEN;
    log->buffer = logPath;
    log->aux1 = 8;
    log->aux2 = 0;
    if (cio(LOG_CHANNEL) == 1) {
        log->command = IOCB_PUTCHR;
        log->buffer = message;
        log->buflen = n + 1;
        cio(LOG_CHANNEL);
    }
    log->command = IOCB_CLOSE;
    cio(LOG_CHANNEL);
    message[n] = '\0';
}

int main(void) {
    char args[MAX_ARGS][64];
    unsigned long offset, value;
    unsigned char status, byte;
    volatile iocb_t *iocb = &OS.iocb[CHANNEL];
    const int argc = parseCommandLine(args);

    if ((argc != 3 && argc != 4) || !parseNumber(args[1], &offset) ||
        !parseNumber(args[2], &value) || value > 255) {
        puts("Usage: CORRUPT file offset byte [log-file] (offset, byte: decimal or $hex)");
        return 2;
    }
    if (argc == 4) logPath = args[3];
    byte = (unsigned char)value;

    iocb->command = IOCB_CLOSE;
    cio(CHANNEL);
    iocb->command = IOCB_OPEN;
    iocb->buffer = args[0];
    iocb->aux1 = 12;   // update: read and write in place
    iocb->aux2 = 0;
    if ((status = cio(CHANNEL)) != 1) {
        sprintf(message, "CORRUPT: cannot open %s (status %u)", args[0], status);
        report();
        return 2;
    }
    iocb->command = IOCB_POINT;   // SpartaDOS: the file position in aux3-5
    iocb->aux3 = (unsigned char)offset;
    iocb->aux4 = (unsigned char)(offset >> 8);
    iocb->aux5 = (unsigned char)(offset >> 16);
    if ((status = cio(CHANNEL)) != 1) {
        sprintf(message, "CORRUPT: cannot POINT %s to %lu (status %u)", args[0], offset, status);
        report();
        iocb->command = IOCB_CLOSE;
        cio(CHANNEL);
        return 2;
    }
    iocb->command = IOCB_PUTCHR;
    iocb->buffer = &byte;
    iocb->buflen = 1;
    status = cio(CHANNEL);
    iocb->command = IOCB_CLOSE;
    if (cio(CHANNEL) != 1 || status != 1) {
        sprintf(message, "CORRUPT: writing %s at %lu failed (status %u)", args[0], offset, status);
        report();
        return 2;
    }
    sprintf(message, "CORRUPT: %s offset %lu now $%02X (a deliberate test)", args[0], offset, byte);
    report();
    return 0;
}
