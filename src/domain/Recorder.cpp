#include "domain/Recorder.h"
#include "domain/SceneOps.h"

#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/EngineEvent.h"
#include "model/BarMode.h"
#include "model/MusicTime.h"
#include "model/Project.h"
#include "model/RibbonLaw.h"
#include "params/Params.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>

namespace domain
{
namespace
{
constexpr int kMaxOffset = model::musictime::kMaxOffset; // StepCell::offset: −47…+47 of 1/48 step
constexpr double kMaxPitch = 24.0;
constexpr double kLengthStep = 0.25; // MIDI LENGTH resolution and minimum, steps
constexpr double kMaxLength = 64.0;  // MIDI LENGTH maximum, steps
constexpr double kDefaultNote = 60.0; // NOTE when the track has none
constexpr std::array<model::LockSlot, base::kMidiNotesPerStep> kChordSlots {
    model::LockSlot::MidiNote, model::LockSlot::Note2, model::LockSlot::Note3, model::LockSlot::Note4};

constexpr double kCentsPerSemitone = 100.0;

bool noteOut(model::TrackType t) noexcept
{
    return t == model::TrackType::Midi || t == model::TrackType::As1;
}

bool flagOn(const model::Project& p, base::Scope scope, std::string_view key)
{
    const auto* spec = params::find(key);
    return spec != nullptr && params::get(p, spec->id, scope).value_or(0.0) >= 0.5;
}

// A MIDI row (PITCH BEND, AFTER TOUCH, "midi.ccN.pM") that is ACTIVE on a page that is not bypassed.
bool midiRowOn(const model::Project& p, base::Scope scope, std::string_view key)
{
    if (key == "midi.pitchBend")
        return flagOn(p, scope, "midi.pitchBendActive") && ! flagOn(p, scope, "midi.cc1Bypass");
    if (key == "midi.aftertouch")
        return flagOn(p, scope, "midi.aftertouchActive") && ! flagOn(p, scope, "midi.cc1Bypass");
    constexpr std::string_view kRow = "midi.ccN.pM";
    if (key.size() != kRow.size() || ! key.starts_with("midi.cc") || key.substr(8, 2) != ".p" || key[7] < '1' || key[7] > '4')
        return false;
    const std::string page = "midi.cc" + std::string(1, key[7]) + "Bypass";
    return params::find(key) != nullptr && flagOn(p, scope, std::string(key) + ".active") && ! flagOn(p, scope, page);
}

// The strip's PITCH as a MIDI / AS-1 track's pitch bend: centre 64 = 0, linear to +8191 at 127 and −8192 at 0.
double bendOf(int position) noexcept
{
    constexpr int kTop = 8191, kBottom = 8192;
    const int p = model::ribbon::clampPosition(position);
    const int above = model::ribbon::kPositions - 1 - model::ribbon::kCentre;
    return p >= model::ribbon::kCentre ? static_cast<double>(kTop * (p - model::ribbon::kCentre)) / above
                                       : -static_cast<double>(kBottom * (model::ribbon::kCentre - p)) / model::ribbon::kCentre;
}

// The parameter's own value on the track (what it returns to when nothing moves it).
double ownValue(const model::Project& p, int scene, int track, const params::ParamSpec& spec)
{
    return params::get(p, spec.id, base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {track}))
        .value_or(spec.defaultValue);
}

// What the strip applies to `track` now, by our laws (model/RibbonLaw.h): fn(key, value in the parameter's units).
template <class Fn>
void stripValues(const model::Project& p, int scene, int track, const StripTake& s, Fn&& fn)
{
    using Mode = model::ribbon::Mode;
    const auto& tr = p.scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
    const auto mode = static_cast<Mode>(s.mode);
    const auto scope = base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {track});
    if (mode == Mode::Pitch)
    {
        if (noteOut(tr.type))
        {
            if (midiRowOn(p, scope, "midi.pitchBend"))
                fn("midi.pitchBend", params::spec(params::ParamId::MidiPitchBend).clamp(std::round(bendOf(s.position))));
            return;
        }
        if (tr.type != model::TrackType::Sample)
            return;
        const auto& spec = params::spec(params::ParamId::PlaybackPitch);
        const auto cents = static_cast<double>(
            model::ribbon::pitchCents(s.position, p.ribbon.pitchBottomCents, p.ribbon.pitchTopCents));
        fn(spec.key, spec.clamp(ownValue(p, scene, track, spec) + cents / kCentsPerSemitone));
        return;
    }
    if (mode != Mode::User1 && mode != Mode::User2)
        return;
    const auto& items = p.ribbon.user[mode == Mode::User1 ? 0 : 1];
    std::array<const params::ParamSpec*, model::kRibbonItems> seen {};
    std::size_t n = 0;
    for (const auto& item : items)
    {
        const auto* spec = item.disabled || item.target.empty() ? nullptr : params::find(item.target);
        if (spec == nullptr || ! spec->has(params::kStripTarget) || std::find(seen.begin(), seen.begin() + n, spec) != seen.begin() + n)
            continue; // none, or a second item on one parameter (the first one acts)
        seen[n++] = spec;
        if (spec->key.starts_with("midi.") != noteOut(tr.type) || (noteOut(tr.type) && ! midiRowOn(p, scope, spec->key)))
            continue; // a MIDI row on a MIDI / AS-1 track (ACTIVE), the rest on the others
        const float v01 = static_cast<float>(
            item.bottom + (item.top - item.bottom) * static_cast<double>(model::touch::curve(
                                                         model::ribbon::userValue(s.position, 0, 1), item.curve)));
        fn(spec->key, spec->clamp(spec->fromNormalised(static_cast<double>(v01))));
    }
}
} // namespace

void Recorder::begin()
{
    if (open_ && bus_.inGroup())
        return;
    bus_.beginGroup("RECORD"); // Performer::undoRecordingPass looks for this label
    open_ = true;
    chords_.clear();
    padHolds_.clear();
}

bool Recorder::onEvent(const engine::EngineEvent& e, int scene, int pattern)
{
    using Kind = engine::EngineEvent::Kind;
    if (e.kind == Kind::RecordedLength)
        return recordLength(e);
    if (e.kind != Kind::RecordedHit && e.kind != Kind::ErasedStep)
        return false;
    if (e.scene >= 0 && e.pattern >= 0) // the pattern the engine recorded into (a hit heard before a switch)
    {
        scene = e.scene;
        pattern = e.pattern;
    }
    const base::SceneIndex s {((scene % base::kScenes) + base::kScenes) % base::kScenes};
    const base::PatternIndex p {((pattern % base::kPatterns) + base::kPatterns) % base::kPatterns};
    const base::TrackIndex t {e.track % base::kTracks};
    const int step = e.step % base::kStepsPerPattern;
    const edit::StepAt at {s, p, t, step};
    begin();
    if (e.kind == Kind::ErasedStep)
    {
        model::StepCell cell = bus_.project().scenes[static_cast<std::size_t>(s.value())]
                                   .patterns[static_cast<std::size_t>(p.value())]
                                   .cells[static_cast<std::size_t>(t.value())][static_cast<std::size_t>(step)];
        if (cell.trig != model::Trig::Off)
        {
            cell.trig = model::Trig::Off;
            bus_.execute(std::make_unique<edit::SetStepCell>(at, cell));
        }
        ++erased_;
        return true;
    }
    const auto& track = bus_.project().scenes[static_cast<std::size_t>(s.value())].tracks[static_cast<std::size_t>(t.value())];
    if (e.origin == engine::EngineEvent::kOriginMidi &&
        (track.type == model::TrackType::Midi || track.type == model::TrackType::As1))
        return recordKey(e, s.value(), p.value());
    // A PLUGIN track's steps play their NOTE … NOTE4: a MIDI IN key is recorded as on a MIDI track (a key sounds
    // alone, so the step's chord is the keys played on it).
    const bool plugin = track.type == model::TrackType::Plugin;
    if (plugin && e.origin == engine::EngineEvent::kOriginMidi)
        return recordKey(e, s.value(), p.value());
    // … and a pad played at a pitch (SCALE pad mode) is recorded with that pitch as the step's NOTE. The pad sounded
    // the track's chord on it (NOTE2–4): the step plays that too once it has no NOTE2–4 of its own.
    std::optional<double> padNote;
    if (plugin && e.pitched)
    {
        const auto scope = base::Scope::ofTrack(s, t);
        const auto& project = bus_.project();
        const double trackNote = params::get(project, params::ParamId::MidiNote, scope).value_or(kDefaultNote);
        const auto& note = params::spec(params::ParamId::MidiNote);
        padNote = trackNote + e.semitones - params::get(project, params::ParamId::SeqTranspose, scope).value_or(0.0);
        if (*padNote < note.minValue || *padNote > note.maxValue)
            return true; // a NOTE a step cannot hold: the pad played live, but a step would play another
    }
    model::StepCell cell;
    cell.trig = model::Trig::Full;
    cell.velocity = static_cast<std::uint8_t>(std::clamp<int>(e.value, 1, 127)); // lint-ok: the MIDI velocity range
    cell.offset = static_cast<std::int8_t>(std::clamp<int>(e.offset48, -kMaxOffset, kMaxOffset));
    bus_.execute(std::make_unique<edit::SetStepCell>(at, cell));
    if (plugin && e.origin == engine::EngineEvent::kOriginLive) // its release sets the step's LENGTH (recordLength)
        padHolds_.try_emplace(StepKey {s.value(), p.value(), t.value(), step}, 0.0f);
    if (padNote)
    {
        bus_.execute(
            std::make_unique<edit::SetStepLock>(at, model::LockSlot::MidiNote, edit::SetStepLock::Lock {*padNote}));
        for (std::size_t i = 1; i < kChordSlots.size(); ++i)
            bus_.execute(std::make_unique<edit::SetStepLock>(at, kChordSlots[i], std::nullopt));
    }
    if (e.pitched && track.type == model::TrackType::Sample)
    {
        const auto base = params::get(bus_.project(), params::ParamId::PlaybackPitch, base::Scope::ofTrack(s, t));
        const double v = std::clamp(base.value_or(0.0) + e.semitones, -kMaxPitch, kMaxPitch);
        bus_.execute(std::make_unique<edit::SetStepLock>(at, model::LockSlot::Pitch, edit::SetStepLock::Lock {v}));
    }
    if (e.slice >= 0 && track.type == model::TrackType::Sample) // a SLICE-mode pad: the step replays that slice
        bus_.execute(std::make_unique<edit::SetStepLock>(at, model::LockSlot::Slice,
                                                         edit::SetStepLock::Lock {static_cast<double>(e.slice)}));
    ++recorded_;
    return true;
}

bool Recorder::recordKey(const engine::EngineEvent& e, int scene, int pattern)
{
    const base::SceneIndex s {scene};
    const base::TrackIndex t {e.track % base::kTracks};
    const int step = e.step % base::kStepsPerPattern;
    const edit::StepAt at {s, base::PatternIndex {pattern}, t, step};
    const auto& project = bus_.project();
    const auto scope = base::Scope::ofTrack(s, t);
    const auto& sc = project.scenes[static_cast<std::size_t>(scene)];
    const auto& track = sc.tracks[static_cast<std::size_t>(t.value())];
    const auto type = track.type;
    const bool mono = track.usesAs1();
    // The NOTE that replays the key as heard: the track's NOTE + the key's semitones (a live key is not transposed),
    // less the TRANSPOSE that playback adds to steps.
    const double heard = params::get(project, params::ParamId::MidiNote, scope).value_or(kDefaultNote) + e.semitones;
    const auto transpose = params::get(project, params::ParamId::SeqTranspose, scope).value_or(0.0);
    const int key = static_cast<int>(heard - transpose);
    const auto& note = params::spec(params::ParamId::MidiNote);
    if (key < note.minValue || key > note.maxValue)
        return true; // a NOTE a step cannot hold (0–119): the key played live, but a step would play another
    const int velocity = std::clamp<int>(e.value, 1, 127); // lint-ok: the MIDI velocity range

    auto [it, fresh] = chords_.try_emplace(StepKey {scene, pattern, t.value(), step});
    Chord& c = it->second;
    const auto first = c.keys.begin(), last = c.keys.begin() + c.count;
    if (const auto same = std::find(first, last, key); same != last)
    {
        auto& v = c.velocities[static_cast<std::size_t>(same - first)];
        v = std::max(v, velocity);
    }
    else if (mono || c.count == 0)
    {
        c.keys[0] = key; // AS-1: the latest key is the one it plays
        c.velocities[0] = velocity;
        c.count = 1;
    }
    else if (c.count < static_cast<int>(c.keys.size()))
    {
        c.keys[static_cast<std::size_t>(c.count)] = key;
        c.velocities[static_cast<std::size_t>(c.count)] = velocity;
        ++c.count;
    }
    else
    {
        const auto softest = static_cast<std::size_t>(
            std::min_element(c.velocities.begin(), c.velocities.end()) - c.velocities.begin());
        if (c.velocities[softest] >= velocity)
            return true; // four keys at least as loud already: this one is not kept
        c.keys[softest] = key;
        c.velocities[softest] = velocity;
    }
    // Lowest first: the root, then the others as offsets above it.
    std::array<int, base::kMidiNotesPerStep> sorted {};
    for (std::size_t i = 0; i < sorted.size(); ++i) // the empty slots sort last
        sorted[i] = static_cast<int>(i) < c.count ? c.keys[i] : std::numeric_limits<int>::max();
    std::sort(sorted.begin(), sorted.end());
    const int loudest = *std::max_element(c.velocities.begin(), c.velocities.begin() + c.count);

    model::StepCell cell;
    if (fresh)
        cell.offset = static_cast<std::int8_t>(std::clamp<int>(e.offset48, -kMaxOffset, kMaxOffset)); // the first key's
    else
        cell = sc.patterns[static_cast<std::size_t>(pattern)]
                   .cells[static_cast<std::size_t>(t.value())][static_cast<std::size_t>(step)];
    cell.trig = model::Trig::Full;
    cell.velocity = static_cast<std::uint8_t>(loudest);
    bus_.execute(std::make_unique<edit::SetStepCell>(at, cell));
    const auto lock = [&](model::LockSlot slot, std::optional<double> value)
    {
        std::optional<edit::SetStepLock::Lock> l;
        if (value)
            l = edit::SetStepLock::Lock {*value};
        bus_.execute(std::make_unique<edit::SetStepLock>(at, slot, l));
    };
    lock(kChordSlots[0], sorted[0]);
    for (std::size_t i = 1; ! mono && i < kChordSlots.size(); ++i)
        lock(kChordSlots[i], static_cast<int>(i) < c.count ? sorted[i] - sorted[0] : 0); // 0 = OFF
    if (type != model::TrackType::Plugin) // a PLUGIN step plays at its own velocity (the cell's): no lock over it
        lock(model::LockSlot::MidiVelocity, loudest);
    if (fresh) // the step's old LENGTH is not this take's: the key's own comes with its release
        lock(model::LockSlot::MidiLength, std::nullopt);
    ++recorded_;
    return true;
}

void Recorder::exchangeTracks(int scene, int a, int b, bool engineMoved)
{
    if (a == b)
        return;
    const auto moved = [&](int& track) { track = track == a ? b : track == b ? a : track; };
    const auto resend = [&](bool on) {
        if (engineMoved)
            return;
        for (const auto& m : moves_)
            if (m.scene == scene && (m.track == a || m.track == b) && onLive)
                onLive(m.scene, m.track, m.key, on);
        for (const auto& o : takeOvers_)
            if (o.scene == scene && (o.track == a || o.track == b) && onTakeOver)
                onTakeOver(o.scene, o.track, o.key, on);
    };
    resend(false);
    for (auto& m : moves_)
        if (m.scene == scene)
            moved(m.track);
    for (auto& o : takeOvers_)
        if (o.scene == scene)
            moved(o.track);
    resend(true);
    for (auto& w : waiting_)
        if (w.scene == scene)
            moved(w.track);
    for (auto* lanes : {&stripLanes_, &stripNow_})
        for (auto& l : *lanes)
            if (l.scene == scene)
                moved(l.track);
    std::map<StepKey, Chord> chords;
    for (auto& [k, c] : chords_)
    {
        auto [s, p, t, step] = k;
        if (s == scene)
            moved(t);
        chords.emplace(StepKey {s, p, t, step}, c);
    }
    chords_ = std::move(chords);
    std::map<StepKey, float> holds;
    for (auto& [k, h] : padHolds_)
    {
        auto [s, p, t, step] = k;
        if (s == scene)
            moved(t);
        holds.emplace(StepKey {s, p, t, step}, h);
    }
    padHolds_ = std::move(holds);
}

bool Recorder::recordLength(const engine::EngineEvent& e)
{
    // Only a step this pass recorded a key on, or a pad on a PLUGIN track (a length after the pass closed, or a pad's
    // on another track, has nothing left to set: ignored).
    const int track = e.track % base::kTracks, step = e.step % base::kStepsPerPattern;
    const StepKey key {e.scene, e.pattern, track, step};
    float* held = nullptr;
    if (e.origin == engine::EngineEvent::kOriginLive)
    {
        if (const auto it = padHolds_.find(key); it != padHolds_.end())
            held = &it->second;
    }
    else if (const auto it = chords_.find(key); it != chords_.end())
        held = &it->second.length;
    if (! open_ || ! bus_.inGroup() || held == nullptr)
        return true;
    *held = std::max(*held, e.amount); // the longest hold on the step this pass
    const double steps =
        std::clamp(std::round(static_cast<double>(*held) / kLengthStep) * kLengthStep, kLengthStep, kMaxLength);
    const edit::StepAt at {base::SceneIndex {e.scene}, base::PatternIndex {e.pattern}, base::TrackIndex {track}, step};
    bus_.execute(std::make_unique<edit::SetStepLock>(at, model::LockSlot::MidiLength, edit::SetStepLock::Lock {steps}));
    return true;
}

bool motionRecordable(const model::Project& p, int scene, int track, std::string_view key) noexcept
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return false;
    const auto* spec = params::find(key);
    if (spec == nullptr)
        return false;
    using params::ParamId;
    switch (spec->id)
    {
    case ParamId::TrackVolume:
    case ParamId::TrackPan:
    case ParamId::SendAmount:
    case ParamId::PlaybackPitch:
    case ParamId::EnvVelocity:
    case ParamId::EnvAttack:
    case ParamId::EnvHold:
    case ParamId::EnvDecay:
    case ParamId::EnvSustain:
    case ParamId::EnvRelease:
    case ParamId::PlaybackGrainJitter:
    case ParamId::PlaybackGrainSpeed:
    case ParamId::PlaybackGrainSize:
    case ParamId::PlaybackGrainDensity:
    case ParamId::PlaybackGrainSpray:
    case ParamId::PlaybackGrainSpread:
    case ParamId::PlaybackWavePosition:
    case ParamId::PlaybackWaveScan:
    case ParamId::PlaybackWaveMorph:
    case ParamId::PlaybackWaveDetune:
    case ParamId::PlaybackWaveTone:
        return true;
    default:
        break;
    }
    if (params::fxParamUnit(spec->id) >= 0)
        return true;
    const auto type = p.scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].type;
    return noteOut(type) && midiRowOn(p, base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {track}), key);
}

bool Recorder::motionRecordable(int scene, int track, std::string_view key) const noexcept
{
    return domain::motionRecordable(bus_.project(), scene, track, key);
}

bool Recorder::recordMotion(int scene, int pattern, int track, std::string_view key, double step, double value)
{
    if (key.starts_with("midi.") && ! domain::motionRecordable(bus_.project(), scene, track, key))
        return false; // a move or strip hold of a MIDI row that goes on after a new TRACK TYPE (or the row's ACTIVE off)
    auto command = scenes::recordMotionPoint(bus_.project(), scene, pattern, track, key, step, value, offLaneOn_);
    if (! command)
        return false;
    begin();
    return bus_.execute(std::move(command));
}

bool Recorder::where(const MotionClock& c, Where& w) const
{
    if (c.scene < 0 || c.scene >= base::kScenes || c.pattern < 0 || c.pattern >= base::kPatterns ||
        ! std::isfinite(c.heardPpq) || ! std::isfinite(c.patternStartPpq) || c.heardPpq < 0.0 || c.beforeRun())
        return false;
    const int length = model::playedSteps(bus_.project().scenes[static_cast<std::size_t>(c.scene)]
                                              .patterns[static_cast<std::size_t>(c.pattern)].length,
                                          maxSteps_);
    // The step being heard in the pass, wrapped (heard trails the render: just after a pass start it is still in the
    // last pass's end).
    double steps = std::fmod((c.heardPpq - c.patternStartPpq) / model::musictime::kQuartersPerStep, length);
    if (steps < 0.0)
        steps += length;
    w.buckets = length * kMotionBuckets;
    w.rel = std::clamp(static_cast<int>(std::floor(steps * kMotionBuckets)), 0, w.buckets - 1);
    w.abs = static_cast<long long>(std::floor(c.heardPpq / model::musictime::kQuartersPerStep * kMotionBuckets));
    return true;
}

void Recorder::eraseBuckets(const Move& m, int from, long long count)
{
    if (count <= 0 || (m.key.starts_with("midi.") && ! motionRecordable(m.scene, m.track, m.key)))
        return; // a MIDI row that records nothing now (recordMotion) erases nothing either
    const auto erase = [&](int a, int b) { // buckets [a, b) of the pattern
        if (auto command = scenes::eraseMotionSpan(bus_.project(), m.scene, m.pattern, m.track, m.key,
                                                   static_cast<double>(a) / kMotionBuckets,
                                                   static_cast<double>(b) / kMotionBuckets))
        {
            begin();
            bus_.execute(std::move(command));
        }
    };
    if (count >= m.buckets)
    {
        erase(0, m.buckets); // the move went round the whole pattern
        return;
    }
    from = ((from % m.buckets) + m.buckets) % m.buckets;
    const auto end = from + static_cast<int>(count);
    erase(from, std::min(end, m.buckets));
    if (end > m.buckets)
        erase(0, end - m.buckets);
}

// A point of the move at bucket (abs, rel). The buckets between it and the last point lose their old points (the
// playback's line joins the two) when the move went on in between: `still` = they were passed holding one value;
// else when the last point is recent and near (kMotionJoinMs, kMotionJoinBuckets). A move that resumes further on
// leaves what lies between.
void Recorder::put(Move& m, long long abs, int rel, double value, double nowMs, bool still)
{
    const long long gap = abs - m.lastAbs;
    if (gap > 1 && (still || (gap <= kMotionJoinBuckets && nowMs - m.sampleMs < kMotionJoinMs)))
        eraseBuckets(m, m.lastRel + 1, gap - 1);
    recordMotion(m.scene, m.pattern, m.track, m.key, static_cast<double>(rel) / kMotionBuckets, value);
    m.lastAbs = abs;
    m.lastRel = rel;
    m.written = value;
    m.sampleMs = nowMs;
}

// A still stretch ends: its value is written at the last bucket it was seen at (the playback holds, then moves).
void Recorder::flushTail(Move& m)
{
    if (m.tailAbs > m.lastAbs)
        put(m, m.tailAbs, m.tailRel, m.written, m.sampleMs, true);
    m.tailAbs = -1;
}

// The move stands at m.value at bucket `w` (a report or a frame). A bucket keeps the first value it got; a value that
// stays is not written until it changes or the move ends.
void Recorder::sample(Move& m, const Where& w, double nowMs)
{
    if (w.abs <= std::max(m.lastAbs, m.tailAbs))
        return;
    if (m.value == m.written)
    {
        m.tailAbs = w.abs;
        m.tailRel = w.rel;
        m.sampleMs = nowMs;
        return;
    }
    flushTail(m);
    put(m, w.abs, w.rel, m.value, nowMs, false);
}

bool Recorder::motionMove(const MotionClock& c, int track, std::string_view key, double value, double nowMs)
{
    Where w;
    const auto same = [&](const Waiting& o) {
        return o.scene == c.scene && o.pattern == c.pattern && o.track == track && o.key == key;
    };
    if (c.beforeRun() && c.scene >= 0 && c.scene < base::kScenes && track >= 0 && track < base::kTracks)
    {
        // Just after a switch the old pattern is still heard: the move begins once the new one is (startWaiting).
        const bool rec =
            bus_.project().scenes[static_cast<std::size_t>(c.scene)].tracks[static_cast<std::size_t>(track)].motionRec;
        if (rec && std::isfinite(value))
        {
            const auto it = std::find_if(waiting_.begin(), waiting_.end(), same);
            if (it == waiting_.end())
                waiting_.push_back({c.scene, c.pattern, track, std::string(key), value, nowMs});
            else
            {
                it->value = value;
                it->seenMs = nowMs;
            }
        }
        return rec;
    }
    std::erase_if(waiting_, same); // a later report says where the move is
    if (track < 0 || track >= base::kTracks || ! std::isfinite(value) || ! where(c, w))
        return false;
    const auto* spec = params::find(key);
    if (spec == nullptr || ! bus_.project().scenes[static_cast<std::size_t>(c.scene)].tracks[static_cast<std::size_t>(track)].motionRec)
        return false;
    value = spec->clamp(value);
    const auto it = std::find_if(moves_.begin(), moves_.end(), [&](const Move& m) {
        return m.scene == c.scene && m.pattern == c.pattern && m.track == track && m.key == key;
    });
    if (it == moves_.end())
    {
        Move m;
        m.scene = c.scene;
        m.pattern = c.pattern;
        m.track = track;
        m.key = std::string(key);
        m.buckets = w.buckets;
        m.lastAbs = w.abs;
        m.lastRel = w.rel;
        m.value = m.written = value;
        m.seenMs = m.sampleMs = nowMs;
        moves_.push_back(std::move(m));
        if (onLive)
            onLive(c.scene, track, key, true);
        recordMotion(c.scene, c.pattern, track, key, static_cast<double>(w.rel) / kMotionBuckets, value);
        return true;
    }
    Move& m = *it;
    m.ended = false; // a move that had ended goes on: joined by a line from where its hold ended
    m.seenMs = nowMs;
    m.value = value;
    sample(m, w, nowMs);
    return true;
}

void Recorder::forget(std::size_t index)
{
    const Move m = std::move(moves_[index]);
    moves_.erase(moves_.begin() + static_cast<std::ptrdiff_t>(index));
    const bool still = std::any_of(moves_.begin(), moves_.end(), [&m](const Move& o) {
        return o.scene == m.scene && o.track == m.track && o.key == m.key; // moved in another pattern meanwhile
    });
    if (onLive && ! still)
        onLive(m.scene, m.track, m.key, false);
}

bool Recorder::moving(int scene, int pattern, int track, std::string_view key) const noexcept
{
    return std::any_of(moves_.begin(), moves_.end(), [&](const Move& m) {
        return ! m.ended && m.scene == scene && m.pattern == pattern && m.track == track && (key.empty() || m.key == key);
    });
}

void Recorder::startWaiting(const MotionClock* c, double nowMs)
{
    auto pending = std::move(waiting_);
    waiting_.clear();
    for (auto& w : pending)
    {
        const bool here =
            c != nullptr && w.scene == c->scene && w.pattern == c->pattern && nowMs - w.seenMs < kMotionHoldMs;
        if (here && c->beforeRun())
            waiting_.push_back(std::move(w)); // not heard yet
        else if (here && motionMove(*c, w.track, w.key, w.value, nowMs)) // else another pattern, stopped, or held out
            for (auto& m : moves_)
                if (m.scene == w.scene && m.pattern == w.pattern && m.track == w.track && m.key == w.key)
                    m.seenMs = w.seenMs; // its hold counts from the report
    }
}

void Recorder::motionFrame(const MotionClock* c, double nowMs)
{
    if (! waiting_.empty())
        startWaiting(c, nowMs);
    for (std::size_t i = moves_.size(); i-- > 0;)
    {
        Move& m = moves_[i];
        Where w;
        const bool here = c != nullptr && m.scene == c->scene && m.pattern == c->pattern && where(*c, w) &&
                          bus_.project().scenes[static_cast<std::size_t>(m.scene)].tracks[static_cast<std::size_t>(m.track)].motionRec;
        if (! here)
        {
            if (! m.ended)
                flushTail(m); // stopped, REC off, another pattern: the move ends where it was
            forget(i);
            continue;
        }
        if (! m.ended)
        {
            sample(m, w, nowMs); // the value held while the move goes on (a change inside a bucket lands on the next)
            if (nowMs - m.seenMs >= kMotionHoldMs)
            {
                flushTail(m);
                m.ended = true;
            }
        }
        else if (nowMs - m.seenMs >= kMotionJoinMs)
            forget(i);
    }
}

void Recorder::stripFrame(const MotionClock* c, const StripTake& s, double nowMs)
{
    stripNow_.clear();
    const auto& p = bus_.project();
    Where w;
    if (c != nullptr && s.position >= 0 && s.targets != 0 && where(*c, w))
        for (int t = 0; t < base::kTracks; ++t)
        {
            if ((s.targets >> t & 1u) == 0 || ! p.scenes[static_cast<std::size_t>(c->scene)].tracks[static_cast<std::size_t>(t)].motionRec)
                continue;
            stripValues(p, c->scene, t, s, [&](std::string_view key, double value) {
                if (motionMove(*c, t, key, value, nowMs))
                    stripNow_.push_back({c->scene, c->pattern, t, std::string(key)});
            });
        }
    for (const auto& l : stripLanes_)
    {
        const bool still = std::any_of(stripNow_.begin(), stripNow_.end(), [&l](const StripLane& n) {
            return n.scene == l.scene && n.pattern == l.pattern && n.track == l.track && n.key == l.key;
        });
        if (still || c == nullptr || c->scene != l.scene || c->pattern != l.pattern)
            continue; // stopped or elsewhere: the move ends where it is
        if (const auto* spec = params::find(l.key))
            motionMove(*c, l.track, l.key, ownValue(p, l.scene, l.track, *spec), nowMs); // where the value returns
    }
    std::swap(stripLanes_, stripNow_);
}

bool Recorder::takeOver(const MotionClock& c, int track, std::string_view key)
{
    if (c.scene < 0 || c.scene >= base::kScenes || track < 0 || track >= base::kTracks || key.empty())
        return false;
    const auto& lanes = bus_.project().scenes[static_cast<std::size_t>(c.scene)].tracks[static_cast<std::size_t>(track)].motion;
    if (std::none_of(lanes.begin(), lanes.end(), [&](const model::MotionLane& l) {
            return l.pattern == c.pattern && l.param == key && l.enabled && ! l.points.empty();
        }))
        return false;
    const auto same = [&](const TakeOver& o) {
        return o.scene == c.scene && o.pattern == c.pattern && o.track == track && o.key == key;
    };
    if (const auto it = std::find_if(takeOvers_.begin(), takeOvers_.end(), same); it != takeOvers_.end())
    {
        if (it->pass == c.patternStartPpq)
            return true; // taken in this pass already
        it->pass = c.patternStartPpq;
    }
    else
        takeOvers_.push_back({c.scene, c.pattern, track, std::string(key), c.patternStartPpq});
    if (onTakeOver)
        onTakeOver(c.scene, track, key, true);
    return true;
}

void Recorder::takeOverFrame(const MotionClock* c)
{
    for (std::size_t i = 0; i < takeOvers_.size();)
    {
        const auto& o = takeOvers_[i];
        if (c != nullptr && o.scene == c->scene && o.pattern == c->pattern && o.pass == c->patternStartPpq)
        {
            ++i;
            continue;
        }
        if (onTakeOver)
            onTakeOver(o.scene, o.track, o.key, false);
        takeOvers_.erase(takeOvers_.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

bool Recorder::takenOver(int scene, int pattern, int track, std::string_view key) const noexcept
{
    return std::any_of(takeOvers_.begin(), takeOvers_.end(), [&](const TakeOver& o) {
        return o.scene == scene && o.pattern == pattern && o.track == track && (key.empty() || o.key == key);
    });
}

void Recorder::update(bool armed, bool running)
{
    if (! open_)
        return;
    if (! bus_.inGroup())
    {
        open_ = false; // closed elsewhere (SHIFT + REC's undo ends it first)
        chords_.clear();
        padHolds_.clear();
        waiting_.clear();
        return;
    }
    if (! armed || ! running)
    {
        // The pass ends here, a frame before the feed says so: each move ends where it was, in the pass's undo step
        // (a tail written at the next frame would open a RECORD of its own).
        for (std::size_t i = moves_.size(); i-- > 0;)
        {
            if (! moves_[i].ended)
                flushTail(moves_[i]);
            forget(i);
        }
        bus_.endGroup();
        open_ = false;
        chords_.clear();
        padHolds_.clear();
        waiting_.clear();
    }
}
} // namespace domain
