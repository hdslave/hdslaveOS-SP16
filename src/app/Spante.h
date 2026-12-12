// Optional Ethernet track output. The audio callback owns only TrackTap's producer.
#pragma once

#include "audio/bridge/DriftController.h"
#include "base/os/Socket.h"
#include "base/os/Thread.h"
#include "base/rt/TimingHistogram.h"
#include "base/threads/ThreadMap.h"
#include "dsp/Asrc.h"
#include "engine/taps/TrackTap.h"

#include <atomic>
#include <optional>
#include <string_view>

namespace app::spante
{
constexpr int kFrames = 48;
constexpr int kChannels = 8;
constexpr int kFlows = base::kTracks / kChannels;
constexpr int kRate = 48000;
constexpr std::uint16_t kPort = 5004;
using Audio = std::array<std::array<float, kFrames>, base::kTracks>;
using Packet = std::array<std::byte, 12 + kFrames * kChannels * 3>;

Packet encode(const Audio& audio, unsigned flow, std::uint16_t seq, std::uint32_t timestamp, std::uint32_t ssrc,
              bool first) noexcept;
std::optional<base::os::Ipv4> destination(std::string_view text) noexcept;

// The direct media timeline counts samples. Rescheduling an empty producer
// can move its next deadline without inventing a hole in either RTP stream.
// The externally disciplined mode always uses its absolute 48 kHz grid.
class PacketClock
{
public:
    static constexpr std::int64_t kPeriod = 1'000'000;
    static constexpr std::int64_t kStale = 20 * kPeriod;
    explicit PacketClock(bool external, bool multicast = false) noexcept
        : external_(external), stagger_(external || multicast) {}
    void anchor(std::int64_t now) noexcept { tick_ = now / kPeriod + 1; }
    std::int64_t deadline() const noexcept { return tick_ * kPeriod; }
    // Direct unicast releases the complete 16-channel tick in one wake.
    // Keep the existing two wire slots for multicast and external clocks.
    std::int64_t firstSend() const noexcept { return deadline() - (stagger_ ? kPeriod / 2 : 0); }
    std::int64_t prepareAt() const noexcept { return firstSend() - (stagger_ ? 150'000 : 350'000); }
    std::uint32_t timestamp(bool first) const noexcept
    {
        return first || external_ ? static_cast<std::uint32_t>((tick_ - 1) * kFrames) : next_;
    }
    void sent(std::uint32_t timestamp) noexcept
    {
        next_ = timestamp + kFrames;
        ++tick_;
        due_ = deadline();
    }
    // Moving a send slot cannot make a partial block fresh again. Measure
    // starvation from the original deadline until a pair actually leaves.
    std::int64_t remaining(std::int64_t now, bool first) const noexcept
    {
        return (first ? deadline() : due_) - now;
    }
    bool empty(std::int64_t now, bool first) noexcept
    {
        if (first)
            ++tick_;
        else if (! external_ && now - deadline() >= 3 * kPeriod)
        {
            anchor(now);
            return true;
        }
        return false;
    }

private:
    std::int64_t tick_ = 0, due_ = 0;
    std::uint32_t next_ = 0;
    bool external_, stagger_;
};

// One phase accumulator for both flows. Only the network worker touches this FIFO.
class Converter
{
public:
    explicit Converter(int period);
    void reset() noexcept;
    void append(const engine::TrackTap::Block& block) noexcept;
    bool render(Audio& out, int aheadNs = 0) noexcept;
    bool hasBlock() const noexcept { return haveBlock_; }
    std::uint32_t primeBlocks() const noexcept { return (prime_ + base::kBlockFrames - 1) / base::kBlockFrames; }
    unsigned trimmed() const noexcept { return trimmed_; }
    unsigned resets() const noexcept { return resets_; }

private:
    static constexpr double kStep = base::kEngineRate / kRate;
    static constexpr int kCapacity = 2 * base::kMaxDevicePeriod + 512;
    dsp::AsrcTable table_;
    dsp::Asrc asrc_;
    audio::bridge::DriftController drift_;
    std::array<std::array<float, kCapacity>, base::kTracks> fifo_{};
    double observation_ = -1.0;
    int begin_ = 0, fill_ = 0, prime_ = 0;
    unsigned resets_ = 0, trimmed_ = 0;
    std::uint32_t next_ = 0;
    bool started_ = false, haveBlock_ = false;
};

// A single local UDP queue overflow must not take down a healthy
// session. Publish only transitions, with one writer and a slow reader.
class SendHealth
{
public:
    void observe(bool sent) noexcept
    {
        if (sent)
        {
            if (failures_ == kLimit)
                down_.store(false, std::memory_order_relaxed);
            failures_ = 0;
        }
        else if (failures_ < kLimit && ++failures_ == kLimit)
            down_.store(true, std::memory_order_relaxed);
    }
    bool failed() const noexcept { return down_.load(std::memory_order_relaxed); }

private:
    static constexpr unsigned kLimit = 64; // both ports failing for 32 ms
    unsigned failures_ = 0;
    std::atomic<bool> down_{false};
};

class Sender
{
public:
    Sender(int period, engine::TrackTap& source) : tap(source), converter_(period), droppedAtStart_(tap.dropped()) {}
    ~Sender();
    base::Result<void> start(const base::threads::ThreadMap& map, std::string_view to, std::string_view interfaceName,
                             std::string_view taiOffset);
    bool sendFailed() const noexcept { return health_.failed(); }

private:
    void run() noexcept;
    engine::TrackTap& tap;
    Converter converter_;
    const std::uint32_t droppedAtStart_;
    SendHealth health_;
    base::os::UdpSocket socket_;
    base::os::Ipv4 dest_;
    std::optional<int> taiOffset_;
    std::atomic<bool> stop_{false};
    base::os::Thread thread_;
    base::rt::TimingHistogram lateness_;
    bool rawClock_ = false; // written by worker, read only after join
    base::os::Applied applied_;
    std::uint64_t pairs_ = 0, errors_ = 0, trimmed_ = 0, rebases_ = 0, preparedEarly_ = 0;
};
} // namespace app::spante
