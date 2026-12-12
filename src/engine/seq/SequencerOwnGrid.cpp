// POLYMETER (ported from tristantinus's SP-16 APP, its own design; reimplemented on this sequencer): the tracks that
// step on a grid of their own (Sequencer.h "polymeter", model/TrackLoop.h). The pattern's own tracks are emitted by
// Sequencer::emit as before; this file plays the others in the same segment [a, b).
//
// Segments: RESET FREE has one, from the run's phase origin; N BARS one every N × 4 quarters from it; PATTERN one per
// pass of the pattern (from the pass start; the previous pass's tail and the next pass's head are segments −1 / +1).
// A segment never starts before the run's origin: nothing fires before the run, as for the pattern's tracks.
// FOLLOW ACTIONS: a track that plays another pattern's steps (Sequencer::setTrackSources) is played here too, on that
// pattern's grid for the track, from its take-over.
//
// Real-time: index arithmetic only.
#include "engine/seq/Sequencer.h"

#include "engine/seq/ScenePatternSwitcher.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace engine::seq
{
namespace
{
constexpr double kEps = 1e-9;
constexpr int kMaxOwnPoints = 16;   // lint-ok: grid points per segment per block (≥ the window at 1/32 and 999 BPM)
// Segments one block window can touch: it reaches `late` ≤ SWING 0.75 × a 1/4 grid step + one 1/16 = 1 quarter back
// and `early` ≤ two 1/16s = 0.5 quarter ahead, so a 1-step pattern's passes (0.25 quarter, RESET PATTERN) give
// (1 + 0.5 + a block) / 0.25 → 7 boundaries, 8 segments.
constexpr int kMaxOwnSegments = 8; // lint-ok: see above
constexpr double kOffsetPpq = model::musictime::kQuartersPerStep / kOffsetsPerStep; // OFF SET unit: 1/48 of a 1/16
// STEP PROBABILITY's place unit: 1/24 of a 1/16, on which every RATE's points fall (the rolls do not follow OFF SET's).
constexpr double kChancePpq = model::musictime::kQuartersPerStep / 24.0;

long long ceilToLong(double x) noexcept { return static_cast<long long>(std::ceil(x)); }
long long floorToLong(double x) noexcept { return static_cast<long long>(std::floor(x)); }

// The first segment origin and the period of a track's segments in this run (period 0 = one segment).
struct Segments
{
    double base = 0.0, period = 0.0;
};
Segments segmentsOf(const model::trackloop::Grid& g, model::PhaseReset reset, double passStart, double runOrigin) noexcept
{
    if (reset == model::PhaseReset::Pattern)
        return {passStart, g.period};
    return {runOrigin, g.period};
}
} // namespace

void Sequencer::emitOwn(const Where& w, const PatternData& pd, unsigned sources, double a, double b, bool current,
                        notes::NoteRouter& router, int frameEnd) noexcept
{
    namespace tl = model::trackloop;
    const unsigned gen = genVoice_[static_cast<std::size_t>(w.scene)];
    for (unsigned tracks = (pd.ownGridMask & (pd.tracksWithSteps | gen)) | sources; tracks != 0; tracks &= tracks - 1)
    {
        const int t = std::countr_zero(tracks);
        const auto ti = static_cast<std::size_t>(t);
        const unsigned track = 1u << t;
        if ((sources & track) != 0)
        {
            // FOLLOW ACTIONS: the source pattern's steps and loop for this track, the playing pattern's RESET.
            // GENERATE can still sound when that pattern stores no trigger.
            const PatternData* sp = installed(w.scene, src_[ti] - 1);
            if (sp == nullptr || ((sp->tracksWithSteps & track) == 0 && (gen & track) == 0))
                continue;
            auto g = sp->grids[ti];
            g.period = tl::resetQuarters(pd.reset, pd.length);
            g.points = tl::pointsIn(g.period, g.step);
            const double from = srcOrigin_[ti];
            emitGrid(w, *sp, t, g, pd.reset == model::PhaseReset::Pattern ? w.start : from, g.period, from, a, b,
                     false, mfxOff(w.scene, src_[ti] - 1, t), router, frameEnd);
            continue;
        }
        const auto& g = pd.grids[ti];
        const auto seg = segmentsOf(g, pd.reset, w.start, w.origin);
        emitGrid(w, pd, t, g, seg.base, seg.period, w.origin, a, b, current, mfxOff(w.scene, w.pattern, t), router,
                 frameEnd);
    }
}

void Sequencer::emitGrid(const Where& w, const PatternData& pd, int t, const model::trackloop::Grid& g, double base,
                         double period, double firstAt, double a, double b, bool live, bool dry,
                         notes::NoteRouter& router, int frameEnd) noexcept
{
    const auto ti = static_cast<std::size_t>(t);
    const unsigned track = 1u << t;
    if (g.step <= 0.0 || g.length < 1)
        return;
    const double lo = a - kEps, hi = b - kEps;
    const double scanHi = zeroLockScanEnd(b, kEps, (pd.zeroVelocityTracks & track) != 0);
    const double swingFraction = swing_ / kStepPpq; // 0–0.75 of a step
    const auto& offsets = trackOffset_[static_cast<std::size_t>(w.scene)];
    const auto& gates = gate_[static_cast<std::size_t>(w.scene)];
    const double p0 = p0_, ppf = ppf_;
    // Only reserve a 1/16 step of lookaround when OFF SET can use it. A moving SHIFT keeps the full window
    // so the track can still catch points from before this block.
    const double shift = dry ? 0.0 : early_[ti]; // MIDI FX SHIFT (≤ 0): not for a pattern whose MIDI FX are OFF
    const bool moved = (segMoved_ & track) != 0;
    const double offset = offsets[ti] != 0 || ((pd.stepOffsetTracks | segMoved_) & track) != 0 ? kStepPpq : kEps;
    const double swingRoom = g.swings || moved ? swingFraction * g.step : 0.0;
    const double early = offset - shift, late = swingRoom + offset;
    long long jLo = 0, jHi = 0;
    if (period > 0.0)
    {
        jLo = floorToLong((lo - late - base) / period);
        jHi = floorToLong((scanHi + early - base) / period);
        // Never a segment before the run's origin (or the take-over).
        const auto jMin = ceilToLong((firstAt - base) / period - 1e-6);
        jLo = std::max(jLo, jMin);
        jHi = std::min(jHi, jLo + kMaxOwnSegments - 1);
    }
    for (auto j = jLo; j <= jHi; ++j)
    {
        const double origin = base + static_cast<double>(j) * period;
        const auto kLo = std::max(0LL, ceilToLong((lo - late - origin) / g.step - 1e-9));
        auto kHi = ceilToLong((scanHi + early - origin) / g.step); // exclusive
        if (g.points > 0)
            kHi = std::min(kHi, g.points);
        kHi = std::min(kHi, kLo + kMaxOwnPoints);
        if (kLo >= kHi)
            continue;
        const int last = g.start + g.length - 1;
        int s = g.stepOf(kLo);
        for (auto k = kLo; k < kHi; ++k, s = s == last ? g.start : s + 1)
        {
            const bool stored = (pd.stepTracks[static_cast<std::size_t>(s)] & track) != 0;
            const double gridAt = origin + static_cast<double>(k) * g.step;
            const double swung = gridAt + (g.swings && (k & 1) != 0 ? swingFraction * g.step : 0.0);
            StepCell c = pd.cells[static_cast<std::size_t>(s)][ti];
            const int off = c.ownOffset() ? c.offset48 : offsets[ti];
            const double u = swung + off * kOffsetPpq; // without SHIFT; segFrom_, segMoved_: Sequencer.h decided_
            double at = u + shift;
            const bool future = at >= hi;
            if (future && (! c.zeroVelocity() || at >= scanHi))
                continue;
            if (! moved)
            {
                if (at < lo)
                    continue;
            }
            else if (u < segFrom_[ti] - kEps)
                continue;
            else
                at = std::max(at, a); // moved before the segment by a SHIFT made earlier: now
            // Only evaluate the rhythm for a point in this block or an upcoming zero-velocity fade.
            const auto& spec = generative(w.scene, t);
            const bool generate = spec.enabled && (pd.frozenGenerators & track) == 0;
            const bool play = generate ? generateStep(c, spec, stored, s - g.start, g.length,
                                                      GenClock::at(gridAt - w.runStart, g.step), t)
                                       : stored;
            const bool zeroVelocity = c.kind == notes::NoteKind::On && c.zeroVelocity();
            if ((! stored && ! play) || (future && ! zeroVelocity))
                continue;
            if (live)
            {
                if ((ownFirst_ & track) != 0 && k == 0 && std::fabs(origin - w.origin) < 1e-7)
                {
                    if (! future)
                        ownFirst_ = static_cast<std::uint16_t>(ownFirst_ & ~track); // PAD STARTS SEQ sounded it
                    continue;
                }
                auto& waiting = ownSuppress_[ti];
                int slot = -1;
                for (unsigned used = waiting.used; used != 0 && slot < 0; used &= used - 1)
                {
                    const int i = std::countr_zero(used);
                    const double recorded = waiting.at[static_cast<std::size_t>(i)];
                    if (std::fabs(gridAt - recorded) < 1e-7)
                        slot = i;
                }
                if (slot >= 0)
                {
                    if (! future)
                        waiting.used = static_cast<std::uint8_t>(waiting.used & ~(1u << slot)); // the live hit sounded it
                    continue;
                }
                if (stored && (erase_ >> t & 1u) != 0)
                {
                    if (! future)
                        push(EngineEvent::Kind::ErasedStep, t, s, 0, 0);
                    continue;
                }
            }
            if (! play)
                continue;
            const int frame = std::max(firstFrame_, frameAt(at, p0, ppf));
            if (! future && frame >= frameEnd)
                continue; // the old pattern's events stop before the boundary frame
            const auto* locks = pd.lockOf(c);
            // STEP PROBABILITY: rolled on the grid point's place since the start, in 1/24 steps (every RATE's points
            // fall on whole ones), so each point of the track's own grid has its own roll.
            if (! conditionMet(w, t, locks, gridAt))
                continue;
            if (! stepWins(w.scene, t, locks, gridAt, kChancePpq))
            {
                if (! future)
                    ++chanceSkipped_;
                continue; // this pass the step stays silent: no note, no locks, no Off
            }
            if (future)
            {
                queueZeroLockFade(w.scene, t, at, a, locks);
                continue;
            }
            notes::NoteEvent e {};
            e.track = static_cast<std::uint8_t>(t);
            e.velocity = c.velocity;
            e.semitones = 0;
            e.kind = c.kind;
            e.source = notes::NoteSource::Sequencer;
            e.frame = static_cast<std::uint8_t>(frame);
            e.ducks = c.kind != notes::NoteKind::LockOnly;
            e.locks = locks;
            e.dry = dry;
            e.ratchet = c.retrigCount;
            const float gate = c.kind == notes::NoteKind::LockOnly ? 0.0f : gateOf(gates[ti], e.locks);
            if (gate > 0.0f)
                e.noteId = router.newNoteId();
            if (! router.push(e))
            {
                ++routerDropped_;
                continue;
            }
            ++pushed_;
            if (zeroVelocity)
                queueZeroLockFade(w.scene, t, at, a, locks);
            if (gate > 0.0f)
            {
                const auto frames = std::llround(static_cast<double>(gate) * kStepPpq / ppf);
                scheduleOff(t, e.noteId, blockStart_ + frame + (frames < 1 ? 1 : frames), router, dry);
            }
        }
    }
}

int Sequencer::recordOwn(int track, int velocity, double hitPpq, const Where& w, const PatternData& pd, bool current,
                          std::uint8_t origin, RecordPitch pitch) noexcept
{
    const auto ti = static_cast<std::size_t>(track & kTrackMask);
    const auto& g = pd.grids[ti];
    if (g.step <= 0.0 || g.length < 1)
        return -1;
    const auto seg = segmentsOf(g, pd.reset, w.start, w.origin);
    double segOrigin = seg.base;
    if (hitPpq < w.origin)
    {
        // Before the run (the count-in's end, the sub-frame before a switch): only onto the run's first point.
        if (! w.first || w.origin - hitPpq > g.step * 0.5)
            return -1;
        segOrigin = w.origin;
    }
    else if (seg.period > 0.0)
        segOrigin = seg.base + static_cast<double>(floorToLong((hitPpq - seg.base) / seg.period + 1e-9)) * seg.period;
    auto k = std::max(0LL, floorToLong((hitPpq - segOrigin) / g.step + 0.5));
    const double nextOrigin = segOrigin + seg.period;
    // A reset can cut the last grid interval short. Compare its first point to the last point of this segment.
    const bool nearReset = g.points > 0 && k >= g.points - 1;
    if (nearReset && (k >= g.points || nextOrigin - hitPpq <= hitPpq - (segOrigin + static_cast<double>(k) * g.step)))
    {
        segOrigin = nextOrigin;
        k = 0;
    }
    const bool unquantized = quantize_ == model::QuantizeUnit::Off;
    const double swingDelay = g.swings ? swing_ / kStepPpq * g.step : 0.0;
    const auto swungAt = [&](double start, long long point) {
        return start + static_cast<double>(point) * g.step + ((point & 1) != 0 ? swingDelay : 0.0);
    };
    if (unquantized && swingDelay > 0.0)
    {
        // The offset can reach only one sixteenth note. Use the closest swung point, including a delayed point
        // from just before a reset, to give the recorded timing the most room.
        const double straightOrigin = segOrigin;
        const auto straightPoint = k;
        double best = std::fabs(hitPpq - swungAt(straightOrigin, straightPoint));
        const auto consider = [&](double start, long long point) {
            const double distance = std::fabs(hitPpq - swungAt(start, point));
            if (distance < best)
            {
                best = distance;
                segOrigin = start;
                k = point;
            }
        };
        if (straightPoint > 0)
            consider(straightOrigin, straightPoint - 1);
        if (g.points > 1 && straightOrigin - seg.period >= w.origin - kEps)
            consider(straightOrigin - seg.period, g.points - 1);
        if (g.points == 0 || straightPoint + 1 < g.points)
            consider(straightOrigin, straightPoint + 1);
        else
            consider(straightOrigin + seg.period, 0);
    }
    const double gridAt = segOrigin + static_cast<double>(k) * g.step;
    const double swung = swungAt(segOrigin, k);
    // PAD QUANTIZE OFF keeps the timing as the step's offset (1/48 of a 1/16 step, ±47); any grid snaps to the point.
    int offset48 = 0;
    if (unquantized)
        offset48 = std::clamp(static_cast<int>(std::lround((hitPpq - swung) / kOffsetPpq)), -kMaxOffset, kMaxOffset);
    const auto& offsets = trackOffset_[static_cast<std::size_t>(w.scene)];
    const int off = offset48 != 0 ? offset48 : offsets[ti];
    const double plays = swung + off * kOffsetPpq;
    if (current && plays > hitPpq + kEps && plays >= w.origin)
    {
        // The stored trigger plays later in this run: it must not sound twice. The point's slot when it waits already
        // (a flam, a pad and a key on one point: one trigger), else a free slot, else the earliest point (one whose
        // trigger was not installed in time and so never played).
        auto& waiting = ownSuppress_[ti];
        bool waits = false;
        for (int i = 0; i < kOwnWaiting && ! waits; ++i)
            waits = (waiting.used >> i & 1u) != 0 && std::fabs(gridAt - waiting.at[static_cast<std::size_t>(i)]) < 1e-7;
        int slot = 0;
        for (int i = 0; i < kOwnWaiting && ! waits; ++i)
        {
            const auto si = static_cast<std::size_t>(i);
            if ((waiting.used >> i & 1u) == 0)
            {
                slot = i;
                break;
            }
            if (waiting.at[si] < waiting.at[static_cast<std::size_t>(slot)])
                slot = i;
        }
        if (! waits)
        {
            waiting.at[static_cast<std::size_t>(slot)] = gridAt;
            waiting.used = static_cast<std::uint8_t>(waiting.used | (1u << slot));
        }
    }
    const int step = g.stepOf(k);
    push(EngineEvent::Kind::RecordedHit, track, step, velocity, offset48, origin, pitch, w.scene, w.pattern);
    return step;
}
} // namespace engine::seq
