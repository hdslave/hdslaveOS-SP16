// Patterns, step cells and step locks (plan §4.1). A pattern always holds 16 tracks × 128 cells; `length` only limits
// playback. Locks are sparse, one record per locked (step, track, slot), kept sorted.
#pragma once

#include "base/Limits.h"
#include "model/Enums.h"
#include "model/FollowRule.h"
#include "model/PatternMidiProgram.h"
#include "model/Unknown.h"

#include <array>
#include <cstdint>
#include <tuple>
#include <vector>

namespace model
{
struct StepCell // 4 bytes: 16 × 128 cells × 16 patterns × 16 scenes = 2 MiB a project
{
    Trig trig = Trig::Off;
    std::uint8_t velocity = 127; // 1–127
    std::int8_t offset = 0;      // micro timing, 1/48 step units (−47…+47, model::musictime::kMaxOffset)
    std::uint8_t retrig = 0;     // per-step retrigger count (0 = off)
    bool empty() const noexcept { return trig == Trig::Off; }
    friend bool operator== (const StepCell&, const StepCell&) = default;
};
static_assert(sizeof(StepCell) == 4);

struct StepLock
{
    std::uint8_t step = 0, track = 0;
    LockSlot slot = LockSlot::Volume;
    double value = 0.0; // the locked parameter's value, in its ParamSpec unit (frames stay exact)
    LockChange change = LockChange::Revert;
    friend bool operator== (const StepLock&, const StepLock&) = default;
    // The order locks are kept in: by step, track, slot.
    static bool before(const StepLock& a, const StepLock& b) noexcept
    {
        return std::tuple(a.step, a.track, a.slot) < std::tuple(b.step, b.track, b.slot);
    }
};

using TrackSteps = std::array<StepCell, base::kStepsPerPattern>;

// POLYMETER (ported from tristantinus's SP-16 APP, its own design; model/TrackLoop.h): each track may loop a range of
// the pattern's steps at a rate of its own. The pattern still ends on its own LENGTH; such a track wraps on its own
// loop. The defaults (every loop the whole pattern at 1/16) play exactly as a pattern without them.
inline constexpr std::array<TrackRate, base::kTracks> kSixteenthRates = [] {
    std::array<TrackRate, base::kTracks> r {};
    r.fill(TrackRate::Sixteenth);
    return r;
}();
struct TrackLoops
{
    std::array<std::uint8_t, base::kTracks> length {}; // steps in the track's loop, 1–128; 0 = the pattern's LENGTH
    std::array<std::uint8_t, base::kTracks> start {};  // the loop's first step, 0-based
    std::array<TrackRate, base::kTracks> rate = kSixteenthRates;
    PhaseReset reset = PhaseReset::Free; // when the tracks with their own loop start it again
    // FREEZE can pack several passes into one pattern. On other tracks, conditions still count the
    // original passes, in steps of the master grid. Zero follows the current pattern length.
    std::array<std::uint8_t, base::kTracks> conditionLength {};
    friend bool operator== (const TrackLoops&, const TrackLoops&) = default;
};

struct Pattern
{
    int length = 16; // 4–128; files may hold 1–128
    std::array<bool, base::kTracks> trackMutes {}, trackSolos {};
    std::array<TrackSteps, base::kTracks> cells {}; // cells[track][step] (track-major, as the stock StepData)
    std::vector<StepLock> locks {};                 // sorted by (step, track, slot), no duplicates
    // XFADER (freesp16): the tracks in the crossfader's group B (the others are in A); a pattern never set: 9–16 in B.
    std::array<bool, base::kTracks> xfadeB {false, false, false, false, false, false, false, false,
                                            true,  true,  true,  true,  true,  true,  true,  true};
    TrackLoops loops {}; // POLYMETER: each track's own loop and rate
    FollowRule follow {};                                  // FOLLOW ACTIONS: after COUNT plays of the pattern
    std::array<FollowRule, base::kTracks> trackFollow {}; // … and per track: it plays another pattern's steps
    // MIDI FX OFF (FREEZE TO PATTERN): this pattern's steps of these tracks pass their MIDI FX by (pads still use them).
    std::array<bool, base::kTracks> midiFxOff {};
    std::array<PatternMidiProgram, base::kTracks> midiPrograms {};
    // A take made with GENERATE on already contains its rhythm. Manual PATTERN OFF alone keeps GENERATE live.
    std::array<bool, base::kTracks> printedGenerator {};
    bool generatorFrozen(std::size_t t) const noexcept { return midiFxOff[t] && printedGenerator[t]; }
    Unknown unknown {};
    friend bool operator== (const Pattern&, const Pattern&) = default;

    bool hasSequenceAfter(int steps) const noexcept;
    const StepLock* lock(int step, int track, LockSlot slot) const noexcept;
    void setLock(StepLock lock);
    bool clearLock(int step, int track, LockSlot slot);
};
} // namespace model
