// ascope_esp32: a classic ESP32 (a D1 Mini ESP32 clone) as an analog scope
// on the Atari's bus (2026-12-07), the ESP32 counterpart of tools/ascope/
// (the Pico 2's), same protocol, same host tool (tools/ascope_capture.py).
// Why: a halted 6502 loses A15 (1 -> 0) ~1 ms into a long RDY hold
// (AGENTS.md, HALT_HOLD); the logic analyzers show only the digital result,
// not whether the pin's level sags first.
//
// The classic ESP32's ADC1 runs continuously through I2S DMA at up to
// 2 MS/s (IDF's SOC_ADC_SAMPLE_FREQ_THRES_HIGH; the S3's tops out at 83 kS/s),
// round robin over the channels given (ADC1 only: ADC2 can't do DMA). Each
// conversion frame is copied, in the driver's ISR, into a ring of uint16
// results (IDF's type1 format: bits 0-11 the value, 12-15 the channel), so
// the host sorts channels by the word itself. The analyzers' chain trigger
// (rising edge, TRIG_GPIO) marks the ring's position, interpolated within
// the frame in progress from the time since the last frame; `post` samples
// later the ADC stops and the ring goes out on the console UART (the board's
// USB-serial chip), oldest first.
//
// ADC1 channels and pins: 0 = GPIO36 (SVP), 3 = GPIO39 (SVN), 4 = GPIO32,
// 5 = GPIO33, 6 = GPIO34, 7 = GPIO35. Inputs through 2:1 dividers (the pins
// take ~3.1 V at most with 12 dB attenuation, and aren't 5 V tolerant).
// The trigger: TRIG_GPIO (16), 3.3 V logic straight from the chain.
//
// Protocol (921600 baud; text lines in, text lines + one binary block out):
//   arm [post]       start (the ring from empty); "ARMED ..."; after the
//                    trigger and `post` more samples: "CAPTURED n=<samples>
//                    trig=<index> first_ch=0 nch=<channels> rate=<measured
//                    S/s> valid=<written> fmt=type1", n little-endian uint16
//                    oldest first, then "END".
//   trig             a software trigger (testing).
//   chans <c,c,...>  ADC1 channels in the round robin (default 0).
//   rate <hz>        the sample rate asked for (default 2000000).
//   pins             the trigger pin's level and the newest sample per channel.
//   abort            stop.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_adc/adc_continuous.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"

#define TRIG_GPIO 16
#define UART UART_NUM_0
#define FRAME_BYTES 256   // 128 results: 64 us at 2 MS/s

static uint16_t *ring;
static uint32_t ringN;   // a multiple of the frame's results
static adc_continuous_handle_t adc;
static volatile bool running, triggered, done;
static volatile uint32_t total;        // results written since arming
static volatile int64_t lastFrameUs;   // when the last frame landed
static volatile uint32_t trigTotal;
static uint32_t postSamples;
static int64_t startUs, stopUs;
static uint32_t rateHz = 2000000;
static uint8_t chans[8] = {0};
static int nch = 1;
static TaskHandle_t mainTask;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

static void out(const char *fmt, ...) {
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    uart_write_bytes(UART, b, n < (int)sizeof(b) ? n : (int)sizeof(b) - 1);
}

static bool IRAM_ATTR onFrame(adc_continuous_handle_t h, const adc_continuous_evt_data_t *e, void *u) {
    (void)h; (void)u;
    if (!running || done) return false;
    const uint32_t n = e->size / 2;
    portENTER_CRITICAL_ISR(&mux);
    const uint32_t pos = total % ringN;   // frames divide ringN
    memcpy(ring + pos, e->conv_frame_buffer, n * 2);
    total += n;
    lastFrameUs = esp_timer_get_time();
    bool fin = triggered && total - trigTotal >= postSamples;
    portEXIT_CRITICAL_ISR(&mux);
    if (fin) {
        done = true;
        BaseType_t woke = pdFALSE;
        vTaskNotifyGiveFromISR(mainTask, &woke);
        return woke == pdTRUE;
    }
    return false;
}

static void IRAM_ATTR onTrig(void *arg) {
    (void)arg;
    if (!running || triggered) return;
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL_ISR(&mux);
    // The frame in progress: interpolate at the asked rate.
    const uint32_t extra = (uint32_t)((now - lastFrameUs) * (int64_t)rateHz / 1000000);
    trigTotal = total + (extra < FRAME_BYTES / 2 ? extra : FRAME_BYTES / 2);
    triggered = true;
    portEXIT_CRITICAL_ISR(&mux);
}

static void stopAdc(void) {
    if (adc) {
        if (running) adc_continuous_stop(adc);
        adc_continuous_deinit(adc);
        adc = NULL;
    }
    running = false;
}

static bool startAdc(void) {
    stopAdc();
    adc_continuous_handle_cfg_t hc = {
        .max_store_buf_size = FRAME_BYTES * 8,
        .conv_frame_size = FRAME_BYTES,
        .flags = {.flush_pool = 1},
    };
    if (adc_continuous_new_handle(&hc, &adc) != ESP_OK) return false;
    adc_digi_pattern_config_t pat[8];
    for (int i = 0; i < nch; i++)
        pat[i] = (adc_digi_pattern_config_t){.atten = ADC_ATTEN_DB_12, .channel = chans[i], .unit = ADC_UNIT_1,
                                             .bit_width = 12};
    adc_continuous_config_t cc = {
        .pattern_num = nch,
        .adc_pattern = pat,
        .sample_freq_hz = rateHz,
        .conv_mode = ADC_CONV_SINGLE_UNIT_1,
    };
    if (adc_continuous_config(adc, &cc) != ESP_OK) return false;
    adc_continuous_evt_cbs_t cbs = {.on_conv_done = onFrame};
    if (adc_continuous_register_event_callbacks(adc, &cbs, NULL) != ESP_OK) return false;
    total = 0;
    triggered = done = false;
    lastFrameUs = startUs = esp_timer_get_time();
    running = true;
    if (adc_continuous_start(adc) != ESP_OK) { running = false; return false; }
    return true;
}

static void sendCapture(void) {
    const uint32_t end = total;
    const uint32_t valid = end < ringN ? end : ringN;
    const uint32_t first = end - valid;
    const uint32_t trigIdx = trigTotal >= first ? trigTotal - first : 0;
    const uint32_t rate = stopUs > startUs ? (uint32_t)((int64_t)end * 1000000 / (stopUs - startUs)) : rateHz;
    out("CAPTURED n=%lu trig=%lu first_ch=0 nch=%d rate=%lu valid=%lu fmt=type1 asked=%lu\n", (unsigned long)valid,
        (unsigned long)trigIdx, nch, (unsigned long)rate, (unsigned long)end, (unsigned long)rateHz);
    const uint32_t pos = end % ringN;
    if (end >= ringN) uart_write_bytes(UART, (const char *)(ring + pos), (ringN - pos) * 2);
    uart_write_bytes(UART, (const char *)ring, pos * 2);
    out("\nEND\n");
    uart_wait_tx_done(UART, portMAX_DELAY);
}

static void command(char *line) {
    if (strncmp(line, "arm", 3) == 0) {
        const long p = strtol(line + 3, NULL, 0);
        postSamples = p > 0 && p < (long)ringN ? (uint32_t)p : ringN / 5;
        if (!startAdc()) { out("ERR adc start\n"); return; }
        out("ARMED ring=%lu post=%lu nch=%d rate=%lu\n", (unsigned long)ringN, (unsigned long)postSamples, nch,
            (unsigned long)rateHz);
    } else if (strcmp(line, "trig") == 0) {
        onTrig(NULL);
        out("TRIG %s\n", running ? "taken" : "ignored (not armed)");
    } else if (strncmp(line, "chans", 5) == 0) {
        int n = 0;
        for (char *p = line + 5; *p && n < 8;) {
            while (*p == ' ' || *p == ',') p++;
            if (!*p) break;
            const long c = strtol(p, &p, 0);
            if (c >= 0 && c <= 7) chans[n++] = (uint8_t)c;
        }
        if (n) nch = n;
        out("CHANS");
        for (int i = 0; i < nch; i++) out(" %d", chans[i]);
        out("\n");
    } else if (strncmp(line, "rate", 4) == 0) {
        const long r = strtol(line + 4, NULL, 0);
        if (r >= 20000 && r <= 2000000) rateHz = (uint32_t)r;
        out("RATE %lu\n", (unsigned long)rateHz);
    } else if (strcmp(line, "pins") == 0) {
        out("PINS trig(GPIO%d)=%d running=%d total=%lu", TRIG_GPIO, gpio_get_level(TRIG_GPIO), running,
            (unsigned long)total);
        if (total) {
            int seen[8] = {0};
            for (uint32_t k = 1; k <= 64 && k <= total; k++) {
                const uint16_t w = ring[(total - k) % ringN];
                const int c = w >> 12;
                if (c < 8 && !seen[c]) {
                    seen[c] = 1;
                    out(" ch%d=%u (%.3f V at the pin)", c, w & 0xfff, (w & 0xfff) * 3.1f / 4096.0f);
                }
            }
        }
        out("\n");
    } else if (strcmp(line, "abort") == 0) {
        stopAdc();
        out("ABORTED\n");
    } else if (line[0]) {
        out("ERR unknown command: %s\n", line);
    }
}

void app_main(void) {
    mainTask = xTaskGetCurrentTaskHandle();
    uart_driver_install(UART, 1024, 8192, 0, NULL, 0);
    // The biggest internal block there is, in whole frames.
    size_t sz = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    sz = sz > 16384 ? sz - 8192 : sz / 2;   // leave room for the driver and the stack
    ringN = (uint32_t)(sz / 2) / (FRAME_BYTES / 2) * (FRAME_BYTES / 2);
    ring = heap_caps_malloc(ringN * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    gpio_config_t g = {.pin_bit_mask = 1ULL << TRIG_GPIO, .mode = GPIO_MODE_INPUT,
                       .pull_up_en = GPIO_PULLUP_DISABLE, .pull_down_en = GPIO_PULLDOWN_DISABLE,
                       .intr_type = GPIO_INTR_POSEDGE};
    gpio_config(&g);
    gpio_install_isr_service(ESP_INTR_FLAG_IRAM);
    gpio_isr_handler_add(TRIG_GPIO, onTrig, NULL);
    out("\nASCOPE esp32 ring=%lu samples (%lu ms at %lu S/s), trigger GPIO%d\n", (unsigned long)ringN,
        (unsigned long)((uint64_t)ringN * 1000 / rateHz), (unsigned long)rateHz, TRIG_GPIO);

    char line[64];
    int len = 0;
    for (;;) {
        if (ulTaskNotifyTake(pdTRUE, 0) && done) {
            stopUs = lastFrameUs;   // the last frame kept
            stopAdc();
            sendCapture();
        }
        uint8_t c;
        if (uart_read_bytes(UART, &c, 1, pdMS_TO_TICKS(2)) != 1) continue;
        if (c != '\n' && c != '\r') {
            if (len < (int)sizeof(line) - 1) line[len++] = (char)c;
            continue;
        }
        line[len] = 0;
        len = 0;
        command(line);
    }
}
