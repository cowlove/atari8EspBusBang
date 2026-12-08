#pragma once
// The ESP32-S3's on-die temperature sensor (driver/temperature_sensor.h),
// auto-ranging: the chip's sensor has five ranges, each accurate within its
// own span (-10..80 C to 1 C, the others to 2-3 C), none covering all of
// -40..125, so a reading near a range's edge moves to the neighbouring one
// and reads again. The die's own temperature, self-heating included (10-20 C
// above ambient while running): a relative reference (a link's timing margin
// against a hair dryer or freeze spray), not the room's.
//
// Cold code only: a peripheral driver (install, heap, its lock). Main reads
// it at boot and in reports, never with the bus hot. Shared by main and the
// Sidecar (header-only). Returns NAN where there's no sensor (csim) or the
// driver fails.
#include <math.h>
#include <stdio.h>

#ifdef CSIM
inline float dieTempC() { return NAN; }
#else
#include "driver/temperature_sensor.h"

// inline, not static: one sensor handle for the whole app (the driver
// allows one), shared by every file that includes this.
inline float dieTempC()
{
    // The S3's ranges (esp_hal_ana_conv/esp32s3/temperature_sensor_periph.c),
    // from cold to hot.
    static const int kRange[][2] = {{-40, 20}, {-30, 50}, {-10, 80}, {20, 100}, {50, 125}};
    static const int kRanges = sizeof(kRange) / sizeof(kRange[0]);
    static temperature_sensor_handle_t handle = nullptr;
    static int range = 2;   // -10..80: the most accurate
    for (int tries = 0; tries < kRanges; ++tries) {
        if (!handle) {
            temperature_sensor_config_t cfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(kRange[range][0], kRange[range][1]);
            if (temperature_sensor_install(&cfg, &handle) != ESP_OK) {
                handle = nullptr;
                return NAN;
            }
            if (temperature_sensor_enable(handle) != ESP_OK) {
                temperature_sensor_uninstall(handle);
                handle = nullptr;
                return NAN;
            }
        }
        float c = NAN;
        if (temperature_sensor_get_celsius(handle, &c) != ESP_OK)
            return NAN;
        // Within 5 C of an edge that has a neighbour beyond it: move over.
        int next = range;
        if (c < kRange[range][0] + 5 && range > 0)
            next = range - 1;
        else if (c > kRange[range][1] - 5 && range < kRanges - 1)
            next = range + 1;
        if (next == range)
            return c;
        temperature_sensor_disable(handle);
        temperature_sensor_uninstall(handle);
        handle = nullptr;
        range = next;
    }
    return NAN;
}
#endif

// "41.3" (or "?"), without float printf.
struct DieTempText {
    char c[28];
};
inline DieTempText dieTempText()
{
    DieTempText t;
    const float c = dieTempC();
    if (isnan(c)) {
        t.c[0] = '?';
        t.c[1] = 0;
        return t;
    }
    const int tenths = (int)lroundf(c * 10.0f);
    const int a = tenths < 0 ? -tenths : tenths;
    snprintf(t.c, sizeof(t.c), "%s%d.%d", tenths < 0 ? "-" : "", a / 10, a % 10);
    return t;
}
