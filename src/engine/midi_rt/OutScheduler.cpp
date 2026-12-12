#include "engine/midi_rt/OutScheduler.h"

#include "engine/ExchangeBits.h"

#include <bit>

namespace engine::midi_rt
{
namespace
{
std::uint8_t u8(int v) noexcept { return static_cast<std::uint8_t>(v); }
} // namespace

void OutScheduler::reset() noexcept
{
    numEvents_ = numOffs_ = 0;
    as1Programs_ = {};
    failedPrograms_ = {};
    retryPrograms_ = false;
    deferredOffs_ = {};
    deferredPorts_ = 0;
    activity_ = {};
    meterOwners_ = {};
    meterRefs_ = {};
    for (auto& s : sounding_)
        s = {};
}

void OutScheduler::deferNoteOff(const MidiOutEvent& e) noexcept
{
    if ((e.bytes[0] & 0xF0) != 0x80 || e.size != 3 || e.bytes[1] >= 128)
        return;
    const auto note = e.bytes[1];
    deferredOffs_[idx(e.port, channelOf(e.bytes[0]))][note >> 5] |= 1u << (note & 31);
    deferredPorts_ |= 1u << e.port;
}

void OutScheduler::beginBlock(std::int64_t blockStart) noexcept
{
    blockStart_ = blockStart;
    failedPorts_ = 0;
    // Retry before any fresh strike of the same key. An unavailable writer may take more than one block.
    for (auto ports = deferredPorts_; ports != 0; ports &= ports - 1)
    {
        const int port = std::countr_zero(ports);
        for (int ch = 0; ch < kChannels; ++ch)
        {
            auto& words = deferredOffs_[idx(port, ch)];
            for (std::size_t w = 0; w < words.size(); ++w)
                while (words[w] != 0)
                {
                    if (numEvents_ == kMaxBlockEvents)
                        return;
                    const int note = static_cast<int>(w) * 32 + std::countr_zero(words[w]);
                    message(port, u8(0x80 | ch), u8(note), 0, 3, blockStart_);
                    words[w] &= words[w] - 1;
                }
        }
        deferredPorts_ &= ~(1u << port);
    }
}

void OutScheduler::push(const MidiOutEvent& e) noexcept
{
    if (numEvents_ == kMaxBlockEvents)
    {
        deferNoteOff(e);
        ++dropped_;
        return;
    }
    eventOwners_[static_cast<std::size_t>(numEvents_)] = -1;
    events_[static_cast<std::size_t>(numEvents_++)] = e;
}

void OutScheduler::message(int port, std::uint8_t b0, std::uint8_t b1, std::uint8_t b2, int size, std::int64_t frame,
                           std::int16_t frac) noexcept
{
    if (port < 0 || port >= kMaxPorts || size < 1 || size > 3)
        return;
    MidiOutEvent e;
    e.port = u8(port);
    e.size = u8(size);
    e.bytes = {b0, b1, b2};
    e.frame = frame < blockStart_ ? blockStart_ : frame;
    e.frac = frame < blockStart_ ? std::int16_t {0} : frac;
    push(e);
}

void OutScheduler::setSounding(int port, int ch, int note, bool on) noexcept
{
    auto& w = sounding_[idx(port, ch)][static_cast<std::size_t>((note >> 5) & 3)];
    const auto bit = 1u << (note & 31);
    w = on ? (w | bit) : (w & ~bit);
}

void OutScheduler::removePendingOff(int port, int ch, int note) noexcept
{
    for (int i = 0; i < numOffs_; ++i)
    {
        const auto& o = offs_[static_cast<std::size_t>(i)];
        if (o.port == port && o.ch == ch && o.note == note)
        {
            offs_[static_cast<std::size_t>(i)] = offs_[static_cast<std::size_t>(--numOffs_)];
            return;
        }
    }
}

void OutScheduler::note(int port, int ch, int note, int vel, std::int64_t t, std::int64_t length, int owner) noexcept
{
    if (port < 0 || port >= kMaxPorts || note < 0 || note > 127)
        return;
    ch &= kChannels - 1;
    vel = vel < 1 ? 1 : (vel > 127 ? 127 : vel);
    if (sounding(port, ch, note))
    {
        removePendingOff(port, ch, note);
        message(port, u8(0x80 | ch), u8(note), 0, 3, t);
    }
    const int on = numEvents_;
    message(port, u8(0x90 | ch), u8(note), u8(vel), 3, t);
    if (numEvents_ == on)
    {
        setSounding(port, ch, note, false);
        return;
    }
    if (owner >= 0 && owner < base::kTracks)
        eventOwners_[static_cast<std::size_t>(on)] = static_cast<std::int8_t>(owner);
    setSounding(port, ch, note, true);
    if (numOffs_ == kMaxPendingOffs)
    {
        // No room for the off: end the note at once rather than leave it hanging.
        message(port, u8(0x80 | ch), u8(note), 0, 3, t);
        setSounding(port, ch, note, false);
        ++dropped_;
        return;
    }
    offs_[static_cast<std::size_t>(numOffs_++)] = {t + (length < 1 ? 1 : length), u8(port), u8(ch), u8(note),
                                                   static_cast<std::int8_t>(owner)};
}

// Retrigger replaces the pending off, including its strip tag. Lifting cannot cut a newer regular note.
void OutScheduler::stripNote(int port, int ch, int key, int vel, std::int64_t frame, std::int64_t length,
                             int owner) noexcept
{
    if (port < 0 || port >= kMaxPorts || ch < 0 || ch >= kChannels || key < 0 || key > 127 || sounding(port, ch, key))
        return;
    if (numOffs_ == kMaxPendingOffs || numEvents_ >= kMaxBlockEvents - 1)
    {
        ++dropped_;
        return;
    }
    note(port, ch, key, vel, frame, length, owner);
    offs_[static_cast<std::size_t>(numOffs_ - 1)].strip = true;
}
void OutScheduler::endStrip(std::int64_t frame) noexcept
{
    for (int i = numOffs_ - 1; i >= 0; --i)
    {
        const auto o = offs_[static_cast<std::size_t>(i)];
        if (! o.strip)
            continue;
        if (numEvents_ == kMaxBlockEvents)
            continue;
        noteOff(o.port, o.ch, o.note, std::min(frame, o.at));
    }
}

void OutScheduler::noteOff(int port, int ch, int note, std::int64_t t) noexcept
{
    ch &= kChannels - 1;
    if (port < 0 || port >= kMaxPorts || note < 0 || note > 127 || ! sounding(port, ch, note))
        return;
    removePendingOff(port, ch, note);
    message(port, u8(0x80 | ch), u8(note), 0, 3, t);
    setSounding(port, ch, note, false);
}

void OutScheduler::cc(int port, int ch, int cc, int value, std::int64_t t) noexcept
{
    message(port, u8(0xB0 | (ch & (kChannels - 1))), u8(cc & 127), u8(value < 0 ? 0 : (value > 127 ? 127 : value)), 3, t);
}

bool OutScheduler::controllerGroup(int port, int ch, std::span<const Controller> controls, std::int64_t frame) noexcept
{
    if (port < 0 || port >= kMaxPorts || controls.empty())
        return false;
    if (controls.size() > 4 || controls.size() > static_cast<std::size_t>(kMaxBlockEvents - numEvents_))
    {
        dropped_ += controls.size();
        return false;
    }
    const auto first = static_cast<std::size_t>(numEvents_);
    for (const auto& control : controls)
        cc(port, ch, control[0], control[1], frame);
    events_[first].groupSize = static_cast<std::uint8_t>(controls.size());
    return true;
}

namespace
{
int programKey(int msb, int lsb, int program) noexcept { return 1 + ((msb << 14) | (lsb << 7) | program); }
} // namespace

bool OutScheduler::matchesAs1Program(int port, int ch, int msb, int lsb, int program) const noexcept
{
    return as1Programs_[idx(port, ch)] == programKey(msb, lsb, program);
}

void OutScheduler::forgetPrograms(int port, std::uint32_t channels) noexcept
{
    for (auto left = channels & UINT16_MAX; left != 0; left &= left - 1)
        as1Programs_[idx(port, std::countr_zero(left))] = 0;
}

void OutScheduler::retryProgram(int port, int ch, int track) noexcept
{
    auto& failed = failedPrograms_[static_cast<std::size_t>(port)][static_cast<std::size_t>(ch)];
    if (u8(track + 1) > failed)
        failed = u8(track + 1);
    retryPrograms_ = true;
}

OutScheduler::ProgramRetries OutScheduler::takeProgramRetries() noexcept
{
    const auto failed = failedPrograms_;
    failedPrograms_ = {};
    retryPrograms_ = false;
    return failed;
}

void OutScheduler::bankProgram(int port, int ch, std::span<const std::array<std::uint8_t, 2>> preamble,
                               std::uint8_t msb, std::uint8_t lsb, std::uint8_t program, std::int64_t frame,
                               int track) noexcept
{
    if (port < 0 || port >= kMaxPorts || ch < 0 || ch >= kChannels || preamble.size() > 4)
        return;
    const auto count = preamble.size() + 3;
    if (count > static_cast<std::size_t>(kMaxBlockEvents - numEvents_))
    {
        dropped_ += count;
        retryProgram(port, ch, track);
        return;
    }
    const auto first = static_cast<std::size_t>(numEvents_);
    for (const auto& control : preamble)
        cc(port, ch, control[0], control[1], frame);
    cc(port, ch, 0, msb, frame);
    cc(port, ch, 32, lsb, frame); // lint-ok: bank select LSB
    message(port, u8(0xc0 | ch), program, 0, 2, frame);
    events_[first].groupSize = static_cast<std::uint8_t>(count);
    eventOwners_[first] = static_cast<std::int8_t>(track);
}

void OutScheduler::allNotesOff(int port) noexcept
{
    if (port < 0 || port >= kMaxPorts)
        return;
    for (int i = 0; i < numOffs_;)
        if (offs_[static_cast<std::size_t>(i)].port == port)
            offs_[static_cast<std::size_t>(i)] = offs_[static_cast<std::size_t>(--numOffs_)];
        else
            ++i;
    for (int ch = 0; ch < kChannels; ++ch)
    {
        auto& words = sounding_[idx(port, ch)];
        for (int w = 0; w < 4; ++w)
            for (std::uint32_t m = words[static_cast<std::size_t>(w)], b = 0; m != 0; ++b, m >>= 1)
                if (m & 1u)
                    message(port, u8(0x80 | ch), u8(w * 32 + static_cast<int>(b)), 0, 3, blockStart_);
        words = {};
    }
}

void OutScheduler::allNotesOff() noexcept
{
    for (int p = 0; p < kMaxPorts; ++p)
        allNotesOff(p);
}

void OutScheduler::trackNotesOff(int track) noexcept
{
    for (int i = 0; i < numOffs_;)
    {
        const PendingOff o = offs_[static_cast<std::size_t>(i)];
        if (o.owner == track)
        {
            offs_[static_cast<std::size_t>(i)] = offs_[static_cast<std::size_t>(--numOffs_)];
            message(o.port, u8(0x80 | o.ch), o.note, 0, 3, blockStart_);
            setSounding(o.port, o.ch, o.note, false);
        }
        else
            ++i;
    }
}

int OutScheduler::soundingCount() const noexcept
{
    int n = 0;
    for (const auto& words : sounding_)
        for (auto w : words)
            n += std::popcount(w);
    return n;
}

void OutScheduler::endBlock() noexcept
{
    const std::int64_t end = blockStart_ + kBlockFrames;
    for (int i = 0; i < numOffs_;)
    {
        const PendingOff o = offs_[static_cast<std::size_t>(i)];
        if (o.at < end)
        {
            offs_[static_cast<std::size_t>(i)] = offs_[static_cast<std::size_t>(--numOffs_)];
            message(o.port, u8(0x80 | o.ch), o.note, 0, 3, o.at);
            setSounding(o.port, o.ch, o.note, false);
        }
        else
            ++i;
    }
    // Stable insertion sort by (frame, frac, order): a block holds few messages, already ordered input costs n
    // compares. Transport and clock go before channel messages at the same time (§9.2; orderOf in MidiWire).
    const auto later = [](const MidiOutEvent& a, const MidiOutEvent& b) noexcept
    {
        if (a.frame != b.frame)
            return a.frame > b.frame;
        if (a.frac != b.frac)
            return a.frac > b.frac;
        return a.order() > b.order();
    };
    for (int i = 1; i < numEvents_; ++i)
    {
        const auto e = events_[static_cast<std::size_t>(i)];
        const auto owner = eventOwners_[static_cast<std::size_t>(i)];
        int j = i;
        while (j > 0 && later(events_[static_cast<std::size_t>(j - 1)], e))
        {
            events_[static_cast<std::size_t>(j)] = events_[static_cast<std::size_t>(j - 1)];
            eventOwners_[static_cast<std::size_t>(j)] = eventOwners_[static_cast<std::size_t>(j - 1)];
            --j;
        }
        events_[static_cast<std::size_t>(j)] = e;
        eventOwners_[static_cast<std::size_t>(j)] = owner;
    }
    const auto activePorts = hub_ != nullptr ? hub_->outputMask() : 0u;
    std::uint32_t touched = 0;
    // A group was appended contiguously with the same sort keys, so stable sorting keeps it together.
    for (int i = 0; i < numEvents_;)
    {
        const auto* first = events_.data() + i;
        const auto count = first->groupSize;
        // A bank/program group ends in a PC. Commit its destination state only after the whole group fits.
        const auto& last = first[count - 1];
        const bool programGroup = count >= 3 && (last.bytes[0] & 0xf0) == 0xc0;
        // A writer can free space mid-block. A fresh strike must wait for both the selected
        // program and the previous release, even if the strike itself would fit.
        const bool strike = count == 1 && (first->bytes[0] & 0xf0) == 0x90 && first->bytes[2] != 0;
        const auto ch = channelOf(first->bytes[0]);
        const auto key = first->bytes[1];
        const bool waitsForProgram = strike && failedPrograms_[first->port][static_cast<std::size_t>(ch)] != 0;
        const bool waitsForRelease = strike && (deferredPorts_ & (1u << first->port)) && key < 128 &&
                                     (deferredOffs_[idx(first->port, ch)][key >> 5] & (1u << (key & 31)));
        touched |= 1u << first->port;
        if (! waitsForProgram && ! waitsForRelease && hub_ != nullptr &&
            (count == 1 ? hub_->pushOut(*first) : hub_->pushOutGroup({first, count})))
        {
            sent_ += count;
            if (programGroup)
            {
                as1Programs_[idx(first->port, channelOf(last.bytes[0]))] =
                    count > 3 && (activePorts & (1u << first->port)) ?
                    programKey(first[count - 3].bytes[2], first[count - 2].bytes[2], last.bytes[1]) : 0;
                auto& failed = failedPrograms_[first->port][static_cast<std::size_t>(channelOf(last.bytes[0]))];
                if (failed <= u8(eventOwners_[static_cast<std::size_t>(i)] + 1))
                    failed = 0;
            }
            if (activePorts & (1u << first->port))
                for (int n = 0; n < count; ++n)
                    meterMessage(first[n], eventOwners_[static_cast<std::size_t>(i + n)]);
        }
        else
        {
            deferNoteOff(*first);
            if (programGroup)
                retryProgram(first->port, channelOf(last.bytes[0]), eventOwners_[static_cast<std::size_t>(i)]);
            failedPorts_ |= 1u << first->port;
            dropped_ += count;
        }
        i += count;
    }
    numEvents_ = 0;
    if (hub_ != nullptr)
        for (std::uint32_t m = touched, p = 0; m != 0; ++p, m >>= 1)
            if (m & 1u)
                hub_->signalOut(static_cast<int>(p));
}

void OutScheduler::meterMessage(const MidiOutEvent& e, int owner) noexcept
{
    const int kind = e.bytes[0] & 0xf0;
    if (e.size != 3 || e.bytes[1] >= 128)
        return;
    constexpr int allSoundOff = 120, allNotesOff = 123;
    if (kind == 0xb0 && (e.bytes[1] == allSoundOff || e.bytes[1] >= allNotesOff))
    {
        // Omni, mono and poly mode changes also release the notes of the addressed channel.
        forgetChannelActivity(e.port, channelOf(e.bytes[0]));
        return;
    }
    if (kind != 0x80 && kind != 0x90)
        return;
    const auto pitch = e.bytes[1];
    auto& previous = meterOwners_[idx(e.port, channelOf(e.bytes[0]))][pitch];
    if (previous != 0 && --meterRefs_[previous - 1u][pitch] == 0)
        --activity_[previous - 1u].notes;
    previous = 0;
    if (kind == 0x90 && e.bytes[2] != 0 && owner >= 0)
    {
        const auto track = static_cast<std::size_t>(owner);
        previous = static_cast<std::uint8_t>(owner + 1);
        if (meterRefs_[track][pitch]++ == 0)
            ++activity_[track].notes;
        ++activity_[track].attacks;
        activity_[track].velocity = e.bytes[2];
    }
}

void OutScheduler::forgetChannelActivity(int port, int channel) noexcept
{
    auto& owners = meterOwners_[idx(port, channel)];
    for (std::size_t pitch = 0; pitch < owners.size(); ++pitch)
    {
        const auto old = owners[pitch];
        if (old != 0 && --meterRefs_[old - 1u][pitch] == 0)
            --activity_[old - 1u].notes;
    }
    owners = {};
}

void OutScheduler::forgetPortActivity(int port) noexcept
{
    for (int ch = 0; ch < kChannels; ++ch)
        forgetChannelActivity(port, ch);
}

void OutScheduler::exchangeOwners(int a, int b) noexcept
{
    std::swap(activity_[static_cast<std::size_t>(a)], activity_[static_cast<std::size_t>(b)]);
    std::swap(meterRefs_[static_cast<std::size_t>(a)], meterRefs_[static_cast<std::size_t>(b)]);
    for (auto& channel : meterOwners_)
        for (auto& owner : channel)
            if (owner == a + 1 || owner == b + 1)
                owner = static_cast<std::uint8_t>(owner == a + 1 ? b + 1 : a + 1);
    for (int i = 0; i < numOffs_; ++i)
    {
        auto& o = offs_[static_cast<std::size_t>(i)];
        if (o.owner >= 0)
            o.owner = static_cast<std::int8_t>(exchangedTrack(o.owner, a, b));
    }
}

} // namespace engine::midi_rt
