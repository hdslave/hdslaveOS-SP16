#include "surface/InputRouter.h"

#include "surface/ShellPort.h"

#include <cstdarg>
#include <cstdio>

namespace surface
{
namespace
{
using hal::Control;
using Kind = hal::ControlEvent::Kind;

constexpr std::string_view destinationName(Destination d) noexcept
{
    constexpr std::string_view names[] = {"sceneManager", "setScale", "setSlice", "liveSampling", "generate", "touchStrip"};
    return names[static_cast<int>(d)];
}

bool isBar(Control c) noexcept { return c >= Control::Bar1 && c <= Control::Bar4; }
int barOf(Control c) noexcept { return static_cast<int>(c) - static_cast<int>(Control::Bar1) + 1; }
} // namespace

InputRouter::InputRouter(domain::Performer& perf, ShellPort& shell)
    : perf_(perf), shell_(shell), pads_(perf, shell), steps_(perf, shell)
{
}

void InputRouter::trace(const char* fmt, ...) const
{
    if (! log)
        return;
    char line[160];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(line, sizeof line, fmt, args);
    va_end(args);
    log(line);
}

void InputRouter::setOptions(const SurfaceOptions& o)
{
    options_ = o;
    perf_.setFeel(o.feel);
    perf_.setPressureFeel(o.pressureFeel);
    perf_.setPreCountBars(o.preCountBars);
    perf_.setStripApplyTo(o.stripApplyTo);
    perf_.setStripRepeatZones(o.stripRepeatZones);
    pads_.setModeHoldMs(o.modeHoldMs);
    pads_.setSilentTrack(o.silentTrack);
    updateSilence(); // TRACK MODE may have changed while TRACK mode is on
}

void InputRouter::knob(const hal::ControlEvent& e, double nowMs)
{
    steps_.knobTurned(); // hold + turn writes locks in the shell; those releases do not toggle
    hal::ControlEvent out = e;
    if (options_.accelerate && e.source == hal::kSourcePanel && ! shift_)
    {
        const int n0 = hal::indexOf(e.control) - 1;
        const double t = e.timeNs != 0 ? static_cast<double>(e.timeNs) / 1e6 : nowMs;
        const auto turn = accel_.turn(n0, e.value, t);
        out.value = static_cast<std::int16_t>(turn.scaled(EncoderAccel::maxMultiplier(shell_.knobSteps(n0))));
    }
    shell_.forward(out, nowMs);
}

bool InputRouter::chord(const Chord& ch, const hal::ControlEvent& e, double nowMs)
{
    const auto name = hal::nameOf(e.control);
    const bool padsCaptured = (shell_.captures() & kCapturePads) != 0;
    const int pad = hal::isPad(e.control) ? hal::indexOf(e.control) - 1 : -1;
    const auto open = [&](Destination d, bool toggle) {
        if (shell_.showing(d))
        {
            if (toggle)
                shell_.back(); // SHIFT + SCENE again closes it (as a tap on the lit SCENE | PATTERN item, UI-408)
        }
        else
            shell_.open(d);
        trace("SURFACE chord shift+%.*s -> %.*s (%.*s)", static_cast<int>(name.size()), name.data(),
              static_cast<int>(destinationName(d).size()), destinationName(d).data(), static_cast<int>(ch.source.size()),
              ch.source.data());
    };
    switch (ch.action)
    {
    case ChordAction::SceneManager: open(Destination::SceneManager, true); return true;
    case ChordAction::SetScale: open(Destination::SetScale, false); return true;
    case ChordAction::SetSlice: open(Destination::SetSlice, false); return true;
    case ChordAction::LiveSampling: open(Destination::LiveSampling, false); return true;
    case ChordAction::Generate: open(Destination::Generate, true); return true;
    case ChordAction::UndoRecordingPass:
    {
        const bool ok = perf_.undoRecordingPass();
        trace("SURFACE chord shift+rec -> undo recording pass %s", ok ? "ok" : "(none)");
        return true;
    }
    case ChordAction::PatternLength:
        steps_.patternKey(true, true);
        trace("SURFACE chord shift+pattern -> %s", steps_.mode() == KeyMode::Length        ? "length mode"
                                                   : steps_.mode() == KeyMode::TrackLength ? "track length mode"
                                                                                           : "off");
        return true;
    case ChordAction::ClearTriggers:
        if (padsCaptured)
            return false;
        steps_.padWhilePatternHeld();
        perf_.clearTriggers(perf_.currentScene(), perf_.currentPattern(), pad);
        trace("SURFACE chord pattern+pad%d -> clear triggers", pad + 1);
        return true;
    case ChordAction::Solo:
        if (padsCaptured)
            return false;
        pads_.solo(pad, nowMs);
        trace("SURFACE chord mute+pad%d -> solo", pad + 1);
        return true;
    case ChordAction::MuteOthers:
        if (padsCaptured)
            return false;
        pads_.muteOthers(pad, nowMs);
        trace("SURFACE chord shift+pad%d -> mute others", pad + 1);
        return true;
    case ChordAction::PauseTrack:
        if (padsCaptured)
            return false;
        pads_.pause(pad, e.value, nowMs);
        return true;
    case ChordAction::SelectTrack:
        pads_.selectSilent(pad); // also on a screen that takes the pads: its pad would record (SAMPLING/EDIT)
        trace("SURFACE chord track+pad%d -> select", pad + 1);
        if (pads_.muteHeld()) // a screen that takes the pads: the MUTE and PATTERN rows stepped aside, but this pad
            pads_.usedWhileHeld(); // was their hold's too, so their release switches no mode
        if (steps_.patternHeld())
            steps_.padWhilePatternHeld();
        if ((shell_.captures() & kSharePads) != 0)
            shell_.forward(e, nowMs); // SCENE MANAGER's tabs follow the pad, as in PLAY (the shell notes the hit)
        return true;
    case ChordAction::ExitToBootmenu:
        bootmenuExitDownMs_ = nowMs;
        bootmenuExited_ = false;
        shell_.forward(e, nowMs);
        return true;
    case ChordAction::SafeEject:
        usbStopDownMs_ = nowMs;
        ejected_ = false;
        shell_.forward(e, nowMs);
        return true;
    case ChordAction::Shell: shell_.forward(e, nowMs); return true;
    }
    return false;
}

void InputRouter::setDirectPads(bool on) noexcept
{
    direct_ = on;
    if (! on)
        perf_.setDirectPads(false);
    updateSilence();
}

void InputRouter::updateSilence()
{
    // SILENT TRACK mode: the pads only select, but SHIFT + pad still pauses its track in the engine (A p.89).
    perf_.setPadsSilent(direct_ && (steps_.patternHeld() || pads_.trackHeld() || (pads_.padsSelectOnly() && ! shift_) ||
                                    (shell_.captures() & kCapturePads) != 0));
}

void InputRouter::handle(const hal::ControlEvent& e, double nowMs)
{
    steps_.syncBars();
    if (hal::isPad(e.control))
        perf_.setDirectPads(direct_ && e.source < hal::kSourceMidi); // the fast path played it already
    route(e, nowMs);
    updateSilence(); // PATTERN went down / up, a screen opened that takes the pads
}

void InputRouter::route(const hal::ControlEvent& e, double nowMs)
{
    const bool press = e.kind == Kind::Press, release = e.kind == Kind::Release;
    const auto c = e.control;
    if (press && c != Control::PadModeTrack) // TRACK held: any other press makes it a modifier, not the mode key
    {
        if (hal::isPad(c))
            pads_.padWhileTrackHeld();
        else
            pads_.keyWhileTrackHeld();
    }
    if (c == Control::Shift && (press || release))
    {
        shift_ = press;
        if (! press)
        {
            bootmenuExitDownMs_ = -1;
            bootmenuExited_ = false;
        }
        perf_.setShift(shift_);
        shell_.forward(e, nowMs);
        return;
    }
    if (shell_.blocksNavigation() && ! release && c != Control::Play && c != Control::Stop &&
        c != Control::UsbStop && ! hal::isPad(c))
    {
        shell_.forward(e, nowMs); // progress can take CANCEL, but the screen and edit shortcuts are unavailable
        return;
    }
    if (hal::isKnob(c) && e.kind == Kind::Turn)
    {
        knob(e, nowMs); // The shell resolves SHIFT pages and fine adjust; SHIFT is never accelerated.
        return;
    }
    const std::uint32_t cap = shell_.captures();
    if (press && ! (hal::isPad(c) && pads_.latching())) // the mute latch picks pads: no MUTE + pad solo chord
    {
        ChordContext ctx;
        ctx.held = static_cast<std::uint8_t>((shift_ ? kHeldShift : 0) | (steps_.patternHeld() ? kHeldPattern : 0) |
                                             (pads_.muteHeld() ? kHeldMute : 0) | (pads_.trackHeld() ? kHeldTrack : 0));
        ctx.mode = pads_.mode();
        ctx.captures = cap;
        for (const auto* ch = findChord(c, ctx); ch != nullptr; ch = findChord(c, ctx, ch))
            if (chord(*ch, e, nowMs))
                return; // a row that refuses the press (a screen takes the pads) leaves it to the next
    }
    if (hal::isPad(c))
    {
        const auto bit = static_cast<std::uint16_t>(1u << (hal::indexOf(c) - 1));
        auto& captured = capturedPads_[e.source];
        if (press && (cap & kCapturePads))
            captured |= bit;
        if ((captured & bit) != 0)
        {
            if (release)
                captured = static_cast<std::uint16_t>(captured & ~bit);
            if (cap & kCapturePads)
                shell_.forward(e, nowMs);
            return;
        }
        if ((cap & kCapturePads) && ! press)
        {
            if (release) // End a note started before this editor opened.
                perf_.padRelease(hal::indexOf(c) - 1);
            shell_.forward(e, nowMs);
            return;
        }
        if (press || release)
            pads_.pad(hal::indexOf(c) - 1, e.value, press, nowMs);
        else if (e.kind == Kind::Pressure)
            perf_.padPressure(hal::indexOf(c) - 1, e.value);
        if ((cap & kSharePads) != 0)
            shell_.forward(e, nowMs);
        return;
    }
    if (hal::isStep(c) && (press || release))
    {
        const int step = hal::indexOf(c);
        const auto key = std::uint32_t {1} << (step - 1);
        if (press)
        {
            if (steps_.ownsStepKeys())
            {
                steps_.stepKey(step, true, shift_);
                return;
            }
            if ((cap & kCaptureSteps) == 0)
                steps_.stepKey(step, true);
            shellStepKeys_ |= key;
        }
        else
        {
            if ((shellStepKeys_ & key) == 0)
            {
                if (steps_.ownsStepKeys())
                    steps_.stepKey(step, false); // a mode's own key (TRACK LENGTH's held step)
                return;
            }
            shellStepKeys_ &= ~key;
            steps_.stepKey(step, false);
        }
        shell_.forward(e, nowMs);
        return;
    }
    if (isBar(c) && (press || release))
    {
        if (press)
            steps_.barKey(barOf(c) + (shift_ && steps_.maxBars() > base::kStockBarsPerPattern ? 4 : 0));
        return;
    }
    if (c == Control::Back && press && steps_.back())
    {
        trace("SURFACE back -> length mode off");
        return; // BACK leaves LENGTH / TRACK LENGTH (the screen stays)
    }
    switch (c)
    {
    case Control::PadModeTrack:
    case Control::PadModeMute:
    case Control::PadModeSlice:
    case Control::PadModeScale:
        if (press || release)
            pads_.modeKey(c, press, nowMs);
        return;
    case Control::Scene:
        steps_.sceneKey(press);
        return;
    case Control::Pattern:
        if (press || release)
            steps_.patternKey(press, false);
        return;
    case Control::Play:
        if (press)
            perf_.play();
        return;
    case Control::Stop:
        if (press)
            perf_.stop();
        return;
    case Control::Rec:
        if ((cap & kCaptureRec) != 0)
            shell_.forward(e, nowMs); // the sampler's REC
        else if (press)
            perf_.toggleRecArm();
        return;
    case Control::ExtUndo:
    case Control::ExtRedo:
        if (press)
        {
            const bool undo = c == Control::ExtUndo;
            const bool ok = undo ? perf_.undo() : perf_.redo();
            trace("EDIT %s %s", undo ? "undo" : "redo", ok ? "ok" : "refused");
        }
        return;
    case Control::ExtTap:
        if (press)
            perf_.tap(nowMs);
        return;
    case Control::ExtNudgeDown:
    case Control::ExtNudgeUp:
        if (press || release)
            perf_.nudge(c == Control::ExtNudgeUp ? 1 : -1, press);
        return;
    case Control::ExtErase:
        if (press || release)
            perf_.erase(shell_.selectedTrack(), press);
        return;
    case Control::StripMode:
        if (press && ! stripModeSource_)
        {
            stripModeSource_ = e.source;
            if (shift_)
                perf_.toggleScratchMode();
            else
                stripModeDueMs_ = nowMs + kStripEditorHoldMs;
        }
        else if (release && stripModeSource_ == e.source)
        {
            checkStripMode(nowMs); // a long hold can end between UI frames
            if (stripModeDueMs_ >= 0)
                perf_.nextStripMode();
            stripModeDueMs_ = -1;
            stripModeSource_.reset();
            trace("RIBBON mode %d", perf_.stripMode());
        }
        return;
    case Control::StripHold:
        if (press)
            perf_.toggleStripHold();
        return;
    case Control::Strip:
        // Touch = contact at a position, Value = a move, Release = lifted (the position stays the last touched).
        if (e.kind == Kind::Touch || e.kind == Kind::Value || press)
            perf_.strip(e.value, true);
        else if (release)
            perf_.strip(e.value, false);
        return;
    case Control::MainVolume:
        if (e.kind == Kind::Value)
            perf_.setMainVolume(e.value);
        return;
    case Control::AfsActive:
    case Control::AfsDrive:
    case Control::AfsCutoff:
    case Control::AfsResonance:
    case Control::AfsHpCutoff:
        if (analogFilter)
            analogFilter(e);
        return;
    case Control::UsbStop:
        if (release)
        {
            usbStopDownMs_ = -1;
            ejected_ = false;
            bootmenuExitDownMs_ = -1;
            bootmenuExited_ = false;
        }
        break;
    default: break;
    }
    shell_.forward(e, nowMs);
}

void InputRouter::checkStripMode(double nowMs)
{
    if (stripModeDueMs_ < 0 || nowMs < stripModeDueMs_)
        return;
    stripModeDueMs_ = -1;
    if (! shell_.showing(Destination::TouchStrip))
        shell_.open(Destination::TouchStrip);
}

void InputRouter::frame(double nowMs)
{
    checkStripMode(nowMs);
    pads_.tick(nowMs);
    updateSilence(); // the screen changed without a key (touch)
    if (usbStopDownMs_ >= 0 && ! ejected_ && nowMs - usbStopDownMs_ >= kSafeEjectHoldMs)
    {
        ejected_ = true;
        trace("SURFACE usb.stop held -> safe eject");
        shell_.safeEject();
    }
    if (bootmenuExitDownMs_ >= 0 && ! bootmenuExited_ && nowMs - bootmenuExitDownMs_ >= kBootmenuExitHoldMs)
    {
        bootmenuExited_ = true;
        trace("SURFACE shift+usb.stop held -> exit to bootmenu");
        shell_.exitToBootmenu();
    }
}
} // namespace surface
