// Every note event that reaches a track, whatever produced it (plan §5.3): pads, the sequencer, MIDI in, retrigger
// and the strip's REPEAT. One router (NoteRouter) applies choke, mute, scale and pad-mode rules to all of them; the
// track's sinks (SampleInstrument, MIDI out, AS-1, plugin) consume the result in frame order.
//
// Paired notes: every On carries a noteId and the producer sends the matching Off with the same id (a pad's lift, a
// MIDI note off of the same port / channel / key, the sequencer's gate end). A sink releases only the note whose id
// the Off names, so a late Off never cuts a newer note of the same track.
//
// Kinds (the sequencer's step codes, SEQ-011, and the router's own):
//   On         full trigger: envelope restart and (sample tracks) voice start with the step's locks
//   Half       envelope restart only while the voice sounds (the sample is not restarted)
//   LockOnly   the locks only (playback locks of the sounding note, the release lock of the envelope)
//   Off        gate off of note `noteId` (GATE tracks release; ONE SHOT tracks ignore it)
//   Choke      stop the sounding note with the voice's 2 ms fade (choke group, panic, mode change)
//   AllOff     every note of the track off (transport stop, MIDI all-notes-off)
//   Bend / Pressure / Cc / Expr   per-note or per-channel expression in `value`, for the MIDI / plugin sinks
//   PolyPressure / Program        MIDI in on a PLUGIN track's channel: a key's pressure (`key`, `velocity`) and a
//                                 program change (`key` = the program), for the plugin sink
#pragma once

#include <cstdint>

namespace engine::notes
{
enum class NoteKind : std::uint8_t
{
    On, Half, LockOnly, Off, Choke, AllOff, Bend, Pressure, Cc, Expr, PolyPressure, Program
};
enum class NoteSource : std::uint8_t { Pad, Midi, Sequencer, Retrigger, Repeat };

// A step's locks: a view owned by the sender for the whole block (the sequencer's pattern image, the slice-pad bank).
// The slots past 63 (the GRAIN knobs) are in the second word, so the senders and readers of slots 0–63 use `mask`
// as before.
struct LockSet
{
    static constexpr int kWordSlots = 64;
    std::uint64_t mask = 0;               // bit s = model::LockSlot s locked (slots 0–63)
    const float* values = nullptr;        // indexed by slot, parameter units (frames, semitones, 0–127, enum index)
    const std::uint8_t* change = nullptr; // per slot: 0 Revert, 1 Hold, 2 Glide (SEQ-021); null = all Revert
    std::uint64_t maskHi = 0;             // bit s − 64 = slot s locked (slots 64–127)

    bool any() const noexcept { return (mask | maskHi) != 0; }
    bool has(int slot) const noexcept
    {
        return slot < kWordSlots ? ((mask >> slot) & 1u) != 0 : ((maskHi >> (slot - kWordSlots)) & 1u) != 0;
    }
    void set(int slot) noexcept
    {
        if (slot < kWordSlots)
            mask |= std::uint64_t {1} << slot;
        else
            maskHi |= std::uint64_t {1} << (slot - kWordSlots);
    }
    bool get(int slot, float& v) const noexcept
    {
        if (! has(slot))
            return false;
        v = values[slot];
        return true;
    }
};

inline constexpr std::int32_t kNoNote = 0; // noteId of events that name no note (Choke, AllOff, LockOnly)

struct NoteEvent
{
    std::uint8_t track = 0;    // 0–15
    std::uint8_t velocity = 0; // 1–127 (Off / Choke: 0)
    std::int8_t semitones = 0; // pad scale / MIDI note offset, added in cents by the voice (PLY-022)
    NoteKind kind = NoteKind::On;
    NoteSource source = NoteSource::Pad;
    std::uint8_t frame = 0;    // 0–63 within the block
    bool ducks = false;        // Ducker feed (SEQ-027), set by the router
    bool gate = false;         // the note lasts until its Off (GATE / TOGGLE pad and MIDI notes), set by the router
    std::uint8_t key = 60;     // the MIDI key (MIDI in / out), 60 for pads and steps
    std::uint8_t channel = 0, port = 0;
    std::int32_t noteId = kNoNote;
    std::int32_t recordFrames = 0;   // live pads: where a recording places the hit, frames from the block's start
    float value = 0.0f;              // Bend / Pressure / Cc / Expr
    const LockSet* locks = nullptr;  // null = no locks (pads)
    std::int8_t pad = -1;            // physical pad for live notes and their pressure
    std::int8_t drumNote = -1;       // absolute MIDI note for a DRUM MAP pad
    bool padReleased = false;       // pressure reset on a TOGGLE lift, with the note still latched
    bool stripKey = false;          // chord input only, still observed by live recording
    bool dry = false;               // a step of a pattern whose MIDI FX are OFF for its track: the chain passes it by
    std::uint8_t ratchet = 0;       // step count 1–16, including GENERATE bursts, or 0 for the track default
};

// A consumer of one track's routed notes (plan §5.3): SampleInstrument, the MIDI-out and AS-1 sinks, a plugin.
// Called on the audio thread in frame order, after the router's rules; never allocates.
class NoteSink
{
public:
    virtual ~NoteSink() = default;
    virtual void push(const NoteEvent&) noexcept = 0;
    virtual void allNotesOff(int frame) noexcept = 0; // every note of the track off (gate release)
};
} // namespace engine::notes
