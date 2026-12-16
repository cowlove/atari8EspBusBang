// Why the Sidecar last started, and its stored core dump (resetInfo.h).
#include "resetInfo.h"
#include "sidecarApp.h"   // sidecarConsolePrev()

#include <cstdio>
#include <cstring>

#include "esp_core_dump.h"
#include "esp_system.h"

namespace {

esp_reset_reason_t reason = ESP_RST_UNKNOWN;
bool crash = false;
// The stored core: its size (0: none), whether it checked out, and the
// panic's reason as the core records it.
size_t coreBytes = 0;
bool coreOk = false;
char panicReason[160] = "";
bool acked = false;

const char *reasonName(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON: return "POWERON";
    case ESP_RST_EXT: return "EXT";
    case ESP_RST_SW: return "SW";
    case ESP_RST_PANIC: return "PANIC";
    case ESP_RST_INT_WDT: return "INT_WDT";
    case ESP_RST_TASK_WDT: return "TASK_WDT";
    case ESP_RST_WDT: return "WDT";
    case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
    case ESP_RST_BROWNOUT: return "BROWNOUT";
    case ESP_RST_SDIO: return "SDIO";
    case ESP_RST_USB: return "USB";
    case ESP_RST_JTAG: return "JTAG";
    case ESP_RST_EFUSE: return "EFUSE";
    case ESP_RST_PWR_GLITCH: return "PWR_GLITCH";
    case ESP_RST_CPU_LOCKUP: return "CPU_LOCKUP";
    default: return "UNKNOWN";
    }
}

bool isCrash(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_PANIC:
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
    case ESP_RST_BROWNOUT:
    case ESP_RST_PWR_GLITCH:
    case ESP_RST_CPU_LOCKUP:
        return true;
    default:
        return false;
    }
}

// The resets whose panic handler writes a core: any other start's core is
// an older one (an RTC watchdog's or a brownout's writes none).
bool writesCore(esp_reset_reason_t r)
{
    return r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT;
}

void readCore()
{
    size_t addr = 0, size = 0;
    coreBytes = 0;
    coreOk = false;
    panicReason[0] = 0;
    if (esp_core_dump_image_get(&addr, &size) != ESP_OK || size == 0) return;
    coreBytes = size;
    coreOk = esp_core_dump_image_check() == ESP_OK;
    if (coreOk && esp_core_dump_get_panic_reason(panicReason, sizeof(panicReason)) != ESP_OK) panicReason[0] = 0;
    // One line: no newlines or quotes from the core.
    for (char *p = panicReason; *p; ++p) {
        if (*p == '\n' || *p == '\r' || *p == '"') *p = ' ';
    }
}

}  // namespace

void resetInfoBegin()
{
    reason = esp_reset_reason();
    crash = isCrash(reason);
    readCore();
}

std::string resetInfoLine()
{
    char core[48];
    if (!coreBytes) snprintf(core, sizeof(core), "none");
    else snprintf(core, sizeof(core), "%u%s%s", (unsigned)coreBytes, coreOk ? "" : ",bad", writesCore(reason) ? "" : ",stale");
    const char *prev = nullptr;
    const size_t prevLen = sidecarConsolePrev(&prev);
    const bool fresh = panicReason[0] && writesCore(reason);
    char line[320];
    snprintf(line, sizeof(line), "SIDECAR_RESET reason=%s crash=%d core=%s prevlog=%u acked=%d%s%s%s", reasonName(reason),
             crash ? 1 : 0, core, (unsigned)prevLen, acked ? 1 : 0, fresh ? " panic=\"" : "", fresh ? panicReason : "",
             fresh ? "\"" : "");
    return line;
}

bool resetInfoAck(bool erase)
{
    acked = true;
    if (!erase || !coreBytes) return true;
    const bool ok = esp_core_dump_image_erase() == ESP_OK;
    readCore();
    return ok;
}
