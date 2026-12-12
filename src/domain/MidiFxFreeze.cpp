// FREEZE TO PATTERN (ported from tristantinus's SP-16 APP, its own design; the grid fit is this sequencer's): see
// MidiFxFreeze.h.
#include "domain/MidiFxFreeze.h"

#include "base/rt/RealtimeContract.h"
#include "domain/Arrangement.h"
#include "domain/EngineSync.h"
#include "domain/MidiFxEdits.h"
#include "domain/SceneOps.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/seq/FollowCore.h"
#include "engine/seq/Generative.h"
#include "model/BarMode.h"
#include "model/MusicTime.h"
#include "model/StepCondition.h"
#include "model/TrackLoop.h"
#include "params/MidiFx.h"
#include "params/Params.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numeric>
#include <vector>

namespace domain::midifx
{
namespace
{
namespace fxp = params::midifx;
namespace eb = engine::bridge;
using engine::Engine;

constexpr int kMaxSteps = base::kStepsPerPattern; // the longest frozen pattern
constexpr double kWarmSteps = 256.0;              // warm-up target before alignment to whole cycles
constexpr double kWarmSeconds = 40.0;
constexpr int kSettleBlocks = 16;                 // as domain/Render: the project's messages are in before PLAY
constexpr int kCollectBlocks = 8;
constexpr double kTwinSamples = 2.0;   // a note's twin one period later
constexpr double kQuietSamples = 4.0;  // no note this near the cut
constexpr double kCutStep = 1.0 / 96;  // the cut's search step …
constexpr double kCutRange = 0.5;      // … within half a step of the pass boundary
constexpr double kChordSteps = 1.0 / 48; // one OFFSET unit
constexpr int kChordVelocity = 2;
constexpr double kChordLength = 0.25;
constexpr double kOffsetsPerStep = model::musictime::kOffsetsPerStep;
constexpr int kMaxOffset = model::musictime::kMaxOffset; // a step's OFFSET (model::StepCell::offset)
constexpr double kWrapSteps = 0.5 / kOffsetsPerStep;     // nearer the loop's end than half an OFFSET unit: step 1
constexpr double kMinLength = 0.25, kMaxLength = 64.0; // midi.length's range, steps
constexpr int kMaxNote = 119;                     // midi.note's range
constexpr int kChordMax = base::kMidiNotesPerStep;

struct Note
{
    double at = 0; // steps
    int key = 0, vel = 0;
    double len = 0; // steps
    int condition = model::condition::kAlways;
};

struct Chord
{
    double x = 0; // steps from the frozen pattern's start
    int vel = 0;
    double len = 0;
    std::array<int, kChordMax> keys {};
    int n = 0;
    int step = -1, offset = 0;
    int condition = model::condition::kAlways;
    bool has(int key) const noexcept { return std::find(keys.begin(), keys.begin() + n, key) != keys.begin() + n; }
};

std::size_t at(int i) noexcept { return static_cast<std::size_t>(i); }

double tempoOf(const model::Project& p, int scene) noexcept
{
    const auto& s = p.scenes[at(scene)];
    return s.bpm && *s.bpm >= arrangement::kMinBpm ? *s.bpm : p.settings.tempo;
}

bool activeChain(const model::Track& t) noexcept
{
    return std::any_of(t.midiFx.begin(), t.midiFx.end(),
                       [](const model::MidiFxSlot& s) { return fxp::def(s.type) != nullptr && ! s.bypass; });
}

bool hasSteps(const model::Pattern& p, int track) noexcept
{
    const auto& col = p.cells[at(track)];
    const int len = std::clamp(p.length, 1, kMaxSteps);
    for (int s = 0; s < len; ++s)
        if (col[at(s)].trig == model::Trig::Full || col[at(s)].trig == model::Trig::Half)
            return true;
    return false;
}

bool emptyPattern(const model::Pattern& p) noexcept
{
    return ! scenes::hasContent(p) && p.locks.empty();
}

// A track can already be part of a longer FREEZE. Its conditions count the original, shorter passes.
// Only the effective conditions in the played loop matter. An ALWAYS lock overrides the track default.
struct Conditions
{
    int length = 0; // steps per condition pass, zero for an unconditional track
    int cycle = 1;  // complete pattern passes before all recurring conditions return to their initial phase
    bool first = false; // capture the opening separately for 1ST and !1ST
    bool recurring = false; // a track made entirely of 1ST hits needs no later grid alignment
};

Conditions conditionsOf(const model::Pattern& pat, const model::Track& tr, int track, int length)
{
    namespace cond = model::condition;
    namespace tl = model::trackloop;
    const auto i = at(track);
    const auto grid = tl::gridOf(length, pat.loops.start[i], pat.loops.length[i], pat.loops.rate[i], pat.loops.reset);
    const int reachable = grid.points > 0 && grid.points < grid.length ? static_cast<int>(grid.points) : grid.length;
    const int passes = tl::conditionPasses(length, pat.loops.conditionLength[i]);
    const bool generated = tr.seq.gen.enabled && ! pat.generatorFrozen(i) && tr.seq.gen.route != model::GenRoute::Gate;
    Conditions result;
    for (int s = grid.start; s < grid.start + reachable; ++s)
    {
        if (pat.cells[i][at(s)].empty() && ! generated)
            continue;
        const auto* lock = pat.lock(s, track, model::LockSlot::Condition);
        const int value = lock ? cond::fromLock(lock->value) : cond::checked(tr.seq.condition);
        const auto* chance = pat.lock(s, track, model::LockSlot::Probability);
        if (chance ? chance->value < 0.5 : tr.seq.probability <= 0)
            continue;
        if (value != cond::kFirst)
            result.recurring = true;
        if (value == cond::kAlways)
            continue;
        result.length = length / passes;
        const int period = cond::kPhases[at(value)].period;
        // One pattern pass advances 'passes' positions. Divide out shared factors before combining cycles.
        if (period > 0)
            result.cycle = std::lcm(result.cycle, period / std::gcd(period, passes));
        else
            result.first = true;
    }
    return result;
}

// A conditional event on an independent loop needs both its pass and its grid position to line up.
// Integer ticks represent triplets exactly. A reset can interrupt the loop before it wraps.
int captureCycle(const Conditions& conditions, const model::TrackLoops& loops, int track, int length, int swing)
{
    namespace tl = model::trackloop;
    using engine::seq::GenClock;
    const auto i = at(track);
    const auto g = tl::gridOf(length, loops.start[i], loops.length[i], loops.rate[i], loops.reset);
    if (conditions.length == 0 || ! conditions.recurring || ! tl::ownGrid(length, {g.start, g.length}, loops.rate[i]))
        return conditions.cycle;
    const int points = swing > 0 && g.swings ? std::lcm(g.length, 2) : g.length;
    const int loop = points * GenClock::at(0, g.step).stride;
    const int reset = static_cast<int>(GenClock::at(g.period).tick);
    const int ticks = reset == 0 || reset % loop == 0 ? loop : reset;
    const int gridPasses = ticks / std::gcd(ticks, length * GenClock::kTicks);
    return std::lcm(conditions.cycle, gridPasses);
}

// Whether an own-grid track plays otherwise when its loop starts again with every pass of `length` steps (RESET
// PATTERN) than when it runs on through the passes: not when a pass holds a whole number of its loops (on whole grid
// steps) and, swung, an even number of grid points (the swing falls on the odd ones, counted from the segment's start).
bool restartMatters(int length, model::trackloop::Loop loop, model::TrackRate rate, double swing) noexcept
{
    namespace tl = model::trackloop;
    const double points = length * model::musictime::kQuartersPerStep / tl::quartersPerStep(rate);
    const auto whole = std::llround(points);
    if (std::abs(points - static_cast<double>(whole)) > 1e-9)
        return true; // a partial last grid step is cut short
    return whole % loop.length != 0 || (swing > 0.0 && ! tl::triplet(rate) && whole % 2 != 0);
}

// The target holds `passes` passes of the source (`length` steps each) as one (MidiFxFreeze.h "Longer").
void keepPasses(model::Pattern& np, const model::Pattern& src, const model::Scene& sc, int target, int track,
                int length, int passes, double swing, FreezeReport& r)
{
    namespace tl = model::trackloop;
    const auto steps = [&src, length](int t) { // what the source plays of the track: its steps within its length
        const auto& col = src.cells[static_cast<std::size_t>(t)];
        return std::any_of(col.begin(), col.begin() + length, [](const model::StepCell& c) { return ! c.empty(); });
    };
    if (src.loops.reset == model::PhaseReset::Pattern)
    {
        int own = 0; // the other tracks with a loop or RATE of their own that the restart with every pass changes
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto i = static_cast<std::size_t>(t);
            const auto loop = tl::effectiveLoop(length, src.loops.start[i], src.loops.length[i]);
            if (t != track && steps(t) && tl::ownGrid(length, loop, src.loops.rate[i]) &&
                restartMatters(length, loop, src.loops.rate[i], swing))
                ++own;
        }
        if (own > 0 && (length == 16 || length == 32)) // lint-ok: steps in 1 and 2 bars
        {
            np.loops.reset = length == 16 ? model::PhaseReset::Bar1 : model::PhaseReset::Bars2; // lint-ok: steps
            r.resetBars = length / 16;                                                          // lint-ok: steps per bar
        }
        else
            r.loopsLonger = own;
    }
    const auto keep = [&r, passes](model::FollowRule& rule) {
        if (! rule.on())
            return;
        if (rule.count % passes == 0)
        {
            rule.count = static_cast<std::uint8_t>(rule.count / passes);
            ++r.followScaled;
        }
        else
            ++r.followLonger;
    };
    const int scaled = r.followScaled;
    keep(np.follow);
    r.followChain = r.followScaled > scaled;
    for (auto& rule : np.trackFollow)
        keep(rule);
    // A track rule that moves a track onto another pattern's steps hands the track to that pattern's rule for it, which
    // counts the passes of the pattern playing (FollowPlayer): the longer ones now, and it is the other pattern's own.
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto i = static_cast<std::size_t>(t);
        const auto ruleOf = [&](int k) {
            auto rule = model::normalisedRule(k == target ? np.trackFollow[i] : sc.patterns[at(k)].trackFollow[i]);
            return rule.action == model::FollowAction::Stop ? model::FollowRule {} : rule; // a track has no STOP
        };
        std::uint16_t used = 0; // the patterns with steps on the track (the engine's tracksWithSteps)
        for (int k = 0; k < base::kPatterns; ++k)
            if (hasSteps(k == target ? np : sc.patterns[at(k)], t))
                used = static_cast<std::uint16_t>(used | 1u << k);
        auto seen = static_cast<std::uint16_t>(1u << target), todo = seen;
        while (todo != 0)
        {
            const int k = std::countr_zero(static_cast<unsigned>(todo));
            todo = static_cast<std::uint16_t>(todo & (todo - 1));
            const auto rule = ruleOf(k);
            if (! rule.on())
                continue;
            namespace follow = engine::seq::follow;
            std::uint16_t next = 0;
            if (rule.action == model::FollowAction::Random || rule.action == model::FollowAction::Other)
                next = rule.action == model::FollowAction::Other ? static_cast<std::uint16_t>(used & ~(1u << k)) : used;
            else
            {
                follow::Rng none;
                if (const int g = follow::pick(rule, follow::single(k), used, none); g >= 0)
                    next = static_cast<std::uint16_t>(1u << g);
            }
            for (std::uint16_t m = next & ~seen; m != 0; m = static_cast<std::uint16_t>(m & (m - 1)))
            {
                const int g = std::countr_zero(static_cast<unsigned>(m));
                seen = static_cast<std::uint16_t>(seen | 1u << g);
                todo = static_cast<std::uint16_t>(todo | 1u << g);
                if (ruleOf(g).on())
                    ++r.followLonger;
            }
        }
    }
    // The scene's rule counts plays, or bars decided at pass ends: at the longer pass's ends now. The scene's bar count
    // goes on from the patterns played before (FollowPlayer), so some start makes it fire at another pass end.
    if (sc.follow.on())
        ++r.followLonger;
    bool others = false;
    for (int t = 0; t < base::kTracks && ! others; ++t)
        others = t != track && steps(t);
    r.swingParity = swing > 0.0 && length % 2 != 0 && others;
    // Another track's MIDI FX SWING swings on the pattern's position: its pair of grid units (1, 2 or 4 steps) and
    // LAID BACK's beats 2 and 4 (every 8 steps) can fall elsewhere in later passes when the length is no multiple of
    // them (the slot's period, not each note: a note that never falls where the swing moves it is reported too).
    for (int t = 0; t < base::kTracks && ! r.midiFxSwing; ++t)
    {
        const auto i = static_cast<std::size_t>(t);
        const auto type = sc.tracks[i].type;
        if (t == track || ! steps(t) || src.midiFxOff[i] ||
            (type != model::TrackType::Midi && type != model::TrackType::As1 && type != model::TrackType::Plugin))
            continue;
        for (const auto& s : sc.tracks[i].midiFx)
        {
            if (s.type != static_cast<int>(fxp::Type::Swing) || s.bypass)
                continue;
            const auto value = [&s](int k) { return fxp::clampValue(fxp::Type::Swing, k, s.values[at(k)]); };
            const int grid = value(fxp::swing::Grid), pair = grid == 0 ? 1 : grid == 2 ? 4 : 2; // lint-ok: steps
            if ((value(fxp::swing::Amount) > 50 && length % pair != 0) ||                     // lint-ok: SWING 50 %
                (value(fxp::swing::Groove) == 1 && length % 8 != 0))                          // lint-ok: LAID BACK
                r.midiFxSwing = true;
        }
    }
}

// What the render heard of the track's chain.
struct Heard
{
    std::vector<Note> notes; // from one step before the warm-up's end
    std::vector<Note> opening; // from PLAY, only when a condition distinguishes the first pass
    double sps = 1;          // samples per step
    double swing = 0;        // the sequencer's swing, steps
    int transpose = 0;       // the track's TRANSPOSE (the router adds it to every step)
};

// The project as the render plays it: the scene's other tracks silent, no audio FX (nothing the chain hears changes),
// and no FOLLOW ACTIONS: the pattern plays on loop, the track on its own steps.
std::unique_ptr<model::Project> prepared(const model::Project& source, int scene, int pattern, int track)
{
    auto p = std::make_unique<model::Project>(source);
    p->settings.currentScene = scene;
    p->settings.currentPattern = pattern;
    p->settings.playArrangement = false;
    p->settings.tempo = tempoOf(source, scene);
    auto& sc = p->scenes[at(scene)];
    sc.follow = {};
    for (auto& pat : sc.patterns)
    {
        pat.follow = {};
        pat.trackFollow = {};
    }
    sc.sendFx.type = model::EffectType::Off;
    sc.masterFx.type = model::EffectType::Off;
    for (int t = 0; t < base::kTracks; ++t)
    {
        auto& tr = sc.tracks[at(t)];
        for (auto& fx : tr.insertFx)
            fx.type = model::EffectType::Off;
        tr.mute = tr.solo = false;
        auto& pat = sc.patterns[at(pattern)];
        pat.trackMutes[at(t)] = pat.trackSolos[at(t)] = false;
        if (t == track)
            continue;
        tr.midiFx = {};
        pat.cells[at(t)] = {};
        std::erase_if(pat.locks, [t](const model::StepLock& l) { return l.track == t; });
    }
    return p;
}

Heard render(const model::Project& source, int scene, int pattern, int track, double warm, double span, int openingSteps)
{
    Heard h;
    const auto project = prepared(source, scene, pattern, track);
    auto engine = std::make_unique<Engine>();
    engine->prepare(engine::EngineConfig {});
    auto bridge = std::make_unique<eb::EngineBridge>(*engine);
    auto sync = std::make_unique<EngineSync>(*bridge, engine->fx());
    sync->installProject(*project);
    eb::SwitchMsg m;
    m.op = eb::SwitchOp::Request;
    m.scene = static_cast<std::uint8_t>(scene);
    m.pattern = static_cast<std::uint8_t>(pattern);
    bridge->post(m);

    std::vector<std::vector<float>> bufs(engine::kDirectFirst, std::vector<float>(engine::kBlockFrames, 0.0f));
    std::vector<float> silence(engine::kBlockFrames, 0.0f);
    std::array<float*, engine::kDirectFirst> out{};
    std::array<const float*, Engine::kInputs> in {};
    for (int c = 0; c < engine::kDirectFirst; ++c)
        out[at(c)] = bufs[at(c)].data();
    in.fill(silence.data());
    auto block = [&] {
        engine::AudioIO io;
        io.in = in.data();
        io.numIn = Engine::kInputs;
        io.out = out.data();
        io.numOut = engine::kDirectFirst;
        io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        engine->process(io);
    };
    for (int k = 0; k < kSettleBlocks; ++k)
    {
        block();
        bridge->collect();
    }
    bridge->transport(engine::TransportCmd::Play);
    h.sps = engine->sampleRate() * 15.0 / std::max(project->settings.tempo, 1.0); // a step = a 1/16 = 15/bpm s
    const double end = warm + span;
    std::int64_t frame = 0, t0 = -1;
    for (std::int64_t k = 0;; ++k)
    {
        block();
        if (k % kCollectBlocks == 0)
            bridge->collect();
        if (t0 < 0 && engine->transport().playing())
            t0 = frame; // the first block PLAY ran in: step 1 of the first pass at its first frame
        if (t0 < 0 && k > kSettleBlocks)
            break; // never started
        if (t0 >= 0)
            for (const auto& ev : engine->midiFx().outputs())
            {
                if (ev.track != track || ev.kind != engine::notes::mfx::On)
                    continue;
                const double x = static_cast<double>(frame + ev.off - t0) / h.sps;
                const Note note {x, ev.key, ev.vel, ev.len > 0 ? ev.len / h.sps : kMinLength};
                if (x >= warm - 1.0)
                    h.notes.push_back(note);
                if (x < openingSteps)
                    h.opening.push_back(note);
            }
        frame += engine::kBlockFrames;
        if (t0 >= 0 && static_cast<double>(frame - t0) / h.sps >= end + 1.0)
            break;
    }
    h.swing = static_cast<double>(engine->sequencer().swing());
    h.transpose = engine->router().settings(scene, track).transpose;
    sync.reset();
    bridge.reset();
    engine.reset();
    return h;
}

// The cut nearest the pass boundary with no note within kQuietSamples of it (pass-relative), else the boundary.
double quietCut(const std::vector<Note>& notes, double passSteps, double quiet)
{
    auto clear = [&](double cut) {
        for (const auto& n : notes)
        {
            double r = std::fmod(n.at - cut, passSteps);
            if (r < 0)
                r += passSteps;
            if (r < quiet || r > passSteps - quiet)
                return false;
        }
        return true;
    };
    for (double d = 0; d <= kCutRange; d += kCutStep)
    {
        if (clear(d))
            return d;
        if (d > 0 && clear(-d))
            return -d;
    }
    return 0.0;
}

// The notes in [lo, hi).
std::vector<Note> window(const std::vector<Note>& notes, double lo, double hi)
{
    std::vector<Note> w;
    for (const auto& n : notes)
        if (n.at >= lo && n.at < hi)
            w.push_back(n);
    return w;
}

// Every note in one window has a twin in the other, and nothing else is there.
bool sameNotes(const std::vector<Note>& a, const std::vector<Note>& b, double distance, double tol)
{
    if (a.size() != b.size())
        return false;
    std::vector<bool> used(b.size(), false);
    for (const auto& n : a)
    {
        bool found = false;
        for (std::size_t j = 0; j < b.size() && ! found; ++j)
            if (! used[j] && b[j].key == n.key && b[j].vel == n.vel && std::abs(b[j].at - n.at - distance) <= tol &&
                std::abs(b[j].len - n.len) <= tol)
                used[j] = found = true;
        if (! found)
            return false;
    }
    return true;
}

bool repeatsAfter(const std::vector<Note>& notes, double lo, double period, double tol)
{
    return sameNotes(window(notes, lo, lo + period), window(notes, lo + period, lo + 2 * period), period, tol);
}

// Include delayed 1ST hits (or missing !1ST echoes) that cross a loop boundary. Extend by whole
// repeats so the recurring take still starts at the right phase after the opening.
int openingPasses(const Heard& heard, double warm, int length, int period, int capacity)
{
    int passes = period;
    // Examine one more repeat than fits. If the opening still differs there, the target would lose notes.
    for (int k = period; k <= capacity; k += period)
    {
        const double start = k * length - kWrapSteps;
        const double end = start + period * length;
        if (! sameNotes(window(heard.opening, start, end), window(heard.notes, warm + start, warm + end),
                         warm, kTwinSamples / heard.sps))
            passes = k + period;
    }
    return passes;
}

double gridOf(int step, double swing) noexcept
{
    return step + ((step & 1) != 0 ? swing : 0.0);
}

// A chord on step `s`: its OFFSET there, false when the step's OFFSET range does not reach it.
bool offsetAt(double x, int s, double swing, int& offset, double& error) noexcept
{
    const double d = x - gridOf(s, swing);
    const int o = static_cast<int>(std::lround(d * kOffsetsPerStep));
    if (std::abs(o) > kMaxOffset || (s == 0 && o < 0))
        return false;
    offset = o;
    error = std::abs(d);
    return true;
}

// Pair the opening with the warmed loop before fitting either one. Nearby notes that need different
// conditions can then use neighbouring steps and their offsets. Every shared note plays unconditionally.
void combineOpening(std::vector<Note>& notes, const Heard& heard, int openingSteps, int steps, bool repeats)
{
    namespace cond = model::condition;
    const double tolerance = kTwinSamples / heard.sps;
    for (auto& n : notes)
    {
        if (n.at > steps - kWrapSteps)
            n.at -= steps;
        if (n.at < openingSteps - kWrapSteps)
            n.condition = cond::kExceptFirst;
    }
    for (auto first : heard.opening)
    {
        if (first.at >= openingSteps - kWrapSteps)
            continue;
        auto twin = std::find_if(notes.begin(), notes.end(), [&](const Note& n) {
            return n.condition == cond::kExceptFirst && n.key == first.key && std::abs(n.at - first.at) <= tolerance &&
                   (! repeats || (n.vel == first.vel && std::abs(n.len - first.len) <= tolerance));
        });
        if (twin != notes.end())
            twin->condition = cond::kAlways;
        else
        {
            first.condition = cond::kFirst;
            notes.push_back(first);
        }
    }
}

// Groups the notes into chords and fits them to the steps (see the header). Counts into r.
std::vector<Chord> fit(std::vector<Note> notes, int steps, double swing, int chordMax, FreezeReport& r)
{
    for (auto& n : notes) // a hair before the loop's end: step 1, OFFSET 0 (further: the last step's, up to +47)
        if (n.at > steps - kWrapSteps)
            n.at -= steps;
    std::sort(notes.begin(), notes.end(), [](const Note& a, const Note& b) {
        return a.at != b.at ? a.at < b.at : a.key < b.key;
    });
    std::vector<bool> taken(notes.size(), false);
    std::vector<Chord> chords;
    for (std::size_t i = 0; i < notes.size(); ++i)
    {
        if (taken[i])
            continue;
        Chord c;
        c.condition = notes[i].condition;
        c.x = notes[i].at;
        c.vel = notes[i].vel;
        c.len = notes[i].len;
        c.keys[0] = notes[i].key;
        c.n = 1;
        taken[i] = true;
        for (std::size_t j = i + 1; j < notes.size() && notes[j].at - c.x <= kChordSteps; ++j)
        {
            if (taken[j] || notes[j].condition != c.condition)
                continue;
            if (c.has(notes[j].key)) // the same key twice at once: one note, the louder (and longer) one
            {
                taken[j] = true;
                ++r.merged;
                if (c.n == 1)
                {
                    c.vel = std::max(c.vel, notes[j].vel);
                    c.len = std::max(c.len, notes[j].len);
                }
            }
            else if (c.n < chordMax && std::abs(notes[j].vel - c.vel) <= kChordVelocity &&
                     std::abs(notes[j].len - c.len) <= kChordLength)
            {
                taken[j] = true;
                c.keys[at(c.n++)] = notes[j].key;
            }
        }
        chords.push_back(c);
    }
    // The chords take steps in their order: as many as fit, then the least distance from the notes in all. A table
    // over (chords placed or left, steps passed); the step OFFSET ranges move with the steps, so keeping the order
    // loses no fit.
    constexpr double kLeftOut = 1e6;
    const std::size_t nc = chords.size(), ns = at(steps), w = ns + 1;
    std::vector<double> cost((nc + 1) * w, std::numeric_limits<double>::infinity());
    std::vector<std::uint8_t> how((nc + 1) * w, 0); // 1 step passed, 2 chord left out, 3 chord on the step
    if (cost.empty() || how.empty())
        return {};
    cost.front() = 0.0;
    for (std::size_t i = 0; i <= nc; ++i)
        for (std::size_t j = 0; j <= ns; ++j)
        {
            const double v = cost[i * w + j];
            if (! std::isfinite(v))
                continue;
            auto relax = [&](std::size_t to, double c, std::uint8_t h) {
                if (c < cost[to])
                {
                    cost[to] = c;
                    how[to] = h;
                }
            };
            if (j < ns)
                relax(i * w + j + 1, v, 1);
            if (i < nc)
                relax((i + 1) * w + j, v + kLeftOut, 2);
            int o = 0;
            double e = 0.0;
            if (i < nc && j < ns && offsetAt(chords[i].x, static_cast<int>(j), swing, o, e))
                relax((i + 1) * w + j + 1, v + e, 3);
        }
    std::vector<std::size_t> unfit;
    for (std::size_t i = nc, j = ns; i > 0 || j > 0;)
    {
        const auto h = how[i * w + j];
        if (h == 1)
            --j;
        else if (h == 2)
            unfit.push_back(--i);
        else
        {
            auto& c = chords[--i];
            c.step = static_cast<int>(--j);
            double e = 0.0;
            offsetAt(c.x, c.step, swing, c.offset, e);
        }
    }
    // One chord has one condition. Moving a note across conditions would change when it sounds.
    if (! unfit.empty() && std::any_of(chords.begin(), chords.end(), [&](const Chord& c) {
            return c.condition != chords.front().condition;
        }))
        return {};
    // What does not fit joins the nearest placed chord (on the loop's circle); its key already there: dropped.
    for (const auto ci : unfit)
    {
        auto& c = chords[ci];
        Chord* near = nullptr;
        double nearest = 1e9;
        for (auto& o : chords)
        {
            if (o.step < 0)
                continue;
            double d = std::abs(c.x - (gridOf(o.step, swing) + o.offset / kOffsetsPerStep));
            d = std::min(d, steps - d);
            if (d < nearest)
            {
                nearest = d;
                near = &o;
            }
        }
        for (int k = 0; k < c.n; ++k)
        {
            const int key = c.keys[at(k)];
            if (near != nullptr && ! near->has(key) && near->n < chordMax)
            {
                near->keys[at(near->n++)] = key;
                ++r.moved;
            }
            else
                ++r.dropped;
        }
    }
    std::erase_if(chords, [](const Chord& c) { return c.step < 0; });
    return chords;
}

void lock(model::Pattern& p, int step, int track, model::LockSlot slot, double value)
{
    p.setLock(model::StepLock {static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(track), slot, value,
                               model::LockChange::Revert});
}

// A motion lane of a `length`-step pattern laid over `passes` passes of it, so that it plays in each as in the source
// (the engine holds a lane before its first and after its last point, linear between; Enum / Bool lanes step): its
// points in every pass and, at each pass end, the value that pass ends with, then the one the next starts with (a hold,
// then the jump). Points at or past `length` (a pattern shortened after recording) bend only the last pass's end; the
// other passes end on the value they give there (rounded to the parameter's steps).
void repeatLane(model::MotionLane& lane, int length, int passes)
{
    std::vector<model::MotionPoint> src; // what plays: finite points, sorted as the engine sorts them
    for (const auto& pt : lane.points)
        if (std::isfinite(pt.position) && std::isfinite(pt.value))
            src.push_back(pt);
    if (src.empty() || passes < 2 || length < 1)
        return;
    std::stable_sort(src.begin(), src.end(), [](const auto& a, const auto& b) { return a.position < b.position; });
    const auto* spec = params::find(lane.param);
    const bool stepped = spec != nullptr && (spec->type == params::ParamType::Enum || spec->type == params::ParamType::Bool);
    const auto len = static_cast<double>(length);
    const auto past = std::find_if(src.begin(), src.end(), [len](const auto& pt) { return pt.position >= len; });
    const double start = src.front().value;
    double end = start; // no point before the end: the first one's value, held
    if (past != src.begin())
    {
        const auto& a = *(past - 1);
        end = a.value;
        if (past != src.end() && ! stepped && past->position > a.position)
            end = a.value + (past->value - a.value) * (len - a.position) / (past->position - a.position);
    }
    std::vector<model::MotionPoint> out;
    out.reserve(lane.points.size() * static_cast<std::size_t>(passes) + 2 * static_cast<std::size_t>(passes));
    for (int k = 0; k < passes; ++k)
    {
        const double base = k * len;
        const bool last = k == passes - 1;
        for (auto pt : lane.points)
            if (last || pt.position < len)
            {
                pt.position += base;
                out.push_back(std::move(pt));
            }
        if (! last)
        {
            out.push_back({base + len, end, {}});
            out.push_back({base + len, start, {}});
        }
    }
    lane.points = std::move(out);
}
} // namespace

Freeze freezeToPattern(const model::Project& project, int scene, int pattern, int track, bool replace, int maxSteps)
{
    // BAR MODE: what plays is what freezes, so a copy whose patterns are cut to the mode's length stands in for the
    // project (the edits below are values: nothing refers to the copy once the command is made).
    std::unique_ptr<model::Project> capped;
    if (maxSteps < base::kStepsPerPattern)
    {
        capped = std::make_unique<model::Project>(project);
        model::capLengths(*capped, maxSteps);
    }
    const model::Project& p = capped ? *capped : project;
    Freeze f;
    if (scene < 0 || scene >= base::kScenes || pattern < 0 || pattern >= base::kPatterns || track < 0 ||
        track >= base::kTracks)
    {
        f.why = "NOTHING TO FREEZE";
        return f;
    }
    const auto& sc = p.scenes[at(scene)];
    const auto& tr = sc.tracks[at(track)];
    const auto& src = sc.patterns[at(pattern)];
    if (tr.type != model::TrackType::Midi && tr.type != model::TrackType::As1)
    {
        f.why = "MIDI / EXTERNAL SYNTH TRACKS ONLY";
        return f;
    }
    if (! activeChain(tr))
    {
        f.why = "NO MIDI FX ON THIS TRACK";
        return f;
    }
    if (src.midiFxOff[at(track)])
    {
        f.why = "THIS PATTERN'S MIDI FX ARE OFF";
        return f;
    }
    if (! hasSteps(src, track) && (! tr.seq.gen.enabled || tr.seq.gen.route == model::GenRoute::Gate))
    {
        f.why = "NO STEPS ON THIS TRACK";
        return f;
    }
    int target = replace ? pattern : -1;
    for (int k = 1; k < base::kPatterns && target < 0; ++k)
        if (const int q = (pattern + k) % base::kPatterns; emptyPattern(sc.patterns[at(q)]))
            target = q;
    if (target < 0)
    {
        f.why = "NO EMPTY PATTERN IN THIS SCENE";
        f.noEmptyPattern = true;
        return f;
    }

    const int length = std::clamp(src.length, 1, kMaxSteps);
    // Identical early passes (even two silent ones) cannot establish a period before a later fill.
    // Keep the usual four bars for a take, extending only to fit a whole condition cycle when needed.
    const auto conditions = conditionsOf(src, tr, track, length);
    const int cycle = captureCycle(conditions, src.loops, track, length, p.settings.swing);
    const int capacity = std::clamp(maxSteps, 1, kMaxSteps) / length;
    if (cycle > capacity)
    {
        f.why = "CONDITION CYCLE EXCEEDS PATTERN LENGTH LIMIT";
        return f;
    }
    constexpr int kCaptureSteps = 4 * base::kStepsPerBar;
    // A non-repeating take must end on a cycle boundary too, even with probability or random FX.
    const int take = std::min(capacity, kCaptureSteps / length);
    const int maxPasses = std::max(1, take / cycle) * cycle;
    const double bpm = tempoOf(p, scene);
    const double warmLimit = std::min(kWarmSteps, kWarmSeconds * bpm / 15.0);
    // Start the take at the same phase as PLAY. Keep at least one cycle for the chain's tails.
    const int warmPasses = static_cast<int>(std::ceil(warmLimit / length));
    // A 1ST echo can outlast the usual four-bar take. Compare the opening through the BAR MODE
    // limit plus one possible repeat with a later, phase-aligned section of the same render.
    const int openingPassesNeeded = conditions.first ? capacity + maxPasses : 0;
    const int warmCycles = std::max({1, warmPasses / cycle, (openingPassesNeeded + cycle - 1) / cycle});
    const double warm = static_cast<double>(warmCycles * cycle) * length;
    const int openingSteps = openingPassesNeeded * length;
    const int span = std::max(2 * maxPasses * length, openingSteps);
    const auto heard = render(p, scene, pattern, track, warm, span + 1.0, openingSteps);

    // The period, and the window cut where no note is near.
    const double cut = quietCut(heard.notes, length, kQuietSamples / heard.sps);
    int passes = 0;
    for (int k = cycle; k <= maxPasses && passes == 0; k += cycle)
        if (repeatsAfter(heard.notes, warm + cut, static_cast<double>(k) * length, kTwinSamples / heard.sps))
            passes = k;
    f.report.repeats = passes > 0;
    if (passes == 0)
        passes = maxPasses;
    else if (conditions.first)
    {
        passes = openingPasses(heard, warm, length, passes, capacity);
        if (passes > capacity)
        {
            f.why = "FIRST PASS TAIL EXCEEDS PATTERN LENGTH LIMIT";
            return f;
        }
    }
    const int steps = passes * length;
    auto notes = window(heard.notes, warm + cut, warm + cut + steps);
    for (auto& n : notes)
    {
        n.at -= warm;
        if (n.at < 0)
            n.at += steps;
        else if (n.at >= steps)
            n.at -= steps;
    }
    const bool as1 = tr.usesAs1();
    if (conditions.first)
    {
        // With random output, only the first source pass has special rules. Keep the existing
        // take everywhere else so two independent rolls cannot create spurious 1ST locks.
        combineOpening(notes, heard, f.report.repeats ? steps : conditions.length, steps, f.report.repeats);
    }
    if (notes.empty())
    {
        f.why = "THE MIDI FX PLAY NO NOTES";
        return f;
    }
    auto chords = fit(std::move(notes), steps, heard.swing, as1 ? 1 : kChordMax, f.report);
    if (chords.empty())
    {
        f.why = "FIRST AND LATER NOTES DO NOT FIT THE GRID";
        return f;
    }

    // The target: the source with the track's column replaced (the other tracks' repeated over the passes).
    auto np = std::make_unique<model::Pattern>(src);
    np->length = std::max(steps, src.length);
    if (steps > length)
        for (int t = 0; t < base::kTracks; ++t)
        {
            if (t == track)
                continue;
            // A pattern made shorter keeps what its later steps held (Performer::setPatternLength): those steps are
            // the source's repeated now, and a loop that did not fit it (so played it whole) plays this one whole.
            std::erase_if(np->locks, [t, length, steps](const model::StepLock& l) {
                return l.track == t && l.step >= length && l.step < steps;
            });
            // Keep the source's pass boundaries, including on tracks whose own grid crosses them.
            const auto other = conditionsOf(src, sc.tracks[at(t)], t, length);
            np->loops.conditionLength[at(t)] = static_cast<std::uint8_t>(other.length);
            auto& start = np->loops.start[at(t)];
            auto& len = np->loops.length[at(t)];
            namespace tl = model::trackloop;
            if (tl::effectiveLoop(length, start, len) == tl::effectiveLoop(length, 0, 0) &&
                tl::effectiveLoop(steps, start, len) != tl::effectiveLoop(steps, 0, 0))
                start = len = 0;
            for (int s = length; s < steps; ++s)
                np->cells[at(t)][at(s)] = src.cells[at(t)][at(s % length)];
            for (const auto& l : src.locks)
                if (l.track == t && l.step < length)
                    for (int k = 1; k < passes; ++k)
                    {
                        auto copy = l;
                        copy.step = static_cast<std::uint8_t>(l.step + k * length);
                        np->setLock(copy);
                    }
        }
    np->cells[at(track)] = {};
    std::erase_if(np->locks, [track](const model::StepLock& l) { return l.track == track; });
    np->midiFxOff[at(track)] = true;
    np->printedGenerator[at(track)] = tr.seq.gen.enabled;
    // POLYMETER: the render played the track's own loop and RATE; the frozen steps sit on the pattern's 1/16 grid, so
    // the track plays them there.
    np->loops.conditionLength[at(track)] = 0;
    np->loops.length[at(track)] = 0;
    np->loops.start[at(track)] = 0;
    np->loops.rate[at(track)] = model::TrackRate::Sixteenth;
    if (passes > 1)
        keepPasses(*np, src, sc, target, track, length, passes, heard.swing, f.report);
    constexpr std::array kNoteLocks {model::LockSlot::MidiNote, model::LockSlot::Note2, model::LockSlot::Note3,
                                     model::LockSlot::Note4};
    for (auto& c : chords)
    {
        std::sort(c.keys.begin(), c.keys.begin() + c.n);
        const int root = c.keys[0] - heard.transpose;
        if (root < 0 || root > kMaxNote)
        {
            f.report.dropped += c.n;
            continue;
        }
        auto& cell = np->cells[at(track)][at(c.step)];
        cell.trig = model::Trig::Full;
        cell.velocity = static_cast<std::uint8_t>(std::clamp(c.vel, 1, 127));
        cell.offset = static_cast<std::int8_t>(c.offset);
        cell.retrig = 0;
        lock(*np, c.step, track, kNoteLocks[0], root);
        for (int k = 1; k < kChordMax && ! as1; ++k)
            if (k < c.n)
                lock(*np, c.step, track, kNoteLocks[at(k)], c.keys[at(k)] - c.keys[0]);
            else if (tr.midi.notes[at(k)] != 0)
                lock(*np, c.step, track, kNoteLocks[at(k)], 0); // OFF: no note of the track's own added
        lock(*np, c.step, track, model::LockSlot::MidiVelocity, cell.velocity);
        if (c.len < kMinLength - 1e-9)
            f.report.shortNotes += c.n;
        lock(*np, c.step, track, model::LockSlot::MidiLength, std::clamp(c.len, kMinLength, kMaxLength));
        if (tr.seq.retriggerCount > 1)
            lock(*np, c.step, track, model::LockSlot::RetriggerCount, 1);
        if (c.offset == 0 && tr.seq.offset != 0)
            lock(*np, c.step, track, model::LockSlot::Offset, 0); // the track's OFF SET would move the step
        if (c.condition != model::condition::kAlways || tr.seq.condition != model::condition::kAlways)
            lock(*np, c.step, track, model::LockSlot::Condition, c.condition);
        if (tr.seq.probability < 100)
            lock(*np, c.step, track, model::LockSlot::Probability, 100); // the render rolled the track's chance already
        f.report.notes += c.n;
        ++f.report.steps;
    }
    if (f.report.steps == 0)
    {
        f.why = "THE MIDI FX PLAY NO NOTES";
        return f;
    }
    auto g = std::make_unique<edit::CommandGroup>("FREEZE TO PATTERN");
    scenes::Clipboard clip;
    if ((target != pattern || passes > 1) && clip.copyPattern(p, scene, pattern))
    {
        if (passes > 1) // the lanes play in every pass, as the source's did
            for (auto& lanes : clip.patternLanes())
                for (auto& lane : lanes)
                    repeatLane(lane, length, passes);
        if (auto paste = clip.pastePattern(p, scene, target))
            g->add(std::move(paste)); // the source's motion lanes, as a pattern copy carries them
    }
    g->add(edit::makeExchange("FREEZE TO PATTERN",
                              edit::patternSlot(base::SceneIndex {scene}, base::PatternIndex {target}), std::move(np)));
    f.command = std::move(g);
    f.report.target = target;
    f.report.length = std::max(steps, src.length);
    f.report.passes = passes;
    return f;
}
} // namespace domain::midifx
