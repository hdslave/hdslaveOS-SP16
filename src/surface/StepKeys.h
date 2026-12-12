// The step keys, the BAR keys and the SCENE / PATTERN keys (plan §12.3; ported in behaviour from v1
// ui/input/scenes/ScenePatternKeys and ui/input/steps/StepController, spec SCN-011/020…027, SEQ-040, UI-153…155):
//
//   PATTERN          toggles PATTERN mode: the step keys show the current scene's 16 patterns in the scene colour
//                    (content dim, empty off, current full, pending blinking 2 Hz, SCN-022); a key selects that
//                    pattern — queued to PATTERN QUANTIZE while playing (SCN-020), the current one again cancels
//                    (SCN-021). CHAIN (after tristantinus's SP-16 APP): holding a pattern key and pressing another
//                    chains the patterns from the lower to the higher key — they play in turn and loop, starting on the
//                    lower one (queued like a selection); the keys of the chain light dim white. A single pattern key
//                    ends the chain; SHIFT + a pattern key keeps it: that pattern plays next (blinking until then) —
//                    one of the chain goes on from there, one outside it plays once, then the chain resumes.
//                    PATTERN held + a pad clears that track's triggers (A p.23, a KeyChords row): the
//                    release then restores the mode the press found.
//   SCENE            toggles SCENE mode: the keys show the 16 scenes; a scene key shows that scene's patterns, a
//                    pattern key commits scene + pattern; leaving without one sends nothing (SCN-027).
//   SHIFT + PATTERN  pattern-length mode (A p.89): BAR n sets n bars, SHIFT + BAR n sets n + 4 bars. A step key sets
//                    the precise length within the final bar (4–128 steps). PATTERN leaves. In BAR MODE 4 BARS
//                    (model/BarMode.h) SHIFT does nothing to a BAR key and the length is 4–64 steps, as stock.
//   SHIFT + PATTERN  again: TRACK LENGTH mode (POLYMETER, ported from tristantinus's SP-16 APP): the step keys show the
//                    selected track's loop in the shown bar (BAR keys choose the bar); step key k = a loop of steps
//                    1…k, holding one step key and pressing another = a loop from the first to the second. A further
//                    SHIFT + PATTERN returns to LENGTH; PATTERN or BACK leaves either mode.
//   step entry       no mode on and the screen does not take the step keys: a short press of step key n toggles a
//                    trigger of the selected track on step (bar × 16 + n) of the current pattern (SEQ-040). Holding the
//                    keys and turning a knob writes locks instead (the shell's UID-166); those releases do not
//                    toggle. With SEQUENCE FOLLOW enabled, BAR pins a bar or resumes following playback. Auto-follow
//                    waits for step edits to be released. AUTO follows in 8 BARS and keeps the edit bar in 4 BARS.
//
// Message thread.
#pragma once

#include "base/BarSelection.h"
#include "base/Limits.h"
#include "domain/Performer.h" // also model::BarMode (surface may not include model/)

#include <array>
#include <cstdint>

namespace surface
{
class ShellPort;
struct LampFrame;

enum class KeyMode : std::uint8_t { Off, Pattern, Scene, ScenePatterns, Length, TrackLength };

class StepKeys
{
public:
    static constexpr int kKeys = base::kPads; // step keys

    StepKeys(domain::Performer& perf, ShellPort& shell) noexcept;

    void sceneKey(bool pressed);
    void patternKey(bool pressed, bool shift);
    void padWhilePatternHeld() noexcept { patternUsed_ = true; }
    // A step key (1–16) press / release; true = the surface took it (a mode is on: nothing else may act on it).
    bool stepKey(int key, bool pressed, bool shift = false); // shift: SHIFT is held (PATTERN mode's chain)
    // The bar (1–8; 1–4 in BAR MODE 4 BARS) selected with a BAR key.
    bool barKey(int bar);
    // BAR MODE (model/BarMode.h): the bars a pattern can have, 4 or 8 (SHIFT + BAR reaches 5–8 only with 8).
    int maxBars() const noexcept;
    void knobTurned() noexcept;
    // BACK: leaves LENGTH / TRACK LENGTH (true = it was on, the key is taken).
    bool back() noexcept;
    bool lengthMode() const noexcept { return mode_ == KeyMode::Length || mode_ == KeyMode::TrackLength; }

    KeyMode mode() const noexcept { return mode_; }
    bool ownsStepKeys() const noexcept { return mode_ != KeyMode::Off; }
    bool patternHeld() const noexcept { return patternDown_; }
    int shownBar() const noexcept; // 1–8, within the current pattern
    void setSequenceFollow(base::SequenceFollow mode) noexcept { sequenceFollow_ = mode; }
    void syncBars() noexcept;
    void setPlayStep(int step) noexcept;
    int shownScene() const noexcept;

    // The step, SCENE / PATTERN and BAR key lamps (playStep: 0-based step of the current pattern, −1 = not playing).
    void lamps(LampFrame&, int playStep, double beatPhase, bool playing, bool showMotion) const noexcept;

private:
    struct StepPress
    {
        int patternStep = -1;
        int scene = 0, pattern = 0, track = 0;
        bool added = false, lockWritten = false;
    };

    void select(int scene, int pattern);
    int bars() const noexcept;

    domain::Performer& perf_;
    ShellPort& shell_;
    base::SequenceFollow sequenceFollow_ = base::SequenceFollow::Auto;
    KeyMode mode_ = KeyMode::Off;
    KeyMode modeBeforePattern_ = KeyMode::Off;
    int chosenScene_ = 0;
    bool patternDown_ = false, patternUsed_ = false;
    std::array<StepPress, kKeys> presses_ {};
    int loopHeld_ = -1; // TRACK LENGTH: the pattern step whose key is held (−1 none)
    int patternHeld_ = -1; // PATTERN: the pattern whose key is held (−1 none)
};
} // namespace surface
