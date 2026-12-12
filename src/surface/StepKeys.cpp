#include "surface/StepKeys.h"

#include "surface/LampRules.h"
#include "surface/ShellPort.h"

#include <algorithm>
#include <array>
#include <cstdlib>

namespace surface
{
StepKeys::StepKeys(domain::Performer& perf, ShellPort& shell) noexcept : perf_(perf), shell_(shell) {}

int StepKeys::shownScene() const noexcept
{
    return mode_ == KeyMode::ScenePatterns ? chosenScene_ : perf_.currentScene();
}

int StepKeys::bars() const noexcept
{
    return base::barCount(perf_.patternLength(perf_.currentScene(), perf_.currentPattern()));
}

int StepKeys::shownBar() const noexcept
{
    return shell_.barSelection().shown() + 1;
}

int StepKeys::maxBars() const noexcept
{
    return model::maxBars(perf_.barMode());
}

void StepKeys::syncBars() noexcept
{
    auto& selection = shell_.barSelection();
    const bool forceFollow = sequenceFollow_ == base::SequenceFollow::On;
    selection.setFollows(forceFollow || (sequenceFollow_ == base::SequenceFollow::Auto &&
                                        perf_.barMode() == model::BarMode::Eight), forceFollow);
    selection.setCount(bars());
}

void StepKeys::setPlayStep(int step) noexcept
{
    syncBars();
    shell_.barSelection().followStep(step, shell_.sequenceStepHeld());
}

void StepKeys::select(int scene, int pattern)
{
    perf_.requestPattern(scene, pattern);
}

void StepKeys::sceneKey(bool pressed)
{
    if (pressed)
    {
        presses_.fill({});
        patternHeld_ = -1;
        mode_ = mode_ == KeyMode::Scene || mode_ == KeyMode::ScenePatterns ? KeyMode::Off : KeyMode::Scene;
    }
}

void StepKeys::patternKey(bool pressed, bool shift)
{
    if (! pressed)
    {
        if (patternDown_ && patternUsed_)
            mode_ = modeBeforePattern_; // PATTERN + pad was a clear gesture, not a mode change
        patternDown_ = false;
        return;
    }
    patternDown_ = true;
    patternUsed_ = false;
    presses_.fill({});
    modeBeforePattern_ = mode_;
    loopHeld_ = patternHeld_ = -1;
    if (shift)
        mode_ = mode_ == KeyMode::Length ? KeyMode::TrackLength : KeyMode::Length;
    else
        mode_ = mode_ == KeyMode::Pattern || lengthMode() ? KeyMode::Off : KeyMode::Pattern;
}

bool StepKeys::back() noexcept
{
    if (! lengthMode())
        return false;
    mode_ = KeyMode::Off;
    loopHeld_ = -1;
    return true;
}

void StepKeys::knobTurned() noexcept
{
    for (auto& press : presses_)
        if (press.patternStep >= 0)
            press.lockWritten = true;
}

bool StepKeys::stepKey(int key, bool pressed, bool shift)
{
    if (key < 1 || key > kKeys)
        return false;
    const int scene = perf_.currentScene(), pattern = perf_.currentPattern();
    switch (mode_)
    {
    case KeyMode::Off:
    {
        auto& press = presses_[static_cast<std::size_t>(key - 1)];
        if (pressed)
        {
            const int step = (shownBar() - 1) * kKeys + key - 1;
            if (press.patternStep < 0 && step < perf_.patternLength(scene, pattern))
            {
                const int track = shell_.selectedTrack();
                press = {step, scene, pattern, track};
                press.added = perf_.setStepTrigger(scene, pattern, track, step, true,
                                                   1 + std::clamp(shell_.stepEntry(), 0, 2));
            }
        }
        else if (press.patternStep >= 0)
        {
            const auto target = press;
            press = {};
            if (! target.added && ! target.lockWritten && ! shell_.stepKeyEdited(key) &&
                target.patternStep < perf_.patternLength(target.scene, target.pattern))
                perf_.setStepTrigger(target.scene, target.pattern, target.track, target.patternStep, false, 1);
        }
        return false; // the shell sees the step keys too (hold + turn = a lock)
    }
    case KeyMode::Pattern:
        if (! pressed)
        {
            if (patternHeld_ == key - 1)
                patternHeld_ = -1;
        }
        else if (patternHeld_ >= 0 && patternHeld_ != key - 1) // held + pressed: chain the patterns between the two
            perf_.setChain(scene, std::min(patternHeld_, key - 1), std::max(patternHeld_, key - 1));
        else
        {
            patternHeld_ = key - 1;
            if (shift && perf_.hasChain() && perf_.chainScene() == scene)
                perf_.chainNext(scene, key - 1); // SHIFT keeps the chain: that pattern next
            else
            {
                perf_.clearChain(); // a single pattern ends the chain
                select(scene, key - 1);
            }
        }
        return true;
    case KeyMode::Scene:
        if (pressed)
        {
            chosenScene_ = key - 1; // stage 2: the keys show that scene's patterns
            mode_ = KeyMode::ScenePatterns;
        }
        return true;
    case KeyMode::ScenePatterns:
        if (pressed)
            select(chosenScene_, key - 1);
        return true;
    case KeyMode::Length:
        if (pressed)
            perf_.setPatternLength(scene, pattern, (bars() - 1) * kKeys + key);
        return true;
    case KeyMode::TrackLength:
    {
        const int step = (shownBar() - 1) * kKeys + key - 1;
        if (! pressed)
        {
            if (loopHeld_ >= 0 && loopHeld_ % kKeys == key - 1)
                loopHeld_ = -1;
            return true;
        }
        if (step >= perf_.patternLength(scene, pattern))
            return true;
        const int track = shell_.selectedTrack();
        if (loopHeld_ >= 0 && loopHeld_ != step) // held + pressed: the loop between the two
            perf_.setTrackLoop(scene, pattern, track, std::min(loopHeld_, step), std::abs(step - loopHeld_) + 1);
        else
        {
            perf_.setTrackLoop(scene, pattern, track, 0, step + 1); // steps 1 … k
            loopHeld_ = step;
        }
        return true;
    }
    }
    return false;
}

bool StepKeys::barKey(int bar)
{
    if (bar < 1 || bar > maxBars())
        return false;
    if (mode_ == KeyMode::Length)
        perf_.setPatternLength(perf_.currentScene(), perf_.currentPattern(), bar * kKeys);
    else
        shell_.barSelection().select(bar - 1);
    syncBars();
    return true;
}

void StepKeys::lamps(LampFrame& f, int playStep, double beatPhase, bool playing, bool showMotion) const noexcept
{
    const int curScene = perf_.currentScene(), curPattern = perf_.currentPattern();
    const int pendPattern = perf_.pendingPattern();
    const int pendScene = pendPattern >= 0 ? perf_.pendingScene() : -1;
    std::array<SlotState, kKeys> slots {};
    std::array<std::uint32_t, kKeys> rgb {};
    const int playingBar = playing && playStep >= 0 ? playStep / kKeys + 1 : 0;
    if (perf_.barMode() == model::BarMode::Four)
        stockBarLamps(bars(), shownBar(), playingBar, beatPhase, mode_ == KeyMode::Length, f);
    else
        barLamps(bars(), shownBar(), playingBar, beatPhase, mode_ == KeyMode::Length, f);
    switch (mode_)
    {
    case KeyMode::Length: lengthModeLamps(f); return;
    case KeyMode::TrackLength:
    {
        const int track = shell_.selectedTrack();
        const auto [first, steps] = perf_.trackLoop(curScene, curPattern, track);
        const int length = perf_.patternLength(curScene, curPattern), bar0 = shownBar() - 1;
        std::uint16_t inLoop = 0, ends = 0;
        for (int k = 0; k < kKeys; ++k)
        {
            const int step = bar0 * kKeys + k;
            if (step >= length || step < first || step >= first + steps)
                continue;
            inLoop = static_cast<std::uint16_t>(inLoop | (1u << k));
            if (step == first || step == first + steps - 1)
                ends = static_cast<std::uint16_t>(ends | (1u << k));
        }
        trackLengthLamps(inLoop, ends, ledColour(perf_.track(curScene, track).colour), f);
        return;
    }
    case KeyMode::Scene:
        for (int s = 0; s < kKeys; ++s)
        {
            const auto i = static_cast<std::size_t>(s);
            rgb[i] = ledColour(perf_.sceneColour(s));
            slots[i] = s == curScene                ? SlotState::Current
                       : s == pendScene             ? SlotState::Pending
                       : perf_.sceneHasContent(s) ? SlotState::Recorded
                                                    : SlotState::Empty;
        }
        slotStepLamps(slots, rgb, f);
        return;
    case KeyMode::Pattern:
    case KeyMode::ScenePatterns:
    {
        const int shown = shownScene();
        const auto content = perf_.patternContent(shown);
        for (int q = 0; q < kKeys; ++q)
        {
            const auto i = static_cast<std::size_t>(q);
            rgb[i] = ledColour(perf_.sceneColour(shown));
            slots[i] = shown == curScene && q == curPattern   ? SlotState::Current
                       : shown == pendScene && q == pendPattern ? SlotState::Pending
                       : perf_.chainNextIs(shown, q)            ? SlotState::Pending
                       : perf_.chained(shown, q)                ? SlotState::Chained
                       : (content >> q & 1u) != 0               ? SlotState::Recorded
                                                                : SlotState::Empty;
        }
        slotStepLamps(slots, rgb, f);
        return;
    }
    case KeyMode::Off: break;
    }
    // Step entry: the shown bar of the selected track (UI-153), the playing step white.
    const int track = shell_.selectedTrack();
    const int length = perf_.patternLength(curScene, curPattern);
    const int bar0 = shownBar() - 1;
    std::array<std::uint8_t, kKeys> trig {};
    std::uint16_t locked = 0;
    std::uint16_t motion = showMotion ? perf_.recordedMotionKeys(curScene, curPattern, track, bar0) : 0;
    for (int k = 0; k < kKeys; ++k)
    {
        const int step = bar0 * kKeys + k;
        if (step >= length)
            break;
        const auto bit = static_cast<std::uint16_t>(1u << k);
        const int trigger = perf_.stepTrig(curScene, curPattern, track, step);
        trig[static_cast<std::size_t>(k)] = static_cast<std::uint8_t>(trigger);
        if (perf_.hasLocks(curScene, curPattern, track, step))
            locked |= bit;
        if (showMotion && (trigger == 3 || (locked & bit) != 0))
            motion |= bit;
    }
    const int play = playing && playStep >= 0 && playStep / kKeys == bar0 ? playStep % kKeys + 1 : 0;
    sequenceStepLamps(trig, locked, motion, ledColour(perf_.track(curScene, track).colour), play, f);
}
} // namespace surface
