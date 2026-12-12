// The GENERATE screen's live model (view "generate"): the selected track's Euclidean cell, all four Zularic parts,
// the clocked Wogglebug chaos trace, and the interaction with the underlying step sequencer. Populated by app::track
// using engine::seq::woggleAt / decide so the visuals match the audio thread step-for-step. Plain data only (UID-201).
#pragma once

#include "base/Limits.h"
#include "base/StepMask.h"

#include <array>
#include <string_view>
#include <cstdint>

namespace gui::screens
{
// "generate.controls" is also available during input dispatch, between draws. Reading it never
// evaluates the rhythm, scans step locks or advances the Woggle scope.
struct GenerateControls
{
    std::uint64_t projectGeneration = 0;

    // Settings
    bool enabled = false;
    bool frozen = false; // this pattern plays the take printed by MIDI FX
    int hits = 4;
    int length = 16;          // 0 = LOOP
    int effectiveLength = 16; // resolved 1..128
    int rotate = 0;
    int part = 0;    // 0 BODY, 1 ECHO, 2 GHOST, 3 HALF
    int woggle = 0; // 0..100
    int rate = 3;    // 0..5 (1/16, 1/8, 1/4, 1 BAR, 2 BARS, 4 BARS)
    int smooth = 35; // 0..100
    int disturb = 30;
    int burst = 0;
    int route = 0; // 0 PLAY, 1 GATE, 2 ADD
    int seed = 0;  // 0 = LINK, 1..16
    int cell = 0;  // 0 EUCLID, then the rhythms, then RANDOM (seq.gen.cell)
    std::string_view cellName = "EUCLID"; // static text

    bool hasZularic() const noexcept { return cell != 0 || part != 0; }
    bool hasWoggle() const noexcept { return woggle != 0 || burst != 0; }
    bool fixedRhythm() const noexcept { return cell != 0 && cellName != "RANDOM"; }

    int liveHits = 4; // the fixed hit count for presets, modulated in the full preview
    int patternLength = base::kStepsPerBar;
    int loopStart = 0;
    int loopLength = base::kStepsPerBar;
    bool editable(int step) const noexcept
    {
        return step >= loopStart && step < loopStart + loopLength && step < patternLength;
    }
};

struct GenerateView : GenerateControls
{
    static constexpr int kMaxWheelSteps = 32;
    static constexpr int kTraceSamples = 64;

    // Live Wogglebug state at current transport clock
    int liveRotate = 0;
    int hitDelta = 0;
    int rotDelta = 0;
    int liveVelocity = 100;
    int liveStepped = 0; // -1000..1000
    int liveWoggled = 0; // -1000..1000
    int liveBurst = 0;   // 0 or 2..8

    // Clocked Wogglebug scope across `traceWindowSteps` 16th-note steps
    int traceWindowSteps = 32;
    float tracePlayX = -1.0f; // 0..1 while playing, < 0 stopped
    std::array<std::int16_t, kTraceSamples> traceStepped {};
    std::array<std::int16_t, kTraceSamples> traceWoggled {};
    std::array<std::uint8_t, kTraceSamples> traceBurst {};
    std::array<std::uint8_t, kTraceSamples> traceTick {};

    // Euclidean ring & Zularic 4-part family (up to 32 steps)
    int wheelSteps = 16;      // 1..32
    int wheelPlayIndex = -1;  // 0..wheelSteps-1 while playing, -1 stopped
    std::array<std::uint32_t, 4> partMasks {}; // bit i = live hit for BODY/ECHO/GHOST/HALF
    std::uint32_t basePartMask = 0;            // un-woggled hit mask for the active part
    std::uint32_t wheelStored = 0;             // bit i = stored trigger on wheel step i
    std::uint32_t wheelOut = 0;                // bit i = routed output plays on wheel step i
    std::uint32_t wheelGated = 0;              // bit i = stored trigger silenced by GATE
    std::array<std::uint8_t, kMaxWheelSteps> wheelVel {};
    std::array<std::uint8_t, kMaxWheelSteps> wheelBurst {};

    // Pattern-wide step-sequencer interaction (for the bottom 16-step bar strip)
    int playStep = 0; // 1..128 while playing, 0 stopped
    base::StepMask stored {};
    base::StepMask added {}; // WRITE STEPS adds a note or promotes a PARAM step
    base::StepMask param {}; // stored lock-only triggers
    base::StepMask output {};
    base::StepMask gated {};
    std::array<std::uint8_t, base::kStepsPerPattern> stepVel {};
    std::array<std::uint8_t, base::kStepsPerPattern> stepBurst {};
};
} // namespace gui::screens
