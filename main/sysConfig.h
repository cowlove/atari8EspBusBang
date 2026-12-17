#pragma once

// Shared by both apps: main and the Sidecar (sidecar/main/CMakeLists.txt)
// build sysConfig.cpp and configText.cpp. Configurations are files only
// (spiffs/config/*.cfg in the repo, copied to the boards: no built-in
// profiles since 2026-11-29).
//
// BootConfig: everything a boot is configured with, what the Atari sees
// (cartridge, disks, memory layout, boot keys, interrupts) and the boards'
// own environment (timeouts, WiFi, servers, consoles). configText.cpp
// writes and reads it as a text file ("KEY=VALUE" lines), one file per
// configuration; every field is in its table. The member defaults below are
// the minimal configuration a boot falls back to with no file at all.
// SysConfig adds the build's overrides (applyBuildOverrides()).
#include <stdint.h>
#include <string>
#include <vector>
#include <functional>
#include "esp_attr.h"
#include "extMemConfig.h"

using std::string;

// A string the bus-hot code may read (the boot keys, read from core0Loop()):
// its bytes are in internal RAM, never PSRAM (main's malloc prefers PSRAM:
// CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=0) or flash (a literal). Set it cold;
// c_str() is inline, so a hot reader calls nothing in flash.
extern const char hotStrEmpty[1];
class HotStr {
    char *p_ = nullptr;
    void set(const char *s);
public:
    HotStr() {}
    HotStr(const char *s) { set(s); }
    HotStr(const HotStr &o) { set(o.p_); }
    HotStr &operator=(const HotStr &o) { if (this != &o) set(o.p_); return *this; }
    HotStr &operator=(const char *s) { set(s); return *this; }
    ~HotStr();
    const char *c_str() const { return p_ ? p_ : hotStrEmpty; }
    operator const char *() const { return c_str(); }
};

struct BootConfig {
    string cartImage;
    string diskSpec[8];
    string page6BinFile;
    string bootBatch;   // the Sidecar's: a console batch file run once main's first boot completes
    bool fakeCio = false;
    HotStr bootKeyboardInput;
    bool disablePbi = false;
    int interruptStartDelay = 10;
    volatile int interruptTicks = 240 * 1001 * 1001 / 5;  // 5Hz; <= 0 none
    int sysMonitorSec = 0;
    bool haltAvailable = false;
    int extMemSramBanks = 0;
    int baseMemSz = 2 * 1024;
    bool enableBasic = false;
    int diskIdleSwapDelay = -1;
    int diskIdleSwapRepeat = 0;
    HotStr diskIdleSwapKeys;   // the utility loop reads it with the bus hot
    ExtMemLayout::ExtMemConfig extMemConf = ExtMemLayout::NONE;
    // AUTO memory (docs/memory-autodetect.md): boot with 64K of base RAM
    // and no board banks; after the PBI-init memory probe, autoMemConfig()
    // (pbi.cpp) shrinks the base RAM to autoMinBaseRam when native RAM
    // reaches 48K and builds extended banks (ExtBankPool AUTO), leaving at
    // least autoMinFreeSram (EspConfig) bytes of internal RAM free.
    bool autoMem = false;
    int autoMinBaseRam = 2 * 1024;

    // The boards' environment (until 2026-11-29 EspConfig, outside the files).
    int runSec = -1;
    int runSecBefore = 0;   // the run's seconds before this boot (the Sidecar's, at a reboot mid-run)
    int startupDelayMs = 0;
    int ioTimeoutSec = 120, wdTimeoutSec = -1;   // the 6502 watchdog off unless a configuration asks
    uint16_t telnetServerPort = 23;
    uint16_t httpServerPort = 80;   // the Sidecar's web server; 0: none
    bool telnetServerReadonly = false;
    static constexpr uint16_t WD_DISABLE = 0xffff;
    uint16_t wdMemLoc = WD_DISABLE;
    bool enableWifi = true;
    int wifiConnectDelay = 0;
    bool enableMdns = false;
    int serialStatusSec = 6;
    int serialScreenDumpSec = 0;   // off by default: -DSCREEN_DUMP_LOG=1 (applyBuildOverrides())
    bool logScreen = false;        // ATARI: lines (DEFAULT.cfg: on; -DSCREEN_TEXT_LOG=1 forces it)
    string wifiSSID = "ClemmyNet";
    string wifiPassword = "clementine is a cat";
    string wifiHostname = "busbang-$MAC";
    int autoMinFreeSram = 16 * 1024;   // AUTO memory's internal RAM floor (autoMem)

    // configText.cpp, which documents the text form: KEY=VALUE lines, '#'
    // comments.
    // toText(): every field (with a comment line each when `comments`), or
    // with `base`, "base = <baseName>" and only the fields that differ from it.
    string toText(bool comments = true, const BootConfig *base = nullptr, const char *baseName = nullptr) const;
    // Parse text over this object's current values. A "base = <name>" line
    // (the first setting) first replaces them with resolveBase(name)'s, or
    // nothing without one (an error: BASE= needs a directory). Errors
    // ("line <n>: ...") go to errors; the other lines still apply. True if none.
    struct Error { int line; string msg; };
    typedef std::function<bool(const string &name, BootConfig &out)> BaseResolver;
    bool fromText(const char *text, std::vector<Error> *errors = nullptr, BaseResolver resolveBase = nullptr);
    // Files (VFS paths: the caller resolves them). saveFile() writes
    // <path>.part, then renames it over <path>. loadFile(): fromText() of the
    // file; false (with an Error, line 0) if it can't be read.
    bool saveFile(const char *path, bool comments = true, const BootConfig *base = nullptr, const char *baseName = nullptr) const;
    bool loadFile(const char *path, std::vector<Error> *errors = nullptr, BaseResolver resolveBase = nullptr);
    bool operator==(const BootConfig &o) const;
    bool operator!=(const BootConfig &o) const { return !(*this == o); }
};

// Boot configuration files (configText.cpp), in a directory: main's
// /spiffs/config standalone, the Sidecar's otherwise (it owns them and
// serves the chosen one to main: SidecarObject::Config).
//   <dir>/<NAME>.cfg  a configuration (its BASE= names another file here)
//   <dir>/current     the name of the one to boot ("SDX_AUTO", "QUICKPICK_PICK"):
//                     the only way a boot's configuration is chosen (the
//                     CONFIG page's Boot now, quick pick, boot.sh -bc, the
//                     console's "config current"); none: the defaults
struct BootConfigChoice {
    string name;   // what was booted ("" none chosen)
    string how;    // "current", or why it fell back
    std::vector<BootConfig::Error> errors;   // the file's, if any
};
namespace bootConfigFiles {
    constexpr const char *kCurrent = "current", *kSuffix = ".cfg";
    bool validName(const string &name);   // [A-Za-z0-9_.-], 1-31 characters, no leading '.'
    // The named configuration: <dir>/<name>.cfg (searchDirs()).
    bool load(const string &dir, const string &name, BootConfig &out, std::vector<BootConfig::Error> *errors);
    // Where load() looks for dir's configurations, in order: dir; in csim,
    // then the repo's spiffs/config (the configurations it ships, read in
    // place rather than copied into each web root).
    std::vector<string> searchDirs(const string &dir);
    // current's configuration; false if there's none or it doesn't load
    // (out is untouched then).
    bool choose(const string &dir, BootConfig &out, BootConfigChoice &choice);
    bool readName(const string &path, string &name);
    bool writeName(const string &path, const string &name);   // "" removes the file
}

class SysConfig : public BootConfig {
public:
    bool loaded = false;   // load() has run (csim: the Sidecar's coroutine waits for main's)
    SysConfig();
    void save();   // main only (main.cpp): the cart choice, to main's spiffs
    void load();   // the defaults (BootConfig's members), then applyBuildOverrides()
    // The build's and the run's overrides (RUN_SEC, CART_IMAGE, csim's
    // CSIM_RUN_SEC and web port), over whatever configuration is in.
    void applyBuildOverrides();
};

extern SysConfig config;
