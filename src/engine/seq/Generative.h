// GENERATE (model/Generative.h): the Euclidean cell and the clocked chaos that moves it. Pure, so the audio thread,
// the sequence grid and TO STEPS all hear the same rhythm. No allocation, no hidden state: a step's result is a
// function of the settings, the session seed, how many times the transport has started, and the step's clock.
//
//   cell     CELL EUCLID: hits placed by (i * hits) % length < hits, so a hit lands on step 0 and the rest are as
//            even as the pair allows. LENGTH 0 uses the span the track is looping (the pattern, or its own loop).
//            A rhythm (model::kGenRhythms) is its own steps; HITS and LENGTH leave it alone and the chaos only turns
//            it. RANDOM: each step hits with a chance of HITS / LENGTH, drawn again on every pass.
//   parts    BODY is that cell turned by ROTATE. ECHO is the same cell half a cycle later. GHOST is BODY's rests
//            (silent when the body is empty or full). HALF keeps BODY's downbeat with half the hits: for EUCLID the
//            Euclidean cell of half the hits, for a rhythm or RANDOM every other hit of BODY.
//   chaos    every RATE steps a new sample is drawn. SMOOTH glides from the previous sample to it (0 = hold the new
//            sample). DISTURB mixes in a second sample, the kick. WOGGLE scales how far that value moves HITS and
//            ROTATE. At WOGGLE 0 the cell is still and bare hits use velocity 100. BURST retriggers (2–8) the hits
//            the generator sounds itself (on an empty or PARAM step), when the stepped sample is hot.
//   clock    RANDOM draws at the track rate. Modulation uses transport sixteenths since the run began. The
//            cell's own phase is `phase` within `span`, so a short cell tiles across the loop.
#pragma once

#include "base/IntMath.h"
#include "model/Generative.h"
#include "model/MusicTime.h"
#include "model/TrackLoop.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

namespace engine::seq
{
struct GenSpec
{
    bool enabled = false;
    std::uint8_t hits = 4;
    std::uint8_t length = 16;
    std::uint8_t rotate = 0;
    std::uint8_t part = 0;
    std::uint8_t woggle = 0;
    std::uint8_t rate = 3;
    std::uint8_t smooth = 35;
    std::uint8_t disturb = 30;
    std::uint8_t burst = 0;
    std::uint8_t route = 0; // model::GenRoute
    std::uint8_t seed = 0;
    std::uint8_t cell = 0; // model::kGenCellEuclid, a rhythm, or model::kGenCellRandom
    friend bool operator==(const GenSpec&, const GenSpec&) = default;
};

struct GenDecision
{
    bool play = false;
    bool bare = false; // a hit the generator added on a step with no trigger of its own
    bool hit = false;  // the cell hits this step (whatever ROUTE does with it)
    int velocity = 100;
    int ratchet = 0; // 0 = the track's retrigger; 2–8 = a burst on a bare hit
    int burst = 0;   // 2–8 when the chaos bursts this hit (bare or not); the caller decides who plays it
};

struct GenChaos
{
    int stepped = 0;      // −1000…1000 raw stepped sample
    int woggled = 0;      // −1000…1000 slewed + disturbed sample
    int hitDelta = 0;     // signed shift applied to hits
    int rotDelta = 0;     // signed shift applied to rotate
    int velocity = 100;   // 1…127 velocity driven by woggled
    int burstRatchet = 0; // 0 = no burst; 2–8 = burst count when stepped is hot
    bool clockEdge = false;
};

inline constexpr int kGenRates = 6;
inline constexpr int kGenRateSteps[kGenRates] = {1, 2, 4, 16, 32, 64};

static_assert(
    []
    {
        for (const int period : kGenRateSteps)
            if (! std::has_single_bit(static_cast<unsigned>(period)))
                return false;
        return true;
    }());

inline GenSpec specFrom(const model::GenerativeSettings& s) noexcept
{
    GenSpec g;
    g.enabled = s.enabled;
    g.hits = static_cast<std::uint8_t>(std::clamp(s.hits, 0, 32));
    g.length = static_cast<std::uint8_t>(std::clamp(s.length, 0, 32));
    g.rotate = static_cast<std::uint8_t>(std::clamp(s.rotate, 0, 31));
    g.part = static_cast<std::uint8_t>(std::clamp(static_cast<int>(s.part), 0, 3));
    g.woggle = static_cast<std::uint8_t>(std::clamp(s.woggle, 0, 100));
    g.rate = static_cast<std::uint8_t>(std::clamp(s.rate, 0, kGenRates - 1));
    g.smooth = static_cast<std::uint8_t>(std::clamp(s.smooth, 0, 100));
    g.disturb = static_cast<std::uint8_t>(std::clamp(s.disturb, 0, 100));
    g.burst = static_cast<std::uint8_t>(std::clamp(s.burst, 0, 100));
    g.route = static_cast<std::uint8_t>(std::clamp(static_cast<int>(s.route), 0, 2));
    g.seed = static_cast<std::uint8_t>(std::clamp(s.seed, 0, 16));
    g.cell = static_cast<std::uint8_t>(std::clamp(s.cell, 0, model::kGenCells - 1));
    return g;
}

// The 16th sounding at `heardPpq` since the run began at `runStartPpq`.
inline long long masterStep(double heardPpq, double runStartPpq) noexcept
{
    const double steps = (heardPpq - runStartPpq) / model::musictime::kQuartersPerStep;
    return static_cast<long long>(std::floor(steps + 1e-9));
}

// Keep every grid point distinct, including triplets and 1/32. Wogglebug still reads the nearest
// transport sixteenth. RANDOM uses the finer grid and delays its draws in track steps.
struct GenClock
{
    static constexpr int kTicks = 24; // per sixteenth, as in STEP PROBABILITY
    long long tick = 0;
    int stride = kTicks;

    static GenClock at(double sinceRun, double step = model::musictime::kQuartersPerStep) noexcept
    {
        constexpr double scale = kTicks / model::musictime::kQuartersPerStep;
        return {std::llround(sinceRun * scale), static_cast<int>(std::lround(step * scale))};
    }

    GenClock advance(int steps) const noexcept { return {tick + static_cast<long long>(steps) * stride, stride}; }
    long long sixteenth() const noexcept { return (tick + (tick < 0 ? -kTicks / 2 : kTicks / 2)) / kTicks; }
};

// The audible transport snapshot. CONTINUE can put the start of the pass before the run boundary.
struct GenPosition
{
    double heard = 0, runStart = 0, phaseOrigin = 0, patternStart = 0;
    std::uint64_t seed = 0, starts = 0;
    long long patternPass = 0;

    // A track cycle can straddle the master pattern boundary.
    long long passAt(GenClock point, int length, int conditionLength = 0) const noexcept
    {
        const auto start = GenClock::at(patternStart - runStart);
        const int passes = model::trackloop::conditionPasses(length, conditionLength);
        const int ticks = (std::max(1, length) / passes) * GenClock::kTicks;
        return patternPass * passes + base::floorDivNear(point.tick - start.tick, ticks);
    }

    // First grid point of the current track cycle. Preview and writing must use the same origin as emitGrid.
    GenClock cycle(int length, model::trackloop::Loop loop, model::TrackRate rate, model::PhaseReset reset) const noexcept
    {
        namespace tl = model::trackloop;
        if (! tl::ownGrid(length, loop, rate))
            return GenClock::at(patternStart - runStart);
        const auto g = tl::gridOf(length, loop.start, loop.length, rate, reset);
        double origin = reset == model::PhaseReset::Pattern ? patternStart : phaseOrigin;
        if (g.period > 0 && reset != model::PhaseReset::Pattern)
            origin += std::floor(std::max(0.0, heard - origin) / g.period + 1e-9) * g.period;
        const auto k = static_cast<long long>(std::max(0.0, heard - origin) / g.step + 1e-6);
        const auto first = k - k % g.length;
        return GenClock::at(origin - runStart + static_cast<double>(first) * g.step, g.step);
    }
};

namespace detail
{
constexpr int wrap(int value, int length) noexcept
{
    if (length <= 1)
        return 0;
    int m = base::modNear(value, length);
    return m < 0 ? m + length : m;
}

inline std::uint64_t mix64(std::uint64_t z) noexcept
{
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

inline int bipolar(std::uint64_t h) noexcept
{
    return static_cast<int>(h % 2001ull) - 1000; // −1000…1000
}
} // namespace detail

// True when step `index` of a cell of `steps` is a hit of `part` (0 body, 1 echo, 2 ghost, 3 half).
inline bool genHit(int hits, int steps, int rotate, int part, int index) noexcept
{
    if (steps < 1)
        return false;
    // Only one point is needed. Evaluate the same Euclidean test directly at its rotated index.
    const int mode = part & 3;
    const int k = std::clamp(hits, 0, steps);
    const int count = mode == 3 ? k / 2 : k;
    if (count == 0 || count == steps)
        return count == steps && mode != 2;
    const int at = detail::wrap(index - rotate - (mode == 1 ? steps / 2 : 0), steps);
    const bool hit = (at * count) % steps < count;
    return mode == 2 ? ! hit : hit;
}

// Clocked Wogglebug sample at transport 16th `clock` for a cell of `steps` steps.
inline GenChaos woggleAt(const GenSpec& spec, int steps, long long clock, std::uint64_t seed,
                         std::uint64_t starts) noexcept
{
    GenChaos c;
    const int n = std::clamp(steps, 1, 128);
    const int period = kGenRateSteps[spec.rate < kGenRates ? spec.rate : kGenRates - 1];
    // All clock divisions are powers of two. Signed right shift rounds down, including before a restart.
    const long long bucket = clock >> std::countr_zero(static_cast<unsigned>(period));
    const int pos = static_cast<int>(clock - bucket * period);
    const auto sample = [&](long long index, std::uint64_t salt) noexcept {
        const auto key = static_cast<std::uint64_t>(index) ^ (static_cast<std::uint64_t>(spec.seed) << 48) ^ salt;
        return detail::bipolar(detail::mix64(seed ^ detail::mix64(starts ^ detail::mix64(key))));
    };
    const int next = sample(bucket + 1, 0);
    int w = next;
    if (period > 1 && spec.smooth != 0)
    {
        const int prev = sample(bucket, 0);
        const int slewed = prev + (next - prev) * pos / period;
        w = slewed + (next - slewed) * (100 - spec.smooth) / 100;
    }
    if (spec.disturb != 0)
        w += (sample(bucket, 0xD15B0B) - w) * static_cast<int>(spec.disturb) / 100;
    const int depth = spec.woggle;
    const int hitSwing = std::max(1, n / 4);
    const int rotSwing = std::max(1, n / 2);
    // Rounded, so a moderate WOGGLE still reaches the cell. The divisor is the full-scale product 1000 × 100.
    const auto scaled = [](int value, int amount, int swing) noexcept {
        const long long num = static_cast<long long>(value) * amount * swing;
        constexpr long long den = 100000;
        const long long half = den / 2;
        return static_cast<int>(num >= 0 ? (num + half) / den : (num - half) / den);
    };
    c.stepped = next;
    c.woggled = w;
    c.hitDelta = scaled(w, depth, hitSwing);
    c.rotDelta = scaled(w, depth, rotSwing);
    c.clockEdge = pos == 0;
    if (depth > 0)
    {
        const int unit = (w + 1000) / 2; // 0…1000
        c.velocity = std::clamp(40 + unit * 87 / 1000, 1, 127);
    }
    if (spec.burst > 0)
    {
        const int hot = (next + 1000) / 2;
        if (hot * 100 > (100 - static_cast<int>(spec.burst)) * 1000)
            c.burstRatchet = std::clamp(2 + (spec.burst * hot * 6 + 50000) / 100000, 2, 8); // 2 … 8 at BURST 100
    }
    return c;
}

// Steps in the cell: a rhythm's own; else LENGTH, or the span (LENGTH 0).
inline int cellSteps(const GenSpec& spec, int span) noexcept
{
    if (const auto* r = model::genRhythm(spec.cell))
        return r->steps;
    return spec.length == 0 ? std::clamp(span, 1, 128) : std::clamp(static_cast<int>(spec.length), 1, 32);
}

namespace detail
{
// Preserve the original draw on whole sixteenths. Subdivisions have their own salt.
inline bool chance(const GenSpec& spec, int hits, int steps, GenClock clock, std::uint64_t seed, std::uint64_t starts) noexcept
{
    if (steps < 1 || hits < 1)
        return false;
    if (hits >= steps)
        return true;
    const auto whole = base::floorDivNear(clock.tick, static_cast<std::int64_t>(GenClock::kTicks));
    const auto fraction = static_cast<std::uint64_t>(clock.tick - whole * GenClock::kTicks);
    const auto key = static_cast<std::uint64_t>(whole) ^ (static_cast<std::uint64_t>(spec.seed) << 48) ^ (fraction << 56);
    const auto h = mix64(seed ^ mix64(starts ^ mix64(key ^ 0x52A9D0Full)));
    return static_cast<int>(h % static_cast<std::uint64_t>(steps)) < hits;
}
} // namespace detail

// One optional checkpoint per track or preview pass. HALF needs the parity of the preceding RANDOM hits.
// Key it by the complete draw inputs, including the cell origin and track grid, so it is safe across edits,
// loops, seeks and changes of source. A cold lookup still gives the same answer from the clock alone.
struct RandomHalf
{
    GenSpec spec{};
    GenClock origin{};
    std::uint64_t seed = 0, starts = 0;
    int steps = 0, next = 0;
    bool keep = true;
};

// True when step `index` of the cell is a hit of `part`, with `hits` (EUCLID, RANDOM) and `rotate` already moved by
// the chaos. `clock` identifies the track grid point. Only RANDOM draws on it. Under
// SEED LINK every RANDOM track draws from one stream: give tracks their own SEED for independent chances.
inline bool cellHit(const GenSpec& spec, int hits, int steps, int rotate, int part, int index, GenClock clock,
                    std::uint64_t seed, std::uint64_t starts, RandomHalf* half = nullptr) noexcept
{
    if (steps < 1)
        return false;
    if (spec.cell == model::kGenCellRandom)
    {
        const int k = std::clamp(hits, 0, steps);
        // ROTATE delays the draw, so a turned RANDOM track repeats another's hits `rotate` steps later.
        const auto draw = clock.advance(-rotate);
        if (part == 1)
            return detail::chance(spec, k, steps, draw.advance(-steps / 2), seed, starts);
        const bool body = detail::chance(spec, k, steps, draw, seed, starts);
        if (part == 2)
            return k > 0 && k < steps && ! body;
        if (part != 3 || (! body && half == nullptr))
            return body;

        // HALF keeps the first, third, ... BODY hit in this cell. In order, no history needs re-drawing.
        const int phase = detail::wrap(index, steps);
        if (spec.woggle == 0 && k == steps)
            return (phase & 1) == 0;
        const auto origin = clock.advance(-phase);
        int first = 0;
        bool keep = true;
        if (half != nullptr)
        {
            if (half->steps == steps && half->origin.tick == origin.tick && half->origin.stride == origin.stride &&
                half->seed == seed && half->starts == starts && half->spec == spec)
            {
                first = half->next;
                keep = half->keep;
            }
            else
                *half = {spec, origin, seed, starts, steps};
        }
        // A sparse GATE can skip straight to a rest. Defer filling that gap until a hit needs it.
        if (! body && first != phase)
            return false;
        // Offsets, swing and fade lookahead can visit a point twice or out of order. Toggling a hit
        // undoes it too. Use the shorter path from the checkpoint or the start of the cell.
        if (first - phase > phase)
        {
            first = 0;
            keep = true;
        }
        for (int i = std::min(first, phase); i < std::max(first, phase); ++i)
        {
            const auto prev = origin.advance(i);
            const auto c = spec.woggle == 0 ? GenChaos {} : woggleAt(spec, steps, prev.sixteenth(), seed, starts);
            if (detail::chance(spec, spec.hits + c.hitDelta, steps, prev.advance(-spec.rotate - c.rotDelta), seed, starts))
                keep = ! keep;
        }
        if (half != nullptr)
        {
            half->next = phase + 1;
            half->keep = keep != body;
        }
        return body && keep;
    }
    const auto* rhythm = model::genRhythm(spec.cell);
    if (rhythm == nullptr)
        return genHit(hits, steps, rotate, part, index);
    const int at = detail::wrap(index - rotate, steps);
    const auto bit = [](int i) { return i < 32 ? std::uint32_t{1} << i : 0u; };
    const auto point = bit(at);
    const bool body = (rhythm->hits & point) != 0;
    switch (part & 3)
    {
    case 1:
        return (rhythm->hits & bit(detail::wrap(at - steps / 2, steps))) != 0;
    case 2:
        return ! body;
    case 3:
        return body && (std::popcount(rhythm->hits & (point - 1)) & 1) == 0;
    default:
        return body;
    }
}

inline GenDecision decide(const GenSpec& spec, bool stored, int phase, int span, GenClock clock, std::uint64_t seed,
                          std::uint64_t starts, RandomHalf* half = nullptr) noexcept
{
    GenDecision d;
    if (! spec.enabled)
    {
        d.play = stored;
        return d;
    }
    const int n = cellSteps(spec, span);
    const auto c =
        spec.woggle == 0 && spec.burst == 0 ? GenChaos{} : woggleAt(spec, n, clock.sixteenth(), seed, starts);
    const int hits = std::clamp(static_cast<int>(spec.hits) + c.hitDelta, 0, n);
    const int rotate = static_cast<int>(spec.rotate) + c.rotDelta;
    const bool hit = cellHit(spec, hits, n, rotate, spec.part, phase, clock, seed, starts, half);
    d.hit = hit;
    d.velocity = c.velocity;
    if (hit && c.burstRatchet >= 2)
        d.burst = c.burstRatchet;
    switch (spec.route)
    {
    case 1: // GATE
        d.play = stored && hit;
        break;
    case 2: // ADD
        d.play = stored || hit;
        d.bare = hit && ! stored;
        break;
    default: // PLAY
        d.play = hit;
        d.bare = hit && ! stored;
        break;
    }
    if (d.bare && c.burstRatchet >= 2)
        d.ratchet = c.burstRatchet;
    return d;
}

// Straight sixteenths, including callers that evaluate a cell independently of the transport.
inline GenDecision decide(const GenSpec& spec, bool stored, int phase, int span, long long clock, std::uint64_t seed,
                          std::uint64_t starts) noexcept
{
    return decide(spec, stored, phase, span, GenClock {clock * GenClock::kTicks}, seed, starts);
}
} // namespace engine::seq
