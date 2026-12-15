// Link protocol v2: see sidecar.h and docs/sidecar-link-v2.md.

#include "a8log.h"
#include "sidecar.h"
#include "esp_attr.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "esp_random.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#include "esp_cpu.h"
#include "esp_rom_crc.h"

// The host side's clock: CCOUNT, which touches no bus. esp_timer_get_time()
// reads the SYSTIMER peripheral (a snapshot write, a poll, three reads),
// and on the host every peripheral access from core 0 can delay the core 1
// bus loop's own GPIO register accesses; i2slink itself times with CCOUNT
// too (csim: the simulated CCOUNT). The 32-bit count wraps after about
// 17 s at 240 MHz, so timeouts must stay below that (or be
// I2SLINK_WAIT_FOREVER).
namespace {
constexpr uint32_t kTicksPerUs = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
inline IRAM_ATTR uint32_t ticksNow() { return esp_cpu_get_cycle_count(); }

// Microseconds left of timeoutUs since start (0 when it has run out);
// I2SLINK_WAIT_FOREVER stays forever.
inline IRAM_ATTR uint32_t remainingUs(uint32_t start, uint32_t timeoutUs)
{
    if (timeoutUs == I2SLINK_WAIT_FOREVER) {
        return I2SLINK_WAIT_FOREVER;
    }
    const uint32_t elapsedUs = (ticksNow() - start) / kTicksPerUs;
    return elapsedUs < timeoutUs ? timeoutUs - elapsedUs : 0;
}

constexpr size_t kLinkBytes = sizeof(SidecarLinkHeader);

inline IRAM_ATTR SidecarLinkHeader *linkOf(uint8_t *frame)
{
    return reinterpret_cast<SidecarLinkHeader *>(frame);
}
inline IRAM_ATTR SidecarHeader *headerOf(uint8_t *frame)
{
    return reinterpret_cast<SidecarHeader *>(frame + kLinkBytes);
}

// How long a side answering a command waits for the peer to ack its
// previous frame. The peer acks as it reads, so normally it already has.
constexpr uint32_t kRespondAckUs = 5000;

// Variable-length frames (i2slink.h): a frame goes out without its
// trailing zero words, and the receiver zero-fills what didn't come
// (pump()), so every message is sent as short as its contents allow with
// no per-command lengths: the scratch messages start zeroed, so a command
// with no data ends after its body. (Explicit lengths per command, later,
// would also cover buffers that keep old bytes.)
inline IRAM_ATTR size_t trimmedLength(const uint8_t *frame)
{
    static_assert(I2SLINK_PAYLOAD_BYTES % 4U == 0U, "whole words");
    const uint32_t *words = reinterpret_cast<const uint32_t *>(frame);
    size_t n = I2SLINK_PAYLOAD_BYTES / 4U;
    while (n > 0U && words[n - 1U] == 0U) {
        --n;
    }
    return 4U * n;
}

// The Test object's token (its CRC32), computed once at begin(): the host
// answers ReadVersion for it from the hot path, with no time for 100 KB.
DRAM_ATTR uint32_t testObjectVersion = 0;
}  // namespace

uint32_t sidecarCrc32(uint32_t crc, const uint8_t *data, size_t length)
{
    return esp_rom_crc32_le(crc, data, length);
}

IRAM_ATTR uint8_t sidecarTestObjectByte(uint32_t offset)
{
    return static_cast<uint8_t>((offset * 31u + 7u) ^ (offset >> 8) ^ (offset >> 16));
}

// ---------------------------------------------------------------------------
// SidecarPeer: the shared engine
// ---------------------------------------------------------------------------

namespace {
// The link's own text (i2slink_config_t::log), through LOG(): on main it
// reaches the Sidecar's console too.
int linkLog(const char *format, ...)
{
    char line[256];
    va_list args;
    va_start(args, format);
    const int n = vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    LOG("%s", line);
    return n;
}
}  // namespace

esp_err_t SidecarPeer::begin(const i2slink_config_t &configIn, SidecarRole role)
{
    i2slink_config_t config = configIn;
    if (!config.log) {
        config.log = linkLog;
    }
    if (link_) {
        return ESP_ERR_INVALID_STATE;
    }
    if (testObjectVersion == 0) {
        uint32_t crc = 0;
        uint8_t block[256];
        for (uint32_t offset = 0; offset < kSidecarTestObjectBytes; offset += sizeof(block)) {
            const uint32_t n = std::min<uint32_t>(sizeof(block), kSidecarTestObjectBytes - offset);
            for (uint32_t i = 0; i < n; ++i) block[i] = sidecarTestObjectByte(offset + i);
            crc = sidecarCrc32(crc, block, n);
        }
        testObjectVersion = crc;
    }
    role_ = role;
    loopback_ = config.loopback;
    primed_ = false;
    havePeer_ = false;
    pendingValid_ = false;
    busy_ = 0;
    // Random starts, so a frame or response left on the wire from before
    // this end restarted can't match a new one.
    nextSequence_ = esp_random();
    txSeq_ = static_cast<uint16_t>(esp_random());
    peerSeq_ = 0;
    peerAck_ = static_cast<uint16_t>(txSeq_ - 1);
    const esp_err_t err = i2slink_init(&link_, &config);
    if (err != ESP_OK) {
        return err;
    }
    // The first frame: Idle (nothing in it needs protecting, so the first
    // real frame needn't wait for its ack).
    memset(tx_, 0, I2SLINK_PAYLOAD_BYTES);
    SidecarLinkHeader *link = linkOf(tx_);
    link->version = kSidecarProtocolVersion;
    link->mode = static_cast<uint8_t>(SidecarMode::Idle);
    link->frameSeq = txSeq_;
    link->ackSeq = peerSeq_;
    i2slink_write(link_, tx_, trimmedLength(tx_));
    return ESP_OK;
}

void SidecarPeer::end()
{
    i2slink_deinit(link_);
    link_ = nullptr;
}

IRAM_ATTR bool SidecarPeer::pump(uint32_t waitUs, bool deferCommandAck)
{
    // read(), also for a zero wait (the callers gate it with a true
    // hint()): the proven path, with its beam-window wait and per-window
    // framing check. None of this protocol's callers is real-time any more
    // (main serves the Sidecar only in diagnostic mode), so i2slink_peek(),
    // the fail-fast one-look read, is kept but unused until it's soaked.
    lastStatus_ = i2slink_read(link_, rx_, nullptr, waitUs);
    if (lastStatus_ != I2SLINK_NEW) {
        return false;
    }
    newAt_ = ticksNow();
    const size_t length = i2slink_last_length(link_);   // the rest wasn't sent: zeros
    memset(rx_ + length, 0, I2SLINK_PAYLOAD_BYTES - length);
    const SidecarLinkHeader *link = linkOf(rx_);
    if (link->version != kSidecarProtocolVersion) {
        ++versionMismatches_;   // an old (v1) or newer peer: not ours to answer
        return false;
    }
    peerAck_ = link->ackSeq;
    if (havePeer_ && link->frameSeq == peerSeq_) {
        return false;   // the same frame, rewritten with a new ack
    }
    if (!havePeer_) {
        // The first frame since begin(): only a command already on the wire
        // now can be one we ran before a restart (respond() drops that one).
        // Anything else, and every command after it, is new.
        primed_ = link->mode != static_cast<uint8_t>(SidecarMode::Command);
    }
    havePeer_ = true;
    peerSeq_ = link->frameSeq;
    if (deferCommandAck && !loopback_ && link->mode == static_cast<uint8_t>(SidecarMode::Command)) {
        // Its response, written right after, carries the ack: one write
        // instead of two (each a full frame through the Sidecar's TX
        // render, ~60 us on the bench). respond() flushes it if it
        // writes no response.
        ackOwed_ = true;
        return true;
    }
    // Ack it at once: a rewrite of our current frame with the new ackSeq
    // (not a new frame, so always allowed).
    linkOf(tx_)->ackSeq = peerSeq_;
    i2slink_write(link_, tx_, trimmedLength(tx_));
    ackOwed_ = false;
    return true;
}

IRAM_ATTR void SidecarPeer::flushOwedAck()
{
    if (!ackOwed_) {
        return;
    }
    ackOwed_ = false;
    linkOf(tx_)->ackSeq = peerSeq_;
    i2slink_write(link_, tx_, trimmedLength(tx_));
}

// A command read while waiting: the host ignores it (it has priority); the
// Sidecar keeps it in pending_ to serve, and its own command is abandoned.
// True if this side must yield.
IRAM_ATTR bool SidecarPeer::noteIncomingCommand()
{
    if (role_ != SidecarRole::Subordinate) {
        return false;
    }
    memcpy(pending_, rx_, I2SLINK_PAYLOAD_BYTES);
    pendingValid_ = true;
    ++preempted_;
    return true;
}

IRAM_ATTR bool SidecarPeer::waitForAck(uint32_t timeoutUs)
{
    if (linkOf(tx_)->mode == static_cast<uint8_t>(SidecarMode::Idle)) {
        return true;   // nothing to protect
    }
    const uint32_t start = ticksNow();
    while (peerAck_ != txSeq_) {
        const uint32_t remaining = remainingUs(start, timeoutUs);
        if (remaining == 0) {
            return false;
        }
        if (pump(remaining) && !loopback_ &&
            linkOf(rx_)->mode == static_cast<uint8_t>(SidecarMode::Command) &&
            noteIncomingCommand()) {
            return false;   // yield
        }
    }
    return true;
}

IRAM_ATTR void SidecarPeer::writeNewFrame(SidecarMode mode)
{
    SidecarLinkHeader *link = linkOf(tx_);
    link->version = kSidecarProtocolVersion;
    link->mode = static_cast<uint8_t>(mode);
    link->frameSeq = ++txSeq_;
    link->ackSeq = peerSeq_;
    ackOwed_ = false;   // this frame carries it
    i2slink_write(link_, tx_, trimmedLength(tx_));
}

IRAM_ATTR SidecarResult SidecarPeer::transact(SidecarCommand command, void *message, void *response,
                                              uint32_t timeoutUs)
{
    if (!link_) {
        lastStatus_ = I2SLINK_NO_LOCK;
        return SidecarResult::LinkFault;
    }
    BusyScope busy(busy_);
    if (pendingValid_) {
        return SidecarResult::Preempted;   // serve the peer's command first
    }
    uint8_t *frame = static_cast<uint8_t *>(message);
    SidecarHeader *header = headerOf(frame);
    header->command = static_cast<uint8_t>(command);
    header->sequence = nextSequence_++;
    header->status = 0;

    const uint32_t start = ticksNow();
    if (!waitForAck(timeoutUs)) {
        if (pendingValid_) {
            return SidecarResult::Preempted;
        }
        lastStatus_ = lastStatus_ == I2SLINK_NEW ? I2SLINK_TIMEOUT : lastStatus_;
        return lastStatus_ == I2SLINK_TIMEOUT ? SidecarResult::Timeout : SidecarResult::LinkFault;
    }
    // The message part (header, body, data): the link header is ours.
    memcpy(tx_ + kLinkBytes, frame + kLinkBytes, I2SLINK_PAYLOAD_BYTES - kLinkBytes);
    writeNewFrame(SidecarMode::Command);
    const uint32_t written = ticksNow();

    // The last link fault seen, if any: reported if time runs out.
    i2slink_status_t fault = I2SLINK_NEW;
    for (;;) {
        const uint32_t remaining = remainingUs(start, timeoutUs);
        if (remaining == 0) {
            lastStatus_ = fault != I2SLINK_NEW ? fault : I2SLINK_TIMEOUT;
            return fault != I2SLINK_NEW ? SidecarResult::LinkFault : SidecarResult::Timeout;
        }
        // The wait happens in i2slink_read(), paced and memory-only.
        if (!pump(remaining)) {
            if (lastStatus_ == I2SLINK_TIMEOUT) {
                if (fault != I2SLINK_NEW) {
                    lastStatus_ = fault;   // timed out after a fault: report the fault
                    return SidecarResult::LinkFault;
                }
                return SidecarResult::Timeout;
            }
            if (lastStatus_ != I2SLINK_NEW) {
                // TORN, CRC, NO_LOCK or STALLED, for sync_timeout_us. The
                // link keeps resending, and stale replies are ignored by
                // sequence, so a fault that clears in time costs nothing.
                fault = lastStatus_;
            }
            continue;   // a fault, an ack-only rewrite or another version
        }
        const uint8_t mode = linkOf(rx_)->mode;
        const SidecarHeader *reply = headerOf(rx_);
        const bool ours = reply->command == header->command && reply->sequence == header->sequence;
        if (mode == static_cast<uint8_t>(SidecarMode::Response) && ours) {
            ++transactTiming_.count;
            transactTiming_.toWritten += written - start;
            transactTiming_.toResponse += newAt_ - written;
            memcpy(response, rx_, I2SLINK_PAYLOAD_BYTES);
            return SidecarResult::Ok;
        }
        if (mode == static_cast<uint8_t>(SidecarMode::Command)) {
            if (loopback_ && ours) {
                memcpy(response, rx_, I2SLINK_PAYLOAD_BYTES);   // our own command, read back
                return SidecarResult::Ok;
            }
            if (!loopback_ && noteIncomingCommand()) {
                return SidecarResult::Preempted;   // our command was never run: retry later
            }
        }
        // A response to some other (earlier) command, an Idle frame, or (the
        // host) the Sidecar's command: keep waiting.
    }
}

SidecarResult SidecarPeer::readVersion(SidecarObject object, uint32_t *size, uint32_t *version,
                                       SidecarReadStatus *status, uint32_t timeoutUs)
{
    ReadVersionCommand &command = scratchCommand<ReadVersionCommand>();
    command.body.object = static_cast<uint8_t>(object);
    ReadVersionResponse &response = scratchResponse<ReadVersionResponse>();
    const SidecarResult result = transact(SidecarCommand::ReadVersion, &command, &response, timeoutUs);
    if (result == SidecarResult::Ok) {
        *size = response.body.size;
        *version = response.body.version;
        *status = static_cast<SidecarReadStatus>(response.header.status);
    }
    return result;
}

SidecarResult SidecarPeer::readChunk(SidecarObject object, uint32_t offset, uint8_t *buffer,
                                     uint16_t *length, SidecarReadStatus *status, uint32_t timeoutUs)
{
    ReadChunkCommand &command = scratchCommand<ReadChunkCommand>();
    command.body.object = static_cast<uint8_t>(object);
    command.body.offset = offset;
    ReadChunkResponse &response = scratchResponse<ReadChunkResponse>();
    const SidecarResult result = transact(SidecarCommand::ReadChunk, &command, &response, timeoutUs);
    if (result == SidecarResult::Ok) {
        *status = static_cast<SidecarReadStatus>(response.header.status);
        *length = std::min<uint16_t>(response.body.length, sizeof(response.data));
        memcpy(buffer, response.data, *length);
    }
    return result;
}

SidecarResult SidecarPeer::eraseCore(uint32_t version, SidecarEraseStatus *status, uint32_t timeoutUs)
{
    EraseCoreCommand &command = scratchCommand<EraseCoreCommand>();
    command.body.version = version;
    EraseCoreResponse &response = scratchResponse<EraseCoreResponse>();
    const SidecarResult result = transact(SidecarCommand::EraseCore, &command, &response, timeoutUs);
    if (result == SidecarResult::Ok) {
        *status = static_cast<SidecarEraseStatus>(response.header.status);
    }
    return result;
}

SidecarResult SidecarPeer::setMainFlags(uint32_t flags, uint32_t *pending, uint32_t timeoutUs)
{
    SetFlagsCommand &command = scratchCommand<SetFlagsCommand>();   // zeroed
    command.body.setFlags = flags;
    SetFlagsResponse &response = scratchResponse<SetFlagsResponse>();
    const SidecarResult result = transact(SidecarCommand::SetFlags, &command, &response, timeoutUs);
    if (result == SidecarResult::Ok && pending) {
        *pending = response.body.pending;
    }
    return result;
}

// pending_ holds a command; tx_ starts as its copy and becomes the
// response.
IRAM_ATTR bool SidecarPeer::handleBuiltin(const SidecarHeader &header)
{
    switch (static_cast<SidecarCommand>(header.command)) {
    case SidecarCommand::Nop:
        return true;   // the echo is the answer
    case SidecarCommand::ReadVersion: {
        auto &response = *reinterpret_cast<ReadVersionResponse *>(tx_);
        if (response.body.object != static_cast<uint8_t>(SidecarObject::Test)) {
            return false;   // not built in
        }
        response.body.size = kSidecarTestObjectBytes;
        response.body.version = testObjectVersion;
        response.header.status = static_cast<uint8_t>(SidecarReadStatus::Ok);
        return true;
    }
    case SidecarCommand::ReadChunk: {
        auto &response = *reinterpret_cast<ReadChunkResponse *>(tx_);
        if (response.body.object != static_cast<uint8_t>(SidecarObject::Test)) {
            return false;
        }
        const uint32_t offset = response.body.offset;
        const uint32_t left = offset < kSidecarTestObjectBytes ? kSidecarTestObjectBytes - offset : 0;
        const uint32_t length = std::min<uint32_t>(left, sizeof(response.data));
        for (uint32_t i = 0; i < length; ++i) response.data[i] = sidecarTestObjectByte(offset + i);
        response.body.length = static_cast<uint16_t>(length);
        response.header.status = static_cast<uint8_t>(SidecarReadStatus::Ok);
        return true;
    }
    default:
        return false;
    }
}

// Byte streams (sidecar_stream.h): a channel's Stream commands go to its end.
void SidecarPeer::attachStream(SidecarStream &stream)
{
    if (stream.channel() < kSidecarStreamChannels) {
        streams_[stream.channel()] = &stream;
    }
}

IRAM_ATTR void SidecarPeer::handleStream()
{
    const auto &command = *reinterpret_cast<const StreamCommand *>(pending_);
    auto &response = *reinterpret_cast<StreamResponse *>(tx_);
    SidecarStream *stream =
        command.body.channel < kSidecarStreamChannels ? streams_[command.body.channel] : nullptr;
    if (!stream) {
        response.body.length = 0;
        response.body.offset = 0;
        response.header.status = static_cast<uint8_t>(SidecarStreamStatus::NoChannel);
        return;
    }
    response.header.status = stream->handleCommand(command.body, command.data, response.body);
}

// SidecarStream (sidecar_stream.h). The handler and pump() run in the link
// task; IRAM and memory only, so main's poll() can run the handler hot.

void SidecarStream::init(uint8_t channel, uint8_t *rxBuffer, uint32_t rxBytes, uint8_t *txBuffer,
                         uint32_t txBytes)
{
    channel_ = channel;
    rx_ = rxBuffer;
    tx_ = txBuffer;
    rxMask_ = rxBytes - 1;
    txMask_ = txBytes - 1;
    nextSession_ = static_cast<uint16_t>(esp_random());
}

IRAM_ATTR uint32_t SidecarStream::txQueued() const
{
    return txHead_.load() - txTail_.load();
}

IRAM_ATTR uint32_t SidecarStream::txFree() const
{
    return txMask_ + 1 - txQueued();
}

IRAM_ATTR uint32_t SidecarStream::rxAvailable() const
{
    return rxHead_.load() - rxTail_.load();
}

IRAM_ATTR uint32_t SidecarStream::write(const uint8_t *data, uint32_t len)
{
    const uint32_t head = txHead_.load();
    const uint32_t n = std::min(len, txFree());
    for (uint32_t i = 0; i < n; ++i) {
        tx_[(head + i) & txMask_] = data[i];
    }
    txHead_.store(head + n);
    return n;
}

IRAM_ATTR uint32_t SidecarStream::read(uint8_t *data, uint32_t max)
{
    const uint32_t tail = rxTail_.load();
    const uint32_t n = std::min(max, rxHead_.load() - tail);
    for (uint32_t i = 0; i < n; ++i) {
        data[i] = rx_[(tail + i) & rxMask_];
    }
    rxTail_.store(tail + n);
    return n;
}

IRAM_ATTR void SidecarStream::startSession(uint16_t session)
{
    session_ = session;
    rxPos_ = 0;
    txPos_ = 0;
    open_.store(true);
    opens_.store(opens_.load() + 1);
}

IRAM_ATTR void SidecarStream::endSession()
{
    if (open_.load()) {
        open_.store(false);
        closes_.store(closes_.load() + 1);
    }
}

IRAM_ATTR uint8_t SidecarStream::handleCommand(const SidecarStreamBody &command, const uint8_t *data,
                                               SidecarStreamBody &response)
{
    const uint32_t length = std::min<uint32_t>(command.length, StreamCommand::kDataBytes);
    if ((command.flags & static_cast<uint8_t>(SidecarStreamFlag::Open)) &&
        !(open_.load() && command.session == session_)) {   // a resent Open changes nothing
        startSession(command.session);
        discardTx();   // left from an old session (the pump runs in this task)
    }
    response.length = 0;
    if (!open_.load() || command.session != session_) {
        rxDropped_ += length;
        response.offset = rxPos_;
        return static_cast<uint8_t>(SidecarStreamStatus::Closed);
    }
    uint32_t taken = 0;
    if (command.offset <= rxPos_) {   // else a gap (can't happen): take nothing
        const uint32_t skip = rxPos_ - command.offset;   // already have these (a resend)
        if (skip < length) {
            const uint32_t head = rxHead_.load();
            const uint32_t room = rxMask_ + 1 - (head - rxTail_.load());
            taken = std::min(length - skip, room);
            for (uint32_t i = 0; i < taken; ++i) {
                rx_[(head + i) & rxMask_] = data[skip + i];
            }
            rxHead_.store(head + taken);
            rxPos_ += taken;
            rxTotal_ += taken;
            rxDropped_ += length - skip - taken;   // no room: the sender resends them
        }
    }
    if (command.offset + length <= rxPos_ && (command.flags & static_cast<uint8_t>(SidecarStreamFlag::Close))) {
        endSession();
    }
    response.length = static_cast<uint16_t>(taken);
    response.offset = rxPos_;
    return static_cast<uint8_t>(SidecarStreamStatus::Ok);
}

// IRAM: main pumps its Console stream from the PBI interrupt, hot
// (main/consoleScreen.cpp).
IRAM_ATTR bool SidecarStream::pump(SidecarPeer &peer, uint32_t timeoutUs)
{
    const bool opening = requestOpen_.load();
    uint8_t flags = 0;
    uint16_t session = session_;
    if (opening) {
        flags |= static_cast<uint8_t>(SidecarStreamFlag::Open);
        session = nextSession_ + 1;
        if (session == 0) {
            session = 1;
        }
    } else if (!open_.load()) {
        discardTx();   // no session: nowhere to send it
        requestClose_.store(false);
        return false;
    }
    const uint32_t txOffset = opening ? 0 : txPos_;
    const uint32_t queued = txQueued();
    const uint32_t n = std::min<uint32_t>(queued, StreamCommand::kDataBytes);
    const bool closing = requestClose_.load() && n == queued;
    if (closing) {
        flags |= static_cast<uint8_t>(SidecarStreamFlag::Close);
    }
    if (flags == 0 && n == 0) {
        return false;
    }
    StreamCommand &command = peer.scratchCommand<StreamCommand>();
    command.body.channel = channel_;
    command.body.flags = flags;
    command.body.length = static_cast<uint16_t>(n);
    command.body.session = session;
    command.body.offset = txOffset;
    const uint32_t tail = txTail_.load();
    for (uint32_t i = 0; i < n; ++i) {
        command.data[i] = tx_[(tail + i) & txMask_];
    }
    StreamResponse &response = peer.scratchResponse<StreamResponse>();
    if (peer.transact(SidecarCommand::Stream, &command, &response, timeoutUs) != SidecarResult::Ok ||
        peer.loopback()) {
        return false;   // try again later: the same session and offset make a resend safe
    }
    if (opening) {
        nextSession_ = session;
        requestOpen_.store(false);
        startSession(session);
    }
    if (response.header.status != static_cast<uint8_t>(SidecarStreamStatus::Ok)) {
        endSession();   // the peer isn't in this session, or has no such channel
        discardTx();
        requestClose_.store(false);
        return true;
    }
    const uint32_t taken = response.body.offset > txPos_ ? std::min(response.body.offset - txPos_, n) : 0;
    txTail_.store(tail + taken);
    txPos_ += taken;
    txTotal_ += taken;
    if (closing && taken == n) {
        requestClose_.store(false);
        endSession();
    }
    return true;
}

// Answer pending_: once the peer has acked our previous frame, the
// response is built in tx_ itself (a copy of the command, status 0) by
// handler, which returns false for no response, and becomes our new frame.
// Nothing rewrites tx_ while the handler runs (it doesn't pump; main's LOG
// stays off the link while it's busy). If the handler declines, tx_ holds
// its partial work under our old, acked frameSeq: a peer ignores the
// content of a frame it has seen, and one that restarted drops the first
// command it sees on the wire.
template <typename Handler>
IRAM_ATTR bool SidecarPeer::respond(Handler &&handler)
{
    pendingValid_ = false;
    if (!primed_) {
        // The command on the wire when we started (pump()): possibly run
        // before a restart. Was every first command since begin(), which
        // dropped the Sidecar's first request after main's boot (its first
        // diagnostic-mode file command waited out its timeout).
        primed_ = true;
        flushOwedAck();
        return false;
    }
    if (!waitForAck(kRespondAckUs)) {
        flushOwedAck();
        return false;   // the peer never acked our last frame: it'll retry
    }
    memcpy(tx_ + kLinkBytes, pending_ + kLinkBytes, I2SLINK_PAYLOAD_BYTES - kLinkBytes);
    SidecarHeader *header = headerOf(tx_);
    const SidecarHeader command = *headerOf(pending_);
    header->status = 0;
    if (!handler(command)) {
        flushOwedAck();
        return false;   // unknown command: no response; the sender times out
    }
    // Always echo the header; keep the status the handler set.
    header->command = command.command;
    header->sequence = command.sequence;
    header->flags = command.flags;
    {
        const uint32_t us = (ticksNow() - newAt_) / kTicksPerUs;
        size_t b = 0;
        while (b < 13 && us >= (8u << b)) ++b;
        ++responseTimes_.hist[b];
    }
    writeNewFrame(SidecarMode::Response);
    ++served_;
    return true;
}

IRAM_ATTR bool SidecarPeer::readyToRespond()
{
    const auto acked = [this]() __attribute__((always_inline)) {
        return linkOf(tx_)->mode == static_cast<uint8_t>(SidecarMode::Idle) || peerAck_ == txSeq_;
    };
    if (acked()) {
        return true;
    }
    // The ack comes in the peer's next frame (an ack-only rewrite): look
    // once. pending_ keeps the command meanwhile.
    if (i2slink_hint(link_)) {
        pump(0);
    }
    return acked();
}

// Read a new frame and keep it if it's a command; true if pending_ holds
// one now. With nothing new, one i2slink_hint() (a couple of loads).
IRAM_ATTR bool SidecarPeer::takeCommand(bool deferAck)
{
    if (pendingValid_) {
        return true;
    }
    if (!i2slink_hint(link_)) {
        return false;
    }
    ++hintReads_;
    if (!pump(0, deferAck)) {
        return false;
    }
    if (linkOf(rx_)->mode != static_cast<uint8_t>(SidecarMode::Command)) {
        return false;
    }
    memcpy(pending_, rx_, I2SLINK_PAYLOAD_BYTES);
    pendingValid_ = true;
    return true;
}

// ---------------------------------------------------------------------------
// Sidecar (host side)
// ---------------------------------------------------------------------------

esp_err_t Sidecar::begin(const i2slink_config_t &config)
{
    present_ = false;
    return SidecarPeer::begin(config, SidecarRole::Priority);
}

// Everything from probe() down runs from IRAM, never flash: on the host
// it polls on core 0 beside the core 1 bus loop.
IRAM_ATTR bool Sidecar::probe(uint32_t timeoutUs, uint32_t retryUs)
{
    const uint32_t start = ticksNow();
    for (;;) {
        const uint32_t remaining = remainingUs(start, timeoutUs);
        if (remaining == 0) {
            present_ = false;
            return false;
        }
        // Each try is a new frame, so a Sidecar that dropped the previous
        // one (its first command after a restart) sees a new command.
        NopCommand &command = scratchCommand<NopCommand>();
        NopResponse &response = scratchResponse<NopResponse>();
        if (nop(command, response, std::min(retryUs, remaining)) == SidecarResult::Ok) {
            present_ = true;
            return true;
        }
    }
}

IRAM_ATTR SidecarResult Sidecar::nop(NopCommand &command, NopResponse &response, uint32_t timeoutUs)
{
    return transact(SidecarCommand::Nop, &command, &response, timeoutUs);
}

IRAM_ATTR SidecarResult Sidecar::sio(SioCommand &command, SioResponse &response, uint32_t timeoutUs)
{
    return transact(SidecarCommand::Sio, &command, &response, timeoutUs);
}

IRAM_ATTR SidecarResult Sidecar::cio(CioCommand &command, CioResponse &response, uint32_t timeoutUs)
{
    return transact(SidecarCommand::Cio, &command, &response, timeoutUs);
}

SidecarResult Sidecar::consoleIn(ConsoleInCommand &command, ConsoleInResponse &response, uint32_t timeoutUs)
{
    command.body.length = 0;
    command.body.reserved = 0;
    const SidecarResult r = transact(SidecarCommand::ConsoleIn, &command, &response, timeoutUs);
    if (r == SidecarResult::Ok && response.body.length > ConsoleInResponse::kDataBytes) {
        return SidecarResult::Mismatch;   // a bad length: take none of it
    }
    return r;
}

IRAM_ATTR SidecarResult Sidecar::serialOut(const void *data, uint16_t len, uint8_t level, uint32_t timeoutUs)
{
    if (len > SerialOutCommand::kDataBytes) {
        len = SerialOutCommand::kDataBytes;
    }
    SerialOutCommand &command = serialOutCommand_;
    command.header.flags = 0;
    command.body.level = level;
    command.body.reserved = 0;
    command.body.length = len;
    memcpy(command.data, data, len);
    const SerialOutResponse &response = *reinterpret_cast<SerialOutResponse *>(&command);   // in place
    const SidecarResult r = transact(SidecarCommand::SerialOut, &command, &command, timeoutUs);
    if (r == SidecarResult::Ok && response.header.status != 0) {
        return SidecarResult::Mismatch;   // answered, but not taken (dropped)
    }
    return r;
}

IRAM_ATTR SidecarResult Sidecar::systemControl(uint32_t setFlags, uint32_t clearFlags, SidecarSampleAction action,
                                               uint8_t category, uint32_t timeoutUs, uint32_t *flags,
                                               uint32_t *periods)
{
    SystemControlCommand &command = scratchCommand<SystemControlCommand>();
    command.body.setFlags = setFlags;
    command.body.clearFlags = clearFlags;
    command.body.sampleAction = static_cast<uint8_t>(action);
    command.body.category = category;
    SystemControlResponse &response = scratchResponse<SystemControlResponse>();
    const SidecarResult r = transact(SidecarCommand::SystemControl, &command, &response, timeoutUs);
    if (r == SidecarResult::Ok && response.header.status != 0) {
        return SidecarResult::Mismatch;   // answered, not done
    }
    if (r == SidecarResult::Ok && flags) {
        *flags = response.body.flags;
    }
    if (r == SidecarResult::Ok && periods) {
        *periods = response.body.periods;
    }
    return r;
}

IRAM_ATTR SidecarResult Sidecar::diskRotate(uint32_t timeoutUs)
{
    DiskRotateCommand &command = scratchCommand<DiskRotateCommand>();   // zeroed
    DiskRotateResponse &response = scratchResponse<DiskRotateResponse>();
    const SidecarResult r = transact(SidecarCommand::DiskRotate, &command, &response, timeoutUs);
    if (r == SidecarResult::Ok && response.header.status != 0) {
        return SidecarResult::Mismatch;   // answered, not done
    }
    return r;
}

// poll()'s answers. always_inline: it must land in poll()'s IRAM (the
// hot-call check), not flash.
inline __attribute__((always_inline)) bool Sidecar::handleHost(const SidecarHeader &header)
{
    if (handleBuiltin(header)) {
        return true;
    }
    switch (static_cast<SidecarCommand>(header.command)) {
    case SidecarCommand::ReadVersion:
    case SidecarCommand::ReadChunk: {
        // Core: only in diagnostic mode (pollDiagnostic()); it reads flash.
        const uint8_t object = reinterpret_cast<ReadChunkCommand *>(pending_)->body.object;
        headerOf(tx_)->status = static_cast<uint8_t>(
            object == static_cast<uint8_t>(SidecarObject::Core) ? SidecarReadStatus::Unavailable
                                                                 : SidecarReadStatus::NoObject);
        return true;
    }
    case SidecarCommand::EraseCore:
        // Diagnostic mode only (pollDiagnostic()): it writes flash.
        headerOf(tx_)->status = static_cast<uint8_t>(SidecarEraseStatus::Unavailable);
        return true;
    case SidecarCommand::Stream:
        handleStream();   // hot-safe: IRAM, memory only
        return true;
    case SidecarCommand::SetFlags: {
        // Recorded only (memory): main's loop acts on them after poll().
        mainFlags_ |= reinterpret_cast<const SetFlagsCommand *>(pending_)->body.setFlags;
        reinterpret_cast<SetFlagsResponse *>(tx_)->body.pending = mainFlags_;
        return true;
    }
    default:
        return false;   // the host serves nothing else: the Sidecar times out
    }
}

IRAM_ATTR bool Sidecar::poll()
{
    if (!link_ || loopback_) {
        return false;   // loopback: no peer, only our own frames
    }
    BusyScope busy(busy_);
    // takeCommand() and readyToRespond() read only after a true hint() (a
    // read can then wait up to one wire cycle for the beam window; a
    // lockless one searches); a response whose turn hasn't come (our last
    // frame not yet acked) waits for a later poll, not in respond().
    if (!takeCommand() || !readyToRespond()) {
        return false;
    }
    // always_inline: the handler must land in poll()'s IRAM, not flash.
    return respond([this](const SidecarHeader &header) __attribute__((always_inline)) {
        return handleHost(header);
    });
}

bool Sidecar::pollDiagnostic()
{
    if (!link_ || loopback_) {
        return false;
    }
    BusyScope busy(busy_);
    if (!takeCommand() || !readyToRespond()) {
        return false;
    }
    return respond([this](const SidecarHeader &header) {
        const auto command = static_cast<SidecarCommand>(header.command);
        if (command == SidecarCommand::EraseCore) {
            const uint32_t version = reinterpret_cast<EraseCoreCommand *>(pending_)->body.version;
            SidecarEraseStatus status = SidecarEraseStatus::Unavailable;
            if (coreEraser_ && coreSize_ != 0) {
                if (version != coreVersion_) {
                    status = SidecarEraseStatus::OtherCore;
                } else if (coreEraser_()) {
                    status = SidecarEraseStatus::Erased;
                    coreSize_ = 0;   // the Core object is gone
                    coreVersion_ = 0;
                } else {
                    status = SidecarEraseStatus::IoError;
                }
            }
            headerOf(tx_)->status = static_cast<uint8_t>(status);
            return true;
        }
        const bool core = (command == SidecarCommand::ReadVersion || command == SidecarCommand::ReadChunk) &&
                          reinterpret_cast<ReadChunkCommand *>(pending_)->body.object ==
                              static_cast<uint8_t>(SidecarObject::Core);
        if (!core && diagnosticHandler_ && diagnosticHandler_(command, tx_)) {
            return true;
        }
        if (!core) {
            return handleHost(header);
        }
        if (!coreReader_ || coreSize_ == 0) {
            headerOf(tx_)->status = static_cast<uint8_t>(SidecarReadStatus::Unavailable);
            return true;
        }
        if (command == SidecarCommand::ReadVersion) {
            auto &response = *reinterpret_cast<ReadVersionResponse *>(tx_);
            response.body.size = coreSize_;
            response.body.version = coreVersion_;
            response.header.status = static_cast<uint8_t>(SidecarReadStatus::Ok);
            return true;
        }
        auto &response = *reinterpret_cast<ReadChunkResponse *>(tx_);
        const uint32_t offset = response.body.offset;
        const uint32_t left = offset < coreSize_ ? coreSize_ - offset : 0;
        const uint32_t length = std::min<uint32_t>(left, sizeof(response.data));
        if (length && !coreReader_(offset, response.data, length)) {
            response.header.status = static_cast<uint8_t>(SidecarReadStatus::IoError);
            return true;
        }
        response.body.length = static_cast<uint16_t>(length);
        response.header.status = static_cast<uint8_t>(SidecarReadStatus::Ok);
        return true;
    });
}

bool Sidecar::mount(int unitId, const std::string &diskSpec, uint32_t timeoutUs, bool *notFound)
{
    if (!present_) {
        LOG("Sidecar: D%d: '%s': no Sidecar present\n", unitId, diskSpec.c_str());
        return false;
    }
    MountCommand &command = scratchCommand<MountCommand>();
    if (unitId < 1 || unitId > 255 || diskSpec.size() >= sizeof(command.data)) {
        LOG("Sidecar: D%d: '%s': bad unit or diskSpec too long (max %u bytes)\n", unitId,
               diskSpec.c_str(), (unsigned)sizeof(command.data) - 1);
        return false;
    }
    command.body.unit = static_cast<uint8_t>(unitId);
    memcpy(command.data, diskSpec.c_str(), diskSpec.size() + 1);
    MountResponse &response = scratchResponse<MountResponse>();
    const SidecarResult result = transact(SidecarCommand::Mount, &command, &response, timeoutUs);
    if (result != SidecarResult::Ok) {
        LOG("Sidecar: D%d: '%s': mount %s (i2slink status %d)\n", unitId, diskSpec.c_str(),
               result == SidecarResult::Timeout ? "timed out" : "link fault", (int)lastStatus_);
        return false;
    }
    if (loopback_) {
        LOG("Sidecar: D%d: '%s': loopback, the mount command came back as its echo\n", unitId,
               diskSpec.c_str());
        return false;
    }
    if (notFound) *notFound = response.header.status == static_cast<uint8_t>(SidecarMountStatus::NotFound);
    switch (static_cast<SidecarMountStatus>(response.header.status)) {
    case SidecarMountStatus::NotFound:
        LOG("Sidecar: D%d: '%s': not on the Sidecar\n", unitId, diskSpec.c_str());
        return false;
    case SidecarMountStatus::Mounted:
        LOG("Sidecar: D%d: '%s' mounted on the Sidecar\n", unitId, diskSpec.c_str());
        return true;
    case SidecarMountStatus::Failed:
        LOG("Sidecar: D%d: '%s': the Sidecar could not mount it\n", unitId, diskSpec.c_str());
        return false;
    default:
        LOG("Sidecar: D%d: '%s': mount rejected (status %u)\n", unitId, diskSpec.c_str(),
               (unsigned)response.header.status);
        return false;
    }
}

IRAM_ATTR SidecarResult Sidecar::loopbackCheck(uint32_t timeoutUs)
{
    // A body that differs every call (xorshift32 seeded from the sequence
    // number this command is about to get), so a stale echo can't pass.
    // Not esp_random(): that reads the RNG peripheral.
    // The echo lands on the command (scratchResponse()), so the body is
    // checked against the same xorshift stream, regenerated.
    NopCommand &command = scratchCommand<NopCommand>();
    NopResponse &response = scratchResponse<NopResponse>();
    const uint32_t seed = nextSequence_ * 2654435761u | 1u;
    const auto next = [](uint32_t &state) __attribute__((always_inline)) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return static_cast<uint8_t>(state);
    };
    uint32_t state = seed;
    uint8_t *bytes = reinterpret_cast<uint8_t *>(&command);
    for (size_t index = kLinkBytes + sizeof(SidecarHeader); index < sizeof(command); ++index) {
        bytes[index] = next(state);
    }
    command.header.flags = 0;
    const SidecarHeader sent = command.header;   // as transact() fills it in, below
    const uint32_t sequence = nextSequence_;
    const SidecarResult result = nop(command, response, timeoutUs);
    if (result != SidecarResult::Ok) {
        return result;
    }
    // From the message header on (the link headers differ). A plain loop:
    // memcmp() isn't on the hot-call check's ROM allowlist.
    if (response.header.command != static_cast<uint8_t>(SidecarCommand::Nop) ||
        response.header.sequence != sequence || response.header.flags != sent.flags ||
        response.header.status != 0) {
        return SidecarResult::Mismatch;
    }
    const uint8_t *echoed = reinterpret_cast<const uint8_t *>(&response);
    state = seed;
    for (size_t index = kLinkBytes + sizeof(SidecarHeader); index < sizeof(command); ++index) {
        if (echoed[index] != next(state)) {
            return SidecarResult::Mismatch;
        }
    }
    return SidecarResult::Ok;
}

// ---------------------------------------------------------------------------
// SidecarService (Sidecar side)
// ---------------------------------------------------------------------------

// While the link is down (no host yet, no clock), hint() is always true and
// each read() spends its sync timeout searching; back off so service() stays
// cheap for the outer loop.
static constexpr int64_t kFaultBackoffUs = 10000;

esp_err_t SidecarService::begin(const i2slink_config_t &config)
{
    retryAfterUs_ = 0;
    return SidecarPeer::begin(config, SidecarRole::Subordinate);
}

bool SidecarService::service()
{
    if (!link_) {
        return false;
    }
    BusyScope busy(busy_);
    if (!pendingValid_) {
        if (retryAfterUs_ && esp_timer_get_time() < retryAfterUs_) {
            return false;
        }
        if (!takeCommand(true)) {   // answered below: the response carries the ack
            // TIMEOUT or NEW (nothing for us): fine. Anything else is a link
            // fault: try again later.
            const bool fault = lastStatus_ != I2SLINK_TIMEOUT && lastStatus_ != I2SLINK_NEW;
            retryAfterUs_ = fault ? esp_timer_get_time() + kFaultBackoffUs : 0;
            return false;
        }
        retryAfterUs_ = 0;
    }
    return respond([this](const SidecarHeader &header) __attribute__((always_inline)) {
        // This side's files for the host (SidecarFileServer), if served.
        if (fileHandler_ && fileHandler_(static_cast<SidecarCommand>(header.command), tx_)) {
            return true;
        }
        switch (static_cast<SidecarCommand>(header.command)) {
        case SidecarCommand::Nop:
            handleNop();
            return true;   // the echo is the answer
        case SidecarCommand::Sio:
            handleSio(*reinterpret_cast<const SioCommand *>(pending_),
                      *reinterpret_cast<SioResponse *>(tx_));
            return true;
        case SidecarCommand::Cio:
            handleCio(*reinterpret_cast<const CioCommand *>(pending_),
                      *reinterpret_cast<CioResponse *>(tx_));
            return true;
        case SidecarCommand::BootStatus:
            handleBootStatus(*reinterpret_cast<const BootStatusCommand *>(pending_),
                             *reinterpret_cast<BootStatusResponse *>(tx_));
            return true;
        case SidecarCommand::Mount:
            handleMount(*reinterpret_cast<const MountCommand *>(pending_),
                        *reinterpret_cast<MountResponse *>(tx_));
            return true;
        case SidecarCommand::SerialOut: {
            const auto &command = *reinterpret_cast<const SerialOutCommand *>(pending_);
            auto &response = *reinterpret_cast<SerialOutResponse *>(tx_);
            if (command.body.length > SerialOutCommand::kDataBytes) {
                response.header.status = 2;   // BadRequest
            } else {
                handleSerialOut(command, response);
            }
            return true;
        }
        case SidecarCommand::ConsoleIn:
            handleConsoleIn(*reinterpret_cast<const ConsoleInCommand *>(pending_),
                            *reinterpret_cast<ConsoleInResponse *>(tx_));
            return true;
        case SidecarCommand::Stream:
            handleStream();
            return true;
        case SidecarCommand::SystemControl:
            handleSystemControl(*reinterpret_cast<const SystemControlCommand *>(pending_),
                                *reinterpret_cast<SystemControlResponse *>(tx_));
            return true;
        case SidecarCommand::DiskRotate:
            handleDiskRotate(*reinterpret_cast<const DiskRotateCommand *>(pending_),
                             *reinterpret_cast<DiskRotateResponse *>(tx_));
            return true;
        case SidecarCommand::ReadVersion:
            if (!handleBuiltin(header)) {
                handleReadVersion(*reinterpret_cast<const ReadVersionCommand *>(pending_),
                                  *reinterpret_cast<ReadVersionResponse *>(tx_));
            }
            return true;
        case SidecarCommand::ReadChunk:
            if (!handleBuiltin(header)) {
                handleReadChunk(*reinterpret_cast<const ReadChunkCommand *>(pending_),
                                *reinterpret_cast<ReadChunkResponse *>(tx_));
            }
            return true;
        default:
            return false;   // unknown command: no response; the host times out
        }
    });
}

void SidecarService::handleReadVersion(const ReadVersionCommand &, ReadVersionResponse &response)
{
    response.header.status = static_cast<uint8_t>(SidecarReadStatus::NoObject);
}

void SidecarService::handleReadChunk(const ReadChunkCommand &, ReadChunkResponse &response)
{
    response.header.status = static_cast<uint8_t>(SidecarReadStatus::NoObject);
}
