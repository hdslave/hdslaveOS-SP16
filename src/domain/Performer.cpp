#include "domain/Performer.h"

#include "domain/MuteMemory.h"
#include "domain/StepEdits.h"

#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/EngineEvent.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/seq/ChainPlan.h"
#include "engine/seq/ScenePatternSwitcher.h"
#include "model/MusicTime.h"
#include "model/Project.h"
#include "model/RibbonLaw.h"
#include "model/Scales.h"
#include "model/TrackLoop.h"
#include "params/Params.h"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace domain
{
namespace
{
using engine::TransportCmd;
using engine::bridge::ControlId;
using params::ParamId;

static_assert(static_cast<int>(PadMode::Scale) == static_cast<int>(engine::notes::PadMode::Scale) &&
              static_cast<int>(PadMode::Track) == static_cast<int>(engine::notes::PadMode::Track) &&
              static_cast<int>(PadMode::Mute) == static_cast<int>(engine::notes::PadMode::Mute) &&
              static_cast<int>(PadMode::Slice) == static_cast<int>(engine::notes::PadMode::Slice));

constexpr std::string_view kRecordLabel = "RECORD"; // edit::CommandGroup's recording-pass label
// The panel range is 4 steps through eight bars (four in BAR MODE 4 BARS). Native files may hold 1–128 steps.
constexpr int kMinLength = 4;

int wrap(int v, int n) noexcept { return ((v % n) + n) % n; }
base::SceneIndex sceneOf(int s) noexcept { return base::SceneIndex {wrap(s, base::kScenes)}; }
base::TrackIndex trackOf(int t) noexcept { return base::TrackIndex {wrap(t, base::kTracks)}; }
base::PatternIndex patternOf(int p) noexcept { return base::PatternIndex {wrap(p, base::kPatterns)}; }

const model::Track& trackAt(const model::Project& p, int s, int t) noexcept
{
    return p.scenes[static_cast<std::size_t>(wrap(s, base::kScenes))].tracks[static_cast<std::size_t>(wrap(t, base::kTracks))];
}
const model::Pattern& patternAt(const model::Project& p, int s, int q) noexcept
{
    return p.scenes[static_cast<std::size_t>(wrap(s, base::kScenes))].patterns[static_cast<std::size_t>(wrap(q, base::kPatterns))];
}

} // namespace

Performer::Performer(edit::CommandBus& bus, engine::bridge::EngineBridge* bridge)
    : bus_(bus), bridge_(bridge), tap_(std::make_unique<model::musictime::TapTempo>())
{
}

Performer::~Performer() = default;

// ---- touch strip, MAIN VOLUME -------------------------------------------------------------------------------------

void Performer::setStripMode(int mode) noexcept
{
    if (mode < 0 || mode > static_cast<int>(model::ribbon::Mode::Scratch) || mode == stripMode_)
        return;
    stripMode_ = mode;
    stripHold_ = false;
    stripLatched_ = -1;
    if (bridge_ != nullptr)
        bridge_->control(ControlId::RibbonMode, static_cast<float>(stripMode_));
}

void Performer::nextStripMode() noexcept
{
    setStripMode(static_cast<int>(model::ribbon::nextMode(static_cast<model::ribbon::Mode>(stripMode_))));
}

void Performer::toggleScratchMode() noexcept
{
    setStripMode(static_cast<int>(stripScratch() ? model::ribbon::Mode::Pitch : model::ribbon::Mode::Scratch));
}

void Performer::toggleStripHold() noexcept
{
    stripHold_ = ! stripHold_;
    if (! stripHold_)
        stripLatched_ = -1;
    if (bridge_ != nullptr)
        bridge_->control(ControlId::RibbonHold, 0.0f, stripHold_);
}

void Performer::strip(int position, bool contact) noexcept
{
    const int p = model::ribbon::clampPosition(position);
    if (contact)
        stripPos_ = p;
    else if (stripContact_ && stripHold_)
        stripLatched_ = stripPos_; // HOLD keeps the last value and its LEDs (RIB-005)
    stripContact_ = contact;
    if (bridge_ != nullptr)
        bridge_->control(ControlId::RibbonStrip, static_cast<float>(stripPos_), contact);
}

void Performer::setStripApplyTo(int applyTo) noexcept
{
    const int v = std::clamp(applyTo, 0, static_cast<int>(model::ribbon::ApplyTo::AllTracks));
    if (v == stripApplyTo_)
        return;
    stripApplyTo_ = v;
    if (bridge_ != nullptr)
        bridge_->control(ControlId::RibbonApplyTo, static_cast<float>(v));
}

bool Performer::stripScratch() const noexcept
{
    return stripMode_ == static_cast<int>(model::ribbon::Mode::Scratch);
}

void Performer::setStripRepeatZones(int zones) noexcept
{
    stripRepeatZones_ = static_cast<int>(model::ribbon::repeatZonesOf(zones));
}

void Performer::setMainVolume(int value) noexcept
{
    const int v = std::clamp(value, 0, 1023);
    if (v == mainVolume_)
        return;
    mainVolume_ = v;
    if (bridge_ != nullptr)
        bridge_->control(ControlId::MainKnob, static_cast<float>(v));
}

int Performer::stripPosition() const noexcept
{
    return stripContact_ ? stripPos_ : (stripHold_ ? stripLatched_ : -1);
}

std::uint8_t Performer::stripLeds() const noexcept
{
    const int p = stripPosition();
    return model::ribbon::ledMask(static_cast<model::ribbon::Mode>(stripMode_), p < 0 ? 0 : p, p >= 0,
                                  static_cast<model::ribbon::RepeatZones>(stripRepeatZones_));
}

// ---- pads ---------------------------------------------------------------------------------------------------------

int Performer::padPress(int pad, int rawVelocity) noexcept
{
    if (pad < 0 || pad >= base::kPads || bridge_ == nullptr)
        return 0;
    const int v = padVelocity(rawVelocity, feel_);
    if (v <= 0 || direct_)
        return v;
    engine::notes::LiveNote n;
    n.pad = static_cast<std::int8_t>(pad);
    n.track = static_cast<std::uint8_t>(pad);
    n.velocity = static_cast<std::uint8_t>(v);
    return bridge_->postNote(n) ? v : 0;
}

std::array<std::uint8_t, 128> Performer::identityPressure() noexcept
{
    std::array<std::uint8_t, 128> t {};
    for (std::size_t i = 0; i < t.size(); ++i)
        t[i] = static_cast<std::uint8_t>(i);
    return t;
}

void Performer::setPressureFeel(const PressureFeel& feel) noexcept
{
    if (feel == pressureFeel_)
        return;
    pressureFeel_ = feel;
    for (std::size_t i = 0; i < pressureTable_.size(); ++i)
        pressureTable_[i] = static_cast<std::uint8_t>(shapePressure(static_cast<int>(i), feel));
}

void Performer::padPressure(int pad, int pressure) noexcept
{
    if (pad < 0 || pad >= base::kPads || bridge_ == nullptr)
        return;
    engine::notes::LiveNote n;
    n.pad = static_cast<std::int8_t>(pad);
    n.velocity = pressureTable_[static_cast<std::size_t>(std::clamp(pressure, 0, 127))]; // lint-ok: MIDI pressure range
    n.pressure = true;
    bridge_->postNote(n);
}

void Performer::padRelease(int pad) noexcept
{
    if (pad < 0 || pad >= base::kPads || bridge_ == nullptr || direct_)
        return;
    engine::notes::LiveNote n;
    n.pad = static_cast<std::int8_t>(pad);
    n.track = static_cast<std::uint8_t>(pad);
    n.velocity = 0; // the engine releases the note the press started, whatever the mode is now
    bridge_->postNote(n);
}

void Performer::setPadMode(PadMode m) noexcept
{
    mode_ = m;
    if (bridge_ != nullptr)
        bridge_->control(ControlId::PadMode, static_cast<float>(m), silent_);
}

void Performer::setPadsSilent(bool silent) noexcept
{
    if (silent == silent_)
        return;
    silent_ = silent;
    setPadMode(mode_);
}

void Performer::setSelected(int track) noexcept
{
    selected_ = wrap(track, base::kTracks);
    if (bridge_ != nullptr)
        bridge_->control(ControlId::SelectedTrack, 0.0f, false, selected_);
}

void Performer::setShift(bool held) noexcept
{
    if (held == shift_)
        return;
    shift_ = held;
    if (bridge_ != nullptr)
        bridge_->control(ControlId::Shift, 0.0f, held);
}

// ---- transport ----------------------------------------------------------------------------------------------------

void Performer::transportCmd(int kind, double value) noexcept
{
    postedAt_ = feedBlocks_;
    if (bridge_ != nullptr)
        bridge_->transport(static_cast<TransportCmd::Kind>(kind), value);
}

void Performer::play()
{
    switch (state_)
    {
    case TransportState::Stopped:
    {
        const int bars = recArmed_ ? preCount_ : 0; // SEQ-044: the pre-count runs when recording from stop
        transportCmd(TransportCmd::Play, static_cast<double>(bars));
        state_ = bars > 0 ? TransportState::PreCount : TransportState::Playing;
        break;
    }
    case TransportState::Playing:
        transportCmd(TransportCmd::Pause, 0.0); // PLAY while playing pauses (SEQ-006)
        state_ = TransportState::Paused;
        break;
    case TransportState::Paused:
        transportCmd(TransportCmd::Continue, 0.0);
        state_ = TransportState::Playing;
        break;
    case TransportState::PreCount: // PLAY during the count-in cancels it
        transportCmd(TransportCmd::Stop, 1.0);
        state_ = TransportState::Stopped;
        break;
    }
}

void Performer::stop()
{
    // STOP returns to step 1 and cuts loops; pressed again while stopped it cuts the remaining voices and FX tails.
    if (state_ == TransportState::Stopped)
        transportCmd(TransportCmd::HardStop, 0.0);
    else
        transportCmd(TransportCmd::Stop, 1.0);
    state_ = TransportState::Stopped;
}

void Performer::toggleRecArm()
{
    recArmed_ = ! recArmed_;
    if (bridge_ != nullptr)
        bridge_->control(ControlId::RecordArm, 0.0f, recArmed_);
}

std::optional<double> Performer::tap(double nowMs)
{
    const auto bpm = tap_->tap(nowMs);
    if (! bpm)
        return std::nullopt;
    const double b = model::musictime::clampBpm(*bpm);
    bus_.execute(std::make_unique<edit::SetParam>(ParamId::ProjectTempo, base::Scope::project(), b));
    return b;
}

void Performer::nudge(int direction, bool held) noexcept
{
    const int dir = direction > 0 ? 1 : (direction < 0 ? -1 : 0);
    int next = nudge_;
    if (held)
        next = dir;
    else if (nudge_ == dir)
        next = 0; // releasing the other side's key keeps the held one
    if (next == nudge_)
        return;
    nudge_ = next;
    if (bridge_ != nullptr)
        bridge_->control(ControlId::Nudge, static_cast<float>(nudge_));
}

void Performer::erase(int track, bool held) noexcept
{
    if (bridge_ != nullptr)
        bridge_->control(ControlId::Erase, 0.0f, held, wrap(track, base::kTracks));
}

void Performer::observe(bool playing, int scene, int pattern, std::uint64_t blocks) noexcept
{
    feedBlocks_ = blocks;
    if (blocks == 0)
        return; // no engine block yet: the model's current scene / pattern count
    feedScene_ = wrap(scene, base::kScenes);
    feedPattern_ = wrap(pattern, base::kPatterns);
    if (pendingPattern_ >= 0 && feedScene_ == pendingScene_ && feedPattern_ == pendingPattern_)
        pendingScene_ = pendingPattern_ = -1; // the switch happened
    if (blocks < postedAt_ + kSettleBlocks)
        return; // the engine may not have seen our last command yet
    if (playing && (state_ == TransportState::Stopped || state_ == TransportState::Paused))
        state_ = TransportState::Playing; // started elsewhere (MIDI START, a project open)
    else if (playing && state_ == TransportState::PreCount)
        state_ = TransportState::Playing;
    else if (! playing && state_ == TransportState::Playing)
        state_ = TransportState::Stopped; // stopped elsewhere
}

void Performer::observeQueued(int scene, int pattern) noexcept
{
    if (feedBlocks_ == 0 || feedBlocks_ < postedAt_ + kSettleBlocks)
        return; // our own request may not be in the feed yet
    if (pattern < 0)
    {
        pendingScene_ = pendingPattern_ = -1;
        return;
    }
    pendingScene_ = scene >= 0 ? wrap(scene, base::kScenes) : currentScene();
    pendingPattern_ = wrap(pattern, base::kPatterns);
}

// ---- scenes and patterns ------------------------------------------------------------------------------------------

int Performer::currentScene() const noexcept
{
    return feedScene_ >= 0 ? feedScene_ : wrap(bus_.project().settings.currentScene, base::kScenes);
}

int Performer::currentPattern() const noexcept
{
    return feedPattern_ >= 0 ? feedPattern_ : wrap(bus_.project().settings.currentPattern, base::kPatterns);
}

void Performer::requestPattern(int scene, int pattern)
{
    scene = wrap(scene, base::kScenes);
    pattern = wrap(pattern, base::kPatterns);
    const bool current = scene == currentScene() && pattern == currentPattern();
    if (bridge_ != nullptr)
        bridge_->post(engine::bridge::SwitchMsg {engine::bridge::SwitchOp::Request, static_cast<std::uint8_t>(scene),
                                                 static_cast<std::uint8_t>(pattern), false, 0.0f});
    postedAt_ = feedBlocks_;
    if (current)
        pendingScene_ = pendingPattern_ = -1; // the current pattern again cancels a pending switch (SCN-021)
    else
    {
        pendingScene_ = scene;
        pendingPattern_ = pattern;
    }
}

void Performer::setChain(int scene, int first, int last)
{
    scene = wrap(scene, base::kScenes);
    first = std::clamp(first, 0, base::kPatterns - 1);
    last = std::clamp(last, first, base::kPatterns - 1);
    requestPattern(scene, first); // the chain starts on its first pattern (the engine waits for this switch)
    auto plan = std::make_unique<engine::seq::ChainPlan>();
    plan->scene = static_cast<std::uint8_t>(scene);
    plan->length = static_cast<std::uint8_t>(last - first + 1);
    for (int i = 0; i < plan->length; ++i)
        plan->patterns[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(first + i);
    if (bridge_ != nullptr)
        bridge_->install(engine::bridge::InstallKind::Chain, 0, 0, std::move(plan));
    postedAt_ = feedBlocks_;
    chainScene_ = scene;
    chainFirst_ = first;
    chainLast_ = last;
    chainNext_ = -1;
}

void Performer::chainNext(int scene, int pattern)
{
    if (! hasChain() || wrap(scene, base::kScenes) != chainScene_)
        return;
    pattern = wrap(pattern, base::kPatterns);
    if (bridge_ != nullptr)
        bridge_->post(engine::bridge::SwitchMsg {engine::bridge::SwitchOp::ChainNext,
                                                 static_cast<std::uint8_t>(chainScene_),
                                                 static_cast<std::uint8_t>(pattern), false, 0.0f});
    postedAt_ = feedBlocks_;
    chainNext_ = pattern;
}

void Performer::clearChain()
{
    if (! hasChain())
        return;
    if (bridge_ != nullptr)
        bridge_->install(engine::bridge::InstallKind::Chain, 0, 0, std::make_unique<engine::seq::ChainPlan>());
    postedAt_ = feedBlocks_;
    chainScene_ = chainFirst_ = chainLast_ = chainNext_ = -1;
}

void Performer::observeChain(bool active, int next) noexcept
{
    if (feedBlocks_ == 0 || feedBlocks_ < postedAt_ + kSettleBlocks)
        return; // our own plan may not be in the feed yet
    if (! active)
        chainScene_ = chainFirst_ = chainLast_ = -1;
    chainNext_ = active && next >= 0 ? wrap(next, base::kPatterns) : -1;
}

// ---- edits --------------------------------------------------------------------------------------------------------

bool Performer::toggleMute(int scene, int track)
{
    const auto& p = bus_.project();
    const int pattern = currentPattern();
    auto edit = mutes::set(p, memory_, mutes::Flag::Mute, scene, pattern, track,
                           ! mutes::on(p, mutes::Flag::Mute, scene, pattern, track));
    if (! edit)
        return false;
    bus_.execute(std::move(edit));
    return true;
}

bool Performer::toggleSolo(int scene, int track)
{
    const auto& p = bus_.project();
    const int pattern = currentPattern();
    auto edit = mutes::set(p, memory_, mutes::Flag::Solo, scene, pattern, track,
                           ! mutes::on(p, mutes::Flag::Solo, scene, pattern, track));
    if (! edit)
        return false;
    bus_.execute(std::move(edit));
    return true;
}

bool Performer::armMutes(int scene, std::uint16_t picked)
{
    const auto& p = bus_.project();
    const int pattern = currentPattern();
    const auto muted = [&](int t) { return mutes::on(p, mutes::Flag::Mute, scene, pattern, t); };
    const bool running = state_ == TransportState::Playing || state_ == TransportState::PreCount;
    const bool hadArmed = muteArmed();
    if (bridge_ == nullptr || ! running)
    {
        // Stopped: no pass to wait for — the picked tracks change now (one undo step).
        constexpr std::uint16_t allTracks = 0xffffu;
        if (hadArmed && bridge_ != nullptr && ! bridge_->post(engine::bridge::MuteArmMsg {allTracks, 0, 0}))
            return false;
        armMute_ = armUnmute_ = 0;
        std::uint16_t set = 0, clear = 0;
        for (int t = 0; t < base::kTracks; ++t)
            if ((picked >> t) & 1u)
                (muted(t) ? clear : set) |= static_cast<std::uint16_t>(1u << t);
        auto edit = mutes::change(p, memory_, mutes::Flag::Mute, scene, pattern, set, clear, "MUTE");
        if (! edit)
            return hadArmed;
        bus_.execute(std::move(edit));
        return true;
    }
    std::uint16_t mute = 0, unmute = 0;
    for (int t = 0; t < base::kTracks; ++t)
        if ((picked >> t) & 1u)
        {
            const auto bit = static_cast<std::uint16_t>(1u << t);
            // A track armed before keeps its action; a new one flips what it is now.
            const bool toUnmute = ((armMute_ | armUnmute_) & bit) != 0 ? (armUnmute_ & bit) != 0 : muted(t);
            (toUnmute ? unmute : mute) |= bit;
        }
    const auto changed = static_cast<std::uint16_t>((mute ^ armMute_) | (unmute ^ armUnmute_));
    const bool toPattern = memory_ == model::mutes::Memory::Pattern;
    if (changed != 0 && ! bridge_->post(engine::bridge::MuteArmMsg {changed, mute, unmute, toPattern}))
        return false;
    if (changed != 0)
        latchMemory_ = memory_; // the engine lands every armed track with it
    armMute_ = mute;
    armUnmute_ = unmute;
    if (hadArmed && ! muteArmed())
        armCanceled_ = true;
    return hadArmed || muteArmed();
}

bool Performer::onEngineEvent(const engine::EngineEvent& e)
{
    using Kind = engine::EngineEvent::Kind;
    if (e.kind != Kind::MuteLatch)
        return false;
    if (e.origin == engine::EngineEvent::kLatchCanceled)
    {
        if (muteArmed())
            armCanceled_ = true;
        armMute_ = armUnmute_ = 0;
        return true;
    }
    const auto muted = static_cast<std::uint16_t>(e.value), unmuted = e.unmuted;
    armMute_ = static_cast<std::uint16_t>(armMute_ & ~(muted | unmuted)); // these landed
    armUnmute_ = static_cast<std::uint16_t>(armUnmute_ & ~(muted | unmuted));
    const int scene = e.scene >= 0 ? e.scene : currentScene();
    const int pattern = e.pattern >= 0 ? e.pattern : currentPattern();
    // The engine applied the same rule to its own layers (Engine::landMutes): one undo step.
    if (auto edit = mutes::change(bus_.project(), latchMemory_, mutes::Flag::Mute, scene, pattern, muted, unmuted, "MUTE"))
        bus_.execute(std::move(edit));
    return true;
}

bool Performer::muteOthers(int scene, int track)
{
    const auto& p = bus_.project();
    const int me = wrap(track, base::kTracks);
    const int pattern = currentPattern();
    const auto muted = [&](int t) { return mutes::on(p, mutes::Flag::Mute, scene, pattern, t); };
    bool othersMuted = true;
    for (int t = 0; t < base::kTracks; ++t)
        if (t != me && ! muted(t))
            othersMuted = false;
    // The others all muted (and this one playing): the same gesture again unmutes every track (A p.89).
    const bool unmuteAll = othersMuted && ! muted(me);
    std::uint16_t set = 0, clear = 0;
    for (int t = 0; t < base::kTracks; ++t)
    {
        const bool want = unmuteAll ? false : t != me;
        if (muted(t) != want)
            (want ? set : clear) |= static_cast<std::uint16_t>(1u << t);
    }
    auto edit = mutes::change(p, memory_, mutes::Flag::Mute, scene, pattern, set, clear, "MUTE");
    if (! edit)
        return false;
    bus_.execute(std::move(edit));
    return true;
}

bool Performer::clearTriggers(int scene, int pattern, int track)
{
    const auto& src = patternAt(bus_.project(), scene, pattern);
    const int ti = wrap(track, base::kTracks);
    const auto t = static_cast<std::size_t>(ti);
    const bool anyCell = std::any_of(src.cells[t].begin(), src.cells[t].end(), [](const model::StepCell& c) { return ! c.empty(); });
    const bool anyLock = std::any_of(src.locks.begin(), src.locks.end(), [&](const model::StepLock& l) { return l.track == ti; });
    if (! anyCell && ! anyLock)
        return false;
    auto copy = std::make_unique<model::Pattern>(src);
    copy->cells[t] = {};
    std::erase_if(copy->locks, [&](const model::StepLock& l) { return l.track == ti; });
    bus_.execute(edit::makeExchange("CLEAR TRIGGERS", edit::patternSlot(sceneOf(scene), patternOf(pattern)), std::move(copy)));
    return true;
}

bool Performer::setPatternLength(int scene, int pattern, int steps)
{
    const int n = std::clamp(steps, kMinLength, maxPatternSteps());
    const auto& src = patternAt(bus_.project(), scene, pattern);
    if (model::playedSteps(src.length, maxPatternSteps()) == n)
        return false; // as it plays already (4 BARS: a longer stored LENGTH stays for 8 BARS)
    auto copy = std::make_unique<model::Pattern>(src);
    // The added steps repeat the active pattern, including the locks attached to each step.
    const int length = src.length;
    if (n > length && length > 0)
    {
        for (auto& cells : copy->cells)
            for (int s = length; s < n; ++s)
                cells[static_cast<std::size_t>(s)] = cells[static_cast<std::size_t>(s % length)];

        // Keep the original prefix and any stored locks beyond the new end. Replace the filled span in step order.
        const auto prefixEnd = std::ranges::lower_bound(src.locks, length, {}, &model::StepLock::step);
        const auto tail = std::ranges::lower_bound(src.locks, n, {}, &model::StepLock::step);
        copy->locks.resize(static_cast<std::size_t>(prefixEnd - src.locks.begin()));
        for (int first = length; first < n; first += length)
            for (auto lock = src.locks.begin(); lock != prefixEnd && first + lock->step < n; ++lock)
            {
                auto repeated = *lock;
                repeated.step = static_cast<std::uint8_t>(first + lock->step);
                copy->locks.push_back(repeated);
            }
        copy->locks.insert(copy->locks.end(), tail, src.locks.end());
    }
    copy->length = n;
    bus_.execute(edit::makeExchange("PATTERN LENGTH", edit::patternSlot(sceneOf(scene), patternOf(pattern)), std::move(copy)));
    return true;
}

bool Performer::toggleStep(int scene, int pattern, int track, int step)
{
    if (step < 0 || step >= base::kStepsPerPattern)
        return false;
    const auto& cell =
        patternAt(bus_.project(), scene, pattern).cells[static_cast<std::size_t>(wrap(track, base::kTracks))]
                                                       [static_cast<std::size_t>(step)];
    const bool set = cell.trig == model::Trig::Full || cell.trig == model::Trig::Half;
    return setStepTrigger(scene, pattern, track, step, ! set, stepTrig_);
}

bool Performer::setStepTrigger(int scene, int pattern, int track, int step, bool on, int entry)
{
    if (step < 0 || step >= base::kStepsPerPattern || entry < 1 || entry > 3)
        return false;
    const auto& src = patternAt(bus_.project(), scene, pattern);
    model::StepCell cell = src.cells[static_cast<std::size_t>(wrap(track, base::kTracks))][static_cast<std::size_t>(step)];
    const bool set = cell.trig == model::Trig::Full || cell.trig == model::Trig::Half;
    if (on == set || (on && cell.trig == static_cast<model::Trig>(entry)))
        return false;
    cell.trig = on ? static_cast<model::Trig>(entry) : model::Trig::Off;
    edit::StepAt at {sceneOf(scene), patternOf(pattern), trackOf(track), step};
    bus_.execute(std::make_unique<edit::SetStepCell>(at, cell, edit::Coalesce::No));
    return true;
}

bool Performer::undo()
{
    return ! bus_.inGroup() && bus_.undo(); // a recording pass is one undo step: not while it is open
}

bool Performer::redo()
{
    return ! bus_.inGroup() && bus_.redo();
}

bool Performer::undoRecordingPass()
{
    if (bus_.inGroup())
        bus_.endGroup(); // SHIFT + REC while recording ends the pass first
    if (bus_.undoLabel() != kRecordLabel)
        return false;
    return bus_.undo();
}

// ---- queries ------------------------------------------------------------------------------------------------------

TrackLook Performer::track(int scene, int track) const noexcept
{
    const auto& t = trackAt(bus_.project(), scene, track);
    TrackLook l;
    l.colour = wrap(t.colour, base::kTracks);
    l.muted = mutes::on(bus_.project(), mutes::Flag::Mute, scene, currentPattern(), track);
    l.soloed = mutes::on(bus_.project(), mutes::Flag::Solo, scene, currentPattern(), track);
    l.hasContent = t.type != model::TrackType::Sample || ! t.playback.sample.empty();
    l.noteTrack = t.type == model::TrackType::Midi || t.type == model::TrackType::As1 || t.type == model::TrackType::Plugin;
    return l;
}

bool Performer::anySolo(int scene) const noexcept
{
    return mutes::anySolo(bus_.project(), scene, currentPattern());
}

std::uint16_t Performer::patternContent(int scene) const noexcept
{
    const auto& sc = bus_.project().scenes[static_cast<std::size_t>(wrap(scene, base::kScenes))];
    std::uint16_t mask = 0;
    for (int q = 0; q < base::kPatterns; ++q)
    {
        const auto& pat = sc.patterns[static_cast<std::size_t>(q)];
        bool any = false;
        const int length = model::playedSteps(pat.length, maxPatternSteps());
        for (const auto& cells : pat.cells)
            for (int s = 0; s < length && ! any; ++s)
                any = cells[static_cast<std::size_t>(s)].trig == model::Trig::Full ||
                      cells[static_cast<std::size_t>(s)].trig == model::Trig::Half;
        if (any)
            mask = static_cast<std::uint16_t>(mask | 1u << q);
    }
    return mask;
}

bool Performer::sceneHasContent(int scene) const noexcept
{
    const auto& sc = bus_.project().scenes[static_cast<std::size_t>(wrap(scene, base::kScenes))];
    if (! sc.name.empty() || sc.bpm.has_value() || patternContent(scene) != 0)
        return true;
    return std::any_of(sc.tracks.begin(), sc.tracks.end(), [](const model::Track& t) { return ! t.playback.sample.empty(); });
}

int Performer::patternLength(int scene, int pattern) const noexcept
{
    return model::playedSteps(patternAt(bus_.project(), scene, pattern).length, maxPatternSteps());
}

bool Performer::setTrackLoop(int scene, int pattern, int track, int start, int steps)
{
    return domain::setTrackLoop(bus_, {scene, pattern, wrap(track, base::kTracks)}, start, steps, maxPatternSteps());
}

std::pair<int, int> Performer::trackLoop(int scene, int pattern, int track) const noexcept
{
    const auto& p = patternAt(bus_.project(), scene, pattern);
    const auto t = static_cast<std::size_t>(wrap(track, base::kTracks));
    const auto l = model::trackloop::effectiveLoop(model::playedSteps(p.length, maxPatternSteps()), p.loops.start[t],
                                                   p.loops.length[t]);
    return {l.start, l.length};
}

int Performer::stepTrig(int scene, int pattern, int track, int step) const noexcept
{
    if (step < 0 || step >= base::kStepsPerPattern)
        return 0;
    return static_cast<int>(patternAt(bus_.project(), scene, pattern)
                                .cells[static_cast<std::size_t>(wrap(track, base::kTracks))][static_cast<std::size_t>(step)]
                                .trig);
}

bool Performer::hasLocks(int scene, int pattern, int track, int step) const noexcept
{
    if (step < 0 || step >= base::kStepsPerPattern)
        return false;
    const auto& locks = patternAt(bus_.project(), scene, pattern).locks;
    const model::StepLock first {static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(wrap(track, base::kTracks))};
    const auto it = std::lower_bound(locks.begin(), locks.end(), first, model::StepLock::before);
    return it != locks.end() && it->step == first.step && it->track == first.track;
}

std::uint16_t Performer::recordedMotionKeys(int scene, int pattern, int track, int bar) const noexcept
{
    if (bar < 0 || bar >= base::kBarsPerPattern)
        return 0;
    const int first = bar * base::kStepsPerBar;
    const int end = std::min(first + base::kStepsPerBar, patternLength(scene, pattern));
    std::uint16_t keys = 0;
    for (const auto& lane : trackAt(bus_.project(), scene, track).motion)
        if (lane.pattern == pattern && lane.enabled)
            for (const auto& point : lane.points)
                if (point.position >= first && point.position < end)
                    keys |= static_cast<std::uint16_t>(1u << (static_cast<int>(point.position) - first));
    return keys;
}

int Performer::sceneColour(int scene) const noexcept
{
    const int c = bus_.project().scenes[static_cast<std::size_t>(wrap(scene, base::kScenes))].colour;
    return c >= 0 ? wrap(c, base::kTracks) : wrap(scene, base::kTracks); // none: scene n in track colour n (UID-057)
}
bool Performer::scaleRoot(int scene, int track, int pad) const noexcept
{
    const auto& t = trackAt(bus_.project(), scene, track);
    const bool noteTrack =
        t.type == model::TrackType::Midi || t.type == model::TrackType::As1 || t.type == model::TrackType::Plugin;
    const auto mask = model::scales::scaleMask(noteTrack ? t.midiScale.type : t.padScale.type);
    const int window = noteTrack ? t.midiScale.position : t.padScale.windowOffset;
    const int degreeOffset = noteTrack ? t.midiScale.degreeOffset : 0;
    return model::scales::isRootPad(wrap(pad, base::kPads), mask, window, degreeOffset);
}
} // namespace domain
