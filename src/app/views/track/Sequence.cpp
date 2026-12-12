// SEQUENCE (sequence/Commands.md): view "sequence" (the selected track's cells of the current pattern, the playing
// step) and the commands seq.triggerType, seq.shift, seq.confirmClear, seq.quantize, seq.randomizeSlices, and POLYMETER's
// seq.loop, seq.rate, seq.reset over domain/StepEdits.
#include "app/views/track/TrackShared.h"

#include "app/EngineHost.h"
#include "domain/SliceEdits.h"
#include "domain/StepEdits.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/seq/Generative.h"
#include "engine/seq/Sequencer.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/screens/sequence/GenerateView.h"
#include "gui/screens/sequence/SequenceView.h"
#include "model/Project.h"
#include "model/StepCondition.h"
#include "model/TrackLoop.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <memory>

namespace app::track
{
namespace
{
using gui::StepKind;

gui::StepKind kindOf(model::Trig t) noexcept
{
    switch (t)
    {
    case model::Trig::Full:
        return StepKind::Full;
    case model::Trig::Half:
        return StepKind::Half;
    case model::Trig::Param:
        return StepKind::Param;
    case model::Trig::Off:
        break;
    }
    return StepKind::Empty;
}

std::string_view cellName(const engine::seq::GenSpec& spec)
{
    if (const auto* rhythm = model::genRhythm(spec.cell))
        return rhythm->name;
    return spec.cell == model::kGenCellRandom ? "RANDOM" : "EUCLID";
}

int cellHits(const engine::seq::GenSpec& spec, int steps, int delta)
{
    if (const auto* rhythm = model::genRhythm(spec.cell))
        return std::popcount(rhythm->hits);
    return std::clamp(spec.hits + delta, 0, steps);
}

struct SequencePart
{
    explicit SequencePart(Shared& s) : sh(s) {}
    Shared& sh;
    gui::screens::SequenceView view;
    gui::screens::GenerateControls genControls;
    gui::screens::GenerateView genView;
    base::StepMask stepCounts; // explicit counts from stored cells or RETRIGGER CNT locks

    int sliceCount(int t, const model::Track& track) const noexcept
    {
        const auto* buffer = sh.buffer(t);
        return track.type == model::TrackType::Sample && buffer != nullptr
                   ? domain::slice::slicePoints(track.slices, buffer->frames).count
                   : 0;
    }

    const gui::screens::SequenceView* fill()
    {
        const auto& p = sh.project();
        const auto& scene = p.scenes[static_cast<std::size_t>(sh.scene())];
        const auto& pat = scene.patterns[static_cast<std::size_t>(sh.pattern())];
        const int t = sh.track();
        const auto& track = scene.tracks[static_cast<std::size_t>(t)];
        const auto& seq = track.seq;
        int slices = -1;
        view.length = std::clamp(sh.playedSteps(pat.length), base::kMinPatternSteps, base::kStepsPerPattern);
        view.maxBars = sh.maxSteps() / base::kStepsPerBar;
        view.programmed.reset();
        stepCounts.reset();
        view.stepOffsets.reset();
        view.generative = false;
        const auto& cells = pat.cells[static_cast<std::size_t>(t)];
        for (int s = 0; s < base::kStepsPerPattern; ++s)
        {
            const auto& c = cells[static_cast<std::size_t>(s)];
            auto& v = view.cells[static_cast<std::size_t>(s)];
            v = {};
            v.kind = kindOf(c.trig);
            if (c.trig != model::Trig::Off)
                view.programmed.set(static_cast<std::size_t>(s));
            if (c.retrig != 0)
                stepCounts.set(static_cast<std::size_t>(s));
            if (c.offset != 0)
                view.stepOffsets.set(static_cast<std::size_t>(s));
            v.offset48 = c.offset != 0 ? c.offset : seq.offset;
            v.retrigCount = c.retrig > 0 ? c.retrig : seq.retriggerCount;
            v.retrigSpeed = seq.retriggerSpeed;
        }
        for (const auto& l : pat.locks) // sorted by step: one pass
        {
            if (l.track != t)
                continue;
            auto& v = view.cells[l.step & (base::kStepsPerPattern - 1)];
            v.locked = true;
            if (l.slot == model::LockSlot::Offset)
            {
                v.offset48 = static_cast<int>(std::lround(l.value));
                view.stepOffsets.set(static_cast<std::size_t>(l.step & (base::kStepsPerPattern - 1)));
            }
            else if (l.slot == model::LockSlot::RetriggerCount)
            {
                v.retrigCount = static_cast<int>(std::lround(l.value));
                stepCounts.set(static_cast<std::size_t>(l.step & (base::kStepsPerPattern - 1)));
            }
            else if (l.slot == model::LockSlot::RetriggerSpeed)
                v.retrigSpeed = static_cast<int>(std::lround(l.value));
            else if (l.slot == model::LockSlot::Slice)
            {
                if (slices < 0)
                    slices = sliceCount(t, track);
                v.slice = domain::sequencedSlice(pat, l, slices);
            }
        }
        view.sliceCount = std::max(0, slices);
        view.playStep = sh.playStep(view.length, &view.playFraction);
        fillLoop(pat, t);
        if (! pat.generatorFrozen(static_cast<std::size_t>(t)))
            paintGenerative(seq);
        return &view;
    }

    engine::seq::GenPosition position() const
    {
        if (sh.ctx.engine == nullptr)
            return {};
        const auto feed = sh.ctx.engine->feed();
        if (! feed.playing || feed.scene != sh.scene() || feed.pattern != sh.pattern())
            return {.seed = feed.genSeed, .starts = feed.genStarts};
        return {feed.heardPpq,        feed.runStartPpq, feed.phaseOriginPpq,
                feed.patternStartPpq, feed.genSeed,     feed.genStarts, feed.patternPass};
    }

    // The cell as it will sound: PLAY replaces the triggers, GATE opens the stored ones, ADD fills the gaps.
    void paintGenerative(const model::SequencerSettings& seq)
    {
        view.generative = seq.gen.enabled;
        if (! seq.gen.enabled)
            return;
        const auto spec = engine::seq::specFrom(seq.gen);
        const auto pos = position();
        const int span = view.loopLength;
        const auto rate = model::trackloop::rateOf(view.rate);
        const auto cycle = pos.cycle(view.length, {view.loopStart, span}, rate, model::trackloop::resetOf(view.reset));
        view.genCell = cellName(spec);
        view.genLength = engine::seq::cellSteps(spec, span);
        const auto now = engine::seq::masterStep(pos.heard, pos.runStart);
        const auto live = engine::seq::woggleAt(spec, view.genLength, now, pos.seed, pos.starts);
        view.genHits = cellHits(spec, view.genLength, live.hitDelta);
        view.genPart = spec.part;
        view.genRoute = spec.route;
        view.genWoggle = spec.woggle;
        view.genBurst = spec.burst;
        engine::seq::RandomHalf half;
        for (int phase = 0; phase < view.loopLength; ++phase)
        {
            const int s = view.loopStart + phase;
            if (s < 0 || s >= base::kStepsPerPattern)
                continue;
            auto& cell = view.cells[static_cast<std::size_t>(s)];
            const bool stored = view.programmed[static_cast<std::size_t>(s)];
            const auto d =
                engine::seq::decide(spec, stored, phase, span, cycle.advance(phase), pos.seed, pos.starts, &half);
            if (! d.play)
                cell.kind = StepKind::Empty;
            else if (d.bare || (d.hit && spec.route != 1 && cell.kind == StepKind::Param))
            {
                cell.kind = StepKind::Full;
                if (d.burst >= 2 && ! stepCounts[static_cast<std::size_t>(s)])
                    cell.retrigCount = d.burst;
            }
        }
    }

    engine::seq::GenSpec fillControls(gui::screens::GenerateControls& v, const model::Scene& scene,
                                      const model::Pattern& pat, std::size_t ti) const
    {
        v.projectGeneration = sh.bus().generation();
        v.patternLength = std::clamp(sh.playedSteps(pat.length), base::kMinPatternSteps, base::kStepsPerPattern);
        namespace tl = model::trackloop;
        const auto loop = tl::effectiveLoop(v.patternLength, pat.loops.start[ti], pat.loops.length[ti]);
        v.loopStart = loop.start;
        v.loopLength = loop.length;

        const auto spec = engine::seq::specFrom(scene.tracks[ti].seq.gen);
        const int span = std::max(1, v.loopLength);
        const int effLen = engine::seq::cellSteps(spec, span);
        v.enabled = spec.enabled;
        v.frozen = pat.generatorFrozen(ti);
        v.hits = spec.hits;
        v.length = spec.length;
        v.effectiveLength = effLen;
        v.rotate = spec.rotate;
        v.part = spec.part;
        v.woggle = spec.woggle;
        v.rate = spec.rate;
        v.smooth = spec.smooth;
        v.disturb = spec.disturb;
        v.burst = spec.burst;
        v.route = spec.route;
        v.seed = spec.seed;
        v.cell = spec.cell;
        v.cellName = cellName(spec);

        v.liveHits = cellHits(spec, effLen, 0);
        return spec;
    }

    const gui::screens::GenerateControls* controls()
    {
        const auto& scene = sh.project().scenes[static_cast<std::size_t>(sh.scene())];
        const auto& pat = scene.patterns[static_cast<std::size_t>(sh.pattern())];
        fillControls(genControls, scene, pat, static_cast<std::size_t>(sh.track()));
        return &genControls;
    }

    const gui::screens::GenerateView* fillGenerate()
    {
        const auto& p = sh.project();
        const auto& scene = p.scenes[static_cast<std::size_t>(sh.scene())];
        const auto& pat = scene.patterns[static_cast<std::size_t>(sh.pattern())];
        const int t = sh.track();
        const auto& track = scene.tracks[static_cast<std::size_t>(t)];
        const auto ti = static_cast<std::size_t>(t);
        genView = {};
        const auto spec = fillControls(genView, scene, pat, ti);
        namespace tl = model::trackloop;
        const tl::Loop loop{genView.loopStart, genView.loopLength};
        const int span = std::max(1, loop.length);
        const int effLen = genView.effectiveLength;
        genView.playStep = sh.playStep(genView.patternLength);
        const bool playing = genView.playStep > 0;
        const auto pos = position();
        const auto now = engine::seq::masterStep(pos.heard, pos.runStart);
        const auto seed = pos.seed, starts = pos.starts;
        const auto rate = pat.loops.rate[ti];
        const auto reset = pat.loops.reset;
        const bool own = tl::ownGrid(genView.patternLength, loop, rate);
        const auto cycle = pos.cycle(genView.patternLength, loop, rate, reset);
        if (playing && own)
        {
            const auto grid = tl::gridOf(genView.patternLength, loop.start, loop.length, rate, reset);
            genView.playStep = tl::stepAt(grid, reset, pos.heard, pos.phaseOrigin, pos.patternStart) + 1;
        }

        // Live chaos at current transport clock
        const auto live = engine::seq::woggleAt(spec, effLen, now, seed, starts);
        genView.liveStepped = live.stepped;
        genView.liveWoggled = live.woggled;
        genView.hitDelta = model::genRhythm(spec.cell) ? 0 : live.hitDelta;
        genView.rotDelta = live.rotDelta;
        genView.liveHits = cellHits(spec, effLen, live.hitDelta);
        genView.liveRotate = static_cast<int>(spec.rotate) + live.rotDelta;
        genView.liveVelocity = live.velocity;
        genView.liveBurst = live.burstRatchet;

        // Clocked Wogglebug scope trace: 4 clock periods (clamped to 16..64 steps)
        const int period = engine::seq::kGenRateSteps[spec.rate < engine::seq::kGenRates ? spec.rate
                                                                                         : engine::seq::kGenRates - 1];
        const int winSteps = std::clamp(period * 4, 16, 64);
        genView.traceWindowSteps = winSteps;
        const long long winOrigin = playing ? base::floorDivNear(now, static_cast<std::int64_t>(winSteps)) * winSteps : 0;
        const double elapsed = (pos.heard - pos.runStart) / model::musictime::kQuartersPerStep;
        genView.tracePlayX =
            playing ? static_cast<float>(std::clamp((elapsed - static_cast<double>(winOrigin)) / winSteps, 0.0, 1.0))
                    : -1.0f;
        // Clock windows of 16, 32 or 64 steps divide the trace exactly. Draw the sample once,
        // repeating its values across the trace but marking the burst and clock edge only once.
        const int width = gui::screens::GenerateView::kTraceSamples / winSteps;
        for (int step = 0; step < winSteps; ++step)
        {
            const auto ch = engine::seq::woggleAt(spec, effLen, winOrigin + step, seed, starts);
            const auto at = static_cast<std::size_t>(step * width);
            std::fill_n(genView.traceStepped.begin() + at, width, static_cast<std::int16_t>(ch.stepped));
            std::fill_n(genView.traceWoggled.begin() + at, width, static_cast<std::int16_t>(ch.woggled));
            genView.traceBurst[at] = static_cast<std::uint8_t>(ch.burstRatchet);
            genView.traceTick[at] = ch.clockEdge ? 1 : 0;
        }

        // Pattern stored triggers
        const auto& cells = pat.cells[ti];
        for (int s = 0; s < base::kStepsPerPattern; ++s)
            if (cells[static_cast<std::size_t>(s)].trig != model::Trig::Off)
                genView.stored.set(static_cast<std::size_t>(s));

        // Preview spec (always evaluate with enabled=true for wheel/scope preview so user sees what turning ON will do)
        auto previewSpec = spec;
        previewSpec.enabled = true;

        // Euclidean ring & 4 Zularic parts (up to 32 steps)
        const int wheelN = std::clamp(effLen, 1, gui::screens::GenerateView::kMaxWheelSteps);
        genView.wheelSteps = wheelN;
        if (genView.playStep > 0)
        {
            const int phase = genView.playStep - 1 - genView.loopStart;
            if (phase >= 0)
                genView.wheelPlayIndex = phase % wheelN;
        }
        // The wheel follows the current repetition, including fresh RANDOM draws and long cells.
        const int phaseNow = std::max(0, genView.playStep - 1 - loop.start);
        const int cellStart = phaseNow - phaseNow % effLen;
        const int wheelStart = cellStart + ((phaseNow - cellStart) / wheelN) * wheelN;
        genView.wheelSteps = std::min(wheelN, effLen - (wheelStart - cellStart));
        auto baseSpec = spec;
        baseSpec.woggle = 0;
        engine::seq::RandomHalf wheelHalf, baseHalf;
        for (int i = 0; i < genView.wheelSteps; ++i)
        {
            const int phase = wheelStart + i;
            const auto clock = cycle.advance(phase);
            const auto c = spec.woggle == 0 ? engine::seq::GenChaos{}
                                            : engine::seq::woggleAt(spec, effLen, clock.sixteenth(), seed, starts);
            for (int part = 0; part < 4; ++part)
                if (engine::seq::cellHit(spec, cellHits(spec, effLen, c.hitDelta), effLen, spec.rotate + c.rotDelta,
                                         part, phase, clock, seed, starts, &wheelHalf))
                    genView.partMasks[static_cast<std::size_t>(part)] |= std::uint32_t{1} << i;
            if (engine::seq::cellHit(baseSpec, spec.hits, effLen, spec.rotate, spec.part, phase, clock, seed, starts,
                                     &baseHalf))
                genView.basePartMask |= std::uint32_t {1} << i;
        }

        // STORED and the write marks describe the edit. OUT describes notes after routing, conditions and probability.
        const auto run = engine::seq::GenClock::at(pos.runStart);
        engine::seq::RandomHalf outputHalf;
        for (int phase = 0; phase < genView.loopLength; ++phase)
        {
            const int s = genView.loopStart + phase;
            if (s < 0 || s >= base::kStepsPerPattern)
                continue;
            const auto su = static_cast<std::size_t>(s);
            const bool st = genView.stored[su];
            const auto clock = cycle.advance(phase);
            const auto d = engine::seq::decide(previewSpec, st, phase, span, clock, seed, starts, &outputHalf);
            const bool param = cells[su].trig == model::Trig::Param;
            const bool voiced = d.bare || (d.hit && spec.route != 1 && param);
            genView.param.set(su, param);
            genView.gated.set(su, st && ! d.play);
            genView.added.set(su, voiced);
            // Keep the edit marks even when the note is gated, conditional or loses its probability roll.
            const int index = phase - wheelStart;
            const bool onWheel = index >= 0 && index < genView.wheelSteps;
            const auto bit = onWheel ? std::uint32_t{1} << index : 0u;
            if (st)
                genView.wheelStored |= bit;
            if (! genView.frozen && st && ! d.play)
                genView.wheelGated |= bit;
            // WRITE STEPS still previews the edit. OUT follows the printed notes until MIDI FX is re-enabled.
            const bool generated = voiced && ! genView.frozen;
            const bool audible = genView.frozen ? st && ! param : d.play && (! param || voiced);
            if (! audible)
                continue;

            int condition = track.seq.condition;
            int chance = track.seq.probability;
            int repeats = cells[su].retrig != 0       ? cells[su].retrig
                          : generated && d.burst >= 2 ? d.burst
                                                      : track.seq.retriggerCount;
            // Locks for one step and track are contiguous. Find them once, only for a possible note.
            if (! pat.locks.empty())
            {
                const model::StepLock key {static_cast<std::uint8_t>(s), static_cast<std::uint8_t>(t)};
                auto it = std::lower_bound(pat.locks.begin(), pat.locks.end(), key, model::StepLock::before);
                for (; it != pat.locks.end() && it->step == s && it->track == t; ++it)
                {
                    if (it->slot == model::LockSlot::Condition)
                        condition = model::condition::fromLock(it->value);
                    else if (it->slot == model::LockSlot::Probability)
                        chance = static_cast<int>(std::lround(it->value));
                    else if (it->slot == model::LockSlot::RetriggerCount)
                        repeats = static_cast<int>(std::lround(it->value));
                }
            }
            if (condition != model::condition::kAlways)
            {
                const auto pass = pos.passAt(clock, genView.patternLength, pat.loops.conditionLength[ti]);
                if (! model::condition::plays(condition, pass))
                    continue;
            }
            const auto grid = own ? run.tick + clock.tick : engine::seq::GenClock{run.tick + clock.tick}.sixteenth();
            if (! engine::seq::Sequencer::chanceWins(seed, starts, grid, t, chance))
                continue;
            genView.output.set(su);
            genView.stepVel[su] =
                static_cast<std::uint8_t>(generated ? d.velocity : std::clamp<int>(cells[su].velocity, 1, 127));
            if (repeats > 1)
                genView.stepBurst[su] = static_cast<std::uint8_t>(std::min(repeats, 16));
            if (onWheel)
            {
                genView.wheelOut |= bit;
                genView.wheelVel[static_cast<std::size_t>(index)] = genView.stepVel[su];
                genView.wheelBurst[static_cast<std::size_t>(index)] = genView.stepBurst[su];
            }
        }
        return &genView;
    }

    // POLYMETER: the track's loop, RATE and RESET; an own-grid track's playhead walks its own loop.
    void fillLoop(const model::Pattern& pat, int t)
    {
        namespace tl = model::trackloop;
        const auto i = static_cast<std::size_t>(t);
        const auto loop = tl::effectiveLoop(view.length, pat.loops.start[i], pat.loops.length[i]);
        view.loopStart = loop.start;
        view.loopLength = loop.length;
        view.rate = static_cast<int>(pat.loops.rate[i]);
        view.reset = static_cast<int>(pat.loops.reset);
        if (view.playStep <= 0 || sh.ctx.engine == nullptr || ! tl::ownGrid(view.length, loop, pat.loops.rate[i]))
            return;
        const auto feed = sh.ctx.engine->feed();
        const auto g = tl::gridOf(view.length, loop.start, loop.length, pat.loops.rate[i], pat.loops.reset);
        double fraction = 0;
        view.playStep = tl::stepAt(g, pat.loops.reset, feed.heardPpq, feed.phaseOriginPpq, feed.patternStartPpq,
                                   &fraction) + 1;
        view.playFraction = static_cast<float>(fraction);
    }

    domain::TrackPattern at(int track) const noexcept
    {
        return {sh.scene(), sh.pattern(), track & (base::kTracks - 1)};
    }

    bool randomizeSlices(const gui::UiCommand& c)
    {
        const auto where = at(c.a);
        const auto& track = sh.project().scenes[static_cast<std::size_t>(where.scene)]
                                .tracks[static_cast<std::size_t>(where.track)];
        const std::uint32_t mask = c.c != 0 ? static_cast<std::uint32_t>(c.c) : 0xFFFFu;
        const auto steps = domain::barSteps(c.b, mask);
        const int n = domain::randomizeSlices(sh.bus(), where, steps, sliceCount(where.track, track));
        if (n == 0)
            return false;
        char text[48];
        std::snprintf(text, sizeof text, "Randomized %d slice%s", n, n == 1 ? "" : "s");
        sh.toast(text);
        return true;
    }

    bool confirmClear(const gui::UiCommand& c)
    {
        const auto where = at(c.a);
        const int bar = std::clamp(c.b, 0, base::kBarsPerPattern - 1);
        const std::uint32_t mask = c.c != 0 ? static_cast<std::uint32_t>(c.c) : 0xFFFFu;
        const auto steps = domain::barSteps(bar, mask);
        const auto& pat = sh.project().scenes[static_cast<std::size_t>(where.scene)]
                              .patterns[static_cast<std::size_t>(where.pattern)];
        const int n = domain::countTriggers(pat, where.track, steps);
        if (n == 0)
            return false;
        auto run = [this, where, steps] { domain::clearTriggers(sh.bus(), where, steps); };
        if (sh.ctx.host == nullptr) // no shell to ask (tests, the console): the question is answered CLEAR
        {
            run();
            return true;
        }
        gui::MessageRequest m;
        m.icon = gui::glyph::Kind::Caution;
        m.title = "CLEAR TRIGGERS";
        char line[96];
        std::snprintf(line, sizeof line, "Clear %d trigger%s on track %d, bar %d?", n, n == 1 ? "" : "s",
                      where.track + 1, bar + 1);
        m.lines.emplace_back(line);
        m.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"CLEAR", gui::ButtonStyle::Destructive}};
        m.defaultButton = 0; // CANCEL is the default of a destructive question
        m.onResult = [run](int button) {
            if (button == 1)
                run();
        };
        sh.ctx.host->showMessage(std::move(m));
        return true;
    }
};
} // namespace

void registerSequence(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<SequencePart>(sh);
    r.addView("sequence", [part] { return static_cast<const void*>(part->fill()); });
    r.addView("generate.controls", [part] { return static_cast<const void*>(part->controls()); });
    r.addView("generate", [part] { return static_cast<const void*>(part->fillGenerate()); });
    r.addCommand("seq.toggleStep", [part](const gui::UiCommand& c) {
        const auto where = part->at(c.a);
        const auto& pat = part->sh.project()
                              .scenes[static_cast<std::size_t>(where.scene)]
                              .patterns[static_cast<std::size_t>(where.pattern)];
        const auto t = static_cast<std::size_t>(where.track);
        const auto loop =
            model::trackloop::effectiveLoop(part->sh.playedSteps(pat.length), pat.loops.start[t], pat.loops.length[t]);
        const int step = c.b;
        if (step < loop.start || step >= loop.start + loop.length)
            return false;
        const int entry = part->sh.ctx.host != nullptr ? std::clamp(part->sh.ctx.host->state().stepEntry, 0, 2) : 0;
        const auto trig = entry == 1 ? model::Trig::Half : (entry == 2 ? model::Trig::Param : model::Trig::Full);
        domain::toggleStep(part->sh.bus(), where, step, trig);
        return true;
    });
    r.addCommand("seq.triggerType", [part](const gui::UiCommand& c) {
        if (auto* host = part->sh.ctx.host)
            host->state().stepEntry = std::clamp(c.a, 0, 2);
        return true;
    });
    r.addCommand("seq.shift", [part](const gui::UiCommand& c) {
        domain::shiftSteps(part->sh.bus(), part->at(c.a), c.b < 0 ? -1 : std::clamp(c.b, 0, base::kBarsPerPattern - 1), c.c,
                           part->sh.maxSteps());
        return true;
    });
    r.addCommand("seq.loop", [part](const gui::UiCommand& c) { // POLYMETER
        domain::setTrackLoop(part->sh.bus(), part->at(c.a), c.b, c.c, part->sh.maxSteps());
        return true;
    });
    r.addCommand("seq.rate", [part](const gui::UiCommand& c) {
        domain::setTrackRate(part->sh.bus(), part->at(c.a), model::trackloop::rateOf(c.b));
        return true;
    });
    r.addCommand("seq.reset", [part](const gui::UiCommand& c) {
        domain::setLoopReset(part->sh.bus(), part->at(0), model::trackloop::resetOf(c.b));
        return true;
    });
    r.addCommand("seq.confirmClear", [part](const gui::UiCommand& c) { return part->confirmClear(c); });
    r.addCommand("seq.randomizeSlices", [part](const gui::UiCommand& c) { return part->randomizeSlices(c); });
    r.addCommand("seq.quantize", [part](const gui::UiCommand& c) {
        const std::uint32_t mask = c.c != 0 ? static_cast<std::uint32_t>(c.c) : 0xFFFFu;
        domain::quantizeOffsets(part->sh.bus(), part->at(c.a), domain::barSteps(std::clamp(c.b, 0, base::kBarsPerPattern - 1), mask));
        return true;
    });
    // A module can affect two controls. Restore the plain rhythm as one undoable edit, keeping
    // the shared seed, clock settings, underlying Euclidean values and all programmed steps.
    r.addCommand("seq.gen.remove",
                 [part](const gui::UiCommand& c)
                 {
                     if (c.a < 0 || c.a >= base::kTracks || (c.b != 0 && c.b != 1))
                         return false;
                     const bool zularic = c.b == 0;
                     const auto scope = base::Scope::ofTrack(base::SceneIndex{part->sh.scene()}, base::TrackIndex{c.a});
                     auto change = std::make_unique<edit::CommandGroup>(zularic ? "REMOVE ZULARIC" : "REMOVE WOGGLE");
                     for (const auto id : {zularic ? params::ParamId::SeqGenCell : params::ParamId::SeqGenWoggle,
                                           zularic ? params::ParamId::SeqGenPart : params::ParamId::SeqGenBurst})
                         change->add(std::make_unique<edit::SetParam>(id, scope, 0.0, edit::Coalesce::No));
                     return part->sh.bus().execute(std::move(change));
                 });
    r.addCommand("seq.gen.print", [part](const gui::UiCommand& c) {
        const auto where = part->at(c.a);
        const auto& gen = part->sh.project().scenes[static_cast<std::size_t>(where.scene)]
                              .tracks[static_cast<std::size_t>(where.track)].seq.gen;
        if (! gen.enabled)
        {
            part->sh.toast("Turn GENERATE on");
            return false;
        }
        const int n = domain::writeGenerative(part->sh.bus(), where, part->position(), part->sh.maxSteps());
        if (n <= 0)
        {
            part->sh.toast("Steps already match");
            return false;
        }
        char text[48];
        std::snprintf(text, sizeof text, "Wrote %d step%s", n, n == 1 ? "" : "s");
        part->sh.toast(text);
        return true;
    });
}
} // namespace app::track
