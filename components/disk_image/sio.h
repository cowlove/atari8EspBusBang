#pragma once

// Sio: the Atari's SIO disk drives D1: through D8:, shared by the host app
// (main/) and the Sidecar app (sidecar/).
//
// It owns the eight drives: mount() parses a diskSpec (the string that
// says what a drive holds) and creates the DiskImage for it. Later it will
// also take the SIO DCB handling that main/pbi.cpp does today, so the host
// can run SIO itself or hand the DCB to the Sidecar, which answers it with
// the same code.
//
// diskSpec syntax (suffixes are case-insensitive):
//   "/name.atr"                   ATR image: copied into PSRAM, or without
//                                 PSRAM, used in place (writes persist)
//   "/name.atr.gz"                gzipped ATR image, inflated into PSRAM (needs PSRAM)
//   "spiffs:<dir>"                SDFS image stitched from a directory's files
//   "smb://server/share[/...]"    SDFS image stitched from an SMB share;
//                                 needs setNetworkUp(); in main's
//                                 builds only with A8BB_WIFI (smbNetwork.h)
//   "proc:"                       DOS disk of function files; needs
//                                 setProcFsNodes()
//   "/name.img"                   raw hard-disk image (csim only)
//   "name.atr[.gz]"               a bare name (no leading '/' or '.', no
//                                 "scheme:"): looked for in the app's
//                                 bare-name roots (setBareRoots(): the
//                                 Sidecar's /sd, then /spiffs), else its
//                                 roots; main asks the Sidecar first, then
//                                 its own /spiffs (main.cpp mountDiskSpecs())
//   ""                            empty drive
// Mount options follow the path, comma-separated: "/sd/name.atr,direct".
//   direct                        a plain .atr is read and written in place
//                                 (each write synced to the file) instead of
//                                 copied into PSRAM: the storage's real
//                                 latency. Not for .atr.gz, which can only be
//                                 inflated into PSRAM. An unknown option
//                                 fails the mount.
// Every app parses the same syntax. What differs per app is only what the
// app supplies: its network and its proc: files.
//
// Paths go through the VFS, looked up in each of roots() in turn (see
// resolve()): on the boards "/name.atr" is /spiffs/name.atr, and a path on
// another mount, such as the Sidecar's SD card ("/sd/name.atr"), is used as
// given; in csim, the repo's spiffs/ directory, then a host path.

#include <string>
#include <vector>

#include "diskImage.h"

struct ProcFsFile;   // diskStitchProc.h

class Sio {
public:
    static constexpr int kDrives = 8;

    ~Sio();

    // What the diskSpecs refer to. Set these before mount().
    void setNetworkUp(void (*networkUp)());                    // "smb:"
    void setProcFsNodes(const std::vector<ProcFsFile> *nodes)  // "proc:"
    {
        procFsNodes_ = nodes;
    }

    // Mount diskSpec in drive (0 = D1:), unmounting (deleting) any image
    // already there. An empty diskSpec just empties the drive. False, with a
    // message printed, if the diskSpec is not understood or not available
    // in this app, or the image is not valid; an invalid image stays mounted
    // anyway (it reads as not ready).
    bool mount(int drive, const std::string &diskSpec);
    void unmount(int drive);
    // Every drive takes the next one's image (D1: gets D2:'s ... D8: gets
    // D1:'s), as if the disks were swapped by hand. Inline and memory only
    // (the Sio object's own pointers; main's is DRAM_ATTR), so safe from
    // IRAM code with the bus hot.
    inline __attribute__((always_inline)) void rotate()
    {
        DiskImage *d0 = disks_[0];
        for (int d = 0; d < kDrives - 1; ++d)
            disks_[d] = disks_[d + 1];
        disks_[kDrives - 1] = d0;
    }

    // The image in drive (0 = D1:), or nullptr. Safe from IRAM code: one load.
    DiskImage *disk(int drive) const { return drive >= 0 && drive < kDrives ? disks_[drive] : nullptr; }

    void reportStats();

    // Where a diskSpec's path is looked for, in order; "" is the path as
    // given. The default: {"/spiffs", ""}, or {"../../spiffs", ""} in csim.
    void setRoots(std::vector<std::string> roots) { roots_ = std::move(roots); }
    const std::vector<std::string> &roots() const { return roots_; }
    // path under the first root where it exists, or under the first root.
    // A bare name (isBareName()) with bare-name roots set: under the first
    // of those where it exists, else the first of them (not there).
    std::string resolve(const std::string &path) const;
    // Where a bare name is searched, in order (default none: the roots).
    void setBareRoots(std::vector<std::string> roots) { bareRoots_ = std::move(roots); }
    // True with *full set if the bare name is under one of them.
    bool findBare(const std::string &path, std::string *full) const;
    // A diskSpec's or cartridge's path (before any ",option") that is a
    // bare name: not empty, no leading '/' or '.', no ':' ("proc:",
    // "smb://", "spiffs:", "sidecar!" all have one or the other).
    static bool isBareName(const std::string &spec);

private:
#ifdef CSIM
    std::vector<std::string> roots_ = {"../../spiffs", ""};
#else
    std::vector<std::string> roots_ = {"/spiffs", ""};
#endif
    std::vector<std::string> bareRoots_;
    bool network_ = false;
    const std::vector<ProcFsFile> *procFsNodes_ = nullptr;
    DiskImage *disks_[kDrives] = {};
};
