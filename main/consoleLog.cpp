// The standalone screen log (consoleScreen.h): the console stream's text,
// kept in main's ring since the last cold call, as ATARI: lines. Cold
// (flash): from the cold PBI handler. With the Sidecar the stream goes to
// it instead, and it prints the same lines.

#ifdef CSIM
#include "csim.h"
#else
#include "esp_timer.h"
#endif

#include <cstdint>

#include "a8log.h"
#include "atari_console_log.h"
#include "consoleScreen.h"

namespace {
void printLine(const char *line, void *)
{
    LOG("%s\n", line);
}
}  // namespace

void consoleScreenCold()
{
    static AtariConsoleLog log(printLine, nullptr);   // cold only: its guard is fine here
    const uint32_t nowMs = static_cast<uint32_t>(esp_timer_get_time() / 1000);
    uint8_t buf[128];
    while (const uint32_t n = consoleScreenLocalRead(buf, sizeof(buf)))
        log.feed(buf, n, nowMs);
    log.poll(nowMs);
}
