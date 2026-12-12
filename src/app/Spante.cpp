#include "app/Spante.h"

#include "base/Log.h"
#include "base/os/Time.h"
#include "base/simd/Packed24.h"
#include "base/threads/Spawn.h"

#include <algorithm>
#include <charconv>
#include <cstring>

namespace app::spante
{
namespace
{
bool number(std::string_view text, int& value, int maximum) noexcept
{
    if (text.empty())
        return false;
    const auto end = text.data() + text.size();
    const auto r = std::from_chars(text.data(), end, value);
    return r.ec == std::errc{} && r.ptr == end && value >= 0 && value <= maximum;
}
} // namespace

std::optional<base::os::Ipv4> destination(std::string_view text) noexcept
{
    base::os::Ipv4 ip;
    for (std::size_t i = 0; i < ip.octets.size(); ++i)
    {
        const auto dot = text.find('.');
        int n = 0;
        if (! number(text.substr(0, dot), n, 255) || (dot == text.npos) != (i + 1 == ip.octets.size()))
            return {};
        ip.octets[i] = static_cast<std::uint8_t>(n);
        if (dot != text.npos)
            text.remove_prefix(dot + 1);
    }
    // Unicast or administratively scoped multicast only.
    if (ip.octets[0] == 0 || (ip.octets[0] >= 224 && ip.octets[0] != 239))
        return {};
    return ip;
}

Packet encode(const Audio& audio, unsigned flow, std::uint16_t seq, std::uint32_t timestamp, std::uint32_t ssrc,
              bool first) noexcept
{
    Packet pkt;
    std::size_t pos = 0;
    const auto put = [&](std::uint32_t value, int bytes)
    {
        while (bytes > 0)
            pkt[pos++] = static_cast<std::byte>((value >> (8 * --bytes)) & 255u);
    };
    put(0x80, 1);
    put(first ? 0xe0 : 0x60, 1);
    put(seq, 2);
    put(timestamp, 4);
    put(ssrc, 4);
    using namespace base::simd;
    static_assert(kFrames % 4 == 0 && kChannels % 4 == 0);
    const auto one = F32x4::splat(1.0f);
    const auto zero = I32x4::splat(0);
    const auto lo = F32x4::splat(-1.0f);
    const auto hi = F32x4::splat(1.0f - 0x1p-23f);
    // Four successive samples from the same strip. In [1,2] a binary32
    // step is one L24 unit. Adding 1 rounds the magnitude to nearest even,
    // then subtracting the bit pattern of 1 gives the integer magnitude.
    // Keep the sign separate so that -1 maps to -8388608 exactly.
    // Finish four strips before loading the next four. This keeps the
    // transpose in registers on the unit's 32-bit NEON backend.
    for (int c = 0; c < kChannels; c += 4)
        for (int i = 0; i < kFrames; i += 4)
        {
            I32x4 cols[4];
            for (int k = 0; k < 4; ++k)
            {
                const auto x = F32x4::load(audio[flow * kChannels + c + k].data() + i);
                const auto finite = lessThan(bitsOf(abs(x)), I32x4::splat(0x7f800000));
                const auto safe = select(finite, clamp(x, lo, hi), F32x4::zero());
                const auto magnitude = bitsOf(abs(safe) + one) - bitsOf(one);
                cols[k] = select(lessThan(bitsOf(safe), zero), zero - magnitude, magnitude);
            }
            storeS24BETransposed(pkt.data() + pos + (i * kChannels + c) * 3, kChannels * 3, cols);
        }
    return pkt;
}

Converter::Converter(int period)
{
    table_.build(dsp::AsrcQuality::Standard);
    asrc_.prepare(table_, kStep);
    // One device burst plus a block of scheduling margin. The mean
    // pre-read depth is half a burst below the high-water mark.
    const int burst = std::clamp(period, base::kBlockFrames, base::kMaxDevicePeriod);
    prime_ = burst + base::kBlockFrames;
    audio::bridge::DriftTuning tuning;
    tuning.minBurst = (prime_ - burst * 0.5) / kStep - kFrames;
    tuning.jitterSeconds = 0;
    drift_.reset(kFrames, kRate, false, 0.0, tuning);
}

void Converter::reset() noexcept
{
    asrc_.reset(kStep);
    drift_.rearm();
    observation_ = -1.0;
    begin_ = fill_ = 0;
    started_ = haveBlock_ = false;
    ++resets_;
    for (auto& channel : fifo_)
        std::fill_n(channel.data(), table_.history(), 0.0f);
}

void Converter::append(const engine::TrackTap::Block& block) noexcept
{
    if ((haveBlock_ && next_ != block.index) || fill_ + base::kBlockFrames + table_.history() > kCapacity)
        reset(); // never splice opposite sides of an overrun through the filter
    haveBlock_ = true;
    next_ = block.index + 1;
    // Slide the window only when the next append reaches the physical end.
    // Keep the filter history contiguous with the remaining unread frames.
    const int live = table_.history() + fill_;
    if (begin_ + live + base::kBlockFrames > kCapacity)
    {
        for (auto& channel : fifo_)
            std::memmove(channel.data(), channel.data() + begin_, static_cast<std::size_t>(live) * sizeof(float));
        begin_ = 0;
    }
    for (std::size_t c = 0; c < fifo_.size(); ++c)
        std::copy_n(block.samples[c].data(), base::kBlockFrames, fifo_[c].data() + begin_ + live);
    fill_ += base::kBlockFrames;
}

bool Converter::render(Audio& out, int aheadNs) noexcept
{
    if (! started_ && fill_ < prime_)
        return false;
    // If the worker started late, do not ask a ppm drift servo to drain
    // several milliseconds of old audio. Preserve the FIR's real history.
    if (! started_ && fill_ > prime_)
    {
        const int excess = (fill_ - prime_) / base::kBlockFrames;
        begin_ += excess * base::kBlockFrames;
        fill_ -= excess * base::kBlockFrames;
        trimmed_ += static_cast<unsigned>(excess);
    }
    // Project an early observation to the usual preparation time. Keep
    // the first observation across retries. Measuring only after a new
    // block arrives hides low fills and drives the converter too fast.
    if (observation_ < 0.0)
        observation_ = fill_ / kStep + aheadNs * (kRate * 1e-9);
    if (fill_ < asrc_.framesNeeded(kFrames, kStep * 1.001))
        return false;
    const double step = kStep * (1.0 + drift_.update(observation_));
    observation_ = -1.0;
    started_ = true;
    std::array<const float*, base::kTracks> in;
    std::array<float*, base::kTracks> dst;
    for (std::size_t c = 0; c < fifo_.size(); ++c)
    {
        in[c] = fifo_[c].data() + begin_ + table_.history();
        dst[c] = out[c].data();
    }
    const int used = asrc_.process(in.data(), dst.data(), base::kTracks, kFrames, step);
    begin_ += used;
    fill_ -= used;
    return true;
}

base::Result<void> Sender::start(const base::threads::ThreadMap& map, std::string_view to,
                                 std::string_view interfaceName, std::string_view taiOffset)
{
    const auto ip = destination(to);
    if (! ip)
        return base::Error{"Expected a unicast or 239.x.x.x destination"};
    dest_ = *ip;
    if (! taiOffset.empty())
    {
        int offset = 0;
        if (! number(taiOffset, offset, 255))
            return base::Error{"Invalid TAI minus UTC offset"};
        taiOffset_ = offset;
    }
    auto local = base::os::Ipv4::any();
    if (! interfaceName.empty())
    {
        for (const auto& nic : base::os::networkInterfaces())
            if (nic.name == interfaceName && nic.up)
                local = nic.address;
        if (local == base::os::Ipv4::any())
            return base::Error{"No IPv4 address on the requested interface"};
    }
    auto socket = base::os::UdpSocket::bind(local, 0, false);
    if (! socket)
        return socket.error();
    if (! socket->configureAudio(dest_, local))
        return base::Error{"Could not configure the RTP socket"};
    socket_ = std::move(socket.value());
    // Trim the tap only after the route is usable, before the sole
    // consumer starts. Failed address/port checks cost no audio copies.
    tap.activate();
    auto thread = base::threads::spawn(
        map, base::threads::Role::Spante, [this] { run(); }, "spante",
        [this](const base::os::Applied& applied) { applied_ = applied; });
    if (! thread)
    {
        tap.deactivate();
        return thread.error();
    }
    thread_ = std::move(thread.value());
    APP_LOG_INFO("spante", "%s:5004/5006, L24/48000/8 x 2, %s", dest_.text().c_str(),
                 taiOffset_ ? "requires externally PTP-disciplined UTC" : "local clock");
    return {};
}

Sender::~Sender()
{
    stop_.store(true, std::memory_order_release);
    if (! thread_.joinable())
        return;
    thread_.join();
    APP_LOG_INFO("spante", "clock=%s prepared_early=%llu",
                 taiOffset_ ? "external UTC" : rawClock_ ? "raw" : "monotonic fallback",
                 static_cast<unsigned long long>(preparedEarly_));
    APP_LOG_INFO("spante", "realtime=%d priority=%d pinned=%d send_late_us p99=%llu p999=%llu max=%llu",
                 applied_.realtime, applied_.priority, applied_.pinned,
                 static_cast<unsigned long long>(lateness_.percentileUs(990)),
                 static_cast<unsigned long long>(lateness_.percentileUs(999)),
                 static_cast<unsigned long long>(lateness_.maxUs()));
    APP_LOG_INFO("spante", "packet pairs=%llu send errors=%llu dropped blocks=%u resets=%u trimmed=%llu rebases=%llu",
                 static_cast<unsigned long long>(pairs_), static_cast<unsigned long long>(errors_),
                 tap.dropped() - droppedAtStart_,
                 converter_.resets(), static_cast<unsigned long long>(trimmed_ + converter_.trimmed()),
                 static_cast<unsigned long long>(rebases_));
}

void Sender::run() noexcept
{
    constexpr auto ms = PacketClock::kPeriod;
    // A direct link follows the local oscillator. Linux may slew its
    // monotonic timer along with UTC, but the codec keeps sampling.
    rawClock_ = ! taiOffset_ && base::os::rawMonotonicNs() >= 0;
    const auto clock = [this]() -> std::int64_t
    {
        if (taiOffset_)
            return base::os::wallNs() + *taiOffset_ * 1'000'000'000LL;
        if (rawClock_)
        {
            const auto raw = base::os::rawMonotonicNs();
            if (raw >= 0)
                return raw;
            rawClock_ = false; // stay on the fallback if a read fails
        }
        return base::os::monotonicNs();
    };
    const auto sleepUntil = [&](std::int64_t slot)
    {
        // Never give a raw or TAI timestamp to the monotonic sleep API.
        // Translate just this wait, then recheck after an early wake.
        // Bound retries if a clock steps backwards or stops advancing.
        for (int retry = 0; retry < 3; ++retry)
        {
            const auto mono = base::os::monotonicNs();
            const auto now = (rawClock_ || taiOffset_) ? clock() : mono;
            const auto remaining = slot - now;
            if (remaining <= 0 || remaining > ms)
                return remaining;
            base::os::sleepUntilNs(mono + remaining);
        }
        return slot - clock();
    };
    // Convert and pack before the deadline. Never spin on an audio or network core.
    PacketClock schedule(taiOffset_.has_value(), dest_.octets[0] == 239);
    schedule.anchor(clock());
    auto ssrc = static_cast<std::uint32_t>(base::os::monotonicNs()) ^ (socket_.localPort() * 65537u);
    auto seq = static_cast<std::uint16_t>(ssrc);
    bool first = true;
    const auto restart = [&](std::int64_t remaining)
    {
        // A stale backlog would take seconds to drain through a ppm servo.
        lateness_.add(-remaining);
        trimmed_ += tap.trim(converter_.primeBlocks());
        converter_.reset();
        schedule.anchor(clock());
        ++ssrc;
        first = true;
    };
    const auto append = [this](const auto& b) { converter_.append(b); };
    while (! stop_.load(std::memory_order_acquire))
    {
        const auto deadline = schedule.deadline();
        const auto firstSend = schedule.firstSend();
        const auto now = clock();
        const auto wait = deadline - now;
        const auto remainingAudio = schedule.remaining(now, first);
        if (remainingAudio <= -PacketClock::kStale || wait > ms)
        {
            restart(wait > ms ? wait : remainingAudio);
            continue;
        }
        const auto ahead = schedule.prepareAt() - now;
        if (first && ahead > 0)
        {
            sleepUntil(schedule.prepareAt());
            continue;
        }
        const auto resets = converter_.resets();
        // One bounded snapshot at startup so the converter can trim the full
        // backlog before the first send. Normal iterations service smaller bursts.
        const auto limit = first ? engine::TrackTap::kCapacity : 8u;
        for (unsigned n = 0; n < limit; ++n)
            if (! tap.consume(append))
                break;
        if (resets != converter_.resets())
        {
            ++ssrc;
            first = true;
        }
        Audio audio;
        if (! converter_.render(audio, ahead > 0 ? static_cast<int>(ahead) : 0))
        {
            // A block can become ready during the preparation window. If a
            // running producer is late, retry the same timestamp without spinning.
            // With no source block at all we cannot prime this tick.
            // Check once per millisecond until the producer returns.
            if (first && ! converter_.hasBlock())
            {
                schedule.empty(now, true);
                sleepUntil(schedule.prepareAt());
            }
            else if (ahead > 0)
                sleepUntil(schedule.prepareAt());
            else if (now < firstSend)
                sleepUntil(firstSend);
            else if (wait > 0)
                sleepUntil(deadline);
            else if (schedule.empty(now, first))
                ++rebases_;
            else if (! first)
                base::os::sleepForNs(150'000);
            continue;
        }
        if (ahead > 0)
            ++preparedEarly_;
        const auto ts = schedule.timestamp(first);
        std::array<Packet, kFlows> packets;
        for (unsigned f = 0; f < kFlows; ++f)
            packets[f] = encode(audio, f, seq, ts, ssrc ^ (f << 31), first);
        // The Mac needs both halves. Reuse the first send's clock reading
        // for the second when they share a slot, including the stall check.
        bool interrupted = false;
        auto remaining = sleepUntil(firstSend);
        for (unsigned f = 0; f < kFlows; ++f)
        {
            const auto slot = f == 0 ? firstSend : deadline;
            if (f != 0 && firstSend != deadline)
                remaining = sleepUntil(slot);
            if (remaining > 0 || remaining <= -PacketClock::kStale)
            {
                restart(remaining);
                interrupted = true;
                break;
            }
            const bool sent = socket_.sendTo(dest_, static_cast<std::uint16_t>(kPort + 2 * f), packets[f]);
            health_.observe(sent);
            if (! sent)
                ++errors_;
            remaining = slot - clock();
            lateness_.add(-remaining);
        }
        if (interrupted)
            continue;
        ++seq;
        ++pairs_;
        first = false;
        schedule.sent(ts);
    }
}
} // namespace app::spante
