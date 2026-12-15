#pragma once
// The Sidecar's telnet server (sidecarTelnet.cpp, hardware only): an
// RFC 2217 server. Its client sees the Atari's console (the Console
// stream's text from main, main/consoleScreen.h: the newest 2 KB at
// connect, then as it comes); its keys go to main on the same stream
// (dropped when read only).

#include <cstddef>
#include <cstdint>

class SidecarStream;

// Start the server on port (once WiFi is up). The client's keys go into
// stream.
void sidecarTelnetStart(SidecarStream &stream, uint16_t port, bool readOnly);
// The Console stream's text, from the service loop: to the client, and
// kept for the next one.
void sidecarTelnetOutput(const uint8_t *data, size_t len);
bool sidecarTelnetRunning();
void sidecarTelnetReport();
