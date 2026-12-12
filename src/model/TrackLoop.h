// POLYMETER (ported from tristantinus's SP-16 APP, its own design; reimplemented here on DriftOS's sequencer): the
// arithmetic of a track's own loop, shared by the engine's sequencer, the playhead views and the tests. Pure,
// header-only, RT-safe.
//
//   loop      steps [start, start + length) of the pattern (model::TrackLoops; length 0 = the pattern's LENGTH). A loop
//             that does not fit the pattern's LENGTH (a pattern shortened after the loop was set) plays the whole
//             pattern, so shortening a pattern never strands a track on steps it no longer has.
//   rate      the track's grid: one step every 1/32, 1/16 triplet, 1/16, 1/8 triplet, 1/8 or 1/4 note.
//   own       a track steps on its own grid when its loop is not the whole pattern or its rate is not 1/16; every
//             other track plays with the pattern exactly as before.
//   phase     an own-grid track starts its loop at its phase origin and wraps on its own: with RESET FREE the origin is
//             the start of the pattern's run (the pattern started or was switched to), with PATTERN every pass of the
//             pattern starts it again, and with N BARS every N × 4 quarters of the run do. Grid point k of a segment
//             (k from 0) sits at origin + k × step and plays loop step start + k mod length.
#pragma once

#include "base/Limits.h"
#include "model/Enums.h"

#include <cstdint>

namespace model::trackloop
{
inline constexpr int kRates = 6;
inline constexpr int kResets = 7;

// Quarter notes per grid step of a rate.
constexpr double quartersPerStep(TrackRate r) noexcept
{
    switch (r)
    {
    case TrackRate::ThirtySecond: return 0.125;
    case TrackRate::SixteenthTriplet: return 1.0 / 6.0;
    case TrackRate::Sixteenth: return 0.25;
    case TrackRate::EighthTriplet: return 1.0 / 3.0;
    case TrackRate::Eighth: return 0.5;
    case TrackRate::Quarter: return 1.0;
    }
    return 0.25;
}
constexpr bool triplet(TrackRate r) noexcept { return r == TrackRate::SixteenthTriplet || r == TrackRate::EighthTriplet; }
constexpr TrackRate rateOf(int index) noexcept
{
    return static_cast<TrackRate>(index < 0 ? 0 : index >= kRates ? kRates - 1 : index);
}
constexpr PhaseReset resetOf(int index) noexcept
{
    return static_cast<PhaseReset>(index < 0 ? 0 : index >= kResets ? kResets - 1 : index);
}

// The period after which an own-grid track starts its loop again, in quarters; 0 = never (FREE).
constexpr double resetQuarters(PhaseReset r, int patternLength) noexcept
{
    switch (r)
    {
    case PhaseReset::Free: return 0.0;
    case PhaseReset::Pattern: return (patternLength > 0 ? patternLength : 1) * 0.25;
    case PhaseReset::Bar1: return 4.0;
    case PhaseReset::Bars2: return 8.0;
    case PhaseReset::Bars4: return 16.0;
    case PhaseReset::Bars8: return 32.0;
    case PhaseReset::Bars16: return 64.0;
    }
    return 0.0;
}

struct Loop
{
    int start = 0, length = 16;
    friend constexpr bool operator== (const Loop&, const Loop&) = default;
};

// The loop a track plays in a pattern of `patternLength` steps (the stored start / length, length 0 = the pattern's).
constexpr Loop effectiveLoop(int patternLength, int start, int length) noexcept
{
    const int len = patternLength < 1 ? 1 : patternLength > base::kStepsPerPattern ? base::kStepsPerPattern : patternLength;
    const int l = length <= 0 ? len : length;
    if (start < 0 || l > len || start + l > len)
        return {0, len};
    return {start, l};
}

// Whether the track steps on its own grid (else it plays with the pattern, as before).
constexpr bool ownGrid(int patternLength, Loop loop, TrackRate rate) noexcept
{
    const Loop whole = effectiveLoop(patternLength, 0, 0);
    return rate != TrackRate::Sixteenth || loop != whole;
}

// A length edit or a column pasted into a different pattern can invalidate a saved subdivision.
// Count only complete passes. Resolve this when building the grid, outside the audio callback.
constexpr int conditionPasses(int patternLength, int conditionLength) noexcept
{
    return conditionLength > 0 && patternLength > 0 && patternLength % conditionLength == 0
               ? patternLength / conditionLength : 1;
}

// A track's grid in a segment that starts at `origin` (quarters): point k at origin + k × step plays loop step
// start + k mod length; `points` = the points a segment of `period` quarters holds (0 = unbounded: FREE).
struct Grid
{
    double step = 0.25;    // quarters per grid step
    int start = 0, length = 16;
    double period = 0.0;   // quarters per segment, 0 = one segment for the whole run
    long long points = 0;  // grid points per segment, 0 = unbounded
    int conditionPasses = 1; // source passes in a pattern expanded by FREEZE
    bool swings = true;    // straight rates swing their odd grid points; triplets play straight

    constexpr int stepOf(long long k) const noexcept
    {
        const long long m = k % length;
        return start + static_cast<int>(m < 0 ? m + length : m);
    }
};

constexpr long long pointsIn(double period, double step) noexcept
{
    if (period <= 0.0 || step <= 0.0)
        return 0;
    const double n = period / step;
    auto whole = static_cast<long long>(n);
    if (static_cast<double>(whole) < n - 1e-9)
        ++whole; // a partial last step still starts inside the segment
    return whole < 1 ? 1 : whole;
}

constexpr Grid gridOf(int patternLength, int start, int length, TrackRate rate, PhaseReset reset) noexcept
{
    const Loop l = effectiveLoop(patternLength, start, length);
    Grid g;
    g.step = quartersPerStep(rate);
    g.start = l.start;
    g.length = l.length;
    g.period = resetQuarters(reset, patternLength);
    g.points = pointsIn(g.period, g.step);
    g.swings = ! triplet(rate);
    return g;
}

// The loop step (0-based pattern step) an own-grid track plays at `ppq`, given its segment origin rule: `runOrigin` =
// where the pattern's run began, `passStart` = the current pass's start (RESET PATTERN). `fraction` = the position
// inside that grid step (0–1). For the playhead views.
constexpr int stepAt(const Grid& g, PhaseReset reset, double ppq, double runOrigin, double passStart,
                     double* fraction = nullptr) noexcept
{
    double origin = reset == PhaseReset::Pattern ? passStart : runOrigin;
    double u = ppq - origin;
    if (g.period > 0.0 && reset != PhaseReset::Pattern && u >= 0.0)
    {
        const auto seg = static_cast<long long>(u / g.period + 1e-9);
        u -= static_cast<double>(seg) * g.period;
        if (u < 0.0)
            u = 0.0;
    }
    if (u < 0.0)
        u = 0.0;
    const double x = u / g.step + 1e-6;
    auto k = static_cast<long long>(x);
    if (g.points > 0 && k >= g.points)
        k = g.points - 1;
    if (fraction != nullptr)
    {
        const double f = x - static_cast<double>(k);
        *fraction = f < 0.0 ? 0.0 : f > 1.0 ? 1.0 : f;
    }
    return g.stepOf(k);
}
} // namespace model::trackloop
