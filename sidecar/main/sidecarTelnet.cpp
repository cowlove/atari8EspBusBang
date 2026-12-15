// The Sidecar's telnet server: see sidecarTelnet.h. Moved here from main's
// telnet.cpp; main makes the screen's text (main/consoleScreen.cpp) and
// sends it on the Console stream, always open; the service loop reads it
// (sidecarApp.cpp's consolePoll()) and hands it here.
//
// Threads: the RFC 2217 server's task runs the callbacks (the client's
// keys into the stream: its producer); the service task calls
// sidecarTelnetOutput(). The backlog (what a new client sees first) is
// shared between them under a mutex.

#include "sidecarTelnet.h"

#include "a8log.h"
#include <cstring>
#include <mutex>
#include <stdio.h>
#include <string>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "rfc2217_server.h"
#include "sidecar.h"

namespace {

rfc2217_server_t server;
SidecarStream *stream = nullptr;
bool readonly = false;
volatile bool clientConnected = false;
bool discardNextInputByte = false;   // the first byte after a connect isn't the client's typing (as main had it)
uint32_t connects = 0, bytesIn = 0, bytesOut = 0;

// The newest console text, for a client that connects: the screen's recent
// lines without asking main to redraw (a redraw would show in the log too).
constexpr size_t kBacklogBytes = 2048;
char backlog[kBacklogBytes];
size_t backlogHead = 0;   // free-running
std::mutex backlogMutex;

// The client's typed line, logged as TELNET: <line> at its end.
constexpr size_t kInputLineMax = 96;
char inputLine[kInputLineMax + 1];
size_t inputLineLength = 0;
bool inputSawCarriageReturn = false;

void logInputBytes(const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        const uint8_t ch = data[i];
        if (ch == '\n' && inputSawCarriageReturn) {
            inputSawCarriageReturn = false;
            continue;
        }
        inputSawCarriageReturn = false;
        if (ch == '\r' || ch == '\n' || ch == 0x9b) {
            inputLine[inputLineLength] = '\0';
            LOG("TELNET: %s\n", inputLine);
            inputLineLength = 0;
            inputSawCarriageReturn = ch == '\r';
        } else if (ch == '\b' || ch == 0x7f) {
            if (inputLineLength > 0)
                --inputLineLength;
        } else if (ch >= 0x20 && ch <= 0x7e) {
            if (inputLineLength == kInputLineMax)
                inputLineLength = 0;
            inputLine[inputLineLength++] = static_cast<char>(ch);
        }
    }
}

// The stream's text as a terminal wants it: '\f' (a full redraw follows)
// as a new line.
void sendToClient(const char *data, size_t len)
{
    size_t start = 0;
    for (size_t i = 0; i < len; ++i) {
        if (data[i] != '\f')
            continue;
        if (i > start)
            rfc2217_server_send_data(server, reinterpret_cast<const uint8_t *>(data) + start, i - start);
        rfc2217_server_send_data(server, reinterpret_cast<const uint8_t *>("\r\n"), 2);
        start = i + 1;
    }
    if (start < len)
        rfc2217_server_send_data(server, reinterpret_cast<const uint8_t *>(data) + start, len - start);
}

void onConnected(void *)
{
    if (clientConnected)
        return;
    discardNextInputByte = true;
    ++connects;
    inputLineLength = 0;
    LOG("Sidecar telnet: client connected\n");
    const char *hello = readonly ? "\r\nCONNECTED! READ ONLY\r\n" : "\r\nCONNECTED! READ/WRITE\r\n";
    std::lock_guard<std::mutex> lock(backlogMutex);
    rfc2217_server_send_data(server, reinterpret_cast<const uint8_t *>(hello), strlen(hello));
    // The backlog from its first whole line on.
    const size_t have = backlogHead < kBacklogBytes ? backlogHead : kBacklogBytes;
    std::string text;
    text.reserve(have);
    for (size_t i = backlogHead - have; i != backlogHead; ++i)
        text += backlog[i % kBacklogBytes];
    const size_t first = have == backlogHead ? 0 : text.find('\n');
    if (first != std::string::npos) {
        const size_t from = have == backlogHead ? 0 : first + 1;
        sendToClient(text.data() + from, text.size() - from);
    }
    clientConnected = true;
}

void onDisconnected(void *)
{
    clientConnected = false;
    LOG("Sidecar telnet: client disconnected\n");
}

void onData(void *, const uint8_t *data, size_t len)
{
    if (!clientConnected)
        onConnected(nullptr);   // on_connected isn't always called: spoof it here (as main did)
    if (discardNextInputByte && len > 0) {
        discardNextInputByte = false;
        ++data;
        --len;
    }
    bytesIn += len;
    logInputBytes(data, len);
    if (readonly)
        return;
    while (len > 0) {
        const uint32_t n = stream->write(data, len);   // full: wait for the service loop to send some
        data += n;
        len -= n;
        if (len > 0)
            vTaskDelay(pdMS_TO_TICKS(5));
    }
}

}  // namespace

void sidecarTelnetOutput(const uint8_t *data, size_t len)
{
    if (!stream)
        return;
    std::lock_guard<std::mutex> lock(backlogMutex);
    for (size_t i = 0; i < len; ++i)
        backlog[backlogHead++ % kBacklogBytes] = static_cast<char>(data[i]);
    if (clientConnected) {
        bytesOut += len;
        sendToClient(reinterpret_cast<const char *>(data), len);
    }
}

void sidecarTelnetStart(SidecarStream &s, uint16_t port, bool readOnly)
{
    if (stream)
        return;
    readonly = readOnly;
    rfc2217_server_config_t config = {
        .ctx = nullptr,
        .on_client_connected = onConnected,
        .on_client_disconnected = onDisconnected,
        .on_baudrate = nullptr,
        .on_control = nullptr,
        .on_purge = nullptr,
        .on_data_received = onData,
        .port = port,
        .task_stack_size = 4096,
        .task_priority = 5,
        .task_core_id = 0,
    };
    if (rfc2217_server_create(&config, &server) != ESP_OK || rfc2217_server_start(server) != ESP_OK) {
        LOG("Sidecar telnet: server failed to start\n");
        return;
    }
    stream = &s;
    LOG("Sidecar telnet: server on port %u%s\n", (unsigned)port, readonly ? " (read only)" : "");
}

bool sidecarTelnetRunning()
{
    return stream != nullptr;
}

void sidecarTelnetReport()
{
    printf("Sidecar telnet: %s, client %s, connects %u, bytes in %u out %u\n",
           stream ? "running" : "not started", clientConnected ? "connected" : "none", (unsigned)connects,
           (unsigned)bytesIn, (unsigned)bytesOut);
}
