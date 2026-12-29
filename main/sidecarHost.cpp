#include "a8log.h"
#include "sidecarHost.h"

#if A8BB_SIDECAR
#include "pinDefs.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <dirent.h>
#include <sys/stat.h>
#include <string>
#include "sidecar_file_server.h"   // main's files, for the Sidecar

#include "esp_timer.h"
#include "esp_cpu.h"   // esp_cpu_get_cycle_count(): SIO round-trip times
#include "esp_heap_caps.h"
#ifndef CSIM
#include "esp_app_desc.h"
#include "esp_core_dump.h"
#include "esp_flash.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "gzipStream.h"   // components/disk_image: app.bin.gz OTA
#include "esp_system.h"
#include "esp_random.h"
#include "esp_rom_sys.h"   // esp_rom_delay_us(): LINK_TEST round trips
#endif

#include "asmDefs.h"   // REQ_FLAG_*, RES_FLAG_*
#include "main.h"      // atariMem (the DCB), ioCount, lastIoSec, elapsedSec
#include "mmu.h"       // mmuCheckRangeMapped(), mmuState, pbiROM
#include "pbi.h"       // PbiIocb
#include "log.h"       // structLogs: fixed rings, safe with core 1 hot
#include "a8log_host.h"
#if A8BB_LOG_VIA_SIDECAR
#include "nanoprintf.h"   // LOGHOT()'s formatter (main/a8logFmt.cpp, in IRAM)
#endif

DRAM_ATTR SidecarHost sidecarHost;

namespace {
constexpr uint8_t kPbiCmdSio = 7;       // PbiIocb::cmd for SIO (see handlePbiRequestCold())
constexpr uint8_t kDiskDevice = 0x31;   // DDEVIC for D1:...D8: (low 7 bits)

// How long setup() waits for the Sidecar to answer (begin()).
static constexpr uint32_t kSidecarProbeUs = 3000000;
// How long one SIO command may take on the Sidecar, link faults included.
// The 6502 waits in the stack program meanwhile, with no timeout of its
// own. 6 s covers an in-place SPIFFS write that triggers garbage
// collection (seen at 2.6 s on the Sidecar); it stays far below the 17 s
// CCOUNT wrap (see sidecar.cpp), but core 0 is busy for the whole wait.
constexpr uint32_t kSioTimeoutUs = 6000000;

constexpr uint8_t kAtariTimeout = 0x8a;   // DSTATS 138: device timeout
constexpr uint8_t kAtariNak = 0x8b;       // DSTATS 139: device NAK

// The SIO commands handlePbiRequestCold() knows, by which way data moves.
// Writes: the Atari sends DBYT bytes.
inline bool sioSendsData(uint8_t command)
{
    return command == 0x50 || command == 0xd0 || command == 0x57 || command == 0x4f;
}
// Reads: the drive returns data (status: 4 bytes; the rest: DBYT).
inline bool sioReturnsData(uint8_t command)
{
    return command == 0x52 || command == 0xd2 || command == 0x53 || command == 0x4e ||
           command == 0x3f;
}
}  // namespace

CORE0_HOTSPOTS_ATTR int SidecarHost::handlePbiRequest(PbiIocb *pbiRequest)
{
    const AtariDCB *dcb = atariMem.dcb;
    // The diagnostics (the SIO record, the DCB copy) run only with the struct
    // logs on (structLogsInit()): reading d000Write and copying the data
    // bytes touches core 1's hot banks while it runs the bus. With them off,
    // handleSio() gets no record and the record is never even cleared.
    SidecarSioRecord rec;
    SidecarSioRecord *log = nullptr;
    if (structLogs) {
        log = &rec;
        rec = {};
        structLogs->dcb.add(*dcb);
        rec.unit = dcb->DUNIT;
        rec.command = dcb->DCOMND;
        rec.sector = (uint16_t)(dcb->DAUX2 << 8) | dcb->DAUX1;
        rec.addr = (uint16_t)(dcb->DBUFHI << 8) | dcb->DBUFLO;
        rec.portb = d000Write[0x301];
        rec.d1ff = d000Write[0x1ff];
        rec.path = '-';
    }
    const int result = handleSio(pbiRequest, log);
    if (log) {
        // As the 6502 will see it once handlePbiRequestHot() ORs this in
        // (result is 0 on entry); req still holds the request's flags.
        PbiIocb logged = *pbiRequest;
        logged.result |= result;
        structLogs->sidecarPbi.add(logged);
        rec.result = (uint8_t)result;
        rec.dstats = dcb->DSTATS;
        rec.link = (uint8_t)sidecar_.lastLinkStatus();
        structLogs->sidecarSio.add(rec);
    }
    return result;
}

CORE0_HOTSPOTS_ATTR int SidecarHost::handleSio(PbiIocb *pbiRequest, SidecarSioRecord *log)
{
    AtariDCB *dcb = atariMem.dcb;
    pbiRequest->y = 1;
    pbiRequest->carry = 0;   // assume fail
    lastIoSec = elapsedSec;
    ioCount++;

    const uint8_t command = dcb->DCOMND;
    const bool sends = sioSendsData(command);
    const bool returns = sioReturnsData(command);
    const uint16_t addr = (uint16_t)(dcb->DBUFHI << 8) | dcb->DBUFLO;
    const uint16_t dbyt = (uint16_t)(dcb->DBYTHI << 8) | dcb->DBYTLO;
    const uint16_t len = sends || returns ? (command == 0x53 ? 4 : dbyt) : 0;
    if (log) {
        log->len = len;
    }
    if (len > SioCommand::kDataBytes) {
        dcb->DSTATS = kAtariNak;   // bigger than a link frame (and any sector)
        return RES_FLAG_COMPLETE;
    }

    // As handlePbiRequestCold(): scatter/gather between the Atari buffer and
    // the link frame (pbiGather()/pbiScatter(), pbi.h): direct where the MMU
    // maps it, through pbiROM[0x400] for the rest (a copy-in first for a
    // write). The bus stays attached here, so check the live mmuState:
    // mmuStateSaved is only refreshed by disableBus(), and PORTB/$D1FF
    // writes since then have changed the live mapping.
    bool allCopied = false;
#ifdef CSIM
    // for csim code coverage, send half the IOs whole through COPYBUF
    static bool alternate = false;
    allCopied = alternate;
    alternate = !alternate;
#endif
    if (log && len) {
        uint16_t run = 0;
        uint8_t *mapped = allCopied ? nullptr : mmuMappedRun(mmuState, addr, len, &run);
        log->path = mapped == nullptr ? 'C' : run < len ? 'S' : 'M';   // copied, split, mapped
        log->buffer = (uint32_t)(uintptr_t)(mapped ? mapped : &pbiROM[0x400]);
    }

    SioCommand request;
    request.header.flags = 0;
    request.body = *dcb;
    if (sends && len) {
        if (!pbiGather(mmuState, pbiRequest, addr, len, request.data, allCopied)) {
            return RES_FLAG_NEED_COPYIN;
        }
        if (log) {
            for (size_t i = 0; i < sizeof(log->data) && i < len; i++) log->data[i] = request.data[i];
        }
        sioNote(mmuState, dcb->DUNIT, command, (uint16_t)((dcb->DAUX2 << 8) | dcb->DAUX1), addr, len, true,
                allCopied || (pbiRequest->req & REQ_FLAG_COPYIN) != 0, request.data);
    }
    SioResponse &response = *reinterpret_cast<SioResponse *>(&request);   // in place: one frame of stack
    const uint32_t t0 = esp_cpu_get_cycle_count();
    const SidecarResult r = sidecar_.sio(request, response, kSioTimeoutUs);
    const uint32_t ticks = esp_cpu_get_cycle_count() - t0;
    if (r != SidecarResult::Ok) {
        ++sioFailures_;
        LOGHOT("Sidecar: SIO D%d: cmd %02x sector %u lost (result %d, link status %d)\n", dcb->DUNIT,
               command, (unsigned)((dcb->DAUX2 << 8) | dcb->DAUX1), (int)r, (int)sidecar_.lastLinkStatus());
        dcb->DSTATS = kAtariTimeout;
        return RES_FLAG_COMPLETE;
    }
    ++sioRequests_;
    sioTicks_ += ticks;
    if (ticks > sioTicksMax_) sioTicksMax_ = ticks;
    dcb->DSTATS = response.body.DSTATS;
    if (response.header.status == 0) {
        return RES_FLAG_COMPLETE;   // the Sidecar's drive failed it: carry clear
    }
    pbiRequest->carry = 1;
    if (!returns || len == 0) {
        return RES_FLAG_COMPLETE;
    }
    if (log) {
        for (size_t i = 0; i < sizeof(log->data) && i < len; i++) log->data[i] = response.data[i];
    }
    const int scattered = pbiScatter(mmuState, pbiRequest, addr, len, response.data, allCopied);
    sioNote(mmuState, dcb->DUNIT, command, (uint16_t)((dcb->DAUX2 << 8) | dcb->DAUX1), addr, len, false,
            scattered == RES_FLAG_COPYOUT, response.data);
    return scattered;
}

CORE0_HOTSPOTS_ATTR bool SidecarHost::checkPbiRequestHook(PbiIocb *pbiRequest)
{
    if (pbiRequest->cmd != kPbiCmdSio) {
        return false;
    }
    const AtariDCB *dcb = atariMem.dcb;
    if ((dcb->DDEVIC & 0x7f) != kDiskDevice) {
        return false;
    }
    const uint8_t unit = dcb->DUNIT;
    return unit < 32 && ((mountedUnits_ >> unit) & 1u) != 0;
}

CORE0_HOTSPOTS_ATTR bool SidecarHost::rotateDrives()
{
    constexpr uint32_t kUnits = 0x1feu;   // DUNIT 1-8
    const uint32_t units = mountedUnits_ & kUnits;
    if (units == 0)
        return true;
    if (sidecar_.diskRotate(200000) != SidecarResult::Ok)
        return false;
    mountedUnits_ = (mountedUnits_ & ~kUnits) | ((units >> 1) & 0xfeu) | ((units & 2u) << 7);
    return true;
}

SidecarHost::ConfigFetch SidecarHost::fetchConfig(std::string &text)
{
    text.clear();
    if (sidecarTxPin < 0 || sidecarRxPin < 0) return ConfigFetch::NoSidecar;
    constexpr size_t kMaxBytes = 16 * 1024;
    const SidecarFetchResult r = sidecarFetch(sidecar_, SidecarObject::Config,
        [&](uint32_t, const uint8_t *data, uint16_t length) {
            if (text.size() + length > kMaxBytes) return false;
            text.append(reinterpret_cast<const char *>(data), length);
            return true;
        });
    if (r.link == SidecarResult::Ok && r.status == SidecarReadStatus::Unavailable) return ConfigFetch::None;
    if (r.link != SidecarResult::Ok || r.status != SidecarReadStatus::Ok || !r.consistent || !r.crcMatches) {
        LOG("Sidecar: boot config fetch: link %d, status %d, %u of %u bytes%s\n", (int)r.link, (int)r.status,
            (unsigned)r.received, (unsigned)r.size, r.consistent && r.crcMatches ? "" : ", inconsistent");
        text.clear();
        return ConfigFetch::NoSidecar;
    }
    return ConfigFetch::Got;
}

bool SidecarHost::fetchFile(const std::string &path, size_t maxSize, uint8_t **data, size_t *size)
{
    *data = nullptr;
    *size = 0;
    if (!sidecar_.present()) {
        LOG("Sidecar: %s: no Sidecar present\n", path.c_str());
        return false;
    }
    const int64_t t0 = esp_timer_get_time();
    FileOpenCommand &open = sidecar_.scratchCommand<FileOpenCommand>();
    if (path.size() >= sizeof(open.data)) {
        LOG("Sidecar: %s: path too long\n", path.c_str());
        return false;
    }
    open.body.mode = static_cast<uint8_t>(SidecarFileMode::Read);
    memcpy(open.data, path.c_str(), path.size() + 1);
    FileOpenResponse &opened = sidecar_.scratchResponse<FileOpenResponse>();
    SidecarResult r = sidecar_.transact(SidecarCommand::FileOpen, &open, &opened, 10000000);
    if (r != SidecarResult::Ok || opened.header.status != 0) {
        LOG("Sidecar: %s: open failed (%s, status %u, errno %d)\n", path.c_str(),
            r == SidecarResult::Ok ? "the Sidecar's open" : "no answer", (unsigned)opened.header.status,
            (int)opened.body.err);
        return false;
    }
    const uint32_t fileSize = opened.body.size;
    bool ok = fileSize <= maxSize;
    uint8_t *buf = nullptr;
    if (!ok) {
        LOG("Sidecar: %s: %u bytes, more than the %u wanted\n", path.c_str(), (unsigned)fileSize, (unsigned)maxSize);
    } else {
        buf = static_cast<uint8_t *>(heap_caps_malloc(fileSize + 1, MALLOC_CAP_SPIRAM));
        if (!buf) buf = static_cast<uint8_t *>(heap_caps_malloc(fileSize + 1, MALLOC_CAP_8BIT));
        ok = buf != nullptr;
        if (!ok) LOG("Sidecar: %s: no memory for %u bytes\n", path.c_str(), (unsigned)fileSize);
    }
    uint32_t offset = 0;
    while (ok && offset < fileSize) {
        uint16_t n = 0;
        SidecarReadStatus status = SidecarReadStatus::Ok;
        uint8_t chunk[ReadChunkResponse::kDataBytes];
        r = sidecar_.readChunk(SidecarObject::File, offset, chunk, &n, &status, 2000000);
        if (r == SidecarResult::Preempted) {
            continue;   // nothing else runs this early; try again
        }
        if (r != SidecarResult::Ok || status != SidecarReadStatus::Ok || n == 0 || offset + n > fileSize) {
            LOG("Sidecar: %s: read at %u failed (link %d, status %u)\n", path.c_str(), (unsigned)offset, (int)r,
                (unsigned)status);
            ok = false;
            break;
        }
        memcpy(buf + offset, chunk, n);
        offset += n;
    }
    FileCloseCommand &close = sidecar_.scratchCommand<FileCloseCommand>();
    FileCloseResponse &closed = sidecar_.scratchResponse<FileCloseResponse>();
    sidecar_.transact(SidecarCommand::FileClose, &close, &closed, 2000000);
    if (!ok) {
        heap_caps_free(buf);
        return false;
    }
    const int ms = (int)((esp_timer_get_time() - t0) / 1000);
    LOG("Sidecar: fetched %s: %u bytes in %d ms\n", path.c_str(), (unsigned)fileSize, ms);
    *data = buf;
    *size = fileSize;
    return true;
}

bool SidecarHost::mount(int unitId, const std::string &diskSpec, bool *notFound)
{
    const bool mounted = sidecar_.mount(unitId, diskSpec, 10000000, notFound);
    if (unitId >= 0 && unitId < 32) {
        const uint32_t bit = 1u << unitId;
        if (mounted && !diskSpec.empty()) {
            mountedUnits_ |= bit;
        } else {
            mountedUnits_ &= ~bit;
        }
    }
    return mounted;
}

static const char *objectName(SidecarObject object)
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

#if defined(LINK_TEST) && !defined(CSIM)
void SidecarHost::roundTripReport(bool sio, int n)
{
    constexpr int kBucketUs = 50, kBuckets = 40;   // to 2 ms; the last, the rest
    uint32_t hist[kBuckets] = {};
    uint32_t minUs = UINT32_MAX, maxUs = 0, failed = 0;
    uint64_t sumUs = 0;
    sidecar_.resetTransactTiming();
    for (int i = 0; i < n; ++i) {
        esp_rom_delay_us(esp_random() % 500);
        SidecarResult r;
        const uint32_t t0 = esp_cpu_get_cycle_count();
        if (sio) {
            SioCommand &command = sidecar_.scratchCommand<SioCommand>();
            command.body.DDEVIC = 0x31;
            command.body.DUNIT = 1;
            command.body.DCOMND = 'S';
            SioResponse &response = sidecar_.scratchResponse<SioResponse>();
            r = sidecar_.sio(command, response, 100000);
        } else {
            NopCommand command = {};
            NopResponse response;
            r = sidecar_.transact(SidecarCommand::Nop, &command, &response, 100000);
        }
        const uint32_t us = (esp_cpu_get_cycle_count() - t0) / CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
        if (r != SidecarResult::Ok) {
            ++failed;
            continue;
        }
        sumUs += us;
        minUs = us < minUs ? us : minUs;
        maxUs = us > maxUs ? us : maxUs;
        ++hist[us / kBucketUs < kBuckets ? us / kBucketUs : kBuckets - 1];
    }
    const uint32_t ok = n - failed;
    LOG("Sidecar round trip %s: %d, failed %u, us min %u mean %u max %u\n", sio ? "SIO status" : "Nop", n,
        (unsigned)failed, (unsigned)(ok ? minUs : 0), (unsigned)(ok ? sumUs / ok : 0), (unsigned)maxUs);
    char line[400];
    int len = 0;
    for (int b = 0; b < kBuckets; ++b) {
        if (hist[b]) len += snprintf(line + len, sizeof(line) - len, " %d:%u", b * kBucketUs, (unsigned)hist[b]);
    }
    LOG("Sidecar round trip %s histogram (us bucket:count):%s\n", sio ? "SIO status" : "Nop", line);
    const SidecarPeer::TransactTiming t = sidecar_.transactTiming();
    const unsigned c = t.count ? t.count : 1, mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
    LOG("Sidecar round trip %s split, mean us: call to written %u, written to response read %u\n",
        sio ? "SIO status" : "Nop", (unsigned)(t.toWritten / c / mhz), (unsigned)(t.toResponse / c / mhz));
}
#endif

#if defined(LINK_TEST) && !defined(CSIM)
void SidecarHost::slotRoundTripReport(int n, unsigned descsBefore, int delayUs)
{
    uint32_t minUs = UINT32_MAX, maxUs = 0, failed = 0, unknown = 0, early = 0;
    uint64_t sumUs = 0;
    for (int i = 0; i < n; ++i) {
        esp_rom_delay_us(esp_random() % 500);
        // descsBefore descriptors (~29 us each) before the slot, by the TX
        // DMA's register; the write lands ~4 us after the call.
        const uint32_t slot = i2slink_test_tx_before_slot(sidecar_.link(), descsBefore);
        if (delayUs) {
            esp_rom_delay_us(delayUs);
        }
        NopCommand command = {};
        NopResponse response;
        const SidecarResult r = sidecar_.transact(SidecarCommand::Nop, &command, &response, 100000);
        const uint32_t end = esp_cpu_get_cycle_count();
        if (r != SidecarResult::Ok) {
            ++failed;
            continue;
        }
        if (slot == 0) {
            ++unknown;
            continue;
        }
        if (static_cast<int32_t>(end - slot) < 0) {
            ++early;
            continue;
        }
        const uint32_t us = (end - slot) / CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
        sumUs += us;
        minUs = us < minUs ? us : minUs;
        maxUs = us > maxUs ? us : maxUs;
    }
    const uint32_t ok = n - failed - unknown - early;
    LOG("Sidecar round trip Nop from main's slot (call %u descriptors ahead + %d us): %d, failed %u, unknown %u, "
        "early %u, us min %u mean %u max %u\n", descsBefore, delayUs, n, (unsigned)failed, (unsigned)unknown, (unsigned)early, (unsigned)(ok ? minUs : 0),
        (unsigned)(ok ? sumUs / ok : 0), (unsigned)maxUs);
}
#endif

void SidecarHost::fetchReport(SidecarObject object)
{
    const int64_t start = esp_timer_get_time();
    uint32_t wrong = 0;
    const SidecarFetchResult r = sidecarFetch(sidecar_, object,
        [&](uint32_t offset, const uint8_t *data, uint16_t length) {
            if (object == SidecarObject::Test) {
                for (uint16_t i = 0; i < length; ++i)
                    wrong += data[i] != sidecarTestObjectByte(offset + i);
            }
            return true;
        });
    const int ms = static_cast<int>((esp_timer_get_time() - start) / 1000);
    LOG("Sidecar fetch %s: link %d, status %d, %u of %u bytes, crc %08x, version %08x, %s%s, "
           "%d ms (%.1f kB/s)\n", objectName(object), (int)r.link, (int)r.status,
           (unsigned)r.received, (unsigned)r.size, (unsigned)r.crc, (unsigned)r.version,
           r.consistent && r.crcMatches ? "OK" : "INCONSISTENT",
           object == SidecarObject::Test ? (wrong ? ", PATTERN WRONG" : ", pattern ok") : "",
           ms, ms ? r.received / 1.024 / ms : 0.0);
}

#ifndef CSIM
// OTA from the Sidecar, in diagnostic mode (setup(), before core 1 starts:
// flash writes stall nothing). Pulls the Firmware object straight into the
// next app slot (esp_ota_write() as each chunk arrives), keeps it only if
// the fetch was complete and consistent (the same token before and after,
// and the bytes' CRC32 equals it) and esp_ota_end() accepts the image (its
// own checks), then makes it the boot slot and restarts. Returns only on
// failure, with the running app untouched.
bool SidecarHost::installFirmware()
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *target = esp_ota_get_next_update_partition(nullptr);
    // With one app slot (master's 8 MB layout) the "next" slot is the
    // running one: no update slot either.
    if (!target || target == running) {
        LOG("OTA: no update slot (this partition table has no ota_1)\n");
        return false;
    }
    LOG("OTA: running %s (0x%06x); fetching Firmware from the Sidecar into %s (0x%06x, %u bytes)\n",
           running ? running->label : "?", running ? (unsigned)running->address : 0, target->label,
           (unsigned)target->address, (unsigned)target->size);
    fflush(stdout);
    esp_ota_handle_t ota = 0;
    esp_err_t err = esp_ota_begin(target, OTA_WITH_SEQUENTIAL_WRITES, &ota);
    if (err != ESP_OK) {
        LOG("OTA: esp_ota_begin: %s\n", esp_err_to_name(err));
        return false;
    }
    const int64_t start = esp_timer_get_time();
    esp_err_t writeErr = ESP_OK;
    // The Sidecar stages app.bin.gz: inflated here as it arrives, into the
    // slot. A raw image (no gzip magic in the first chunk) is written as is.
    GzipStream gunzip([&](const uint8_t *data, size_t length) {
        writeErr = esp_ota_write(ota, data, length);
        return writeErr == ESP_OK;
    });
    bool gzipped = false;
    const SidecarFetchResult r = sidecarFetch(sidecar_, SidecarObject::Firmware,
        [&](uint32_t offset, const uint8_t *data, uint16_t length) {
            if (offset == 0) {
                gzipped = length >= 2 && data[0] == 0x1f && data[1] == 0x8b;
            }
            if (gzipped) {
                return gunzip.push(data, length);
            }
            writeErr = esp_ota_write(ota, data, length);
            return writeErr == ESP_OK;
        });
    const bool gzipOk = !gzipped || gunzip.finish();
    if (gzipped) {
        LOG("OTA: app.bin.gz: %u bytes inflated to %u%s%s\n", (unsigned)r.received,
            (unsigned)gunzip.outBytes(), gzipOk ? "" : ", gzip: ",
            gzipOk ? "" : (gunzip.error() ? gunzip.error() : "?"));
    }
    const int ms = static_cast<int>((esp_timer_get_time() - start) / 1000);
    LOG("OTA: fetch: link %d, status %d, %u of %u bytes, crc %08x, version %08x, %s, %d ms "
           "(%.1f kB/s)%s%s\n", (int)r.link, (int)r.status, (unsigned)r.received, (unsigned)r.size,
           (unsigned)r.crc, (unsigned)r.version, r.consistent && r.crcMatches ? "OK" : "INCONSISTENT",
           ms, ms ? r.received / 1.024 / ms : 0.0, writeErr == ESP_OK ? "" : ", write: ",
           writeErr == ESP_OK ? "" : esp_err_to_name(writeErr));
    if (r.link != SidecarResult::Ok || r.status != SidecarReadStatus::Ok || !r.consistent ||
        !r.crcMatches || writeErr != ESP_OK || r.received == 0 || !gzipOk) {
        esp_ota_abort(ota);
        LOG("OTA: FAILED; keeping %s\n", running ? running->label : "the running app");
        return false;
    }
    err = esp_ota_end(ota);   // validates the image
    if (err == ESP_OK) {
        err = esp_ota_set_boot_partition(target);
    }
    if (err != ESP_OK) {
        LOG("OTA: image rejected: %s; keeping %s\n", esp_err_to_name(err),
               running ? running->label : "the running app");
        return false;
    }
    LOG("OTA: installed %u bytes into %s; restarting into it\n",
        (unsigned)(gzipped ? gunzip.outBytes() : r.received), target->label);
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_restart();
}
#endif

// First 4 bytes of a SHA-256, little endian: a version token.
static uint32_t shaToken(const uint8_t *sha)
{
    return sha[0] | (sha[1] << 8) | (sha[2] << 16) | ((uint32_t)sha[3] << 24);
}

#ifndef CSIM
// The core dump in flash, served as the Core object in diagnostic mode only
// (Sidecar::pollDiagnostic(): bus detached, interrupts on, so flash reads
// are fine; core 1 keeps running as it does for any detached flash I/O).
static uint32_t coreFlashAddr;
static bool readCore(uint32_t offset, void *buffer, uint32_t length)
{
    return esp_flash_read(nullptr, buffer, coreFlashAddr + offset, length) == ESP_OK;
}
// EraseCore: the whole coredump partition (IDF's own erase: seconds for 1 MB).
static bool eraseCore()
{
    const esp_err_t err = esp_core_dump_image_erase();
    LOG("Sidecar: EraseCore: %s\n", err == ESP_OK ? "core dump erased" : esp_err_to_name(err));
    return err == ESP_OK;
}
#endif

#if A8BB_LOG_VIA_SIDECAR
// How long one SerialOut frame may take. A round trip is ~2.2 ms on the
// bench pair; a Sidecar busy elsewhere (an SPIFFS write) costs the frame.
constexpr uint32_t kLogTimeoutUs = 50000;

int SidecarHost::log(int level, const char *format, va_list args)
{
    char buf[256];
    va_list copy;
    va_copy(copy, args);
    const int n = vsnprintf(buf, sizeof(buf), format, args);
    if (n >= 0 && (size_t)n < sizeof(buf)) {
        logPut(buf, n, level);
    } else if (n > 0) {
        char *big = static_cast<char *>(malloc(n + 1));
        if (big) {
            vsnprintf(big, n + 1, format, copy);
            logPut(big, n, level);
            free(big);
        } else {
            logPut(buf, sizeof(buf) - 1, level);
        }
    }
    va_end(copy);
    return n;
}

CORE0_HOTSPOTS_ATTR int SidecarHost::logHot(int level, const char *format, va_list args)
{
    char buf[160];
    int n = npf_vsnprintf(buf, sizeof(buf), format, args);
    if (n < 0) {
        return n;
    }
    logPut(buf, n < (int)sizeof(buf) ? n : sizeof(buf) - 1, level);   // longer: cut
    return n;
}

CORE0_HOTSPOTS_ATTR void SidecarHost::logPut(const char *text, size_t len, int level)
{
    if (logInProgress_ || sidecar_.busy()) {
        ++logReentered_;   // from inside a send or a link call: not sent
        return;
    }
    logInProgress_ = true;
    if (level > 0 && (logLevel_ == 0 || level < logLevel_)) {
        logLevel_ = (uint8_t)level;
    }
    for (size_t i = 0; i < len && (a8logSidecarRoute() || a8logSidecarHeld()); ++i) {
        logLine_[logLen_++] = text[i];
        if (text[i] == '\n' || logLen_ == sizeof(logLine_)) {
            logSendLine();
        }
    }
    logInProgress_ = false;
}

CORE0_HOTSPOTS_ATTR void SidecarHost::logFlush()
{
    if (logInProgress_ || sidecar_.busy() || logLen_ == 0) {
        return;
    }
    logInProgress_ = true;
    logSendLine();
    logInProgress_ = false;
}

CORE0_HOTSPOTS_ATTR void SidecarHost::logSendLine()
{
    if (a8logSidecarHeld()) {
        logHold(logLine_, logLen_, logLevel_);
        logLen_ = 0;
        logLevel_ = 0;
        logRetryBody(false);
        return;
    }
    const uint32_t t0 = XTHAL_GET_CCOUNT();
    const SidecarResult r = sidecar_.serialOut(logLine_, logLen_, logLevel_, kLogTimeoutUs);
    const uint32_t ticks = XTHAL_GET_CCOUNT() - t0;
    if (r == SidecarResult::Ok) {
        logLen_ = 0;
        logLevel_ = 0;
        ++logFrames_;
        logTicks_ += ticks;
        if (ticks > logTicksMax_) {
            logTicksMax_ = ticks;
        }
        logFailuresInRow_ = 0;
        return;
    }
    ++logFailuresTotal_;
    // Mismatch: answered, but the Sidecar's console buffer was full: the
    // frame is lost, the link is fine. Unanswered three times in a row: the
    // route is held (this line with it) and retried each second.
    if (r != SidecarResult::Mismatch && ++logFailuresInRow_ >= 3) {
        a8logSidecarHold(DRAM_STR("three SerialOut frames in a row unanswered"));
        logRetryAt_ = XTHAL_GET_CCOUNT();
        logRetryTries_ = 0;
        logHold(logLine_, logLen_, logLevel_);
    }
    logLen_ = 0;
    logLevel_ = 0;
}

CORE0_HOTSPOTS_ATTR void SidecarHost::logHold(const char *text, uint16_t len, uint8_t level)
{
    if (logHeldLen_ + 3u + len > kLogHeldBytes) {
        ++logHeldDropped_;
        ++logHeldDroppedTotal_;
        return;
    }
    uint8_t *p = logHeld_ + logHeldLen_;
    p[0] = level;
    p[1] = (uint8_t)len;
    p[2] = (uint8_t)(len >> 8);
    memcpy(p + 3, text, len);
    logHeldLen_ += 3 + len;
    ++logHeldLines_;
}

// npf_vsnprintf() (IRAM) for the retry's own line.
static CORE0_HOTSPOTS_ATTR int logFormatHot(char *buf, size_t size, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    const int n = npf_vsnprintf(buf, size, format, args);
    va_end(args);
    return n < 0 ? 0 : n < (int)size ? n : (int)size - 1;
}

CORE0_HOTSPOTS_ATTR void SidecarHost::logRetry(bool force)
{
    if (!a8logSidecarHeld() || logInProgress_ || sidecar_.busy()) {
        return;
    }
    logInProgress_ = true;
    logRetryBody(force);
    logInProgress_ = false;
}

CORE0_HOTSPOTS_ATTR void SidecarHost::logRetryBody(bool force)
{
    constexpr uint32_t kRetryTicks = 240u * 1000u * 1000u;   // 1 s of CCOUNT
    const uint32_t now = XTHAL_GET_CCOUNT();
    if (!force && now - logRetryAt_ < kRetryTicks) {
        return;
    }
    logRetryAt_ = now;
    ++logRetryTries_;
    char line[128];
    const int n = logFormatHot(line, sizeof(line),
        DRAM_STR("LOG: the Sidecar answers again (after %u tries, a second or more apart); %u held lines follow%s\n"),
        (unsigned)logRetryTries_, (unsigned)logHeldLines_,
        logHeldDropped_ ? DRAM_STR(", the first ones only: more didn't fit") : DRAM_STR(""));
    const SidecarResult r = sidecar_.serialOut(line, (uint16_t)n, 0, kLogTimeoutUs);
    if (r != SidecarResult::Ok && r != SidecarResult::Mismatch) {
        return;   // still unanswered: held on
    }
    a8logSidecarResume();
    logFailuresInRow_ = 0;
    ++logRecoveries_;
    size_t off = 0;
    while (off < logHeldLen_) {
        const uint8_t *p = logHeld_ + off;
        const uint16_t len = (uint16_t)(p[1] | (p[2] << 8));
        const SidecarResult rl = sidecar_.serialOut(p + 3, len, p[0], kLogTimeoutUs);
        if (rl != SidecarResult::Ok && rl != SidecarResult::Mismatch) {
            break;   // unanswered again: the rest stays held
        }
        if (rl == SidecarResult::Ok) {
            ++logFrames_;
        }
        off += 3 + len;
        --logHeldLines_;
    }
    if (off < logHeldLen_) {
        memmove(logHeld_, logHeld_ + off, logHeldLen_ - off);
        logHeldLen_ -= off;
        a8logSidecarHold(DRAM_STR("held lines unanswered"));
        logRetryTries_ = 0;
        return;
    }
    logHeldLen_ = 0;
    logHeldLines_ = 0;
    if (logHeldDropped_) {
        const int m = logFormatHot(line, sizeof(line),
            DRAM_STR("LOG: %u more lines while the Sidecar didn't answer weren't kept\n"),
            (unsigned)logHeldDropped_);
        sidecar_.serialOut(line, (uint16_t)m, 0, kLogTimeoutUs);
        logHeldDropped_ = 0;
    }
    logRetryTries_ = 0;
}
#endif

// Main's files for the Sidecar (FileOpen ... in sidecar.h, the shared
// SidecarFileServer), served only in diagnostic mode (pollDiagnostic(): bus
// detached, flash access allowed). Main's paths are used as given.
static SidecarFileServer mainFileServer;
static bool serveMainFiles(SidecarCommand command, void *message)
{
    return mainFileServer.serve(command, message);
}


// The boot report (BootStatus, sidecar.h). From begin(): before core 1
// starts, so reading flash (the core dump's checksum) is safe. Cheap: the
// core dump's header and its stored SHA-256 (32 bytes at the end), no
// rehash of the whole dump.
void SidecarHost::sendBootStatus()
{
    BootStatusCommand &command = sidecar_.scratchCommand<BootStatusCommand>();
    SidecarBootStatusBody &body = command.body;
#ifdef CSIM
    body.resetReason = 1;   // ESP_RST_POWERON
#else
    body.resetReason = static_cast<uint8_t>(esp_reset_reason());
    if (esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP,
                                 nullptr)) {
        body.flags |= static_cast<uint8_t>(SidecarBootFlag::CorePartition);
        size_t addr = 0, size = 0;
        uint8_t sha[32];
        if (esp_core_dump_image_get(&addr, &size) == ESP_OK && size > sizeof(sha) &&
            esp_flash_read(nullptr, sha, addr + size - sizeof(sha), sizeof(sha)) == ESP_OK) {
            body.flags |= static_cast<uint8_t>(SidecarBootFlag::CorePresent);
            body.coreSize = size;
            body.coreVersion = shaToken(sha);
            coreFlashAddr = addr;
            sidecar_.setCoreObject(size, body.coreVersion, readCore);
            sidecar_.setCoreEraser(eraseCore);
        }
    }
    sidecar_.setDiagnosticHandler(serveMainFiles);   // main's files, diagnostic mode only
    if (esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1,
                                 nullptr)) {
        body.flags |= static_cast<uint8_t>(SidecarBootFlag::OtaSlot);
    }
    body.appVersion = shaToken(esp_app_get_description()->app_elf_sha256);
#endif
    strncpy(body.git, GIT_VERSION, sizeof(body.git) - 1);
    // The reply carries the Sidecar's decision: the diagnostic flags to
    // enter (setup() then goes into diagnostic mode instead of booting).
    const SidecarBootStatusBody sent = body;   // for the log line: the response lands on the command
    BootStatusResponse &response = sidecar_.scratchResponse<BootStatusResponse>();
    const SidecarResult r = sidecar_.transact(SidecarCommand::BootStatus, &command, &response, 1000000);
    if (r == SidecarResult::Ok) {
        sidecar_.setDiagnosticFlags(response.body.diagnostic);
        sidecar_.setCapabilities(response.body.capabilities);
    }
#ifndef CSIM
    const esp_partition_t *running = esp_ota_get_running_partition();
    const char *slot = running ? running->label : "?";
#else
    const char *slot = "csim";
#endif
    LOG("Sidecar: boot status %s: reset %d, flags %02x, core %u bytes %08x, app %08x (%s); "
           "diagnostic %02x, capabilities %02x\n", r == SidecarResult::Ok ? "answered" : "NOT ANSWERED",
           sent.resetReason, sent.flags, (unsigned)sent.coreSize, (unsigned)sent.coreVersion,
           (unsigned)sent.appVersion, slot, sidecar_.diagnosticFlags(), sidecar_.capabilities());
}

void SidecarHost::begin()
{
    Sidecar &sidecar = sidecar_;
    if (sidecarTxPin < 0 || sidecarRxPin < 0) {
        LOG("Sidecar: host link pins not assigned (pinDefs.h); link disabled\n");
        return;
    }
    // The host is always the clock source (drives BCLK); the Sidecar
    // follows. So the host drives the same two wires (BCLK, its TX) in both
    // modes, and a wired Sidecar is safe in loopback too.
#if A8BB_SIDECAR_LOOPBACK
    // The link hears itself: RX on the TX pin.
    const i2slink_config_t config = {
        .clock = I2SLINK_CLOCK_SOURCE,
        .i2s_port = 0,
        .bclk_gpio = sidecarBclkPin,
        .tx_gpio = sidecarTxPin,
        .rx_gpio = sidecarTxPin,
        .sync_timeout_us = 0,
        .loopback = true,
        .tx_auto_sync = false,
        .log = nullptr,   // the Sidecar protocol's (LOG())
    };
#else
    // The RX edge, this end's (-D{MAIN,SIDECAR}_RX_BCLK_INVERT=0 rising, 1
    // falling; the top-level CMakeLists.txt): else i2slink's default.
#ifdef MAIN_RX_BCLK_INVERT
#define MAIN_RX_EDGE ((MAIN_RX_BCLK_INVERT) ? I2SLINK_RX_EDGE_FALLING : I2SLINK_RX_EDGE_RISING)
#else
#define MAIN_RX_EDGE I2SLINK_RX_EDGE_DEFAULT
#endif
    const i2slink_config_t config = {
        .clock = I2SLINK_CLOCK_SOURCE,
        .i2s_port = 0,
        .bclk_gpio = sidecarBclkPin,
        .tx_gpio = sidecarTxPin,
        .rx_gpio = sidecarRxPin,
        .rx_edge = MAIN_RX_EDGE,
        .sync_timeout_us = 0,
        .loopback = false,
#if A8BB_MAIN_TX_SYNC
        .tx_auto_sync = true,    // experimental: phase and lane only (no slot tuning built), so the Sidecar decodes aligned
#else
        .tx_auto_sync = false,   // the Sidecar syncs its TX to us
#endif
        .log = nullptr,          // the Sidecar protocol's (LOG())
    };
#endif
    if (sidecar.begin(config) != ESP_OK) {
        LOG("Sidecar: link init failed\n");
        return;
    }
#if A8BB_MAIN_TX_SYNC && !A8BB_SIDECAR_LOOPBACK
    // Phase and lane only: slot tuning (the frame's place) stays the Sidecar's.
    // On hardware it isn't built here (I2SLINK_SLOT_TUNE_CODE=0); csim builds
    // one i2slink for both ends, with it.
    i2slink_test_slot_tune(sidecar.link(), false);
#endif
#if A8BB_SIDECAR_LOOPBACK
    {
        // Startup self-test: a burst of byte-checked echoes.
        auto index = [](SidecarResult result) { return static_cast<int>(result); };
        unsigned counts[index(SidecarResult::Mismatch) + 1] = {};
        const int checks = 200;
        for (int i = 0; i < checks; ++i) {
            ++counts[index(sidecar.loopbackCheck(20000))];
        }
        LOG("Sidecar loopback: %d checks: ok=%u timeout=%u linkfault=%u mismatch=%u "
               "(last link status %d)\n", checks, counts[index(SidecarResult::Ok)],
               counts[index(SidecarResult::Timeout)], counts[index(SidecarResult::LinkFault)],
               counts[index(SidecarResult::Mismatch)], (int)sidecar.lastLinkStatus());
    }
#if defined(LINK_TEST) && !defined(CSIM)
    // Loopback: each command comes back as its own response, so a timed Nop
    // is one trip through the link (write, TX slot, wire, RX, read) on one
    // clock: the link's own pipeline, with no peer. Then stop (no Sidecar
    // to fetch from).
    roundTripReport(false, 2000);
    roundTripReport(false, 2000);
    for (int pass = 0; pass < 2; ++pass) {
        i2slink_latency_t lat;
        i2slink_test_latency(sidecar.link(), 2000, &lat);
        LOG("Sidecar loopback latency: %u (failed %u), us: slot wait min %u mean %u max %u | "
            "slot to read min %u mean %u max %u | GDMA TX FIFO bytes at the slot, mean/max: L1 %u/%u L2 %u/%u "
            "L3 %u/%u | RX FIFO at the read: L1 %u/%u L2 %u/%u L3 %u/%u\n", (unsigned)lat.n, (unsigned)lat.failed,
            (unsigned)lat.slot_min, (unsigned)lat.slot_mean, (unsigned)lat.slot_max,
            (unsigned)lat.pipe_min, (unsigned)lat.pipe_mean, (unsigned)lat.pipe_max,
            (unsigned)lat.fifo_mean[0], (unsigned)lat.fifo_max[0], (unsigned)lat.fifo_mean[1],
            (unsigned)lat.fifo_max[1], (unsigned)lat.fifo_mean[2], (unsigned)lat.fifo_max[2],
            (unsigned)lat.rx_fifo_mean[0], (unsigned)lat.rx_fifo_max[0], (unsigned)lat.rx_fifo_mean[1],
            (unsigned)lat.rx_fifo_max[1], (unsigned)lat.rx_fifo_mean[2], (unsigned)lat.rx_fifo_max[2]);
    }
    return;
#endif
#endif
    // A build with the link expects a Sidecar. Development model: wait a
    // little (it may still be booting: up to ~2 s after a common power-on),
    // complain, and boot normally without it; the test farm's boot.sh
    // brings the Sidecar up first. Production boards will have the Sidecar
    // boot main deliberately (no race), and a missing Sidecar will likely
    // be fatal there.
    if (!sidecar.probe(kSidecarProbeUs, 50000)) {
        LOG("Sidecar: EXPECTED A SIDECAR, none answered in %d ms (i2slink status %d); "
               "booting without it\n", (int)(kSidecarProbeUs / 1000), (int)sidecar.lastLinkStatus());
#ifndef CSIM
        // What the link's pins are doing (core 1 hasn't started: a peripheral
        // is fine here). BCLK is ours (main is the clock source), RX the
        // Sidecar's data.
        i2slink_pin_activity_t a = {};
        if (i2slink_pin_activity(sidecarBclkPin, sidecarRxPin, 0, &a) == ESP_OK) {
            LOG("Sidecar: i2slink pins: BCLK %u.%02u MHz (GPIO%d, driven here; expect %u.%02u), "
                "RX %u edges/s (GPIO%d): %s\n", (unsigned)(a.bclk_hz / 1000000),
                (unsigned)(a.bclk_hz / 10000 % 100), sidecarBclkPin,
                (unsigned)(32U * I2SLINK_FRAMES_PER_SECOND / 1000000),
                (unsigned)(32U * I2SLINK_FRAMES_PER_SECOND / 10000 % 100), (unsigned)a.rx_edges_per_s,
                sidecarRxPin, i2slink_pin_diagnosis(&a));
        }
#endif
        return;
    }
    // Smoke test: one SIO status command for D1:, answered by the Sidecar's
    // handler (it fails unless the Sidecar has D1: mounted; that's fine).
    SioCommand &command = sidecar.scratchCommand<SioCommand>();
    command.body.DDEVIC = 0x31;
    command.body.DUNIT = 1;
    command.body.DCOMND = 'S';
    SioResponse &response = sidecar.scratchResponse<SioResponse>();
    const SidecarResult result = sidecar.sio(command, response, 100000);
    if (result == SidecarResult::Ok) {
        LOG("Sidecar: present; SIO test answered (D1: status %s, DSTATS %02x)\n",
               response.header.status ? "ok" : "failed", response.body.DSTATS);
    } else {
        LOG("Sidecar: present; SIO test FAILED (i2slink status %d)\n",
               (int)sidecar.lastLinkStatus());
    }
    sendBootStatus();
#if A8BB_LOG_VIA_SIDECAR
    // LOG() to the Sidecar from here on, if it can print it. Not in
    // diagnostic mode, which keeps the link to the core dump fetch and OTA.
    a8logSidecarStart(!sidecar_.diagnostic() &&
                      (sidecar_.capabilities() & static_cast<uint8_t>(SidecarCapability::SerialOut)));
#endif
    {
        // The link's lock as main first found it (soaks tie failures to
        // initial conditions); after LOG() goes to the Sidecar, so it shows there.
        uint8_t phase = 0, lane = 0;
        uint16_t marker = 0;
        const bool locked = i2slink_test_lock(sidecar.link(), &phase, &lane, &marker);
        LOG("Sidecar: link %s at phase %u lane %u marker %u\n", locked ? "locked" : "UNLOCKED", phase, lane, marker);
    }
#ifdef CSIM
    // csim: CSIM_LINK_TEST=1 fetches the Sidecar's objects at startup.
    if (getenv("CSIM_LINK_TEST")) {
        fetchReport(SidecarObject::Test);
        fetchReport(SidecarObject::Firmware);
    }
#elif defined(LINK_TEST)
    // -DLINK_TEST=<n>: fetch the Sidecar's 100 KB Test object n times at
    // boot, for the link's bulk rate (every chunk a fast RAM response: the
    // Sidecar's slot tuning, i2slink.c); then single round trips, timed.
    for (int i = 0; i < LINK_TEST; ++i) {
        fetchReport(SidecarObject::Test);
    }
    for (int i = 0; i < 2; ++i) {   // twice: the first lets the Sidecar's tuning settle
        roundTripReport(false, 2000);
        roundTripReport(true, 2000);
    }
    // Where main's real slot is, against the one its TX DMA register
    // predicts: write later and later after it (1 descriptor ahead, then a
    // delay); where the round trip jumps by a cycle, the write missed.
    for (int delay = 0; delay <= 64; delay += 8) {
        slotRoundTripReport(200, 1, delay);
    }
#endif
}
#endif
