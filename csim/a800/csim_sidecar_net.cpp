// csim: the Sidecar's network (sidecar/main/sidecarNet.h). No WiFi; the
// web server is real, on a host port (csim_httpd.cpp, config.httpServerPort:
// 8080 in csim, CSIM_HTTP_PORT=<n> to change it, 0 for none), serving the
// Sidecar's pages (sidecar/main/sidecarWeb.cpp). No telnet server: the
// Console stream's text shows as the Sidecar's ATARI: lines (LOG_SCREEN),
// and "telnet send <line>" types at main.

#include "sidecarNet.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <sys/stat.h>

#include "sidecar.h"
#include "sidecarWeb.h"

namespace {
bool webUp = false;
uint16_t webPort = 0;
}  // namespace

void sidecarNetConfigure(const SidecarNetSettings &settings, SidecarStream &)
{
    if (webUp || settings.httpPort == 0) {
        return;
    }
    // The file manager's storage (sidecarWeb.cpp): CSIM_WEB_ROOT, ./webfs by
    // default, with the board's two areas in it.
    const char *root = getenv("CSIM_WEB_ROOT");
    const std::string base = root ? root : "./webfs";
    mkdir(base.c_str(), 0755);
    mkdir((base + "/sd").c_str(), 0755);
    mkdir((base + "/spiffs").c_str(), 0755);
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = settings.httpPort;
    httpd_handle_t server = nullptr;
    if (httpd_start(&server, &config) != ESP_OK) {
        printf("Sidecar net: csim web server not started (port %u)\n", (unsigned)settings.httpPort);
        return;
    }
    sidecarWebRegister(server);
    webUp = true;
    webPort = settings.httpPort;
    printf("Sidecar net: csim web server on http://localhost:%u/\n", (unsigned)webPort);
}

void sidecarNetUp()
{
    printf("Sidecar net: no network in csim\n");
}

void sidecarNetPoll()
{
    csimHttpdPoll();
}

void sidecarNetConsoleOutput(const uint8_t *, size_t) {}

bool sidecarNetConnected()
{
    return webUp;
}

void sidecarNetReport()
{
    if (webUp)
        printf("Sidecar net: csim web server on port %u, %u requests\n", (unsigned)webPort,
               (unsigned)sidecarWebRequests());
    else
        printf("Sidecar net: none in csim (web server off)\n");
}
