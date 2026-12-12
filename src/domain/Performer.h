// The engine-facing actions of the physical UI (plan §3, §12.3): what a pad, a transport key, a mode key or a
// performance chord does to the engine and the document, independent of the device that produced it. The surface
// (src/surface: input router, pad modes, key chords) decides *which* action an event is; this class performs it:
//
//   pads        padPress / padRelease → EngineBridge::postNote (a LiveNote with the pad; the engine's NoteRouter routes
//               it by the pad state below, PAD-001), the velocity through the PAD CURVE (domain/VelocityCurve); with
//               direct pads the panel's fast path (domain/PadTriggers) posted the note and these only report it
//   pad state   setPadMode / setSelected / setShift → the engine's ControlIds (the router needs them for its routing)
//   transport   PLAY: Stopped → Play (with the PRE-COUNT bars while REC is armed, SEQ-044), Playing → Pause, Paused →
//               Continue, pre-count → Stop; STOP: running → Stop (step 1), Stopped → HardStop (tails cut too).
//               REC toggles the record arm (ControlId::RecordArm). TAP → the project tempo through the bus (SYN-003);
//               NUDGE −1 / +1 while held (ControlId::Nudge); ERASE held for a track (SEQ-046)
//   strip       MODE cycles PITCH → REPEAT → USER1 → USER2 and cancels HOLD (RIB-001/005), HOLD toggles, the strip's
//               touch / move / release → the engine's ribbon (ControlId::Ribbon*); STRIP ACTS ON (ribbon.applyTo);
//               the LED mask the lamps show (model::ribbon::ledMask, RIB-006). MAIN VOLUME → ControlId::MainKnob
//   follow      observe(feed) once per frame: a start / stop by someone else (MIDI, project open) is adopted once the
//               engine had time to report the last command (kSettleBlocks); the requested scene / pattern is pending
//               until the engine reports it current
//   edits       mutes / solos (the MIXER's track.mute / track.solo, undoable), SHIFT + pad in MUTE mode (mute the
//               others / unmute all, one undo step, A p.89), PATTERN + pad (clear that track's triggers, A p.23), the
//               pattern length (SHIFT + PATTERN, SCN-011), step entry (a step key on the selected track, SEQ-040),
//               undo / redo, SHIFT + REC (undo the last recording pass, A p.23 / p.89)
//   mute latch  (freesp16) armMutes(scene, picked): while the sequencer plays, the picked tracks are armed — a muted
//               one to unmute, the others to mute; a track armed before keeps its action — and the engine changes them
//               at the end of the playing pass (engine/seq/ScenePatternSwitcher.h); stopped (or without an engine)
//               they change at once (one "MUTE" undo step). Picking nothing disarms all. onEngineEvent takes the
//               engine's MuteLatch events: the landed mutes into the model (one "MUTE" undo step), a cancel (STOP)
//               forgets them
//   scenes      requestPattern(scene, pattern) → the switcher's request (queued to PATTERN QUANTIZE; the current one
//               again cancels, SCN-020/021). setChain(scene, first, last) → a pattern chain (engine/seq/ChainPlan.h:
//               first … last in turn, looping) that starts on `first` (requested with it); clearChain() ends it;
//               chainNext(scene, pattern) → SHIFT + a pattern key: that pattern next, the chain kept;
//               observeChain(feed) forgets a chain the engine ended (another scene, a switch it did not ask for,
//               a project open, song mode)
//   queries     what the lamps and the pad modes need of the model (colours, mutes, content), so the surface never
//               includes the model
//
// Without an engine (bridge null: no audio device, tests) the document edits still work and nothing is posted.
// Message thread only.
#pragma once

#include "domain/VelocityCurve.h"
#include "model/BarMode.h"
#include "model/MuteLayers.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

namespace edit
{
class CommandBus;
}
namespace engine
{
struct EngineEvent;
}
namespace engine::bridge
{
class EngineBridge;
}
namespace model::musictime
{
class TapTempo;
}

namespace domain
{
// = engine::notes::PadMode (checked in Performer.cpp). PLAY = no mode key lit.
enum class PadMode : std::uint8_t { Play, Track, Mute, Slice, Scale };

enum class TransportState : std::uint8_t { Stopped, Playing, Paused, PreCount };

// What a pad lamp shows of a track (the lamp ladder, surface/LampRules).
struct TrackLook
{
    int colour = 0;            // the track colour 0–15
    bool muted = false, soloed = false;
    bool hasContent = false;   // a sample, or a track type that needs none (THRU, MIDI, AS-1, PLUGIN)
    bool noteTrack = false;    // MIDI / AS-1 / PLUGIN: no SLICE mode (manual p.49)
};

class Performer
{
public:
    // Blocks the engine needs to report a command in its feed before observe() trusts the feed again (≈ 46 ms).
    static constexpr std::uint64_t kSettleBlocks = 32;

    Performer(edit::CommandBus& bus, engine::bridge::EngineBridge* bridge);
    ~Performer();
    Performer(const Performer&) = delete;
    Performer& operator= (const Performer&) = delete;

    edit::CommandBus& bus() noexcept { return bus_; }

    // ---- pads ----
    void setFeel(const PadFeel& feel) noexcept { feel_ = feel; }
    const PadFeel& feel() const noexcept { return feel_; }
    // AFTERTOUCH FEEL (SENSITIVITY, CURVE, THRESHOLD): shapes every pad pressure padPressure() posts.
    void setPressureFeel(const PressureFeel& feel) noexcept;
    const PressureFeel& pressureFeel() const noexcept { return pressureFeel_; }
    // The velocity posted (0 = nothing: no hit, or the queue was full). With direct pads the velocity the fast path
    // posted, nothing is posted here.
    int padPress(int pad, int rawVelocity) noexcept;
    void padPressure(int pad, int pressure) noexcept;
    void padRelease(int pad) noexcept;
    void setPadMode(PadMode m) noexcept;
    void setSelected(int track) noexcept;
    void setShift(bool held) noexcept;
    PadMode padMode() const noexcept { return mode_; }
    // The pads' fast path (domain/PadTriggers) played this pad already: padPress / padRelease post nothing.
    void setDirectPads(bool on) noexcept { direct_ = on; }
    bool directPads() const noexcept { return direct_; }
    // Suppress new pad notes when the surface uses the pads for PATTERN or a screen captures them.
    void setPadsSilent(bool silent) noexcept;
    bool padsSilent() const noexcept { return silent_; }
    int selected() const noexcept { return selected_; }

    // ---- transport ----
    void play();
    void stop();
    void toggleRecArm();
    void setPreCountBars(int bars) noexcept { preCount_ = bars < 0 ? 0 : (bars > 2 ? 2 : bars); }
    TransportState transport() const noexcept { return state_; }
    bool playing() const noexcept { return state_ == TransportState::Playing; }
    bool recArmed() const noexcept { return recArmed_; }
    // TAP (SYN-003): from the second tap the project tempo follows. Returns the BPM set, if any.
    std::optional<double> tap(double nowMs);
    void nudge(int direction, bool held) noexcept;
    int nudging() const noexcept { return nudge_; }
    void erase(int track, bool held) noexcept;

    // Once per UI frame with the engine's feed (blocks = 0: no engine block yet, nothing is adopted).
    void observe(bool playing, int scene, int pattern, std::uint64_t blocks) noexcept;
    // The switch the engine has queued (feed.pendingScene / pendingPattern, -1 none), after observe(): adopted once
    // settled, so a switch queued elsewhere (SCENE MANAGER, MIDI, the arranger) flashes the lamps too.
    void observeQueued(int scene, int pattern) noexcept;

    // ---- touch strip, MAIN VOLUME ----
    void setStripMode(int mode) noexcept;
    void nextStripMode() noexcept;
    void toggleScratchMode() noexcept;
    void toggleStripHold() noexcept;
    void strip(int position, bool contact) noexcept; // position 0…127 (bottom → top)
    void setStripApplyTo(int applyTo) noexcept;      // model::ribbon::ApplyTo; posted when it changes
    void setStripRepeatZones(int zones) noexcept;   // panel LEDs; UtilitySync sends the setting to the engine
    void setMainVolume(int value) noexcept;          // 0–1023: PHONES + OUT 3–8 level, the MAIN gate
    int stripMode() const noexcept { return stripMode_; } // model::ribbon::Mode: 0 PITCH … 4 SCRATCH
    bool stripScratch() const noexcept;
    bool stripHold() const noexcept { return stripHold_; }
    bool stripTouched() const noexcept { return stripContact_; }
    int stripPosition() const noexcept; // the position shown: touched, or latched under HOLD; −1 = none
    std::uint8_t stripLeds() const noexcept;

    // ---- scenes and patterns ----
    void requestPattern(int scene, int pattern);
    int currentScene() const noexcept;
    int currentPattern() const noexcept;
    int pendingScene() const noexcept { return pendingScene_; }     // −1 = none
    int pendingPattern() const noexcept { return pendingPattern_; } // −1 = none
    void setChain(int scene, int first, int last);
    void clearChain();
    void chainNext(int scene, int pattern); // SHIFT + a pattern key: the chain plays it next (inside: on from it)
    bool hasChain() const noexcept { return chainFirst_ >= 0; }
    int chainScene() const noexcept { return chainScene_; } // −1 none
    bool chained(int scene, int pattern) const noexcept // the pattern is part of the chain
    {
        return hasChain() && scene == chainScene_ && pattern >= chainFirst_ && pattern <= chainLast_;
    }
    bool chainNextIs(int scene, int pattern) const noexcept // chainNext's pattern, not yet playing
    {
        return hasChain() && scene == chainScene_ && pattern == chainNext_;
    }
    // Once per UI frame with the feed's chainActive and chainNext, after observe().
    void observeChain(bool active, int next) noexcept;

    // ---- edits (true = the document changed) ----
    bool toggleMute(int scene, int track);
    bool toggleSolo(int scene, int track);
    // MUTE / SOLO MEMORY (model/MuteLayers.h): the layer mute and solo edits write, the playing pattern's or the
    // tracks' own. Without the UTILITY setting: SCENE, the tracks' own (what this class always did).
    void setMuteMemory(model::mutes::Memory m) noexcept { memory_ = m; }
    model::mutes::Memory muteMemory() const noexcept { return memory_; }
    // BAR MODE (model/BarMode.h): 4 BARS shows and edits every pattern as at most its first 64 steps (patternLength,
    // the LENGTH keys); a longer stored LENGTH is kept. Without the UTILITY setting: 8 BARS.
    void setBarMode(model::BarMode m) noexcept { barMode_ = m; }
    model::BarMode barMode() const noexcept { return barMode_; }
    int maxPatternSteps() const noexcept { return model::maxSteps(barMode_); }
    // Mute latch: `picked` bit t = track t. True = something was armed, disarmed or changed.
    bool armMutes(int scene, std::uint16_t picked);
    std::uint16_t armedToMute() const noexcept { return armMute_; }
    std::uint16_t armedToUnmute() const noexcept { return armUnmute_; }
    bool muteArmed() const noexcept { return (armMute_ | armUnmute_) != 0; }
    // The engine's MuteLatch events (true = it was one: consumed); other kinds are left alone.
    bool onEngineEvent(const engine::EngineEvent& e);
    // An arm was canceled (picked nothing, or STOP) since the last call: the app shows it once.
    bool takeArmCanceled() noexcept
    {
        const bool c = armCanceled_;
        armCanceled_ = false;
        return c;
    }
    bool muteOthers(int scene, int track); // every other track muted already: unmute all
    bool clearTriggers(int scene, int pattern, int track);
    bool setPatternLength(int scene, int pattern, int steps);
    // POLYMETER (TRACK LENGTH mode): the track's loop [start, start + steps) in the pattern (domain/StepEdits.h).
    bool setTrackLoop(int scene, int pattern, int track, int start, int steps);
    bool toggleStep(int scene, int pattern, int track, int step);
    bool setStepTrigger(int scene, int pattern, int track, int step, bool on, int entry);
    void setStepTrig(int trig) noexcept { stepTrig_ = trig; } // the TRIGGER TYPE step entry writes (1 FULL, 2 HALF)
    bool undo();
    bool redo();
    bool undoRecordingPass();

    // ---- queries ----
    TrackLook track(int scene, int track) const noexcept;
    bool anySolo(int scene) const noexcept;
    std::uint16_t patternContent(int scene) const noexcept; // bit p = pattern p has a trigger
    bool sceneHasContent(int scene) const noexcept;
    int patternLength(int scene, int pattern) const noexcept;
    // POLYMETER: the loop the track plays (first step 0-based, steps; the whole pattern when it has none of its own).
    std::pair<int, int> trackLoop(int scene, int pattern, int track) const noexcept;
    int stepTrig(int scene, int pattern, int track, int step) const noexcept; // 0 off, 1 full, 2 half, 3 param
    bool hasLocks(int scene, int pattern, int track, int step) const noexcept;
    // Bit k marks a point of an enabled MOTION RECORD lane on key k + 1 of the given 0-based bar.
    std::uint16_t recordedMotionKeys(int scene, int pattern, int track, int bar) const noexcept;
    int sceneColour(int scene) const noexcept; // the scene colour 0–15
    bool scaleRoot(int scene, int track, int pad) const noexcept; // SCALE pads: pad plays a root note of the track's scale

private:
    void transportCmd(int kind, double value) noexcept;

    edit::CommandBus& bus_;
    engine::bridge::EngineBridge* bridge_;
    PadFeel feel_ {};
    PressureFeel pressureFeel_ {};
    std::array<std::uint8_t, 128> pressureTable_ = identityPressure(); // shapePressure of 0–127 under pressureFeel_
    static std::array<std::uint8_t, 128> identityPressure() noexcept;
    PadMode mode_ = PadMode::Play;
    bool direct_ = false, silent_ = false;
    int selected_ = 0;
    bool shift_ = false;
    TransportState state_ = TransportState::Stopped;
    bool recArmed_ = false;
    int preCount_ = 0, nudge_ = 0, stepTrig_ = 1;
    std::uint64_t feedBlocks_ = 0, postedAt_ = 0;
    int feedScene_ = -1, feedPattern_ = -1;
    int pendingScene_ = -1, pendingPattern_ = -1;
    int chainScene_ = -1, chainFirst_ = -1, chainLast_ = -1; // the chain set (−1 none)
    int chainNext_ = -1;                                     // chainNext's pattern until it plays (−1 none)
    std::unique_ptr<model::musictime::TapTempo> tap_;
    int stripMode_ = 0, stripPos_ = 0, stripLatched_ = -1, stripApplyTo_ = -1, mainVolume_ = -1;
    int stripRepeatZones_ = 0;
    bool stripHold_ = false, stripContact_ = false;
    std::uint16_t armMute_ = 0, armUnmute_ = 0; // mute latch: armed in the engine (cleared by its MuteLatch events)
    model::mutes::Memory memory_ = model::mutes::Memory::Scene;
    model::BarMode barMode_ = model::kDefaultBarMode;
    model::mutes::Memory latchMemory_ = model::mutes::Memory::Scene; // the memory the armed tracks land with
    bool armCanceled_ = false;
};
} // namespace domain
