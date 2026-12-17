// The Sidecar app: see sidecarApp.h.

#include "sidecarApp.h"
#include <stdarg.h>
#include "activityLed.h"
#include "sidecarNet.h"   // csim: csim/a800/csim_sidecar_net.cpp
#include "../../main/sysConfig.h"   // the boot profile, shared with main (config.load(): main.cpp)
#include "../../main/dieTemp.h"   // the module's die temperature (the link stats line)

#include "sidecar.h"
#include "diskStitchProc.h"   // ProcFsFile (components/disk_image)
#include "sio.h"   // Sio, DiskImage (components/disk_image)
#include "gzipImage.h"    // hasGzipSuffix(), gzipImageInflate()
#include "gzipStream.h"   // the staged app.bin.gz's token

#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_spiffs.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "driver/sdmmc_host.h"   // csim: nop stubs (csim/a800/include): no card
#include "driver/gpio.h"
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "mainReset.h"    // csim: csim/a800/csim_atari_reset.cpp
#include "atariReset.h"   // csim: csim/a800/csim_atari_reset.cpp
#ifndef CSIM
#include "sidecarSampler.h"
#include "soc/gpio_reg.h"   // GPIO_IN_REG: SystemControl's ReadPins
#include "hal/usb_serial_jtag_ll.h"
#endif

#include <algorithm>
#include <deque>
#include <atomic>
#include <functional>
#include <mutex>
#include "atari_console_log.h"   // the ATARI: log (consolePoll())
#include "sidecar_sha256.h"   // console "hash"
#include "sidecarMainFiles.h"   // main's files: the console and the web pages
#include "sidecar_file_server.h"   // our files, for main
void dropStaleStagedApp(uint32_t token);   // "update": an older app at kFirmwarePath removed (below)
void mainSafeReboot(const char *why);   // the console's "reboot" (below)
SidecarResult setMainFlagsRetry(uint32_t flags, uint32_t *pending, bool *taken = nullptr);   // below
#ifndef CSIM
#include "mainFlasher.h"   // the console's "flash": serial-flashing main
void updateStart(const char *arg);   // the console's "update" (below)

namespace {
constexpr const char *kMainPartitionTable = "/spiffs/main/partition-table.bin";
// Main's firmware as sidecar/flash_spiffs.sh stages it.
const mainFlasher::Image kMainFirmware[] = {
    {"/spiffs/main/bootloader.bin", 0x0},
    {kMainPartitionTable, 0x8000},
    {"/spiffs/main/ota_data_initial.bin", 0xe000},
    {"/spiffs/main/app.bin.gz", 0x10000},   // inflated as it is sent
};
}  // namespace
#endif
#ifndef CSIM
#include "freertos/semphr.h"   // sidecarRunInServiceLoop()
#include "esp_task_wdt.h"     // the service loop's watchdog
#include "esp_system.h"        // esp_system_abort(): the watchdog hook
#endif

// The service loop's watchdog (sidecarApp.h). Before it (2026-12-15) a
// hung service loop on .6 went unnoticed for 5.5 hours: no link service,
// no batch, no link watchdog, no console. Long jobs inside one pass stay
// well under the timeout (a whole core fetch ~20 s, the Sidecar's own OTA
// write, SPIFFS garbage collection); the console's flash and sdformat
// commands, which can take minutes, run with it off (WatchdogOff).
namespace {
#ifndef CSIM
constexpr uint32_t kServiceWatchdogMs = 120000;
bool serviceWatchdogOn = false;
int64_t serviceWatchdogFedUs = 0;
#endif
void serviceWatchdogFeed()
{
#ifndef CSIM
    if (!serviceWatchdogOn) return;
    const int64_t now = esp_timer_get_time();
    if (now - serviceWatchdogFedUs < 1000000) return;
    serviceWatchdogFedUs = now;
    esp_task_wdt_reset();
#endif
}
// The watchdog off for one long console command, back on after it.
struct WatchdogOff {
#ifndef CSIM
    bool was = serviceWatchdogOn;
    WatchdogOff()
    {
        if (was) {
            esp_task_wdt_delete(nullptr);
            serviceWatchdogOn = false;
        }
    }
    ~WatchdogOff()
    {
        if (was && esp_task_wdt_add(nullptr) == ESP_OK) {
            serviceWatchdogOn = true;
            serviceWatchdogFedUs = esp_timer_get_time();
        }
    }
#endif
};
}  // namespace

#ifndef CSIM
// IDF's watchdog ISR, with only the other core's task late, sends that
// core an abort interrupt and spins until it takes it: a service loop
// hung with core 1's interrupts masked never does, and core 0 hung too
// (WDT_TEST.cfg, .9, 2026-12-15). This hook runs first, on core 0: abort
// from here; the panic handler stalls core 1 without its interrupts, and
// the core dump has both cores. (It watches only the service task.)
extern "C" IRAM_ATTR void esp_task_wdt_isr_user_handler(void)
{
    esp_system_abort("Sidecar service loop watchdog: no pass in 120 s");
}
#endif

void sidecarWatchdogBegin(TaskHandle_t serviceTask)
{
#ifndef CSIM
    // Started here, on core 0 (app_main()): the watchdog's interrupt goes
    // to the core that starts it, and a hang on core 1 with interrupts
    // masked there (a spinlock) would mask its own watchdog too.
    const esp_task_wdt_config_t cfg = {
        .timeout_ms = kServiceWatchdogMs,
        .idle_core_mask = 0,   // the idle tasks unwatched: the service loop never yields
        .trigger_panic = true,
    };
    esp_err_t err = esp_task_wdt_init(&cfg);
    if (err == ESP_OK) err = esp_task_wdt_add(serviceTask);
    serviceWatchdogOn = err == ESP_OK;
    serviceWatchdogFedUs = esp_timer_get_time();
    printf("Sidecar: service loop watchdog %s (%u s without a pass: a panic and a core)\n",
           serviceWatchdogOn ? "on" : esp_err_to_name(err), (unsigned)(kServiceWatchdogMs / 1000));
#endif
}
#ifndef CSIM
#include "psa/crypto.h"   // SHA-256 of a fetched core dump
#ifndef CSIM
#include "miniz.h"        // the ROM's deflate (tdefl), for the stored core
#include "esp_heap_caps.h"
#ifndef CSIM
#include "esp_ota_ops.h"     // "update": this app's own OTA
#include "esp_app_desc.h"
#include "esp_attr.h"
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#endif
#include <dirent.h>
#include <string>
#include <vector>
#endif
#include <errno.h>
#include <stdlib.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>   // strcasecmp (quick pick)
#include <memory>
#include <ctype.h>

#ifdef CSIM
// csim runs this app inside the host's process, so the Sidecar's HALT file
// can end the run the way the host's does (main.cpp).
extern std::string exitReason;
extern int exitFlag;
#endif

namespace {

[[maybe_unused]] const char *TAG = "sidecar";   // ESP_LOGI compiles away under CSIM

// Commands handled, by type (cumulative).
struct Counts {
    uint32_t nop, sio, cio, mount;
};
Counts counts = {};

// SIO commands by direction, for the activity LED.
bool dcbIsRead(uint8_t c) { return c == 0x52 || c == 0xd2; }
bool dcbIsWrite(uint8_t c) { return c == 0x50 || c == 0xd0 || c == 0x57 || c == 0xd7; }

// The Sidecar's drives. It carries the host's spiffs.bin (same partition
// layout), so the same diskSpecs name the same images.
Sio sio;

// The Sidecar's own "proc:" disk files, distinct from the host's
// (main/procFsNodes.h).
const vector<ProcFsFile> procFsNodes = {
    {   .name = "LOG",
        .read = [](string &buf) {},
        .write = [](const string &s) { printf("LOG: '%s'\n", s.c_str()); },
    },
#ifdef CSIM
    {   .name = "HALT",
        .write = [](const string &s) {
            printf("LOG: HALT written '%s'\n", s.c_str());
            exitReason = "-8 Sidecar ProcFS HALT file written :" + s;   // main's flag (procFsNodes.h)
            exitFlag = -8;
        },
    },
#endif
};

// Main's last boot report (BootStatus), from the handler; acted on in
// sidecarAppPoll().
SidecarBootStatusBody bootStatus;
bool bootStatusPending = false;
uint8_t bootReplyFlags = 0;   // the diagnostic flags the reply carried
bool mainBootSeen = false;    // a boot report since this app started (handleBootReport())
bool bootCoreNew = false;     // the report showed a core dump not yet fetched
// Flags staged on the console (diag ...) for main's next boot report, one shot.
uint8_t nextBootFlags = 0;

// Main's link watchdog: a running main sends a command at least every ~2 s
// (its status line, and the ConsoleIn poll that goes with it), so total
// silence for 30 s beyond main's own timeouts (the boot profile's
// ioTimeoutSec and wdTimeoutSec) means it hung or lost the
// link, which boot.sh -sc can't see: the Sidecar's own console output keeps
// cat_until's idle timeout from ever firing. Armed by a normal (not
// diagnostic) boot report, disarmed by main's DONE; any command main sends
// resets it. On expiry: MAIN_LINK_SILENT, then main is reset into
// diagnostic mode, so its next boot report tells whether it left a core
// dump (then fetched, as for any crash) or not ("DONE <sec> -12 Sidecar:
// main silent ..."); no boot report either: -13, saying so.
// SystemControl's flags (SidecarSystemFlag), as main last set them; a boot
// report clears them. BootComplete releases the Atari's RESET (atariReset.h).
uint32_t systemFlags = 0;
bool bootCompletePending = false;   // set by the handler, acted on in sidecarAppPoll()
std::string bootBatchPending;   // BOOT_BATCH, the configuration at this app's start: run at main's first BOOT COMPLETE
bool rebootReadyPending = false;    // main's RebootReady: the reset, in rebootPoll()
bool warmRestartPending = false;    // main's WarmRestart: no reset (rebootPoll())
bool restartingSelfPending = false; // main's RestartingSelf: a timeline across its restart (rebootPoll())
int64_t restartTimelineUntilUs = 0; // that timeline's end: main's boot report marks it till then
// BOOT_EXPECTED_COMPLETE: 5 s after a boot report that leads to a normal
// boot (reply flags 0: no diagnostic mode, no core fetch, no OTA), if main's
// BOOT COMPLETE hasn't come by then, a line saying main should be up. The
// power-on waiter (tools/power_on_when_up.sh) takes it like BOOT COMPLETE:
// a main whose console output is lost still gets its Atari powered on (held
// in reset until main's BOOT COMPLETE), while an OTA or a core fetch never
// does. 0: none pending.
int64_t bootExpectedAtUs = 0;
constexpr int64_t kBootExpectedUs = 5000000;

// The Sidecar's end-of-run lines, in main's DONE format (main.cpp's exit
// report): "DONE <sec> <flag> <reason>", flag < 0 a failure, which the
// pool's monitoring scripts parse from the capture. <sec>: since the boot
// report of the run that ended (a normal boot's; until there is one, since
// the Sidecar started), close to main's own run time. The flags, after
// main's -1..-10:
enum SidecarDoneFlag : int {
    kDoneMainCrashed = -11,      // main's core dump fetched (or the fetch failed)
    kDoneMainSilent = -12,       // main silent on the link; reset, no core dump
    kDoneMainSilentNoBoot = -13, // main silent; reset, no boot report in 20 s
    kDoneMainSilentNoReset = -14,// main silent (csim: no reset)
    kDoneEraseCoreFailed = -15,  // ERASE_CORE couldn't erase main's core
};
int64_t mainRunStartUs = 0;   // the last normal boot report
// The run main is in, across main's reboots (2026-12-16): from its first
// normal boot report until its DONE, the Sidecar's own, a "reset" or an
// "update". A normal boot inside it (a reboot that reset main: one
// without RebootReady, or any without WARM_RESTART) gets the run's seconds
// so far as RUN_SEC_BEFORE in its configuration, so RUN_SEC counts the
// whole run (before, main's clock restarted, and a -sc run with one such
// reboot ran past the capture's limit: .6's -20s, 2026-12-15/16).
int64_t runStartUs = 0;   // 0: no run in progress
unsigned runReboots = 0, runRebootsPlain = 0;   // this run's safe reboots; of them, reset without RebootReady
bool runSummaryPending = false;   // main's DONE came: runEnd() in the service loop
static void runEnd(const char *why)
{
    if (runStartUs != 0 || runReboots != 0)
        printf("Sidecar: the run's end (%s): %u reboots, %u of them reset without RebootReady\n", why,
               runReboots, runRebootsPlain);
    runStartUs = 0;
    runReboots = runRebootsPlain = 0;
}

// The disks as the Atari left them, at a failed run (2026-12-14). A .atr or
// .atr.gz is held in PSRAM (Sio): the Atari's writes are there and nowhere
// else, until the next Mount replaces it. At main's failure DONE (its flag
// < 0: main then panics for its core) the service loop copies each mounted
// ATR image into PSRAM ("DISK_SNAPSHOT taken"); a failure without one (a
// crash, silence) takes it at the Sidecar's own failure DONE. Written out at
// that DONE, just before it, as crash/D<n>.atr in the spiffs (csim: under
// CSIM_WEB_ROOT), one "DISK_SNAPSHOT D<n> <path> <bytes>" line each, replacing
// the last failure's: boot.sh -sc's crash_bundle.sh dumps the spiffs and
// pulls them out. Not written any earlier: main waits only 1 s for the boot
// report's reply, so a Sidecar busy writing while main reboots would send it
// into a normal boot (mounts: the images gone, no core fetch). By the
// Sidecar's DONE main sits in diagnostic mode (a core, or the silence
// reset), which mounts nothing. -DEXIT_COREDUMP=0 failures have no Sidecar
// DONE: the copy is dropped at the next normal boot report.
struct DiskSnapshot {
    uint8_t *data = nullptr;   // the .atr file: header and sectors
    size_t size = 0;
};
DiskSnapshot diskSnapshots[Sio::kDrives];
bool diskSnapshotHeld = false;
bool diskSnapshotPending = false;   // main's failure DONE (handleSerialOut): taken in sidecarAppPoll()
char diskSnapshotWhy[64] = "";

std::string crashDiskDir()
{
#ifdef CSIM
    const char *root = getenv("CSIM_WEB_ROOT");   // as sidecarConfigDir()
    return std::string(root ? root : "./webfs") + "/spiffs/crash";
#else
    return "/spiffs/crash";
#endif
}

void diskSnapshotFree()
{
    for (DiskSnapshot &s : diskSnapshots) {
        heap_caps_free(s.data);
        s = DiskSnapshot();
    }
    diskSnapshotHeld = false;
}

void diskSnapshotTake(const char *why)
{
    if (diskSnapshotHeld) return;
    diskSnapshotHeld = true;
    snprintf(diskSnapshotWhy, sizeof(diskSnapshotWhy), "%s", why);
    std::string taken;
    // A line before each step, flushed (2026-12-15): at .6's failure with
    // a gzipped ATR mounted (Castle Wolfenstein) the console went silent
    // around main's failure exit (not one line of its report), for hours;
    // if this copy is ever where the loop stops, these lines show it.
    printf("DISK_SNAPSHOT taking (%s)\n", why);
    fflush(stdout);
    const int64_t t0 = esp_timer_get_time();
    for (int d = 0; d < Sio::kDrives; ++d) {
        DiskImage *disk = sio.disk(d);
        if (disk == nullptr || !disk->isAtrImage() || !disk->valid()) continue;
        const size_t imageBytes = disk->imageSize();
        printf("DISK_SNAPSHOT D%d: %d sectors of %d bytes, %u bytes: copying\n", d + 1, disk->sectorCount(),
               disk->sectorSize(), (unsigned)imageBytes);
        fflush(stdout);
        DiskSnapshot &s = diskSnapshots[d];
        s.data = static_cast<uint8_t *>(heap_caps_calloc(1, 16 + imageBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (s.data == nullptr) {
            taken += " D" + std::to_string(d + 1) + " (out of memory)";
            continue;
        }
        // The ATR header: magic $0296, the size in 16-byte paragraphs
        // (bytes 2-3, high in 6), the sector size.
        const uint32_t pars = imageBytes / 16;
        const int sectorBytes = disk->sectorSize();
        s.data[0] = 0x96;
        s.data[1] = 0x02;
        s.data[2] = static_cast<uint8_t>(pars);
        s.data[3] = static_cast<uint8_t>(pars >> 8);
        s.data[4] = static_cast<uint8_t>(sectorBytes);
        s.data[5] = static_cast<uint8_t>(sectorBytes >> 8);
        s.data[6] = static_cast<uint8_t>(pars >> 16);
        size_t at = 16;
        for (int sector = 1; sector <= disk->sectorCount(); ++sector) {
            const size_t n = disk->specificSectorSize(sector);
            if (at + n > 16 + imageBytes) break;
            disk->read(s.data + at, sector);
            at += n;
        }
        s.size = at;
        taken += " D" + std::to_string(d + 1);
    }
    printf("DISK_SNAPSHOT taken (%s):%s, %d ms\n", why, taken.empty() ? " no ATR images mounted" : taken.c_str(),
           static_cast<int>((esp_timer_get_time() - t0) / 1000));
}

void diskSnapshotWrite()
{
    if (!diskSnapshotHeld) return;
    const std::string dir = crashDiskDir();
    mkdir(dir.c_str(), 0755);   // (spiffs has no directories: harmless)
    for (int d = 0; d < Sio::kDrives; ++d) {
        const DiskSnapshot &s = diskSnapshots[d];
        if (s.data == nullptr) continue;
        const std::string path = dir + "/D" + std::to_string(d + 1) + ".atr";
        const int64_t t0 = esp_timer_get_time();
        FILE *f = fopen(path.c_str(), "wb");
        bool ok = f != nullptr && fwrite(s.data, 1, s.size, f) == s.size;
        if (f != nullptr && fclose(f) != 0) ok = false;
        if (ok) {
            printf("DISK_SNAPSHOT D%d %s %u bytes, %d ms (%s)\n", d + 1, path.c_str(), (unsigned)s.size,
                   static_cast<int>((esp_timer_get_time() - t0) / 1000), diskSnapshotWhy);
        } else {
            printf("DISK_SNAPSHOT D%d: writing %s failed (errno %d)\n", d + 1, path.c_str(), errno);
            ::remove(path.c_str());
        }
    }
    diskSnapshotFree();
}

#ifdef CSIM
extern "C" void csim_core_on_fail(int flag, const char *why);
#endif
__attribute__((format(printf, 2, 3))) void printDone(int flag, const char *format, ...)
{
    char reason[200];
    va_list args;
    va_start(args, format);
    vsnprintf(reason, sizeof(reason), format, args);
    va_end(args);
    if (flag < 0) {   // a failure: the disks, before the DONE the runner waits for
        char why[48];
        snprintf(why, sizeof(why), "the Sidecar's DONE %d", flag);
        diskSnapshotTake(why);   // nothing if main's DONE took it
        diskSnapshotWrite();
    }
    printf("DONE %-10.2f %d Sidecar: %s\n", (esp_timer_get_time() - (runStartUs ? runStartUs : mainRunStartUs)) / 1e6,
           flag, reason);
    runEnd("the Sidecar's DONE");
    fflush(stdout);
#ifdef CSIM
    csim_core_on_fail(flag, reason);   // CSIM_CORE_ON_FAIL (csim_atari800.cpp)
#endif
}

bool mainWatchArmed = false;
int64_t lastMainCommandUs = 0;
bool silenceResetPending = false;   // main was reset for the silence; its boot report decides
int64_t silenceResetDeadline = 0;
int silenceSec = 0;
uint32_t storedCoreToken(bool remove);

// -DERASE_CORE=1 (boot.sh -sc --erase-core, for bringing up a board): main's
// core dumps are erased, never fetched. At startup the Sidecar deletes the
// ones stored here; a core in main's boot report (any, fetched before or not)
// puts main in diagnostic mode as usual, then EraseCore and a reset, so main
// boots clean and the run goes on (a staged update included). For a main
// that dumps while it can't talk to this Sidecar yet (a firmware mismatch,
// timing out), and for a core that can't be fetched (it would be asked for
// again every boot).
#if defined(ERASE_CORE) && ERASE_CORE
constexpr bool kEraseCore = true;
#else
constexpr bool kEraseCore = false;
#endif

// Main's app against the one staged in /spiffs/main/app.bin.gz, decided in the
// BootStatus reply. Staging a new app.bin.gz is the deliberate act that updates
// main; the Sidecar then installs it by OTA (FetchFirmware) on main's next
// boot report, never with the serial flasher (a manual step: new boards,
// with the Atari disconnected).
enum class MainUpdate : uint8_t {
    None,       // nothing staged (or not an app image)
    Current,    // main runs the staged app
    Updating,   // replied FetchFirmware: main installs it and restarts
    Failed,     // an OTA to this image was already asked for and main still runs another
    NoSlot,     // main has no ota_1: update it by hand
    Deferred,   // a new core dump first; the update on a later boot
};
MainUpdate mainUpdate = MainUpdate::None;
uint32_t stagedApp = 0;      // the staged app's token, as of the last boot report
// The staged token an OTA was last asked for (this Sidecar boot only:
// restaging the spiffs restarts the Sidecar, which allows a new try).
uint32_t otaAskedFor = 0;
// Main's OTA, watched: the last firmware chunk main asked for (ReadChunk);
// armed while main fetches (mainUpdate Updating). No chunk for
// kFirmwareStallUs: MAIN_UPDATE_STALLED, main reset (its next boot report
// then finds the OTA asked for and not taken: MAIN_UPDATE_FAILED).
int64_t firmwareChunkAtUs = 0;
bool firmwareWatch = false;
constexpr int64_t kFirmwareStallUs = 15000000;

// The console's "update [<dir>]" (the web's too): main by OTA, then this
// app. Images: main.bin.gz (main's app, as staged for the Firmware object)
// and sidecar.bin[.gz] (this app), in <dir>, else /sd/update, else
// /spiffs/update; either may be missing. Main's goes first: served as the
// Firmware object from where it is (firmwarePath, back to kFirmwarePath when
// this app restarts), main reset, the boot report's OTA as usual (an older
// app staged at kFirmwarePath is removed once main runs the new one); once main
// reports the new app, this app's own image goes into its spare OTA slot
// (main waiting in diagnostic mode meanwhile, off the bus) and this app
// restarts into it, then resets main. Ends with UPDATE_DONE (the Sidecar
// then restarts, if it updated itself) or UPDATE_FAILED <why>.
struct UpdateJob {
    enum class Phase { Idle, Main, Self } phase = Phase::Idle;
    std::string mainSrc, selfSrc;
    uint32_t mainToken = 0;
    int64_t deadlineUs = 0;
    bool selfNow = false;   // the self-install runs at the next poll
} updateJob;
constexpr int64_t kUpdateMainUs = 180000000;
#ifndef CSIM
RTC_NOINIT_ATTR uint32_t updateRestartMagic;   // survives esp_restart(): reset main once we're up
constexpr uint32_t kUpdateRestartMagic = 0x55504454;   // "UPDT"
bool selfPendingVerify = false;   // a new app on probation (rollback): marked valid once healthy
#endif

// The token main reports as appVersion for the staged app: the first 4
// bytes (little endian) of the ELF SHA-256 in its app description
// (esp_app_desc_t, the first thing in the image's first segment: offset
// 0x20, after the 24-byte image header and the 8-byte segment header;
// app_elf_sha256 at +0x90 in it). 0 if there's no app.bin.gz or it isn't an
// app image. Cheap: one 180-byte read.
uint32_t stagedAppToken(const char *path)
{
    constexpr long kDesc = 0x20, kSha = kDesc + 0x90;
    uint8_t b[kSha + 4];
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    bool ok;
#ifndef CSIM
    if (hasGzipSuffix(path)) {
        // app.bin.gz: inflate just its first bytes (the first few KB of the
        // file are plenty for 180 inflated ones), then stop. The input on
        // the heap: this runs in the service task (a 4 KB stack: a 4 KB
        // buffer here overflowed it, a "Cache error" panic in the ROM's
        // inflater).
        constexpr size_t kIn = 4096;
        uint8_t *in = static_cast<uint8_t *>(malloc(kIn));
        const size_t n = in ? fread(in, 1, kIn, f) : 0;
        size_t got = 0;
        GzipStream peek([&](const uint8_t *data, size_t length) {
            const size_t take = std::min(length, sizeof(b) - got);
            memcpy(b + got, data, take);
            got += take;
            return got < sizeof(b);   // enough: stop
        });
        if (in) peek.push(in, n);
        free(in);
        ok = got == sizeof(b);
    } else
#endif
    {
        ok = fread(b, 1, sizeof(b), f) == sizeof(b);
    }
    fclose(f);
    auto le32 = [&](long at) {
        return b[at] | (b[at + 1] << 8) | (b[at + 2] << 16) | ((uint32_t)b[at + 3] << 24);
    };
    if (!ok || b[0] != 0xe9 || le32(kDesc) != 0xabcd5432u) return 0;   // ESP image, app desc magic
    return le32(kSha);
}

// Main's console text (SerialOut), copied here by the handler and printed
// by sidecarAppPoll() after service() returns, so a slow console never
// holds up the response main waits for. A byte ring; full: the handler
// answers "dropped" and main counts it.
constexpr size_t kMainOutBytes = 8192;
uint8_t mainOut[kMainOutBytes];
size_t mainOutHead = 0, mainOutTail = 0;   // free-running; one task
uint32_t mainOutDropped = 0;

// Console input for main (the console's "main <line>"), handed over when
// main asks (ConsoleIn: main/pbi.cpp's handleSerialInput(), every status
// line, ~2 s). Same task as the console and service(): no locking.
constexpr size_t kMainInBytes = 512;
char mainIn[kMainInBytes];
size_t mainInLength = 0;

// Whole lines only, under stdout's lock (one block, even across the
// ring's wrap), so the Sidecar's own output never lands inside one of
// main's lines. A partial line waits for its newline, unless it has waited
// kMainOutPartialUs (a prompt) or fills half the ring.
constexpr int64_t kMainOutPartialUs = 250 * 1000;
int64_t mainOutPartialSince = 0;   // when the waiting partial line was first seen (0: none)

void printMainOut()
{
    if (mainOutTail == mainOutHead) {
        return;
    }
    size_t end = mainOutHead;   // print [tail, end)
    while (end != mainOutTail && mainOut[(end - 1) % kMainOutBytes] != '\n')
        --end;
    if (end == mainOutTail) {   // no newline yet
        const int64_t now = esp_timer_get_time();
        if (mainOutPartialSince == 0)
            mainOutPartialSince = now;
        if (mainOutHead - mainOutTail < kMainOutBytes / 2 && now - mainOutPartialSince < kMainOutPartialUs)
            return;
        end = mainOutHead;
    }
    mainOutPartialSince = 0;
    flockfile(stdout);
    while (mainOutTail != end) {
        const size_t at = mainOutTail % kMainOutBytes;
        size_t n = end - mainOutTail;
        if (n > kMainOutBytes - at) {
            n = kMainOutBytes - at;
        }
        fwrite(&mainOut[at], 1, n, stdout);
        mainOutTail += n;
    }
    fflush(stdout);
    funlockfile(stdout);
}

// The Atari's console from main (SidecarChannel::Console, main/
// consoleScreen.h; main opens it at its boot): the screen's new text,
// read by the service loop (consolePoll()) into the ATARI: log
// (LOG_SCREEN) and the telnet client; the client's keys (sidecarTelnet.cpp)
// go back on it, pumped by the service loop.
constexpr uint32_t kConsoleRxBytes = 4096, kConsoleTxBytes = 1024;
uint8_t consoleRx[kConsoleRxBytes], consoleTx[kConsoleTxBytes];
SidecarStream consoleStream;
void consoleLogPrint(const char *line, void *)
{
    printf("%s\n", line);
}
AtariConsoleLog consoleLog(consoleLogPrint, nullptr);
uint32_t consoleSeenOpens = 0;
// Screenshots from main (SidecarChannel::Screenshot, SidecarMainFlag::Screenshot):
// one session each, main pumping it back to back from its cold PBI handler;
// collected here (screenshotPoll()) and kept whole once the session closes,
// for the web page (sidecarScreenshotLatest()).
constexpr uint32_t kShotRxBytes = 16384, kShotTxBytes = 64;
constexpr size_t kShotMaxBytes = 64 * 1024;   // a bigger one is cut off (and says so)
uint8_t shotRx[kShotRxBytes], shotTx[kShotTxBytes];
SidecarStream screenshotStream;
std::string shotBuilding, shotLatest;
uint32_t shotSeq = 0, shotSeenOpens = 0, shotSeenCloses = 0;
std::mutex shotMutex;   // shotLatest/shotSeq: the web server's task reads them
SidecarFileServer sidecarFiles;   // our files for main (sidecar_file_server.h)
int64_t consolePumpAfter = 0;   // after a failed pump: try again from here

// Boot configurations (main/sysConfig.h: bootConfigFiles): this app owns
// them, in its spiffs' config/, and serves the chosen one to main as the
// Config object: bootConfigText, chosen at this app's start (and by the
// console's "config reselect"), read by the service task's handlers.
std::string bootConfigText;   // "" none chosen: main boots its fallback
uint32_t bootConfigCrc = 0;   // its version token (sidecarCrc32)
std::string bootConfigName;   // what it is ("" none chosen), for the web page (sidecarBootConfigName())
std::string bootConfigBase;   // the chosen file's text; bootConfigText is it plus RUN_SEC_BEFORE
int bootConfigRunSecBefore = 0;
static void bootConfigCompose()
{
    bootConfigText = bootConfigBase;
    if (!bootConfigText.empty() && bootConfigRunSecBefore > 0)
        bootConfigText += "RUN_SEC_BEFORE=" + std::to_string(bootConfigRunSecBefore) + "\n";
    bootConfigCrc = bootConfigText.empty() ? 0
                    : sidecarCrc32(0, reinterpret_cast<const uint8_t *>(bootConfigText.data()), bootConfigText.size());
}

}  // namespace
std::string sidecarConfigDir()
{
#ifdef CSIM
    const char *root = getenv("CSIM_WEB_ROOT");   // as the web server's files (sidecarWeb.cpp)
    return std::string(root ? root : "./webfs") + "/spiffs/config";
#else
    return "/spiffs/config";
#endif
}
namespace {

// Choose this boot's configuration for main: the one config/current names
// (csim: BOOT_CONFIG in the environment first, a run's own choice that
// leaves the web root's files alone).
void bootConfigChoose()
{
    auto chosenOnHeap = std::make_unique<BootConfig>();   // the main task's stack is small
    BootConfig &chosen = *chosenOnHeap;
    std::string header;
    BootConfigChoice choice;
    mkdir(sidecarConfigDir().c_str(), 0755);   // (spiffs has no directories: harmless)
    bool ok;
#ifdef CSIM
    const char *forced = getenv("BOOT_CONFIG");
    if (forced && *forced) {
        ok = bootConfigFiles::load(sidecarConfigDir(), forced, chosen, &choice.errors);
        choice.name = forced;
        choice.how = "BOOT_CONFIG, csim";
    } else
#endif
    {
        ok = bootConfigFiles::choose(sidecarConfigDir(), chosen, choice);
    }
    for (const auto &e : choice.errors)
        e.line ? printf("Sidecar: boot config: line %d: %s\n", e.line, e.msg.c_str())
               : printf("Sidecar: boot config: %s\n", e.msg.c_str());
    if (!ok) {
        bootConfigBase.clear();
        bootConfigName.clear();
        bootConfigCompose();
        printf("Sidecar: boot config: %s%s: main boots the defaults\n",
               choice.name.empty() ? "" : (choice.name + ": ").c_str(),
               choice.name.empty() ? choice.how.c_str() : "didn't load");
        return;
    }
    // BOOT_BATCH: from the configuration this app starts on only (a reselect
    // or a reboot doesn't start it again).
    static bool firstChoice = true;
    if (firstChoice && !chosen.bootBatch.empty()) {
        bootBatchPending = chosen.bootBatch;
        printf("Sidecar: boot config: BOOT_BATCH %s: runs at main's BOOT COMPLETE\n", bootBatchPending.c_str());
    }
    firstChoice = false;
    header = "# boot config: " + choice.name + " (" + choice.how + ")";
    bootConfigName = choice.name;
    bootConfigBase = header + "\n" + chosen.toText(false);
    bootConfigCompose();
    printf("Sidecar:%s, %u bytes for main\n", header.c_str() + 1, (unsigned)bootConfigText.size());
#ifndef CSIM
    // The Sidecar runs on it too: main's timeouts (its link watchdog), the
    // network (from its next start). (csim: one config object, main's,
    // which main sets from what it fetches.)
    static_cast<BootConfig &>(config) = chosen;
    config.applyBuildOverrides();
#endif
}

}  // namespace
bool sidecarBootConfigName(std::string *name)
{
    std::string got;
    sidecarRunInServiceLoop([&] { got = bootConfigName; });
    *name = got;
    return !got.empty();
}
namespace {

class AtariService : public SidecarService {
protected:
    void handleNop() override { ++counts.nop; }

    void handleSerialOut(const SerialOutCommand &command, SerialOutResponse &response) override
    {
        const size_t len = command.body.length;
        if (len > kMainOutBytes - (mainOutHead - mainOutTail)) {
            ++mainOutDropped;
            response.header.status = 1;   // dropped: no room
            return;
        }
        for (size_t i = 0; i < len; ++i) {
            mainOut[(mainOutHead + i) % kMainOutBytes] = command.data[i];
        }
        mainOutHead += len;
        // Main's run is over (its DONE line, maybe with LOG()'s "[NNNNN] "
        // boot stamp): it may go quiet now. A failure (flag < 0): copy the
        // disks (diskSnapshotTake(), in the service loop).
        const char *line = reinterpret_cast<const char *>(command.data);
        size_t lineLen = len;
        if (lineLen >= 8 && line[0] == '[' && line[6] == ']' && line[7] == ' ') {
            line += 8;
            lineLen -= 8;
        }
        if (lineLen >= 5 && memcmp(line, "DONE ", 5) == 0) {
            mainWatchArmed = false;
            char text[48];
            const size_t n = std::min(lineLen, sizeof(text) - 1);
            memcpy(text, line, n);
            text[n] = '\0';
            int flag = 0;
            if (sscanf(text, "DONE %*f %d", &flag) == 1 && flag < 0) {
                diskSnapshotPending = true;
                snprintf(diskSnapshotWhy, sizeof(diskSnapshotWhy), "main's DONE %d", flag);
            }
            runSummaryPending = true;
        }
    }

    void handleSystemControl(const SystemControlCommand &command, SystemControlResponse &response) override
    {
        const uint32_t before = systemFlags;
        systemFlags = (systemFlags | command.body.setFlags) & ~command.body.clearFlags;
        response.body.flags = systemFlags;
        constexpr uint32_t kBootComplete = static_cast<uint32_t>(SidecarSystemFlag::BootComplete);
        if ((systemFlags & kBootComplete) && !(before & kBootComplete))
            bootCompletePending = true;   // the Atari's RESET is released in the service loop
        constexpr uint32_t kRebootReady = static_cast<uint32_t>(SidecarSystemFlag::RebootReady);
        if ((systemFlags & kRebootReady) && !(before & kRebootReady))
            rebootReadyPending = true;
        constexpr uint32_t kRestartingSelf = static_cast<uint32_t>(SidecarSystemFlag::RestartingSelf);
        if ((systemFlags & kRestartingSelf) && !(before & kRestartingSelf))
            restartingSelfPending = true;   // the timeline, in rebootPoll()
        constexpr uint32_t kWarmRestart = static_cast<uint32_t>(SidecarSystemFlag::WarmRestart);
        if (systemFlags & kWarmRestart) {
            warmRestartPending = true;      // in rebootPoll()
            systemFlags &= ~kWarmRestart;   // one shot: the next warm restart sets it again
        }
#ifndef CSIM
        SidecarSamplerAction action = SidecarSamplerAction::Report;
        switch (static_cast<SidecarSampleAction>(command.body.sampleAction)) {
        case SidecarSampleAction::None: return;
        case SidecarSampleAction::Stop: action = SidecarSamplerAction::Stop; break;
        case SidecarSampleAction::Start: action = SidecarSamplerAction::Start; break;
        case SidecarSampleAction::Report: action = SidecarSamplerAction::Report; break;
        case SidecarSampleAction::Totals: action = SidecarSamplerAction::Totals; break;
        case SidecarSampleAction::ClearTotals: action = SidecarSamplerAction::ClearTotals; break;
        case SidecarSampleAction::ReadPins:
            // main's board self-test (main/boardSelftest.cpp): the nets it
            // drives as the Sidecar sees them.
            response.body.periods = REG_READ(GPIO_IN_REG);
            return;
        default:
            response.header.status = 2;   // BadRequest
            return;
        }
        response.body.periods = sidecarSamplerControl(action, command.body.category);
#endif
    }

    void handleConsoleIn(const ConsoleInCommand &command, ConsoleInResponse &response) override
    {
        (void)command;
        const size_t n = std::min(mainInLength, ConsoleInResponse::kDataBytes);
        memcpy(response.data, mainIn, n);
        memmove(mainIn, mainIn + n, mainInLength - n);
        mainInLength -= n;
        response.body.length = static_cast<uint16_t>(n);
        response.body.reserved = 0;
    }

    // Decide here, in the reply: main enters diagnostic mode at boot or not
    // at all. A core dump not yet fetched means main just crashed:
    // Diagnostic (then sidecarAppPoll() fetches it). Plus any flags staged
    // on the console for this boot.
    void handleBootStatus(const BootStatusCommand &command, BootStatusResponse &response) override
    {
        bootStatus = command.body;
        bootStatus.git[sizeof(bootStatus.git) - 1] = 0;
        // Main is starting again: its flags clear, and the Atari waits in
        // reset until main reports BOOT COMPLETE (a diagnostic-mode boot
        // never does).
        systemFlags = 0;
        bootCompletePending = false;
#ifndef CSIM
        if (esp_timer_get_time() < restartTimelineUntilUs)
            sidecarSamplerTimelineMark("main's boot report");
#endif
        atariReset::hold();
        bootCoreNew = (bootStatus.flags & static_cast<uint8_t>(SidecarBootFlag::CorePresent)) &&
                      (kEraseCore || bootStatus.coreVersion != storedCoreToken(false));
        uint8_t flags = nextBootFlags;
        nextBootFlags = 0;
        if (bootCoreNew) {
            flags |= static_cast<uint8_t>(SidecarDiagnosticFlag::Diagnostic);
        }
        // Main's app against the staged one (MainUpdate). A new core dump
        // goes first: it's fetched this boot, the update waits.
        stagedApp = stagedAppToken(firmwarePath.c_str());
        if (stagedApp == 0) {
            mainUpdate = MainUpdate::None;
        } else if (bootStatus.appVersion == stagedApp) {
            mainUpdate = MainUpdate::Current;
        } else if (bootCoreNew) {
            mainUpdate = MainUpdate::Deferred;
        } else if (!(bootStatus.flags & static_cast<uint8_t>(SidecarBootFlag::OtaSlot))) {
            mainUpdate = MainUpdate::NoSlot;
        } else if (otaAskedFor == stagedApp) {
            mainUpdate = MainUpdate::Failed;
        } else {
            mainUpdate = MainUpdate::Updating;
            otaAskedFor = stagedApp;
            flags |= static_cast<uint8_t>(SidecarDiagnosticFlag::FetchFirmware);
        }
        if (updateJob.phase == UpdateJob::Phase::Main && bootStatus.appVersion == updateJob.mainToken &&
            !updateJob.selfSrc.empty()) {
            flags |= static_cast<uint8_t>(SidecarDiagnosticFlag::Diagnostic);   // off the bus while we update ourselves
        }
        if (flags) {
            flags |= static_cast<uint8_t>(SidecarDiagnosticFlag::Diagnostic);
        }
        response.body.diagnostic = flags;
        response.body.capabilities = static_cast<uint8_t>(SidecarCapability::SerialOut);
        bootReplyFlags = flags;
        bootStatusPending = true;
        // A normal boot: the run starts, or goes on (the run's seconds so
        // far into the configuration main fetches next).
        if (flags == 0) {
            const int64_t now = esp_timer_get_time();
            if (runStartUs == 0) runStartUs = now;
            const int before = int((now - runStartUs) / 1000000);
            if (before != bootConfigRunSecBefore) {
                bootConfigRunSecBefore = before;
                bootConfigCompose();
            }
        }
    }

    // An SIO DCB against this Sidecar's own drives. Mirrors the host's
    // local handling (handlePbiRequestCold() in main/pbi.cpp): the same
    // commands and results, with the data in the message instead of Atari
    // memory. The response starts as a copy of the command, status 0.
    void handleSio(const SioCommand &command, SioResponse &response) override
    {
        ++counts.sio;
        activityLed(dcbIsWrite(command.body.DCOMND) ? LedActivity::Write
                    : dcbIsRead(command.body.DCOMND) ? LedActivity::Read
                                                     : LedActivity::Command);
        const AtariDCB &dcb = command.body;
        // Report slow commands: the host gives up after 6 s (kSioTimeoutUs
        // in main/sidecarHost.cpp) and shows the Atari 138.
        struct SlowReport {
            const AtariDCB &dcb;
            const SioResponse &response;
            const int64_t start = esp_timer_get_time();
            ~SlowReport() {
                const int64_t us = esp_timer_get_time() - start;
                if (us > 50000) {
                    printf("Sidecar: D%d: cmd %02x sector %d took %lld us (status %d, DSTATS %02x)\n",
                           dcb.DUNIT, dcb.DCOMND, (dcb.DAUX2 << 8) | dcb.DAUX1, (long long)us,
                           response.header.status, response.body.DSTATS);
                }
            }
        } slowReport{dcb, response};
        if ((dcb.DDEVIC & 0x7f) != 0x31 || dcb.DUNIT < 1 || dcb.DUNIT > Sio::kDrives) {
            return;   // not one of our disks: fail, DSTATS unchanged
        }
        DiskImage *disk = sio.disk(dcb.DUNIT - 1);
        if (disk == nullptr || !disk->valid()) {
            return;   // no disk: fail (not ready)
        }
        const int sectorSize = disk->sectorSize();
        const int sector = (dcb.DAUX2 << 8) | dcb.DAUX1;
        uint8_t *data = response.data;
        auto succeed = [&response]() {
            response.body.DSTATS = 0x01;
            response.header.status = 1;
        };
        switch (dcb.DCOMND) {
        case 0x53:   // status (https://www.atarimax.com/jindroush.atari.org/asio.html)
            data[0] = sectorSize != 128 ? 0x20 : 0x00;   // sector size bit
            data[1] = 0xff;   // inverted: busy, DRQ, lost, crc, rnf, head, wp, not ready
            data[2] = 0xff;   // format timeout
            data[3] = 0xff;   // copy of the WD status
            succeed();
            break;
        case 0x52:
        case 0xd2:   // read sector
            if (disk->specificSectorSize(sector) > (int)sizeof(response.data)) {
                return;
            }
            // A short or failed read must fail the command, not return
            // whatever is left in response.data.
            if (const size_t got = disk->read(data, sector);
                got != (size_t)disk->specificSectorSize(sector)) {
                printf("Sidecar: D%d: read sector %d failed: got %d of %d (errno %d)\n",
                       dcb.DUNIT, sector, (int)got, disk->specificSectorSize(sector), errno);
                response.body.DSTATS = 0;
                return;
            }
            succeed();
            break;
        case 0x50:
        case 0xd0:
        case 0x57:   // write sector (verify ignored)
            if (const int wrote = disk->write(command.data, sector); wrote < 0) {
                printf("Sidecar: D%d: write sector %d failed: %d (errno %d)\n",
                       dcb.DUNIT, sector, wrote, errno);
                response.body.DSTATS = 0;
                return;
            }
            succeed();
            break;
        case 0x3f:   // high-speed capabilities
            data[0] = 0x28;
            succeed();
            break;
        case 0x48:   // Happy command
            succeed();
            break;
        case 0x4e: {   // read the PERCOM block
            const int sectors = disk->sectorCount();
            const uint8_t percom[12] = {
                1,   // tracks
                3,   // step rate
                (uint8_t)(sectors >> 8), (uint8_t)sectors,   // sectors per track
                1,   // sides
                4,   // density (MFM)
                (uint8_t)(sectorSize >> 8), (uint8_t)sectorSize,
                0xff,   // drive online
                0, 0, 0,
            };
            memcpy(data, percom, sizeof(percom));
            succeed();
            break;
        }
        case 0x4f:   // write the PERCOM block (ignored)
            succeed();
            break;
        default:
            break;   // unknown command: fail
        }
    }

    void handleCio(const CioCommand &command, CioResponse &response) override
    {
        // TODO: perform command.body (AtariIOCB) using command.data; put
        // the result status in response.body.ICSTA and any read data in
        // response.data.
        ++counts.cio;
        (void)command;
        (void)response;
    }

    void handleMount(const MountCommand &command, MountResponse &response) override
    {
        ++counts.mount;
        activityLed(LedActivity::Command);
        const int unit = command.body.unit;
        const char *spec = reinterpret_cast<const char *>(command.data);
        SidecarMountStatus status;
        if (unit < 1 || unit > Sio::kDrives ||
            memchr(spec, 0, sizeof(command.data)) == nullptr) {
            status = SidecarMountStatus::BadRequest;
        } else {
            std::string found;
            if (Sio::isBareName(spec) && !sio.findBare(std::string(spec).substr(0, std::string(spec).find(',')), &found)) {
                // A bare name not here (not on /sd, not on /spiffs): main
                // looks in its own storage. The drive is left empty.
                sio.unmount(unit - 1);
                status = SidecarMountStatus::NotFound;
            } else {
                status = sio.mount(unit - 1, spec) ? SidecarMountStatus::Mounted : SidecarMountStatus::Failed;
                if (!found.empty()) printf("Sidecar mount: D%d: '%s' is %s\n", unit, spec, found.c_str());
            }
        }
        printf("Sidecar mount: D%d: '%.*s': %s\n", unit, (int)sizeof(command.data), spec,
               status == SidecarMountStatus::Mounted    ? "mounted"
               : status == SidecarMountStatus::Failed   ? "failed"
               : status == SidecarMountStatus::NotFound ? "not here (main looks in its own)"
                                                        : "bad request");
        response.header.status = static_cast<uint8_t>(status);
    }

    // Main's disk swap (DiskRotate): every drive takes the next one's image.
    void handleDiskRotate(const DiskRotateCommand &command, DiskRotateResponse &response) override
    {
        (void)command;
        activityLed(LedActivity::Command);
        sio.rotate();
        printf("Sidecar: drives rotated (D1: gets D2:'s image ... D8: gets D1:'s)\n");
        response.header.status = 0;
    }

    // Link v2 reads of the Sidecar's objects (Test is built in): Firmware,
    // the main app image at firmwarePath (kFirmwarePath, where
    // sidecar/flash_spiffs.sh stages it; "update" points it at its own
    // main.bin.gz until this app restarts), for the main board to fetch (OTA).
    void handleReadVersion(const ReadVersionCommand &command, ReadVersionResponse &response) override
    {
        if (command.body.object == static_cast<uint8_t>(SidecarObject::Config)) {
            // This boot's configuration (bootConfigChoose()), from memory.
            response.body.size = bootConfigText.size();
            response.body.version = bootConfigCrc;
            response.header.status = static_cast<uint8_t>(bootConfigText.empty() ? SidecarReadStatus::Unavailable
                                                                                  : SidecarReadStatus::Ok);
            return;
        }
        if (command.body.object != static_cast<uint8_t>(SidecarObject::Firmware)) {
            response.header.status = static_cast<uint8_t>(SidecarReadStatus::NoObject);
            return;
        }
        if (!firmwareRefresh()) {
            response.header.status = static_cast<uint8_t>(SidecarReadStatus::Unavailable);
            return;
        }
        response.body.size = firmware.size;
        response.body.version = firmware.crc;
        response.header.status = static_cast<uint8_t>(SidecarReadStatus::Ok);
    }

    void handleReadChunk(const ReadChunkCommand &command, ReadChunkResponse &response) override
    {
        activityLed(LedActivity::Command);
        if (command.body.object == static_cast<uint8_t>(SidecarObject::Config)) {
            const uint32_t offset = command.body.offset;
            const uint32_t length = offset < bootConfigText.size()
                                        ? std::min<uint32_t>(bootConfigText.size() - offset, sizeof(response.data))
                                        : 0;
            memcpy(response.data, bootConfigText.data() + offset, length);
            response.body.length = static_cast<uint16_t>(length);
            response.header.status = static_cast<uint8_t>(bootConfigText.empty() ? SidecarReadStatus::Unavailable
                                                                                  : SidecarReadStatus::Ok);
            return;
        }
        if (command.body.object != static_cast<uint8_t>(SidecarObject::Firmware)) {
            response.header.status = static_cast<uint8_t>(SidecarReadStatus::NoObject);
            return;
        }
        // The file ReadVersion opened (it checks it, before and after a
        // fetch): no stat() per chunk, which scans SPIFFS's lookup pages
        // and on a 9.9 MB one sometimes outlasted main's 200 ms per chunk.
        if (!(firmware.known && firmware.file) && !firmwareRefresh()) {
            response.header.status = static_cast<uint8_t>(SidecarReadStatus::Unavailable);
            return;
        }
        firmwareChunkAtUs = esp_timer_get_time();   // the OTA watchdog
        const uint32_t offset = command.body.offset;
        uint32_t length = offset < firmware.size ? firmware.size - offset : 0;
        length = std::min<uint32_t>(length, sizeof(response.data));
        if (length && (!firmware.file || fseek(firmware.file, offset, SEEK_SET) != 0 ||
                       fread(response.data, 1, length, firmware.file) != length)) {
            response.header.status = static_cast<uint8_t>(SidecarReadStatus::IoError);
            return;
        }
        response.body.length = static_cast<uint16_t>(length);
        response.header.status = static_cast<uint8_t>(SidecarReadStatus::Ok);
    }

public:
    // The staged main firmware: size and CRC32 (the version token), and an
    // open file for the chunk reads (the protocol is stateless; keeping the
    // file open is this side's business). Recomputed when the size changes
    // (a restaged image of another size), else kept from the first look.
    // gzipped (sidecar/flash_spiffs.sh): served as is; main inflates it as
    // it writes its OTA slot (SidecarHost::installFirmware()).
    static constexpr const char *kFirmwarePath = "/spiffs/main/app.bin.gz";
    // What the Firmware object serves: kFirmwarePath, or (until this app
    // restarts) the main.bin.gz an "update" found: served where it is, not
    // copied (updateStart()). Main sees the same object either way.
    std::string firmwarePath = kFirmwarePath;
    void setFirmwarePath(const std::string &path)
    {
        if (firmware.file) fclose(firmware.file);
        firmware = {};
        firmwarePath = path;
    }
    struct {
        bool known = false;
        uint32_t size = 0, crc = 0;
        FILE *file = nullptr;
    } firmware;

    bool firmwareRefresh()
    {
        struct stat st;
        if (stat(firmwarePath.c_str(), &st) != 0) {
            if (firmware.file) fclose(firmware.file);
            firmware = {};
            return false;
        }
        if (firmware.known && static_cast<uint32_t>(st.st_size) == firmware.size && firmware.file)
            return true;
        if (firmware.file) fclose(firmware.file);
        firmware = {};
        firmware.file = fopen(firmwarePath.c_str(), "rb");
        if (!firmware.file) return false;
        uint8_t block[1024];
        uint32_t crc = 0;
        size_t n;
        while ((n = fread(block, 1, sizeof(block), firmware.file)) > 0)
            crc = sidecarCrc32(crc, block, n);
        firmware.size = static_cast<uint32_t>(st.st_size);
        firmware.crc = crc;
        firmware.known = true;
        printf("Sidecar: Firmware object: %s, %u bytes, crc %08x\n", firmwarePath.c_str(),
               (unsigned)firmware.size, (unsigned)firmware.crc);
        return true;
    }
};

AtariService service;

// Mount the Sidecar's SPIFFS (the host's spiffs.bin) at /spiffs, where sio
// looks for the diskSpecs the host sends in Mount commands (Sio::resolve()).
void mountSpiffs()
{
    esp_vfs_spiffs_conf_t conf = {};
    conf.base_path = "/spiffs";
    conf.partition_label = nullptr;
    conf.max_files = 5;
    conf.format_if_mount_failed = false;
    const esp_err_t err = esp_vfs_spiffs_register(&conf);
    if (err != ESP_OK) {
        printf("Sidecar: SPIFFS mount failed (%s); SPIFFS diskSpecs won't mount\n",
               esp_err_to_name(err));
        return;
    }
}

// Optional microSD card, 4-bit SDMMC through the GPIO matrix, on six
// adjacent pins (DevKitC-1 J3-4..9) in the socket's pin order; see
// docs/sidecar_wiring.pdf. A card that doesn't answer in SD mode is tried
// again in SPI mode on four of the same pins (CS = DAT3, MOSI = CMD,
// MISO = DAT0, CLK), for the common SPI-only breakouts, whose one-way level
// shifters can't carry SD mode's bidirectional CMD and DAT lines. The pins avoid the strapping, USB, UART0,
// flash/PSRAM, RGB LED, link and bus-profiler pins. CMD and DAT0-3 need
// 10 k external pull-ups; the internal ones are enabled too but are too
// weak alone.
constexpr gpio_num_t kSdClk = GPIO_NUM_41, kSdCmd = GPIO_NUM_42, kSdD0 = GPIO_NUM_40,
                     kSdD1 = GPIO_NUM_39, kSdD2 = GPIO_NUM_1, kSdD3 = GPIO_NUM_2;
sdmmc_card_t *sdCard = nullptr;
const char *sdMode = "";

// Never reformat a user's card on its own: only sdformat (sdFormat())
// passes format, after zeroing the partition table.
esp_vfs_fat_sdmmc_mount_config_t sdMountConfig(bool format)
{
    esp_vfs_fat_sdmmc_mount_config_t mount = {};
    mount.format_if_mount_failed = format;
    mount.max_files = 5;
    mount.allocation_unit_size = 32 * 1024;   // a format's cluster size (FAT32)
    return mount;
}

esp_err_t trySdMount(int maxFreqKhz, bool format = false, int width = 4)
{
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.max_freq_khz = maxFreqKhz;
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.clk = kSdClk;
    slot.cmd = kSdCmd;
    slot.d0 = kSdD0;
    slot.d1 = kSdD1;
    slot.d2 = kSdD2;
    slot.d3 = kSdD3;
    slot.width = width;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    esp_vfs_fat_sdmmc_mount_config_t mount = sdMountConfig(format);
    return esp_vfs_fat_sdmmc_mount("/sd", &host, &slot, &mount, &sdCard);
}

// SPI mode: the card enters it when it sees CMD0 with CS (DAT3) low, even
// after the SD-mode attempt, and stays in it until power-cycled. SPI2 is
// otherwise unused on the Sidecar.
constexpr spi_host_device_t kSdSpiHost = SPI2_HOST;

esp_err_t trySdSpiMount(int maxFreqKhz, bool format = false)
{
    // Undo the SD-mode attempt's pin routing (DAT3 becomes a plain GPIO CS).
    for (gpio_num_t pin : {kSdClk, kSdCmd, kSdD0, kSdD1, kSdD2, kSdD3})
        gpio_reset_pin(pin);
    spi_bus_config_t bus = {};
    bus.mosi_io_num = kSdCmd;
    bus.miso_io_num = kSdD0;
    bus.sclk_io_num = kSdClk;
    bus.quadwp_io_num = -1;
    bus.quadhd_io_num = -1;
    bus.max_transfer_sz = 4096;
    esp_err_t err = spi_bus_initialize(kSdSpiHost, &bus, SDSPI_DEFAULT_DMA);
    if (err != ESP_OK)
        return err;
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = kSdSpiHost;
    host.max_freq_khz = maxFreqKhz;
    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.gpio_cs = kSdD3;
    slot.host_id = kSdSpiHost;
    esp_vfs_fat_sdmmc_mount_config_t mount = sdMountConfig(format);
    err = esp_vfs_fat_sdspi_mount("/sd", &host, &slot, &mount, &sdCard);
    if (err != ESP_OK)
        spi_bus_free(kSdSpiHost);
    return err;
}

// Mount the card's FAT volume at /sd if there is one. No card, a card that
// won't initialize or one without a FAT volume is fine: the Sidecar just
// runs without it.
void mountSdCard(bool format = false)
{
    const int64_t start = esp_timer_get_time();
    sdMode = "4-bit SD";
    esp_err_t err = trySdMount(SDMMC_FREQ_HIGHSPEED, format);
    // No card shows up as a timeout; anything else may be the 40 MHz clock
    // (long wires, a slow card), so try once more at the default 20 MHz.
    if (err != ESP_OK && err != ESP_ERR_TIMEOUT)
        err = trySdMount(SDMMC_FREQ_DEFAULT, format);
    // The card answers in SD mode but 4-bit fails (a bad DAT1-DAT3 line:
    // the first 4-bit read, the SSR, fails its CRC): 1-bit SD mode needs
    // only CMD, CLK and DAT0, and stays faster than SPI.
    if (err != ESP_OK && err != ESP_ERR_TIMEOUT) {
        sdMode = "1-bit SD";
        err = trySdMount(SDMMC_FREQ_HIGHSPEED, format, 1);
        if (err != ESP_OK && err != ESP_ERR_TIMEOUT)
            err = trySdMount(SDMMC_FREQ_DEFAULT, format, 1);
    }
    // Then SPI mode (an SPI-only breakout times out in SD mode too), again
    // slower if 20 MHz isn't clean.
    if (err != ESP_OK) {
        sdMode = "SPI";
        err = trySdSpiMount(SDMMC_FREQ_DEFAULT, format);
        if (err != ESP_OK && err != ESP_ERR_TIMEOUT)
            err = trySdSpiMount(4000, format);   // kHz
    }
    const int ms = static_cast<int>((esp_timer_get_time() - start) / 1000);
    if (err != ESP_OK) {
        sdCard = nullptr;
        printf("Sidecar: no SD card (%s, %d ms); continuing without it\n",
               esp_err_to_name(err), ms);
        return;
    }
    const uint64_t mb = uint64_t(sdCard->csd.capacity) * sdCard->csd.sector_size >> 20;
    printf("Sidecar: SD card '%s' mounted at /sd: %llu MB, %d kHz, %s (%d ms)\n",
           sdCard->cid.name, static_cast<unsigned long long>(mb), sdCard->real_freq_khz,
           sdMode, ms);
}

// The card without a filesystem: SD mode, else SPI (as mountSdCard()), at
// the default clock. On success *card is initialized; sdRawClose() undoes it.
esp_err_t sdRawOpen(sdmmc_card_t *card, bool *spi, sdspi_dev_handle_t *spiDev)
{
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.clk = kSdClk;
    slot.cmd = kSdCmd;
    slot.d0 = kSdD0;
    slot.d1 = kSdD1;
    slot.d2 = kSdD2;
    slot.d3 = kSdD3;
    slot.width = 4;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    *spi = false;
    esp_err_t err = sdmmc_host_init();
    if (err == ESP_OK)
        err = sdmmc_host_init_slot(host.slot, &slot);
    if (err == ESP_OK)
        err = sdmmc_card_init(&host, card);
    if (err == ESP_OK)
        return ESP_OK;
    sdmmc_host_deinit();

    *spi = true;
    for (gpio_num_t pin : {kSdClk, kSdCmd, kSdD0, kSdD1, kSdD2, kSdD3})
        gpio_reset_pin(pin);
    spi_bus_config_t bus = {};
    bus.mosi_io_num = kSdCmd;
    bus.miso_io_num = kSdD0;
    bus.sclk_io_num = kSdClk;
    bus.quadwp_io_num = -1;
    bus.quadhd_io_num = -1;
    bus.max_transfer_sz = 4096;
    err = spi_bus_initialize(kSdSpiHost, &bus, SDSPI_DEFAULT_DMA);
    if (err != ESP_OK)
        return err;
    sdmmc_host_t spiHost = SDSPI_HOST_DEFAULT();
    sdspi_device_config_t dev = SDSPI_DEVICE_CONFIG_DEFAULT();
    dev.gpio_cs = kSdD3;
    dev.host_id = kSdSpiHost;
    err = sdspi_host_init();
    if (err == ESP_OK)
        err = sdspi_host_init_device(&dev, spiDev);
    spiHost.slot = *spiDev;
    if (err == ESP_OK)
        err = sdmmc_card_init(&spiHost, card);
    if (err != ESP_OK) {
        sdspi_host_deinit();
        spi_bus_free(kSdSpiHost);
    }
    return err;
}

void sdRawClose(bool spi, sdspi_dev_handle_t spiDev)
{
    if (spi) {
        sdspi_host_remove_device(spiDev);
        sdspi_host_deinit();
        spi_bus_free(kSdSpiHost);
    } else {
        sdmmc_host_deinit();
    }
}

// Console "sdformat yes": erase the card's partition table and give it one
// MBR partition with FAT32 (32 KB clusters), then mount it at /sd. MBR
// because IDF's FatFs reads no GPT (FF_LBA64 off): a card partitioned GPT
// (a protective MBR, type 0xEE) mounts as "no filesystem". Sector 0 is
// zeroed, and a GPT's primary and backup headers (sector 1, the last
// sector), so nothing reads the card as GPT afterwards; the mount then
// finds no filesystem and IDF partitions and formats it (format_if_mount_
// failed, only here). Whatever is open on /sd must be closed first.
void sdFormat()
{
    if (sdCard) {
        printf("Sidecar: sdformat: unmounting /sd\n");
        const bool wasSpi = strcmp(sdMode, "SPI") == 0;
        esp_vfs_fat_sdcard_unmount("/sd", sdCard);
        if (wasSpi)
            spi_bus_free(kSdSpiHost);
        sdCard = nullptr;
    }
    sdmmc_card_t card = {};
    bool spi = false;
    sdspi_dev_handle_t spiDev = 0;
    esp_err_t err = sdRawOpen(&card, &spi, &spiDev);
    if (err != ESP_OK) {
        printf("Sidecar: sdformat: no card (%s)\n", esp_err_to_name(err));
        return;
    }
    const uint32_t sectors = card.csd.capacity;
    uint8_t *buf = static_cast<uint8_t *>(heap_caps_calloc(1, 512, MALLOC_CAP_DMA));
    err = sdmmc_read_sectors(&card, buf, 0, 1);
    const bool gpt = err == ESP_OK && buf[510] == 0x55 && buf[511] == 0xaa && buf[0x1c2] == 0xee;
    memset(buf, 0, 512);
    if (err == ESP_OK)
        err = sdmmc_write_sectors(&card, buf, 0, 1);
    if (err == ESP_OK && gpt)
        err = sdmmc_write_sectors(&card, buf, 1, 1);
    if (err == ESP_OK && gpt)
        err = sdmmc_write_sectors(&card, buf, sectors - 1, 1);
    heap_caps_free(buf);
    sdRawClose(spi, spiDev);
    printf("Sidecar: sdformat: %u MB card, %s mode; partition table %s%s\n",
           (unsigned)(uint64_t(sectors) * card.csd.sector_size >> 20), spi ? "SPI" : "SD",
           err == ESP_OK ? "erased" : "erase failed: ", err == ESP_OK ? (gpt ? " (was GPT)" : "") : esp_err_to_name(err));
    if (err != ESP_OK)
        return;
    printf("Sidecar: sdformat: partitioning and formatting FAT32 (can take a minute)...\n");
    mountSdCard(true);
}

int64_t nextLog = 0, lastLogAt = 0;
// The stats lines (-DI2SLINK_STATS_LOG=1): the first 1 s after start, then every kLogIntervalUs, each
// line's deltas covering its whole interval (the label says how long).
constexpr int64_t kLogIntervalUs = 20 * 1000000;
Counts lastCounts = {};
i2slink_stats_t lastStats = {};

#ifndef CSIM
// Console commands, typed on the Sidecar's USB serial console (a line each):
//   reset        reset the main board into its firmware (unchecked: with an
//                Atari attached too); its boot report then decides an OTA
//                update from /spiffs/main/app.bin.gz or a core fetch
//   report       print the bus sampler's histograms now
//   sdformat yes erase the SD card: one MBR partition, FAT32, mounted at /sd
//   cp <src> <dst>  copy a file, e.g. cp /spiffs/d1.atr.gz /sd/d1.atr.gz
//   gunzip <src> <dst>  inflate a gzip file, e.g. gunzip /sd/d1.atr.gz /sd/d1.atr
//   ls [dir]     list a directory (default /sd)
//   config show|save|check ...  boot configurations as text (configCommand())
//   rm <path>    delete a file
//   recv <path> <size>, send <path>  file transfer (tools/sidecar_xfer.py)
//   flash ...    serial-flash the main board (flashCommand(): by hand only,
//                with the main board disconnected from the Atari)
char consoleLine[128];
size_t consoleLen = 0;


// File transfer over this console (tools/sidecar_xfer.py drives both ends):
//   recv <path> <size>  the host sends <size> raw bytes after "XFER READY";
//                       they go to <path>.part, renamed to <path> when all
//                       have come. Raw is safe this way round: nothing else
//                       writes to the Sidecar's input, and USB flow-controls.
//   send <path> [<offset> <length>]
//                       "XFER SEND <length>", then the file (or the range)
//                       as lines "@<offset, 8 hex><base64 of 57 bytes, the
//                       last fewer><CRC-32 of those bytes, 8 hex>": other
//                       output can land on the console too (the Sidecar's
//                       log lines between them, now and then a stray byte
//                       inside one), so the host keeps the lines that check
//                       out and asks again for the ranges it's missing.
// Both end "XFER DONE <size> <sha256> <ms>" (or "XFER FAIL <why>"); the host
// compares the SHA-256 with its own. The service loop keeps running between
// chunks, so the link stays up (main's SIO waits out a slow SD write).
struct Xfer {
    enum class Mode { None, Recv, Send } mode = Mode::None;
    FILE *file = nullptr;
    std::string path, part;
    size_t size = 0, done = 0;
    long base = 0;   // send: the range's start in the file
    int64_t start = 0, lastByte = 0;
    psa_hash_operation_t sha = PSA_HASH_OPERATION_INIT;
    std::unique_ptr<uint8_t[]> buf;
    size_t fill = 0;
};
Xfer xfer;
constexpr size_t kXferBuf = 16 * 1024;
constexpr int64_t kXferIdleUs = 5'000'000;

void xferFinish(bool ok, const char *why)
{
    uint8_t digest[32];
    size_t digestLen = 0;
    const bool hashed = psa_hash_finish(&xfer.sha, digest, sizeof(digest), &digestLen) == PSA_SUCCESS;
    psa_hash_abort(&xfer.sha);
    if (xfer.file != nullptr && fclose(xfer.file) != 0)
        ok = false, why = "close failed";
    xfer.file = nullptr;
    if (xfer.mode == Xfer::Mode::Recv) {
        if (ok) {
            unlink(xfer.path.c_str());   // FAT's rename won't replace a file
            if (rename(xfer.part.c_str(), xfer.path.c_str()) != 0)
                ok = false, why = "rename failed";
        }
        if (!ok)
            unlink(xfer.part.c_str());
    }
    if (ok && hashed) {
        char hex[65];
        for (int i = 0; i < 32; i++)
            snprintf(hex + 2 * i, 3, "%02x", digest[i]);
        printf("\nXFER DONE %u %s %d\n", (unsigned)xfer.done, hex,
               (int)((esp_timer_get_time() - xfer.start) / 1000));
    } else {
        printf("\nXFER FAIL %s after %u of %u bytes\n", why ? why : "hash", (unsigned)xfer.done,
               (unsigned)xfer.size);
    }
    xfer.mode = Xfer::Mode::None;
    xfer.buf.reset();
    sidecarSamplerQuiet(false);
}

bool xferBegin(Xfer::Mode mode, const char *path, size_t size)
{
    if (xfer.mode != Xfer::Mode::None) {
        printf("XFER FAIL busy\n");
        return false;
    }
    xfer = Xfer{};
    xfer.buf.reset(new (std::nothrow) uint8_t[kXferBuf]);
    xfer.path = path;
    xfer.part = xfer.path + ".part";
    xfer.file = fopen(mode == Xfer::Mode::Recv ? xfer.part.c_str() : path, mode == Xfer::Mode::Recv ? "wb" : "rb");
    if (xfer.buf == nullptr || xfer.file == nullptr) {
        if (xfer.file) fclose(xfer.file);
        xfer.file = nullptr;
        printf("XFER FAIL can't open %s\n", mode == Xfer::Mode::Recv ? xfer.part.c_str() : path);
        xfer.buf.reset();
        return false;
    }
    psa_crypto_init();
    psa_hash_setup(&xfer.sha, PSA_ALG_SHA_256);
    // Core 0's sampler would print into the middle of a send's lines (two
    // cores writing one FIFO); a recv's "XFER DONE" must reach the host too.
    sidecarSamplerQuiet(true);
    xfer.mode = mode;
    xfer.size = size;
    xfer.start = xfer.lastByte = esp_timer_get_time();
    return true;
}

// recv: drain the FIFO into the buffer, writing it out as it fills.
void xferRecvPoll()
{
    const int64_t now = esp_timer_get_time();
    bool got = false;
    while (xfer.done + xfer.fill < xfer.size && usb_serial_jtag_ll_rxfifo_data_available()) {
        const size_t room = std::min(kXferBuf - xfer.fill, xfer.size - xfer.done - xfer.fill);
        const int n = usb_serial_jtag_ll_read_rxfifo(xfer.buf.get() + xfer.fill, std::min<size_t>(room, 64));
        if (n <= 0) break;
        xfer.fill += n;
        got = true;
        if (xfer.fill == kXferBuf) break;
    }
    if (got) {
        xfer.lastByte = now;
        activityLed(LedActivity::Transfer);
    }
    const bool last = xfer.done + xfer.fill == xfer.size;
    if (xfer.fill == kXferBuf || (last && xfer.fill > 0)) {
        psa_hash_update(&xfer.sha, xfer.buf.get(), xfer.fill);
        if (fwrite(xfer.buf.get(), 1, xfer.fill, xfer.file) != xfer.fill) {
            xferFinish(false, "write failed");
            return;
        }
        xfer.done += xfer.fill;
        xfer.fill = 0;
    }
    if (xfer.done == xfer.size)
        xferFinish(true, nullptr);
    else if (now - xfer.lastByte > kXferIdleUs)
        xferFinish(false, "timeout");
}

// Straight into the USB-Serial-JTAG TX FIFO, waiting for room: the
// console's own output (no driver) drops what doesn't fit in a few ms, and
// a transfer can't lose lines. False if the host stopped reading (1 s).
bool xferWrite(const char *p, size_t len)
{
    int64_t lastProgress = esp_timer_get_time();
    while (len > 0) {
        const int n = usb_serial_jtag_ll_write_txfifo(reinterpret_cast<const uint8_t *>(p), len);
        usb_serial_jtag_ll_txfifo_flush();
        if (n > 0) {
            p += n;
            len -= n;
            lastProgress = esp_timer_get_time();
        } else if (esp_timer_get_time() - lastProgress > 1'000'000) {
            return false;
        }
    }
    return true;
}

// send: up to ~1 KB of "@<base64>" lines per pass, 57 bytes (76 chars) each.
void xferSendPoll()
{
    static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    uint8_t chunk[57 * 18];
    const size_t n = fread(chunk, 1, std::min(sizeof(chunk), xfer.size - xfer.done), xfer.file);
    if (n > 0) {
        psa_hash_update(&xfer.sha, chunk, n);
        activityLed(LedActivity::Transfer);
    }
    char line[1 + 8 + 76 + 8 + 2];
    for (size_t off = 0; off < n; off += 57) {
        const size_t len = std::min<size_t>(57, n - off);
        char *o = line;
        *o++ = '@';
        o += snprintf(o, 9, "%08lx", (unsigned long)(xfer.base + xfer.done + off));
        for (size_t i = 0; i < len; i += 3) {
            const uint32_t v = chunk[off + i] << 16 | (i + 1 < len ? chunk[off + i + 1] << 8 : 0) |
                               (i + 2 < len ? chunk[off + i + 2] : 0);
            *o++ = b64[v >> 18 & 63];
            *o++ = b64[v >> 12 & 63];
            *o++ = i + 1 < len ? b64[v >> 6 & 63] : '=';
            *o++ = i + 2 < len ? b64[v & 63] : '=';
        }
        o += snprintf(o, 9, "%08lx", (unsigned long)esp_rom_crc32_le(0, chunk + off, len));
        *o++ = '\n';
        if (!xferWrite(line, o - line)) {
            xferFinish(false, "host stopped reading");
            return;
        }
    }
    xfer.done += n;
    if (xfer.done == xfer.size || n == 0)
        xferFinish(!ferror(xfer.file) && xfer.done == xfer.size, "read failed");
}

void xferCommand(const char *line)
{
    char path[96];
    unsigned long size = 0;
    if (strncmp(line, "recv ", 5) == 0 && sscanf(line + 5, "%95s %lu", path, &size) == 2) {
        if (xferBegin(Xfer::Mode::Recv, path, size)) {
            printf("\nXFER READY %lu\n", size);
            if (size == 0)
                xferFinish(true, nullptr);
        }
    } else if (strncmp(line, "send ", 5) == 0 && sscanf(line + 5, "%95s", path) == 1) {
        struct stat st;
        unsigned long offset = 0, length = 0;
        const bool range = sscanf(line + 5, "%*s %lu %lu", &offset, &length) == 2;
        if (stat(path, &st) != 0) {
            printf("\nXFER FAIL no %s\n", path);
        } else if (range && offset + length > (unsigned long)st.st_size) {
            printf("\nXFER FAIL range past the end (%lu bytes)\n", (unsigned long)st.st_size);
        } else if (xferBegin(Xfer::Mode::Send, path, range ? length : static_cast<size_t>(st.st_size))) {
            xfer.base = static_cast<long>(offset);
            if (offset != 0 && fseek(xfer.file, xfer.base, SEEK_SET) != 0) {
                xferFinish(false, "seek failed");
                return;
            }
            printf("\nXFER SEND %lu\n", (unsigned long)xfer.size);
            fflush(stdout);   // ahead of the lines xferWrite() puts in the FIFO itself
            if (xfer.size == 0)
                xferFinish(true, nullptr);
        }
    } else {
        printf("Sidecar: usage: recv <path> <size> | send <path> [<offset> <length>] (tools/sidecar_xfer.py)\n");
    }
}

// The host's echo of this app's own output, come back as input. Every
// reset re-enumerates the USB port; Linux opens the new tty with its default
// termios (echo on), and a host's `stty -echo raw` has to open it first:
// whatever this app prints meanwhile (the boot log) goes straight back into
// its console, and the next command arrives glued to it ("'! (743)
// esp_psraIE (1132) sdmmc_c1.flash efuse'", .9's bring-up, 2026-12-08). No
// command has an ESP-IDF log stamp ("E (1132)") or one of this app's own
// prefixes in it: such a line is dropped, with a note.
bool looksLikeEcho(const char *line)
{
    for (const char *p = line; *p; ++p) {
        if ((p[0] == 'I' || p[0] == 'W' || p[0] == 'E' || p[0] == 'D' || p[0] == 'V') && p[1] == ' ' &&
            p[2] == '(' && p[3] >= '0' && p[3] <= '9')
            return true;
    }
    static const char *const kOwn[] = {"Sidecar: ", "sampler: ", "i2slink", "mainFlasher: ", "BRINGUP"};
    for (const char *own : kOwn)
        if (strstr(line, own)) return true;
    return false;
}

// The console's input, read straight from the USB-Serial-JTAG receive FIFO:
// without its driver, ESP-IDF's console is output-only, and the driver
// would make printf block whenever no host is listening.
void pollConsole()
{
    static bool flushed = false;
    if (!flushed) {
        // The first poll: whatever came in before the app was up (a host's
        // echo of the boot log) is dropped, whole.
        flushed = true;
        uint8_t junk[64];
        while (usb_serial_jtag_ll_rxfifo_data_available() && usb_serial_jtag_ll_read_rxfifo(junk, sizeof(junk)) > 0) {}
        consoleLen = 0;
        return;
    }
    if (xfer.mode == Xfer::Mode::Recv) {   // the input is the file's bytes
        xferRecvPoll();
        return;
    }
    if (xfer.mode == Xfer::Mode::Send)
        xferSendPoll();
    uint8_t buf[16];
    int n;
    while ((n = usb_serial_jtag_ll_rxfifo_data_available() ? usb_serial_jtag_ll_read_rxfifo(buf, sizeof(buf)) : 0) > 0)
    for (int i = 0; i < n; ++i) {
        const char c = static_cast<char>(buf[i]);
        if (c == '\r' || c == '\n') {
            consoleLine[consoleLen] = 0;
            if (strncmp(consoleLine, "recv ", 5) == 0 || strncmp(consoleLine, "send ", 5) == 0) {
                xferCommand(consoleLine);
                consoleLen = 0;
                if (xfer.mode == Xfer::Mode::Recv) return;   // the rest of the input is file data
                continue;
            }
            if (consoleLen && looksLikeEcho(consoleLine)) {
                // At most one note in 5 s: with the host's echo left on, the
                // note itself comes back, and would be noted again forever.
                static int64_t lastNote = -10000000;
                static uint32_t dropped = 0;
                ++dropped;
                const int64_t now = esp_timer_get_time();
                if (now - lastNote > 5000000) {
                    lastNote = now;
                    printf("Sidecar: console: dropped %u line(s) of this app's own output echoed back by the host "
                           "(a tty with echo on: stty -echo raw); send the command again\n", (unsigned)dropped);
                    dropped = 0;
                }
            } else if (consoleLen)
                consoleQueuePush(consoleLine);
            consoleLen = 0;
        } else if (consoleLen + 1 < sizeof(consoleLine)) {
            consoleLine[consoleLen++] = c;
        }
    }
}
#endif


}  // namespace

// The Sidecar follows the host's clock: the host drives BCLK, and every
// wire has one driver in all modes, including the host's loopback test
// (A8BB_SIDECAR_LOOPBACK), so a wired pair is safe either way.
//
// Pins: TX GPIO46, RX GPIO9, BCLK GPIO10, three adjacent pins on a
// DevKitC-1's J1 header (pins 14, 15 and 16: ... 3, 46, 9, 10, 11 ...; check
// a clone's silkscreen). Wiring, host -> Sidecar: GPIO0 (TX) -> GPIO9,
// GPIO18 (RX; was GPIO21, now refresh_ everywhere) <- GPIO46, GPIO48 (BCLK)
// -> GPIO10. Why these:
// - The first rigs used 35/36/37, octal PSRAM pins on an N8R8 module: a
//   Sidecar held in reset held host GPIO21 (also the Atari refresh_ input)
//   low on miner6 board 6. These avoid the octal
//   and flash pins (26-37), USB (19/20), the console UART (43/44), the RGB
//   LED (38/48) and the strapping pins 0, 3 and 45.
// - Main app on this board by mistake: 9 and 10 are address inputs there
//   (never outputs; the bench FAKE_CLOCK setup only pulls them), so neither
//   end fights the host's BCLK or TX. Its GPIO46 drives host GPIO18, an input
//   in every image (FAKE_CLOCK no longer drives it).
// - This app on the host board by mistake: TX lands on a pin only the ESP
//   drives (46 is MPD), and 9 and 10 become inputs on Atari address lines.
//   46 is the only usable output pin with two main-app inputs beside it.
// - 46 is a strapping pin, but with GPIO0 high (a flash boot) it only sets
//   ROM boot logging, and host GPIO18 at the far end at most pulls weakly.
// - BCLK on the outer pin, so only RX runs next to it.
// The RX edge, this end's (-D{MAIN,SIDECAR}_RX_BCLK_INVERT=0 rising, 1
// falling; the top-level CMakeLists.txt): else i2slink's default.
#ifdef SIDECAR_RX_BCLK_INVERT
#define SIDECAR_RX_EDGE ((SIDECAR_RX_BCLK_INVERT) ? I2SLINK_RX_EDGE_FALLING : I2SLINK_RX_EDGE_RISING)
#else
#define SIDECAR_RX_EDGE I2SLINK_RX_EDGE_DEFAULT
#endif
const i2slink_config_t sidecarLinkConfig = {
    .clock = I2SLINK_CLOCK_FOLLOWER,
    .i2s_port = 0,         // I2S_NUM_0
    .bclk_gpio = 10,       // from the host's BCLK (GPIO48)
    .tx_gpio = 46,         // to the host's RX (GPIO18)
    .rx_gpio = 9,          // from the host's TX (GPIO0)
    .rx_edge = SIDECAR_RX_EDGE,
    .sync_timeout_us = 0,  // default: four wire cycles
    .loopback = false,
    // TX frame auto sync: shift our TX until main hears it at bit phase 0,
    // lane 0 (main, the end with the bus loop, doesn't: i2slink.h).
    .tx_auto_sync = true,
    .log = nullptr,   // the Sidecar protocol's (LOG())
};

namespace {
const char *objectName(SidecarObject object)
{
    switch (object) {
    case SidecarObject::Firmware: return "Firmware";
    case SidecarObject::Core: return "Core";
    case SidecarObject::Test: return "Test";
    case SidecarObject::File: return "File";
    case SidecarObject::Config: return "Config";
    }
    return "?";
}

// Fetch an object from the main board (link v2) and report.
void fetchReport(SidecarObject object)
{
    const int64_t start = esp_timer_get_time();
    uint32_t wrong = 0;
    const SidecarFetchResult r = sidecarFetch(service, object,
        [&](uint32_t offset, const uint8_t *data, uint16_t length) {
            if (object == SidecarObject::Test) {
                for (uint16_t i = 0; i < length; ++i)
                    wrong += data[i] != sidecarTestObjectByte(offset + i);
            }
            return true;
        });
    const int ms = static_cast<int>((esp_timer_get_time() - start) / 1000);
    printf("Sidecar fetch %s from main: link %d, status %d, %u of %u bytes, crc %08x, version "
           "%08x, %s%s, %d ms (%.1f kB/s), preempted %u\n", objectName(object), (int)r.link,
           (int)r.status, (unsigned)r.received, (unsigned)r.size, (unsigned)r.crc,
           (unsigned)r.version,
           r.consistent && (r.crcMatches || object == SidecarObject::Core) ? "OK" : "INCONSISTENT",
           object == SidecarObject::Test ? (wrong ? ", PATTERN WRONG" : ", pattern ok") : "", ms,
           ms ? r.received / 1.024 / ms : 0.0, (unsigned)service.preempted());
}
}  // namespace

namespace {
// Main's last fetched core dump, gzipped (an ESP-IDF core dump image inside:
// boot.sh -sc pulls it out of a dump of this spiffs, tools/spiffs_extract.py,
// gunzips it and decodes it against main's ELF). One file, the latest, named
// by its token, so "already fetched" is a name check: core/main-<token>.core.gz.
// A new crash replaces it. Another storage (an SD card) is another prefix.
constexpr const char *kCoreDir = "/spiffs";
constexpr const char *kCorePrefix = "core/main-";      // names as SPIFFS lists them
constexpr const char *kCoreSuffix = ".core.gz";
constexpr const char *kMainCoreTmpPath = "/spiffs/core/main.core.gz.tmp";
constexpr size_t kCoreWriteBuf = 32768;   // the writer's stdio buffer (PSRAM, kept)

std::string corePath(uint32_t token)
{
    char name[64];
    snprintf(name, sizeof(name), "%s/%s%08x%s", kCoreDir, kCorePrefix, (unsigned)token, kCoreSuffix);
    return name;
}

// The stored core's token (from its name: the first 4 bytes, little endian,
// of the SHA-256 IDF keeps in a core dump's last 32 bytes, the same token
// main's boot report carries as coreVersion). A core main reports with the
// same token is one already fetched. 0: none. remove: delete every stored
// one instead (before a new fetch).
uint32_t storedCoreToken(bool remove = false)
{
    uint32_t v = 0;
    DIR *dir = opendir(kCoreDir);
    if (!dir) return 0;
    const size_t pre = strlen(kCorePrefix), suf = strlen(kCoreSuffix);
    std::vector<std::string> found;
    while (const dirent *e = readdir(dir)) {
        const size_t n = strlen(e->d_name);
        if (n == pre + 8 + suf && strncmp(e->d_name, kCorePrefix, pre) == 0 &&
            strcmp(e->d_name + pre + 8, kCoreSuffix) == 0) {
            found.push_back(e->d_name);
        }
    }
    closedir(dir);
    for (const std::string &name : found) {
        if (remove) {
            ::remove((std::string(kCoreDir) + "/" + name).c_str());
        } else {
            v = static_cast<uint32_t>(strtoul(name.substr(pre, 8).c_str(), nullptr, 16));
        }
    }
    return v;
}

#ifndef CSIM
// The core writer: a task on core 0 that gzips the fetched bytes and writes
// them, while the fetch (core 1) carries on. Chunks go through two queues of
// buffer pointers (free, full); a full writer holds the fetch back. Deflate
// is the ROM's miniz (tdefl: greedy, 16 probes: fast, and core dumps are
// mostly zeros), its state in PSRAM. The gzip stream: a 10-byte header, raw
// deflate, crc32 and length.
struct CoreChunk {
    uint16_t length;   // kChunkEnd: the end of the stream
    uint8_t data[ReadChunkResponse::kDataBytes];
};
constexpr uint16_t kChunkEnd = 0xffff;
constexpr int kCoreChunks = 64;
struct CoreWriter {
    QueueHandle_t freeQ = nullptr, fullQ = nullptr;
    SemaphoreHandle_t done = nullptr;
    CoreChunk *chunks = nullptr;
    tdefl_compressor *deflate = nullptr;
    char *buf = nullptr;
    // One job's state, set by fetchCore() before the first chunk.
    FILE *out = nullptr;
    bool ok = false;
    uint32_t crc = 0, inBytes = 0, outBytes = 0;
    int64_t deflateUs = 0, writeUs = 0;
} writer;

mz_bool corePut(const void *data, int length, void *)
{
    const int64_t t0 = esp_timer_get_time();
    const bool ok = fwrite(data, 1, length, writer.out) == static_cast<size_t>(length);
    writer.writeUs += esp_timer_get_time() - t0;
    writer.outBytes += length;
    writer.ok = writer.ok && ok;
    return ok;
}

void coreWriterTask(void *)
{
    for (;;) {
        CoreChunk *c;
        xQueueReceive(writer.fullQ, &c, portMAX_DELAY);
        if (c->length == kChunkEnd) {
            const int64_t t0 = esp_timer_get_time();
            const int64_t w0 = writer.writeUs;
            writer.ok = tdefl_compress_buffer(writer.deflate, nullptr, 0, TDEFL_FINISH) ==
                            TDEFL_STATUS_DONE && writer.ok;
            writer.deflateUs += esp_timer_get_time() - t0 - (writer.writeUs - w0);
            uint8_t trailer[8];
            memcpy(trailer, &writer.crc, 4);
            memcpy(trailer + 4, &writer.inBytes, 4);
            corePut(trailer, sizeof(trailer), nullptr);
            xQueueSend(writer.freeQ, &c, portMAX_DELAY);
            xSemaphoreGive(writer.done);
            continue;
        }
        if (writer.ok) {
            writer.crc = static_cast<uint32_t>(mz_crc32(writer.crc, c->data, c->length));
            writer.inBytes += c->length;
            const int64_t t0 = esp_timer_get_time();
            const int64_t w0 = writer.writeUs;
            writer.ok = tdefl_compress_buffer(writer.deflate, c->data, c->length, TDEFL_NO_FLUSH) ==
                        TDEFL_STATUS_OKAY && writer.ok;
            writer.deflateUs += esp_timer_get_time() - t0 - (writer.writeUs - w0);
        }
        xQueueSend(writer.freeQ, &c, portMAX_DELAY);
    }
}

bool coreWriterInit()
{
    if (writer.fullQ) return true;
    writer.chunks = static_cast<CoreChunk *>(malloc(sizeof(CoreChunk) * kCoreChunks));
    writer.deflate = static_cast<tdefl_compressor *>(
        heap_caps_malloc(sizeof(tdefl_compressor), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    writer.buf = static_cast<char *>(malloc(kCoreWriteBuf));
    writer.freeQ = xQueueCreate(kCoreChunks, sizeof(CoreChunk *));
    writer.fullQ = xQueueCreate(kCoreChunks, sizeof(CoreChunk *));
    writer.done = xSemaphoreCreateBinary();
    if (!writer.chunks || !writer.deflate || !writer.buf || !writer.freeQ || !writer.fullQ ||
        !writer.done) {
        printf("Sidecar: core writer: out of memory\n");
        return false;
    }
    for (int k = 0; k < kCoreChunks; ++k) {
        CoreChunk *c = &writer.chunks[k];
        xQueueSend(writer.freeQ, &c, 0);
    }
    // Core 0, above the bus sampler (which sleeps while main is in
    // diagnostic mode, as it is for any core fetch); the service loop has
    // core 1 to itself.
    // 16 KB of stack: the ROM's deflate (Huffman table building) plus the
    // SPIFFS write path under it overflowed 4 KB.
    xTaskCreatePinnedToCore(coreWriterTask, "corewriter", 16384, nullptr, tskIDLE_PRIORITY + 3,
                            nullptr, 0);
    return true;
}

#endif  // CSIM

// Fetch main's core dump (main must be in diagnostic mode: it only serves
// Core there) and check it: all of it, the same token before and after, and
// the SHA-256 IDF stored in its last 32 bytes (over everything before them)
// recomputed here on the raw bytes. Store: gzipped by the writer task to a
// temporary file, renamed to core/main-<token>.core.gz only once it all
// checks out.
// sink: what's done with the bytes. Store (the default): hash and write;
// Hash, Null: for measuring (console "fetch core hash|null"), the files
// untouched. The timings split the fetch: the hash; the writer's deflate
// and writes (on core 0, overlapping the fetch); the wait for the writer
// (queue full, or its finish); and the rest, which is the link round trips
// and main's flash reads (the Test object, from main's RAM, is the link
// alone).
enum class CoreSink : uint8_t { Store, Hash, Null };
struct CoreFetch {
    SidecarFetchResult r;
    bool shaOk = false;
    bool stored = false;
    std::string path;   // stored: where
    int ms = 0;
    int64_t hashUs = 0, waitUs = 0, deflateUs = 0, writeUs = 0;
    uint32_t chunks = 0, gzBytes = 0;
};
CoreFetch fetchCore(CoreSink sink = CoreSink::Store)
{
    CoreFetch f;
    const int64_t start = esp_timer_get_time();
#ifndef CSIM
    const bool hash = sink != CoreSink::Null;
    bool store = sink == CoreSink::Store && coreWriterInit();
    if (store) {
        // The old one goes first: two full dumps needn't fit at once, and
        // it's been bundled, or is stale.
        remove(kMainCoreTmpPath);
        storedCoreToken(true);
        writer.out = fopen(kMainCoreTmpPath, "wb");
        if (!writer.out) {
            printf("Sidecar: can't create %s (errno %d); fetching without storing\n",
                   kMainCoreTmpPath, errno);
            store = false;
        } else {
            setvbuf(writer.out, writer.buf, _IOFBF, kCoreWriteBuf);
            writer.ok = true;
            writer.crc = writer.inBytes = writer.outBytes = 0;
            writer.deflateUs = writer.writeUs = 0;
            tdefl_init(writer.deflate, corePut, nullptr, 16 | TDEFL_GREEDY_PARSING_FLAG);
            static const uint8_t header[10] = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 3};
            corePut(header, sizeof(header), nullptr);
        }
    }
    psa_crypto_init();
    psa_hash_operation_t sha = PSA_HASH_OPERATION_INIT;
    psa_hash_setup(&sha, PSA_ALG_SHA_256);
    // The last 32 bytes seen so far: at the end, the stored SHA-256. Bytes
    // that fall out of it feed the hash (the sink doesn't know the size).
    uint8_t tail[32];
    uint32_t tailLen = 0;
    uint32_t total = 0;
#endif
    f.r = sidecarFetch(service, SidecarObject::Core,
        [&](uint32_t offset, const uint8_t *data, uint16_t length) {
#ifndef CSIM
            ++f.chunks;
            total = offset + length;
            if (hash) {
                const int64_t t0 = esp_timer_get_time();
                uint8_t joined[sizeof(tail) + ReadChunkResponse::kDataBytes];
                memcpy(joined, tail, tailLen);
                memcpy(joined + tailLen, data, length);
                const uint32_t n = tailLen + length;
                const uint32_t keep = std::min<uint32_t>(n, sizeof(tail));
                if (n > keep) psa_hash_update(&sha, joined, n - keep);
                memcpy(tail, joined + n - keep, keep);
                tailLen = keep;
                f.hashUs += esp_timer_get_time() - t0;
            }
            if (store) {
                const int64_t t0 = esp_timer_get_time();
                CoreChunk *c;
                xQueueReceive(writer.freeQ, &c, portMAX_DELAY);   // the writer's backpressure
                f.waitUs += esp_timer_get_time() - t0;
                c->length = length;
                memcpy(c->data, data, length);
                xQueueSend(writer.fullQ, &c, portMAX_DELAY);
            }
#else
            (void)offset; (void)data; (void)length;
#endif
            return true;
        });
#ifndef CSIM
    uint8_t computed[32];
    size_t computedLen = 0;
    f.shaOk = psa_hash_finish(&sha, computed, sizeof(computed), &computedLen) == PSA_SUCCESS &&
              hash && total > sizeof(tail) && tailLen == sizeof(tail) &&
              memcmp(computed, tail, sizeof(tail)) == 0;
    if (store) {
        const int64_t t0 = esp_timer_get_time();
        CoreChunk *c;
        xQueueReceive(writer.freeQ, &c, portMAX_DELAY);
        c->length = kChunkEnd;
        xQueueSend(writer.fullQ, &c, portMAX_DELAY);
        xSemaphoreTake(writer.done, portMAX_DELAY);
        const int64_t c0 = esp_timer_get_time();
        const bool closed = fclose(writer.out) == 0;
        writer.writeUs += esp_timer_get_time() - c0;
        writer.out = nullptr;
        f.waitUs += esp_timer_get_time() - t0;
        f.deflateUs = writer.deflateUs;
        f.writeUs = writer.writeUs;
        f.gzBytes = writer.outBytes;
        const bool fetched = f.r.link == SidecarResult::Ok && f.r.status == SidecarReadStatus::Ok &&
                             f.r.consistent && f.shaOk;
        if (writer.ok && closed && fetched) {
            f.path = corePath(f.r.version);
            f.stored = rename(kMainCoreTmpPath, f.path.c_str()) == 0;
        }
        if (!f.stored) {
            remove(kMainCoreTmpPath);
        }
    }
#endif
    f.ms = static_cast<int>((esp_timer_get_time() - start) / 1000);
    return f;
}

// Where a core fetch's time went (see CoreFetch).
void printCoreFetchTiming(const char *what, const CoreFetch &f)
{
    const int hashMs = static_cast<int>(f.hashUs / 1000), waitMs = static_cast<int>(f.waitUs / 1000);
    const int rest = f.ms - hashMs - waitMs;
    printf("Sidecar: %s timing: %u bytes in %u chunks, %d ms (%.1f kB/s): hash %d ms, waiting for "
           "the writer %d ms, link + main %d ms (%.2f ms/chunk)", what, (unsigned)f.r.received,
           (unsigned)f.chunks, f.ms, f.ms ? f.r.received / 1.024 / f.ms : 0.0, hashMs, waitMs, rest,
           f.chunks ? double(rest) / f.chunks : 0.0);
    if (f.gzBytes) {
        printf("; writer (core 0): deflate %d ms, write %d ms, gzip %u bytes (%.1fx)",
               static_cast<int>(f.deflateUs / 1000), static_cast<int>(f.writeUs / 1000),
               (unsigned)f.gzBytes, f.gzBytes ? double(f.r.received) / f.gzBytes : 0.0);
    }
    printf("\n");
}

// Console "corehold on": a new core dump in main's boot report puts main in
// diagnostic mode as usual, but isn't fetched or erased, so "fetch core
// [hash|null]" can fetch it as often as wanted. Off at boot.
bool coreHold = false;

// The Sidecar after a core fetch: it reports and stops serving (sidecarAppPoll()
// keeps only the console), and main stays in diagnostic mode, until someone
// resets them. A runner (boot.sh) sees the crash and bundles the core dump.
bool halted = false;
// A new start ("reset", "reboot", "update"): someone is running main again,
// so serving resumes. Without it a Sidecar halted by one failed run stayed
// halted through the next: boot.sh -net never resets it (as -sc does over
// USB), and its next update waited forever for polls that never ran
// (2026-11-29, .3).
static void resumeFromHalt(const char *why)
{
    if (!halted) return;
    halted = false;
    printf("Sidecar: serving again (halted since the last run's DONE): %s\n", why);
}

// After main's boot report (the reply already went out, with
// bootReplyFlags). A new core dump: main is entering diagnostic mode (the
// bus never attached; the Atari, which ran on a garbage bus through the
// panic and reboot, is now simply unserved; the planned hardware holds its
// reset too): fetch the core, then halt. FetchFirmware: main pulls the
// Firmware object itself; this side just serves it.
void handleBootReport()
{
    const SidecarBootStatusBody &s = bootStatus;
    mainBootSeen = true;
    const bool afterSilence = silenceResetPending;
    silenceResetPending = false;
    // Main's link watchdog: watch a normal boot's run.
    mainWatchArmed = !(bootReplyFlags & static_cast<uint8_t>(SidecarDiagnosticFlag::Diagnostic));
    lastMainCommandUs = esp_timer_get_time();
    bootExpectedAtUs = bootReplyFlags == 0 ? lastMainCommandUs + kBootExpectedUs : 0;
    if (bootReplyFlags == 0) {
        mainRunStartUs = lastMainCommandUs;   // a run starts: printDone()'s time
        if (diskSnapshotHeld) {   // a failure without the Sidecar's DONE (-DEXIT_COREDUMP=0)
            printf("DISK_SNAPSHOT dropped (%s): main booted normally\n", diskSnapshotWhy);
            diskSnapshotFree();
        }
        diskSnapshotPending = false;
    }
    printf("Sidecar: main booted: git %s, reset reason %d, flags %02x (%s%s%s), core %u bytes "
           "%08x, app %08x; replied diagnostic %02x\n",
           s.git, s.resetReason, s.flags,
           s.flags & static_cast<uint8_t>(SidecarBootFlag::CorePartition) ? "core partition" : "",
           s.flags & static_cast<uint8_t>(SidecarBootFlag::CorePresent) ? ", core present" : "",
           s.flags & static_cast<uint8_t>(SidecarBootFlag::OtaSlot) ? ", ota slot" : "",
           (unsigned)s.coreSize, (unsigned)s.coreVersion, (unsigned)s.appVersion, bootReplyFlags);
    // The update decision (boot.sh -sc waits for these lines).
    switch (mainUpdate) {
    case MainUpdate::None:
        printf("Sidecar: main app %08x; no app staged in %s\n", (unsigned)s.appVersion,
               service.firmwarePath.c_str());
        break;
    case MainUpdate::Current:
        printf("Sidecar: main app %08x is the staged app: current\n", (unsigned)s.appVersion);
        break;
    case MainUpdate::Updating:
        printf("Sidecar: main app %08x, staged %08x: updating main by OTA\n",
               (unsigned)s.appVersion, (unsigned)stagedApp);
        break;
    case MainUpdate::Failed:
        printf("Sidecar: MAIN_UPDATE_FAILED: main app %08x, staged %08x: the OTA asked for "
               "didn't take; not retrying (restage, or restart the Sidecar); main boots its app\n",
               (unsigned)s.appVersion, (unsigned)stagedApp);
        break;
    case MainUpdate::NoSlot:
        printf("Sidecar: MAIN_UPDATE_FAILED: main app %08x, staged %08x: main has no OTA slot "
               "(ota_1); update it by hand\n", (unsigned)s.appVersion, (unsigned)stagedApp);
        break;
    case MainUpdate::Deferred:
        printf("Sidecar: main app %08x, staged %08x: a new core dump first; the update on a "
               "later boot\n", (unsigned)s.appVersion, (unsigned)stagedApp);
        break;
    }
    firmwareWatch = mainUpdate == MainUpdate::Updating;
    firmwareChunkAtUs = esp_timer_get_time();
    if (updateJob.phase == UpdateJob::Phase::Main) {
        if (s.appVersion == updateJob.mainToken) {
            printf("UPDATE: main runs the new app %08x\n", (unsigned)s.appVersion);
            dropStaleStagedApp(s.appVersion);
            if (updateJob.selfSrc.empty()) {
                printf("UPDATE_DONE: main %08x\n", (unsigned)s.appVersion);
                updateJob.phase = UpdateJob::Phase::Idle;
            } else {
                updateJob.phase = UpdateJob::Phase::Self;
                updateJob.selfNow = true;
            }
        } else if (mainUpdate == MainUpdate::Failed || mainUpdate == MainUpdate::NoSlot) {
            printf("UPDATE_FAILED: main's OTA didn't take (main runs %08x, staged %08x); the Sidecar not "
                   "updated\n", (unsigned)s.appVersion, (unsigned)updateJob.mainToken);
            updateJob.phase = UpdateJob::Phase::Idle;
        }
    }
    if (bootReplyFlags & static_cast<uint8_t>(SidecarDiagnosticFlag::FetchFirmware)) {
        printf("Sidecar: main will fetch and install Firmware (OTA); serving it\n");
        return;   // a core fetch would collide with main's fetch; it can wait for the next boot
    }
    if (afterSilence) {
        if (bootCoreNew) {
            printf("Sidecar: main was silent for %d s; reset, it reports a core dump: fetching it\n", silenceSec);
        } else {
            printDone(kDoneMainSilent, "main silent for %d s on the link; reset, no core dump; left in "
                      "diagnostic mode", silenceSec);
            halted = true;
            return;
        }
    }
    if (!bootCoreNew) {
        return;
    }
    if (kEraseCore) {
        printf("Sidecar: ERASE_CORE: main's core dump %08x (%u bytes) isn't fetched; erasing it\n",
               (unsigned)s.coreVersion, (unsigned)s.coreSize);
        // As sidecarFetch() does: short tries, serving main's own commands
        // between them (a main just in diagnostic mode is sending its log
        // lines: Preempted), within 30 s. One 30 s try timed out (a24
        // carrier, 2026-11-21). A try whose answer was lost may still have
        // erased it: a later one then finds none (Unavailable), which counts.
        SidecarEraseStatus st = SidecarEraseStatus::Unavailable;
        SidecarResult r = SidecarResult::Timeout;
        bool tried = false;
        const int64_t t0 = esp_timer_get_time();
        while (esp_timer_get_time() - t0 < 30000000) {
            r = service.eraseCore(s.coreVersion, &st, 500000);
            if (r == SidecarResult::Ok) {
                if (st == SidecarEraseStatus::Unavailable && tried) st = SidecarEraseStatus::Erased;
                break;
            }
            if (r == SidecarResult::Preempted) {
                service.serviceOnce();
            } else {
                tried = true;   // sent; its answer didn't come back
            }
        }
        if (r == SidecarResult::Ok && st == SidecarEraseStatus::Erased) {
            printf("Sidecar: ERASE_CORE: erased in main's flash; resetting main\n");
            fflush(stdout);
            mainReset::reset();
            return;
        }
        printf("SIDECAR HALT: ERASE_CORE: EraseCore %08x failed: link %d, status %d; main left in "
               "diagnostic mode\n", (unsigned)s.coreVersion, (int)r, (int)st);
        printDone(kDoneEraseCoreFailed, "ERASE_CORE failed");
        halted = true;
        return;
    }
    if (coreHold) {
        printf("Sidecar: new core dump %08x (%u bytes) held (corehold on): main is in diagnostic "
               "mode; \"fetch core [hash|null]\" fetches it\n", (unsigned)s.coreVersion,
               (unsigned)s.coreSize);
        return;
    }
    printf("Sidecar: new core dump %08x: main just crashed; it's in diagnostic mode; fetching\n",
           (unsigned)s.coreVersion);
    CoreFetch f = fetchCore();
    // Read whole and consistent, but its SHA-256 doesn't check out: once
    // more, in case the transfer garbled it; the same again means the dump
    // itself is bad (or not a dump: stale flash in a coredump partition that
    // moved). Then it's erased like a good one, or every boot would stop
    // here.
    const auto readWhole = [&](const CoreFetch &c) {
        return c.r.link == SidecarResult::Ok && c.r.status == SidecarReadStatus::Ok &&
               c.r.consistent && c.r.version == s.coreVersion;
    };
    bool corrupt = false;
    if (readWhole(f) && !f.shaOk) {
        printf("Sidecar: core dump %08x: SHA-256 doesn't check out; fetching it again\n",
               (unsigned)s.coreVersion);
        f = fetchCore();
        corrupt = readWhole(f) && !f.shaOk;
    }
    const bool ok = readWhole(f) && f.shaOk;
    printCoreFetchTiming("core fetch", f);
    printf("Sidecar: core dump %08x: %u of %u bytes, %s, sha %s, %s, %d ms (%.1f kB/s)\n",
           (unsigned)f.r.version, (unsigned)f.r.received, (unsigned)f.r.size,
           f.r.consistent ? "consistent" : "INCONSISTENT", f.shaOk ? "ok" : "BAD",
           f.stored ? f.path.c_str() : "NOT STORED", f.ms,
           f.ms ? f.r.received / 1.024 / f.ms : 0.0);
    // Stored and verified: have main erase it, so its next boot report shows
    // no core dump (one in main's flash is one not yet fetched). Risk,
    // accepted for now (TODO.md): the copy here is then the only one
    // until boot.sh has pulled it out of this spiffs and bundled it.
    if ((ok && f.stored) || corrupt) {
        const int64_t t0 = esp_timer_get_time();
        SidecarEraseStatus st = SidecarEraseStatus::Unavailable;
        const SidecarResult r = service.eraseCore(s.coreVersion, &st, 30000000);
        printf("Sidecar: EraseCore %08x: link %d, status %d (%s), %d ms\n", (unsigned)s.coreVersion,
               (int)r, (int)st,
               r != SidecarResult::Ok ? "no answer" :
               st == SidecarEraseStatus::Erased ? "erased in main's flash" :
               st == SidecarEraseStatus::OtherCore ? "main holds another core dump: left alone" :
               st == SidecarEraseStatus::Unavailable ? "main has none, or isn't in diagnostic mode" :
               "erase failed",
               static_cast<int>((esp_timer_get_time() - t0) / 1000));
    }
    printf("SIDECAR HALT: main crashed (reset reason %d, git %s); core dump %08x %s; main left "
           "in diagnostic mode; reset both to continue\n",
           s.resetReason, s.git, (unsigned)s.coreVersion,
           ok && f.stored ? "fetched, verified and stored" :
           corrupt        ? "CORRUPT (its SHA-256 fails twice), erased" : "FETCH FAILED");
    // For the runner (boot.sh -sc): the core to pull out of this spiffs (a
    // dump of it, tools/spiffs_extract.py), then the end of the run.
    if (ok && f.stored) {
        printf("COREFILE_AVAILABLE main %s %u %08x\n", f.path.c_str(), (unsigned)f.r.received,
               (unsigned)s.coreVersion);
    } else if (corrupt) {
        printf("COREFILE_CORRUPT main %08x %u\n", (unsigned)s.coreVersion, (unsigned)f.r.received);
    } else {
        printf("COREFILE_FETCH_FAILED main %08x\n", (unsigned)s.coreVersion);
    }
    printDone(kDoneMainCrashed, "main crashed");
    halted = true;
}
}  // namespace

namespace {
// Lock-break stress test (bench): break this side's receive lock tens of
// times a second and time the resync, through one read path:
//   peek  i2slink_peek() in a loop (the fail-fast one-look read)
//   read  i2slink_read(..., 0) in a loop
//   hint  i2slink_read(..., 0) only after a true i2slink_hint(): the
//         service loop's path
// Breaks alternate: a stale lock (still marked locked, at a wrong bit
// phase/lane/marker, as after a peer's clock restart) and a dropped one.
// The wire is untouched, so the right lock is the one before the break: a
// recovery is the link locked there again; a false lock is any NEW frame
// returned with the lock anywhere else. Between breaks (a 50 ms period) the
// link is serviced normally, so main's SIO through the Sidecar keeps going;
// the frame on the wire is offered again first (i2slink_test_redeliver()),
// since the stress loop's own reads bypass the protocol.
// "lockstress align": stress the TX alignment instead (the Sidecar's TX
// shift moved to a random value every 50 ms; main's lock breaks, it relocks
// and reports, and the Sidecar realigns). A recovery is a report of a newer
// generation than the one before the scramble, at phase 0, lane 0; main
// relocks only when it next looks at the link, so SIO traffic paces it: a
// round in which main did no SIO and never recovered counts as idle, not as
// a timeout.
void alignStress(int seconds)
{
    i2slink_t *link = service.link();
    i2slink_stats_t s0;
    i2slink_stats(link, &s0);
    printf("lockstress align %d s: TX shift %u, peer report %08x\n", seconds, (unsigned)s0.tx_shift,
           (unsigned)s0.peer_report);
    const int64_t end = esp_timer_get_time() + (int64_t)seconds * 1000000;
    int64_t nextReport = esp_timer_get_time() + 10000000;
    uint32_t seed = esp_random();
    uint32_t breaks = 0, recovered = 0, timeouts = 0, idle = 0, unaligned = 0;
    int64_t sumUs = 0, maxUs = 0;
    auto report = [&](const char *what) {
        i2slink_stats_t s;
        i2slink_stats(link, &s);
        printf("lockstress align %s: breaks %u, recovered %u, timeouts %u, idle %u, unaligned reports %u, "
               "recovery mean %lld us max %lld us, realigns %u, sio %u\n",
               what, (unsigned)breaks, (unsigned)recovered, (unsigned)timeouts, (unsigned)idle,
               (unsigned)unaligned,
               recovered ? (long long)(sumUs / recovered) : 0LL, (long long)maxUs,
               (unsigned)(s.realigns - s0.realigns), (unsigned)counts.sio);
    };
    // The last rounds, printed with a timeout: report before, shift before
    // and after the scramble, the report and shift at the end, outcome.
    struct Round { uint32_t before, shift0, shift1, after, shiftEnd; char outcome; };
    Round history[4] = {};
    while (esp_timer_get_time() < end) {
        i2slink_stats_t sb;
        i2slink_stats(link, &sb);
        uint32_t delay0 = 0, gen0 = 0x100;
        i2slink_report_decode(sb.peer_report, &delay0, &gen0);
        i2slink_test_shift_tx(link, seed++);
        Round &round = history[breaks % 4];
        {
            i2slink_stats_t s1;
            i2slink_stats(link, &s1);
            round = {sb.peer_report, sb.tx_shift, s1.tx_shift, 0, 0, '?'};
        }
        ++breaks;
        const int64_t t0 = esp_timer_get_time();
        const uint32_t sio0 = counts.sio;
        bool ok = false;
        uint32_t lastGen = gen0;
        while (esp_timer_get_time() - t0 < 2000000) {
            service.service();
            printMainOut();
            i2slink_stats_t s;
            i2slink_stats(link, &s);
            uint32_t delay, gen;
            if (i2slink_report_decode(s.peer_report, &delay, &gen) && gen != lastGen) {
                lastGen = gen;
                if (delay != 0xFFFFU && delay % 16U == 0U) {
                    ok = true;
                    break;
                }
                ++unaligned;   // main's first relock, before the realign
            }
        }
        const int64_t dt = esp_timer_get_time() - t0;
        {
            i2slink_stats_t s1;
            i2slink_stats(link, &s1);
            round.after = s1.peer_report;
            round.shiftEnd = s1.tx_shift;
            round.outcome = ok ? 'R' : counts.sio - sio0 < 2 ? 'I' : 'T';
        }
        if (ok) {
            ++recovered;
            sumUs += dt;
            maxUs = std::max(maxUs, dt);
        } else if (counts.sio - sio0 < 2) {
            ++idle;   // main never looked at the link: no relock to report
        } else {
            ++timeouts;
            i2slink_stats_t s;
            i2slink_stats(link, &s);
            printf("lockstress align TIMEOUT #%u: TX shift %u, peer report %08x (before %08x); in the "
                   "round: sio %u, reads new %u, windows %u, framing %u, locks %u, realigns %u, hints %u\n",
                   (unsigned)timeouts, (unsigned)s.tx_shift, (unsigned)s.peer_report, (unsigned)sb.peer_report,
                   (unsigned)(counts.sio - sio0), (unsigned)(s.reads_new - sb.reads_new),
                   (unsigned)(s.windows - sb.windows), (unsigned)(s.framing - sb.framing),
                   (unsigned)(s.locks - sb.locks), (unsigned)(s.realigns - sb.realigns),
                   (unsigned)(s.hints_true - sb.hints_true));
            for (uint32_t k = breaks >= 4 ? breaks - 4 : 0; k < breaks; ++k) {
                const Round &h = history[k % 4];
                printf("  round %u %c: report %08x shift %u -> scrambled %u -> report %08x shift %u\n",
                       (unsigned)k + 1, h.outcome, (unsigned)h.before, (unsigned)h.shift0, (unsigned)h.shift1,
                       (unsigned)h.after, (unsigned)h.shiftEnd);
            }
        }
        while (esp_timer_get_time() - t0 < 50000) {
            service.service();
            printMainOut();
        }
        if (esp_timer_get_time() >= nextReport) {
            nextReport += 10000000;
            report("so far");
        }
    }
    report("DONE");
}

void lockStress(const char *mode, int seconds)
{
    if (strcmp(mode, "align") == 0) {
        alignStress(seconds);
        return;
    }
    i2slink_t *link = service.link();
    const int path = strcmp(mode, "peek") == 0 ? 0 : strcmp(mode, "read") == 0 ? 1 : 2;
    static uint8_t buf[I2SLINK_PAYLOAD_BYTES];
    uint8_t gp = 0, gl = 0, p, l;
    uint16_t gm = 0, m;
    int64_t t = esp_timer_get_time();
    while (!i2slink_test_lock(link, &gp, &gl, &gm) && esp_timer_get_time() - t < 2000000) {
        i2slink_read(link, buf, nullptr, 1000);
    }
    if (!i2slink_test_lock(link, &gp, &gl, &gm)) {
        printf("lockstress: no lock to start from\n");
        return;
    }
    i2slink_stats_t s0;
    i2slink_stats(link, &s0);
    printf("lockstress %s %d s: good lock phase %u lane %u marker %u\n", mode, seconds, gp, gl, gm);
    const int64_t end = esp_timer_get_time() + (int64_t)seconds * 1000000;
    int64_t nextReport = esp_timer_get_time() + 10000000;
    uint32_t seed = esp_random();
    uint32_t breaks = 0, recovered = 0, timeouts = 0, falseLocks = 0, calls = 0;
    int64_t sumUs = 0, maxUs = 0;
    auto report = [&](const char *what) {
        i2slink_stats_t s;
        i2slink_stats(link, &s);
        printf("lockstress %s %s: breaks %u, recovered %u, timeouts %u, FALSE LOCKS %u, recovery mean %lld us "
               "max %lld us, reads/recovery %.1f, locks %u (fallback %u), framing %u, sio %u\n",
               mode, what, (unsigned)breaks, (unsigned)recovered, (unsigned)timeouts, (unsigned)falseLocks,
               recovered ? (long long)(sumUs / recovered) : 0LL, (long long)maxUs,
               breaks ? (double)calls / breaks : 0.0, (unsigned)(s.locks - s0.locks),
               (unsigned)(s.locks_fallback - s0.locks_fallback), (unsigned)(s.framing - s0.framing),
               (unsigned)counts.sio);
    };
    uint32_t dumps = 0;   // timeouts reported in full (the rest only counted)
    while (esp_timer_get_time() < end) {
        const bool stale = (breaks & 1U) == 0;
        const uint32_t breakSeed = seed++;
        i2slink_test_break_lock(link, breakSeed, stale);
        ++breaks;
        uint8_t bp, bl;
        uint16_t bm;
        i2slink_test_lock(link, &bp, &bl, &bm);   // the planted wrong lock
        i2slink_stats_t sb;
        i2slink_stats(link, &sb);
        uint32_t byStatus[8] = {};                // reads by i2slink_status_t, this attempt
        uint32_t skipped = 0;                     // hint path: hint() false, no read
        const int64_t t0 = esp_timer_get_time();
        bool ok = false;
        while (esp_timer_get_time() - t0 < 200000) {
            i2slink_status_t st = I2SLINK_TIMEOUT;
            ++calls;
            if (path == 0) {
                st = i2slink_peek(link, buf, nullptr);
                ++byStatus[st & 7];
            } else if (path == 1 || i2slink_hint(link)) {
                st = i2slink_read(link, buf, nullptr, 0);
                ++byStatus[st & 7];
            } else {
                ++skipped;
            }
            const bool locked = i2slink_test_lock(link, &p, &l, &m);
            const bool right = locked && p == gp && l == gl && m == gm;
            if (st == I2SLINK_NEW && !right) {
                ++falseLocks;
            }
            if (right) {
                ok = true;
                break;
            }
        }
        const int64_t dt = esp_timer_get_time() - t0;
        // Frames the loop above read never reached the protocol layer (an
        // unacked command would stall main for good): offer the current one
        // again to the service calls below.
        i2slink_test_redeliver(link);
        if (ok) {
            ++recovered;
            sumUs += dt;
            maxUs = std::max(maxUs, dt);
        } else {
            ++timeouts;
            if (dumps < 5) {
                ++dumps;
                uint8_t fp, fl;
                uint16_t fm;
                const bool flocked = i2slink_test_lock(link, &fp, &fl, &fm);
                i2slink_stats_t sa;
                i2slink_stats(link, &sa);
                printf("lockstress %s TIMEOUT #%u (break %u, seed %08x): %s break to phase %u lane %u "
                       "marker %u (right: %u %u %u); after 200 ms %s phase %u lane %u marker %u\n",
                       mode, (unsigned)timeouts, (unsigned)breaks, (unsigned)breakSeed,
                       stale ? "STALE" : "DROPPED", bp, bl, bm, gp, gl, gm,
                       flocked ? "locked" : "unlocked", fp, fl, fm);
                printf("  reads: new %u timeout %u torn %u crc %u nolock %u stalled %u; hint false %u | "
                       "deltas: locks %u framing %u windows %u late %u tripped %u torn %u stale %u crc %u "
                       "peeks %u peeks_torn %u\n",
                       (unsigned)byStatus[I2SLINK_NEW], (unsigned)byStatus[I2SLINK_TIMEOUT],
                       (unsigned)byStatus[I2SLINK_TORN], (unsigned)byStatus[I2SLINK_CRC],
                       (unsigned)byStatus[I2SLINK_NO_LOCK], (unsigned)byStatus[I2SLINK_STALLED],
                       (unsigned)skipped, (unsigned)(sa.locks - sb.locks), (unsigned)(sa.framing - sb.framing),
                       (unsigned)(sa.windows - sb.windows), (unsigned)(sa.late - sb.late),
                       (unsigned)(sa.tripped - sb.tripped), (unsigned)(sa.torn - sb.torn),
                       (unsigned)(sa.stale - sb.stale), (unsigned)(sa.crc_errors - sb.crc_errors),
                       (unsigned)(sa.peeks - sb.peeks), (unsigned)(sa.peeks_torn - sb.peeks_torn));
                i2slink_test_dump(link, "lockstress");
                fflush(stdout);
            }
            // Get back to the right lock for the next round: drop it and read.
            i2slink_test_break_lock(link, seed++, false);
            const int64_t t1 = esp_timer_get_time();
            while (esp_timer_get_time() - t1 < 1000000) {
                i2slink_read(link, buf, nullptr, 1000);
                if (i2slink_test_lock(link, &p, &l, &m) && p == gp && l == gl && m == gm) break;
            }
        }
        while (esp_timer_get_time() - t0 < 50000) {
            service.service();
            printMainOut();   // main's LOG() text (SerialOut) keeps coming meanwhile
        }
        if (esp_timer_get_time() >= nextReport) {
            nextReport += 10000000;
            report("so far");
        }
    }
    report("DONE");
}

// Console "cp <src> <dst>": copy a file between VFS paths (/spiffs, /sd),
// e.g. a disk image from the spiffs to the SD card. Overwrites dst.
bool copyFile(const char *src, const char *dst)
{
    FILE *in = fopen(src, "rb");
    if (!in) {
        printf("Sidecar: cp: can't open %s\n", src);
        return false;
    }
    FILE *out = fopen(dst, "wb");
    if (!out) {
        printf("Sidecar: cp: can't create %s\n", dst);
        fclose(in);
        return false;
    }
    constexpr size_t kChunk = 32 * 1024;
    std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[kChunk]);
    const int64_t start = esp_timer_get_time();
    size_t total = 0;
    bool ok = buf != nullptr;
    while (ok) {
        const size_t n = fread(buf.get(), 1, kChunk, in);
        if (n == 0) {
            ok = !ferror(in);
            break;
        }
        ok = fwrite(buf.get(), 1, n, out) == n;
        total += n;
    }
    fclose(in);
    ok = fclose(out) == 0 && ok;
    const int ms = static_cast<int>((esp_timer_get_time() - start) / 1000);
    if (ok) {
        printf("Sidecar: cp: %s -> %s: %u bytes in %d ms\n", src, dst, (unsigned)total, ms);
    } else {
        printf("Sidecar: cp: %s -> %s failed after %u bytes\n", src, dst, (unsigned)total);
        unlink(dst);
    }
    return ok;
}

// Console "gunzip <src> <dst>": inflate a gzip file, e.g. an .atr.gz into
// the plain .atr that a "direct" mount needs (sio.h). Inflates into PSRAM,
// then writes dst. Overwrites dst.
void gunzipFile(const char *src, const char *dst)
{
    struct stat st;
    const int fd = stat(src, &st) == 0 ? open(src, O_RDONLY) : -1;
    if (fd < 0) {
        printf("Sidecar: gunzip: can't open %s\n", src);
        return;
    }
    const GzipReadFn readFile = [fd](uint8_t *buf, size_t len) {
        return static_cast<int>(::read(fd, buf, len));
    };
    const int64_t start = esp_timer_get_time();
    GzipImageInfo info;
    const size_t fileSize = static_cast<size_t>(st.st_size);
    const size_t maxOut = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    uint8_t *out = nullptr;
    bool ok = gzipImageInflate(readFile, fileSize, nullptr, 0, maxOut, info);   // size it
    if (ok) {
        out = static_cast<uint8_t *>(heap_caps_malloc(info.outputSize + 1, MALLOC_CAP_SPIRAM));
        ok = out != nullptr && lseek(fd, 0, SEEK_SET) >= 0 &&
             gzipImageInflate(readFile, fileSize, out, info.outputSize + 1, info.outputSize, info);
    }
    close(fd);
    FILE *f = ok ? fopen(dst, "wb") : nullptr;
    ok = f != nullptr && fwrite(out, 1, info.outputSize, f) == info.outputSize;
    if (f != nullptr && fclose(f) != 0)
        ok = false;
    heap_caps_free(out);
    const int ms = static_cast<int>((esp_timer_get_time() - start) / 1000);
    if (ok) {
        printf("Sidecar: gunzip: %s (%u bytes) -> %s (%u bytes) in %d ms\n", src, (unsigned)fileSize, dst,
               (unsigned)info.outputSize, ms);
    } else {
        printf("Sidecar: gunzip: %s -> %s failed\n", src, dst);
        if (f != nullptr)
            unlink(dst);
    }
}

// Console "ls [dir]": a directory's entries and sizes (default /sd).
void listDir(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) {
        printf("Sidecar: ls: can't open %s\n", dir);
        return;
    }
    unsigned count = 0;
    while (const dirent *e = readdir(d)) {
        const std::string path = std::string(dir) + "/" + e->d_name;
        struct stat st;
        if (stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode))
            printf("  %10s  %s/\n", "", e->d_name);
        else
            printf("  %10ld  %s\n", stat(path.c_str(), &st) == 0 ? (long)st.st_size : -1L, e->d_name);
        ++count;
    }
    closedir(d);
    printf("Sidecar: ls %s: %u entries\n", dir, count);
}

}  // namespace

// Files on main (sidecar.h, FileOpen ...): sidecarMainFiles.h. Main serves
// them only in diagnostic mode. Each request is one transaction from here,
// answered at once (main is a plain server: no nesting); main's own traffic
// meanwhile (Preempted) is served and the request retried, as
// sidecarFetch() does. All on the service task.
namespace mainFiles {
namespace {
// Main's SPIFFS can stall a write or a create for seconds (garbage
// collection, once it has seen many writes and deletes: 120 KB uploads went
// from 5 to 16 s, some took 44-46 s, and 5 s and then 30 s limits each
// timed out a call).
constexpr uint32_t kTimeoutUs = 60000000;
std::atomic<bool> claimed{false};

SidecarResult call(SidecarCommand command, void *message, void *response, uint32_t timeoutUs)
{
    const int64_t end = esp_timer_get_time() + timeoutUs;
    for (;;) {
        const int64_t left = end - esp_timer_get_time();
        if (left <= 0) {
            return SidecarResult::Timeout;
        }
        const SidecarResult r = service.transact(command, message, response, (uint32_t)left);
        if (r != SidecarResult::Preempted) {
            return r;
        }
        service.serviceOnce();
    }
}

const char *statusText(uint8_t status, int err)
{
    switch (static_cast<SidecarFileStatus>(status)) {
    case SidecarFileStatus::Ok: return "ok";
    case SidecarFileStatus::Failed: return err ? strerror(err) : "failed";
    case SidecarFileStatus::Unavailable: return "no file open on main";
    case SidecarFileStatus::BadRequest: return "bad request";
    case SidecarFileStatus::OutOfOrder: return "chunk out of order";
    }
    return "?";
}

// A result: ok, else *err says why.
bool result(SidecarResult r, uint8_t status, int err, std::string *why)
{
    if (r != SidecarResult::Ok) {
        if (why) *why = "no answer from main";
        return false;
    }
    if (status != 0) {
        if (why) *why = statusText(status, err);
        return false;
    }
    return true;
}

template <typename Command> bool setPath(Command &command, const char *path, std::string *why)
{
    if (strlen(path) >= sizeof(command.data)) {
        if (why) *why = "path too long";
        return false;
    }
    strcpy(reinterpret_cast<char *>(command.data), path);
    return true;
}
}  // namespace

bool available(std::string *why)
{
    if (!mainBootSeen || !(bootReplyFlags & static_cast<uint8_t>(SidecarDiagnosticFlag::Diagnostic))) {
        if (why) *why = "main isn't in diagnostic mode (it serves files only there): console \"diag\", then \"reset\"";
        return false;
    }
    return true;
}

bool claim()
{
    bool expected = false;
    return claimed.compare_exchange_strong(expected, true);
}

void release()
{
    claimed.store(false);
}

bool busy()
{
    return claimed.load();
}

bool open(const char *path, SidecarFileMode mode, uint32_t *size, std::string *why)
{
    FileOpenCommand &command = service.scratchCommand<FileOpenCommand>();
    if (!setPath(command, path, why)) return false;
    command.body.mode = static_cast<uint8_t>(mode);
    FileOpenResponse &response = service.scratchResponse<FileOpenResponse>();
    const SidecarResult r = call(SidecarCommand::FileOpen, &command, &response, kTimeoutUs);
    if (!result(r, response.header.status, response.body.err, why)) return false;
    *size = response.body.size;
    return true;
}

bool close(bool commit, std::string *why)
{
    FileCloseCommand &command = service.scratchCommand<FileCloseCommand>();
    command.body.commit = commit ? 1 : 0;
    FileCloseResponse &response = service.scratchResponse<FileCloseResponse>();
    const SidecarResult r = call(SidecarCommand::FileClose, &command, &response, kTimeoutUs);
    return result(r, response.header.status, response.body.err, why);
}

bool read(uint32_t offset, uint8_t *buf, uint32_t *length, std::string *why)
{
    ReadChunkCommand &command = service.scratchCommand<ReadChunkCommand>();
    command.body.object = static_cast<uint8_t>(SidecarObject::File);
    command.body.offset = offset;
    ReadChunkResponse &response = service.scratchResponse<ReadChunkResponse>();
    const SidecarResult r = call(SidecarCommand::ReadChunk, &command, &response, kTimeoutUs);
    if (r != SidecarResult::Ok || response.header.status != static_cast<uint8_t>(SidecarReadStatus::Ok) ||
        response.body.length > sizeof(response.data)) {
        if (why) {
            char text[64];
            snprintf(text, sizeof(text), "read at %u failed (%s, status %u)", (unsigned)offset,
                     r != SidecarResult::Ok ? "no answer from main" : "main's read", (unsigned)response.header.status);
            *why = text;
        }
        return false;
    }
    memcpy(buf, response.data, response.body.length);
    *length = response.body.length;
    return true;
}

bool write(uint32_t offset, const uint8_t *data, uint32_t length, std::string *why)
{
    for (int attempt = 0; attempt < 3; ++attempt) {
        WriteChunkCommand &command = service.scratchCommand<WriteChunkCommand>();
        command.body.offset = offset;
        command.body.length = static_cast<uint16_t>(length);
        memcpy(command.data, data, length);
        WriteChunkResponse &response = service.scratchResponse<WriteChunkResponse>();
        const SidecarResult r = call(SidecarCommand::WriteChunk, &command, &response, kTimeoutUs);
        if (r == SidecarResult::Ok) {
            // A timed-out chunk is sent again: main acknowledges a repeat of
            // its last chunk without writing it twice.
            return result(r, response.header.status, response.body.err, why);
        }
    }
    if (why) *why = "no answer from main";
    return false;
}

bool remove(const char *path, std::string *why)
{
    FilePathCommand &command = service.scratchCommand<FilePathCommand>();
    if (!setPath(command, path, why)) return false;
    FilePathResponse &response = service.scratchResponse<FilePathResponse>();
    const SidecarResult r = call(SidecarCommand::FileRemove, &command, &response, kTimeoutUs);
    return result(r, response.header.status, response.body.err, why);
}

bool hash(const char *path, uint8_t digest[32], uint32_t *size, std::string *why)
{
    FileHashCommand &command = service.scratchCommand<FileHashCommand>();
    if (!setPath(command, path, why)) return false;
    FileHashResponse &response = service.scratchResponse<FileHashResponse>();
    // Main reads the whole file (SPIFFS: about 1 MB/s; main's is 3.2 MB at most).
    const SidecarResult r = call(SidecarCommand::FileHash, &command, &response, 60000000);
    if (!result(r, response.header.status, response.body.err, why)) return false;
    memcpy(digest, response.body.sha256, 32);
    *size = response.body.size;
    return true;
}

bool list(const char *dir, std::vector<Entry> *entries, std::string *why)
{
    uint32_t size = 0;
    if (!open(dir, SidecarFileMode::List, &size, why)) return false;
    std::string text;
    uint8_t buf[kReadChunkBytes];
    uint32_t offset = 0, n = 0;
    bool ok = true;
    while ((ok = read(offset, buf, &n, why)) && n) {
        text.append(reinterpret_cast<const char *>(buf), n);
        offset += n;
    }
    close(false, nullptr);
    if (!ok) return false;
    for (size_t pos = 0; pos < text.size();) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos) eol = text.size();
        const std::string line = text.substr(pos, eol - pos);
        pos = eol + 1;
        const size_t sp = line.find(' ');
        if (sp == std::string::npos) continue;
        entries->push_back({line.substr(sp + 1), strtol(line.c_str(), nullptr, 10)});
    }
    return true;
}
}  // namespace mainFiles

// Work handed to the service task (sidecarMainFiles.h). The board's web
// server runs in its own task: one job at a time, the caller waits.
namespace {
#ifndef CSIM
SemaphoreHandle_t jobLock = nullptr, jobDone = nullptr;
std::atomic<const std::function<void()> *> job{nullptr};
#endif

void runServiceJob()
{
#ifndef CSIM
    if (const std::function<void()> *fn = job.load()) {
        (*fn)();
        job.store(nullptr);
        xSemaphoreGive(jobDone);
    }
#endif
}
}  // namespace

void sidecarRunInServiceLoop(const std::function<void()> &fn)
{
#ifdef CSIM
    fn();   // csim's web server is polled from the service loop: already there
#else
    static std::once_flag once;
    std::call_once(once, [] {
        jobLock = xSemaphoreCreateMutex();
        jobDone = xSemaphoreCreateBinary();
    });
    xSemaphoreTake(jobLock, portMAX_DELAY);
    job.store(&fn);
    xSemaphoreTake(jobDone, portMAX_DELAY);
    xSemaphoreGive(jobLock);
#endif
}

namespace {
#ifndef CSIM
// The console's "main:" filespecs: cp/ls/rm/hash. A main: command refuses
// with a hint unless main's last boot went into diagnostic mode, or while
// the web pages hold main's file channel.
bool mainDiagnostic()
{
    std::string why;
    if (!mainFiles::available(&why)) {
        printf("Sidecar: %s\n", why.c_str());
        return false;
    }
    if (mainFiles::busy()) {
        printf("Sidecar: main's files are in use by the web pages; try again when that transfer is done\n");
        return false;
    }
    return true;
}

// "main:/x" -> main, "/x"; "sidecar:/x" or "/x" -> here.
struct FileSpec {
    bool main;
    const char *path;
};
FileSpec fileSpec(const char *spec)
{
    if (strncmp(spec, "main:", 5) == 0) return {true, spec + 5};
    if (strncmp(spec, "sidecar:", 8) == 0) return {false, spec + 8};
    return {false, spec};
}

void reportCopy(const char *src, const char *dst, uint32_t bytes, int64_t t0)
{
    const int ms = (int)((esp_timer_get_time() - t0) / 1000);
    printf("Sidecar: cp %s %s: %u bytes in %d ms (%.1f kB/s)\n", src, dst, (unsigned)bytes, ms,
           ms ? bytes / 1.024 / ms : 0.0);
}

// main -> here: read main's file chunk by chunk into dst.part, then rename.
void copyFromMain(const char *srcSpec, const char *mainPath, const char *dst, const char *dstSpec)
{
    const int64_t t0 = esp_timer_get_time();
    std::string why;
    uint32_t size = 0;
    if (!mainFiles::open(mainPath, SidecarFileMode::Read, &size, &why)) {
        printf("Sidecar: main:%s: open failed: %s\n", mainPath, why.c_str());
        return;
    }
    const std::string part = std::string(dst) + ".part";
    FILE *out = fopen(part.c_str(), "wb");
    if (!out) {
        printf("Sidecar: cp: can't create %s: %s\n", part.c_str(), strerror(errno));
        mainFiles::close(false, nullptr);
        return;
    }
    uint8_t buf[mainFiles::kReadChunkBytes];
    uint32_t offset = 0;
    bool ok = true;
    for (;;) {
        uint32_t n = 0;
        if (!mainFiles::read(offset, buf, &n, &why)) {
            printf("Sidecar: main:%s: %s\n", mainPath, why.c_str());
            ok = false;
            break;
        }
        if (n == 0) break;
        if (fwrite(buf, 1, n, out) != n) {
            printf("Sidecar: cp: write to %s failed: %s\n", part.c_str(), strerror(errno));
            ok = false;
            break;
        }
        offset += n;
    }
    if (fclose(out) != 0) ok = false;
    mainFiles::close(false, nullptr);
    if (ok && offset != size) {
        printf("Sidecar: cp: main:%s: got %u bytes, expected %u\n", mainPath, (unsigned)offset, (unsigned)size);
        ok = false;
    }
    if (ok) {
        unlink(dst);
        ok = rename(part.c_str(), dst) == 0;
    }
    if (!ok) {
        unlink(part.c_str());
        printf("Sidecar: cp %s %s: FAILED\n", srcSpec, dstSpec);
        return;
    }
    reportCopy(srcSpec, dstSpec, offset, t0);
}

// here -> main: WriteChunk the file to main's <path>.part, then FileClose
// commit (renamed on main).
void copyToMain(const char *src, const char *srcSpec, const char *mainPath, const char *dstSpec)
{
    const int64_t t0 = esp_timer_get_time();
    FILE *in = fopen(src, "rb");
    if (!in) {
        printf("Sidecar: cp: can't open %s: %s\n", src, strerror(errno));
        return;
    }
    std::string why;
    uint32_t size = 0;
    if (!mainFiles::open(mainPath, SidecarFileMode::Write, &size, &why)) {
        printf("Sidecar: main:%s: open failed: %s\n", mainPath, why.c_str());
        fclose(in);
        return;
    }
    uint32_t offset = 0;
    bool ok = true;
    uint8_t buf[mainFiles::kWriteChunkBytes];
    for (;;) {
        const size_t n = fread(buf, 1, sizeof(buf), in);
        if (n == 0) {
            if (ferror(in)) {
                printf("Sidecar: cp: read of %s failed\n", src);
                ok = false;
            }
            break;
        }
        if (!mainFiles::write(offset, buf, n, &why)) {
            printf("Sidecar: cp: main:%s: write at %u: %s\n", mainPath, (unsigned)offset, why.c_str());
            ok = false;
            break;
        }
        offset += n;
    }
    fclose(in);
    if (!mainFiles::close(ok, &why) || !ok) {
        if (!why.empty()) printf("Sidecar: main:%s: close: %s\n", mainPath, why.c_str());
        printf("Sidecar: cp %s %s: FAILED\n", srcSpec, dstSpec);
        return;
    }
    reportCopy(srcSpec, dstSpec, offset, t0);
}

// Console "cp <src> <dst>": either side may be on main ("main:/spiffs/...").
void copyCommand(const char *srcSpec, const char *dstSpec)
{
    const FileSpec src = fileSpec(srcSpec), dst = fileSpec(dstSpec);
    if (!src.main && !dst.main) {
        copyFile(src.path, dst.path);
    } else if (src.main && dst.main) {
        printf("Sidecar: cp: main to main isn't supported (copy it here first)\n");
    } else if (mainDiagnostic()) {
        if (src.main)
            copyFromMain(srcSpec, src.path, dst.path, dstSpec);
        else
            copyToMain(src.path, srcSpec, dst.path, dstSpec);
    }
}

// Console "ls [spec]".
void listCommand(const char *spec)
{
    const FileSpec f = fileSpec(spec);
    if (!f.main) {
        listDir(f.path);
        return;
    }
    if (!mainDiagnostic()) return;
    const char *dir = *f.path ? f.path : "/spiffs";
    std::vector<mainFiles::Entry> entries;
    std::string why;
    if (!mainFiles::list(dir, &entries, &why)) {
        printf("Sidecar: ls main:%s: %s\n", dir, why.c_str());
        return;
    }
    for (const mainFiles::Entry &e : entries) {
        if (e.size == -1)
            printf("  %10s  %s/\n", "", e.name.c_str());
        else
            printf("  %10ld  %s\n", e.size, e.name.c_str());
    }
    printf("Sidecar: ls main:%s: %u entries\n", dir, (unsigned)entries.size());
}

// Console "rm <spec>".
void removeCommand(const char *spec)
{
    const FileSpec f = fileSpec(spec);
    if (!f.main) {
        printf("Sidecar: rm %s: %s\n", f.path, unlink(f.path) == 0 ? "removed" : strerror(errno));
        return;
    }
    if (!mainDiagnostic()) return;
    std::string why;
    printf("Sidecar: rm %s: %s\n", spec, mainFiles::remove(f.path, &why) ? "removed" : why.c_str());
}

// Console "hash <spec>": SHA-256 and size, computed where the file is.
void hashCommand(const char *spec)
{
    const FileSpec f = fileSpec(spec);
    uint8_t digest[32];
    uint32_t size = 0;
    const int64_t t0 = esp_timer_get_time();
    if (!f.main) {
        if (!sidecarHashFile(f.path, digest, &size)) {
            printf("Sidecar: hash %s: %s\n", spec, strerror(errno));
            return;
        }
    } else {
        if (!mainDiagnostic()) return;
        std::string why;
        if (!mainFiles::hash(f.path, digest, &size, &why)) {
            printf("Sidecar: hash %s: %s\n", spec, why.c_str());
            return;
        }
    }
    char hex[65];
    sidecarHexDigest(digest, hex);
    printf("Sidecar: hash %s: %s %u bytes (%d ms)\n", spec, hex, (unsigned)size,
           (int)((esp_timer_get_time() - t0) / 1000));
}
#endif  // CSIM
}  // namespace

bool sidecarHashFile(const char *path, uint8_t digest[32], uint32_t *size)
{
    FILE *in = fopen(path, "rb");
    if (!in) {
        return false;
    }
    SidecarSha256 sha;
    uint8_t buf[1024];
    size_t n;
    *size = 0;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        sha.update(buf, n);
        *size += n;
    }
    fclose(in);
    sha.finish(digest);
    return true;
}

void sidecarHexDigest(const uint8_t digest[32], char hex[65])
{
    for (int i = 0; i < 32; ++i) snprintf(hex + 2 * i, 3, "%02x", digest[i]);
}

#ifndef CSIM
namespace {
// Main's SPIFFS partition (offset, size), from main's partition table as
// staged (/spiffs/main/partition-table.bin: 32-byte entries, magic 0x50AA,
// type 1 data, subtype 0x82 spiffs).
bool mainSpiffsPartition(uint32_t *offset, uint32_t *size)
{
    FILE *f = fopen(kMainPartitionTable, "rb");
    if (!f) return false;
    uint8_t e[32];
    bool found = false;
    while (!found && fread(e, 1, sizeof(e), f) == sizeof(e)) {
        if (e[0] != 0xaa || e[1] != 0x50) break;   // the end (0xff), or the MD5 entry
        if (e[2] == 0x01 && e[3] == 0x82) {
            memcpy(offset, e + 4, 4);
            memcpy(size, e + 8, 4);
            found = true;
        }
    }
    fclose(f);
    return found;
}

// An image's bytes once written: the file's size, or a .gz's ISIZE.
bool imageBytes(const char *path, uint32_t *bytes)
{
    struct stat st;
    if (stat(path, &st) != 0) return false;
    const size_t n = strlen(path);
    if (n < 3 || strcmp(path + n - 3, ".gz") != 0) {
        *bytes = st.st_size;
        return true;
    }
    FILE *f = fopen(path, "rb");
    uint8_t isize[4];
    const bool ok = f && st.st_size >= 18 && fseek(f, -4, SEEK_END) == 0 && fread(isize, 1, 4, f) == 4;
    if (f) fclose(f);
    *bytes = isize[0] | isize[1] << 8 | isize[2] << 16 | uint32_t(isize[3]) << 24;
    return ok;
}

void flashUsage()
{
    printf("Sidecar: flash: serial-flash the main board (download mode needs the Atari OFF: main's MPD\n"
           "  and its UART0 pins, D5/D6, are on the bus; refused while phi2/D0/D1 show activity)\n"
           "  flash [-v] main yes [<spiffs image>]  bootloader, partition table, otadata and app from\n"
           "                                   /spiffs/main/ (sidecar/flash_spiffs.sh stages them),\n"
           "                                   then main's spiffs from the image if given\n"
           "  flash [-v] spiffs yes <image>    only main's spiffs, at its partition in\n"
           "                                   /spiffs/main/partition-table.bin\n"
           "  flash check | flash selftest     the bus check now / prove it catches a clock on D0\n"
           "  flash download                   leave main in ROM download mode (\"reset\" to leave)\n"
           "  flash efuse [yes]                main's flash-voltage eFuse (VDD_SPI forced to 3.3 V: GPIO45\n"
           "                                   is D7); without yes, report only. Burning is permanent\n"
           "  flash hold                       hold main in reset (its own FAKE_CLOCK stops; \"reset\" releases)\n"
           "  flash erase yes                  erase ALL of main's flash (as from the factory; not its\n"
           "                                   eFuses), verified blank; main then has nothing to boot\n"
           "  -v: after all the writes, verify every image again (its file re-read, main's ROM\n"
           "      re-reading and hashing the flash): each is already checked as it's written\n"
           "  An image may be .gz (inflated as sent). Main's spiffs image: tools/flash_spiffs.sh\n"
           "  --noflash builds spiffs/spiffs.bin; gzip it, tools/sidecar_xfer.py put it to /sd.\n");
}

// Console "flash ...": see flashUsage().
void flashCommand(const char *rawArgs)
{
    // "-v" anywhere: verify every image again after all the writes.
    std::string args = rawArgs;
    bool reverify = false;
    for (size_t at; (at = args.find(" -v")) != std::string::npos && (at + 3 == args.size() || args[at + 3] == ' ');) {
        args.erase(at, 3);
        reverify = true;
    }
    char what[16] = {}, yes[8] = {}, image[96] = {};
    const int n = sscanf(args.c_str(), "%15s %7s %95s", what, yes, image);
    if (n >= 1 && strcmp(what, "check") == 0) {
        mainFlasher::checkBus();
        return;
    }
    if (n >= 1 && strcmp(what, "download") == 0) {
        // Leave main in ROM download mode (checked as for a flash), e.g. to
        // see it from its own USB with esptool; "reset" brings it back.
        const esp_err_t err = mainFlasher::enterDownloadMode();
        printf("Sidecar: flash download: %s\n",
               err == ESP_OK ? "main held in ROM download mode; \"reset\" to leave it" : esp_err_to_name(err));
        if (err == ESP_OK) {
            const int highs = mainFlasher::probeMainTx();
            printf("Sidecar: flash download: main's TXD0 on GPIO13 (pulled down) reads high %d/100: %s\n", highs,
                   highs > 90 ? "driven: connected" : highs == 0 ? "low: not connected, or held low" : "noisy");
        }
        return;
    }
    if (n >= 1 && strcmp(what, "efuse") == 0) {
        const bool burn = n >= 2 && strcmp(yes, "yes") == 0;
        const esp_err_t err = mainFlasher::flashVoltageEfuse(burn);
        printf("Sidecar: flash efuse: %s\n", err == ESP_OK ? "OK" : esp_err_to_name(err));
        return;
    }
    if (n >= 1 && strcmp(what, "hold") == 0) {
        mainFlasher::holdMain();
        printf("Sidecar: flash hold: main held in reset (\"reset\" releases it; a flash or download mode too)\n");
        return;
    }
    if (n >= 1 && strcmp(what, "erase") == 0) {
        if (n < 2 || strcmp(yes, "yes") != 0) {
            printf("Sidecar: flash erase: erases ALL of main's flash; \"flash erase yes\" to do it\n");
            return;
        }
        const esp_err_t err = mainFlasher::eraseAll();
        printf("Sidecar: flash erase: %s\n", err == ESP_OK ? "OK" : esp_err_to_name(err));
        return;
    }
    if (n >= 1 && strcmp(what, "selftest") == 0) {
        printf("Sidecar: flash selftest: %s\n", mainFlasher::checkBusSelfTest() ? "PASS" : "FAIL");
        return;
    }
    const bool firmware = n >= 2 && strcmp(what, "main") == 0;
    const bool spiffsOnly = n >= 3 && strcmp(what, "spiffs") == 0;
    if ((!firmware && !spiffsOnly) || strcmp(yes, "yes") != 0) {
        flashUsage();
        mainFlasher::checkBus();
        return;
    }
    std::vector<mainFlasher::Image> images;
    if (firmware) {
        for (const mainFlasher::Image &fw : kMainFirmware) {
            struct stat st;
            if (stat(fw.path, &st) != 0) {
                printf("Sidecar: flash: %s missing: stage main's firmware with sidecar/flash_spiffs.sh first\n",
                       fw.path);
                return;
            }
            images.push_back(fw);
        }
    }
    if (image[0]) {
        uint32_t offset = 0, size = 0, bytes = 0;
        if (!mainSpiffsPartition(&offset, &size)) {
            printf("Sidecar: flash: no spiffs partition in %s\n", kMainPartitionTable);
            return;
        }
        if (!imageBytes(image, &bytes)) {
            printf("Sidecar: flash: %s: %s\n", image, strerror(errno));
            return;
        }
        if (bytes > size) {
            printf("Sidecar: flash: %s is %u bytes, main's spiffs partition %u\n", image, (unsigned)bytes,
                   (unsigned)size);
            return;
        }
        printf("Sidecar: flash: %s (%u bytes) to main's spiffs at 0x%x (%u bytes)\n", image, (unsigned)bytes,
               (unsigned)offset, (unsigned)size);
        static char imagePath[sizeof(image)];
        strcpy(imagePath, image);
        images.push_back({imagePath, offset});
    }
    const esp_err_t err = mainFlasher::flashImages(images.data(), images.size(), reverify);
    printf("Sidecar: flash: %s\n", err == ESP_OK ? "OK" : esp_err_to_name(err));
}
}  // namespace
#endif

// Console commands (a line each; the USB console on the board, CSIM_SIDECAR_CMD in csim).
// The console's "config": boot configurations (main/configText.cpp).
//   config show [<name>]          this boot's Atari settings, or a configuration's
//   config save <path> [<name>]   write them to a file
//   config check <path>           read a file: its errors, then what it sets
//   config list                   the files in config/, current
//   config current <name>|none    what main boots (config/current; none: the defaults)
//   config reselect               choose again now (main gets it at its next boot: "reboot")
// A <name> is config/<name>.cfg (csim: then the repo's spiffs/config). csim: paths are
// under CSIM_WEB_ROOT (./webfs), as the web server's are.
static void configCommand(const char *args)
{
    char verb[12] = {}, path[96] = {}, profile[32] = {};
    const int n = sscanf(args, " %11s %95s %31s", verb, path, profile);
    auto hostPath = [](const char *p) {
#ifdef CSIM
        const char *root = getenv("CSIM_WEB_ROOT");
        return std::string(root ? root : "./webfs") + p;
#else
        return std::string(p);
#endif
    };
    const std::string dir = sidecarConfigDir();
    auto loadNamed = [&](const char *name, BootConfig &out) {
        std::vector<BootConfig::Error> errors;
        const bool ok = bootConfigFiles::load(dir, name, out, &errors);
        for (const auto &e : errors) printf("Sidecar: config: %s\n", e.msg.c_str());
        if (!ok) printf("Sidecar: config: no configuration %s\n", name);
        return ok;
    };
    if (n >= 1 && !strcmp(verb, "show")) {
        BootConfig named;
        if (*path && !loadNamed(path, named)) return;
        const std::string text = (*path ? named : static_cast<const BootConfig &>(config)).toText();
        fwrite(text.data(), 1, text.size(), stdout);
    } else if (n >= 2 && !strcmp(verb, "save")) {
        BootConfig named;
        if (*profile && !loadNamed(profile, named)) return;
        const bool ok = (*profile ? named : static_cast<const BootConfig &>(config)).saveFile(hostPath(path).c_str());
        printf("Sidecar: config: %s %s\n", ok ? "saved" : "couldn't save", path);
    } else if (n >= 2 && !strcmp(verb, "check")) {
        BootConfig c;
        std::vector<BootConfig::Error> errors;
        const bool ok = c.loadFile(hostPath(path).c_str(), &errors, [&](const std::string &base, BootConfig &o) {
            return bootConfigFiles::load(dir, base, o, &errors);
        });
        for (const auto &e : errors) printf("Sidecar: config: %s line %d: %s\n", path, e.line, e.msg.c_str());
        if (!errors.empty() && errors[0].line == 0 && !ok) return;
        const std::string text = c.toText(false);
        fwrite(text.data(), 1, text.size(), stdout);
        printf("Sidecar: config: %s: %s\n", path, ok ? "ok" : "errors (above)");
    } else if (n >= 1 && !strcmp(verb, "list")) {
        std::string cur;
        bootConfigFiles::readName(dir + "/" + bootConfigFiles::kCurrent, cur);
        printf("Sidecar: config: current %s; this boot: %s\n", cur.empty() ? "(none)" : cur.c_str(),
               bootConfigText.empty() ? "(the defaults)" : bootConfigText.substr(15, bootConfigText.find('\n') - 15).c_str());
        for (const std::string &d : bootConfigFiles::searchDirs(dir)) {
            if (DIR *dd = opendir(d.c_str())) {
                printf("  in %s:\n", d.c_str());
                while (dirent *e = readdir(dd)) {
                    const size_t len = strlen(e->d_name);
                    if (len > 4 && !strcmp(e->d_name + len - 4, bootConfigFiles::kSuffix))
                        printf("    %.*s\n", (int)(len - 4), e->d_name);
                }
                closedir(dd);
            }
        }
    } else if (n >= 2 && !strcmp(verb, "current")) {
        const bool none = !strcmp(path, "none");
        BootConfig check;
        if (!none && !loadNamed(path, check)) return;
        const bool ok = bootConfigFiles::writeName(dir + "/" + bootConfigFiles::kCurrent, none ? "" : path);
        printf("Sidecar: config: current %s%s\n", none ? "cleared (the defaults)" : path, ok ? "" : ": couldn't write it");
    } else if (n >= 1 && !strcmp(verb, "reselect")) {
        bootConfigChoose();   // console commands run in the service loop already
    } else {
        printf("Sidecar: usage: config show [<name>] | save <path> [<name>] | check <path> | list | "
               "current <name>|none | reselect\n");
    }
}


// ---- quick pick: one image, booted on QUICKPICK's settings ----
// The QUICK PICK page (sidecarWeb.cpp) lists every cartridge and disk image
// on the Sidecar's storage; a pick ("quickpick <path>", the page's BOOT NOW,
// or typed) writes config/QUICKPICK_PICK.cfg whole: BASE=QUICKPICK (the
// repo's spiffs/config/QUICKPICK.cfg, or your edit of it), then the cartridge (no disks)
// or the disks (no cartridge); makes it current (it stays until the next
// pick or a CONFIG page choice) and reboots main into it.
// A disk set: "<stem>1.<ext>" with "<stem>2.<ext>"... beside it (same
// directory and suffix, consecutive, up to D8) mounts them all, D1 up;
// any other member alone is just D1.
namespace quickpick {
const char *const kDiskSuffixes[] = {".atr.gz", ".atr"};
const char *const kCartSuffixes[] = {".car.gz", ".car", ".rom.gz", ".rom"};
constexpr const char *kPickName = "QUICKPICK_PICK";

// The Sidecar path's file on this host (csim: under CSIM_WEB_ROOT; a
// relative path is the host's own, e.g. the repo's spiffs/config).
std::string hostPath(const std::string &p)
{
#ifdef CSIM
    if (p.empty() || p[0] != '/') return p;
    const char *root = getenv("CSIM_WEB_ROOT");
    return std::string(root ? root : "./webfs") + p;
#else
    return p;
#endif
}
bool exists(const std::string &p)
{
    struct stat st;
    return stat(hostPath(p).c_str(), &st) == 0 && S_ISREG(st.st_mode);
}
bool endsWithNoCase(const std::string &s, const char *suffix)
{
    const size_t n = strlen(suffix);
    return s.size() > n && strcasecmp(s.c_str() + s.size() - n, suffix) == 0;
}
// The image's suffix (as written), its kind ('d' disk, 'c' cartridge, 0 neither).
char kindOf(const std::string &name, std::string *suffix)
{
    for (const char *suf : kDiskSuffixes)
        if (endsWithNoCase(name, suf)) { *suffix = name.substr(name.size() - strlen(suf)); return 'd'; }
    for (const char *suf : kCartSuffixes)
        if (endsWithNoCase(name, suf)) { *suffix = name.substr(name.size() - strlen(suf)); return 'c'; }
    return 0;
}
// The disks a pick of this disk mounts: itself, and if it is "<stem>1",
// "<stem>2"... while they exist (up to 8).
std::vector<std::string> diskSet(const std::string &path)
{
    std::vector<std::string> set{path};
    std::string suffix;
    if (kindOf(path, &suffix) != 'd') return set;
    const std::string stem = path.substr(0, path.size() - suffix.size());   // ".../Game1"
    const size_t slash = stem.rfind('/');
    const std::string file = stem.substr(slash == std::string::npos ? 0 : slash + 1);
    size_t digits = file.size();
    while (digits > 0 && isdigit((unsigned char)file[digits - 1])) digits--;
    if (digits == 0 || file.substr(digits) != "1") return set;   // no "<stem>1" (a bare "1", "11", "21"...)
    const std::string base = stem.substr(0, stem.size() - 1);
    for (int k = 2; k <= 8; k++) {
        const std::string member = base + std::to_string(k) + suffix;
        if (!exists(member)) break;
        set.push_back(member);
    }
    return set;
}
void scan(const std::string &dir, int depth, std::vector<QuickPickItem> &out)
{
    DIR *d = opendir(hostPath(dir).c_str());
    if (!d) return;
    std::vector<std::string> subdirs;
    while (dirent *e = readdir(d)) {
        const std::string n = e->d_name;
        if (n.empty() || n[0] == '.') continue;
        const std::string p = dir + "/" + n;
        struct stat st;
        if (stat(hostPath(p).c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            // Not the Sidecar's own: configurations, staged updates, cores.
            if (depth < 4 && n != "config" && n != "update" && n != "core" && n != "main") subdirs.push_back(p);
            continue;
        }
        std::string suffix;
        const char kind = kindOf(n, &suffix);
        // A comma would end the path in a mount spec (",direct"): not listed.
        if (!kind || n.find(',') != std::string::npos || out.size() >= 4000) continue;
        out.push_back({n.substr(0, n.size() - suffix.size()), p, kind, 1});
    }
    closedir(d);
    for (const std::string &sub : subdirs) scan(sub, depth + 1, out);
}
// A config value, quoted (the text form's \" and \\).
std::string quoted(const std::string &v)
{
    std::string q = "\"";
    for (char c : v) {
        if (c == '"' || c == '\\') q += '\\';
        q += c;
    }
    return q + "\"";
}
}  // namespace quickpick

std::vector<QuickPickItem> sidecarQuickPickList()
{
    std::vector<QuickPickItem> items;
    quickpick::scan("/sd", 0, items);
    quickpick::scan("/spiffs", 0, items);
    for (QuickPickItem &it : items)
        if (it.kind == 'd') it.setSize = static_cast<int>(quickpick::diskSet(it.path).size());
    std::sort(items.begin(), items.end(), [](const QuickPickItem &a, const QuickPickItem &b) {
        const int c = strcasecmp(a.name.c_str(), b.name.c_str());
        return c != 0 ? c < 0 : a.path < b.path;
    });
    return items;
}

static void quickPickCommand(const char *arg)
{
    std::string path = arg ? arg : "";
    while (!path.empty() && isspace((unsigned char)path.back())) path.pop_back();
    while (!path.empty() && isspace((unsigned char)path.front())) path.erase(0, 1);
    // -r: rotate a disk set's drives (the QUICK PICK page's "auto rotate
    // disks"), as CONAN.cfg does.
    bool rotate = false;
    if (path.rfind("-r", 0) == 0 && (path.size() == 2 || isspace((unsigned char)path[2]))) {
        rotate = true;
        path.erase(0, 2);
        while (!path.empty() && isspace((unsigned char)path.front())) path.erase(0, 1);
    }
    // A bare name, as a configuration names images: /sd's, else /spiffs's
    // (a batch file then serves machines with and without an SD card).
    if (!path.empty() && path[0] != '/') {
        const std::string sd = "/sd/" + path;
        path = quickpick::exists(sd) ? sd : "/spiffs/" + path;
    }
    std::string suffix;
    const char kind = quickpick::kindOf(path, &suffix);
    if (path.empty() || !kind) {
        printf("Sidecar: usage: quickpick [-r] <path, or a bare name (/sd, then /spiffs), of a .atr/.atr.gz disk or "
               ".car/.car.gz/.rom/.rom.gz cartridge> (-r: rotate a disk set's drives)\n");
        return;
    }
    if (path.find(',') != std::string::npos || !quickpick::exists(path)) {
        printf("Sidecar: quickpick: %s: %s\n", path.c_str(),
               path.find(',') != std::string::npos ? "a comma can't be in a mount spec" : "no such file");
        return;
    }
    const std::vector<std::string> disks =
        kind == 'd' ? quickpick::diskSet(path) : std::vector<std::string>{};
    std::string text = "# Written by quick pick (the QUICK PICK page, or the console's \"quickpick\"),\n"
                       "# whole, at every pick: QUICKPICK's settings with this image.\n"
                       "BASE=QUICKPICK\n";
    text += "CART=" + quickpick::quoted(kind == 'c' ? "sidecar!" + path : "") + "\n";
    for (size_t d = 0; d < 8; d++)
        text += "D" + std::to_string(d + 1) + "=" + quickpick::quoted(d < disks.size() ? "sidecar!" + disks[d] : "") + "\n";
    // Rotation only means something for a set; CONAN.cfg's settings (a
    // rotation after 3 idle seconds, a space typed at each).
    rotate = rotate && disks.size() > 1;
    text += rotate ? "DISK_SWAP_IDLE_SEC=3\nDISK_SWAP_KEYS=\" \"\n" : "DISK_SWAP_IDLE_SEC=-1\n";
    const std::string dir = sidecarConfigDir();
    const std::string file = dir + "/" + quickpick::kPickName + bootConfigFiles::kSuffix;
    FILE *f = fopen(file.c_str(), "w");
    const bool wrote = f && fwrite(text.data(), 1, text.size(), f) == text.size();
    if (f) fclose(f);
    if (!wrote) {
        printf("Sidecar: quickpick: couldn't write %s\n", file.c_str());
        return;
    }
    BootConfig check;
    std::vector<BootConfig::Error> errors;
    const bool ok = bootConfigFiles::load(dir, quickpick::kPickName, check, &errors);
    for (const auto &e : errors) printf("Sidecar: quickpick: %s line %d: %s\n", quickpick::kPickName, e.line, e.msg.c_str());
    if (!ok) return;
    bootConfigFiles::writeName(dir + "/" + bootConfigFiles::kCurrent, quickpick::kPickName);
    if (kind == 'c') {
        printf("Sidecar: quickpick: cartridge %s (no disks); booting %s\n", path.c_str(), quickpick::kPickName);
    } else {
        printf("Sidecar: quickpick: %s as D1", path.c_str());
        for (size_t d = 1; d < disks.size(); d++) printf(", %s as D%u", disks[d].c_str(), (unsigned)(d + 1));
        printf(" (no cartridge%s); booting %s\n", rotate ? ", the drives rotating" : "", quickpick::kPickName);
    }
    resumeFromHalt("quickpick");
    bootConfigChoose();
    mainSafeReboot("quick pick");
}

// The console's command queue, "sleep" and "batch" (2026-12-12): every
// console line (the USB console, the web's /console/cmd, csim's
// CSIM_SIDECAR_CMD) goes through consoleQueuePush() and runs from
// consoleQueuePoll(), one line per pass of the app's loop, in order.
//   sleep <sec>        hold the source it came from for <sec> s (decimals
//                      allowed): typed or posted, the queue; in a batch
//                      file, the file (typed lines still run meanwhile)
//   batch <file>       run <file>'s lines (blank lines and '#' comments
//                      skipped): a path (/sd/..., /spiffs/...) or a bare name
//                      (/sd, then /spiffs, then /spiffs/config, where the
//                      repo's spiffs/config/*.bat go). BOOT_BATCH=<file> in the
//                      configuration the Sidecar starts on runs one at main's
//                      first BOOT COMPLETE. One file runs at a time; "batch"
//                      in a file replaces it (a goto, not a call: nothing
//                      nests, nothing accumulates), so a file ending with
//                      "batch <itself>" loops. Typed while a file runs, it
//                      replaces that file too.
//   batch              what's running (the file, its line, a sleep)
//   batch -abort       at once, ahead of the queue: ends the file, cancels
//                      both sleeps, drops the queued lines
// The file is reopened for each line (its offset kept), so nothing stays open
// across a sleep, and an edit takes effect at the next "batch".
namespace consoleScript {
constexpr size_t kQueueMax = 64;
constexpr size_t kLineMax = 256;
std::deque<std::string> queue;
int64_t queueWakeUs = 0;
std::string file;        // the running batch file ("": none)
long fileOffset = 0;
int fileLine = 0;
int64_t fileWakeUs = 0;
uint32_t fileStarts = 0;  // "batch" starts (a loop's passes)

std::string resolve(const std::string &name)
{
    if (name.empty()) return name;
    if (name[0] == '/') return name;
    for (const char *dir : {"/sd/", "/spiffs/", "/spiffs/config/"}) {
        const std::string p = dir + name;
        struct stat st;
        if (stat(quickpick::hostPath(p).c_str(), &st) == 0) return p;
    }
#ifdef CSIM
    // csim: the repo's spiffs/config in place, as for the .cfg files
    // (bootConfigFiles::searchDirs(); -sc and -net stage them on hardware).
    for (const std::string &d : bootConfigFiles::searchDirs("/spiffs/config")) {
        const std::string p = d + "/" + name;
        struct stat st;
        if (d[0] != '/' && stat(p.c_str(), &st) == 0) return p;
    }
#endif
    return "/sd/" + name;
}

void status()
{
    const int64_t now = esp_timer_get_time();
    if (file.empty())
        printf("Sidecar: batch: none running");
    else
        printf("Sidecar: batch: %s, line %d (start %u)%s", file.c_str(), fileLine, (unsigned)fileStarts,
               fileWakeUs > now ? "," : "");
    if (!file.empty() && fileWakeUs > now) printf(" sleeping %.1f s more", (fileWakeUs - now) / 1e6);
    printf("; queue %u line(s)", (unsigned)queue.size());
    if (queueWakeUs > now) printf(", sleeping %.1f s more", (queueWakeUs - now) / 1e6);
    printf("\n");
}

void abortAll(const char *why)
{
    printf("Sidecar: batch: aborted (%s): %s%s, %u queued line(s) dropped\n", why,
           file.empty() ? "no file" : file.c_str(), file.empty() ? "" : " ended", (unsigned)queue.size());
    file.clear();
    fileWakeUs = queueWakeUs = 0;
    queue.clear();
}

void start(const std::string &arg)
{
    const std::string p = resolve(arg);
    struct stat st;
    if (stat(quickpick::hostPath(p).c_str(), &st) != 0) {
        printf("Sidecar: batch: no file %s%s\n", p.c_str(), file.empty() ? "" : " (the running one ended)");
        file.clear();
        return;
    }
    file = p;
    fileOffset = 0;
    fileLine = 0;
    fileWakeUs = 0;
    ++fileStarts;
    printf("Sidecar: batch: running %s\n", p.c_str());
}

// "sleep <sec>": the time to wake, or -1 for a bad argument.
int64_t sleepUntil(const char *arg)
{
    char *end = nullptr;
    const double sec = strtod(arg, &end);
    if (end == arg || sec < 0 || sec > 86400 * 7) {
        printf("Sidecar: usage: sleep <seconds> (0 to a week, decimals allowed)\n");
        return -1;
    }
    return esp_timer_get_time() + (int64_t)(sec * 1e6);
}

// The batch file's next line ("" at its end: the file is done).
bool nextFileLine(std::string *out)
{
    FILE *f = fopen(quickpick::hostPath(file).c_str(), "r");
    if (!f) {
        printf("Sidecar: batch: %s can't be opened (line %d); ended\n", file.c_str(), fileLine);
        file.clear();
        return false;
    }
    fseek(f, fileOffset, SEEK_SET);
    char buf[kLineMax];
    bool got = false;
    while (fgets(buf, sizeof(buf), f)) {
        ++fileLine;
        size_t n = strlen(buf);
        const bool whole = n && buf[n - 1] == '\n';
        if (!whole && !feof(f)) {   // too long: skip the rest of it
            int c;
            while ((c = fgetc(f)) != EOF && c != '\n') {}
            printf("Sidecar: batch: %s line %d longer than %u characters; skipped\n", file.c_str(), fileLine,
                   (unsigned)kLineMax - 1);
            continue;
        }
        while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ' || buf[n - 1] == '\t')) buf[--n] = 0;
        const char *s = buf;
        while (*s == ' ' || *s == '\t') ++s;
        if (*s == 0 || *s == '#') continue;
        *out = s;
        got = true;
        break;
    }
    fileOffset = ftell(f);
    fclose(f);
    if (!got) {
        printf("Sidecar: batch: %s done (%d lines)\n", file.c_str(), fileLine);
        file.clear();
    }
    return got;
}

// One line, from the queue or the running file: sleep and batch here, the
// rest sidecarAppCommand().
void run(const std::string &line, bool fromFile)
{
    if (strncmp(line.c_str(), "sleep", 5) == 0 && (line.size() == 5 || line[5] == ' ')) {
        const int64_t wake = sleepUntil(line.c_str() + 5);
        if (wake >= 0) (fromFile ? fileWakeUs : queueWakeUs) = wake;
        return;
    }
    if (line == "batch") {
        status();
        return;
    }
    if (strncmp(line.c_str(), "batch ", 6) == 0) {
        std::string arg = line.substr(6);
        arg.erase(0, arg.find_first_not_of(" \t"));
        if (arg == "-abort") {
            abortAll(fromFile ? "by the file itself" : "batch -abort");
            return;
        }
        if (arg == "-status") {
            status();
            return;
        }
        start(arg);
        return;
    }
    sidecarAppCommand(line.c_str());
}
}  // namespace consoleScript

void consoleQueuePush(const char *line)
{
    using namespace consoleScript;
    while (*line == ' ' || *line == '\t') ++line;
    if (*line == 0) return;
    // Out of band: the abort and the status run now, ahead of a sleeping
    // queue or file.
    if (strcmp(line, "batch -abort") == 0) {
        abortAll("batch -abort");
        return;
    }
    if (strcmp(line, "batch") == 0 || strcmp(line, "batch -status") == 0) {
        status();
        return;
    }
    if (queue.size() >= kQueueMax) {
        printf("Sidecar: console queue full (%u lines); dropped '%s' (batch -abort clears it)\n",
               (unsigned)queue.size(), line);
        return;
    }
    queue.emplace_back(line);
}

void consoleQueuePoll()
{
    using namespace consoleScript;
    const int64_t now = esp_timer_get_time();
    // The queue first (typed and posted lines run while a file sleeps), then
    // the file: one line a pass.
    if (!queue.empty() && now >= queueWakeUs) {
        const std::string line = queue.front();
        queue.pop_front();
        run(line, false);
        return;
    }
    if (!file.empty() && now >= fileWakeUs) {
        std::string line;
        if (nextFileLine(&line)) {
            printf("batch> %s\n", line.c_str());
            run(line, true);
        }
    }
}

void sidecarAppCommand(const char *line)
{
    printf("Sidecar: command '%s'\n", line);
    if (strncmp(line, "main ", 5) == 0) {
        // A line for main's console, as if typed there (e.g. tools/halt.sh's
        // "main exit 2"): main picks it up with its next status line.
        const size_t n = strlen(line + 5);
        if (mainInLength + n + 1 > kMainInBytes) {
            printf("Sidecar: main console input full (%u bytes waiting); dropped\n", (unsigned)mainInLength);
        } else {
            memcpy(mainIn + mainInLength, line + 5, n);
            mainIn[mainInLength + n] = '\n';
            mainInLength += n + 1;
            printf("Sidecar: queued for main's console: '%s'\n", line + 5);
        }
    } else if (strcmp(line, "fetch test") == 0) {
        fetchReport(SidecarObject::Test);
    } else if (strcmp(line, "fetch core") == 0 || strcmp(line, "fetch core hash") == 0 ||
               strcmp(line, "fetch core null") == 0) {
        // Main must be in diagnostic mode (diag first): it serves Core only there.
        const CoreSink sink = strcmp(line, "fetch core hash") == 0   ? CoreSink::Hash
                              : strcmp(line, "fetch core null") == 0 ? CoreSink::Null
                                                                     : CoreSink::Store;
        const CoreFetch f = fetchCore(sink);
        printCoreFetchTiming(line, f);
        printf("Sidecar fetch Core from main: link %d, status %d, %u of %u bytes, version %08x, "
               "%s, sha %s, %d ms (%.1f kB/s)\n", (int)f.r.link, (int)f.r.status,
               (unsigned)f.r.received, (unsigned)f.r.size, (unsigned)f.r.version,
               f.r.consistent ? "consistent" : "INCONSISTENT", f.shaOk ? "ok" : "BAD", f.ms,
               f.ms ? f.r.received / 1.024 / f.ms : 0.0);
    } else if (strcmp(line, "slottune on") == 0 || strcmp(line, "slottune off") == 0) {
        i2slink_test_slot_tune(service.link(), strcmp(line, "slottune on") == 0);
        printf("Sidecar: slot tuning %s\n", strcmp(line, "slottune on") == 0 ? "on" : "off");
    } else if (strcmp(line, "snapshot") == 0) {
        // The mounted ATR images as they are, to crash/D<n>.atr (as at a
        // failed run; a copy taken at main's failure DONE goes out instead).
        // Not while main boots: the boot report's reply waits on this loop.
        diskSnapshotTake("console snapshot");
        diskSnapshotWrite();
    } else if (strcmp(line, "corehold on") == 0 || strcmp(line, "corehold off") == 0) {
        coreHold = strcmp(line, "corehold on") == 0;
        printf("Sidecar: corehold %s\n", coreHold ? "on: new core dumps are left in main" : "off");
    } else if (strncmp(line, "stall ", 6) == 0) {
        // A test: the service loop busy for <ms> (at most 60 s, under its
        // watchdog), no link service, as in a slow SMB read: main's log
        // frames go unanswered and its route is held, then recovers.
        const int ms = std::min(atoi(line + 6), 60000);
        printf("Sidecar: stall: the service loop busy for %d ms\n", ms);
        fflush(stdout);
        const int64_t end = esp_timer_get_time() + (int64_t)ms * 1000;
        while (esp_timer_get_time() < end) {
        }
        printf("Sidecar: stall over\n");
    } else if (strcmp(line, "ping") == 0) {
        const int64_t start = esp_timer_get_time();
        const bool answered = sidecarProbe(service, 2000000);
        printf("Sidecar: ping main: %s (%d ms)\n", answered ? "answered" : "no answer",
               static_cast<int>((esp_timer_get_time() - start) / 1000));
    } else if (strcmp(line, "diag") == 0 || strcmp(line, "diag ota") == 0 ||
               strcmp(line, "diag panic") == 0) {
        // Staged for main's next boot report (diagnostic mode is decided only
        // there); reset main to apply it now.
        nextBootFlags |= static_cast<uint8_t>(
            strcmp(line, "diag ota") == 0     ? SidecarDiagnosticFlag::FetchFirmware
            : strcmp(line, "diag panic") == 0 ? SidecarDiagnosticFlag::Panic
                                              : SidecarDiagnosticFlag::Diagnostic);
        printf("Sidecar: diagnostic flags %02x staged for main's next boot report; reset main to "
               "apply them\n", nextBootFlags | 0x01);
    } else if (strncmp(line, "lockstress ", 11) == 0) {
        [[maybe_unused]] WatchdogOff off;   // runs as long as it's asked to
        char mode[8] = {};
        int seconds = 30;
        if (sscanf(line + 11, "%7s %d", mode, &seconds) >= 1 &&
            (!strcmp(mode, "peek") || !strcmp(mode, "read") || !strcmp(mode, "hint") ||
             !strcmp(mode, "align"))) {
            lockStress(mode, seconds);
        } else {
            printf("Sidecar: usage: lockstress peek|read|hint|align [seconds]\n");
        }
    } else if (strncmp(line, "setflags", 8) == 0 && (line[8] == 0 || line[8] == ' ')) {
        // "setflags <flag> ...": post SidecarMainFlag bits into main
        // (SetFlags), taken at its next link poll (~100 ms). Flags by name
        // (interrupt) or number (0x1).
        uint32_t flags = 0;
        bool bad = false;
        char words[128];
        snprintf(words, sizeof(words), "%s", line + 8);
        for (char *save = nullptr, *w = strtok_r(words, " ", &save); w; w = strtok_r(nullptr, " ", &save)) {
            char *end = nullptr;
            const unsigned long n = strtoul(w, &end, 0);
            if (strcasecmp(w, "interrupt") == 0) flags |= static_cast<uint32_t>(SidecarMainFlag::Interrupt);
            else if (strcasecmp(w, "screenshot") == 0) flags |= static_cast<uint32_t>(SidecarMainFlag::Screenshot);
            else if (end != w && *end == 0) flags |= static_cast<uint32_t>(n);
            else bad = true;
        }
        if (bad || flags == 0) {
            printf("Sidecar: setflags <flag> ...: interrupt (0x1), screenshot (0x2), or a number\n");
        } else {
            // Main is the priority peer: its own commands (SIO ...) preempt
            // ours; serve them and ask again. A repeat after a lost answer
            // is harmless (main ORs the bits in). Up to 3 s.
            uint32_t pending = 0;
            const SidecarResult r = setMainFlagsRetry(flags, &pending);
            if (r == SidecarResult::Ok)
                printf("Sidecar: setflags %#x: main has them (pending %#x)\n", (unsigned)flags, (unsigned)pending);
            else
                printf("Sidecar: setflags %#x: no answer from main (%d)\n", (unsigned)flags, (int)r);
        }
    } else if (strncmp(line, "config", 6) == 0 && (line[6] == 0 || line[6] == ' ')) {
        configCommand(line + 6);
    } else if (strcmp(line, "net") == 0) {
        sidecarNetReport();
    } else if (strcmp(line, "telnet") == 0) {
        printf("Sidecar console stream: %s, opens %u, closes %u, rx %u (dropped %u), tx %u, queued %u\n",
               consoleStream.isOpen() ? "open" : "closed", (unsigned)consoleStream.opens(),
               (unsigned)consoleStream.closes(), (unsigned)consoleStream.rxBytes(),
               (unsigned)consoleStream.rxDropped(), (unsigned)consoleStream.txBytes(),
               (unsigned)consoleStream.txQueued());
    } else if (strncmp(line, "telnet send ", 12) == 0) {
        // Type a line at main (a newline at the end: the Atari's EOL).
        const std::string text = std::string(line + 12) + "\n";
        const uint32_t n = consoleStream.write(reinterpret_cast<const uint8_t *>(text.data()), text.size());
        printf("Sidecar telnet: queued %u of %u bytes\n", (unsigned)n, (unsigned)text.size());
    } else if (strcmp(line, "link") == 0) {
        printf("Sidecar: link v2: served %u, preempted %u, version mismatches %u\n",
               (unsigned)service.served(), (unsigned)service.preempted(),
               (unsigned)service.versionMismatches());
    } else if (strcmp(line, "atari") == 0 || strncmp(line, "atari ", 6) == 0) {
        // The Atari's RESET line (GPIO3: atariReset.h, a bodge wire on the
        // DevKitC carrier): hold, release, or a pulse (default 100 ms).
        int ms = 100;
        if (strcmp(line, "atari hold") == 0) {
            atariReset::hold();
        } else if (strcmp(line, "atari release") == 0) {
            atariReset::release();
        } else if (strncmp(line, "atari reset", 11) == 0) {
            sscanf(line + 11, "%d", &ms);
            atariReset::pulse(ms);
            printf("Sidecar: Atari RESET pulsed for %d ms\n", ms);
        } else if (strcmp(line, "atari") != 0) {
            printf("Sidecar: usage: atari [hold|release|reset [<ms>]]\n");
        }
        printf("Sidecar: Atari RESET (GPIO3) %s\n", atariReset::held() ? "HELD low" : "released");
    } else if (strcmp(line, "reset") == 0) {
        resumeFromHalt("reset");
        runEnd("reset");
        printf("Sidecar: resetting main\n");
        mainReset::reset();
    } else if (strncmp(line, "quickpick", 9) == 0 && (line[9] == 0 || line[9] == ' ')) {
        quickPickCommand(line + 9);
    } else if (strcmp(line, "reboot") == 0) {
        resumeFromHalt("reboot");
        mainSafeReboot("the console's reboot");
#ifndef CSIM
    } else if (strcmp(line, "report") == 0) {
        sidecarSamplerRequestReport();
    } else if (strcmp(line, "sample") == 0 || strncmp(line, "sample ", 7) == 0) {
        // The bus sampler's periods, as main's SystemControl drives them.
        unsigned category = 0;
        if (strncmp(line, "sample on", 9) == 0) {
            sscanf(line + 9, "%u", &category);
            sidecarSamplerControl(SidecarSamplerAction::Start, static_cast<uint8_t>(category));
        } else if (strcmp(line, "sample off") == 0) {
            sidecarSamplerControl(SidecarSamplerAction::Stop, 0);
        } else if (strcmp(line, "sample report") == 0) {
            sidecarSamplerControl(SidecarSamplerAction::Report, 0);
        } else if (strncmp(line, "sample totals", 13) == 0) {
            unsigned which = 255;   // all
            sscanf(line + 13, "%u", &which);
            sidecarSamplerControl(SidecarSamplerAction::Totals, static_cast<uint8_t>(which));
        } else if (strncmp(line, "sample clear", 12) == 0) {
            unsigned which = 255;
            sscanf(line + 12, "%u", &which);
            sidecarSamplerControl(SidecarSamplerAction::ClearTotals, static_cast<uint8_t>(which));
        } else if (strcmp(line, "sample") != 0) {
            printf("Sidecar: usage: sample [on [<category>]|off|report|totals [<category>]|clear [<category>]]\n");
        }
        sidecarSamplerStatus();
    } else if (strcmp(line, "update") == 0 || strncmp(line, "update ", 7) == 0) {
        resumeFromHalt("update");
        runEnd("update");
        updateStart(line[6] ? line + 7 : nullptr);
    } else if (strncmp(line, "cp ", 3) == 0) {
        char src[96], dst[96];
        if (sscanf(line + 3, "%95s %95s", src, dst) == 2)
            copyCommand(src, dst);
        else
            printf("Sidecar: usage: cp <src> <dst>, e.g. cp /sd/d1.atr.gz main:/spiffs/d1.atr.gz "
                   "(\"main:\" a file on main, in diagnostic mode; no prefix or \"sidecar:\" here)\n");
    } else if (strncmp(line, "gunzip ", 7) == 0) {
        char src[64], dst[64];
        if (sscanf(line + 7, "%63s %63s", src, dst) == 2)
            gunzipFile(src, dst);
        else
            printf("Sidecar: usage: gunzip <src> <dst>, e.g. gunzip /sd/d1.atr.gz /sd/d1.atr\n");
    } else if (strncmp(line, "rm ", 3) == 0) {
        removeCommand(line + 3);
    } else if (strcmp(line, "ls") == 0 || strncmp(line, "ls ", 3) == 0) {
        listCommand(line[2] ? line + 3 : "/sd");
    } else if (strncmp(line, "hash ", 5) == 0) {
        hashCommand(line + 5);
    } else if (strcmp(line, "hang yes") == 0 || strcmp(line, "hang masked yes") == 0) {
        // A test of the service watchdog (WDT_TEST.cfg): the service loop
        // spins until it fires (120 s), with core 1's interrupts masked for
        // "masked" (as a hang inside a spinlock would be).
        const bool masked = strncmp(line, "hang masked", 11) == 0;
        printf("Sidecar: hang%s: the service loop stops here; its watchdog should fire in %u s\n",
               masked ? " masked" : "", (unsigned)(kServiceWatchdogMs / 1000));
        fflush(stdout);
        if (masked) portDISABLE_INTERRUPTS();
        for (;;) {
            asm volatile("nop");
        }
    } else if (strcmp(line, "flash") == 0 || strncmp(line, "flash ", 6) == 0) {
        [[maybe_unused]] WatchdogOff off;   // a whole-chip erase or a flash of main: minutes
        flashCommand(line + 5);
    } else if (strcmp(line, "sdformat yes") == 0) {
        [[maybe_unused]] WatchdogOff off;   // a big card: a minute or more
        sdFormat();
    } else if (strcmp(line, "sdformat") == 0) {
        printf("Sidecar: sdformat erases the SD card (MBR, one FAT32 partition): type \"sdformat yes\"\n");
#endif
    } else {
        printf("Sidecar: commands: fetch test, fetch core [hash|null], corehold on|off, ping, stall <ms>, diag [ota|panic], lockstress peek|read|hint [s], link, net, telnet [send <text>], sleep <sec>, batch <file>|-abort|-status"
#ifndef CSIM
               ", reset, atari [hold|release|reset [<ms>]], report, sample [on [<cat>]|off|report|totals [<cat>]|clear [<cat>]], sdformat, cp <src> <dst>, gunzip <src> <dst>, ls [dir], rm <path>, hash <path>, flash, update [<dir>], recv <path> <size>, send <path>"
               " (cp/ls/rm/hash paths: \"main:/spiffs/...\" for main's files, in diagnostic mode)"
#endif
               "\n");
    }
}

i2slink_t *sidecarAppLink()
{
    return service.link();
}

void sidecarAppReportTiming()
{
    const SidecarPeer::ResponseTimes rt = service.responseTimes();
    printf("Sidecar response times (us), served %u:", (unsigned)service.served());
    for (size_t b = 0; b < 14; ++b) {
        if (rt.hist[b]) printf(" <%u:%u", 8u << b, (unsigned)rt.hist[b]);
    }
    printf("\n");
}

void sidecarAppBegin()
{
    mountSpiffs();
#ifndef CSIM
    mountSdCard();
#endif
    if (kEraseCore) {
        const uint32_t had = storedCoreToken(false);
        storedCoreToken(true);
        printf("Sidecar: ERASE_CORE: main's core dumps are erased, not fetched%s\n",
               had ? "; deleted the stored one" : "");
    }
    activityLedBegin();
#ifndef CSIM
    mainFlasher::releasePins();   // the flash UART's pins (Atari D5/D6): floating until a "flash"
#endif
    sio.setProcFsNodes(&procFsNodes);
#ifdef CSIM
    // The web server's storage (CSIM_WEB_ROOT: ./webfs/sd, ./webfs/spiffs)
    // first, so a path the pages show ("/sd/x.atr", a quick pick) mounts as
    // on the board; then the repo's spiffs/ as before.
    {
        const char *root = getenv("CSIM_WEB_ROOT");
        std::vector<std::string> roots{root ? root : "./webfs"};
        for (const std::string &r : sio.roots()) roots.push_back(r);
        sio.setRoots(roots);
        // Bare names: the web root's sd/ and spiffs/ only, as on the board
        // (the repo's spiffs/ is main's storage in csim: what isn't here,
        // main finds there).
        sio.setBareRoots({ roots[0] + "/sd", roots[0] + "/spiffs" });
    }
#else
    // Bare names (Sio::isBareName(): "d1.atr.gz"): the SD card, then spiffs;
    // what isn't on either, main looks for in its own spiffs.
    sio.setBareRoots({ "/sd", "/spiffs" });
#endif
    sio.setNetworkUp(sidecarNetUp);   // smb: mounts: WiFi with the profile's settings
    consoleStream.init(static_cast<uint8_t>(SidecarChannel::Console), consoleRx, kConsoleRxBytes, consoleTx,
                      kConsoleTxBytes);
    service.attachStream(consoleStream);
    screenshotStream.init(static_cast<uint8_t>(SidecarChannel::Screenshot), shotRx, kShotRxBytes, shotTx,
                          kShotTxBytes);
    service.attachStream(screenshotStream);
    // Our storage for main (a "sidecar!" cartridge image at its boot ...),
    // its paths resolved as for "sidecar!" diskSpecs.
    sidecarFiles.setResolver([](const std::string &path) { return sio.resolve(path); });
    service.setFileHandler([](SidecarCommand command, void *message) { return sidecarFiles.serve(command, message); });
    bootConfigChoose();   // before the link: main asks for it right after its boot report
    ESP_ERROR_CHECK(service.begin(sidecarLinkConfig));
#ifndef CSIM
    {
        const esp_partition_t *running = esp_ota_get_running_partition();
        esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
        esp_ota_get_state_partition(running, &state);
        selfPendingVerify = state == ESP_OTA_IMG_PENDING_VERIFY;
        uint32_t token = 0;
        memcpy(&token, esp_app_get_description()->app_elf_sha256, 4);
        printf("Sidecar: running %s (0x%06x), app %08x%s\n", running->label, (unsigned)running->address,
               (unsigned)token, selfPendingVerify ? ", new: on probation until healthy (rollback)" : "");
        if (updateRestartMagic == kUpdateRestartMagic) {
            updateRestartMagic = 0;
            // main is held in reset from this app's start and released once
            // it's ready (sidecar/main/main.cpp): no reset of its own.
            printf("UPDATE: the Sidecar restarted into its new app %08x; main boots with it\n", (unsigned)token);
        }
    }
#endif
    // The network, from the chosen configuration (bootConfigChoose()).
    SidecarNetSettings net;
    net.wifi = config.enableWifi;
    net.mdns = config.enableMdns;
    net.telnetPort = config.telnetServerPort;
    net.telnetReadonly = config.telnetServerReadonly;
    net.httpPort = config.httpServerPort;
    net.connectDelaySec = config.wifiConnectDelay > 0 ? config.wifiConnectDelay : 0;
    net.ssid = config.wifiSSID;
    net.password = config.wifiPassword;
    net.hostname = config.wifiHostname;
    sidecarNetConfigure(net, consoleStream);
#ifdef SLOT_TUNE
    // -DSLOT_TUNE=0 (boot_sidecar.sh SIDECAR_DEFINES): slot tuning off from boot.
    i2slink_test_slot_tune(service.link(), SLOT_TUNE != 0);
#endif
    {
        // -DSLOT_FAST_US=<us>, -DSLOT_TRACE=1 (csim: CSIM_SLOT_FAST_US, CSIM_SLOT_TRACE).
        unsigned fastUs = 256;
        bool trace = false;
#ifdef SLOT_FAST_US
        fastUs = SLOT_FAST_US;
#endif
#ifdef SLOT_TRACE
        trace = SLOT_TRACE != 0;
#endif
#ifdef CSIM
        if (const char *e = getenv("CSIM_SLOT_FAST_US")) fastUs = (unsigned)atoi(e);
        if (getenv("CSIM_SLOT_TRACE")) trace = true;
#endif
        i2slink_test_slot_config(service.link(), fastUs, trace);
    }
#ifdef CSIM
    // Experiment: CSIM_SYNC_MARKER=<even n> syncs the whole frame to main's
    // ring position n (i2slink_test_sync_marker()).
    if (const char *e = getenv("CSIM_SYNC_MARKER")) {
        i2slink_test_sync_marker(service.link(), atoi(e));
    }
    // CSIM_SLOT_TUNE=0: slot tuning off (on by default).
    if (const char *e = getenv("CSIM_SLOT_TUNE")) {
        i2slink_test_slot_tune(service.link(), atoi(e) != 0);
    }
#endif
    lastLogAt = esp_timer_get_time();
    nextLog = lastLogAt + 1000000;
    service.firmwareRefresh();   // the Firmware object's CRC32, now rather than on the first request

}

#ifndef CSIM
// The link's health for whoever is bringing boards up: a line when the lock
// comes or goes, and while there's none, one every 5 s with what the link's
// pins are doing (i2slink_pin_activity(): BCLK from main, main's data on RX)
// and a hint at the fault. Checked once a second. A locked link with no new
// frame for 5 s is quiet unless its BCLK has stopped (an idle link is
// normal); the pins are measured (4 ms) only then and while unlocked.
struct LinkWatch {
    bool started = false, locked = false;
    int64_t since = 0, nextCheck = 0, nextReport = 0, lastNewAt = 0;
    uint32_t lastNew = 0;
} linkWatch;

void linkWatchReport(const char *what, int64_t now)
{
    i2slink_pin_activity_t a = {};
    if (i2slink_pin_activity(sidecarLinkConfig.bclk_gpio, sidecarLinkConfig.rx_gpio, 0, &a) != ESP_OK) {
        printf("i2slink: %s for %d s (pins not measured: no PCNT unit)\n", what,
               (int)((now - linkWatch.since) / 1000000));
        return;
    }
    printf("i2slink: %s for %d s: BCLK %u.%02u MHz (GPIO%d; expect %u.%02u), RX %u edges/s (GPIO%d): %s\n",
           what, (int)((now - linkWatch.since) / 1000000), (unsigned)(a.bclk_hz / 1000000),
           (unsigned)(a.bclk_hz / 10000 % 100), sidecarLinkConfig.bclk_gpio,
           (unsigned)(32U * I2SLINK_FRAMES_PER_SECOND / 1000000), (unsigned)(32U * I2SLINK_FRAMES_PER_SECOND / 10000 % 100),
           (unsigned)a.rx_edges_per_s, sidecarLinkConfig.rx_gpio, i2slink_pin_diagnosis(&a));
}

void linkWatchPoll(int64_t now)
{
    LinkWatch &w = linkWatch;
    if (!w.started) {
        w.started = true;
        w.since = w.lastNewAt = now;
        w.nextReport = now + 5000000;
        // The first check 2 s in: a lock found in the first fraction of a
        // second (main already running) would be announced before a capture
        // has the console again (the USB port re-enumerates after a reset).
        w.nextCheck = now + 2000000;
    }
    if (now < w.nextCheck) {
        return;
    }
    w.nextCheck = now + 1000000;
    i2slink_stats_t s;
    i2slink_stats(service.link(), &s);
    if (s.reads_new != w.lastNew) {
        w.lastNew = s.reads_new;
        w.lastNewAt = now;
    }
    if (s.locked != w.locked) {
        if (s.locked) {
            printf("i2slink: LOCKED after %d.%d s (phase %u lane %u marker %u, %u frames/s)\n",
                   (int)((now - w.since) / 1000000), (int)((now - w.since) / 100000 % 10), s.bit_phase,
                   s.byte_lane, s.marker_offset, (unsigned)I2SLINK_FRAMES_PER_SECOND);
        } else {
            printf("i2slink: lock LOST\n");
            w.nextReport = now + 5000000;
        }
        w.locked = s.locked;
        w.since = now;
    }
    if (now < w.nextReport) {
        return;
    }
    w.nextReport = now + 5000000;
    if (!s.locked) {
        linkWatchReport("NO LOCK", now);
    } else if (now - w.lastNewAt >= 5000000) {
        i2slink_pin_activity_t a = {};
        if (i2slink_pin_activity(sidecarLinkConfig.bclk_gpio, sidecarLinkConfig.rx_gpio, 0, &a) == ESP_OK &&
            a.bclk_hz == 0) {
            printf("i2slink: locked, but NO BCLK and no frame for %d s: main stopped its link (reset, "
                   "crashed, or the BCLK wire)\n", (int)((now - w.lastNewAt) / 1000000));
        }
    }
}
#endif

// The service task's stack (sidecar/main/main.cpp sizes it): its least
// headroom so far, printed when it reaches a new low under 2 KB.
unsigned serviceStackFree()
{
#ifndef CSIM
    return static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr));
#else
    return 0;   // csim: no task stacks
#endif
}

void serviceStackCheck()
{
#ifndef CSIM
    static unsigned lowest = ~0u;
    const unsigned free = serviceStackFree();
    if (free < lowest) {
        lowest = free;
        if (free < 2048)
            printf("Sidecar: WARNING: the service task's stack has had only %u bytes free\n", free);
    }
#endif
}

// Main's link watchdog (mainWatchArmed, above).
constexpr int kMainWatchMarginSec = 30;   // beyond main's own timeouts (below)
void mainWatchPoll(int64_t now)
{
    if (silenceResetPending && now >= silenceResetDeadline) {
        silenceResetPending = false;
        printDone(kDoneMainSilentNoBoot, "main silent for %d s on the link; reset, and no boot report in 20 s",
                  silenceSec);
        halted = true;
        return;
    }
    // Longer than main's own IO and watchdog timeouts, so a main that is
    // stuck but still counting gets to its own failure exit (report, DONE,
    // core dump: -11 here) first; this catches only a main that can't.
    const int mainTimeoutSec = config.ioTimeoutSec > config.wdTimeoutSec ? config.ioTimeoutSec : config.wdTimeoutSec;
    const int watchSec = mainTimeoutSec + kMainWatchMarginSec;
    if (!mainWatchArmed || config.ioTimeoutSec <= 0 ||
        now - lastMainCommandUs < int64_t(watchSec) * 1000000)
        return;
    mainWatchArmed = false;
    silenceSec = static_cast<int>((now - lastMainCommandUs) / 1000000);
    i2slink_stats_t s;
    i2slink_stats(service.link(), &s);
    printf("MAIN_LINK_SILENT: no command from main for %d s (main's own timeouts %d s, +%d): it hung or lost the link; "
           "this end %s; resetting main into diagnostic mode to look for a core dump\n",
           silenceSec, mainTimeoutSec, kMainWatchMarginSec, s.locked ? "locked" : "UNLOCKED");
    fflush(stdout);
#ifndef CSIM
    nextBootFlags |= static_cast<uint8_t>(SidecarDiagnosticFlag::Diagnostic);
    silenceResetPending = true;
    silenceResetDeadline = now + 20 * 1000000;
    mainReset::reset();
#else
    printDone(kDoneMainSilentNoReset, "main silent for %d s on the link", silenceSec);
    halted = true;
#endif
}

// The web console's queued command lines (sidecarConsoleQueue()), run here
// as the USB console runs typed ones.
static std::mutex webCommandMutex;
static std::vector<std::string> webCommands;
// ---- "update" (UpdateJob, above) ----
#ifndef CSIM
// This app's image into the spare OTA slot (inflated if .gz), made the boot
// slot. False with why; the running app is untouched then.
bool installSelf(const char *path, std::string *why)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *target = esp_ota_get_next_update_partition(nullptr);
    if (!target || target == running) {
        *why = "no spare OTA slot (an old partition table: one full USB flash)";
        return false;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        *why = std::string("can't open ") + path;
        return false;
    }
    esp_ota_handle_t ota = 0;
    esp_err_t err = esp_ota_begin(target, OTA_WITH_SEQUENTIAL_WRITES, &ota);
    if (err != ESP_OK) {
        fclose(f);
        *why = std::string("esp_ota_begin: ") + esp_err_to_name(err);
        return false;
    }
    printf("UPDATE: writing %s into %s (0x%06x)\n", path, target->label, (unsigned)target->address);
    fflush(stdout);
    const int64_t start = esp_timer_get_time();
    esp_err_t writeErr = ESP_OK;
    GzipStream gunzip([&](const uint8_t *data, size_t length) {
        writeErr = esp_ota_write(ota, data, length);
        return writeErr == ESP_OK;
    });
    const bool gzipped = hasGzipSuffix(path);
    constexpr size_t kChunk = 16 * 1024;
    std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[kChunk]);
    bool ok = buf != nullptr;
    size_t in = 0;
    while (ok) {
        const size_t n = fread(buf.get(), 1, kChunk, f);
        if (n == 0) {
            ok = !ferror(f);
            break;
        }
        in += n;
        ok = gzipped ? gunzip.push(buf.get(), n) : (writeErr = esp_ota_write(ota, buf.get(), n)) == ESP_OK;
        serviceWatchdogFeed();   // a slow card or flash: still one pass
    }
    fclose(f);
    if (ok && gzipped && !gunzip.finish()) {
        ok = false;
        *why = std::string("gzip: ") + (gunzip.error() ? gunzip.error() : "bad stream");
    }
    if (!ok) {
        if (why->empty()) *why = writeErr != ESP_OK ? std::string("write: ") + esp_err_to_name(writeErr) : "read failed";
        esp_ota_abort(ota);
        return false;
    }
    err = esp_ota_end(ota);   // validates the image
    if (err == ESP_OK) err = esp_ota_set_boot_partition(target);
    if (err != ESP_OK) {
        *why = std::string("image rejected: ") + esp_err_to_name(err);
        return false;
    }
    printf("UPDATE: %u bytes in, %u written, %d ms\n", (unsigned)in,
           (unsigned)(gzipped ? gunzip.outBytes() : in), (int)((esp_timer_get_time() - start) / 1000));
    return true;
}
#endif

bool fileExists(const std::string &path)
{
    struct stat st;
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

// Main runs the update's app (token): a different app staged at
// kFirmwarePath (boot.sh -sc's) would OTA main back to it at the next boot
// once this app restarts (firmwarePath back to kFirmwarePath): removed.
void dropStaleStagedApp(uint32_t token)
{
    const uint32_t staged = stagedAppToken(AtariService::kFirmwarePath);
    if (staged == 0 || staged == token) return;
    if (service.firmwarePath == AtariService::kFirmwarePath) service.setFirmwarePath(AtariService::kFirmwarePath);
    if (unlink(AtariService::kFirmwarePath) == 0)
        printf("UPDATE: removed %s (app %08x): main runs %08x now\n", AtariService::kFirmwarePath, (unsigned)staged,
               (unsigned)token);
    else
        printf("UPDATE: couldn't remove %s (app %08x): %s\n", AtariService::kFirmwarePath, (unsigned)staged, strerror(errno));
}

void updateStart(const char *arg)
{
    if (updateJob.phase != UpdateJob::Phase::Idle) {
        printf("UPDATE_FAILED: an update is already running\n");
        return;
    }
    UpdateJob job;
    std::vector<std::string> dirs;
    if (arg && *arg) dirs.push_back(arg);
    else dirs = {"/sd/update", "/spiffs/update"};
    for (const std::string &d : dirs) {
        const std::string m = d + "/main.bin.gz", g = d + "/sidecar.bin.gz", b = d + "/sidecar.bin";
        if (fileExists(m)) job.mainSrc = m;
        if (fileExists(g)) job.selfSrc = g;
        else if (fileExists(b)) job.selfSrc = b;
        if (!job.mainSrc.empty() || !job.selfSrc.empty()) break;
    }
    if (job.mainSrc.empty() && job.selfSrc.empty()) {
        printf("UPDATE_FAILED: no main.bin.gz or sidecar.bin[.gz] in %s\n", arg && *arg ? arg : "/sd/update or /spiffs/update");
        return;
    }
#ifndef CSIM
    if (!job.selfSrc.empty()) {
        const uint32_t want = stagedAppToken(job.selfSrc.c_str());
        uint32_t have = 0;
        memcpy(&have, esp_app_get_description()->app_elf_sha256, 4);
        if (want == 0) {
            printf("UPDATE_FAILED: %s isn't an app image\n", job.selfSrc.c_str());
            return;
        }
        if (want == have) {
            printf("UPDATE: the Sidecar already runs %08x (%s): not reinstalled\n", (unsigned)have, job.selfSrc.c_str());
            job.selfSrc.clear();
        }
    }
#else
    job.selfSrc.clear();   // csim: no OTA of this app
#endif
    if (!job.mainSrc.empty()) {
        job.mainToken = stagedAppToken(job.mainSrc.c_str());
        if (job.mainToken == 0) {
            printf("UPDATE_FAILED: %s isn't an app image\n", job.mainSrc.c_str());
            return;
        }
        if (mainBootSeen && bootStatus.appVersion == job.mainToken) {
            printf("UPDATE: main already runs %08x (%s): not reinstalled\n", (unsigned)job.mainToken, job.mainSrc.c_str());
            dropStaleStagedApp(job.mainToken);
            job.mainSrc.clear();
        }
    }
    if (job.mainSrc.empty() && job.selfSrc.empty()) {
        printf("UPDATE_DONE: nothing to do (both already current)\n");
        return;
    }
    if (!job.mainSrc.empty()) {
        // Served where it is (no copy into spiffs), until this app restarts.
        service.setFirmwarePath(job.mainSrc);
        otaAskedFor = 0;   // a fresh try at it
        printf("UPDATE: main %08x staged from %s; resetting main to install it%s\n", (unsigned)job.mainToken,
               job.mainSrc.c_str(), job.selfSrc.empty() ? "" : " (then the Sidecar)");
        job.phase = UpdateJob::Phase::Main;
        job.deadlineUs = esp_timer_get_time() + kUpdateMainUs;
        updateJob = job;
        mainSafeReboot("the update");   // the 6502 parked first, then the reset
    } else {
        printf("UPDATE: main not updated; the Sidecar from %s\n", job.selfSrc.c_str());
        job.phase = UpdateJob::Phase::Self;
        job.selfNow = true;
        updateJob = job;
    }
}

// Main's SetFlags, retried for up to 3 s: main is the priority peer, so
// its own commands (SIO ...) preempt ours; serve them and ask again. A
// repeat after a lost answer is harmless (main ORs the bits in).
// A Reboot's retries stop as soon as main shows it took one (WarmRestart or
// RebootReady, served in between): an attempt can reach main and still come
// back Preempted, and a retry landing after a warm restart's rebuild was a
// second reboot (.6, Castle Wolfenstein's quick pick: 80 attempts, a warm
// restart 2 s into the new boot, 2026-12-12). Ok then, *taken set.
SidecarResult setMainFlagsRetry(uint32_t flags, uint32_t *pending, bool *taken)
{
    SidecarResult r = SidecarResult::Timeout;
    const bool reboot = (flags & static_cast<uint32_t>(SidecarMainFlag::Reboot)) != 0;
    const bool warmBefore = warmRestartPending, readyBefore = rebootReadyPending;
    if (taken) *taken = false;
    for (const int64_t end = esp_timer_get_time() + 3000000; esp_timer_get_time() < end;) {
        if (reboot && ((warmRestartPending && !warmBefore) || (rebootReadyPending && !readyBefore))) {
            printf("SETFLAGS: flags %08x: main took the reboot (%s); no more retries\n", (unsigned)flags,
                   warmRestartPending ? "WarmRestart" : "RebootReady");
            if (taken) *taken = true;
            return SidecarResult::Ok;
        }
        r = service.setMainFlags(flags, pending, 500000);
        if (r != SidecarResult::Ok)
            printf("SETFLAGS: flags %08x: attempt failed (%d)%s\n", (unsigned)flags, (int)r,
                   r == SidecarResult::LinkFault ? "" : "; retrying (main may take the flags twice)");
        if (r == SidecarResult::Ok || r == SidecarResult::LinkFault) break;
        if (r == SidecarResult::Preempted) service.serviceOnce();
    }
    return r;
}

// A safe reboot of main under a running Atari (the console's "reboot", the
// CONFIG page's Boot now, an update's install): SetFlags Reboot has main
// park the 6502 in its own RAM at its next IRQ call (RES_FLAG_PARK), then
// it sets RebootReady and this resets it (rebootPoll()); main's next boot
// catches the parked 6502 and cold-starts it. A plain reset if main doesn't
// take the flag (diagnostic mode, an old app, no link), or after
// kRebootWaitUs without RebootReady (an Atari that's off, or that never
// takes the IRQ: interrupts masked, the PBI device unselectable).
static constexpr int64_t kRebootWaitUs = 5000000;
static int64_t rebootDeadlineUs = 0;   // 0: none waited for
void mainSafeReboot(const char *why)
{
    uint32_t pending = 0;
    bool taken = false;
    const SidecarResult r = setMainFlagsRetry(
        static_cast<uint32_t>(SidecarMainFlag::Reboot) | static_cast<uint32_t>(SidecarMainFlag::Interrupt), &pending,
        &taken);
    if (r != SidecarResult::Ok) {
        printf("REBOOT: %s: main didn't take the flag (%d); resetting it\n", why, (int)r);
        ++runReboots;
        ++runRebootsPlain;
        mainReset::reset();
        return;
    }
    printf("REBOOT: %s: main parks the 6502, then is reset\n", why);
    ++runReboots;
    if (!taken) rebootReadyPending = false;   // (taken: its RebootReady or WarmRestart is rebootPoll()'s)
    rebootDeadlineUs = esp_timer_get_time() + kRebootWaitUs;
}

static int64_t rebootResetAtUs = 0;   // RebootReady came: the reset at this time
static int64_t restartMarkAtUs = 0;   // RestartingSelf came: main restarts at about this time
void rebootPoll(int64_t now)
{
    if (warmRestartPending) {
        warmRestartPending = false;
        printf("REBOOT: main restarts warm (WarmRestart): no reset\n");
        rebootDeadlineUs = 0;
        rebootResetAtUs = 0;
        rebootReadyPending = false;
        return;
    }
    if (restartingSelfPending) {
        // Main restarts itself in 200 ms (the reboot soak, the sled loop
        // test): a timeline from now to 2 s in, 5 ms buckets (the parked
        // 6502 through main's restart, the ROM's and the bootloader's part
        // above all, and its boot); no reset from here.
        restartingSelfPending = false;
#ifndef CSIM
        const bool timeline = sidecarSamplerTimeline(2000, 5);
#else
        const bool timeline = false;
#endif
        printf("REBOOT: main restarts itself in 200 ms (RestartingSelf)%s\n",
               timeline ? " (REBOOT_TIMELINE follows)" : "");
        restartMarkAtUs = now + 200000;
        restartTimelineUntilUs = now + 2000000;
    }
    if (restartMarkAtUs && now >= restartMarkAtUs) {
        restartMarkAtUs = 0;
#ifndef CSIM
        sidecarSamplerTimelineMark("main restarts (expected)");
#endif
    }
    if (rebootDeadlineUs == 0) {
        // RebootReady without a reboot asked for: main rebooting itself
        // safely (-DRESET_AFTER): reset it the same way.
        if (!rebootReadyPending) return;
        printf("REBOOT: main asks for a reset (its own safe reboot)\n");
        rebootDeadlineUs = now + kRebootWaitUs;
    }
    if (rebootResetAtUs) {
        if (now < rebootResetAtUs) return;
        rebootResetAtUs = 0;
#ifndef CSIM
        sidecarSamplerTimelineMark();
#endif
        printf("REBOOT: resetting main\n");
    } else if (rebootReadyPending) {
        // A bus timeline from 200 ms before the reset to ~4 s after it (what
        // the parked 6502 does through main's reset), if the sampler has a
        // clock; the reset waits those 200 ms either way.
#ifndef CSIM
        const bool timeline = sidecarSamplerTimeline(4400);
#else
        const bool timeline = false;
#endif
        printf("REBOOT: main parked the 6502 (RebootReady); resetting main in 200 ms%s\n",
               timeline ? " (REBOOT_TIMELINE follows)" : "");
        rebootResetAtUs = now + 200000;
        return;
    } else if (now > rebootDeadlineUs) {
        printf("REBOOT: no RebootReady from main in %d s; resetting it anyway\n", (int)(kRebootWaitUs / 1000000));
        ++runRebootsPlain;
    } else {
        return;
    }
    rebootDeadlineUs = 0;
    rebootReadyPending = false;
    mainReset::reset();
}

void updatePoll(int64_t now)
{
    if (firmwareWatch && now - firmwareChunkAtUs > kFirmwareStallUs) {
        firmwareWatch = false;
        printf("MAIN_UPDATE_STALLED: main asked for no firmware chunk for %d s during its OTA; resetting main\n",
               (int)(kFirmwareStallUs / 1000000));
        mainReset::reset();
    }
    if (updateJob.phase == UpdateJob::Phase::Main && now > updateJob.deadlineUs) {
        printf("UPDATE_FAILED: main didn't report the new app %08x in %d s; the Sidecar not updated\n",
               (unsigned)updateJob.mainToken, (int)(kUpdateMainUs / 1000000));
        updateJob.phase = UpdateJob::Phase::Idle;
    }
    if (updateJob.phase == UpdateJob::Phase::Self && updateJob.selfNow) {
        updateJob.selfNow = false;
#ifndef CSIM
        std::string why;
        if (installSelf(updateJob.selfSrc.c_str(), &why)) {
            printf("UPDATE_DONE: restarting into the new Sidecar app (%s); main is reset once it's up\n",
                   updateJob.selfSrc.c_str());
            fflush(stdout);
            updateRestartMagic = kUpdateRestartMagic;
            vTaskDelay(pdMS_TO_TICKS(200));
            esp_restart();
        }
        printf("UPDATE_FAILED: the Sidecar's own image: %s; resetting main\n", why.c_str());
#endif
        updateJob.phase = UpdateJob::Phase::Idle;
        mainReset::reset();   // out of the diagnostic mode it waited in
    }
#ifndef CSIM
    // Rollback (CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE): a newly installed
    // app is on probation until it's healthy: up 30 s with WiFi connected
    // (or no WiFi in the profile). Not within 180 s: restart, and the
    // bootloader goes back to the previous app.
    if (selfPendingVerify) {
        const int64_t up = now;   // esp_timer: since boot
#ifdef TEST_UNHEALTHY
        // SIDECAR_DEFINES=-DTEST_UNHEALTHY=1: never healthy, to test the rollback.
        const bool healthy = false;
#else
        const bool healthy = !config.enableWifi || sidecarNetConnected();
#endif
        if (up > 30000000 && healthy) {
            selfPendingVerify = false;
            const esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
            printf("Sidecar: this app (%s) is healthy: marked valid (%s)\n", esp_ota_get_running_partition()->label,
                   esp_err_to_name(err));
        } else if (up > 180000000) {
            printf("Sidecar: this new app isn't healthy after 180 s (WiFi %s): restarting, back to the previous one\n",
                   sidecarNetConnected() ? "up" : "down");
            fflush(stdout);
            vTaskDelay(pdMS_TO_TICKS(200));
            esp_restart();
        }
    }
#endif
}

static void runWebCommands()
{
    std::vector<std::string> lines;
    {
        std::lock_guard<std::mutex> lock(webCommandMutex);
        lines.swap(webCommands);
    }
    for (const std::string &line : lines) {
        printf("web> %s\n", line.c_str());
        consoleQueuePush(line.c_str());
    }
}

// The Console stream's text: the ATARI: log (LOG_SCREEN) and the telnet
// client. A new session (main booted) starts the log's line afresh.
void consolePoll()
{
    const uint32_t nowMs = static_cast<uint32_t>(esp_timer_get_time() / 1000);
    if (consoleStream.opens() != consoleSeenOpens) {
        consoleSeenOpens = consoleStream.opens();
        consoleLog.reset();
    }
    uint8_t buf[512];
    while (const uint32_t n = consoleStream.read(buf, sizeof(buf))) {
        if (config.logScreen)
            consoleLog.feed(buf, n, nowMs);
        sidecarNetConsoleOutput(buf, n);
    }
    if (config.logScreen)
        consoleLog.poll(nowMs);
}

void screenshotPoll()
{
    if (screenshotStream.opens() != shotSeenOpens) {
        shotSeenOpens = screenshotStream.opens();
        shotBuilding.clear();
    }
    uint8_t buf[512];
    while (uint32_t n = screenshotStream.read(buf, sizeof(buf))) {
        if (shotBuilding.size() + n <= kShotMaxBytes) shotBuilding.append(reinterpret_cast<char *>(buf), n);
    }
    if (screenshotStream.closes() != shotSeenCloses) {
        shotSeenCloses = screenshotStream.closes();
        const size_t bytes = shotBuilding.size();
        const bool whole = shotBuilding.find("screenshot: end ") != std::string::npos;
        {
            std::lock_guard<std::mutex> lock(shotMutex);
            shotLatest.swap(shotBuilding);
            ++shotSeq;
        }
        shotBuilding.clear();
        printf("Sidecar: screenshot %u from main: %u bytes%s\n", (unsigned)shotSeq, (unsigned)bytes,
               whole ? "" : " (INCOMPLETE: no end record)");
    }
}

bool sidecarScreenshotLatest(std::string *text, uint32_t *seq)
{
    std::lock_guard<std::mutex> lock(shotMutex);
    if (shotSeq == 0) return false;
    *text = shotLatest;
    *seq = shotSeq;
    return true;
}

void sidecarAppPoll()
{
    serviceWatchdogFeed();
    // Other periodic Sidecar work goes here, alongside service(). SPIFFS
    // garbage-collects inline, inside a write (seconds, at worst): a long
    // stall the host's SIO wait has to cope with, which is a test worth
    // keeping.
    if (halted) {
#ifndef CSIM
        pollConsole();
#endif
        runWebCommands();
        consoleQueuePoll();
        // The web pages' main: work too: without it a request waiting on
        // sidecarRunInServiceLoop() (/files/status...) blocked forever, and
        // with it the whole web server (one request at a time).
        runServiceJob();
        return;
    }
    runWebCommands();
    consoleQueuePoll();
    if (service.service())
        lastMainCommandUs = esp_timer_get_time();   // main's link watchdog: any command main sends
    if (diskSnapshotPending) {   // main's failure DONE: the disks, before anything remounts them
        diskSnapshotPending = false;
        printMainOut();   // main's report and DONE first: on the console whatever the copy does
        char why[64];
        snprintf(why, sizeof(why), "%s", diskSnapshotWhy);
        diskSnapshotTake(why);
    }
    if (bootCompletePending) {
        bootCompletePending = false;
        bootExpectedAtUs = 0;
        atariReset::release();
        printf("Sidecar: main reports BOOT COMPLETE: the Atari's RESET released\n");
        if (!bootBatchPending.empty()) {
            consoleQueuePush(("batch " + bootBatchPending).c_str());
            bootBatchPending.clear();
        }
    }
    if (bootExpectedAtUs != 0 && esp_timer_get_time() >= bootExpectedAtUs) {
        bootExpectedAtUs = 0;
        printf("BOOT_EXPECTED_COMPLETE: main's boot report %d s ago was a normal boot (no core, no "
               "OTA, no diagnostic mode), and its BOOT COMPLETE hasn't come\n",
               (int)(kBootExpectedUs / 1000000));
    }
    printMainOut();
    if (runSummaryPending) {   // after main's DONE line
        runSummaryPending = false;
        runEnd("main's DONE");
    }
    static int64_t startupReportAt = 0;   // the startup summary, 5 s after main's boot report
    if (bootStatusPending) {
        bootStatusPending = false;
        handleBootReport();
        startupReportAt = esp_timer_get_time() + 5000000;
    }
    // The telnet stream: one frame per pass (main serves our commands in its
    // link poll); after a miss, wait before trying again.
    if (consoleStream.pending() && esp_timer_get_time() >= consolePumpAfter &&
        !consoleStream.pump(service, 300000)) {
        consolePumpAfter = esp_timer_get_time() + 100000;
    }
    consolePoll();
    sidecarNetPoll();
    screenshotPoll();
    runServiceJob();   // the web pages' work for main's files (sidecarRunInServiceLoop())
#ifndef CSIM
    pollConsole();
#endif
    const int64_t now = esp_timer_get_time();
    activityLedPoll(now, service.link());
    if (startupReportAt && now >= startupReportAt) {
        // The link's initial conditions, for tying a later failure (a soak)
        // to them: this end's lock, its TX shift, main's report of its own
        // lock, and what slot tuning has done so far.
        startupReportAt = 0;
        i2slink_stats_t s;
        i2slink_stats(service.link(), &s);
        uint32_t delay = 0, gen = 0;
        const bool ok = i2slink_report_decode(s.peer_report, &delay, &gen);
        printf("Sidecar: startup: lock %s phase %u lane %u marker %u | TX shift %u, realigns %u | main's lock %s "
               "marker %u phase/lane %u | moves made %u | slot samples %u tunes %u, "
               "last window wait us lo %u mean %u hi %u, response med %u | service stack free %u, "
               "internal heap free %u\n",
               s.locked ? "locked" : "UNLOCKED", s.bit_phase, s.byte_lane, s.marker_offset, (unsigned)s.tx_shift,
               (unsigned)s.realigns, ok ? "ok" : "BAD",
               (unsigned)((delay / 8U + I2SLINK_VSYNC_BYTES) % I2SLINK_CYCLE_BYTES), (unsigned)(delay % 16U),
               (unsigned)s.moves, (unsigned)s.slot_samples, (unsigned)s.slot_tunes, s.slot_wait_lo, s.slot_wait_mean,
               s.slot_wait_hi, s.slot_resp_med, serviceStackFree(),
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    }
#ifndef CSIM
    linkWatchPoll(now);
#endif
    mainWatchPoll(now);
    updatePoll(now);
    rebootPoll(now);
    if (now >= nextLog) {
        nextLog = now + kLogIntervalUs;
        serviceStackCheck();
        const unsigned secs = static_cast<unsigned>((now - lastLogAt + 500000) / 1000000);
        lastLogAt = now;
        // Deltas over the interval (secs), then totals.
        i2slink_stats_t s;
        i2slink_stats(service.link(), &s);
#if I2SLINK_STATS_LOG
        // -DI2SLINK_STATS_LOG=1 (boot.sh passes it to this build too): the
        // link's counters every 20 s. Off by default (quiet soak logs).
#define D(f) (unsigned)(s.f - lastStats.f)
#define C(f) (unsigned)(counts.f - lastCounts.f)
        ESP_LOGI(TAG, "%us: nop=%u sio=%u cio=%u | frames rx=%u tx=%u | reads{timeout=%u "
                 "torn=%u crc=%u nolock=%u stalled=%u} framing=%u jumps=%u | total nop=%u "
                 "sio=%u cio=%u rx=%u tx=%u locks=%u fb=%u | die %s C",
                 secs, C(nop), C(sio), C(cio), D(reads_new), D(writes), D(reads_timeout),
                 D(reads_torn), D(reads_crc), D(reads_no_lock), D(reads_stalled), D(framing),
                 D(jumps), (unsigned)counts.nop, (unsigned)counts.sio, (unsigned)counts.cio,
                 (unsigned)s.reads_new, (unsigned)s.writes, (unsigned)s.locks,
                 (unsigned)s.locks_fallback, dieTempText().c);
        {
            uint32_t delay = 0, gen = 0;
            const bool ok = i2slink_report_decode(s.peer_report, &delay, &gen);
            ESP_LOGI(TAG, "%us sync: target %d shift %u realigns +%u (%u) | main report %s delay %u "
                     "(marker %u phase/lane %u) gen %u torn %u",
                     secs, (int)s.sync_target, (unsigned)s.tx_shift, D(realigns), (unsigned)s.realigns,
                     ok ? "ok" : "BAD", (unsigned)delay,
                     (unsigned)((delay / 8U + I2SLINK_VSYNC_BYTES) % I2SLINK_CYCLE_BYTES), (unsigned)(delay % 16U),
                     (unsigned)gen, (unsigned)s.peer_torn);
            {
                static SidecarPeer::ResponseTimes lastRt = {};
                const SidecarPeer::ResponseTimes rt = service.responseTimes();
                {
                    char line[200];
                    int len = 0;
                    for (size_t b = 0; b < 14; ++b) {
                        const unsigned c = (unsigned)(rt.hist[b] - lastRt.hist[b]);
                        if (c) len += snprintf(line + len, sizeof(line) - len, " <%u:%u", 8u << b, c);
                    }
                    if (len) ESP_LOGI(TAG, "%us response times (us):%s", secs, line);
                }
                lastRt = rt;
            }
            ESP_LOGI(TAG, "%us moves: announced +%u made +%u dropped +%u | followed +%u", secs,
                     D(moves_announced), D(moves), D(moves_dropped), D(moves_followed));
            if (s.slot_tune) {
                ESP_LOGI(TAG, "%us slot: samples +%u misses +%u unknown +%u tunes %u | wait us lo %u mean %u "
                         "med %u hi %u, response med %u us",
                         secs, D(slot_samples), D(slot_misses), D(slot_unknown), (unsigned)s.slot_tunes,
                         s.slot_wait_lo, s.slot_wait_mean, s.slot_wait_med, s.slot_wait_hi, s.slot_resp_med);
            }
        }
#undef D
#undef C
#else
        (void)secs;
#endif  // I2SLINK_STATS_LOG
        lastStats = s;
        lastCounts = counts;
    }
}

// ---- The web console's output ring: a copy of everything printed. ----
namespace {
constexpr size_t kConsoleRingBytes = 64 * 1024;
#ifndef CSIM
// On the board the ring lives in .noinit DRAM: a panic's (or a watchdog's)
// reset leaves it as it was, so the next boot keeps the previous boot's
// console (sidecarConsolePrev(): GET /console/prev) for the crash's bundle.
// valid = magic ^ total, written with every append: a header that doesn't
// match (a power-on's random DRAM) means no previous console.
struct ConsoleKeep {
    uint32_t magic;
    uint32_t valid;
    uint64_t total;   // bytes ever written, this boot
    char data[kConsoleRingBytes];
};
constexpr uint32_t kConsoleKeepMagic = 0x436f6e73;   // "Cons"
__NOINIT_ATTR ConsoleKeep consoleKeep;
char *consoleRing = nullptr;
uint64_t &consoleTotal = consoleKeep.total;
inline void consoleKeepSeal() { consoleKeep.valid = consoleKeep.magic ^ static_cast<uint32_t>(consoleKeep.total); }
#else
char *consoleRing = nullptr;
uint64_t consoleTotal = 0;   // bytes ever written
inline void consoleKeepSeal() {}
#endif
// The previous boot's console, oldest first (PSRAM; none in csim).
char *consolePrev = nullptr;
size_t consolePrevLen = 0;
// The ring's lock: a spinlock, not a mutex. printf() can come from anywhere
// (inside a critical section too), and a FreeRTOS mutex taken there breaks
// the kernel's state; the critical section here is a short memcpy.
#ifndef CSIM
portMUX_TYPE consoleSpin = portMUX_INITIALIZER_UNLOCKED;
struct ConsoleLock {
    ConsoleLock() { portENTER_CRITICAL_SAFE(&consoleSpin); }
    ~ConsoleLock() { portEXIT_CRITICAL_SAFE(&consoleSpin); }
};
#else
std::mutex consoleMutex;
struct ConsoleLock {
    std::lock_guard<std::mutex> lock{consoleMutex};
};
#endif

void consoleRingAppend(const char *buf, size_t n)
{
    if (!consoleRing) return;
    ConsoleLock lock;
    for (size_t done = 0; done < n;) {
        const size_t at = consoleTotal % kConsoleRingBytes;
        const size_t k = std::min(n - done, kConsoleRingBytes - at);
        memcpy(consoleRing + at, buf + done, k);
        done += k;
        consoleTotal += k;
    }
    consoleKeepSeal();
}

#ifndef CSIM
extern "C" void console_tee_install(void (*sink)(const char *data, size_t length));   // consoleTee.c
#else
// csim: stdout through a glibc cookie stream that writes to the real stdout
// and copies into the ring, the board's consoleTee.c in miniature. Both apps
// (and atari800) print to the one stdout here, which matches the board's
// console closely enough: main's output reaches the Sidecar's console too.
FILE *csimRealStdout = nullptr;
ssize_t csimTeeWrite(void *, const char *buf, size_t n)
{
    consoleRingAppend(buf, n);
    return static_cast<ssize_t>(fwrite(buf, 1, n, csimRealStdout));
}
int csimTeeClose(void *) { return 0; }
#endif
}  // namespace

void sidecarConsoleTeeBegin()
{
#ifndef CSIM
    // Internal RAM (.noinit DRAM), not PSRAM: a copy into PSRAM faults if it
    // ever runs with the cache off (a flash operation). The previous boot's
    // ring first, if this reset kept it (not a power-on or a brownout): its
    // bytes oldest first into PSRAM, then the ring starts again.
    const esp_reset_reason_t reason = esp_reset_reason();
    if (reason != ESP_RST_POWERON && reason != ESP_RST_BROWNOUT && consoleKeep.magic == kConsoleKeepMagic &&
        consoleKeep.valid == (kConsoleKeepMagic ^ static_cast<uint32_t>(consoleKeep.total)) && consoleKeep.total > 0) {
        const uint64_t total = consoleKeep.total;
        const size_t len = total < kConsoleRingBytes ? static_cast<size_t>(total) : kConsoleRingBytes;
        consolePrev = static_cast<char *>(heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (consolePrev) {
            const size_t start = static_cast<size_t>((total - len) % kConsoleRingBytes);
            const size_t first = std::min(len, kConsoleRingBytes - start);
            memcpy(consolePrev, consoleKeep.data + start, first);
            memcpy(consolePrev + first, consoleKeep.data, len - first);
            consolePrevLen = len;
        }
    }
    consoleKeep.magic = kConsoleKeepMagic;
    consoleKeep.total = 0;
    consoleKeepSeal();
    consoleRing = consoleKeep.data;
    // picolibc: stdout is one global FILE * for every task.
    console_tee_install(consoleRingAppend);
#else
    if (!consoleRing) consoleRing = static_cast<char *>(malloc(kConsoleRingBytes));
    if (!csimRealStdout) {
        fflush(stdout);
        csimRealStdout = fdopen(dup(fileno(stdout)), "w");
        setvbuf(csimRealStdout, nullptr, _IONBF, 0);   // the tee stream buffers; this one passes through
        cookie_io_functions_t io = {nullptr, csimTeeWrite, nullptr, csimTeeClose};
        if (FILE *tee = fopencookie(nullptr, "w", io)) {
            setvbuf(tee, nullptr, _IOLBF, 4096);
            stdout = tee;
        }
    }
#endif
}

size_t sidecarConsoleRead(uint64_t since, char *out, size_t max, uint64_t *next, uint64_t *lost)
{
    ConsoleLock lock;
    const uint64_t oldest = consoleTotal > kConsoleRingBytes ? consoleTotal - kConsoleRingBytes : 0;
    *lost = since < oldest ? oldest - since : 0;
    if (since < oldest) since = oldest;
    if (since > consoleTotal) since = consoleTotal;   // a client ahead of us (the Sidecar restarted)
    size_t n = 0;
    while (n < max && since + n < consoleTotal) {
        const size_t at = (since + n) % kConsoleRingBytes;
        const size_t k = std::min<uint64_t>({max - n, consoleTotal - (since + n), kConsoleRingBytes - at});
        memcpy(out + n, consoleRing + at, k);
        n += k;
    }
    *next = since + n;
    return n;
}

size_t sidecarConsolePrev(const char **data)
{
    *data = consolePrev;
    return consolePrevLen;
}

uint64_t sidecarConsoleTotal()
{
    ConsoleLock lock;
    return consoleTotal;
}

bool sidecarConsoleQueue(const std::string &line, std::string *why)
{
    if (line.empty() || line.size() >= 256) {
        *why = "empty, or 256 bytes or more";
        return false;
    }
    if (line.rfind("recv ", 0) == 0 || line.rfind("send ", 0) == 0) {
        *why = "recv/send move file data over the USB console; use /files/put and /files/get";
        return false;
    }
    std::lock_guard<std::mutex> lock(webCommandMutex);
    if (webCommands.size() >= 16) {
        *why = "the queue is full";
        return false;
    }
    webCommands.push_back(line);
    return true;
}
