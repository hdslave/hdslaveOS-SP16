// Frame-stamped MIDI output of one engine block (plan §9.2, §9.5; ported from v1 PR #13 engine/midi/MidiOutScheduler).
// Audio thread only, no allocation. Every message carries the engine frame it belongs to (+ a 1/65536 fraction for
// clock ticks); endBlock() hands the block's messages, in time order (equal times: system before channel), to the
// hub's per-port queues. The port's writer thread (midi/Writer) turns frames into deadlines (TimeAnchor) and keeps
// notes, CCs, clock and merged input in one ordered queue.
//
// Notes: note() sends Note On now and keeps the Note Off for frame + length (a per-port pending-off list). A
// 128-bit sounding table per (port, channel) is the hanging-note guard: allNotesOff(port) / allNotesOff() send a Note
// Off for every sounding note (stop, port change) and drop their pending offs; trackNotesOff(t) ends the notes a
// track started (its type left MIDI / AS-1, ALL NOTE OFF). A note still sounding when the same note starts again is
// ended first (Note Off, then Note On, same frame).
#pragma once

#include "base/Limits.h"
#include "base/MidiActivity.h"
#include "engine/Block.h"
#include "engine/midi_rt/MidiWire.h"

#include <array>
#include <cstdint>
#include <span>

namespace engine::midi_rt
{
inline constexpr int kChannels = base::kMidiChannels;
constexpr int channelOf(std::uint8_t status) noexcept { return status & (kChannels - 1); }

class OutScheduler
{
public:
    static constexpr int kMaxBlockEvents = 2048; // two ports carrying 16 tracks of extended MIDI controls and notes
    static constexpr int kMaxPendingOffs = 1024;

    void attach(MidiHub* hub) noexcept { hub_ = hub; }
    void reset() noexcept; // forget everything (prepare)

    // The block whose messages are collected: [blockStart, blockStart + 64).
    void beginBlock(std::int64_t blockStart) noexcept;
    // owner = the track that plays the note (its notes end with trackNotesOff), −1 = none.
    void note(int port, int ch, int note, int vel, std::int64_t frame, std::int64_t lengthFrames, int owner = -1) noexcept;
    void stripNote(int port, int ch, int key, int vel, std::int64_t frame, std::int64_t length, int owner) noexcept;
    void endStrip(std::int64_t frame) noexcept;
    void noteOff(int port, int ch, int note, std::int64_t frame) noexcept;
    void cc(int port, int ch, int cc, int value, std::int64_t frame) noexcept;
    using Controller = std::array<int, 2>; // controller number, then value
    bool controllerGroup(int port, int ch, std::span<const Controller>, std::int64_t frame) noexcept;
    void bankProgram(int port, int ch, std::span<const std::array<std::uint8_t, 2>> preamble,
                     std::uint8_t msb, std::uint8_t lsb, std::uint8_t program, std::int64_t frame, int track) noexcept;
    bool matchesAs1Program(int port, int ch, int msb, int lsb, int program) const noexcept;
    void forgetPrograms(int port, std::uint32_t channels = UINT16_MAX) noexcept;
    bool hasProgramRetries() const noexcept { return retryPrograms_; }
    // Track + 1 for each [port][channel], zero = no retry. A held AS-1 may share the channel with a MIDI track.
    using ProgramRetries = std::array<std::array<std::uint8_t, kChannels>, kMaxPorts>;
    ProgramRetries takeProgramRetries() noexcept;
    // `frac` = exact time − frame in 1/65536 frame (clock ticks keep their exact time).
    void message(int port, std::uint8_t b0, std::uint8_t b1, std::uint8_t b2, int size, std::int64_t frame,
                 std::int16_t frac = 0) noexcept;
    void allNotesOff(int port) noexcept; // every sounding note of the port, at the block start
    void allNotesOff() noexcept;         // every port
    void trackNotesOff(int track) noexcept;
    // Track exchange (current scene): the notes tracks a and b own are the other lane's now (their Offs still go
    // on the port and channel they were sent on).
    void exchangeOwners(int a, int b) noexcept;
    // The pending Note Offs due in this block, then the block's messages sorted by time → the hub.
    void endBlock() noexcept;

    bool sounding(int port, int ch, int note) const noexcept
    {
        return (sounding_[idx(port, ch)][static_cast<std::size_t>((note >> 5) & 3)] >> (note & 31) & 1u) != 0;
    }
    const auto& activity() const noexcept { return activity_; }
    void forgetPortActivity(int port) noexcept;
    int soundingCount() const noexcept;
    std::uint64_t dropped() const noexcept { return dropped_; } // block full / hub full
    std::uint32_t failedPorts() const noexcept { return failedPorts_; }
    std::uint64_t sent() const noexcept { return sent_; }
    int pendingCount() const noexcept { return numEvents_; } // the block's messages before endBlock() (tests)
    const MidiOutEvent* pendingBegin() const noexcept { return events_.data(); }

private:
    static std::size_t idx(int port, int ch) noexcept
    {
        return static_cast<std::size_t>((port & (kMaxPorts - 1)) * kChannels + (ch & (kChannels - 1)));
    }
    void push(const MidiOutEvent& e) noexcept;
    void deferNoteOff(const MidiOutEvent& e) noexcept;
    void setSounding(int port, int ch, int note, bool on) noexcept;
    void removePendingOff(int port, int ch, int note) noexcept;

    void forgetChannelActivity(int port, int channel) noexcept;
    void meterMessage(const MidiOutEvent& event, int owner) noexcept;
    std::array<base::MidiActivity, base::kTracks> activity_ {};
    // An output can mirror the same pitch to multiple ports. Count it once per track.
    std::array<std::array<std::uint8_t, 128>, kMaxPorts * kChannels> meterOwners_ {}; // track + 1
    std::array<std::array<std::uint8_t, 128>, base::kTracks> meterRefs_ {};
    std::array<std::int8_t, kMaxBlockEvents> eventOwners_ {};
    struct PendingOff
    {
        std::int64_t at;
        std::uint8_t port, ch, note;
        std::int8_t owner;
        bool strip = false;
    };
    MidiHub* hub_ = nullptr;
    std::int64_t blockStart_ = 0;
    std::array<MidiOutEvent, kMaxBlockEvents> events_;
    std::array<PendingOff, kMaxPendingOffs> offs_;
    int numEvents_ = 0, numOffs_ = 0;
    std::array<std::array<std::uint32_t, 4>, kMaxPorts * kChannels> sounding_ {};
    decltype(sounding_) deferredOffs_ {};
    std::uint32_t deferredPorts_ = 0;
    void retryProgram(int port, int ch, int track) noexcept;
    std::array<int, kMaxPorts * kChannels> as1Programs_ {}; // one plus the last queued AS-1 bank/program, zero = unknown
    ProgramRetries failedPrograms_ {};
    bool retryPrograms_ = false;
    std::uint32_t failedPorts_ = 0;
    std::uint64_t dropped_ = 0, sent_ = 0;
};
} // namespace engine::midi_rt
