// ascope: a spare Gusman LogicAnalyzer board (Pico 2, RP2350) as a slow
// analog scope for the Atari's bus (2026-12-07). Why: a halted 6502 loses
// A15 (1 -> 0) ~1 ms into a long RDY hold (AGENTS.md, HALT_HOLD); the
// analyzers see only the digital result, not whether the pin's level sags
// first. This samples up to three bus lines through the RP2350's ADC into a
// ring in RAM, all the time, and on the analyzers' chain trigger (the
// 3-pin daisy-chain jumper: the master's trigger out reaches this board's
// GPIO1, COMPLEX_TRIGGER_IN_PIN in Gusman's firmware) keeps going for the
// post-trigger samples, stops, and sends the ring to the host
// (tools/ascope_capture.py), so the record lines up with the analyzers'
// capture of the same failure.
//
// Wiring (bodges on the Pico 2's pads, not the board's headers: the
// headers go through the board's input buffers, which also DRIVE GPIO2-22
// and 26-28, channels 0-23 of the analyzer firmware; the buffer outputs on
// GPIO26-28 must be disconnected, or their translator disabled, before
// anything else drives those pads):
//   GPIO26 = ADC0, GPIO27 = ADC1, GPIO28 = ADC2: bus lines through dividers
//     (the ADC pins aren't 5 V tolerant; 2:1, e.g. 47k + 47k).
//   GPIO1: the chain trigger (rising edge). GPIO0 (the board ties it to
//     GPIO1: the analyzer's trigger out) stays an input here.
//   GPIO25: the LED, on while armed.
//
// The ADC runs free, round robin over the channels in use, 500 kS/s in all
// (96 ADC clocks of 48 MHz a conversion): one channel 2 us a sample, three
// 6 us. DMA writes it into ring[] endlessly (a data channel of RING_N
// transfers, re-triggered by a control channel that writes the ring's start
// back into its WRITE_ADDR_TRIG). Each sample is 16 bits: the 12-bit value,
// bit 15 the ADC's error flag (a conversion error).
//
// Protocol (USB CDC, text lines in, text lines + one binary block out):
//   arm [post]    start sampling (the ring from empty), wait for the
//                 trigger, then `post` more samples (default RING_N / 5);
//                 replies "ARMED ..."; at the end "CAPTURED n=<samples>
//                 trig=<index of the first sample at/after the trigger>
//                 first_ch=<channel of sample 0> nch=<channels> rate=<S/s>
//                 valid=<samples written since arming, capped at n>", the
//                 ring oldest first as n little-endian uint16, then "END".
//   trig          a software trigger (testing).
//   chans <n>     channels in the round robin: 1-3 (ADC0..ADC<n-1>).
//   pins          GPIO levels and one reading per ADC channel (wiring checks).
//   abort         stop sampling.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/stdio_usb.h"
#include "hardware/adc.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/sync.h"

#define TRIG_PIN 1
#define CHAIN_OUT_PIN 0
#define LED_PIN 25
#define ADC_RATE 500000u
// 300 KB of the RP2350's 520 KB: 0.3 s at 500 kS/s. A multiple of 3 and of
// 2, so the round robin's channel of each sample position stays the same
// across laps for any channel count.
#define RING_N 153600u

static uint16_t ring[RING_N];
static uint16_t *ringStart = ring;   // what the control channel writes back
static int dataCh, ctrlCh;
static volatile uint32_t laps;        // completed passes over ring[]
static volatile bool armed, triggered;
static volatile uint32_t trigTotal;   // samples written when the trigger came
static uint32_t postSamples = RING_N / 5;
static int nch = 3;

// Samples written since arming (laps and the data channel's position). A
// lap completed but not yet counted (its interrupt pending: the data
// channel's INTR bit, cleared by dmaIrq()) counts once the control channel
// has restarted it (position back below RING_N); else the total would step
// back a lap until the interrupt ran.
static uint32_t written(void) {
    for (;;) {
        const uint32_t l = laps;
        const bool pending = dma_hw->intr & (1u << dataCh);
        uint32_t pos = ((uint32_t)dma_hw->ch[dataCh].write_addr - (uint32_t)ring) / 2;
        if (pos > RING_N) pos = RING_N;
        if (l == laps && pending == (bool)(dma_hw->intr & (1u << dataCh)))
            return (l + (pending && pos < RING_N ? 1 : 0)) * RING_N + pos;
    }
}

static void dmaIrq(void) {
    if (dma_hw->ints0 & (1u << dataCh)) {
        dma_hw->ints0 = 1u << dataCh;
        laps++;
    }
}

static void trigIrq(uint gpio, uint32_t events) {
    (void)gpio; (void)events;
    if (armed && !triggered) {
        trigTotal = written();
        triggered = true;
    }
}

static void stopSampling(void) {
    adc_run(false);
    dma_channel_abort(ctrlCh);
    dma_channel_abort(dataCh);
    dma_channel_abort(ctrlCh);   // the data channel's abort may have chained it
    adc_fifo_drain();
    armed = false;
    gpio_put(LED_PIN, 0);
}

static void startSampling(void) {
    stopSampling();
    dma_hw->ints0 = 1u << dataCh;   // an abort may leave a completion pending
    laps = 0;
    triggered = false;
    adc_set_round_robin((1u << nch) - 1u);
    adc_select_input(0);
    adc_fifo_setup(true, true, 1, true, false);   // FIFO on, DREQ, threshold 1, error bit, 16-bit
    adc_set_clkdiv(0);   // as fast as it goes: 500 kS/s

    dma_channel_config c = dma_channel_get_default_config(dataCh);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_16);
    channel_config_set_read_increment(&c, false);
    channel_config_set_write_increment(&c, true);
    channel_config_set_dreq(&c, DREQ_ADC);
    channel_config_set_chain_to(&c, ctrlCh);
    dma_channel_configure(dataCh, &c, ring, &adc_hw->fifo, RING_N, false);

    dma_channel_config k = dma_channel_get_default_config(ctrlCh);
    channel_config_set_transfer_data_size(&k, DMA_SIZE_32);
    channel_config_set_read_increment(&k, false);
    channel_config_set_write_increment(&k, false);
    dma_channel_configure(ctrlCh, &k, &dma_hw->ch[dataCh].al2_write_addr_trig, &ringStart, 1, false);

    armed = true;
    gpio_put(LED_PIN, 1);
    dma_channel_start(dataCh);
    adc_run(true);
}

static void sendCapture(void) {
    const uint32_t end = written();   // sampling is stopped: final
    const uint32_t valid = end < RING_N ? end : RING_N;
    const uint32_t first = end - valid;   // total index of the oldest kept sample
    const uint32_t trigIdx = trigTotal >= first ? trigTotal - first : 0;
    printf("CAPTURED n=%lu trig=%lu first_ch=%lu nch=%d rate=%u valid=%lu laps=%lu\n",
           (unsigned long)valid, (unsigned long)trigIdx, (unsigned long)(first % nch), nch, ADC_RATE,
           (unsigned long)end, (unsigned long)laps);
    stdio_flush();
    // The ring oldest first: from the stop position round to it.
    stdio_set_translate_crlf(&stdio_usb, false);
    const uint32_t pos = end % RING_N;
    if (end >= RING_N) fwrite(ring + pos, 2, RING_N - pos, stdout);
    fwrite(ring, 2, pos, stdout);
    fflush(stdout);
    stdio_set_translate_crlf(&stdio_usb, true);
    printf("\nEND\n");
    stdio_flush();
}

static void cmdPins(void) {
    const bool wasArmed = armed;
    if (wasArmed) stopSampling();
    adc_set_round_robin(0);
    adc_fifo_setup(false, false, 0, false, false);
    printf("PINS gpio=%08lx trig(GPIO%d)=%d chain_out(GPIO%d)=%d adc:", (unsigned long)gpio_get_all(),
           TRIG_PIN, gpio_get(TRIG_PIN), CHAIN_OUT_PIN, gpio_get(CHAIN_OUT_PIN));
    for (int i = 0; i < 3; i++) {
        adc_select_input(i);
        const uint16_t v = adc_read();
        printf(" %d=%u (%.3f V at the pin)", i, v, v * 3.3f / 4096.0f);
    }
    printf("\n");
    if (wasArmed) startSampling();
}

int main(void) {
    stdio_init_all();
    gpio_init(LED_PIN);
    gpio_set_dir(LED_PIN, GPIO_OUT);
    gpio_init(CHAIN_OUT_PIN);   // the board ties it to GPIO1: never drive it
    gpio_set_dir(CHAIN_OUT_PIN, GPIO_IN);
    gpio_disable_pulls(CHAIN_OUT_PIN);
    gpio_init(TRIG_PIN);
    gpio_set_dir(TRIG_PIN, GPIO_IN);
    gpio_disable_pulls(TRIG_PIN);
    gpio_set_irq_enabled_with_callback(TRIG_PIN, GPIO_IRQ_EDGE_RISE, true, trigIrq);

    adc_init();
    adc_gpio_init(26);
    adc_gpio_init(27);
    adc_gpio_init(28);

    dataCh = dma_claim_unused_channel(true);
    ctrlCh = dma_claim_unused_channel(true);
    dma_channel_set_irq0_enabled(dataCh, true);
    irq_set_exclusive_handler(DMA_IRQ_0, dmaIrq);
    irq_set_enabled(DMA_IRQ_0, true);

    char line[64];
    int len = 0;
    for (;;) {
        if (armed && triggered && written() - trigTotal >= postSamples) {
            stopSampling();
            sendCapture();
        }
        const int ch = getchar_timeout_us(1000);
        if (ch == PICO_ERROR_TIMEOUT) continue;
        if (ch != '\n' && ch != '\r') {
            if (len < (int)sizeof(line) - 1) line[len++] = (char)ch;
            continue;
        }
        line[len] = 0;
        len = 0;
        if (strncmp(line, "arm", 3) == 0) {
            const long p = strtol(line + 3, NULL, 0);
            postSamples = p > 0 && p < (long)RING_N ? (uint32_t)p : RING_N / 5;
            startSampling();
            printf("ARMED ring=%u post=%lu nch=%d rate=%u\n", RING_N, (unsigned long)postSamples, nch, ADC_RATE);
        } else if (strcmp(line, "trig") == 0) {
            trigIrq(TRIG_PIN, 0);
            printf("TRIG %s\n", armed ? "taken" : "ignored (not armed)");
        } else if (strncmp(line, "chans", 5) == 0) {
            const long n = strtol(line + 5, NULL, 0);
            if (n >= 1 && n <= 3) nch = (int)n;
            printf("CHANS %d\n", nch);
        } else if (strcmp(line, "pins") == 0) {
            cmdPins();
        } else if (strcmp(line, "abort") == 0) {
            stopSampling();
            printf("ABORTED\n");
        } else if (line[0]) {
            printf("ERR unknown command: %s\n", line);
        }
    }
}
