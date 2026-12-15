#ifdef CSIM
#include "csim.h"
#else
#include "sdkconfig.h"
#endif

#include "sysConfig.h"

#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
DRAM_ATTR SysConfig config;

// HotStr's bytes: internal RAM (heap_caps_malloc, not malloc: main's
// malloc prefers PSRAM). The empty string too: a literal would be in flash.
DRAM_ATTR const char hotStrEmpty[1] = "";
void HotStr::set(const char *s) {
    char *p = nullptr;
    if (s && *s) {
        size_t n = strlen(s) + 1;
        p = (char *)heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (p) memcpy(p, s, n);
    }
    free(p_);
    p_ = p;
}
HotStr::~HotStr() { free(p_); }

SysConfig::SysConfig() {
#ifdef RUN_SEC
    runSec = RUN_SEC;
#endif
}

void SysConfig::load()  {
    // The defaults (BootConfig's members: the minimal configuration), then
    // the build's overrides. The configuration a boot runs comes from a
    // file (spiffs/config/*.cfg, the only source since 2026-11-29), the one
    // config/current names: main takes it from the Sidecar, or standalone
    // from its own files (main.cpp chooseBootConfig()).
    static_cast<BootConfig &>(*this) = BootConfig();
    applyBuildOverrides();
    loaded = true;
}

// What the build and the run say, over any configuration: applied again
// after each one a boot takes on (a file, the Sidecar's choice).
void SysConfig::applyBuildOverrides() {
#ifdef RUN_SEC
    runSec = RUN_SEC;   // boot.sh -t
#endif
#ifdef CSIM
    // CSIM_RUN_SEC=<n>: this run's length, over the build's RUN_SEC (so
    // many runs can share one binary).
    if (const char *sec = getenv("CSIM_RUN_SEC"))
        runSec = atoi(sec);
    // csim's Sidecar serves its web pages on a host port
    // (csim/a800/csim_httpd.cpp): unprivileged 8080, or CSIM_HTTP_PORT=<n>
    // (0: no web server, e.g. for parallel runs).
    httpServerPort = 8080;
    if (const char *port = getenv("CSIM_HTTP_PORT"))
        httpServerPort = atoi(port);
#endif
#if defined(SCREEN_TEXT_LOG) && SCREEN_TEXT_LOG
    // -DSCREEN_TEXT_LOG=1: the screen's text as it changes (ATARI: lines),
    // whatever the configuration says (DEFAULT.cfg has them on).
    logScreen = true;
#endif
#if defined(SCREEN_DUMP_LOG) && SCREEN_DUMP_LOG
    // Off by default (log size): -DSCREEN_DUMP_LOG=1: the periodic screen dump (SCREENY, every 90 s
    // unless a configuration says otherwise); also the exit report's
    // graphics screenshot (main.cpp).
    if (serialScreenDumpSec <= 0)
        serialScreenDumpSec = 90;
#endif
#ifdef CART_IMAGE
    // -DCART_IMAGE=\"<spec>\": this build's cartridge, whatever the
    // configuration says (e.g. \"sidecar!/sd/SDX451_atarimax128.car.gz\"; "" none).
    cartImage = CART_IMAGE;
#endif
}

