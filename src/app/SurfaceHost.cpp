#include "app/SurfaceHost.h"

#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/SettingsValues.h"
#include "app/UiSync.h"
#include "app/units/djs1000/DjsSection.h"
#include "base/Log.h"
#include "engine/ExchangeBits.h"
#include "engine/bridge/EngineBridge.h"
#include "gui/core/Shell.h"
#include "gui/screens/setslice/SliceView.h"
#include "hal/Input.h"
#include "hal/Platform.h"
#include "model/AftertouchLaw.h"
#include "model/BarMode.h"
#include "model/RibbonLaw.h"
#include "model/MuteLayers.h"
#include "params/Params.h"

#include <cmath>
#include <string>
#include <string_view>

namespace app
{
namespace
{
using surface::Destination;

// The capture masks (plan §12.2): which controls a screen's body takes for itself.
struct ScreenCapture
{
    std::string_view screen;
    std::uint32_t mask;
};
constexpr ScreenCapture kCaptures[] = {
    {"sampling.edit", surface::kCapturePads | surface::kCaptureRec}, // pads audition / mark, REC records
    {"sampling.live", surface::kCaptureRec},
    {"track.sequence", surface::kCaptureSteps},                       // its step editor
    {"sceneManager", surface::kSharePads},                             // the track tab follows the pads
};

constexpr double kSettingsEveryMs = 250.0;
constexpr double kLampFrameMs = 1000.0 / 60.0; // lamp frames limited to 60 Hz (the panel link's budget)
} // namespace

// The surface's view of the GUI shell.
class SurfaceHost::Port final : public surface::ShellPort
{
public:
    Port(gui::Shell& shell, const domain::Performer& perf, hal::Platform* platform, const Document* document,
         const std::function<void()>& exitToBootmenu)
        : shell_(shell), perf_(perf), platform_(platform), document_(document), exitToBootmenu_(exitToBootmenu)
    {
    }

    void forward(const hal::ControlEvent& e, double nowMs) override { shell_.dispatch(e, nowMs); }
    int selectedTrack() const override { return (shell_.state().selectedTrack - 1) & (base::kTracks - 1); }
    void selectTrack(int track0) override { shell_.selectTrack((track0 & (base::kTracks - 1)) + 1); }
    base::BarSelection& barSelection() override { return shell_.state().bars; }
    bool sequenceStepHeld() const override
    {
        return shell_.state().heldPatternStep() > 0 || shell_.state().sequenceStepTouched;
    }
    int stepEntry() const override { return shell_.state().stepEntry; }
    bool stepKeyEdited(int key) const override
    {
        return key >= 1 && key <= base::kPads && shell_.state().stepKeyHold(key).edited;
    }
    void trackHit(int track0, double nowMs) override
    {
        shell_.state().tracks[static_cast<std::size_t>(track0 & (base::kTracks - 1))].lastHitMs = nowMs;
    }
    void slicePadHit(int pad) override { shell_.command({"slice.selectPad", pad}); }
    bool showing(Destination d) const override
    {
        const auto id = shell_.current().id;
        if (d == Destination::SetScale)
            return id == "track.playback.setScale" || id == "track.setScaleMidi";
        return id == target(d);
    }
    void open(Destination d) override
    {
        // The breadcrumb's parent first, so BACK returns there (UI-403).
        const std::string_view parent = (d == Destination::SceneManager || d == Destination::Generate)
                                            ? std::string_view {}
                                        : d == Destination::LiveSampling || (d == Destination::SetScale && noteTrack())
                                            ? std::string_view("track.menu")
                                            : std::string_view("track.playback");
        if (! parent.empty() && shell_.current().id != parent)
            shell_.open(parent);
        shell_.open(target(d));
    }
    void back() override { shell_.back(); }
    bool blocksNavigation() const override { return shell_.blocksNavigation(); }
    std::uint32_t captures() const override
    {
        if (const auto* popup = shell_.topPopup(); popup && popup->capturesPads())
            return surface::kCapturePads;
        const auto id = shell_.current().id;
        for (const auto& c : kCaptures)
            if (c.screen == id)
                return c.mask;
        return surface::kCaptureNone;
    }
    long long knobSteps(int knob0) const override
    {
        if (knob0 < 0 || knob0 >= base::kKnobs)
            return 0;
        const auto* spec = shell_.strip().model().columns[static_cast<std::size_t>(knob0)].spec;
        if (spec == nullptr || ! (spec->coarseStep > 0) || spec->kind == gui::ColumnSpec::Kind::Enum ||
            spec->kind == gui::ColumnSpec::Kind::Bool)
            return 0;
        return std::llround(static_cast<double>(spec->maxValue - spec->minValue) / static_cast<double>(spec->coarseStep));
    }
    void safeEject() override
    {
        if (platform_ == nullptr || ! platform_->caps().safeEject)
            return;
        if (document_ != nullptr && document_->saving())
        {
            ejectPending_ = true;
            return;
        }
        ejectPending_ = false;
        auto& storage = platform_->storage();
        storage.syncAll();
        int ejected = 0;
        bool bootStick = false;
        std::string lastError;
        for (const auto& v : storage.volumes())
            if (v.removable)
            {
                if (storage.protectsVolume(v))
                {
                    bootStick = true;
                    continue;
                }
                if (auto r = storage.eject(v.id); r)
                    ++ejected;
                else
                {
                    lastError = r.error().message;
                    APP_LOG_WARN("surface", "eject %s: %s", v.id.c_str(), lastError.c_str());
                }
            }
        if (! lastError.empty())
            shell_.showToast("USB STOP: " + lastError);
        else if (ejected > 0)
            shell_.showToast("USB STOP: the media can be removed");
        else if (bootStick)
            shell_.showToast("USB STOP: exit to the boot menu to remove the boot stick");
        else
            shell_.showToast("USB STOP: nothing to remove");
    }
    void finishPendingEject()
    {
        if (ejectPending_ && ! document_->saving())
            safeEject();
    }
    void exitToBootmenu() override
    {
        if (exitToBootmenu_)
            exitToBootmenu_();
        else
            shell_.showToast("Boot menu not active");
    }

private:
    bool noteTrack() const noexcept { return perf_.track(perf_.currentScene(), selectedTrack()).noteTrack; }
    std::string_view target(Destination d) const noexcept
    {
        switch (d)
        {
        case Destination::SceneManager: return "sceneManager";
        case Destination::SetScale: return noteTrack() ? "track.setScaleMidi" : "track.playback.setScale";
        case Destination::SetSlice: return "track.playback.setSlice";
        case Destination::LiveSampling: return "sampling.live";
        case Destination::Generate: return "track.generate";
        }
        return {};
    }

    gui::Shell& shell_;
    const domain::Performer& perf_;
    hal::Platform* platform_;
    const Document* document_;
    const std::function<void()>& exitToBootmenu_;
    bool ejectPending_ = false;
};

SurfaceHost::SurfaceHost(gui::Shell& shell, edit::CommandBus& bus, EngineHost* engine, SettingsValues* settings,
                         hal::Platform* platform, const Document* document)
    : shell_(shell), engine_(engine), settings_(settings), platform_(platform),
      perf_(bus, engine != nullptr ? &engine->bridge() : nullptr), recorder_(bus),
      port_(std::make_unique<Port>(shell, perf_, platform, document, exitToBootmenu)),
      router_(perf_, *port_)
{
    if (platform_ != nullptr && platform_->board().id == "djs1000")
        djs_ = std::make_unique<DjsSection>(shell_, *port_, engine_, settings_);
    router_.log = [](const std::string& line) { APP_LOG_DEBUG("surface", "%s", line.c_str()); };
    // A lane being recorded rests in the engine while its move goes on (the knob / strip is heard).
    recorder_.onLive = [this](int scene, int track, std::string_view key, bool live)
    {
        if (const auto* spec = params::find(key))
            postLane(engine::bridge::ControlId::MotionLive, static_cast<int>(spec->id), live, track, scene, scene);
    };
    // A lane taken over with REC off rests in the engine until the pass ends (or the message thread ends it first).
    recorder_.onTakeOver = [this](int scene, int track, std::string_view key, bool on)
    {
        if (const auto* spec = params::find(key))
            postLane(engine::bridge::ControlId::MotionTakeOver, static_cast<int>(spec->id), on, track, scene);
    };
    // A track exchange: the engine moves the lanes' live and take-over state in the block that applies it; the
    // recorder's moves and take-overs go with their tracks now, so what it ends later ends on the right lane, and the
    // events the engine pushed before that block are translated when they are drained. One the engine did not get
    // (the bridge's queue full): the recorder ends its lanes on the old tracks and begins them on the new ones.
    if (engine_ != nullptr)
    {
        exchangeHook_ = engine_->sync().addExchangeHook([this](int scene, int a, int b) {
            exchanged_.posted(static_cast<std::uint32_t>(engine_->sync().stats().exchanges), scene, a, b);
            for (auto& l : lanes_) // still waiting: they reach the engine after the exchange
                if (l.scene == scene)
                    l.a = engine::exchangedTrack(l.a, a, b);
            recorder_.exchangeTracks(scene, a, b);
        });
        unpostedHook_ = engine_->sync().addExchangeHook(
            [this](int scene, int a, int b) { recorder_.exchangeTracks(scene, a, b, false); }, true);
    }
    // The ANALOG FILTER section: ACTIVE toggles afs.active, DRIVE and HP CUTOFF set their afs.* values (0–1023; LP
    // CUTOFF / RESONANCE act on the analog board only).
    router_.analogFilter = [this](const hal::ControlEvent& e)
    {
        auto& values = shell_.values();
        using Kind = hal::ControlEvent::Kind;
        if (e.control == hal::Control::AfsActive)
        {
            if (e.kind == Kind::Press)
                shell_.command({"afs.toggleActive"});
            return;
        }
        if (e.kind != Kind::Value)
            return;
        const std::string_view key = e.control == hal::Control::AfsDrive      ? "afs.drive"
                                     : e.control == hal::Control::AfsHpCutoff ? "afs.hpCutoff"
                                                                              : std::string_view {};
        if (! key.empty() && values.spec(key) != nullptr)
            values.set(key, 0, static_cast<float>(e.value));
    };
}

SurfaceHost::~SurfaceHost()
{
    if (engine_ != nullptr && exchangeHook_ != 0)
        engine_->sync().removeExchangeHook(exchangeHook_);
    if (engine_ != nullptr && unpostedHook_ != 0)
        engine_->sync().removeExchangeHook(unpostedHook_);
}

void SurfaceHost::control(const hal::ControlEvent& e, double nowMs)
{
    nowMs_ = std::max(nowMs_, nowMs);
    if (djs_ == nullptr || ! djs_->control(e))
        router_.handle(e, nowMs);
    changed_ = true;
}

void SurfaceHost::readSettings()
{
    if (settings_ == nullptr)
        return;
    const auto get = [this](std::string_view key) { return static_cast<int>(std::lround(settings_->get(key, 0))); };
    surface::SurfaceOptions o = router_.options();
    o.feel.curve = static_cast<domain::VelocityCurve>(std::clamp(get("pads.velocityCurve"), 0,
                                                                 static_cast<int>(domain::VelocityCurve::Fixed)));
    o.modeHoldMs = get("pads.modeSelectResponse") != 0 ? 1000.0 : 0.0; // OVER 1sec
    o.silentTrack = get("pads.trackMode") != 0;                         // TRACK MODE SILENT
    o.preCountBars = get("transport.preCount");
    o.stripApplyTo = std::clamp(static_cast<int>(std::lround(settings_->get("ribbon.applyTo", model::ribbon::kDefaultApplyTo))), 0, 2);
    o.stripRepeatZones = get("ribbon.repeatZones");
    o.brightness = static_cast<surface::LampBrightness>(std::clamp(get("lamps.brightness"), 0, 3));
    o.mutedPadLevel = surface::mutedPadLevel(get("lamps.mutedBrightness")); // MUTE LED BRIGHTNESS
    o.motionStepLeds = get("lamps.motionSteps") != 0;
    o.sequenceFollow = static_cast<base::SequenceFollow>(get(base::BarSelection::kFollowSetting));
    namespace at = model::aftertouch; // AFTERTOUCH FEEL (machine): the static stages of the pad pressure
    o.pressureFeel.sensitivity = std::clamp(get("pads.atSensitivity"), at::kSensitivityMin, at::kSensitivityMax);
    o.pressureFeel.curve = static_cast<domain::VelocityCurve>(
        std::clamp(get("pads.atCurve"), 0, static_cast<int>(domain::VelocityCurve::Soft3)));
    o.pressureFeel.threshold = std::clamp(get("pads.atThreshold"), 0, at::kThresholdMax);
    router_.setOptions(o);
    perf_.setMuteMemory(model::mutes::memoryOf(get("seq.muteMemory"))); // MUTE / SOLO MEMORY
    recorder_.setOffLaneTurnsOn(get("motion.recOffLane") == 0);          // REC INTO OFF LANE: TURN ON / LEAVE OFF
    // BAR MODE: 4 BARS plays and shows a pattern's first 64 steps (the rest stays stored) and hides the 8-bar keys.
    const auto barMode = model::barModeOf(static_cast<int>(std::lround(settings_->get("seq.barMode", 0))));
    perf_.setBarMode(barMode);
    recorder_.setMaxPatternSteps(model::maxSteps(barMode));
    if (engine_ != nullptr)
        engine_->sync().setMaxPatternSteps(perf_.bus().project(), model::maxSteps(barMode));
    if (engine_ != nullptr)
        engine_->triggers().setFeel(o.feel); // the fast path's pad curve
}

void SurfaceHost::postLane(engine::bridge::ControlId id, int paramId, bool flag, int track, int scene, int b)
{
    if (engine_ == nullptr)
        return;
    lanes_.push_back({id, paramId, flag, track, b, scene});
    flushLanes();
}

void SurfaceHost::flushLanes()
{
    std::size_t sent = 0;
    while (sent < lanes_.size())
    {
        const Lane& l = lanes_[sent];
        if (! engine_->bridge().control(l.id, static_cast<float>(l.paramId), l.flag, l.a, l.b))
            break;
        ++sent;
    }
    lanes_.erase(lanes_.begin(), lanes_.begin() + static_cast<std::ptrdiff_t>(sent));
}

bool SurfaceHost::frame(double nowMs, const engine::UiFeed* feed)
{
    nowMs_ = std::max(nowMs_, nowMs);
    if (! lanes_.empty())
        flushLanes();
    const auto revision = settings_ != nullptr ? settings_->revision() : 0;
    if (revision != settingsReadRevision_ || nowMs - settingsReadMs_ >= kSettingsEveryMs)
    {
        settingsReadRevision_ = revision;
        settingsReadMs_ = nowMs;
        readSettings();
    }
    if (const bool direct = engine_ != nullptr && engine_->padsDirect(); direct != router_.directPads())
        router_.setDirectPads(direct);
    if (feed != nullptr)
    {
        perf_.observe(feed->playing, feed->scene, feed->pattern, feed->blocks);
        perf_.observeQueued(feed->pendingScene, feed->pendingPattern);
        perf_.observeChain(feed->chainActive, feed->chainNext);
        if (djs_)
            djs_->frame(*feed, perf_.nudging() != 0);
    }
    if (engine_ != nullptr)
    {
        engine::EngineEvent ev;
        while (engine_->engine().events().pop(ev))
        {
            exchanged_.translate(ev, perf_.currentScene());
            if (ev.kind == engine::EngineEvent::Kind::MidiParam && ev.value >= 0 && ev.value < params::kParamCount)
                motionGesture(params::spec(static_cast<params::ParamId>(ev.value)).key,
                              base::Scope::ofTrack(base::SceneIndex {ev.step}, base::TrackIndex {ev.track}), static_cast<double>(ev.amount));
            if (! recorder_.onEvent(ev, perf_.currentScene(), perf_.currentPattern()) && ! perf_.onEngineEvent(ev) &&
                engineEvent)
                engineEvent(ev);
        }
    }
    {
        const auto clock = feed != nullptr ? motionClock(*feed) : std::nullopt;
        const domain::StripTake strip {perf_.stripMode(), perf_.stripPosition(),
                                       feed != nullptr ? feed->ribbonTargets : std::uint16_t {0}};
        recorder_.stripFrame(clock ? &*clock : nullptr, strip, nowMs_);
        recorder_.motionFrame(clock ? &*clock : nullptr, nowMs_);
        const auto playing = feed != nullptr ? playClock(*feed) : std::nullopt;
        recorder_.takeOverFrame(playing ? &*playing : nullptr);
    }
    recorder_.update(perf_.recArmed(), perf_.transport() != domain::TransportState::Stopped);
    router_.frame(nowMs);
    port_->finishPendingEject();
    // The status row: REC armed, the pads' MUTE / SOLO badge.
    auto& st = shell_.state();
    st.recArmed = perf_.recArmed();
    st.stripScratch = perf_.stripScratch();
    using View = gui::UiState::PadMuteView;
    st.padMuteView = router_.pads().latching()                        ? View::Latch // mute latch: MUTE + TRACK held
                     : router_.pads().muteHeld()                      ? View::Solo
                     : perf_.muteArmed()                              ? View::Armed // waiting for the pattern end
                     : router_.pads().mode() == domain::PadMode::Mute ? View::Mute
                                                                      : View::None;
    if (perf_.takeArmCanceled())
        shell_.showToast("ARM CANCELED");
    const int step = playheadStep(feed);
    const int previousBar = st.bars.shown();
    router_.setPlayStep(step);
    paintLamps(nowMs, feed, step);
    const bool changed = changed_ || st.bars.shown() != previousBar;
    changed_ = false;
    return changed;
}

void SurfaceHost::motionGesture(std::string_view key, base::Scope scope, double value)
{
    if (engine_ == nullptr || ! scope.isTrack())
        return;
    const auto clock = playClock(engine_->feed());
    if (! clock || clock->scene != scope.scene.value())
        return;
    const int track = scope.track.value();
    if (perf_.recArmed() && recorder_.motionRecordable(clock->scene, track, key) &&
        recorder_.motionMove(*clock, track, key, value, nowMs_))
        return;
    recorder_.takeOver(*clock, track, key); // not recorded: a lane that plays is taken over until the pass ends
}

std::optional<domain::MotionClock> SurfaceHost::playClock(const engine::UiFeed& feed) const
{
    if (engine_ == nullptr || ! feed.playing || feed.ppq < 0)
        return std::nullopt;
    return domain::MotionClock {feed.scene, feed.pattern, feed.heardPpq, feed.patternStartPpq, feed.runStartPpq};
}

std::optional<domain::MotionClock> SurfaceHost::motionClock(const engine::UiFeed& feed) const
{
    return perf_.recArmed() ? playClock(feed) : std::nullopt;
}

int SurfaceHost::playheadStep(const engine::UiFeed* feed) const noexcept
{
    if (feed == nullptr || (! feed->playing && perf_.transport() != domain::TransportState::Paused))
        return -1;
    const int length = std::clamp(perf_.patternLength(feed->scene, feed->pattern), 1, base::kStepsPerPattern);
    return heardPatternStep(*feed, length);
}

void SurfaceHost::paintLamps(double nowMs, const engine::UiFeed* feed, int playStep)
{
    auto* panel = platform_ != nullptr ? platform_->panel() : nullptr;
    if (panel == nullptr || ! panel->caps().lamps)
    {
        lampsAnimating_ = false;
        return;
    }
    if (nowMs - lampsMs_ < kLampFrameMs)
        return;
    lampsMs_ = nowMs;
    surface::LampFeed lf;
    lf.playStep = playStep;
    if (feed != nullptr)
    {
        lf.playing = feed->playing && playStep >= 0;
        lf.beatPhase = feed->heardPpq - std::floor(feed->heardPpq);
        lf.afsOver = feed->afsOver >= engine::afs::kOverThreshold;
        lf.scratchStripLeds = feed->scratchStripLeds;
        if (feed->blocks != lampFeedBlock_)
        {
            lampFeedBlock_ = feed->blocks;
            lampFeedAtMs_ = nowMs;
        }
        if (engine_ != nullptr && feed->scalePads.track >= 0)
        {
            lf.scaleScene = feed->scalePads.scene;
            lf.scaleTrack = feed->scalePads.track;
            const double blockMs = 1000.0 * engine::kBlockFrames / engine_->engine().sampleRate();
            for (std::size_t p = 0; p < lf.scaleHitMs.size(); ++p)
            {
                const auto block = feed->scalePads.blocks[p];
                if (block == 0 || block > feed->blocks)
                    continue;
                const double hit = lampFeedAtMs_ - static_cast<double>(feed->blocks - block) * blockMs;
                if (nowMs - hit < surface::kFlashMs)
                    lf.scaleHitMs[p] = hit;
            }
        }
    }
    if (router_.pads().mode() == domain::PadMode::Slice)
        if (const auto* v = shell_.viewAs<gui::screens::SliceView>("slices"))
        {
            const auto first = static_cast<std::size_t>(v->area * v->areaStride);
            for (std::size_t pad = 0; pad < lf.sliceColours.size() && first + pad < v->starts.size(); ++pad)
                lf.sliceColours[pad] = v->colours[first + pad];
        }
    lf.afsActive = shell_.values().spec("afs.active") != nullptr && shell_.values().get("afs.active", 0) >= 0.5f;
    surface::LampFrame f;
    router_.lamps(f, lf, nowMs);
    if (djs_)
        djs_->lamps(f);
    lampsAnimating_ = surface::apply(f, nowMs, router_.options().brightness, *panel);
}
} // namespace app
