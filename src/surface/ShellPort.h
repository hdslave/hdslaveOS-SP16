// What the physical UI needs of the touch-screen shell (plan §12.3): the surface may not include gui/, so the app
// implements this port over gui::Shell (app/SurfaceHost). The surface names screens by Destination, never by a screen
// id, and asks the current screen's capture mask instead of comparing screen ids (plan §2 rule 3).
#pragma once

#include "base/BarSelection.h"
#include "hal/Controls.h"

#include <cstdint>

namespace surface
{
// The screens a key chord opens (KeyChords.h). The app maps each to its screen (SET SCALE: the selected track's —
// SET SCALE (MIDI) on MIDI / AS-1 tracks — with its breadcrumb parent first, so BACK returns there).
enum class Destination : std::uint8_t
{
    SceneManager, // SHIFT + SCENE
    SetScale,     // SHIFT + lit SCALE
    SetSlice,     // SHIFT + lit SLICE
    LiveSampling, // SHIFT + TRACK
    Generate,     // SHIFT + STRIP HOLD
};

// Controls the current screen takes for itself (its body handles them; the surface leaves them alone).
enum Capture : std::uint32_t
{
    kCaptureNone = 0,
    kCapturePads = 1u << 0,  // pads: the screen's (SAMPLING/EDIT, SCENE MANAGER's pad tab)
    kCaptureSteps = 1u << 1, // step keys: the screen's step editor (SEQUENCE)
    kCaptureRec = 1u << 3,   // REC: the sampler's (SAMPLING/EDIT, LIVE SAMPLING)
    kSharePads = 1u << 4,    // the screen sees the pads too; the surface still plays them (SCENE MANAGER's track tab)
};

class ShellPort
{
public:
    virtual ~ShellPort() = default;

    // The event goes on to the shell (navigation, encoders, the screen's body).
    virtual void forward(const hal::ControlEvent& e, double nowMs) = 0;
    // The one selected track (TRK-041), 0-based; the shell's UI state holds it.
    virtual int selectedTrack() const = 0;
    virtual void selectTrack(int track0) = 0;
    virtual base::BarSelection& barSelection() { return bars_; }
    virtual bool sequenceStepHeld() const { return false; }
    virtual int stepEntry() const { return 0; }
    // True while the held physical step key `key` (1–16) was used for a touch-screen edit (lock, lock-end).
    virtual bool stepKeyEdited(int /*key*/) const { return false; }
    // A pad hit for the screen's track tiles (HOME's flash).
    virtual void trackHit(int /*track0*/, double /*nowMs*/) {}
    virtual void slicePadHit(int /*pad0*/) {}
    virtual bool showing(Destination) const = 0;
    virtual void open(Destination) = 0;
    virtual void back() = 0;
    // The current screen's Capture bits.
    virtual std::uint32_t captures() const { return kCaptureNone; }
    virtual bool blocksNavigation() const { return false; }
    // The coarse steps of the column encoder `knob0` turns (its span for the acceleration cap; 0 = never accelerate:
    // enums, ON/OFF, nothing bound).
    virtual long long knobSteps(int /*knob0*/) const { return 0; }
    // USB STOP held: safely eject the removable media (BM; needs the platform's safeEject capability).
    virtual void safeEject() {}
    // SHIFT + USB STOP held 1.5 s: save and return to the boot menu.
    virtual void exitToBootmenu() {}

private:
    base::BarSelection bars_;
};
} // namespace surface
