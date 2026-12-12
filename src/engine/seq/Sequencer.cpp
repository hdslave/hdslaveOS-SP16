#include "engine/seq/Sequencer.h"

#include "base/IntMath.h"
#include "base/NearMath.h"
#include "engine/ExchangeBits.h"
#include "engine/mod/AmpEnvelopeParams.h"
#include "engine/seq/ScenePatternSwitcher.h"
#include "model/StepCondition.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace engine::seq
{
namespace
{
// Membership tolerance in PPQ: constant, so consecutive blocks ([p0 − e, p1 − e)) still tile the timeline exactly.
// It moves an event that lies within 2·10⁻⁵ frames below a block start (accumulated PPQ rounding) into that block.
constexpr double kEpsPpq = 1e-9;
constexpr int kMaxGridPerSegment = 16; // lint-ok: ≥ (block + early + late window) / step at any tempo up to 999 BPM
constexpr float kMinGateSteps = 0.25f;

// Some callers start at the block origin without supplying a separate edge. A real count-in
// may put the target just before the block, by strictly less than one frame.
double playbackBegin(const BlockContext& ctx) noexcept
{
    if (! ctx.startedThisBlock)
        return ctx.ppqStart;
    const int frames = ctx.frames > 0 ? ctx.frames : kBlockFrames;
    const double ppf = (ctx.ppqEnd - ctx.ppqStart) / frames;
    return ctx.startPpq > ctx.ppqStart - ppf && ctx.startPpq < ctx.ppqEnd ? ctx.startPpq : ctx.ppqStart;
}

// Asked every block while a pattern plays. Each is the plain expression's value without the library call it was on
// the unit (a floor, a 64-bit division, a remainder): base/NearMath.h, base/IntMath.h.
int floorDiv(double x) noexcept { return static_cast<int>(base::floorExact(x)); } // (int) std::floor(x)
// a >= 0 ? a / b : −((−a + b − 1) / b)
long long floorDiv(long long a, long long b) noexcept { return base::floorDivNear(a, b); }
int wrapStep(int n, int len) noexcept // n % len, moved into 0 … len − 1
{
    return static_cast<int>(base::wrapNear(n, len));
}
bool laterOff(const auto& a, const auto& b) noexcept { return a.at > b.at; } // min-heap on the frame
constexpr int kAlways = 100; // seq.probability: every step plays

// SplitMix64's finaliser: a stateless 64-bit mix, so a roll depends only on what it is given.
std::uint64_t mix64(std::uint64_t z) noexcept
{
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
} // namespace

Sequencer::Sequencer() noexcept
{
    for (auto& scene : prob_)
        scene.fill(kAlways);
}

bool Sequencer::chanceWins(std::uint64_t seed, std::uint64_t starts, long long grid, int track, int percent) noexcept
{
    if (percent >= kAlways)
        return true;
    if (percent <= 0)
        return false;
    const auto key = static_cast<std::uint64_t>(grid) * kTracks + static_cast<std::uint64_t>(track & kTrackMask);
    const std::uint64_t h = mix64(seed ^ mix64(starts ^ mix64(key)));
    return ((h >> 32) * kAlways >> 32) < static_cast<std::uint64_t>(percent); // a uniform 0–99 below the chance
}

void Sequencer::setTrackCondition(int scene, int track, int value) noexcept
{
    condition_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(track & kTrackMask)] =
        static_cast<std::uint8_t>(model::condition::checked(value));
}

bool Sequencer::conditionMet(const Where& w, int track, const notes::LockSet* locks, double gridPpq) const noexcept
{
    int value = condition_[static_cast<std::size_t>(w.scene)][static_cast<std::size_t>(track)];
    float locked = 0;
    if (locks != nullptr && locks->values != nullptr && locks->get(static_cast<int>(model::LockSlot::Condition), locked))
        value = model::condition::fromLock(static_cast<double>(locked));
    if (value == model::condition::kAlways)
        return true;
    // Both grids count the playing pattern's passes. An early first step belongs to the next pass,
    // and a late last step belongs to the previous one, including at a split inside a block.
    const auto* pattern = installed(w.scene, w.pattern);
    const double length = std::max<int>(1, pattern->length) * kStepPpq;
    const int passes = pattern->grids[static_cast<std::size_t>(track)].conditionPasses;
    const auto pass = w.pass * passes + floorDiv((gridPpq - w.start + kEpsPpq) * passes / length);
    return model::condition::plays(value, pass);
}

bool Sequencer::stepWins(int scene, int track, const notes::LockSet* locks, double gridPpq, double gridUnit) const noexcept
{
    float locked = 0.0f;
    int chance = prob_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(track & kTrackMask)];
    if (locks != nullptr && locks->values != nullptr && locks->get(static_cast<int>(model::LockSlot::Probability), locked))
        chance = locked == locked ? base::lroundExact(std::clamp(locked, 0.0f, static_cast<float>(kAlways))) : kAlways;
    return chance >= kAlways ||
           (chance > 0 && chanceWins(seed_, starts_, std::llround(gridPpq / gridUnit), track, chance));
}

void Sequencer::setTrackProbability(int scene, int track, int percent) noexcept
{
    prob_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(track & kTrackMask)] =
        static_cast<std::uint8_t>(std::clamp(percent, 0, kAlways));
}

void Sequencer::setGenerative(int scene, int track, const GenSpec& spec) noexcept
{
    GenSpec g = spec;
    g.hits = std::min<std::uint8_t>(g.hits, 32);
    g.length = std::min<std::uint8_t>(g.length, 32);
    g.rotate = std::min<std::uint8_t>(g.rotate, 31);
    g.part = std::min<std::uint8_t>(g.part, 3);
    g.woggle = std::min<std::uint8_t>(g.woggle, 100);
    g.rate = g.rate < kGenRates ? g.rate : static_cast<std::uint8_t>(kGenRates - 1);
    g.smooth = std::min<std::uint8_t>(g.smooth, 100);
    g.disturb = std::min<std::uint8_t>(g.disturb, 100);
    g.burst = std::min<std::uint8_t>(g.burst, 100);
    g.route = std::min<std::uint8_t>(g.route, 2);
    g.seed = std::min<std::uint8_t>(g.seed, 16);
    g.cell = std::min<std::uint8_t>(g.cell, static_cast<std::uint8_t>(model::kGenCells - 1));
    const auto s = static_cast<std::size_t>(scene & kSceneMask);
    const int t = track & kTrackMask;
    gen_[s][static_cast<std::size_t>(t)] = g;
    const auto bit = static_cast<std::uint16_t>(1u << t);
    // GATE only opens stored steps, so an empty pattern stays quiet. PLAY and ADD can sound on their own.
    if (g.enabled && g.route != 1)
        genVoice_[s] = static_cast<std::uint16_t>(genVoice_[s] | bit);
    else
        genVoice_[s] = static_cast<std::uint16_t>(genVoice_[s] & static_cast<std::uint16_t>(~bit));
}

bool Sequencer::generateStep(StepCell& cell, const GenSpec& spec, bool stored, int phase, int span, GenClock clock,
                             int track) noexcept
{
    const auto d =
        decide(spec, stored, phase, span, clock, seed_, starts_, &randomHalf_[static_cast<std::size_t>(track)]);
    if (d.bare || (d.hit && spec.route != 1 && cell.kind == notes::NoteKind::LockOnly))
    {
        cell.kind = notes::NoteKind::On;
        cell.velocity = static_cast<std::uint8_t>(d.velocity);
        // PatternBuilder resolves the step's count lock and saved count. Only an unset count accepts BURST.
        if (cell.retrigCount == 0)
            cell.retrigCount = static_cast<std::uint8_t>(d.burst);
    }
    return d.play;
}

void Sequencer::clearSuppress() noexcept
{
    suppress_.fill(0);
    suppressNext_.fill(0);
    supBase_ = 0;
    ownSuppress_.fill(OwnSuppress {});
    ownFirst_ = 0;
}

void Sequencer::advancePass(long long pass) noexcept
{
    if (pass == supBase_)
        return;
    if (pass == supBase_ + 1)
        suppress_ = suppressNext_;
    else
        suppress_.fill(0);
    suppressNext_.fill(0);
    supBase_ = pass;
}

void Sequencer::prepare(double sampleRate) noexcept
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    zeroFadeFrames_ = std::max(1, static_cast<int>(std::lround(sampleRate_ * static_cast<double>(mod::kStockZeroLockFadeMs) * 0.001)));
    clearSuppress();
    hasPrev_ = false;
    startRequest_ = false;
    numOffs_ = 0;
    blockStart_ = clock_ = 0;
    heldKeys_ = {};
    starts_ = 0;
}

void Sequencer::setSwing(int percent) noexcept
{
    // 0 = straight; 50 = the odd step waits half a step (a dotted feel), 75 = three quarters of one.
    swing_ = std::clamp(percent, 0, kMaxSwing) / 100.0 * kStepPpq;
}

void Sequencer::setTrackOffset(int scene, int track, int offset48) noexcept
{
    const auto s = static_cast<std::size_t>(scene & kSceneMask);
    const auto t = static_cast<std::size_t>(track & kTrackMask);
    trackOffset_[s][t] = static_cast<std::int8_t>(std::clamp(offset48, -kMaxOffset, kMaxOffset));
    const unsigned bit = 1u << t;
    offsetTracks_[s] = static_cast<std::uint16_t>(offset48 != 0 ? offsetTracks_[s] | bit : offsetTracks_[s] & ~bit);
}

void Sequencer::setGateSteps(int scene, int track, float steps) noexcept
{
    const float g = steps == steps && steps > 0.0f ? std::clamp(steps, kMinGateSteps, kMaxGateSteps) : 0.0f;
    gate_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(track & kTrackMask)] = g;
}

float Sequencer::gateOf(float trackGate, const notes::LockSet* locks) noexcept
{
    float locked = 0.0f;
    if (trackGate > 0.0f && locks != nullptr && locks->get(static_cast<int>(model::LockSlot::MidiLength), locked))
        return std::clamp(locked, kMinGateSteps, kMaxGateSteps);
    return trackGate;
}

std::int64_t Sequencer::gateFrames(const notes::NoteEvent& step) const noexcept
{
    if (! playing_ || ppf_ <= 0.0 || (step.kind != notes::NoteKind::On && step.kind != notes::NoteKind::Half))
        return 0;
    // The pattern that emitted it: the old one before a switch boundary in this block.
    const int scene = boundary_ && step.frame < boundaryFrame_ ? prev_.scene : cur_.scene;
    const float gate = gateOf(gate_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(step.track & kTrackMask)],
                              step.locks);
    if (gate <= 0.0f)
        return 0;
    const auto frames = std::llround(static_cast<double>(gate) * kStepPpq / ppf_);
    return frames < 1 ? 1 : frames;
}

void Sequencer::clampOff(std::int32_t noteId, std::int64_t at) noexcept
{
    for (int i = 0; i < numOffs_; ++i)
    {
        auto& o = offs_[static_cast<std::size_t>(i)];
        if (o.noteId != noteId)
            continue;
        if (o.at > at)
        {
            o.at = at < clock_ ? clock_ : at;
            std::make_heap(offs_.begin(), offs_.begin() + numOffs_, laterOff<PendingOff, PendingOff>);
        }
        return;
    }
}

void Sequencer::setRecordArmed(bool armed) noexcept
{
    if (armed_ != armed)
    {
        clearSuppress();
        heldKeys_ = {}; // REC off ends the take: a key released later records nothing
    }
    armed_ = armed;
}

void Sequencer::setErase(int track, bool held) noexcept
{
    const auto bit = static_cast<std::uint16_t>(1u << (track & kTrackMask));
    erase_ = static_cast<std::uint16_t>(held ? (erase_ | bit) : (erase_ & ~bit));
}

void Sequencer::push(EngineEvent::Kind kind, int track, int step, int value, int offset48, std::uint8_t origin,
                     RecordPitch pitch, int scene, int pattern) noexcept
{
    if (events_ == nullptr)
        return;
    EngineEvent e;
    e.kind = kind;
    e.track = static_cast<std::uint8_t>(track & kTrackMask);
    e.step = static_cast<std::uint8_t>(step & (base::kStepsPerPattern - 1));
    e.value = static_cast<std::int16_t>(value);
    e.offset48 = static_cast<std::int8_t>(offset48);
    e.origin = origin;
    e.semitones = pitch.semitones;
    e.pitched = pitch.pitched;
    e.slice = pitch.slice;
    e.scene = static_cast<std::int8_t>(scene);
    e.pattern = static_cast<std::int8_t>(pattern);
    events_->pushEvent(e); // a full queue counts the drop
}

// ---- pending Offs ----

void Sequencer::heapPush(const PendingOff& o) noexcept
{
    offs_[static_cast<std::size_t>(numOffs_++)] = o;
    std::push_heap(offs_.begin(), offs_.begin() + numOffs_, laterOff<PendingOff, PendingOff>);
}

Sequencer::PendingOff Sequencer::heapPop() noexcept
{
    std::pop_heap(offs_.begin(), offs_.begin() + numOffs_, laterOff<PendingOff, PendingOff>);
    return offs_[static_cast<std::size_t>(--numOffs_)];
}

bool Sequencer::pushOff(int track, std::int32_t noteId, int frame, notes::NoteRouter& router, bool dry) noexcept
{
    notes::NoteEvent e {};
    e.track = static_cast<std::uint8_t>(track & kTrackMask);
    e.kind = notes::NoteKind::Off;
    e.source = notes::NoteSource::Sequencer;
    e.frame = static_cast<std::uint8_t>(std::clamp(frame, 0, kBlockFrames - 1));
    e.noteId = noteId;
    e.dry = dry;
    if (router.push(e))
    {
        ++pushed_;
        return true;
    }
    ++routerDropped_;
    return false;
}

void Sequencer::scheduleOff(int track, std::int32_t noteId, std::int64_t at, notes::NoteRouter& router, bool dry) noexcept
{
    if (at < clock_ && pushOff(track, noteId, static_cast<int>(at - blockStart_), router, dry))
        return; // inside this block
    if (at < clock_)
        at = clock_; // refused: retried at the next block start
    if (numOffs_ == kMaxPendingOffs)
    {
        const PendingOff first = heapPop(); // the earliest one goes now: never lose an Off
        ++offsForced_;
        if (! pushOff(first.track, first.noteId, 0, router, first.dry))
            heapPush(first); // the router is full too: this one waits (the new one replaces nothing)
        if (numOffs_ == kMaxPendingOffs)
        {
            pushOff(track, noteId, kBlockFrames - 1, router, dry); // no room at all: end it with this block
            return;
        }
    }
    heapPush({at, noteId, static_cast<std::uint8_t>(track & kTrackMask), dry});
}

void Sequencer::flushOffs(notes::NoteRouter& router, std::int64_t until, bool all) noexcept
{
    while (numOffs_ > 0 && (all || offs_[0].at < until))
    {
        const PendingOff& o = offs_[0];
        const int frame = all ? 0 : static_cast<int>(o.at > blockStart_ ? o.at - blockStart_ : 0);
        if (! pushOff(o.track, o.noteId, frame, router, o.dry))
            return; // the router is full: the rest go at the next block start
        heapPop();
    }
}

// ---- playback ----

void Sequencer::collect(const BlockContext& ctx, const BlockBuffers::Timing& timing, notes::NoteRouter& router) noexcept
{
    pushed_ = 0;
    numZeroFades_ = 0;
    if (ctx.startedThisBlock)
        ++starts_; // a new start rolls its steps anew
    const int frames = ctx.frames > 0 ? ctx.frames : kBlockFrames;
    blockStart_ = clock_;
    clock_ += frames;
    const Where now = follow(ctx, timing);
    if (ctx.startedThisBlock)
        decidedValid_ = false; // a start: SHIFT's steps are taken afresh (a locate breaks the chain at decidedEnd_)
    // The run before a pattern switch, for hits heard before it and taken after it (onLiveHit).
    if (ctx.startedThisBlock || ! ctx.playing)
        hasOlder_ = false;
    else if (hasPrev_ && now.first &&
             (now.scene != cur_.scene || now.pattern != cur_.pattern || now.start != cur_.start))
    {
        older_ = cur_;
        hasOlder_ = true;
    }
    // A new run (another pattern, a locate) drops the "recorded this pass" bits of the one that was recording; a start
    // edge keeps them (stopping cleared them; PAD STARTS SEQ set step 1's while stopped).
    if (hasPrev_ && (now.scene != cur_.scene || now.pattern != cur_.pattern ||
                     (now.first && ! ctx.startedThisBlock && now.start != cur_.start)))
        clearSuppress();
    prev_ = cur_;
    const bool hadPrev = hasPrev_;
    cur_ = now;
    hasPrev_ = true;

    const double p0 = ctx.ppqStart, p1 = ctx.ppqEnd;
    playing_ = ctx.playing && p1 > p0;
    preCount_ = timing.preCount;
    p0_ = p0;
    p1_ = p1;
    firstFrame_ = ctx.startedThisBlock ? ctx.startFrame : 0;
    // Include the start PPQ exactly once. Keep p0_ as the origin for timing subsequent steps.
    const double from = playbackBegin(ctx);
    ppf_ = playing_ ? (p1 - p0) / frames : ctx.bpm / (60.0 * sampleRate_);
    boundary_ = false;
    for (auto& k : heldKeys_)
        if (ctx.stoppedThisBlock)
            k = HeldKey {}; // stop ends the take's held keys (the recorder's pass has closed)
        else if (k.noteId != notes::kNoNote && k.waitsForStart && playing_)
        {
            k.onPpq = from; // PAD STARTS SEQ: the key's step starts with the pass
            k.waitsForStart = false;
        }
    if (! playing_)
    {
        decidedValid_ = false;
        clearSources(); // FOLLOW ACTIONS: stopped, every track is back on its own steps
        fenced_ = false;
        flushOffs(router, 0, true); // stop / pause: every note the sequencer started ends now
        if (! ctx.playing && ! preCount_)
            clearSuppress(); // stop ends the pass (the count-in keeps a hit recorded onto step 1)
        return;
    }
    flushOffs(router, clock_, false);

    if (const auto* pd = installed(cur_.scene, cur_.pattern))
    {
        const int len = pd->length > 0 ? pd->length : 1;
        const int n = floorDiv((from - cur_.start + kEpsPpq) / kStepPpq);
        playStep_ = n >= 0 ? base::modNear(n, len) : (cur_.first ? 0 : wrapStep(n, len));
    }
    else
        playStep_ = 0;

    if (preCount_)
        return; // the transport plays the count-in, no pattern (SEQ-044)

    // FOLLOW ACTIONS: a STOP's pass end ends this block's events.
    const double end = fenced_ && fence_ < p1 ? std::max(fence_, from) : p1;
    zeroLockUntil_ = timing.nextSwitchPpq;
    if (fenced_)
        zeroLockUntil_ = std::min(zeroLockUntil_, fence_);
    if (cutPending_ && cutAt_ >= p1)
        zeroLockUntil_ = std::min(zeroLockUntil_, cutAt_);
    fenced_ = false;
    const auto& b = timing.boundary;
    if (b.has && hadPrev && b.ppq > from && b.ppq < end)
    {
        // Old pattern: [p0, B) and frames [0, boundary.frame); new pattern: [B, p1), from boundary.frame on.
        boundary_ = true;
        boundaryFrame_ = b.frame;
        emit(prev_, from, b.ppq, false, router, b.frame);
        emit(cur_, b.ppq, end, true, router, kBlockFrames);
    }
    else if (cutPending_ && cutAt_ > from && cutAt_ < end)
    {
        // FOLLOW ACTIONS: tracks take another pattern's steps at this pass end, split like a switch.
        emit(cur_, from, cutAt_, true, router, kBlockFrames);
        applyCut();
        emit(cur_, cutAt_, end, true, router, kBlockFrames);
    }
    else
    {
        if (cutPending_ && cutAt_ <= from)
            applyCut();
        emit(cur_, from, end, true, router, kBlockFrames);
    }
    if (srcMask_ != 0 && (cur_.scene != srcScene_ || cur_.pattern != srcPattern_))
        clearSources(); // another pattern plays: every track is back on its own steps
}

void Sequencer::setTrackSources(int scene, int pattern, const std::array<std::int8_t, kTracks>& sources,
                                double at) noexcept
{
    if ((scene & kSceneMask) != srcScene_ || (pattern & kPatternMask) != srcPattern_)
    {
        clearSources();
        srcScene_ = scene & kSceneMask;
        srcPattern_ = pattern & kPatternMask;
    }
    for (int t = 0; t < kTracks; ++t)
    {
        const int k = sources[static_cast<std::size_t>(t)];
        srcNext_[static_cast<std::size_t>(t)] = static_cast<std::uint8_t>(k < 0 ? 0 : (k & kPatternMask) + 1);
    }
    cutAt_ = at;
    cutPending_ = true;
}

void Sequencer::applyCut() noexcept
{
    cutPending_ = false;
    std::uint16_t mask = 0;
    for (int t = 0; t < kTracks; ++t)
    {
        const auto i = static_cast<std::size_t>(t);
        if (srcNext_[i] != src_[i])
            srcOrigin_[i] = cutAt_; // FREE / N BARS count from the take-over
        src_[i] = srcNext_[i];
        if (src_[i] != 0)
            mask = static_cast<std::uint16_t>(mask | (1u << t));
    }
    srcMask_ = mask;
}

void Sequencer::clearSources() noexcept
{
    src_.fill(0);
    srcNext_.fill(0);
    srcMask_ = 0;
    srcScene_ = srcPattern_ = -1;
    cutPending_ = false;
}

// The switcher's pass start moves forward by whole passes at every wrap (ScenePatternSwitcher.h, boundary contract):
// the same run, one pass number further per pass. Anything else — another scene or pattern, a start edge, a locate
// backwards, a pass start that is not whole passes later (a length edit the switcher saw first) — begins a new run.
Sequencer::Where Sequencer::follow(const BlockContext& ctx, const BlockBuffers::Timing& timing) const noexcept
{
    Where w {timing.scene & kSceneMask, timing.pattern & kPatternMask, timing.patternStartPpq, 0, true};
    w.origin = w.start;
    // A new run plays from the switch's boundary (CONTINUE: a pass that began before it), else from this block's start
    // (a start edge, a locate), never before its pass (the pre-count).
    w.runStart = std::max(timing.boundary.has ? timing.boundary.ppq : playbackBegin(ctx), w.start);
    // POLYMETER: a start edge on the same pattern (CONTINUE after a pause, play from the top) keeps the phase origin
    // when it is not later than the pass it starts in.
    if (hasPrev_ && ctx.startedThisBlock && w.scene == cur_.scene && w.pattern == cur_.pattern &&
        cur_.origin <= w.start + kEpsPpq)
        w.origin = cur_.origin;
    if (! hasPrev_ || w.scene != cur_.scene || w.pattern != cur_.pattern || ctx.startedThisBlock)
        return w;
    if (w.start == cur_.start)
    {
        w.pass = cur_.pass;
        w.first = cur_.first;
        w.origin = cur_.origin;
        w.runStart = cur_.runStart;
        return w;
    }
    const PatternData* pd = installed(w.scene, w.pattern);
    const double passPpq = (pd != nullptr && pd->length > 0 ? pd->length : kDefaultLength) * kStepPpq;
    const double passes = (w.start - cur_.start) / passPpq;
    const double whole = std::floor(passes + 0.5);
    if (whole >= 1.0 && std::fabs(passes - whole) < 1e-6)
    {
        w.pass = cur_.pass + static_cast<long long>(whole);
        w.first = false;
        w.origin = cur_.origin;
        w.runStart = cur_.runStart;
    }
    return w;
}

double Sequencer::zeroLockScanEnd(double end, double epsilon, bool hasZeroLocks) const noexcept
{
    // Earlier segments in a split already have a different pattern or track source after their end.
    return (hasZeroLocks && end == p1_ ? std::min(end + zeroFadeFrames_ * ppf_, zeroLockUntil_) : end) - epsilon;
}

void Sequencer::queueZeroLockFade(int scene, int track, double at, double from, const notes::LockSet* locks) noexcept
{
    // Use the same rounding as frameAt without clamping a trigger from the next block.
    const int trigger = static_cast<int>((at - p0_) / ppf_ + 1e-6);
    // VoiceHead applies the first gain decrement on the first fade frame.
    const int start = trigger - zeroFadeFrames_ + 1;
    if (start >= frameAt(from, p0_, ppf_) && start < kBlockFrames && numZeroFades_ < zeroFades_.size())
        zeroFades_[numZeroFades_++] = {static_cast<std::uint8_t>(scene), static_cast<std::uint8_t>(track),
                                     static_cast<std::uint8_t>(start), locks};
}

void Sequencer::emit(const Where& w, double a, double b, bool current, notes::NoteRouter& router, int frameEnd) noexcept
{
    const PatternData* pd = installed(w.scene, w.pattern);
    if (pd == nullptr)
    {
        decidedValid_ = false;
        return;
    }
    const int len = pd->length > 0 ? pd->length : 1;
    const double lo = a - kEpsPpq, hi = b - kEpsPpq;
    const unsigned sources = w.scene == srcScene_ && w.pattern == srcPattern_ ? srcMask_ : 0;
    const unsigned gen = genVoice_[static_cast<std::size_t>(w.scene)] & ~static_cast<unsigned>(pd->frozenGenerators);
    const unsigned voiced = pd->tracksWithSteps | gen;
    const unsigned ownTracks = pd->ownGridMask & voiced;
    const unsigned mainTracks = voiced & ~(pd->ownGridMask | sources);
    const double scanHi = zeroLockScanEnd(b, kEpsPpq, (pd->zeroVelocityTracks & mainTracks) != 0);
    const auto dryTracks = midiFxOff_[static_cast<std::size_t>(w.scene)][static_cast<std::size_t>(w.pattern)];
    // MIDI FX SHIFT: each track's steps from where the segment before took them to (decided_), when this one continues it.
    const bool carry = decidedValid_ && w.scene == decidedScene_ && w.pattern == decidedPattern_ &&
                       std::fabs(a - decidedEnd_) < kEpsPpq;
    std::array<double, kTracks> shift {};
    // An unshifted track normally ends at b. Only carry individual end points while SHIFT is active
    // or until playback catches up with points sounded early before the shift was removed.
    const unsigned previous = carry ? aheadTracks_ : 0;
    unsigned ahead = 0, movedTracks = 0;
    for (unsigned pending = earlyTracks_ | previous; pending != 0; pending &= pending - 1)
    {
        const int t = std::countr_zero(pending);
        const auto i = static_cast<std::size_t>(t);
        const auto bit = 1u << t;
        shift[i] = shiftOf(w, t);
        const double from = a - shift[i];
        const double last = (previous & bit) != 0 ? decided_[i] : decidedEnd_;
        const bool moved = carry && decidedSrc_[i] == src_[i] && std::fabs(last - from) > kEpsPpq;
        if (moved)
        {
            segFrom_[i] = last;
            movedTracks |= bit;
        }
        decided_[i] = std::max(moved ? last : from, b - shift[i]);
        if (decided_[i] > b)
            ahead |= bit;
    }
    aheadTracks_ = static_cast<std::uint16_t>(ahead);
    segMoved_ = static_cast<std::uint16_t>(movedTracks);
    decidedSrc_ = src_;
    // Grid steps that can land in [lo, hi): a step fires less than 1 step early (offset −47/48) and less than swing +
    // 1 step late.
    const double early = earlyTracks_ != 0 ? kStepPpq : 0.0; // MIDI FX SHIFT: up to one more step early
    int nLo = static_cast<int>(base::ceilExact((lo - w.start - swing_ - kStepPpq) / kStepPpq));
    int nHi = static_cast<int>(base::ceilExact((scanHi - w.start + kStepPpq + early) / kStepPpq)); // exclusive
    const int nMin = w.first ? 0 : -len; // nothing fires before the run's first pass; else the previous pass's tail
    if (nLo < nMin)
        nLo = nMin;
    if (nHi - nLo > kMaxGridPerSegment)
        nHi = nLo + kMaxGridPerSegment;
    if (current)
        advancePass(w.pass + floorDiv(static_cast<long long>(nLo), len)); // the oldest grid pass that can still fire
    const double p0 = p0_, ppf = ppf_;
    const double offsetPpq = kStepPpq / kOffsetsPerStep;
    const auto& offsets = trackOffset_[static_cast<std::size_t>(w.scene)];
    const auto& gates = gate_[static_cast<std::size_t>(w.scene)];

    const unsigned displaced = pd->stepOffsetTracks | offsetTracks_[static_cast<std::size_t>(w.scene)] | movedTracks;
    for (int n = nLo; mainTracks != 0 && n < nHi; ++n)
    {
        const int s = wrapStep(n, len);
        unsigned tracks = (pd->stepTracks[static_cast<std::size_t>(s)] | gen) & mainTracks;
        if (tracks == 0)
            continue;
        const double gridAt = w.start + n * kStepPpq;
        const double grid = gridAt + ((s & 1) != 0 ? swing_ : 0.0);
        // GENERATE can voice every track on every row. Only offsets and moving shifts can
        // bring an older point into this block. A steady negative SHIFT can pull a future point in.
        if (grid < lo)
            tracks &= displaced;
        else if (grid >= scanHi)
            tracks &= displaced | earlyTracks_;
        if (tracks == 0)
            continue;
        const auto& row = pd->cells[static_cast<std::size_t>(s)];
        const long long pass = current ? w.pass + floorDiv(static_cast<long long>(n), len) : 0;
        auto* suppress = ! current ? nullptr
                         : pass == supBase_ ? &suppress_
                         : pass == supBase_ + 1 ? &suppressNext_ : nullptr;
        for (; tracks != 0; tracks &= tracks - 1)
        {
            const int t = std::countr_zero(tracks);
            const bool stored = (pd->stepTracks[static_cast<std::size_t>(s)] >> t & 1u) != 0;
            StepCell c = row[static_cast<std::size_t>(t)];
            const int off = c.ownOffset() ? c.offset48 : offsets[static_cast<std::size_t>(t)];
            const bool dry = (dryTracks >> t & 1u) != 0;
            const double u = grid + off * offsetPpq; // the step without SHIFT
            double at = u + shift[static_cast<std::size_t>(t)];
            const bool future = at >= hi;
            if (future && (! c.zeroVelocity() || at >= scanHi))
                continue;
            if ((segMoved_ >> t & 1u) == 0)
            {
                if (at < lo)
                    continue;
            }
            else if (u < segFrom_[static_cast<std::size_t>(t)] - kEpsPpq)
                continue;
            else
                at = std::max(at, a); // moved before the segment by a SHIFT made earlier: now
            // Only evaluate the rhythm for a point in this block or an upcoming zero-velocity fade.
            const auto& spec = generative(w.scene, t);
            const bool generate = spec.enabled && (pd->frozenGenerators & (1u << t)) == 0;
            const bool play =
                generate ? generateStep(c, spec, stored, s, len, GenClock::at(gridAt - w.runStart), t) : stored;
            const bool zeroVelocity = c.kind == notes::NoteKind::On && c.zeroVelocity();
            if ((! stored && ! play) || (future && ! zeroVelocity))
                continue;
            if (current)
            {
                if (suppress != nullptr && (*suppress)[static_cast<std::size_t>(t)][s])
                {
                    if (! future)
                        (*suppress)[static_cast<std::size_t>(t)][s] = false; // the live hit already sounded this pass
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
            const int frame = std::max(firstFrame_, frameAt(at, p0, ppf)); // the switcher's rounding (boundary contract)
            if (! future && frame >= frameEnd)
                continue; // the old pattern's events stop before the boundary frame
            const auto* locks = pd->lockOf(c);
            if (! conditionMet(w, t, locks, gridAt))
                continue;
            if (! stepWins(w.scene, t, locks, gridAt, kStepPpq))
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
            // The step's gate: its LENGTH lock, else the track's; a gated note carries its own id for the Off.
            const float gate = c.kind == notes::NoteKind::LockOnly ? 0.0f : gateOf(gates[static_cast<std::size_t>(t)], e.locks);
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
    if ((ownTracks | sources) != 0)
        emitOwn(w, *pd, sources, a, b, current, router, frameEnd); // POLYMETER, FOLLOW ACTIONS' track sources
    decidedEnd_ = b;
    decidedScene_ = w.scene;
    decidedPattern_ = w.pattern;
    decidedValid_ = true;
}

// ---- recording ----

void Sequencer::onLiveHit(const notes::NoteEvent& e, bool pitched) noexcept
{
    if (! armed_ || e.kind != notes::NoteKind::On)
        return;
    const bool repeat = e.source == notes::NoteSource::Repeat;
    if (e.source != notes::NoteSource::Pad && e.source != notes::NoteSource::Midi && ! repeat)
        return; // SEQ-016: pad and MIDI hits are recorded, and the touch strip's REPEAT hits (ours, RIB-008)
    const int track = e.track & kTrackMask;
    // A pitched hit (a MIDI note, a SCALE pad or the touch strip's REPEAT of a held SCALE pad) keeps its semitones.
    RecordPitch pitch {pitched, pitched ? e.semitones : std::int8_t {0}};
    // A SLICE-mode pad carries its slice as a slice-number lock (voice/SlicePadLocks.h): the step records it, so that
    // it replays the slice that was heard.
    if (float slice = 0.0f;
        e.locks != nullptr && e.locks->get(static_cast<int>(model::LockSlot::Slice), slice) && slice >= 0.0f)
        pitch.slice = static_cast<std::int8_t>(std::min(static_cast<int>(slice + 0.5f), 127));
    // A repeat is recorded into the running pass only: it never starts the transport or fills a count-in. Its
    // recordFrames is 0, or (a quantised pad press played late) back to the grid line it belongs to.
    if (repeat && (! playing_ || preCount_))
        return;
    const bool midi = e.source == notes::NoteSource::Midi;
    const std::uint8_t origin = repeat ? EngineEvent::kOriginRepeat
                                : midi ? EngineEvent::kOriginMidi
                                       : EngineEvent::kOriginLive;
    if (preCount_)
    {
        // SEQ-044 (our choice): a hit late in the count-in (closer to step 1 than to the count-in's last grid point) is
        // recorded onto step 1 of the first pass, which starts at PPQ 0.
        const Where first {cur_.scene, cur_.pattern, 0.0, 0, true};
        const double hit = p0_ + (e.frame + e.recordFrames) * ppf_; // where it was heard
        holdKey(e, record(track, e.velocity, hit, first, true, origin, pitch), first, hit, false);
        return;
    }
    if (! playing_)
    {
        if (! padStarts_)
            return;
        // SEQ-047: the first hit while stopped starts the transport and is recorded on step 1 (it sounded now, so
        // step 1 must not sound again when the pass starts).
        startRequest_ = true;
        if (const auto* pd = installed(cur_.scene, cur_.pattern); ownGrid(pd, track)) // POLYMETER: the loop's start
        {
            ownFirst_ = static_cast<std::uint16_t>(ownFirst_ | (1u << track));
            const int first = pd->grids[static_cast<std::size_t>(track)].start;
            push(EngineEvent::Kind::RecordedHit, track, first, e.velocity, 0, origin, pitch, cur_.scene, cur_.pattern);
            holdKey(e, first, cur_, 0.0, true); // a MIDI key's length counts from the pass's start
            return;
        }
        suppress_[static_cast<std::size_t>(track)][0] = true;
        push(EngineEvent::Kind::RecordedHit, track, 0, e.velocity, 0, origin, pitch, cur_.scene, cur_.pattern);
        holdKey(e, 0, cur_, 0.0, true);
        return;
    }
    // Where the hit was heard (a pad's recordFrames: the output latency back, Engine::heardOffset), not where the
    // render is when the engine takes it.
    const int at = e.frame + e.recordFrames;
    const double hit = p0_ + at * ppf_;
    const bool before = boundary_ && at < boundaryFrame_; // recorded into the old pattern's grid
    if (! before && hasOlder_ && cur_.first && hit < cur_.start - kEpsPpq)
    {
        // heard before the switch
        holdKey(e, record(track, e.velocity, hit, older_, false, origin, pitch), older_, hit, false);
        return;
    }
    const Where& w = before ? prev_ : cur_;
    holdKey(e, record(track, e.velocity, hit, w, ! before, origin, pitch), w, hit, false);
}

void Sequencer::holdKey(const notes::NoteEvent& e, int step, const Where& w, double onPpq, bool waitsForStart) noexcept
{
    const bool pad = e.source == notes::NoteSource::Pad;
    if (step < 0 || (e.source != notes::NoteSource::Midi && ! pad) || e.noteId == notes::kNoNote ||
        gate_[static_cast<std::size_t>(w.scene)][static_cast<std::size_t>(e.track & kTrackMask)] <= 0.0f)
        return; // not a note track's key or pad (a sample track has no LENGTH)
    for (auto& k : heldKeys_)
        if (k.noteId == notes::kNoNote)
        {
            k = HeldKey {e.noteId,
                         onPpq,
                         static_cast<std::uint8_t>(e.track & kTrackMask),
                         static_cast<std::uint8_t>(step),
                         static_cast<std::int8_t>(w.scene),
                         static_cast<std::int8_t>(w.pattern),
                         waitsForStart,
                         pad ? EngineEvent::kOriginLive : EngineEvent::kOriginMidi};
            return;
        }
}

void Sequencer::onLiveRelease(const notes::NoteEvent& e) noexcept
{
    if (e.noteId == notes::kNoNote)
        return;
    for (auto& k : heldKeys_)
    {
        if (k.noteId != e.noteId)
            continue;
        if (armed_ && playing_ && events_ != nullptr && ! k.waitsForStart)
        {
            EngineEvent ev;
            ev.kind = EngineEvent::Kind::RecordedLength;
            ev.track = k.track;
            ev.step = k.step;
            ev.origin = k.origin; // a MIDI IN key's, or a pad's (the recorder keeps it on a PLUGIN track)
            ev.scene = k.scene;
            ev.pattern = k.pattern;
            const double released = p0_ + (e.frame + e.recordFrames) * ppf_;
            ev.amount = static_cast<float>((released - k.onPpq) / kStepPpq);
            events_->pushEvent(ev);
        }
        k = HeldKey {};
        return;
    }
}

int Sequencer::record(int track, int velocity, double hitPpq, const Where& w, bool current, std::uint8_t origin,
                      RecordPitch pitch) noexcept
{
    const PatternData* pd = installed(w.scene, w.pattern);
    if (ownGrid(pd, track))
        return recordOwn(track, velocity, hitPpq, w, *pd, current, origin, pitch); // POLYMETER
    const int len = pd != nullptr && pd->length > 0 ? pd->length : kDefaultLength;
    const double steps = (hitPpq - w.start) / kStepPpq;
    // Before the run's first step (the count-in's end, the sub-frame before a RESTART boundary): quantised as the end
    // of a "pass −1", kept only when it lands on step 1 (wrapped); up to one step early. In a later pass a hit before
    // the pass start (heard before the wrap, taken after it) is the previous pass's: the grid continues.
    const bool early = steps < 0.0 && w.first;
    if (early && steps < -1.0)
        return -1;
    const double passBase = early ? -static_cast<double>(len) : std::floor(steps / len) * len;
    const double pos = steps - passBase; // 0 ≤ pos < len
    const double swingSteps = swing_ / kStepPpq;
    const auto q = quantizeHit(pos, len, gridIn48ths(quantize_, len), swingSteps);
    if (early && ! q.wrapped)
        return -1; // closer to the count-in than to step 1: nothing to record into

    // When does the stored trigger play? (in steps from this pass's start; a wrapped one in the next pass)
    const bool offsetLocked = q.offset48 != 0; // the recorder writes an OFF SET lock only for a non-zero offset
    const auto& offsets = trackOffset_[static_cast<std::size_t>(w.scene)];
    const int off = offsetLocked ? q.offset48 : offsets[static_cast<std::size_t>(track)];
    const double plays = (q.wrapped ? len : 0) + q.step + ((q.step & 1) != 0 ? swingSteps : 0.0) +
                         static_cast<double>(off) / kOffsetsPerStep;
    if (current && plays > pos + 1e-9 && ! (early && plays < len)) // (early: a negative offset never plays in pass 0)
    {
        const long long n = static_cast<long long>(passBase) + q.step + (q.wrapped ? len : 0); // its grid index
        const long long pass = w.pass + floorDiv(n, len);
        if (pass == supBase_)
            suppress_[static_cast<std::size_t>(track)][q.step] = true;
        else if (pass == supBase_ + 1)
            suppressNext_[static_cast<std::size_t>(track)][q.step] = true;
    }
    push(EngineEvent::Kind::RecordedHit, track, q.step, velocity, q.offset48, origin, pitch, w.scene, w.pattern);
    return q.step;
}
void Sequencer::exchangeTracks(int scene, int a, int b, bool live) noexcept
{
    const auto s = static_cast<std::size_t>(scene & kSceneMask);
    a &= kTrackMask;
    b &= kTrackMask;
    if (a == b)
        return;
    const auto i = static_cast<std::size_t>(a), j = static_cast<std::size_t>(b);
    std::swap(trackOffset_[s][i], trackOffset_[s][j]);
    offsetTracks_[s] = exchangeBits(offsetTracks_[s], a, b);
    std::swap(gate_[s][i], gate_[s][j]);
    std::swap(condition_[s][i], condition_[s][j]);
    std::swap(prob_[s][i], prob_[s][j]);
    std::swap(gen_[s][i], gen_[s][j]);
    genVoice_[s] = exchangeBits(genVoice_[s], a, b);
    if (! live)
        return;
    std::swap(suppress_[i], suppress_[j]);
    std::swap(suppressNext_[i], suppressNext_[j]);
    std::swap(ownSuppress_[i], ownSuppress_[j]);
    aheadTracks_ = exchangeBits(aheadTracks_, a, b);
    std::swap(decided_[i], decided_[j]); // what SHIFT took of the steps goes with them
    ownFirst_ = exchangeBits(ownFirst_, a, b);
    if (srcScene_ == static_cast<int>(s)) // FOLLOW ACTIONS: the steps each track plays move with it
    {
        std::swap(src_[i], src_[j]);
        std::swap(srcNext_[i], srcNext_[j]);
        std::swap(srcOrigin_[i], srcOrigin_[j]);
        std::swap(decidedSrc_[i], decidedSrc_[j]);
        srcMask_ = exchangeBits(srcMask_, a, b);
    }
    for (int k = 0; k < numOffs_; ++k) // the heap orders by time only: renaming tracks keeps it valid
    {
        auto& o = offs_[static_cast<std::size_t>(k)];
        o.track = static_cast<std::uint8_t>(exchangedTrack(o.track, a, b));
    }
    for (auto& k : heldKeys_)
        if (k.noteId != notes::kNoNote && k.scene == scene)
            k.track = static_cast<std::uint8_t>(exchangedTrack(k.track, a, b));
}
} // namespace engine::seq
