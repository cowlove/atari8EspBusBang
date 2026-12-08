// The serial flasher for the main board: see mainFlasher.h.
//
// The ESP32-S3 ROM loader protocol (as esptool speaks it to the ROM, no
// stub): SLIP-framed packets
//   request:  0x00, cmd, u16 size, u32 checksum, data
//   response: 0x01, cmd, u16 size, u32 value, data (ends in status bytes:
//             status != 0 is a failure, the next byte its error code)
// with SYNC, SPI_ATTACH, SPI_SET_PARAMS, CHANGE_BAUDRATE, FLASH_BEGIN /
// FLASH_DATA / FLASH_END and SPI_FLASH_MD5. The ROM writes uncompressed
// 1 KB blocks; FLASH_BEGIN erases the whole region first.

#include "mainFlasher.h"

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/uart.h"
#include "esp_rom_md5.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "gzipStream.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/gpio_reg.h"

#include <algorithm>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

namespace mainFlasher {
namespace {

constexpr gpio_num_t kEnGpio = GPIO_NUM_11;
constexpr gpio_num_t kBootGpio = GPIO_NUM_9;
constexpr int kTxGpio = 12, kRxGpio = 13;
constexpr uart_port_t kUart = UART_NUM_1;
constexpr int kRomBaud = 115200;
// After sync: 2 Mbaud first (bench pair: app 16 s vs 21 s at 921600; the
// carrier boards' 1 k series resistors and the pins' capacitance make a
// ~50 ns edge, well inside its 500 ns bit), then 921600 if anything fails at
// that rate. The ROM protocol is stop-and-wait per 1 KB block, so the rate
// helps only so much.
constexpr int kFlashBauds[] = {2000000, 921600};
constexpr uint32_t kBlock = 0x400;           // the ROM's flash write size
constexpr uint32_t kMainFlashBytes = 8 << 20; // N8R2 / WROOM-1-N8R2

enum Cmd : uint8_t {
    FLASH_BEGIN = 0x02, FLASH_DATA = 0x03, FLASH_END = 0x04, SYNC = 0x08,
    WRITE_REG = 0x09, READ_REG = 0x0a, SPI_SET_PARAMS = 0x0b, SPI_ATTACH = 0x0d, CHANGE_BAUDRATE = 0x0f,
    SPI_FLASH_MD5 = 0x13,
};

// All buffers static: the caller is the service task, whose 4 KB stack a
// 1 KB packet plus its 2 KB SLIP encoding overflowed (it corrupted the
// sampler task's stack next to it: a "cache error" panic on both cores).
uint8_t rxBuf[128];
size_t rxLen = 0;
uint32_t rxValue = 0;
uint8_t block[16 + kBlock];               // FLASH_DATA: four header words, then the data
uint8_t pkt[8 + 16 + kBlock];             // one request packet
uint8_t slipOut[2 * sizeof(pkt) + 2];     // its SLIP encoding
uint8_t frame[8 + sizeof(rxBuf)];         // one response frame
uint8_t inBuf[4096];                      // the file, read in pieces

void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

void slipWrite(const uint8_t *data, size_t len)
{
    uint8_t *out = slipOut;
    size_t n = 0;
    out[n++] = 0xc0;
    for (size_t i = 0; i < len; ++i) {
        if (data[i] == 0xc0) { out[n++] = 0xdb; out[n++] = 0xdc; }
        else if (data[i] == 0xdb) { out[n++] = 0xdb; out[n++] = 0xdd; }
        else out[n++] = data[i];
    }
    out[n++] = 0xc0;
    uart_write_bytes(kUart, out, n);
}

// One SLIP frame into frame (up to cap bytes), or -1 on timeout.
int slipRead(uint8_t *frame, size_t cap, int timeoutMs)
{
    const int64_t deadline = esp_timer_get_time() + int64_t(timeoutMs) * 1000;
    bool inFrame = false, escape = false;
    size_t n = 0;
    while (esp_timer_get_time() < deadline) {
        uint8_t c;
        if (uart_read_bytes(kUart, &c, 1, pdMS_TO_TICKS(5)) != 1)
            continue;
        if (!inFrame) {
            if (c == 0xc0) { inFrame = true; n = 0; }
            continue;
        }
        if (c == 0xc0) {
            if (n == 0) continue;   // back-to-back delimiters
            return static_cast<int>(n);
        }
        if (escape) {
            c = c == 0xdc ? 0xc0 : c == 0xdd ? 0xdb : c;
            escape = false;
        } else if (c == 0xdb) {
            escape = true;
            continue;
        }
        if (n < cap) frame[n++] = c;
    }
    return -1;
}

// Send cmd with data; wait for its response. On success rxBuf/rxLen hold
// the response data (status bytes included) and rxValue its value word.
esp_err_t command(uint8_t cmd, const uint8_t *data, size_t len, uint32_t checksum, int timeoutMs)
{
    pkt[0] = 0x00;
    pkt[1] = cmd;
    pkt[2] = len & 0xff;
    pkt[3] = len >> 8;
    put32(pkt + 4, checksum);
    memcpy(pkt + 8, data, len);
    slipWrite(pkt, 8 + len);
    const int64_t deadline = esp_timer_get_time() + int64_t(timeoutMs) * 1000;
    for (;;) {
        const int left = static_cast<int>((deadline - esp_timer_get_time()) / 1000);
        if (left <= 0) return ESP_ERR_TIMEOUT;
        const int n = slipRead(frame, sizeof(frame), left);
        if (n < 0) return ESP_ERR_TIMEOUT;
        if (n < 8 || frame[0] != 0x01 || frame[1] != cmd)
            continue;   // stray: an extra SYNC reply, boot noise
        const size_t size = frame[2] | (frame[3] << 8);
        memcpy(&rxValue, frame + 4, 4);
        rxLen = size < sizeof(rxBuf) ? size : sizeof(rxBuf);
        memcpy(rxBuf, frame + 8, rxLen);
        // The status bytes end the data: 2 (stub) or 4 (ROM). A plain
        // reply is just those; SPI_FLASH_MD5 has the digest first.
        const size_t status = cmd == SPI_FLASH_MD5 ? (rxLen >= 34 ? 32 : 16) : 0;
        if (rxLen < status + 2) return ESP_ERR_INVALID_RESPONSE;
        if (rxBuf[status] != 0) {
            printf("mainFlasher: cmd %02x failed: status %d error %d\n", cmd, rxBuf[status],
                   rxBuf[status + 1]);
            return ESP_FAIL;
        }
        return ESP_OK;
    }
}

esp_err_t sync()
{
    uint8_t data[36] = {0x07, 0x07, 0x12, 0x20};
    memset(data + 4, 0x55, 32);
    for (int attempt = 0; attempt < 10; ++attempt) {
        if (command(SYNC, data, sizeof(data), 0, 100) == ESP_OK) {
            // The ROM answers a SYNC several times: drain the rest.
            vTaskDelay(pdMS_TO_TICKS(50));
            uart_flush_input(kUart);
            return ESP_OK;
        }
    }
    return ESP_ERR_TIMEOUT;
}

esp_err_t attachFlash()
{
    uint8_t attach[8] = {};   // default SPI pins; the ROM's extra "is legacy" word
    esp_err_t err = command(SPI_ATTACH, attach, sizeof(attach), 0, 3000);
    if (err != ESP_OK) return err;
    uint8_t params[24];
    put32(params + 0, 0);                // flash id
    put32(params + 4, kMainFlashBytes);  // total size
    put32(params + 8, 64 * 1024);        // block
    put32(params + 12, 4 * 1024);        // sector
    put32(params + 16, 256);             // page
    put32(params + 20, 0xffff);          // status mask
    return command(SPI_SET_PARAMS, params, sizeof(params), 0, 3000);
}

esp_err_t changeBaud(int baud)
{
    uint8_t data[8];
    put32(data, baud);
    put32(data + 4, 0);   // the ROM ignores the old rate
    const esp_err_t err = command(CHANGE_BAUDRATE, data, sizeof(data), 0, 3000);
    if (err != ESP_OK) return err;
    uart_wait_tx_done(kUart, pdMS_TO_TICKS(100));
    uart_set_baudrate(kUart, baud);
    vTaskDelay(pdMS_TO_TICKS(50));
    uart_flush_input(kUart);
    // Check the new rate with a quick register read (the chip-detect word
    // esptool reads), so a rate the wires can't carry fails in half a
    // second, not after FLASH_BEGIN's erase-sized timeout.
    uint8_t reg[4];
    put32(reg, 0x40001000);
    return command(READ_REG, reg, sizeof(reg), 0, 500);
}

// The bytes an image writes: the file's, or for a .gz (gzip, the way
// sidecar/flash_spiffs.sh stages app.bin.gz) the inflated ones. A .gz's
// inflated size is its trailer's ISIZE (the last 4 bytes): FLASH_BEGIN
// needs it first. Fine below 4 GB.
bool isGzip(const char *path)
{
    const size_t n = strlen(path);
    return n > 3 && strcmp(path + n - 3, ".gz") == 0;
}

bool imageSize(FILE *f, bool gz, uint32_t &size)
{
    struct stat st;
    if (fstat(fileno(f), &st) != 0) return false;
    if (!gz) {
        size = st.st_size;
        return true;
    }
    uint8_t isize[4];
    if (st.st_size < 18 || fseek(f, -4, SEEK_END) != 0 || fread(isize, 1, 4, f) != 4) return false;
    size = isize[0] | isize[1] << 8 | isize[2] << 16 | uint32_t(isize[3]) << 24;
    rewind(f);
    return true;
}

// FLASH_DATA blocks from a stream of bytes, the MD5 of those bytes as it goes.
struct BlockWriter {
    uint32_t size, blocks, seq = 0, fill = 0, total = 0;
    md5_context_t md5;
    esp_err_t err = ESP_OK;

    explicit BlockWriter(uint32_t size_) : size(size_), blocks((size_ + kBlock - 1) / kBlock)
    {
        esp_rom_md5_init(&md5);
    }
    bool send()
    {
        uint8_t *data = block + 16;
        memset(data + fill, 0xff, kBlock - fill);   // pad the last block
        uint8_t checksum = 0xef;
        for (uint32_t i = 0; i < kBlock; ++i) checksum ^= data[i];
        put32(block + 0, kBlock);
        put32(block + 4, seq);
        put32(block + 8, 0);
        put32(block + 12, 0);
        for (int attempt = 0; attempt < 3; ++attempt) {
            err = command(FLASH_DATA, block, 16 + kBlock, checksum, 3000);
            if (err != ESP_ERR_TIMEOUT) break;
        }
        if (err != ESP_OK) {
            printf("mainFlasher: block %" PRIu32 " of %" PRIu32 " failed: %s\n", seq, blocks,
                   esp_err_to_name(err));
            return false;
        }
        ++seq;
        fill = 0;
        return true;
    }
    bool put(const uint8_t *p, size_t n)
    {
        if (total + n > size) {
            printf("mainFlasher: more data than the %" PRIu32 " bytes announced\n", size);
            err = ESP_ERR_INVALID_SIZE;
            return false;
        }
        esp_rom_md5_update(&md5, p, n);
        total += n;
        while (n) {
            const uint32_t take = std::min<uint32_t>(n, kBlock - fill);
            memcpy(block + 16 + fill, p, take);
            fill += take;
            p += take;
            n -= take;
            if (fill == kBlock && !send()) return false;
        }
        return true;
    }
    bool finish()
    {
        if (fill && !send()) return false;
        if (total != size) {
            printf("mainFlasher: %" PRIu32 " bytes of the %" PRIu32 " announced\n", total, size);
            err = ESP_ERR_INVALID_SIZE;
            return false;
        }
        return true;
    }
};

// The ROM's MD5 of a flash region (it reads its own flash), as 32 hex digits.
esp_err_t flashMd5(uint32_t offset, uint32_t size, char hex[33])
{
    uint8_t md5req[16];
    put32(md5req + 0, offset);
    put32(md5req + 4, size);
    put32(md5req + 8, 0);
    put32(md5req + 12, 0);
    const esp_err_t err = command(SPI_FLASH_MD5, md5req, sizeof(md5req), 0, 3000 + static_cast<int>(size / 1024 * 8));
    if (err != ESP_OK) return err;
    memset(hex, 0, 33);
    if (rxLen >= 34) {
        memcpy(hex, rxBuf, 32);   // the ROM: hex digits
    } else {
        for (int i = 0; i < 16; ++i) sprintf(hex + 2 * i, "%02x", rxBuf[i]);   // a stub: raw
    }
    return ESP_OK;
}

// The -v pass, after all the writes: the file read again (a .gz inflated
// again) for its MD5, against the ROM reading the flash region again.
esp_err_t verifyFile(const Image &image)
{
    FILE *f = fopen(image.path, "rb");
    if (!f) return ESP_ERR_NOT_FOUND;
    const bool gz = isGzip(image.path);
    uint32_t size = 0;
    if (!imageSize(f, gz, size)) {
        fclose(f);
        return ESP_FAIL;
    }
    const int64_t start = esp_timer_get_time();
    md5_context_t md5;
    esp_rom_md5_init(&md5);
    uint32_t total = 0;
    GzipStream gunzip([&](const uint8_t *p, size_t n) {
        esp_rom_md5_update(&md5, p, n);
        total += n;
        return true;
    });
    bool ok = true;
    size_t got;
    while (ok && (got = fread(inBuf, 1, sizeof(inBuf), f)) > 0) {
        if (gz) {
            ok = gunzip.push(inBuf, got);
        } else {
            esp_rom_md5_update(&md5, inBuf, got);
            total += got;
        }
    }
    fclose(f);
    if (ok && gz && !gunzip.finish()) ok = false;
    if (!ok || total != size) {
        printf("mainFlasher: verify %s: the file read back as %" PRIu32 " of %" PRIu32 " bytes%s%s\n", image.path,
               total, size, gz && gunzip.error() ? ": gzip: " : "", gz && gunzip.error() ? gunzip.error() : "");
        return ESP_FAIL;
    }
    uint8_t digest[16];
    esp_rom_md5_final(digest, &md5);
    char want[33];
    for (int i = 0; i < 16; ++i) sprintf(want + 2 * i, "%02x", digest[i]);
    char flashed[33];
    const esp_err_t err = flashMd5(image.offset, size, flashed);
    if (err != ESP_OK) return err;
    const int ms = static_cast<int>((esp_timer_get_time() - start) / 1000);
    if (strcasecmp(flashed, want) != 0) {
        printf("mainFlasher: verify %s at 0x%06" PRIx32 ": MISMATCH: flash %s, file %s\n", image.path, image.offset,
               flashed, want);
        return ESP_ERR_INVALID_CRC;
    }
    printf("mainFlasher: verify %s at 0x%06" PRIx32 ": %" PRIu32 " bytes match (md5 %s, %d ms)\n", image.path,
           image.offset, size, want, ms);
    return ESP_OK;
}

esp_err_t flashFile(const Image &image)
{
    FILE *f = fopen(image.path, "rb");
    if (!f) return ESP_ERR_NOT_FOUND;
    const bool gz = isGzip(image.path);
    uint32_t size = 0;
    if (!imageSize(f, gz, size)) {
        fclose(f);
        return ESP_FAIL;
    }
    const int64_t start = esp_timer_get_time();
    printf("mainFlasher: %s: %" PRIu32 " bytes%s at 0x%06" PRIx32 "\n", image.path, size,
           gz ? " inflated" : "", image.offset);

    BlockWriter out(size);
    uint8_t begin[20];
    put32(begin + 0, size);           // erase size
    put32(begin + 4, out.blocks);
    put32(begin + 8, kBlock);
    put32(begin + 12, image.offset);
    put32(begin + 16, 0);             // not encrypted (S2 and later ROMs)
    // The ROM erases the region before answering: allow ~30 s per MB.
    esp_err_t err = command(FLASH_BEGIN, begin, sizeof(begin), 0,
                            3000 + static_cast<int>(size / 1024 * 30));
    if (err != ESP_OK) { fclose(f); return err; }
    const int64_t erased = esp_timer_get_time();

    // The file in pieces; a .gz through the inflater.
    GzipStream gunzip([&](const uint8_t *p, size_t n) { return out.put(p, n); });
    bool ok = true;
    size_t got;
    while (ok && (got = fread(inBuf, 1, sizeof(inBuf), f)) > 0) {
        ok = gz ? gunzip.push(inBuf, got) : out.put(inBuf, got);
    }
    fclose(f);
    if (ok && gz && !gunzip.finish()) ok = false;
    if (ok) ok = out.finish();
    if (!ok) {
        if (gz && gunzip.error() && !gunzip.stopped())
            printf("mainFlasher: %s: gzip: %s\n", image.path, gunzip.error());
        return out.err != ESP_OK ? out.err : ESP_FAIL;
    }

    // Verify: the ROM's MD5 of what it wrote against what was sent.
    char want[33];
    uint8_t digest[16];
    esp_rom_md5_final(digest, &out.md5);
    for (int i = 0; i < 16; ++i) sprintf(want + 2 * i, "%02x", digest[i]);
    char flashed[33];
    err = flashMd5(image.offset, size, flashed);
    if (err != ESP_OK) return err;
    const int ms = static_cast<int>((esp_timer_get_time() - start) / 1000);
    const int eraseMs = static_cast<int>((erased - start) / 1000);
    if (strcasecmp(flashed, want) != 0) {
        printf("mainFlasher: %s: MD5 mismatch: flash %s, sent %s\n", image.path, flashed, want);
        return ESP_ERR_INVALID_CRC;
    }
    printf("mainFlasher: %s: written and verified in %d ms (erase %d ms; %.0f kB/s), md5 %s\n",
           image.path, ms, eraseMs, size / 1.024 / ms, want);
    return ESP_OK;
}

// A bus-facing pin handed back: a plain input, no output, no pulls.
// (gpio_reset_pin() alone leaves the pull-up on: a weak pull on an Atari
// data line.)
void floatPin(gpio_num_t pin)
{
    gpio_reset_pin(pin);
    gpio_set_direction(pin, GPIO_MODE_INPUT);
    gpio_set_pull_mode(pin, GPIO_FLOATING);
}

void openDrain(gpio_num_t pin, int level)
{
    gpio_set_level(pin, level);
    gpio_set_direction(pin, GPIO_MODE_INPUT_OUTPUT_OD);
}

esp_err_t uartBegin()
{
    if (uart_is_driver_installed(kUart))
        uart_driver_delete(kUart);
    uart_config_t cfg = {};
    cfg.baud_rate = kRomBaud;
    cfg.data_bits = UART_DATA_8_BITS;
    cfg.parity = UART_PARITY_DISABLE;
    cfg.stop_bits = UART_STOP_BITS_1;
    cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    cfg.source_clk = UART_SCLK_DEFAULT;
    esp_err_t err = uart_driver_install(kUart, 4096, 4096, 0, nullptr, 0);
    if (err != ESP_OK) return err;
    err = uart_param_config(kUart, &cfg);
    if (err != ESP_OK) return err;
    return uart_set_pin(kUart, kTxGpio, kRxGpio, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
}

void uartEnd()
{
    uart_driver_delete(kUart);
    // Back to floating inputs: TX idles high into the main board's RXD0
    // otherwise, and that's an Atari data line (D6; RX is D5).
    floatPin(static_cast<gpio_num_t>(kTxGpio));
    floatPin(static_cast<gpio_num_t>(kRxGpio));
}

// The Atari-activity check, before any reset or flash of the main board:
// phi2 and the two data lines the Sidecar sees (D0, D1) must show no edge at
// all for 50 ms (beyond a small noise allowance), whatever is driving them.
// A running Atari toggles all three constantly; so does a main board running
// a FAKE_CLOCK build (its bench bus): both are refused, which is the point:
// a live, booting Atari system can't be reset or serial-flashed from here
// either. No clock rates.
struct BusLine {
    int gpio;
    const char *name;
};
constexpr BusLine kBusLines[] = {{4, "phi2"}, {7, "D0"}, {15, "D1"}};
constexpr int kCheckMs = 50;

// A line counts as active above this many edges in the check's 50 ms. A
// running Atari gives ~180,000 on phi2 (1.79 MHz), the bench's FAKE_CLOCK
// ~128,000 (measured), and its data lines tens of thousands. The lines get
// weak internal pull-downs for the probe only (inputs only otherwise, as
// the Sidecar's taps should be on a real Atari): a main board off its Atari
// leaves them floating, which without a pull read mostly 0-4 edges but in
// bursts of up to 1,173 on phi2 (the main board just put in download mode).
// The threshold is the second guard: ~8x that unpulled noise, 13-18x under
// either clock; with an Atari on, phi2 alone clears it.
constexpr uint32_t kNoiseEdges = 10000;

struct Activity {
    uint32_t edges[sizeof(kBusLines) / sizeof(kBusLines[0])];
    bool any;   // some line over kNoiseEdges
};

// Edges per checked line over ms milliseconds of GPIO-register reads (all
// three below GPIO32: one register).
Activity busActivity(int ms)
{
    constexpr size_t n = sizeof(kBusLines) / sizeof(kBusLines[0]);
    uint32_t bits[n];
    for (size_t k = 0; k < n; ++k) {
        bits[k] = 1u << kBusLines[k].gpio;
        gpio_input_enable(static_cast<gpio_num_t>(kBusLines[k].gpio));
        gpio_pulldown_en(static_cast<gpio_num_t>(kBusLines[k].gpio));   // the probe only
    }
    vTaskDelay(pdMS_TO_TICKS(5));   // let a floating line settle low
    Activity a = {};
    uint32_t last = REG_READ(GPIO_IN_REG);
    const int64_t end = esp_timer_get_time() + int64_t(ms) * 1000;
    while (esp_timer_get_time() < end) {
        for (int i = 0; i < 256; ++i) {   // fast reads between clock checks
            const uint32_t now = REG_READ(GPIO_IN_REG);
            const uint32_t changed = now ^ last;
            last = now;
            if (changed) {
                for (size_t k = 0; k < n; ++k)
                    a.edges[k] += (changed & bits[k]) != 0;
            }
        }
    }
    for (size_t k = 0; k < n; ++k) {
        gpio_pulldown_dis(static_cast<gpio_num_t>(kBusLines[k].gpio));
        a.any |= a.edges[k] > kNoiseEdges;
    }
    return a;
}

void printActivity(const char *when, const Activity &a)
{
    printf("mainFlasher: edges in %d ms %s:", kCheckMs, when);
    for (size_t k = 0; k < sizeof(kBusLines) / sizeof(kBusLines[0]); ++k)
        printf(" %s %" PRIu32, kBusLines[k].name, a.edges[k]);
    printf(" (active above %" PRIu32 ") -> %s\n", kNoiseEdges, a.any ? "ACTIVE" : "quiet");
}

// True if the bus is idle; otherwise says why it refuses `what`.
bool busIdleFor(const char *what)
{
    const Activity a = busActivity(kCheckMs);
    printActivity("now", a);
    if (!a.any) return true;
    printf("mainFlasher: refusing to %s: phi2/D0/D1 are active (a running Atari, or a "
           "FAKE_CLOCK build); the main board is left untouched\n", what);
    return false;
}

void resetMainUnchecked()
{
    openDrain(kBootGpio, 1);
    openDrain(kEnGpio, 0);
    vTaskDelay(pdMS_TO_TICKS(100));
    openDrain(kEnGpio, 1);   // released: the main board's RC brings EN up
    vTaskDelay(pdMS_TO_TICKS(100));
    // Release IO0 (it's the link wire: back to an input for the link).
    gpio_set_direction(kBootGpio, GPIO_MODE_INPUT);
}

// main's eFuses through the ROM loader's register access (READ_REG /
// WRITE_REG), the way espefuse burns an ESP32-S3's BLOCK0 without a stub
// (espefuse/efuse/esp32s3: fields.py, mem_definition.py; esp32s3 efuse_reg.h).
constexpr uint32_t kEfuseBase = 0x60007000;
constexpr uint32_t kEfusePgmData0 = kEfuseBase + 0x000;   // 8 words, then 3 check words
constexpr uint32_t kEfuseRdWrDis = kEfuseBase + 0x02c;    // BLOCK0 word 0
constexpr uint32_t kEfuseRdRepeat1 = kEfuseBase + 0x034;  // BLOCK0 word 2: VDD_SPI_* in bits 4-6
constexpr uint32_t kEfuseRdMacSys4 = kEfuseBase + 0x054;  // BLOCK1: PSRAM_VENDOR in bits 7-8
constexpr uint32_t kEfuseRepeatErr0 = kEfuseBase + 0x17c; // 4 words; the fifth at +0x190
constexpr uint32_t kEfuseRepeatErr4 = kEfuseBase + 0x190;
constexpr uint32_t kEfuseConf = kEfuseBase + 0x1cc;
constexpr uint32_t kEfuseCmd = kEfuseBase + 0x1d4;
constexpr uint32_t kEfuseDacConf = kEfuseBase + 0x1e8;
constexpr uint32_t kEfuseWrTim1 = kEfuseBase + 0x1f4;
constexpr uint32_t kEfuseWrTim2 = kEfuseBase + 0x1f8;
constexpr uint32_t kEfuseWriteOp = 0x5a5a, kEfuseReadOp = 0x5aa5;
constexpr uint32_t kEfuseReadCmd = 0x1, kEfusePgmCmd = 0x2;
// set-flash-voltage 3.3V: VDD_SPI_XPD (4), VDD_SPI_TIEH (5), VDD_SPI_FORCE (6)
// of BLOCK0 word 2; WR_DIS bit 3 would protect them.
constexpr uint32_t kVddSpiXpd = 1u << 4, kVddSpiTieh = 1u << 5, kVddSpiForce = 1u << 6;
constexpr uint32_t kVddSpi33 = kVddSpiXpd | kVddSpiTieh | kVddSpiForce;
constexpr uint32_t kChipMagicReg = 0x40001000, kEsp32S3Magic = 0x9;

esp_err_t readReg(uint32_t addr, uint32_t &value)
{
    uint8_t data[4];
    put32(data, addr);
    const esp_err_t err = command(READ_REG, data, sizeof(data), 0, 500);
    if (err == ESP_OK) value = rxValue;
    return err;
}

// A delay after the write is esptool's way: a second, masked-out write to
// the UART date register carrying the delay (its 4th word: the delay
// before that write), so the ROM waits before it looks at anything.
constexpr uint32_t kUartDateReg = 0x60000080;   // esptool's ESP32-S3 UART_DATE_REG_ADDR

esp_err_t writeReg(uint32_t addr, uint32_t value, uint32_t delayAfterUs = 0)
{
    uint8_t data[32];
    put32(data + 0, addr);
    put32(data + 4, value);
    put32(data + 8, 0xffffffff);   // mask
    put32(data + 12, 0);           // delay before, us
    size_t len = 16;
    if (delayAfterUs) {
        put32(data + 16, kUartDateReg);
        put32(data + 20, 0);
        put32(data + 24, 0);       // mask 0: nothing written
        put32(data + 28, delayAfterUs);
        len = 32;
    }
    return command(WRITE_REG, data, len, 0, 500);
}

esp_err_t updateReg(uint32_t addr, uint32_t mask, uint32_t value)
{
    uint32_t v;
    esp_err_t err = readReg(addr, v);
    if (err != ESP_OK) return err;
    const int shift = __builtin_ctz(mask);
    return writeReg(addr, (v & ~mask) | ((value << shift) & mask));
}

// The controller idle: no read or program command pending (read twice, as
// espefuse does: a read command's completion needs a second look).
esp_err_t efuseWaitIdle()
{
    const int64_t deadline = esp_timer_get_time() + 1000000;
    while (esp_timer_get_time() < deadline) {
        uint32_t cmd;
        esp_err_t err = readReg(kEfuseCmd, cmd);
        if (err != ESP_OK) return err;
        if ((cmd & (kEfuseReadCmd | kEfusePgmCmd)) == 0) {
            err = readReg(kEfuseCmd, cmd);
            if (err != ESP_OK) return err;
            if ((cmd & (kEfuseReadCmd | kEfusePgmCmd)) == 0) return ESP_OK;
        }
    }
    return ESP_ERR_TIMEOUT;
}

esp_err_t efuseClearPgm()
{
    esp_err_t err = efuseWaitIdle();
    for (uint32_t r = kEfusePgmData0; err == ESP_OK && r < kEfusePgmData0 + 32; r += 4) err = writeReg(r, 0);
    return err;
}

// Reload the read registers from the eFuses.
esp_err_t efuseRead()
{
    esp_err_t err = efuseWaitIdle();
    if (err == ESP_OK) err = writeReg(kEfuseConf, kEfuseReadOp);
    // As espefuse: 1 ms after the read command, since the ROM loader checks
    // some eFuse registers after each command it completes.
    if (err == ESP_OK) err = writeReg(kEfuseCmd, kEfuseReadCmd, 1000);
    if (err == ESP_OK) err = efuseWaitIdle();
    return err;
}

// One burn of BLOCK0 word 2's bits (espefuse's burn_words for one block):
// timing for the 40 MHz crystal, program registers cleared, the word, the
// program command, then a read back.
esp_err_t efuseBurnBlock0Word2(uint32_t bits)
{
    esp_err_t err = updateReg(kEfuseDacConf, 0xff << 9, 0xff);     // DAC_NUM
    if (err == ESP_OK) err = updateReg(kEfuseDacConf, 0xff, 0x28);  // DAC_CLK_DIV
    if (err == ESP_OK) err = updateReg(kEfuseWrTim1, 0xffff << 8, 0x3000);   // PWR_ON_NUM
    if (err == ESP_OK) err = updateReg(kEfuseWrTim2, 0xffff, 0x190);         // PWR_OFF_NUM
    if (err == ESP_OK) err = efuseClearPgm();
    if (err == ESP_OK) err = efuseWaitIdle();
    if (err == ESP_OK) err = writeReg(kEfusePgmData0 + 8, bits);
    if (err == ESP_OK) err = efuseWaitIdle();
    if (err == ESP_OK) err = writeReg(kEfuseConf, kEfuseWriteOp);
    if (err == ESP_OK) err = writeReg(kEfuseCmd, kEfusePgmCmd | (0 << 2));   // BLOCK0
    if (err == ESP_OK) err = efuseWaitIdle();
    if (err == ESP_OK) err = efuseClearPgm();
    if (err == ESP_OK) err = efuseRead();
    return err;
}

const char *psramVendorName(uint32_t v)
{
    return v == 0 ? "none" : v == 1 ? "AP_3v3" : v == 2 ? "AP_1v8" : "?";
}

}  // namespace

void holdMain()
{
    openDrain(kBootGpio, 1);
    openDrain(kEnGpio, 0);
}

esp_err_t resetMain()
{
    if (!busIdleFor("reset the main board")) return ESP_ERR_INVALID_STATE;
    resetMainUnchecked();
    return ESP_OK;
}

esp_err_t enterDownloadMode()
{
    if (uart_is_driver_installed(kUart)) {
        printf("mainFlasher: refusing download mode: the flash UART is already driving its pins\n");
        return ESP_ERR_INVALID_STATE;
    }
    if (!busIdleFor("reset the main board into download mode")) return ESP_ERR_INVALID_STATE;
    openDrain(kBootGpio, 0);   // IO0 low across the EN release: download mode
    openDrain(kEnGpio, 0);
    vTaskDelay(pdMS_TO_TICKS(100));
    openDrain(kEnGpio, 1);
    // The ROM samples IO0 as EN rises; hold it past that.
    vTaskDelay(pdMS_TO_TICKS(100));
    gpio_set_direction(kBootGpio, GPIO_MODE_INPUT);
    return ESP_OK;
}

void releasePins()
{
    if (uart_is_driver_installed(kUart)) uart_driver_delete(kUart);
    floatPin(static_cast<gpio_num_t>(kTxGpio));
    floatPin(static_cast<gpio_num_t>(kRxGpio));
}

int probeMainTx()
{
    // Its idle level against a weak pull-down: high only if main's TXD0
    // drives it (the ROM's UART0 idles high in download mode).
    const gpio_num_t rx = static_cast<gpio_num_t>(kRxGpio);
    gpio_reset_pin(rx);
    gpio_set_direction(rx, GPIO_MODE_INPUT);
    gpio_set_pull_mode(rx, GPIO_PULLDOWN_ONLY);
    vTaskDelay(pdMS_TO_TICKS(5));
    int highs = 0;
    for (int i = 0; i < 100; ++i) {
        highs += gpio_get_level(rx);
        esp_rom_delay_us(10);
    }
    floatPin(rx);
    return highs;
}

void checkBus()
{
    const Activity a = busActivity(kCheckMs);
    printActivity("now", a);
    printf("mainFlasher: reset/flash would be %s\n", a.any ? "REFUSED" : "allowed");
}

bool checkBusSelfTest()
{
    // Drives the D0 wire itself, so only with the bus idle, and with the
    // main board held in reset meanwhile (its D0 pin released).
    if (!busIdleFor("run the self-test (it drives D0)")) return false;
    openDrain(kEnGpio, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    constexpr int kD0Gpio = 7;
    ledc_timer_config_t timer = {};
    timer.speed_mode = LEDC_LOW_SPEED_MODE;
    timer.duty_resolution = LEDC_TIMER_4_BIT;
    timer.timer_num = LEDC_TIMER_3;
    timer.freq_hz = 1000000;   // ~ an Atari's clock: well over kNoiseEdges
    timer.clk_cfg = LEDC_AUTO_CLK;
    ledc_channel_config_t ch = {};
    ch.gpio_num = kD0Gpio;
    ch.speed_mode = LEDC_LOW_SPEED_MODE;
    ch.channel = LEDC_CHANNEL_7;
    ch.timer_sel = LEDC_TIMER_3;
    ch.duty = 8;   // 50 %
    const bool started = ledc_timer_config(&timer) == ESP_OK && ledc_channel_config(&ch) == ESP_OK;
    const Activity a = started ? busActivity(kCheckMs) : Activity{};
    ledc_stop(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_7, 0);
    floatPin(static_cast<gpio_num_t>(kD0Gpio));   // the sampler's input again, no pulls
    openDrain(kEnGpio, 1);   // let the main board boot again
    printActivity("with a 1 MHz square wave on D0", a);
    const bool detected = a.edges[1] > kNoiseEdges;   // kBusLines[1] is D0
    printf("mainFlasher: self-test %s\n", detected ? "PASSED" : "FAILED");
    return detected;
}

namespace {
// One download-mode session: report, and with burn, burn the missing bits.
// forced: VDD_SPI forced to 3.3 V as read in this session.
esp_err_t efuseSession(bool burn, bool &forced)
{
    forced = false;
    esp_err_t err = enterDownloadMode();   // the bus check first
    if (err != ESP_OK) return err;
    err = uartBegin();
    if (err != ESP_OK) {
        printf("mainFlasher: UART setup failed: %s\n", esp_err_to_name(err));
        resetMainUnchecked();
        return err;
    }
    vTaskDelay(pdMS_TO_TICKS(50));
    uart_flush_input(kUart);
    err = sync();
    bool reported = false;
    if (err != ESP_OK) {
        printf("mainFlasher: no answer from the main board's ROM (%s): check EN/IO0/UART wiring, and that the "
               "Atari is off (MPD must be low)\n", esp_err_to_name(err));
        reported = true;
    }
    uint32_t magic = 0, word2 = 0, wrDis = 0, sys4 = 0;
    if (err == ESP_OK) err = readReg(kChipMagicReg, magic);
    if (err == ESP_OK) err = readReg(kEfuseRdRepeat1, word2);
    if (err == ESP_OK) err = readReg(kEfuseRdWrDis, wrDis);
    if (err == ESP_OK) err = readReg(kEfuseRdMacSys4, sys4);
    const uint32_t psram = (sys4 >> 7) & 3;
    if (err == ESP_OK) {
        printf("mainFlasher: efuse: chip magic 0x%" PRIx32 "%s; VDD_SPI_FORCE %d TIEH %d XPD %d; PSRAM vendor %s; "
               "WR_DIS 0x%08" PRIx32 "\n", magic, magic == kEsp32S3Magic ? " (ESP32-S3)" : " (NOT an ESP32-S3)",
               !!(word2 & kVddSpiForce), !!(word2 & kVddSpiTieh), !!(word2 & kVddSpiXpd), psramVendorName(psram),
               wrDis);
    }
    const uint32_t missing = kVddSpi33 & ~word2;
    if (err != ESP_OK) {
        // reported below
    } else if (magic != kEsp32S3Magic) {
        printf("mainFlasher: efuse: not an ESP32-S3: left alone\n");
        err = ESP_ERR_NOT_SUPPORTED;
        reported = true;
    } else if (!missing) {
        printf("mainFlasher: efuse: flash voltage already forced to 3.3 V: ok\n");
        forced = true;
    } else if ((word2 & kVddSpiForce) && !(word2 & kVddSpiTieh)) {
        printf("mainFlasher: efuse: WARNING: VDD_SPI_FORCE is burned, but not to 3.3 V: left alone\n");
        err = ESP_ERR_INVALID_STATE;
        reported = true;
    } else if (psram == 2) {
        printf("mainFlasher: efuse: 1.8 V PSRAM suggests a 1.8 V-flash module: left alone\n");
        err = ESP_ERR_NOT_SUPPORTED;
        reported = true;
    } else if (wrDis & (1u << 3)) {
        printf("mainFlasher: efuse: VDD_SPI_* are write-disabled (WR_DIS bit 3): can't burn\n");
        err = ESP_ERR_INVALID_STATE;
        reported = true;
    } else if (!burn) {
        printf("mainFlasher: efuse: flash voltage NOT forced: \"flash efuse yes\" burns VDD_SPI_FORCE, TIEH and "
               "XPD (3.3 V; permanent)\n");
    } else {
        printf("mainFlasher: efuse: burning flash voltage 3.3 V (VDD_SPI_FORCE, TIEH, XPD: bits 0x%02" PRIx32
               " of BLOCK0 word 2; PSRAM vendor %s)\n", missing, psramVendorName(psram));
        for (int attempt = 0; attempt < 3; ++attempt) {
            err = efuseBurnBlock0Word2(missing);
            if (err != ESP_OK) break;
            uint32_t errs[5] = {};
            for (int i = 0; i < 4 && err == ESP_OK; ++i) err = readReg(kEfuseRepeatErr0 + 4 * i, errs[i]);
            if (err == ESP_OK) err = readReg(kEfuseRepeatErr4, errs[4]);
            if (err == ESP_OK) err = readReg(kEfuseRdRepeat1, word2);
            if (err != ESP_OK) break;
            const bool repeatErr = errs[1] & kVddSpi33;   // word 2's repeat-check errors
            printf("mainFlasher: efuse: after burn %d: word 2 0x%08" PRIx32 ", repeat errors %08" PRIx32 " %08" PRIx32
                   " %08" PRIx32 " %08" PRIx32 " %08" PRIx32 "\n", attempt + 1, word2, errs[0], errs[1], errs[2],
                   errs[3], errs[4]);
            if ((word2 & kVddSpi33) == kVddSpi33 && !repeatErr) break;
            err = ESP_ERR_INVALID_CRC;
        }
        printf("mainFlasher: efuse: %s\n", err == ESP_OK ? "burned (as read back in this session)" : "burn FAILED");
        reported = true;
    }
    if (err != ESP_OK && !reported) printf("mainFlasher: efuse: %s\n", esp_err_to_name(err));
    uartEnd();
    resetMainUnchecked();   // it's in download mode: checked on the way in
    return err;
}
}  // namespace

esp_err_t flashVoltageEfuse(bool burn)
{
    bool forced = false;
    esp_err_t err = efuseSession(burn, forced);
    if (err != ESP_OK || !burn || forced) return err;
    // Burned this session: the proof is a fresh look, from an EN reset into
    // download mode again (the ROM reloads the eFuses at reset).
    vTaskDelay(pdMS_TO_TICKS(300));
    printf("mainFlasher: efuse: checking again after a reset\n");
    err = efuseSession(false, forced);
    if (err == ESP_OK && !forced) err = ESP_ERR_INVALID_CRC;
    printf("mainFlasher: efuse: %s\n", err == ESP_OK ? "flash voltage forced to 3.3 V: confirmed after a reset"
                                                   : "NOT confirmed after a reset");
    return err;
}

esp_err_t eraseAll()
{
    esp_err_t err = enterDownloadMode();   // the bus check first
    if (err != ESP_OK) return err;
    err = uartBegin();
    if (err != ESP_OK) {
        printf("mainFlasher: UART setup failed: %s\n", esp_err_to_name(err));
        resetMainUnchecked();
        return err;
    }
    vTaskDelay(pdMS_TO_TICKS(50));
    uart_flush_input(kUart);
    const int64_t start = esp_timer_get_time();
    err = sync();
    if (err == ESP_OK) err = attachFlash();
    if (err != ESP_OK) {
        printf("mainFlasher: no answer from the main board's ROM (%s): check EN/IO0/UART wiring, and that the "
               "Atari is off (MPD must be low)\n", esp_err_to_name(err));
    } else {
        // The ROM loader has no chip erase (esptool's erase-flash is its
        // stub's): FLASH_BEGIN over the whole chip erases it all before it
        // answers, and no FLASH_DATA follows.
        printf("mainFlasher: erase: all %" PRIu32 " MB of main's flash (FLASH_BEGIN over the chip; ~1 min)\n",
               kMainFlashBytes >> 20);
        uint8_t begin[20];
        put32(begin + 0, kMainFlashBytes);
        put32(begin + 4, 0);         // no blocks follow
        put32(begin + 8, kBlock);
        put32(begin + 12, 0);        // offset
        put32(begin + 16, 0);        // not encrypted
        err = command(FLASH_BEGIN, begin, sizeof(begin), 0, 3000 + static_cast<int>(kMainFlashBytes / 1024 * 30));
        const int eraseMs = static_cast<int>((esp_timer_get_time() - start) / 1000);
        if (err == ESP_OK) {
            // Proof: the ROM's MD5 of the whole chip against all 0xff.
            md5_context_t md5;
            esp_rom_md5_init(&md5);
            memset(inBuf, 0xff, sizeof(inBuf));
            for (uint32_t done = 0; done < kMainFlashBytes; done += sizeof(inBuf))
                esp_rom_md5_update(&md5, inBuf, sizeof(inBuf));
            uint8_t digest[16];
            esp_rom_md5_final(digest, &md5);
            char want[33], flashed[33];
            for (int i = 0; i < 16; ++i) sprintf(want + 2 * i, "%02x", digest[i]);
            err = flashMd5(0, kMainFlashBytes, flashed);
            if (err == ESP_OK && strcasecmp(flashed, want) != 0) {
                printf("mainFlasher: erase: NOT blank: md5 %s, all-0xff %s\n", flashed, want);
                err = ESP_ERR_INVALID_CRC;
            } else if (err == ESP_OK) {
                printf("mainFlasher: erase: erased in %d ms, verified blank (md5 %s) in %d ms\n", eraseMs, want,
                       static_cast<int>((esp_timer_get_time() - start) / 1000) - eraseMs);
            }
        }
        if (err != ESP_OK && err != ESP_ERR_INVALID_CRC)
            printf("mainFlasher: erase: %s\n", esp_err_to_name(err));
    }
    uartEnd();
    resetMainUnchecked();   // nothing to boot now: main's ROM finds no image
    return err;
}

esp_err_t flashImages(const Image *images, size_t count, bool reverify)
{
    size_t present = 0;
    for (size_t i = 0; i < count; ++i) {
        struct stat st;
        if (stat(images[i].path, &st) == 0) ++present;
        else printf("mainFlasher: %s: not found, skipped\n", images[i].path);
    }
    if (present == 0) {
        printf("mainFlasher: nothing to flash\n");
        return ESP_ERR_NOT_FOUND;
    }
    const int64_t start = esp_timer_get_time();
    esp_err_t err = ESP_FAIL;
    for (const int baud : kFlashBauds) {
        // The bus check first, with the UART still off: then download mode.
        err = enterDownloadMode();
        if (err != ESP_OK) return err;
        err = uartBegin();
        if (err != ESP_OK) {
            printf("mainFlasher: UART setup failed: %s\n", esp_err_to_name(err));
            resetMainUnchecked();
            return err;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
        uart_flush_input(kUart);
        err = sync();
        if (err == ESP_OK) err = attachFlash();
        if (err != ESP_OK) {
            printf("mainFlasher: no answer from the main board's ROM (%s): check EN/IO0/UART "
                   "wiring, and that the Atari is off (MPD must be low)\n", esp_err_to_name(err));
            uartEnd();
            break;   // a slower rate won't help: the ROM never answered at 115200
        }
        err = changeBaud(baud);
        for (size_t i = 0; i < count && err == ESP_OK; ++i) {
            struct stat st;
            if (stat(images[i].path, &st) != 0) continue;
            err = flashFile(images[i]);
        }
        if (err == ESP_OK && reverify) {
            printf("mainFlasher: -v: every image again, now all are written\n");
            for (size_t i = 0; i < count && err == ESP_OK; ++i) {
                struct stat st;
                if (stat(images[i].path, &st) != 0) continue;
                err = verifyFile(images[i]);
            }
            if (err != ESP_OK) {
                uartEnd();
                break;   // written, but not as the files say: rewriting at a slower rate won't explain it
            }
        }
        uartEnd();
        if (err == ESP_OK) break;
        printf("mainFlasher: failed at %d baud (%s)%s\n", baud, esp_err_to_name(err),
               baud != kFlashBauds[1] ? "; again, slower" : "");
    }
    resetMainUnchecked();   // it's in download mode: checked on the way in
    printf("mainFlasher: %s in %d ms; main board reset into its firmware\n",
           err == ESP_OK ? "done" : esp_err_to_name(err),
           static_cast<int>((esp_timer_get_time() - start) / 1000));
    return err;
}

}  // namespace mainFlasher
