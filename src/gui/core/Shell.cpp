#include "gui/core/Shell.h"

#include "gui/core/Layout.h"
#include "gui/core/Timing.h"
#include "gui/core/Touch.h"
#include "gui/screens/TrackInfo.h"
#include "gui/theme/ClassicMixer.h"
#include "gui/theme/Draw.h"
#include "gui/theme/ThemeArt.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/Dialog.h"
#include "gui/widgets/GridPopup.h"
#include "gui/widgets/ListPopup.h"
#include "gui/widgets/Message.h"
#include "gui/widgets/Meter.h"
#include "gui/widgets/Modal.h"
#include "gui/widgets/PresetBrowser.h"
#include "gui/widgets/Progress.h"
#include "gui/widgets/SettingPopup.h"
#include "gui/widgets/Toast.h"
#include "params/Display.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;
using hal::Control;

constexpr auto kClassicHomeHeader = [] {
    auto p = tk::classic;
    p.surface2 = p.surface1;
    p.surface1 = p.bg;
    p.border = p.surface3;
    p.text1 = p.text2;
    p.text2 = p.text3;
    return p;
}();

// Fixed-area targets (UID-305, UI-206/207): the screen ids the screens register.
constexpr std::string_view kMenuTargets[] = {"trackSetting", "mixer", "xyfx", "arranger", "utility"};
constexpr int kArrangerMenu = 3; // XY FX (freesp16) sits between MIXER and ARRANGER
constexpr std::string_view kProject = "project", kSceneManager = "sceneManager", kBpmQuantize = "bpmQuantize",
                           kTrackType = "track.type", kUtility = "utility";
constexpr int kMaxPopupDepth = 2; // UID-914 (a Message may stack above, errors only)
constexpr double kDspIntervalMs = 1000; // DSP USAGE: one readout per second, the average load over it
constexpr float kDspHigh = 0.8f;        // the readout turns `warn` at or above 80 % (a lasting 100 % cracks)

// UI-102, UI-403: the screen an extension jump key opens; SHIFT gives the neighbouring fixed-area screen that has no
// key of its own (SHIFT + ext.mixer = ARRANGER, SHIFT + ext.utility = TRACK SETTING). Empty = not a jump key.
std::string_view jumpTarget(Control c, bool shift) noexcept
{
    switch (c)
    {
    case Control::ExtMixer:
        return shift ? kMenuTargets[kArrangerMenu] : kMenuTargets[1];
    case Control::ExtUtility:
        return shift ? kMenuTargets[0] : kUtility;
    case Control::ExtProject:
        return kProject;
    default:
        return {};
    }
}

const ScreenRegistry& required(const ScreenRegistry* r)
{
    static const ScreenRegistry empty{};
    return r != nullptr ? *r : empty;
}
const BodyRegistry& required(const BodyRegistry* r)
{
    static const BodyRegistry empty{};
    return r != nullptr ? *r : empty;
}

} // namespace

std::string_view ParamSource::label(std::string_view key, std::uint16_t scope, char* buf, int size) const
{
    const auto* s = spec(key);
    if (s == nullptr || s->kind != ColumnSpec::Kind::Enum || size <= 0)
        return {};
    const int n = s->formatValue(get(key, scope), buf, size);
    return n > 0 ? std::string_view(buf, static_cast<std::size_t>(std::min(n, size - 1))) : std::string_view{};
}

void ParamSource::turnStepLocks(std::string_view key, std::uint16_t scope, base::StepMask heldSteps,
                                const ColumnSpec& spec, int detents, bool fine)
{
    const float trackValue = get(key, scope);
    for (int s = 0; s < base::kStepsPerPattern; ++s)
    {
        if (! heldSteps[s])
            continue;
        const int step = s + 1;
        float value = trackValue;
        lockOf(key, scope, step, value);
        setLock(key, scope, step, spec.step(value, detents, fine));
    }
}

bool ParamSource::cycleLockEnd(std::string_view key, std::uint16_t scope, base::StepMask heldSteps)
{
    const unsigned modes = lockEnds(key);
    if ((modes & ~(1u << kLockStep)) == 0)
        return false; // STEP only
    int first = -1;
    for (int s = 0; s < base::kStepsPerPattern && first < 0; ++s)
        if (heldSteps[s])
            first = lockEndOf(key, scope, s + 1);
    if (first < 0)
        return false; // no held step has a lock of the key
    int next = first;
    for (int i = 1; i <= 3; ++i)
        if (const int m = (first + i) % 3; ((modes >> m) & 1u) != 0)
        {
            next = m;
            break;
        }
    base::StepMask change;
    for (int s = 0; s < base::kStepsPerPattern; ++s)
    {
        if (! heldSteps[s])
            continue;
        const int step = s + 1;
        if (const int now = lockEndOf(key, scope, step); now >= 0 && now != next)
            change[s] = true;
    }
    if (change.none())
        return false;
    setLockEnds(key, scope, change, next); // one undo step for the tap
    return true;
}

Shell::Shell(ShellConfig cfg)
    : screens_(required(cfg.screens)), bodies_(required(cfg.bodies)), popups_(cfg.popups), values_(cfg.values),
      measure_(std::move(cfg.measure)), log_(std::move(cfg.log)), commands_(std::move(cfg.commands)),
      views_(std::move(cfg.views)), nav_(screens_)
{
    if (measure_)
        classicMeasure_ = [this](TextStyleId style, std::string_view text)
        { return measure_(classicTextStyle(style), text); };
    nav_.setPresenter(this);
    rail_.reserve(L::railCompactMax);
    slideList_.reserve(2048, 16384);
    stack_.reserve(4);
    closing_.reserve(4);
    state_.tracks[0].hasContent = false;
    // THEME (UID-051): the saved choice (or the setting's default) from the start, as the UTILITY row shows it.
    if (values_ != nullptr && values_->spec("ui.theme") != nullptr)
        state_.skin = theme::skinFromPreference(values_->get("ui.theme", 0));
    enterScreen(0);
}

Shell::~Shell()
{
    // A body may call back into the shell from its destructor (it unbinds its strip override, which walks the popup
    // stack): destroy it first, while every member it reaches is still alive.
    body_.reset();
    meter_.reset();
}

void Shell::log(const char* fmt, ...) const
{
    if (! log_)
        return;
    char line[200];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(line, sizeof line, fmt, args);
    va_end(args);
    log_(line);
}

UiContext Shell::context(const tokens::Palette& p, double nowMs)
{
    const bool classic = p.classic && ! p.driftos;
    return UiContext{p,
                     classic ? classicMeasure_ : measure_,
                     nowMs,
                     focus_,
                     trackTextStep_,
                     trackTextHoldSteps_,
                     textScale_,
                     animateTrackText_ ? &trackTextWakeStep_ : nullptr,
                     waveStyle_,
                     scrollNames_,
                     touchOnRelease_,
                     true};
}

// --- navigation ------------------------------------------------------------------------------------------------------
void Shell::enterScreen(double nowMs)
{
    seenChanges_ = nav_.changes();
    if (! nav_.hasCurrent())
        return;
    const auto& s = nav_.current();
    screenSinceMs_ = nowMs;
    restartTrackText_ = true;
    screenDirection_ = nav_.lastDirection();
    stripOverride_ = nullptr;
    focus_.screen = s.id;
    focus_.stripBound = false;
    const int remembered = nav_.focusOf(s.id);
    const bool compact = s.rail.size() > L::railMax;
    rail_.clear();
    const auto rects = L::bodyRects(s.body);
    const float railWidth = rects.rail.w > 0 ? rects.rail.w : L::railW;
    for (std::size_t i = 0; i < s.rail.size() && i < L::railCompactMax; ++i)
        rail_.emplace_back(&s.rail[i], static_cast<int>(i), compact, railWidth);
    railOwner_ = nullptr;
    stripOwner_ = nullptr;
    leaveGuard_ = nullptr;
    presetOwner_ = nullptr;
    selectionKeeper_ = nullptr;
    body_.reset(); // the old body goes before the new one is made (it may unbind what the new one binds)
    const auto make = s.bodyComponent.empty() ? nullptr : bodies_.find(s.bodyComponent);
    body_ = make != nullptr ? make(s, BodyArgs{rects.content, {}, this}) : nullptr;
    railOwner_ = dynamic_cast<RailOwner*>(body_.get());
    stripOwner_ = dynamic_cast<StripOwner*>(body_.get());
    leaveGuard_ = dynamic_cast<LeaveGuard*>(body_.get());
    presetOwner_ = dynamic_cast<PresetOwner*>(body_.get());
    selectionKeeper_ = dynamic_cast<SelectionKeeper*>(body_.get());
    meter_.reset();
    if (! s.meter.empty())
        meter_ = std::make_unique<Meter>(rects.meter, s.meter, &state_, &feeds_);
    touchOwner_ = TouchOwner::None;
    state_.sequenceStepTouched = false;
    state_.setTouchStepHeld(0);
    dragColumn_ = -1;
    closing_.clear();           // a fading popup may draw state of the screen it belonged to
    state_.bypassMode = false;  // the BYPASS mode ends with its screen (UI-221)
    state_.sceneLocked = false; // the next body says whether SCENE | PATTERN stays greyed
    state_.samplerRec = false;  // … and whether the status-row REC shows the sampler
    // Focus: the remembered one (UI-009), else the body when it has one, else the first rail item (holes skipped).
    int firstItem = -1;
    for (int i = 0; i < static_cast<int>(rail_.size()) && firstItem < 0; ++i)
        firstItem = railFocusable(i) ? i : -1;
    focus_.focused = railFocusable(remembered) ? remembered : (body_ != nullptr ? -1 : firstItem);
    boundSource_ = nullptr;
    resolveStrip();
    changedSinceFrame_ = true;
    char crumb[160];
    int n = 0;
    for (const auto t : nav_.breadcrumb())
        if (n < static_cast<int>(sizeof crumb))
            n += std::snprintf(crumb + n, sizeof crumb - static_cast<std::size_t>(n), "%s%.*s", n ? " > " : "",
                               static_cast<int>(t.size()), t.data());
    log("NAV %.*s (%s)", static_cast<int>(s.id.size()), s.id.data(), n > 0 ? crumb : "");
}

bool Shell::open(std::string_view id)
{
    if (blocksNavigation())
        return true;
    // A guarded body is asked before a screen change; popups and the current screen pass.
    if (leaveGuard_ != nullptr && nav_.hasCurrent() && id != nav_.current().id && nav_.resolve(id) != nullptr &&
        ! leaveGuard_->mayLeave(id))
        return true;
    nav_.rememberFocus(focus_.focused);
    const bool fromTrack = id == "mixer" && nav_.current().id == "track.menu";
    const bool returnToCaller = fromTrack || (id == "track.generate" && nav_.current().id != "track.sequence");
    if (! nav_.open(id, returnToCaller))
    {
        log("NAV %.*s not registered", static_cast<int>(id.size()), id.data());
        return false;
    }
    if (fromTrack)
        mixerReturnTrack_ = state_.selectedTrack;
    return true;
}

void Shell::back()
{
    if (! popupOpen() && leaveGuard_ != nullptr && ! leaveGuard_->mayLeave({}))
        return;
    if (! popupOpen())
        nav_.rememberFocus(focus_.focused);
    const bool leavingMixer = ! popupOpen() && nav_.current().id == "mixer";
    nav_.back();
    if (leavingMixer && nav_.current().id == "track.menu")
        selectTrack(mixerReturnTrack_);
}

void Shell::home()
{
    if (blocksNavigation())
        return; // a blocking progress ignores HOME until done
    if (! popupOpen() && leaveGuard_ != nullptr && nav_.hasCurrent() && nav_.current().id != Navigator::kRoot &&
        ! leaveGuard_->mayLeave(Navigator::kRoot))
        return;
    nav_.rememberFocus(focus_.focused);
    nav_.home();
}

void Shell::selectTrack(int t)
{
    if (t < 1 || t > base::kTracks || t == state_.selectedTrack)
        return;
    if (selectionKeeper_ != nullptr && selectionKeeper_->keepsSelection(t))
        return;               // the pad still plays through the surface path
    state_.selectedTrack = t; // screens follow the selection (UI-205, UI-405)
    if (focus_.screen != "home" && focus_.screen != "trackSetting")
        restartTrackText_ = true;
    changedSinceFrame_ = true;
}

void Shell::bindStrip(const StripSpec* strip)
{
    stripOverride_ = strip;
    focus_.stripBound = strip != nullptr;
    resolveStrip();
}

void Shell::showToast(std::string_view text)
{
    ToastRequest r;
    r.text.assign(text);
    showToast(std::move(r));
}

// --- strip binding ---------------------------------------------------------------------------------------------------
void Shell::resolveStrip()
{
    if (! nav_.hasCurrent())
        return;
    const PopupWidget* top = nullptr;
    for (auto it = stack_.rbegin(); it != stack_.rend() && top == nullptr; ++it)
        if (! (*it)->closed && ! (*it)->bindings().empty())
            top = it->get();
    popupStrip_ = top != nullptr;
    const auto* selected = stripOverride_;
    if (selected == nullptr && stripOwner_ != nullptr && top == nullptr)
        selected = stripOwner_->contextualStrip();
    const auto& strip = selected != nullptr ? *selected : nav_.current().strip;
    const void* source = top != nullptr ? static_cast<const void*>(top) : static_cast<const void*>(&strip);
    const bool shiftPage = top == nullptr && state_.shift && ! strip.shiftTab.empty();
    if (source == boundSource_ && shiftPage == boundShiftPage_)
        return;
    boundSource_ = source;
    boundShiftPage_ = shiftPage;
    boundShiftFine_ = shiftPage ? strip.shiftFine : 0;
    bound_.fill(nullptr);
    boundKey_.fill({});
    touchedMs_.fill(-1e9);
    if (top != nullptr) // the popup's own columns (UID-125); no tab
    {
        for (const auto& b : top->bindings())
            if (b.column < base::kKnobs && values_ != nullptr)
            {
                boundKey_[b.column] = b.key;
                bound_[b.column] = values_->spec(b.key);
            }
        groupMask_ = 0;
        tab_.set({});
        return;
    }
    const auto& columns = shiftPage ? strip.shiftColumns : strip.columns;
    for (std::size_t n = 0; n < bound_.size(); ++n)
    {
        boundKey_[n] = columns[n];
        const auto* own = stripOwner_ != nullptr && ! columns[n].empty() ? stripOwner_->stripSpec(columns[n])
                                                                                : nullptr;
        bound_[n] = own != nullptr                                       ? own
                    : columns[n].empty() || values_ == nullptr ? nullptr
                                                                     : values_->spec(columns[n]);
    }
    groupMask_ = strip.groupMask;
    tab_.set(shiftPage ? strip.shiftTab : strip.tab);
}

void Shell::turnEncoder(int n0, int detents, double nowMs)
{
    if (n0 < 0 || n0 >= base::kKnobs || values_ == nullptr)
        return;
    const auto n = static_cast<std::size_t>(n0);
    const auto* spec = bound_[n];
    const auto key = boundKey_[n];
    const auto& col = strip_.model().columns[n];
    if (spec == nullptr || col.disabled || col.readOnly || detents == 0)
        return; // an empty or disabled column ignores its encoder (UI-002/003)
    const auto scope = state_.trackScope();
    const bool fine = state_.shift && (! boundShiftPage_ || ((boundShiftFine_ >> n0) & 1u) != 0);
    if (state_.stepHeld > 0 && spec->lockable)
        state_.markStepKeysEdited();
    if (stripOwner_ != nullptr && ! popupStrip_ && stripOwner_->stripTurn(n0, *spec, detents, fine))
    {
        touchedMs_[n] = nowMs;
        strip_.lastTouchMs = nowMs;
        changedSinceFrame_ = true;
        log("INPUT knob%d %+d (%.*s, screen)", n0 + 1, detents, static_cast<int>(key.size()), key.data());
        return;
    }
    if (state_.stepHeld > 0)
    {
        if (! spec->lockable)
            return; // greyed while a step is held (UI-204)
        values_->turnStepLocks(key, scope, state_.heldPatternSteps(), *spec, detents, fine);
    }
    else
        values_->set(key, scope, spec->step(values_->get(key, scope), detents, fine));
    touchedMs_[n] = nowMs;
    strip_.lastTouchMs = nowMs;
    changedSinceFrame_ = true;
    float now = values_->get(key, scope);
    if (state_.stepHeld > 0)
        values_->lockOf(key, scope, state_.heldPatternStep(), now);
    char buf[32];
    const int len = std::clamp(spec->formatValue(now, buf, sizeof buf), 0, static_cast<int>(sizeof buf) - 1);
    log("INPUT knob%d %+d (%.*s = %.*s%s)", n0 + 1, detents, static_cast<int>(key.size()), key.data(), len, buf,
        state_.stepHeld > 0 ? " lock" : "");
}

bool Shell::tapLockEnd(int n0)
{
    if (state_.stepHeld <= 0 || popupStrip_ || values_ == nullptr || n0 < 0 || n0 >= base::kKnobs)
        return false;
    updateStripModel(nowMs_);
    const auto n = static_cast<std::size_t>(n0);
    const auto* spec = bound_[n];
    if (spec == nullptr || ! spec->lockable)
        return false;
    const auto key = boundKey_[n];
    const auto scope = state_.trackScope();
    if (! values_->cycleLockEnd(key, scope, state_.heldPatternSteps()))
        return false;
    state_.markStepKeysEdited(); // the held step keys were edited: their release keeps the steps as they are
    changedSinceFrame_ = true;
    static constexpr const char* names[] = {"STEP", "LATCH", "RING"};
    const int mode = values_->lockEndOf(key, scope, state_.heldPatternStep());
    log("INPUT lock end %.*s = %s", static_cast<int>(key.size()), key.data(),
        mode >= 0 && mode < 3 ? names[mode] : "?");
    return true;
}

void Shell::updateStripModel(double nowMs)
{
    resolveStrip();
    auto& m = strip_.model();
    m.stepHeld = state_.stepHeld;
    m.groupMask = groupMask_;
    // "{track}" in a tab is the selected track's number (HOME: "TRACK {track}" → "TRACK 1").
    const auto overrideTab = stripOwner_ && ! popupStrip_ ? stripOwner_->stripTab() : std::string_view {};
    const auto t = overrideTab.empty() ? tab_.view() : overrideTab;
    if (const auto at = t.find("{track}"); at != std::string_view::npos)
    {
        tabShown_.format("%.*s%d%.*s", static_cast<int>(at), t.data(), state_.selectedTrack,
                         static_cast<int>(t.size() - at - 7), t.data() + at + 7);
        m.tab = tabShown_.view();
    }
    else
        m.tab = t;
    const auto scope = state_.trackScope();
    const bool homeReadout = state_.skin == theme::Skin::Classic && focus_.screen == "home" && ! popupStrip_;
    bool live = false;
    for (std::size_t n = 0; n < m.columns.size(); ++n)
    {
        auto& c = m.columns[n];
        c = {};
        const auto* spec = bound_[n];
        if (spec == nullptr)
            continue;
        const auto key = boundKey_[n];
        c.spec = spec;
        c.compactReadout = homeReadout;
        c.value = values_->get(key, scope);
        if (state_.stepHeld > 0)
        {
            float lock = 0;
            if (values_->lockOf(key, scope, state_.heldPatternStep(), lock))
            {
                c.locked = true;
                c.value = lock;
                // Its end mode under the value (STEP, the default, untagged); a tap on the column cycles it.
                const int end = values_->lockEndOf(key, scope, state_.heldPatternStep());
                c.subReadout = end == ParamSource::kLockLatch ? "LATCH" : end == ParamSource::kLockRing ? "RING" : "";
            }
            c.disabled = ! spec->lockable;
        }
        if (float now = 0; values_->liveOf(key, scope, now)) // the moving value: not while a step shows its locks
        {
            live = true;
            c.hasLive = state_.stepHeld == 0;
            c.live = now;
        }
        if ((key == "env.attack" || key == "env.hold" || key == "env.release") && values_->stockEnvelopeTiming(scope))
        {
            namespace env = params::display::ampenv;
            const auto stage = key == "env.hold" ? env::EnvStage::Hold : env::EnvStage::Release;
            const bool sync = values_->get("env.sync", scope) >= 0.5f;
            const double bpm = std::strtod(state_.bpm.text, nullptr);
            auto& text = envelopeTimeText_[n];
            const int len = env::formatEnvTime(stage, env::clampIndex(stage, c.value), sync, text.data(),
                                               static_cast<int>(text.size()), true, bpm);
            c.valueText = {text.data(), static_cast<std::size_t>(std::clamp(len, 0, static_cast<int>(text.size()) - 1))};
        }
        if (values_->columnDisabled(key, scope))
            c.disabled = true;
        c.touched = nowMs - touchedMs_[n] < timing::recentlyTouchedMs;
        c.fine = state_.shift && (! boundShiftPage_ || ((boundShiftFine_ >> n) & 1u) != 0);
        int mark = 0; // MOTION RECORD's M badge: a recorded lane under the column in the current pattern
        if (const int lane = values_->motionLane(key, scope, mark); lane >= 0)
            c.motion = static_cast<std::uint8_t>(mark), c.motionLane = lane;
        if (stripOwner_ != nullptr && ! popupStrip_)
            stripOwner_->stripColumn(static_cast<int>(n), c);
    }
    stripLive_ = live;
    if (live)
        drawnLiveSerial_ = stripLiveSerial();
}

// The bound columns' keys at the strip's track only (an FX knob's LFO, or another track's VOLUME, leaves HOME's
// VOLUME).
std::uint32_t Shell::stripLiveSerial() const
{
    std::uint32_t serial = 0;
    const auto scope = state_.trackScope();
    for (std::size_t n = 0; n < boundKey_.size(); ++n)
        if (bound_[n] != nullptr)
            serial += values_->liveSerialAt(boundKey_[n], scope);
    return serial;
}

TouchStripView Shell::touchStrip() const
{
    TouchStripView t;
    if (const auto* v = static_cast<const TouchStripView*>(view(kTouchStripView)); v != nullptr)
    {
        t = *v;
        t.count = std::clamp(t.count, 0, TouchStripView::kMaxOwners);
    }
    return t;
}

// Show STOP STEPS beside MUTE when it is enabled, with a count for mixed scenes.
std::string_view Shell::muteModeSummary()
{
    if (state_.padMuteView != UiState::PadMuteView::Mute || values_ == nullptr ||
        values_->spec("track.muteMode") == nullptr)
        return {};
    int steps = 0;
    for (int t = 1; t <= base::kTracks; ++t)
        steps += values_->get("track.muteMode", state_.trackScope(t)) >= 0.5f ? 1 : 0;
    if (steps == 0)
        return {};
    if (steps == base::kTracks)
        return "STOP STEPS";
    muteModeText_.format("SOUND %d \xC2\xB7 STEPS %d", base::kTracks - steps, steps); // ·
    return muteModeText_.view();
}

bool Shell::dspShown() const
{
    return values_ != nullptr && values_->spec("ui.showDsp") != nullptr && values_->get("ui.showDsp", 0) >= 0.5f;
}

void Shell::updateFrameModels(double nowMs)
{
    const auto& s = nav_.current();
    // DSP USAGE: the time the audio callback took against the real time it rendered, averaged over the last second;
    // `warn` from 80 % or when the device had an xrun (an audible crack) within that second. "--" for the first second
    // after it turns on (the device's window starts then) and without a device.
    const bool showDsp = dspShown();
    if (showDsp && ! dspShown_)
    {
        dsp_ = dspLoad_ ? dspLoad_() : DspLoad{}; // drops the load gathered while the readout was off
        dspSampledMs_ = nowMs;
        dspHigh_ = false;
        dspText_.set("--");
    }
    else if (showDsp && nowMs - dspSampledMs_ >= kDspIntervalMs)
    {
        dspSampledMs_ = nowMs;
        const DspLoad d = dspLoad_ ? dspLoad_() : DspLoad{};
        dspHigh_ = d.load >= kDspHigh || d.xruns != dsp_.xruns;
        dsp_ = d;
        if (d.load >= 0)
            dspText_.format("%d%%", static_cast<int>(std::lround(std::min(d.load, 9.99f) * 100.0f)));
        else
            dspText_.set("--");
    }
    dspShown_ = showDsp;
    drawnStrip_ = touchStrip();
    statusRow_.set({nav_.breadcrumb(),
                    state_.playing,
                    state_.recArmed || state_.samplerRec,
                    state_.midiInAtMs,
                    state_.midiOutAtMs,
                    state_.syncBadge,
                    state_.syncLost,
                    showDsp ? dspText_.view() : std::string_view{},
                    showDsp && dspHigh_,
                    state_.padMuteView,
                    muteModeSummary(),
                    state_.cpuTemp.view(),
                    s.alignToPads,
                    {drawnStrip_.owners.data(), static_cast<std::size_t>(drawnStrip_.count)}});
    drawnPadMuteView_ = state_.padMuteView;
    drawnCpuTemp_.set(state_.cpuTemp.view());
    ContextBarModel cb = contextBar_.model();
    cb.kind = s.contextBar;
    cb.alignToPads = s.alignToPads;
    bool projectPage = false;
    for (const auto id : nav_.path())
        projectPage |= id == kProject;
    cb.back = s.contextBar == ContextBarKind::TrackContext || s.contextBar == ContextBarKind::TrackTypeBypass ||
              projectPage || nav_.hasCaller();
    cb.bpm = state_.bpm.view();
    cb.quantize = state_.quantize.view();
    sceneText_.format("%02d", state_.scene);
    patternText_.format("%02d", state_.pattern);
    cb.scene = sceneText_.view();
    cb.pattern = patternText_.view();
    cb.position = state_.position.view();
    cb.playing = state_.playing;
    cb.sceneSelected = s.id == kSceneManager;
    cb.sceneDimmed = state_.sceneLocked; // UI-206
    cb.menuSelected = -1;
    for (const auto id : nav_.path())
        for (int i = 0; i < static_cast<int>(std::size(kMenuTargets)); ++i)
            if (id == kMenuTargets[i])
                cb.menuSelected = i;
    const auto& tr = state_.selected();
    cb.track = state_.selectedTrack;
    cb.trackColour = values_ != nullptr ? screens::padColour(*this, state_.selectedTrack) : state_.selectedTrack;
    cb.trackName = tr.name;
    cb.typeBadge = tr.typeBadge;
    // TRACK MENU (UI-225): the type's full name; the badges stay short.
    cb.trackType = tr.typeBadge == "SMPL"   ? std::string_view("SAMPLE")
                   : (tr.typeBadge == "SYNTH" || tr.typeBadge == "AS-1") ? std::string_view("EXTERNAL SYNTH")
                   : tr.typeBadge == "PLUG" ? std::string_view("PLUGIN")
                                            : tr.typeBadge;
    cb.stretchBadge = tr.hasContent ? tr.stretchBadge : std::string_view{};
    cb.loopGlyph = tr.hasContent ? tr.loopGlyph : std::string_view{};
    cb.missing = tr.missing;
    cb.bypass = state_.bypassMode;
    // A body that shows a slot with presets puts its PRESET card in slot E (gui/core/Presets.h).
    auto* presets = presetOwner_ != nullptr ? presetOwner_->presetSource() : nullptr;
    cb.preset = presets != nullptr && presets->info(presetInfo_);
    cb.presetKey = {};
    if (cb.preset)
    {
        presetCaption_ = presetCaption(presetInfo_);
        presetName_ = presetInfo_.name.empty() ? std::string("No preset") : presetInfo_.name;
        cb.presetCaption = presetCaption_;
        cb.presetName = presetName_;
        cb.presetModified = presetInfo_.modified;
        cb.presetNone = presetInfo_.name.empty();
        cb.presetOrigin = presetInfo_.origin == PresetKind::User      ? std::string_view("USER")
                          : presetInfo_.origin == PresetKind::Factory ? std::string_view("FACTORY")
                                                                      : std::string_view{}; // INIT says it
        cb.presetChip = presetInfo_.chip;
        cb.presetKey = presetOwner_->presetKey();
        cb.back = true; // the card replaces the menu buttons: BACK leaves
    }
    // ON RELEASE: a held button shows pressed while the finger is on it, its screen is shown and no popup covers it
    // (a screen change cancels the button; a popup takes the lift).
    const bool held = heldButton_.changes == nav_.changes() && ! popupOpen();
    if (held && heldButton_.kind == HeldButton::Kind::Context)
        cb.pressed = heldButton_.index;
    else if (nowMs - pressedAtMs_ > tk::motionFastMs)
        cb.pressed = -1; // pressed state for motion.fast (UID-156)
    contextBar_.set(cb);

    // Rail items: toggles and options show their bound parameter; a RailOwner body refines the state.
    const auto scope = state_.trackScope();
    for (std::size_t i = 0; i < rail_.size(); ++i)
    {
        auto& item = rail_[i];
        auto& st = item.state();
        if (isRailHole(*item.spec()))
            continue;
        st.focused = focus_.focused == static_cast<int>(i) && ! popupOpen();
        st.pressed = held && heldButton_.kind == HeldButton::Kind::Rail && heldButton_.index == static_cast<int>(i);
        const auto key = item.spec()->binds;
        const auto* spec = key.empty() || values_ == nullptr ? nullptr : values_->spec(key);
        st.disabled = ! item.spec()->opens.empty() && nav_.resolve(item.spec()->opens) == nullptr &&
                      ! popupKnown(item.spec()->opens);
        if (spec != nullptr)
        {
            st.on = values_->get(key, scope) >= 0.5f;
            if (item.spec()->kind == RailItemSpec::Kind::Option)
                st.value = values_->label(key, scope, railText_[i].data(), static_cast<int>(railText_[i].size()));
        }
        if (railOwner_ != nullptr)
            railOwner_->railState(static_cast<int>(i), *item.spec(), st);
    }
}

void Shell::frame(DrawList& dl, double nowMs, float textScale, std::optional<TextScrollTick> scrollTick)
{
    nowMs_ = nowMs;
    textScale_ = textScale;
    eraseClosedPopups();
    if (nav_.changes() != seenChanges_)
        enterScreen(nowMs);
    if (! nav_.hasCurrent())
        return;
    feeds_.poll(nowMs, &state_);
    updateFrameModels(nowMs);
    const bool twoTone =
        values_ != nullptr && values_->spec("ui.waveStyle") != nullptr && values_->get("ui.waveStyle", 0) >= 0.5f;
    waveStyle_ = twoTone ? WaveStyle::TwoTone : WaveStyle::Standard; // UTILITY › DISPLAY › WAVEFORM STYLE
    // UTILITY › DISPLAY › SCROLL NAMES, in every theme (ON when the setting is not offered).
    scrollNames_ = values_ == nullptr || values_->spec("ui.scrollNames") == nullptr ||
                   values_->get("ui.scrollNames", 0) >= 0.5f;
    // UTILITY › DISPLAY › TOUCH BUTTON RESPONSE (ON TOUCH when the setting is not offered).
    touchOnRelease_ = values_ != nullptr && values_->spec("ui.touchRelease") != nullptr &&
                      values_->get("ui.touchRelease", 0) >= 0.5f;

    const auto& base = theme::screenPalette(state_.skin, current().id);
    const bool classic = base.classic && ! base.driftos;
    // A modal owns the display while it is visible or fading. Background names sit still until it closes.
    const bool modal = std::any_of(stack_.begin(), stack_.end(),
                                   [nowMs](const auto& p) { return p->modal() && p->visibleAt(nowMs); }) ||
                       std::any_of(closing_.begin(), closing_.end(),
                                   [nowMs](const auto& p) { return p->modal() && nowMs - p->closedMs < tk::motionBaseMs; });
    const auto tick = scrollTick ? *scrollTick : TextScrollCadence::atTime(nowMs);
    const bool enabled = (scrollNames_ || current().bodyComponent == "SettingsList") && ! state_.reduceMotion;
    const bool animate = enabled && ! modal;
    if (restartTrackText_ || ! enabled || tick.step < trackTextLastTick_ || tick.holdSteps != trackTextHoldSteps_ ||
        (animateTrackText_ && trackTextWakeStep_ == kNoTextWake))
        trackTextStep_ = 0;
    else if (animate && animateTrackText_)
        trackTextStep_ += tick.step - trackTextLastTick_;
    // Keep the last drawn position behind a modal and drop the covered display ticks when it closes.
    restartTrackText_ = false;
    trackTextLastTick_ = tick.step;
    trackTextHoldSteps_ = tick.holdSteps;
    animateTrackText_ = animate;
    trackTextWakeStep_ = kNoTextWake;
    auto ctx = context(base, nowMs);
    dl.setClassicText(classic);
    dl.fill(L::canvas, base.bg);
    if (base.driftos) // the panel-sized backdrop under everything, never faded
        theme::drawFlare(dl, L::canvas);

    // Body, with the screen push/pop transition: cross-fade + 16 lpx slide in the direction of travel (motion.slow).
    const double slowMs = state_.reduceMotion ? 0 : tk::motionSlowMs;
    const float t = theme::ease(theme::progress(nowMs, screenSinceMs_, slowMs));
    const auto bodyPalette = t < 1 ? theme::faded(base, t) : base;
    auto bodyCtx = context(bodyPalette, nowMs);
    // During the transition the body is built into a scratch list and re-appended shifted by the slide offset (the
    // DrawList has no transform); otherwise it is built in place.
    const float slide =
        t < 1 && screenDirection_ != 0 ? L::screenSlide * (1 - t) * static_cast<float>(screenDirection_) : 0;
    auto& target = slide != 0 ? slideList_ : dl;
    if (slide != 0)
    {
        slideList_.clear();
        slideList_.setClassicText(classic);
    }
    for (std::size_t i = 0; i < rail_.size(); ++i)
    {
        const auto& item = rail_[i];
        if (isRailHole(*item.spec()))
            continue;
        if (railOwner_ == nullptr ||
            ! railOwner_->railDraw(static_cast<int>(i), *item.spec(), item.state(), target, bodyCtx))
            item.build(target, bodyCtx);
    }
    if (meter_)
        meter_->build(target, bodyCtx);
    if (body_)
        body_->build(target, bodyCtx);
    updateStripModel(nowMs); // a body can bind the strip it needs while building
    if (slide != 0)
    {
        for (const auto& c : slideList_.commands())
        {
            const RectF r{c.rect.x + slide, c.rect.y, c.rect.w, c.rect.h};
            if (c.op == DrawCmd::Op::Fill)
                dl.fill(r, c.argb, c.radius);
            else if (c.op == DrawCmd::Op::Stroke)
                dl.stroke(r, c.argb, c.strokeWidth, c.radius);
            else if (c.op == DrawCmd::Op::Image)
                dl.image(r, *c.image, c.argb);
            else
            {
                const auto clip =
                    c.textClip.active() ? TextClip{c.textClip.left + slide, c.textClip.right + slide} : TextClip{};
                dl.text(r.x, r.y, c.align, c.style, c.argb, slideList_.textOf(c), c.tracking, clip, c.scrollPixels,
                        c.marquee, c.scrollTravelPixels);
            }
        }
    }

    // The frame regions never animate (UID-015: static chrome).
    const auto headerCtx = state_.skin == theme::Skin::Classic && focus_.screen == "home"
                               ? context(kClassicHomeHeader, nowMs)
                               : ctx;
    statusRow_.build(dl, headerCtx);
    contextBar_.build(dl, headerCtx);
    // A popup that covers the knob strip, or whose panel runs into it, hides the strip. Otherwise the strip's
    // captions and values show below the panel's lower edge, cut in half (SELECT FX, PRESETS, BPM/QUANTIZE). A popup
    // that binds the strip to its own columns (UID-125) keeps it.
    const auto overlapsStrip = [](const std::unique_ptr<PopupWidget>& p)
    {
        if (p->coversStrip())
            return true;
        const auto b = p->bounds();
        return p->bindings().empty() && b.w > 0 && b.bottom() > L::stripY + 8;
    };
    const bool covered = std::any_of(stack_.begin(), stack_.end(), overlapsStrip) ||
                         std::any_of(closing_.begin(), closing_.end(), overlapsStrip);
    if (! covered)
        strip_.build(dl, ctx);
    buildPopups(dl, base, ctx, nowMs);
    // The longest visible label sets the cycle. Shorter labels hold at their own end until it restarts.
    const int visibleTravel = dl.maxTextScrollTravel();
    if (! modal && trackTextTravelPixels_ != visibleTravel)
    {
        trackTextTravelPixels_ = visibleTravel;
        trackTextStep_ = 0;
    }
    if (visibleTravel > 0)
    {
        const int cycleTravel = trackTextTravelPixels_ > 0 ? trackTextTravelPixels_ : visibleTravel;
        const auto position = textScrollPosition(trackTextStep_, trackTextHoldSteps_, cycleTravel);
        dl.setSharedTextScrollOffset(position.pixels);
        if (animate)
            trackTextWakeStep_ = position.nextChange;
    }
    changedSinceFrame_ = false;
}

void Shell::buildPopups(DrawList& dl, const tokens::Palette& base, UiContext& ctx, double nowMs)
{
    // A scrim under each modal level (a nested popup dims its parent with a second scrim, UID-914).
    const double baseMs = state_.reduceMotion ? 0 : tk::motionBaseMs;
    int level = 0;
    for (const auto& p : stack_)
    {
        if (! p->modal() || ! p->visibleAt(nowMs))
            continue;
        const float e = theme::ease(theme::progress(nowMs, p->openedMs, baseMs));
        draw::scrim(dl, theme::faded(base, e), L::canvas);
        p->dx = level > 0 && p->kind() == PopupSpec::Kind::List ? L::nestedOffset : 0;
        p->dy = L::popupRise * (1 - e) + p->dx;
        const auto pal = e < 1 ? theme::faded(base, e) : base;
        auto pctx = context(pal, nowMs);
        p->build(dl, pctx);
        ++level;
    }
    // Closing popups: the reverse of the open transition (fade + 8 lpx sink), scrim included.
    for (auto& p : closing_)
    {
        const float e = 1 - theme::ease(theme::progress(nowMs, p->closedMs, baseMs));
        if (e <= 0)
            continue;
        draw::scrim(dl, theme::faded(base, e), L::canvas);
        p->dy = L::popupRise * (1 - e) + p->dx;
        const auto pal = theme::faded(base, e);
        auto pctx = context(pal, nowMs);
        p->build(dl, pctx);
    }
    closing_.erase(
        std::remove_if(closing_.begin(), closing_.end(), [&](const auto& p) { return nowMs - p->closedMs >= baseMs; }),
        closing_.end());
    // Caution chips and the toast above the scrim (UID-916): at most two chips, then the newest plus "+n" (UID-909).
    if (cautionCount_ > 0)
    {
        float right = L::notifyX1;
        if (cautionCount_ > 2)
        {
            moreText_.format("+%d", static_cast<int>(cautionCount_ - 1));
            right = Toast::drawCautionChip(dl, ctx, right, moreText_.view()) - tk::space[2];
            Toast::drawCautionChip(dl, ctx, right, cautions_[cautionCount_ - 1].text);
        }
        else
            for (std::size_t i = cautionCount_; i-- > 0;)
                right = Toast::drawCautionChip(dl, ctx, right, cautions_[i].text) - tk::space[2];
    }
    if (toast_)
    {
        toast_->tick(nowMs, ctx.measure);
        if (! toast_->closed)
            toast_->build(dl, ctx);
    }
}

bool Shell::dirty(double nowMs, std::optional<TextScrollTick> scrollTick) const
{
    if (nav_.changes() != seenChanges_)
        return true;
    if (animateTrackText_ && trackTextWakeStep_ != kNoTextWake)
    {
        const auto tick = scrollTick ? *scrollTick : TextScrollCadence::atTime(nowMs);
        if (tick.step < trackTextLastTick_ || tick.holdSteps != trackTextHoldSteps_ ||
            tick.step - trackTextLastTick_ >= trackTextWakeStep_ - trackTextStep_)
            return true;
    }
    if (changedSinceFrame_ || nowMs - screenSinceMs_ < tk::motionSlowMs + 20 || strip_.dirty(nowMs) ||
        statusRow_.dirty(nowMs) || state_.padMuteView != drawnPadMuteView_ ||
        state_.cpuTemp.view() != drawnCpuTemp_.view())
        return true;
    if (const auto strip = touchStrip(); strip.count != drawnStrip_.count || strip.owners != drawnStrip_.owners)
        return true;
    if (dspShown() != dspShown_ || (dspShown_ && nowMs - dspSampledMs_ >= kDspIntervalMs))
        return true; // the DSP readout turned on or off, or is due
    if (stripLive_ && values_ != nullptr && stripLiveSerial() != drawnLiveSerial_)
        return true; // a live value on the strip moved
    if ((body_ && body_->dirty(nowMs)) || (meter_ && meter_->dirty(nowMs)) || (toast_ && ! toast_->closed))
        return true;
    for (const auto& p : stack_)
        if (nowMs - p->openedMs < tk::motionBaseMs + timing::progressDelayMs + 20 || p->dirty(nowMs))
            return true;
    return ! closing_.empty();
}

// --- input -----------------------------------------------------------------------------------------------------------
void Shell::interruptAnimations() noexcept
{
    screenSinceMs_ = -1e9; // UID-065: input applies immediately and every running transition jumps to its end
    closing_.clear();      // a close fade ends at once
    for (auto& p : stack_)
        if (p->kind() != PopupSpec::Kind::Message || p->visibleAt(nowMs_))
            p->openedMs = std::min(p->openedMs, nowMs_ - tk::motionBaseMs);
}

bool Shell::railAvailable(int i) const noexcept
{
    return i >= 0 && i < static_cast<int>(rail_.size()) && ! isRailHole(*rail_[static_cast<std::size_t>(i)].spec());
}

bool Shell::railFocusable(int i) const noexcept
{
    return railAvailable(i) && rail_[static_cast<std::size_t>(i)].spec()->selectorFocusable;
}

RectF Shell::railRect(int i) const noexcept
{
    const auto& item = rail_[static_cast<std::size_t>(i)];
    RectF r = item.bounds();
    if (railOwner_ != nullptr)
        railOwner_->railRect(i, *item.spec(), r);
    return r;
}

void Shell::moveRailFocus(int d)
{
    const int n = static_cast<int>(rail_.size());
    int first = -1, last = -1;
    for (int i = 0; i < n; ++i)
        if (railFocusable(i))
        {
            first = first < 0 ? i : first;
            last = i;
        }
    if (first < 0 || d == 0)
        return;
    if (focus_.focused < 0)
    {
        focus_.focused = d > 0 ? first : last;
        return;
    }
    // Holes are skipped; past the last item a RailOwner body may take the focus (its first element).
    const int step = d > 0 ? 1 : -1;
    int i = focus_.focused;
    for (int k = 0; k < std::abs(d); ++k)
    {
        int next = i + step;
        while (next >= 0 && next < n && ! railFocusable(next))
            next += step;
        if (next < 0 || next >= n)
        {
            if (step > 0 && railOwner_ != nullptr && railOwner_->railFocusEnter(std::abs(d) - k))
            {
                focus_.focused = -1;
                return;
            }
            break;
        }
        i = next;
    }
    focus_.focused = i;
}

void Shell::activateRail(int i, float x, float y)
{
    if (! railAvailable(i))
        return;
    const auto& spec = *rail_[static_cast<std::size_t>(i)].spec();
    if (spec.selectorFocusable)
        focus_.focused = i;
    const auto key = spec.binds;
    const auto* p = key.empty() || values_ == nullptr ? nullptr : values_->spec(key);
    log("INPUT rail %.*s", static_cast<int>(spec.label.size()), spec.label.data());
    if (railOwner_ != nullptr)
    {
        const bool keepFocus = railOwner_->railActivationKeepsFocus();
        const auto before = nav_.changes();
        if (railOwner_->railActivate(i, spec, x, y))
        {
            if (! keepFocus && nav_.changes() == before)
                focus_.focused = -1;
            return;
        }
    }
    const auto scope = state_.trackScope();
    switch (spec.kind)
    {
    case RailItemSpec::Kind::Button:
        if (! spec.opens.empty())
            open(spec.opens);
        break;
    case RailItemSpec::Kind::Toggle:
        if (p != nullptr)
            values_->set(key, scope, values_->get(key, scope) >= 0.5f ? p->minValue : p->maxValue);
        else if (! spec.opens.empty())
            open(spec.opens);
        break;
    case RailItemSpec::Kind::Option:
        if (! spec.opens.empty())
            open(spec.opens);
        else if (p != nullptr && p->kind == ColumnSpec::Kind::Enum)
            presentEnum(key, scope);
        break;
    }
}

void Shell::contextAction(ContextBar::Item item)
{
    auto cb = contextBar_.model();
    cb.pressed = item;
    contextBar_.set(cb);
    pressedAtMs_ = nowMs_;
    const auto current = nav_.current().id;
    switch (item)
    {
    case ContextBar::SlotA:
        if (cb.back)
            back();
        else
            open(kProject);
        break;
    case ContextBar::Bpm:
    case ContextBar::Quantize:
        open(kBpmQuantize);
        break;
    case ContextBar::Scene:
    case ContextBar::Pattern:
        if (current == kSceneManager)
            back(); // a tap on the lit SCENE | PATTERN closes SCENE MANAGER (UI-408)
        else
            open(kSceneManager);
        break;
    case ContextBar::Menu0:
    case ContextBar::Menu1:
    case ContextBar::Menu2:
    case ContextBar::Menu3:
    case ContextBar::Menu4:
    {
        const auto target = kMenuTargets[item - ContextBar::Menu0];
        if (item == ContextBar::Menu0 && current != Navigator::kRoot) // TRACKS: HOME from everywhere but HOME
            home();
        else if (target != current)
            open(target);
        break;
    }
    case ContextBar::TrackType:
        open(kTrackType);
        break;
    case ContextBar::PresetCard:
    case ContextBar::PresetPrev:
    case ContextBar::PresetNext:
        if (auto* src = presetOwner_ != nullptr ? presetOwner_->presetSource() : nullptr; src != nullptr)
        {
            if (item == ContextBar::PresetCard)
                openPresetBrowser(*this, src);
            else
                stepPreset(*this, *src, item == ContextBar::PresetNext ? 1 : -1);
        }
        break;
    case ContextBar::PresetKey:
        if (presetOwner_ != nullptr)
            presetOwner_->presetKeyPressed();
        break;
    case ContextBar::Bypass: // UI-221: a mode toggle, not a parameter
        state_.bypassMode = ! state_.bypassMode;
        log("INPUT bypass mode %s", state_.bypassMode ? "on" : "off");
        break;
    default:
        break;
    }
}

void Shell::releaseButton(float x, float y)
{
    const auto held = std::exchange(heldButton_, HeldButton{});
    if (held.kind == HeldButton::Kind::None || held.changes != nav_.changes())
        return; // nothing held, or the screen changed under the finger: the lift does nothing
    if (held.kind == HeldButton::Kind::Context)
    {
        if (contextBar_.hit(x, y) == held.index)
            contextAction(static_cast<ContextBar::Item>(held.index));
        return;
    }
    if (railAvailable(held.index) && contains(railRect(held.index), x, y))
        activateRail(held.index, held.x, held.y);
}

void Shell::handleTouch(const hal::ControlEvent& e, UiContext& ctx)
{
    const float x = touch::x(e), y = touch::y(e);
    if (e.value == touch::kDrag)
    {
        ++touchDrags_;
        if (dragColumn_ >= 0) // vertical drag on a column = turning, 8 lpx per detent (UI-123)
        {
            const float pixels = (dragY_ - y) / touch::kToCanvas; // logical px; ±1e-3 absorbs the ×1.6 rounding
            const int detents = static_cast<int>(pixels / 8 + (pixels > 0 ? 1e-3f : -1e-3f));
            if (detents != 0)
            {
                updateStripModel(nowMs_);
                turnEncoder(dragColumn_, detents, nowMs_);
                dragY_ -= static_cast<float>(detents) * 8 * touch::kToCanvas;
                stripTurned_ = true;
            }
            return;
        }
        if (touchOwner_ == TouchOwner::Body && body_) // the body that took the down follows the finger (UI-209)
            body_->handle(e, ctx);
        return;
    }
    if (e.value == touch::kUp)
    {
        static constexpr const char* owners[] = {"none", "frame", "strip", "body"};
        if (touchDrags_ > 0)
            log("INPUT touch up %.0f,%.0f (%s, %d drags%s)", static_cast<double>(x), static_cast<double>(y),
                owners[static_cast<int>(touchOwner_)], touchDrags_, dragColumn_ >= 0 ? ", column" : "");
        if (touchOwner_ == TouchOwner::Strip && dragColumn_ >= 0 && ! stripTurned_)
            tapLockEnd(dragColumn_);
        touchDrags_ = 0;
        dragColumn_ = -1;
        touchOwner_ = TouchOwner::None;
        if (body_)
            body_->handle(e, ctx);
        releaseButton(x, y);
        return;
    }
    if (e.value != touch::kDown)
        return;
    heldButton_ = {};
    touchOwner_ = TouchOwner::Frame;
    touchY_ = y;
    touchDrags_ = 0;
    dragColumn_ = -1;
    if (y < L::statusH && cautionCount_ > 0 && x >= L::notifyX0 && x < L::notifyX1)
    {
        showCautions();
        return;
    }
    if (y >= L::stripY)
    {
        touchOwner_ = TouchOwner::Strip;
        if (y < L::stripY + L::tabH && x < L::tabW && state_.stepHeld == 0 && stripOwner_ != nullptr &&
            stripOwner_->activateStripTab())
            return;
        dragColumn_ = strip_.columnAt(x, y);
        dragY_ = y;
        stripTurned_ = false;
        // An M badge: RECORDED MOTION on its lane, SHIFT = clear it (the app asks). Every column's badge is tried, not
        // only the touched column's: the readouts stand nearer the strip's ends than the columns' centres, so the
        // badges of columns 5 and 6 reach a few pixels past their columns.
        const auto& columns = strip_.model().columns;
        for (std::size_t n = 0; n < columns.size(); ++n)
        {
            const auto& c = columns[n];
            if (c.motion != 0 && c.motionLane >= 0 &&
                contains(ParamColumn::motionBadge(static_cast<int>(n), ctx.palette), x, y))
            {
                dragColumn_ = -1;
                log("INPUT motion badge %d", c.motionLane);
                command({"motion.open", state_.selectedTrack - 1, c.motionLane, state_.shift ? 1 : 0});
                break;
            }
        }
        return;
    }
    if (y >= L::contextY && y < L::bodyY)
    {
        const auto item = contextBar_.hit(x, y);
        if (! ctx.touchOnRelease)
            contextAction(item);
        else if (item != ContextBar::None)
            heldButton_ = {HeldButton::Kind::Context, item, x, y, nav_.changes()};
        return;
    }
    for (int i = 0; i < static_cast<int>(rail_.size()); ++i)
        if (railAvailable(i) && contains(railRect(i), x, y))
        {
            if (ctx.touchOnRelease)
                heldButton_ = {HeldButton::Kind::Rail, i, x, y, nav_.changes()};
            else
                activateRail(i, x, y); // buttons, toggles and selectors act on the first tap (UID-155)
            return;
        }
    if (body_ && y >= L::bodyY)
    {
        if (focus_.focused >= 0 && ! rail_.empty())
            focus_.focused = -1;
        touchOwner_ = TouchOwner::Body;
        body_->handle(e, ctx);
    }
}

void Shell::dragColumn(int column0)
{
    if (column0 < 0 || column0 >= base::kKnobs || touchOwner_ != TouchOwner::Body)
        return;
    dragColumn_ = column0; // the rest of this touch turns the column (UID-163)
    dragY_ = touchY_;
}

bool Shell::jumpKey(Control c)
{
    std::string_view target = jumpTarget(c, state_.shift);
    if (c == Control::ExtBrowse)
    {
        // BROWSE of the selected track (UI-403); a track that has no BROWSE (THRU, MIDI) opens its TRACK MENU.
        const bool sample = values_ == nullptr || values_->spec("track.type") == nullptr ||
                            std::lround(values_->get("track.type", state_.trackScope())) == 0;
        target = sample ? std::string_view("track.browse") : std::string_view("track.menu");
    }
    if (target.empty())
        return false;
    const auto name = hal::nameOf(c);
    log("INPUT key %s%.*s -> %.*s", state_.shift ? "shift+" : "", static_cast<int>(name.size()), name.data(),
        static_cast<int>(target.size()), target.data());
    if (nav_.current().id != target)
        open(target);
    else
        dismissAll(); // the screen is already shown: the key still closes its popups (as HOME does)
    return true;
}

bool Shell::toggleRailFocus()
{
    // SHIFT + sel.push moves the one focus (UID-150) between a screen's body and its rail.
    if (! body_)
        return false;
    int first = -1;
    for (int i = 0; i < static_cast<int>(rail_.size()) && first < 0; ++i)
        first = railFocusable(i) ? i : -1;
    if (first < 0)
        return false;
    focus_.focused = focus_.focused >= 0 ? -1 : first;
    log("INPUT rail focus %s", focus_.focused >= 0 ? "on" : "off");
    return true;
}

void Shell::dispatch(const hal::ControlEvent& e, double nowMs)
{
    nowMs_ = std::max(nowMs_, nowMs);
    if (nav_.changes() != seenChanges_)
        enterScreen(nowMs_);
    if (! nav_.hasCurrent())
        return;
    changedSinceFrame_ = true;
    interruptAnimations();
    eraseClosedPopups();
    auto ctx = context(theme::screenPalette(state_.skin, current().id), nowMs_);

    if (e.control == Control::Shift && (e.kind == Kind::Press || e.kind == Kind::Release))
    {
        state_.shift = e.kind == Kind::Press;
        return;
    }
    if (blocksNavigation())
    {
        if (hal::isStep(e.control) && e.kind == Kind::Release)
            state_.setStepKeyHeld(hal::indexOf(e.control), false);
        if (auto* top = topPopup(); top != nullptr)
            top->handle(e, ctx);
        heldButton_ = {};
        eraseClosedPopups();
        return;
    }
    if (hal::isStep(e.control) && (e.kind == Kind::Press || e.kind == Kind::Release))
    {
        const int n = hal::indexOf(e.control);
        if (e.kind == Kind::Press)
            state_.setStepKeyHeld(n, true);
        if (body_)
            body_->handle(e, ctx);
        if (e.kind == Kind::Release)
            state_.setStepKeyHeld(n, false);
        return;
    }
    if (e.control == Control::Home && e.kind == Kind::Press)
    {
        if (state_.shift)
        {
            open(kUtility); // SHIFT + HOME = UTILITY (UI-120)
            return;
        }
        log("INPUT home");
        home();
        return;
    }
    if (e.kind == Kind::Press && jumpKey(e.control))
        return;
    if (e.kind == Kind::Press && e.control == Control::ExtTap && state_.shift)
    {
        if (! popupOpen())
        {
            log("INPUT key shift+ext.tap -> %.*s", static_cast<int>(kBpmQuantize.size()), kBpmQuantize.data());
            open(kBpmQuantize);
        }
        return; // SHIFT + TAP never taps
    }
    if (popupHandle(e, ctx))
    {
        if (touch::isTouch(e))
            heldButton_ = {}; // a popup took the finger: the button held behind it does not act on a later lift
        return;
    }

    switch (e.kind)
    {
    case Kind::Press:
        if (hal::isPad(e.control))
        {
            const int n = hal::indexOf(e.control);
            state_.tracks[static_cast<std::size_t>((n - 1) & (base::kTracks - 1))].lastHitMs = nowMs_;
            log("INPUT pad%d down velocity=%d", n, e.value);
            if (! (body_ && body_->handle(e, ctx)))
                selectTrack(n); // default pad mode: pads play and select (home.md)
            return;
        }
        if (e.control == Control::Back && state_.shift && cautionCount_ > 0)
        {
            showCautions(); // SHIFT + BACK opens the CAUTIONS list (popups-and-feedback.md)
            return;
        }
        if (e.control == Control::Back)
        {
            log("INPUT back");
            back();
            return;
        }
        if (e.control == Control::SelectorPush)
        {
            const bool bodyShiftPush = focus_.focused < 0 && railOwner_ != nullptr && railOwner_->ownsShiftPush();
            if (state_.shift && ! bodyShiftPush && toggleRailFocus())
                return;
            if (focus_.focused >= 0 && focus_.focused < static_cast<int>(rail_.size()))
                activateRail(focus_.focused);
            else if (body_)
                body_->handle(e, ctx);
            return;
        }
        if (body_)
            body_->handle(e, ctx);
        return;
    case Kind::Turn:
        if (hal::isKnob(e.control))
        {
            updateStripModel(nowMs_);
            turnEncoder(hal::indexOf(e.control) - 1, e.value, nowMs_);
            return;
        }
        if (e.control == Control::Selector)
        {
            // The rotary moves the screen's one focus (UID-150): within the rail while it holds the focus, else the
            // body; a body that does not use the rotary hands it to the rail.
            if (focus_.focused >= 0 || ! (body_ && body_->handle(e, ctx)))
                moveRailFocus(e.value);
            return;
        }
        if (body_)
            body_->handle(e, ctx);
        return;
    case Kind::Touch:
        if (touch::isTouch(e))
            handleTouch(e, ctx);
        return;
    default:
        if (body_)
            body_->handle(e, ctx);
        return;
    }
}

bool Shell::popupHandle(const hal::ControlEvent& e, UiContext& ctx)
{
    // The top popup first (UID-913: what it does not consume still reaches the screen).
    if (toast_ && touch::isTouch(e) && toast_->handle(e, ctx))
        return true;
    auto* top = topPopup();
    if (top == nullptr)
        return false;
    const bool encoder = hal::isKnob(e.control) && e.kind == Kind::Turn;
    if (encoder && ! top->bindings().empty())
    {
        if (top->swallowsEncoders() && top->handle(e, ctx))
            return true;
        resolveStrip();
        updateStripModel(nowMs_);
        turnEncoder(hal::indexOf(e.control) - 1, e.value, nowMs_);
        return true;
    }
    if (top->capturesPads() && (hal::isPad(e.control) || encoder) && top->handle(e, ctx))
        return true;
    if (encoder || hal::isPad(e.control) || e.control == Control::Play || e.control == Control::Stop ||
        e.control == Control::Rec)
        return false; // performance controls and unbound encoders reach the screen behind
    if (e.control == Control::Back && e.kind == Kind::Press)
        log("INPUT back (popup)");
    else if (e.control == Control::SelectorPush && e.kind == Kind::Press)
        log("INPUT sel.push%s (popup)", state_.shift ? " shift" : "");
    else if (e.control == Control::Selector && e.kind == Kind::Turn)
        log("INPUT sel %+d (popup)", e.value);
    top->handle(e, ctx);
    eraseClosedPopups();
    return true; // a modal popup takes every non-performance event
}

bool Shell::typeText(std::string_view utf8)
{
    if (auto* top = topPopup())
        return top->text(utf8);
    return false;
}

bool Shell::textKey(TextKey k)
{
    if (auto* top = topPopup())
    {
        const bool used = top->textKey(k);
        eraseClosedPopups();
        return used;
    }
    return false;
}

// --- popups ----------------------------------------------------------------------------------------------------------
int Shell::popupDepth() const noexcept
{
    int n = 0;
    for (const auto& p : stack_)
        n += p->closed ? 0 : 1;
    return n;
}

PopupWidget* Shell::topPopup() noexcept
{
    for (auto it = stack_.rbegin(); it != stack_.rend(); ++it)
        if (! (*it)->closed)
            return it->get();
    return nullptr;
}

bool Shell::popupOpen() const
{
    return popupDepth() > 0;
}

bool Shell::blocksNavigation() const noexcept
{
    return std::any_of(stack_.begin(), stack_.end(), [](const auto& p) { return ! p->closed && p->blocksHome(); });
}

void Shell::dismissTop()
{
    if (auto* top = topPopup())
        top->back();
    eraseClosedPopups();
}

void Shell::dismissAll()
{
    for (auto it = stack_.rbegin(); it != stack_.rend(); ++it)
        if (! (*it)->closed && ! (*it)->blocksHome())
            (*it)->cancel();
    for (auto& p : stack_)
        if (! p->blocksHome())
            p->closed = true; // HOME closes without applying (UI-005)
    eraseClosedPopups();
}

void Shell::eraseClosedPopups()
{
    const auto before = stack_.size();
    // Closed popups fade out (motion.base, popups-and-feedback.md "open/close in base"); input ends the fade.
    for (auto& p : stack_)
        if (p->closed && p->modal() && p->visibleAt(nowMs_) && ! state_.reduceMotion && closing_.size() < 4)
        {
            p->closedMs = nowMs_;
            closing_.push_back(std::move(p));
        }
    stack_.erase(std::remove_if(stack_.begin(), stack_.end(), [](const auto& p) { return p == nullptr || p->closed; }),
                 stack_.end());
    if (stack_.size() != before)
    {
        resolveStrip();
        changedSinceFrame_ = true;
    }
    if (toast_ && toast_->closed)
        toast_.reset();
}

PopupWidget* Shell::pushPopup(std::unique_ptr<PopupWidget> p)
{
    if (p == nullptr)
        return nullptr;
    if (popupDepth() >= kMaxPopupDepth && p->kind() != PopupSpec::Kind::Message)
    {
        log("POPUP refused: nesting depth %d", kMaxPopupDepth);
        return nullptr;
    }
    p->openedMs = nowMs_;
    p->state = &state_;
    p->host = this;
    auto* raw = p.get();
    stack_.push_back(std::move(p));
    if (raw->modal())
    {
        ++state_.popupSerial;
        state_.sequenceStepTouched = false;
        state_.setTouchStepHeld(0);
        touchOwner_ = TouchOwner::None;
        dragColumn_ = -1;
        heldButton_ = {};
    }
    resolveStrip();
    changedSinceFrame_ = true;
    return raw;
}

PopupWidget* Shell::showPopup(std::unique_ptr<PopupWidget> p)
{
    return pushPopup(std::move(p));
}

void Shell::showList(ListRequest r)
{
    pushPopup(std::make_unique<ListPopup>(std::move(r)));
}
void Shell::showSetting(SettingRequest r)
{
    pushPopup(std::make_unique<SettingPopup>(std::move(r)));
}
void Shell::showGrid(GridRequest r)
{
    pushPopup(std::make_unique<GridPopup>(std::move(r)));
}
void Shell::showMessage(MessageRequest r)
{
    pushPopup(std::make_unique<Message>(std::move(r), measure_));
}
void Shell::showDialog(DialogRequest r)
{
    pushPopup(std::make_unique<Dialog>(std::move(r)));
}

Progress* Shell::showProgress(ProgressRequest r)
{
    return static_cast<Progress*>(pushPopup(std::make_unique<Progress>(std::move(r))));
}

Toast* Shell::showToast(ToastRequest r)
{
    log("TOAST %s", r.text.c_str());                // one trace line per toast (the live set's evidence of a result)
    toast_ = std::make_unique<Toast>(std::move(r)); // a new toast replaces the current one
    toast_->openedMs = nowMs_;
    toast_->state = &state_;
    changedSinceFrame_ = true;
    return toast_.get();
}

void Shell::setCaution(std::string_view id, std::string_view text)
{
    clearCaution(id);
    if (cautionCount_ == cautions_.size())
    {
        std::move(cautions_.begin() + 1, cautions_.end(), cautions_.begin());
        --cautionCount_;
    }
    cautions_[cautionCount_++] = {id, text};
    changedSinceFrame_ = true;
}

void Shell::clearCaution(std::string_view id)
{
    for (std::size_t i = 0; i < cautionCount_; ++i)
        if (cautions_[i].id == id)
        {
            std::move(cautions_.begin() + static_cast<std::ptrdiff_t>(i) + 1,
                      cautions_.begin() + static_cast<std::ptrdiff_t>(cautionCount_),
                      cautions_.begin() + static_cast<std::ptrdiff_t>(i));
            --cautionCount_;
            changedSinceFrame_ = true;
            return;
        }
}

void Shell::showCautions()
{
    // CAUTIONS list: one row per cause, newest focused (UID-909); the actions per cause belong to the owners.
    ListRequest r;
    r.title = "CAUTIONS";
    for (std::size_t i = 0; i < cautionCount_; ++i)
        r.items.push_back({cautions_[i].text, {}, {}, static_cast<int>(i)});
    r.current = static_cast<int>(cautionCount_) - 1;
    showList(std::move(r));
}

void Shell::showOptionList(std::string_view key)
{
    if (! present(key))
        presentEnum(key, state_.trackScope());
}

void Shell::presentEnum(std::string_view key, std::uint16_t scope)
{
    const auto* p = values_ != nullptr ? values_->spec(key) : nullptr;
    if (p == nullptr || p->kind != ColumnSpec::Kind::Enum)
        return;
    // The labels are the column's display text; the strings live in the choose callback (the popup's lifetime).
    auto labels = std::make_shared<std::vector<std::string>>();
    char buf[48];
    const int count = static_cast<int>(std::lround(p->maxValue - p->minValue)) + 1;
    for (int k = 0; k < count; ++k)
    {
        const int n = std::clamp(p->formatValue(p->minValue + static_cast<float>(k), buf, sizeof buf), 0,
                                 static_cast<int>(sizeof buf) - 1);
        labels->emplace_back(buf, static_cast<std::size_t>(n));
    }
    ListRequest req;
    req.title = p->label;
    for (int k = 0; k < count; ++k)
        req.items.push_back({(*labels)[static_cast<std::size_t>(k)], {}, {}, k});
    req.current = static_cast<int>(std::lround(values_->get(key, scope) - p->minValue));
    req.onChoose = [this, p, key, scope, labels](int, const ListItem& it)
    { values_->set(key, scope, p->minValue + static_cast<float>(it.value)); };
    showList(std::move(req));
}

bool Shell::present(std::string_view id)
{
    const auto* spec = popups_ != nullptr ? popups_->find(id) : nullptr;
    if (spec == nullptr)
        return false;
    log("POPUP %.*s", static_cast<int>(id.size()), id.data());
    return presentSpec(*spec);
}

bool Shell::presentSpec(const PopupSpec& spec)
{
    // A feature's own popup widget for this id (SELECT FX's populated grid, the AS-1 lists).
    if (spec.create != nullptr)
        if (auto popup = spec.create(spec, *this))
            return pushPopup(std::move(popup)) != nullptr;
    const auto bindsKey = spec.list != nullptr ? spec.list->binds : std::string_view{};
    const auto* bound = ! bindsKey.empty() && values_ != nullptr ? values_->spec(bindsKey) : nullptr;
    const auto scope = state_.trackScope();
    std::vector<ListItem> items;
    if (spec.list != nullptr && spec.list->source != nullptr)
        spec.list->source(spec.list->argument, items);
    switch (spec.kind)
    {
    case PopupSpec::Kind::List:
    {
        ListRequest r;
        r.title = spec.title;
        r.items = std::move(items);
        r.grouped = spec.list != nullptr && spec.list->grouped;
        if (bound != nullptr)
        {
            const int v = static_cast<int>(std::lround(values_->get(bindsKey, scope)));
            for (std::size_t i = 0; i < r.items.size(); ++i)
                if (r.items[i].value == v)
                    r.current = static_cast<int>(i);
            r.onChoose = [this, bindsKey, scope](int, const ListItem& it)
            { values_->set(bindsKey, scope, static_cast<float>(it.value)); };
        }
        showList(std::move(r));
        return true;
    }
    case PopupSpec::Kind::Grid:
    {
        GridRequest r;
        r.title = spec.title;
        for (const auto& it : items)
            r.items.push_back({it.label, it.icon, it.enabled});
        if (bound != nullptr)
        {
            const int v = static_cast<int>(std::lround(values_->get(bindsKey, scope)));
            for (std::size_t i = 0; i < items.size(); ++i)
                if (items[i].value == v)
                    r.current = static_cast<int>(i);
            r.onChoose = [this, bindsKey, scope, items](int i)
            {
                if (i >= 0 && i < static_cast<int>(items.size()))
                    values_->set(bindsKey, scope, static_cast<float>(items[static_cast<std::size_t>(i)].value));
            };
        }
        showGrid(std::move(r));
        return true;
    }
    case PopupSpec::Kind::Setting:
    {
        SettingRequest r; // a setting popup without its own factory has no rows (the features build theirs)
        r.title = spec.title;
        showSetting(std::move(r));
        return true;
    }
    case PopupSpec::Kind::Modal:
    {
        std::unique_ptr<Widget> body;
        if (const auto make = spec.bodyComponent.empty() ? nullptr : bodies_.find(spec.bodyComponent))
            body = make(nav_.current(), BodyArgs{L::modalPanel, spec.id, this});
        pushPopup(std::make_unique<Modal>(spec.title, std::move(body), spec.bindings));
        return true;
    }
    case PopupSpec::Kind::Dialog:
    {
        DialogRequest r;
        r.title.assign(spec.title);
        showDialog(std::move(r));
        return true;
    }
    case PopupSpec::Kind::Message:
    {
        MessageRequest r;
        r.title.assign(spec.title);
        showMessage(std::move(r));
        return true;
    }
    case PopupSpec::Kind::Toast:
    {
        ToastRequest r;
        r.text.assign(spec.title);
        showToast(std::move(r));
        return true;
    }
    }
    return false;
}
} // namespace gui
